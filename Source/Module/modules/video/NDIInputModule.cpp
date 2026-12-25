/*
  ==============================================================================

    NDIInputModule.cpp

  ==============================================================================
*/

#include "NDIInputModule.h"

using namespace juce;

static void ndiLog(const String& msg);

NDIInputModule::NDIInputModule() :
	VideoInputModule("NDI in"),
	Thread("NDI in receiver")
{
	updateConfigFromParams();
	reportStatus("Starting discovery...", false);
	if (!SystemStats::getEnvironmentVariable("CHATAIGNE_DISABLE_VIDEO_INPUT_WORKER", "").isNotEmpty()) startThread(Priority::low); // BISECT
}

NDIInputModule::~NDIInputModule()
{
	stopWorker();
}

void NDIInputModule::clearItem()
{
	stopWorker();
	VideoInputModule::clearItem();
}

void NDIInputModule::stopWorker()
{
	{
		const std::lock_guard<std::mutex> guard(stateLock);
		signalThreadShouldExit();
	}
	stateSignal.notify_all();
	stopThread(-1);
}

StringArray NDIInputModule::getAvailableSources() const
{
	const ScopedLock sl(discoveryLock);
	return sourcesSnapshot;
}

void NDIInputModule::refreshSources()
{
	stateSignal.notify_one();
}

void NDIInputModule::onContainerParameterChangedInternal(Parameter* p)
{
	VideoInputModule::onContainerParameterChangedInternal(p);
	if (p == selectedSource || p == enabled) updateConfigFromParams();
}

void NDIInputModule::onContainerTriggerTriggered(Trigger* t)
{
	if (t == refreshTrigger) refreshSources();
}

void NDIInputModule::updateConfigFromParams()
{
	{
		const std::lock_guard<std::mutex> guard(stateLock);
		configEnabled = enabled != nullptr && enabled->boolValue();
		configSource = selectedSource != nullptr ? selectedSource->getValueData().toString() : String();
		configDirty = true;
	}
	ndiLog("configSource=" + configSource);
	stateSignal.notify_one();
}

void NDIInputModule::handleAsyncUpdate()
{
	VideoInputModule::handleAsyncUpdate();

	updateSourceOptions(getAvailableSources());
}

static void ndiLog(const String& msg)
{
	File f = File::getSpecialLocation(File::tempDirectory).getChildFile("chataigne_ndi_in.log");
	f.appendText(String(Time::getMillisecondCounterHiRes()) + " " + msg + "\n");
}

