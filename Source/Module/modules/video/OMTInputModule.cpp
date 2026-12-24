/*
  ==============================================================================

    OMTInputModule.cpp

  ==============================================================================
*/

#include "OMTInputModule.h"

using namespace juce;

static void omtLog(const String& msg)
{
	File f = File::getSpecialLocation(File::tempDirectory).getChildFile("chataigne_omt_in.log");
	f.appendText(String(Time::getMillisecondCounterHiRes()) + " " + msg + "\n");
}

OMTInputModule::OMTInputModule() :
	VideoInputModule("OMT in"),
	Thread("OMT in receiver")
{
	updateConfigFromParams();
	reportStatus("Starting discovery...", false);
	if (!SystemStats::getEnvironmentVariable("CHATAIGNE_DISABLE_VIDEO_INPUT_WORKER", "").isNotEmpty()) startThread(Priority::low); // BISECT
}

OMTInputModule::~OMTInputModule()
{
	stopWorker();
}

void OMTInputModule::clearItem()
{
	stopWorker();
	VideoInputModule::clearItem();
}

void OMTInputModule::stopWorker()
{
	{
		const std::lock_guard<std::mutex> guard(stateLock);
		signalThreadShouldExit();
	}
	stateSignal.notify_all();
	stopThread(-1);
}

StringArray OMTInputModule::getAvailableSources() const
{
	const ScopedLock sl(discoveryLock);
	return sourcesSnapshot;
}

void OMTInputModule::refreshSources()
{
	stateSignal.notify_one();
}

void OMTInputModule::onContainerTriggerTriggered(Trigger* t)
{
	if (t == refreshTrigger) refreshSources();
}

void OMTInputModule::onContainerParameterChangedInternal(Parameter* p)
{
	VideoInputModule::onContainerParameterChangedInternal(p);
	if (p == selectedSource || p == enabled) updateConfigFromParams();
}

void OMTInputModule::updateConfigFromParams()
{
	{
		const std::lock_guard<std::mutex> guard(stateLock);
		configEnabled = enabled != nullptr && enabled->boolValue();
		configSource = selectedSource != nullptr ? selectedSource->getValueData().toString() : String();
		configDirty = true;
	}
	stateSignal.notify_one();
}

void OMTInputModule::handleAsyncUpdate()
{
	VideoInputModule::handleAsyncUpdate();
	updateSourceOptions(getAvailableSources());
}

void OMTInputModule::run()
{
	auto& rt = VideoNetworkRuntime::OMT::get();
	omtLog("run: loading runtime");
	if (!rt.load())
	{
		reportReceiverError("OMT runtime not found (Windows 10+ required)");
		omtLog("runtime load failed");
		return;
	}
	omtLog("runtime loaded");

	omt_receive_t* receiver = nullptr;
	String connectedAddress;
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
		if (now - lastDiscoveryPoll > 1000.0)
		{
			lastDiscoveryPoll = now;
			int count = 0;
			char** addresses = rt.discovery_getaddresses(&count);
			omtLog("discovery count=" + String(count));
			StringArray names;
			for (int i = 0; i < count; ++i)
				if (addresses[i] != nullptr) names.add(String::fromUTF8(addresses[i]));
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

		if (receiver != nullptr && (!wantEnabled || wantSource != connectedAddress))
		{
			rt.receive_destroy(receiver);
			receiver = nullptr;
			connectedAddress.clear();
			reportStatus(wantEnabled ? "Disconnected" : "Disabled", false);
		}

		if (wantEnabled && receiver == nullptr)
		{
			if (wantSource.isEmpty())
			{
				reportStatus("Waiting for source selection", false);
				{
					std::unique_lock<std::mutex> guard(stateLock);
					stateSignal.wait_for(guard, std::chrono::milliseconds(300), [this] { return configDirty || threadShouldExit(); });
					configDirty = false;
				}
				continue;
			}

			reportStatus("Connecting to " + wantSource + "...", false);
			receiver = rt.receive_create(wantSource.toRawUTF8(), OMTFrameType_Video, OMTPreferredVideoFormat_BGRA, OMTReceiveFlags_None);
			if (receiver == nullptr)
			{
				reportReceiverError("Could not create OMT receiver");
				{
					std::unique_lock<std::mutex> guard(stateLock);
					stateSignal.wait_for(guard, std::chrono::milliseconds(500), [this] { return configDirty || threadShouldExit(); });
					configDirty = false;
				}
				continue;
			}
			connectedAddress = wantSource;
		}

		if (receiver != nullptr)
		{
			OMTMediaFrame* frame = rt.receive(receiver, OMTFrameType_Video, 100);
			if (frame != nullptr && frame->Type == OMTFrameType_Video && frame->Data != nullptr)
			{
				// Only uncompressed 4-byte BGRA pixels are safe to copy row by row.
				// UYVY/UYVA/VMX1/etc. have different layouts, and DataLength may be
				// smaller than Stride*Height for compressed frames.
				if (frame->Codec == OMTCodec_BGRA
					&& frame->Stride >= frame->Width * 4
					&& frame->DataLength >= frame->Stride * frame->Height)
				{
					const float fps = frame->FrameRateD > 0 ? (float) frame->FrameRateN / (float) frame->FrameRateD : 30.0f;
					pushFrame((const uint8*) frame->Data, frame->Width, frame->Height, frame->Stride, fps);
				}
			}
		}
		else
		{
			Thread::sleep(10);
		}
	}

	if (receiver != nullptr) rt.receive_destroy(receiver);
}