void NDIInputModule::run()
{
	ndiLog("run: loading runtime");
	auto& rt = VideoNetworkRuntime::NDI::get();
	if (!rt.load())
	{
		reportReceiverError("NDI runtime not found");
		ndiLog("runtime load failed");
		return;
	}
	ndiLog("runtime loaded");

	if (SystemStats::getEnvironmentVariable("CHATAIGNE_NDI_DISABLE_FINDER", "").isNotEmpty())
	{
		ndiLog("finder disabled by env");
		while (!threadShouldExit()) Thread::sleep(50);
		ndiLog("exit");
		return;
	}

	NDIlib_find_create_t findSettings(true, nullptr, nullptr);
	NDIlib_find_instance_t finder = rt.find_create_v2(&findSettings);
	ndiLog("finder created");
	if (finder == nullptr)
	{
		reportReceiverError("Could not create NDI finder");
		return;
	}

	NDIlib_recv_instance_t receiver = nullptr;
	String connectedName;
	double lastDiscoveryPoll = 0.0;

	while (!threadShouldExit())
	{
		bool wantEnabled = false;
		String wantSource;
		{
			const std::lock_guard<std::mutex> guard(stateLock);
			wantEnabled = configEnabled;
			wantSource = selectedSource->getValueData().toString();
		}

		const double now = Time::getMillisecondCounterHiRes();
		if (now - lastDiscoveryPoll > 500.0 || receiver == nullptr)
		{
			lastDiscoveryPoll = now;
			rt.find_wait_for_sources(finder, 50);

			unsigned int count = 0;
			const NDIlib_source_t* sources = rt.find_get_current_sources(finder, &count);
			StringArray names;
			for (unsigned int i = 0; i < count; ++i)
			{
				if (sources[i].p_ndi_name != nullptr) names.add(String::fromUTF8(sources[i].p_ndi_name));
				else if (sources[i].p_url_address != nullptr) names.add(String::fromUTF8(sources[i].p_url_address));
			}
			names.removeEmptyStrings();
			names.removeDuplicates(false);
			{
				const ScopedLock sl(discoveryLock);
				if (sourcesSnapshot != names)
				{
					sourcesSnapshot = names;
					triggerAsyncUpdate();
				}
			}
		}

		//Disconnect if disabled or selection changed
		if (receiver != nullptr && (!wantEnabled || wantSource != connectedName))
		{
			rt.recv_destroy(receiver);
			receiver = nullptr;
			connectedName.clear();
			reportStatus(wantEnabled ? "Disconnected" : "Disabled", false);
		}

		if (wantEnabled && receiver == nullptr)
		{
			if (wantSource.isEmpty())
			{
				reportStatus("Waiting for source selection", false);
				{
					std::unique_lock<std::mutex> guard(stateLock);
					stateSignal.wait_for(guard, std::chrono::milliseconds(250), [this] { return configDirty || threadShouldExit(); });
					configDirty = false;
				}
				continue;
			}

			//Find the live NDIlib_source_t matching the saved name
			unsigned int count = 0;
			const NDIlib_source_t* sources = rt.find_get_current_sources(finder, &count);
			const NDIlib_source_t* match = nullptr;
			for (unsigned int i = 0; i < count; ++i)
			{
				const String name = sources[i].p_ndi_name != nullptr ? String::fromUTF8(sources[i].p_ndi_name)
					: (sources[i].p_url_address != nullptr ? String::fromUTF8(sources[i].p_url_address) : String());
				if (name == wantSource) { match = &sources[i]; break; }
			}

			if (match == nullptr)
			{
				reportStatus("Source not visible: " + wantSource, false);
				{
					std::unique_lock<std::mutex> guard(stateLock);
					stateSignal.wait_for(guard, std::chrono::milliseconds(400), [this] { return configDirty || threadShouldExit(); });
					configDirty = false;
				}
				continue;
			}

			reportStatus("Connecting to " + wantSource + "...", false);
			// Deep-copy the source strings into our own storage: NDI's sources array
			// is replaced on the next discovery poll, and a receiver holding pointers
			// into that array would use-after-free on the next capture.
			sourceNameCopy = match->p_ndi_name != nullptr ? String::fromUTF8(match->p_ndi_name) : String();
			sourceUrlCopy = match->p_url_address != nullptr ? String::fromUTF8(match->p_url_address) : String();

			NDIlib_source_t sourceCopy = *match;
			sourceCopy.p_ndi_name = sourceNameCopy.isNotEmpty() ? sourceNameCopy.toRawUTF8() : nullptr;
			sourceCopy.p_url_address = sourceUrlCopy.isNotEmpty() ? sourceUrlCopy.toRawUTF8() : nullptr;

			NDIlib_recv_create_v3_t settings(sourceCopy, NDIlib_recv_color_format_BGRX_BGRA, NDIlib_recv_bandwidth_highest, false, "Chataigne NDI in");
			receiver = rt.recv_create_v3(&settings);
			if (receiver == nullptr)
			{
				reportReceiverError("Could not create NDI receiver");
				Thread::sleep(300);
				continue;
			}

			// recv_create_v3 already connects to the source; no extra recv_connect here
			// (that would keep a pointer into NDI's sources array alive across polls).
			connectedName = wantSource;
		}

		if (receiver != nullptr)
		{
			NDIlib_video_frame_v2_t video {};
			const NDIlib_frame_type_e type = rt.recv_capture_v2(receiver, &video, nullptr, nullptr, 100);
			if (type == NDIlib_frame_type_video && video.p_data != nullptr)
			{
				const float fps = video.frame_rate_D > 0 ? (float) video.frame_rate_N / (float) video.frame_rate_D : 30.0f;
				pushFrame(video.p_data, video.xres, video.yres, video.line_stride_in_bytes, fps);
				rt.recv_free_video_v2(receiver, &video);
			}
			else if (type == NDIlib_frame_type_status_change)
			{
				reportStatus("Reconnecting...", false);
			}
		}
		else
		{
			Thread::sleep(10);
		}
	}

	if (receiver != nullptr) rt.recv_destroy(receiver);
	rt.find_destroy(finder);
}
