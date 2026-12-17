/*
  ==============================================================================

	AudioModule.cpp
	Created: 6 Feb 2017 8:46:11pm
	Author:  Ben

  ==============================================================================
*/

#include "Module/ModuleIncludes.h"
#include "AudioModule.h"
#include "Common/MIDI/TimecodeMath.h"

AudioModule::AudioModule(const String& name) :
	Module(name),
	hs(&am),
	playerCallbackRegistered(false),
	currentSampleRate(44100),
	currentBufferSize(512),
	uidIncrement(100),
	curBufferIndex(0),
	inputVolumesCC("Input Volumes"),
	outputVolumesCC("Output Volumes"),
	monitorParams("Monitor"),
	numActiveMonitorOutputs(0),
	channelsCC("Channels"),
	noteCC("Pitch Detection"),
	fftCC("FFT Enveloppes"),
	ltcParamsCC("LTC"),
	ltcCC("LTC"),
	ltcSamplesSinceLastFrame(0),
	pitchDetector(nullptr)
{
	setupIOConfiguration(true, true);

	inputGain = moduleParams.addFloatParameter("Input Gain", "Gain for the input volume", 1, 0, 10);
	activityThreshold = moduleParams.addFloatParameter("Activity Threshold", "Threshold to consider activity from the source.\nAnalysis will compute only if volume is greater than this parameter", .1f, 0, 1);
	keepLastDetectedValues = moduleParams.addBoolParameter("Keep Values", "Keep last detected values when no activity detected.", false);

	outVolume = moduleParams.addFloatParameter("Out Volume", "Global volume multiplier for all sound that is played through this module", 1, 0, 10);
	pitchDetectionMethod = moduleParams.addEnumParameter("Pitch Detection Method", "Choose how to detect the pitch.\nNone will disable the detection (for performance),\nMPM is better suited for monophonic sounds,\nYIN is better suited for high-pitched voices and music");
	pitchDetectionMethod->addOption("None", NONE)->addOption("MPM", MPM)->addOption("YIN", YIN);
	pitchDetectionSource = moduleParams.addEnumParameter("Pitch Detection Source", "Sound card signal used for pitch detection. Output follows the mix that is playing, including sequence audio.");
	pitchDetectionSource->addOption("Input", 0)->addOption("Output", 1);



	moduleParams.addChildControllableContainer(&inputVolumesCC);

	outputVolumesCC.editorIsCollapsed = true;
	moduleParams.addChildControllableContainer(&outputVolumesCC);


	monitorParams.enabled->setValue(false);
	moduleParams.addChildControllableContainer(&monitorParams);
	monitorVolume = monitorParams.addFloatParameter("Monitor Volume", "Volume multiplier for the monitor output. This will affect all the input channels and all the selected output channels", 1, 0, 10);

	moduleParams.addChildControllableContainer(&analyzerManager);
	analyzerManager.addBaseManagerListener(this);


	//LTC
	ltcParamsCC.enabled->setValue(false);
	moduleParams.addChildControllableContainer(&ltcParamsCC);
	ltcFPS = ltcParamsCC.addEnumParameter("FPS", "The framerate to use to decode LTC");
	ltcFPS->addOption("24", 24)->addOption("25", 25)->addOption("29.97", 29.97)->addOption("30", 30);
	ltcFPS->setDefaultValue(30);
	curLTCFPS = ltcFPS->getValueData();

	ltcChannel = ltcParamsCC.addIntParameter("LTC Channel", "Enable and select the channel you want to use to decode LTC", 1, 1, 64);
	ltcUseDate = ltcParamsCC.addBoolParameter("Use LTC Date", "Does the sending device use the date in the LTC user bits? (Almost always false)", false);

	//Values
	detectedVolume = valuesCC.addFloatParameter("Volume", "Volume of the audio input", 0, 0, 1);
	valuesCC.addChildControllableContainer(&channelsCC);

	//Pitch Detection
	frequency = noteCC.addFloatParameter("Freq", "Freq", 0, 0, 2000);
	pitch = noteCC.addIntParameter("Pitch", "Pitch", 0, 0, 300);

	note = noteCC.addEnumParameter("Note", "Detected note");
	note->addOption("-", -1);
	for (int i = 0; i < 12; ++i) note->addOption(MIDIManager::getNoteName(i, false), i);

	octave = noteCC.addIntParameter("Octave", "Detected octave", 0, 0, 10);
	valuesCC.addChildControllableContainer(&noteCC);

	//FFT
	valuesCC.addChildControllableContainer(&fftCC);


	//LTC
	valuesCC.addChildControllableContainer(&ltcCC);
	ltcPlaying = ltcCC.addBoolParameter("Is LTC Playing", "Is LTC currently detected in audio input ?", false);
	ltcTime = ltcCC.addFloatParameter("LTC Time", "Decoded LTC Time from the selected channel in parameters", 0, 0);
	ltcTime->defaultUI = FloatParameter::TIME;


	addChildControllableContainer(&hs);
	controllableContainers.move(controllableContainers.indexOf(&hs), controllableContainers.indexOf(&valuesCC));

	for (auto& c : valuesCC.controllables) c->setControllableFeedbackOnly(true);

	defManager->add(CommandDefinition::createDef(this, "", "Play audio file", &PlayAudioFileCommand::create));

	ltcDecoder.reset(ltc_decoder_create(1920, 32));

	initSetup();
	startTimer(20);
}

AudioModule::~AudioModule()
{
	isBeingDestroyed = true;
	stopTimer();
	am.removeChangeListener(this);
	am.removeAudioCallback(this);
	setPlayerActive(false);
	// Stop audio before detaching graph clients, but notify while the graph
	// and device manager still exist so they can release their connections.
	audioModuleListeners.call(&AudioModuleListener::audioModuleWillBeDestroyed, this);
	audioModuleListeners.clear();
	analyzerManager.removeBaseManagerListener(this);
	graph.clear();
}

void AudioModule::setPlayerActive(bool shouldBeActive)
{
	if (playerCallbackRegistered)
	{
		am.removeAudioCallback(&player);
		playerCallbackRegistered = false;
	}

	player.setProcessor(shouldBeActive ? &graph : nullptr);

	if (shouldBeActive)
	{
		am.addAudioCallback(&player);
		playerCallbackRegistered = true;
	}
}

void AudioModule::initSetup()
{
	if (Thread::getCurrentThreadId() != MessageManager::getInstance()->getCurrentMessageThread())
	{
		WeakReference<ControllableContainer> safeThis(this);
		MessageManager::callAsync([safeThis]()
		{
			if (auto* module = dynamic_cast<AudioModule*>(safeThis.get()))
				module->initSetup();
		});
		return;
	}

	//AUDIO
	am.addAudioCallback(this);
	am.addChangeListener(this);
	am.initialiseWithDefaultDevices(0, 2);

	graph.reset();

	AudioDeviceManager::AudioDeviceSetup setup;
	am.getAudioDeviceSetup(setup);
	currentSampleRate = setup.sampleRate;
	currentBufferSize = setup.bufferSize;

	if (setup.outputDeviceName.isEmpty()) setWarningMessage("Module is not connected to an audio output");

	graph.setPlayConfigDetails(0, 6, currentSampleRate, currentBufferSize);
	graph.prepareToPlay(currentSampleRate, currentBufferSize);

	std::unique_ptr<AudioProcessorGraph::AudioGraphIOProcessor> procIn(new AudioProcessorGraph::AudioGraphIOProcessor(AudioProcessorGraph::AudioGraphIOProcessor::audioInputNode));
	std::unique_ptr<AudioProcessorGraph::AudioGraphIOProcessor> procOut(new AudioProcessorGraph::AudioGraphIOProcessor(AudioProcessorGraph::AudioGraphIOProcessor::audioOutputNode));
	graph.addNode(std::move(procIn), AUDIO_INPUT_GRAPH_ID);
	graph.addNode(std::move(procOut), AUDIO_OUTPUT_GRAPH_ID);

	auto iProc = std::unique_ptr<MixerProcessor>(new MixerProcessor(this, true));
	inputMixer = iProc.get();

	auto oProc = std::unique_ptr<MixerProcessor>(new MixerProcessor(this, false));
	outputMixer = oProc.get();

	graph.addNode(std::move(iProc), AUDIO_INPUTMIXER_GRAPH_ID);
	graph.addNode(std::move(oProc), AUDIO_OUTPUTMIXER_GRAPH_ID);

	setPlayerActive(enabled->boolValue());

}

void AudioModule::updateAudioSetup()
{
	AudioDeviceManager::AudioDeviceSetup setup;
	am.getAudioDeviceSetup(setup);
	currentSampleRate = setup.sampleRate;
	currentBufferSize = setup.bufferSize;

	setPlayerActive(false);
	am.removeAudioCallback(this);

	int numSelectedInputChannelsInSetup = setup.inputChannels.countNumberOfSetBits();
	int numSelectedOutputChannelsInSetup = setup.outputChannels.countNumberOfSetBits();

	graph.suspendProcessing(true);

	graph.setPlayConfigDetails(numSelectedInputChannelsInSetup, numSelectedOutputChannelsInSetup, currentSampleRate, currentBufferSize);
	graph.prepareToPlay(currentSampleRate, currentBufferSize);

	var mData = monitorParams.getJSONData();
	for (auto& c : monitorOutChannels) monitorParams.removeControllable(c);
	monitorOutChannels.clear();

	int numChannels = graph.getMainBusNumOutputChannels();
	AudioChannelSet channelSet = graph.getChannelLayoutOfBus(false, 0);


	for (int i = 0; i < numChannels; ++i)
	{
		String channelName = AudioChannelSet::getChannelTypeName(channelSet.getTypeOfChannel(i));
		BoolParameter* b = monitorParams.addBoolParameter("Monitor Out : " + channelName, "If enabled, sends audio from this input directly to the output", i < selectedMonitorOutChannels.size());
		monitorOutChannels.add(b);
	}

	monitorParams.loadJSONData(mData);
	updateSelectedMonitorChannels();

	var inData = inputVolumesCC.getJSONData();
	for (auto& c : inputVolumes) inputVolumesCC.removeControllable(c);
	inputVolumes.clear();
	for (auto& c : channelVolumes) channelsCC.removeControllable(c);
	channelVolumes.clear();

	var outData = outputVolumesCC.getJSONData();
	for (auto& c : outputVolumes) outputVolumesCC.removeControllable(c);
	outputVolumes.clear();

	int numInputChannels = graph.getMainBusNumInputChannels();
	int numOutputChannels = graph.getMainBusNumOutputChannels();

	graph.disconnectNode(AUDIO_INPUTMIXER_GRAPH_ID);
	inputMixer->setPlayConfigDetails(graph.getMainBusNumInputChannels(), graph.getMainBusNumInputChannels(), currentSampleRate, currentBufferSize);

	graph.disconnectNode(AUDIO_OUTPUTMIXER_GRAPH_ID);
	outputMixer->setPlayConfigDetails(graph.getMainBusNumOutputChannels(), graph.getMainBusNumOutputChannels(), currentSampleRate, currentBufferSize);

	AudioChannelSet inputChannelSet = graph.getChannelLayoutOfBus(true, 0);
	for (int i = 0; i < numInputChannels; ++i)
	{
		String channelName = "Input " + String(i + 1);// AudioChannelSet::getChannelTypeName(inputChannelSet.getTypeOfChannel(i));
		FloatParameter* v = inputVolumesCC.addFloatParameter(channelName + " Gain", "Gain to apply to this input channel", 1, 0, 3);
		inputVolumes.add(v);

		FloatParameter* channelVolumeValue = channelsCC.addFloatParameter(channelName + " Volume", "Volume of this input channel", 0, 0, 1);
		channelVolumeValue->setControllableFeedbackOnly(true);
		channelVolumes.add(channelVolumeValue);

		graph.addConnection(AudioProcessorGraph::Connection({ AUDIO_INPUT_GRAPH_ID, i }, { AUDIO_INPUTMIXER_GRAPH_ID, i }));
	}
	inputVolumesCC.loadJSONData(inData);

	AudioChannelSet outputChannelSet = graph.getChannelLayoutOfBus(false, 0);
	for (int i = 0; i < numOutputChannels; ++i)
	{
		String channelName = "Output " + String(i + 1);
		FloatParameter* v = outputVolumesCC.addFloatParameter(channelName + " Gain", "Gain to apply to this input channel", 1, 0, 3);
		outputVolumes.add(v);

		graph.addConnection(AudioProcessorGraph::Connection({ AUDIO_OUTPUTMIXER_GRAPH_ID, i }, { AUDIO_OUTPUT_GRAPH_ID, i }));

	}
	outputVolumesCC.loadJSONData(outData);

	audioModuleListeners.call(&AudioModuleListener::audioSetupChanged);
	audioModuleListeners.call(&AudioModuleListener::monitorSetupChanged);

	setupPitchDetector();

	if (setup.outputDeviceName.isEmpty()) setWarningMessage("Module is not connected to an audio output");
	else clearWarning();

	graph.suspendProcessing(false);
	am.addAudioCallback(this);
	setPlayerActive(enabled->boolValue());
}

void AudioModule::captureOutputForAnalysis(const AudioBuffer<float>& buffer)
{
	const int numSamples = jmin(buffer.getNumSamples(), maxOutputAnalysisSamples);
	const int numChannels = buffer.getNumChannels();
	if (numSamples <= 0 || numChannels <= 0)
	{
		outputAnalysisSamples = 0;
		return;
	}

	const float* first = buffer.getReadPointer(0);
	for (int i = 0; i < numSamples; ++i)
		outputAnalysisBlock[i] = first[i];

	for (int channel = 1; channel < numChannels; ++channel)
	{
		const float* samples = buffer.getReadPointer(channel);
		for (int i = 0; i < numSamples; ++i)
			outputAnalysisBlock[i] += samples[i];
	}

	if (numChannels > 1)
	{
		const float scale = 1.0f / (float)numChannels;
		for (int i = 0; i < numSamples; ++i)
			outputAnalysisBlock[i] *= scale;
	}

	outputAnalysisSamples = numSamples;
}

void AudioModule::updateSelectedMonitorChannels()
{
	selectedMonitorOutChannels.clear();
	for (int i = 0; i < monitorOutChannels.size(); ++i)
	{
		if (monitorOutChannels[i]->boolValue())
		{
			selectedMonitorOutChannels.add(i);
		}
	}

	numActiveMonitorOutputs = selectedMonitorOutChannels.size();
}

bool AudioModule::isPitchOutputSource()
{
	return pitchDetectionSource != nullptr && (int)pitchDetectionSource->getValueData() == 1;
}

void AudioModule::setupPitchDetector()
{
	pitchDetector.reset();

	if (pitchDetectionMethod == nullptr) return;

	const int rate = (int)currentSampleRate;
	const int size = currentBufferSize;
	if (rate <= 0 || size <= 0) return;

	switch (pitchDetectionMethod->getValueDataAsEnum<PitchDetectionMethod>())
	{
	case NONE: break;
	case MPM: pitchDetector.reset(new PitchMPM(rate, size)); break;
	case YIN: pitchDetector.reset(new PitchYIN(rate, size)); break;
	}
}

void AudioModule::onControllableFeedbackUpdateInternal(ControllableContainer* cc, Controllable* c)
{
	Module::onControllableFeedbackUpdateInternal(cc, c);

	if (c->type == Controllable::BOOL && monitorOutChannels.indexOf((BoolParameter*)c) > -1)
	{
		updateSelectedMonitorChannels();
	}
	else if (c == pitchDetectionMethod)
	{
		graph.suspendProcessing(true);
		setupPitchDetector();
		graph.suspendProcessing(false);

	}
	else if (c == ltcFPS)
	{
		curLTCFPS = (double)ltcFPS->getValueData();
	}
	else if (c == ltcParamsCC.enabled)
	{
		if (!ltcParamsCC.enabled->boolValue())
		{
			ltcSamplesSinceLastFrame = 0;
			pendingLTCPlaying = false;
			ltcPlaying->setValue(false);
		}
	}
}

void AudioModule::onContainerParameterChangedInternal(Parameter* p)
{
	if (p == enabled)
	{
		setPlayerActive(enabled->boolValue());
		// Video layers may route through mpv CoreAudio (bypassing this graph).
		// Tell listeners so they can tear down / restore that AO on enable flips.
		audioModuleListeners.call(&AudioModuleListener::audioModuleEnabledChanged, this);
	}
}

var AudioModule::getJSONData(bool includeNonOverriden)
{
	var data = Module::getJSONData(includeNonOverriden);

	std::unique_ptr<XmlElement> xmlData(am.createStateXml());
	if (xmlData != nullptr)
	{
		data.getDynamicObject()->setProperty("audioSettings", xmlData->toString());
	}

	data.getDynamicObject()->setProperty("analyzer", analyzerManager.getJSONData());
	//data.getDynamicObject()->setProperty("monitorParams", monitorParams.getJSONData());
	//data.getDynamicObject()->setProperty("channelParams", channelParams.getJSONData());

	return data;
}

void AudioModule::loadJSONDataInternal(var data)
{
	if (data.getDynamicObject()->hasProperty("audioSettings"))
	{

		std::unique_ptr<XmlElement> elem = XmlDocument::parse(data.getProperty("audioSettings", ""));
		am.initialise(0, 2, elem.get(), true);
	}

	updateAudioSetup();



	Module::loadJSONDataInternal(data);


	analyzerManager.loadJSONData(data.getProperty("analyzer", var()));
	//monitorParams.loadJSONData(data.getProperty("monitorParams", var()));
	//channelParams.loadJSONData(data.getProperty("channelParams", var()));


	AudioDeviceManager::AudioDeviceSetup setup;
	am.getAudioDeviceSetup(setup);
	if (setup.outputDeviceName.isEmpty()) setWarningMessage("Module is not connected to an audio output");
	else clearWarning();
}

void AudioModule::audioDeviceIOCallbackWithContext(const float* const* inputChannelData,
	int numInputChannels,
	float* const* outputChannelData,
	int numOutputChannels,
	int numSamples,
	const AudioIODeviceCallbackContext& context)
{
	//DBG("audio callback");

	for (int i = 0; i < numOutputChannels; ++i) FloatVectorOperations::clear(outputChannelData[i], numSamples);

	if (!enabled->boolValue())
	{
		pendingLTCPlaying = false;
		return;
	}

	observedInputChannels.store(numInputChannels);

	if (numInputChannels > 0 && (buffer.getNumChannels() != numInputChannels || buffer.getNumSamples() != numSamples))
		buffer.setSize(numInputChannels, numSamples);

	float loudestInput = 0;

	for (int i = 0; i < numInputChannels; ++i)
	{
		if (inputChannelData == nullptr || inputChannelData[i] == nullptr)
			continue;

		const float inputChannelGain = i < inputVolumes.size() && inputVolumes[i] != nullptr ? inputVolumes[i]->floatValue() : 1;

		buffer.copyFromWithRamp(i, 0, inputChannelData[i], numSamples, 1, inputGain->floatValue() * inputChannelGain);
		const float detectedChannelVolume = buffer.getRMSLevel(i, 0, numSamples);
		if (i < channelVolumes.size() && channelVolumes[i] != nullptr)
			channelVolumes[i]->setValue(detectedChannelVolume);

		if (detectedChannelVolume > loudestInput)
			loudestInput = detectedChannelVolume;



		//Monitor
		if (monitorParams.enabled->boolValue())
		{
			for (int j = 0; j < numActiveMonitorOutputs; j++)
			{
				int outputIndex = selectedMonitorOutChannels[j];
				if (outputIndex >= numOutputChannels) continue;
				FloatVectorOperations::addWithMultiply(outputChannelData[outputIndex], inputChannelData[i], monitorVolume->floatValue() * inputChannelGain, numSamples);
			}
		}
	}

	detectedVolume->setValue(loudestInput);
	if (loudestInput > activityThreshold->floatValue())
		inActivityTrigger->trigger();

	// YIN reads past the end of one block. Keep a silent tail so that read stays inside this buffer.
	const int analysisSamples = (numInputChannels > 0 && buffer.getNumChannels() > 0 && buffer.getNumSamples() >= numSamples
		&& numSamples > 0 && numSamples * 2 <= maxOutputAnalysisSamples)
		? numSamples : 0;

	if (analysisSamples > 0)
	{
		// The device callback only carries the input channels enabled in the
		// hardware selector. One enabled channel is used as-is. Several are averaged.
		FloatVectorOperations::clear(inputAnalysisBlock, analysisSamples * 2);
		const float scale = 1.0f / (float)buffer.getNumChannels();
		for (int channel = 0; channel < buffer.getNumChannels(); ++channel)
			FloatVectorOperations::addWithMultiply(inputAnalysisBlock, buffer.getReadPointer(channel), scale, analysisSamples);
	}

	const float* pitchSamples = nullptr;
	int pitchSampleCount = 0;
	float pitchLevel = loudestInput;

	if (isPitchOutputSource())
	{
		// Same one-block delay as the output FFT: this callback reads the mix
		// captured after the previous block. YIN reads one extra block ahead.
		pitchLevel = 0;
		if (outputAnalysisSamples > 0 && outputAnalysisSamples * 2 <= maxOutputAnalysisSamples)
		{
			pitchSampleCount = outputAnalysisSamples;
			FloatVectorOperations::clear(outputAnalysisBlock + pitchSampleCount, pitchSampleCount);
			float sum = 0;
			for (int i = 0; i < pitchSampleCount; ++i)
				sum += outputAnalysisBlock[i] * outputAnalysisBlock[i];
			pitchLevel = std::sqrt(sum / (float)pitchSampleCount);
			pitchSamples = outputAnalysisBlock;
		}
	}
	else if (analysisSamples > 0)
	{
		pitchSamples = inputAnalysisBlock;
		pitchSampleCount = analysisSamples;
	}

	if (pitchDetector != nullptr)
	{
		if (pitchSamples != nullptr
			&& (int)pitchDetector->getBufferSize() == pitchSampleCount
			&& pitchLevel > activityThreshold->floatValue())
		{
			const float freq = pitchDetector->getPitch(pitchSamples);
			if (freq > 0)
			{
				frequency->setValue(freq);
				const int pitchNote = getNoteForFrequency(freq);
				pitch->setValue(pitchNote);
				note->setValueWithKey(MIDIManager::getNoteName(pitchNote, false));
				octave->setValue(floor(pitchNote / 12.0));
			}
			else if (!keepLastDetectedValues->boolValue())
			{
				frequency->setValue(0);
				pitch->setValue(0);
				note->setValueWithKey("-");
			}
		}
		else if (pitchLevel <= activityThreshold->floatValue() && !keepLastDetectedValues->boolValue())
		{
			frequency->setValue(0);
			pitch->setValue(0);
			note->setValueWithKey("-");
		}
	}

	// The sequence mix is rendered by the player callback after this one, so the
	// output analysis uses the block captured on the previous callback.
	analyzerManager.setAnalysisSampleRate((float)currentSampleRate);
	if (analyzerManager.isOutputSource())
	{
		if (outputAnalysisSamples > 0)
		{
			analyzerManager.process(outputAnalysisBlock, outputAnalysisSamples);
			outputAnalysisSamples = 0;
		}
	}
	else if (analysisSamples > 0)
		analyzerManager.process(inputAnalysisBlock, analysisSamples);

	if (numInputChannels > 0)
	{
		if (ltcParamsCC.enabled->boolValue())
		{
			int channel = ltcChannel->intValue() - 1;
			if (ltcDecoder != nullptr && channel >= 0 && channel < numInputChannels)
			{
				ltc_decoder_write_float(ltcDecoder.get(), (float*)inputChannelData[channel], numSamples, 0);

				bool hasLTC = false;
				LTCFrameExt frame;
				while (ltc_decoder_read(ltcDecoder.get(), &frame))
				{
					SMPTETimecode stime;
					ltc_frame_to_time(&stime, &frame.ltc, (ltcUseDate->boolValue() ? 1 : 0));

					double time = stime.days * 86400.0;
					const double ltcFrameRate = curLTCFPS.load();
					if (ltcFrameRate > 29.9 && ltcFrameRate < 30.0)
					{
						const int64_t nominalFrames = (static_cast<int64_t>(stime.hours) * 3600 + stime.mins * 60 + stime.secs) * 30 + stime.frame;
						time += frame.ltc.dfbit
							? TimecodeMath::toSeconds(stime.hours, stime.mins, stime.secs, stime.frame, 2)
							: static_cast<double>(nominalFrames) * 1001.0 / 30000.0;
					}
					else time += stime.hours * 3600 + stime.mins * 60 + stime.secs + stime.frame / ltcFrameRate;
					pendingLTCTime = time;
					++pendingLTCSerial;
					hasLTC = true;
				}

				if (!hasLTC)
				{
					ltcSamplesSinceLastFrame += numSamples;
					if (ltcSamplesSinceLastFrame >= currentSampleRate * 0.25)
						pendingLTCPlaying = false;
				}
				else
				{
					ltcSamplesSinceLastFrame = 0;
					pendingLTCPlaying = true;
				}
			}
			else pendingLTCPlaying = false;
		}
		else pendingLTCPlaying = false;
	}
	else pendingLTCPlaying = false;
}

void AudioModule::audioDeviceAboutToStart(AudioIODevice* device)
{
	ltcSamplesSinceLastFrame = 0;
	const double rate = device != nullptr ? device->getCurrentSampleRate() : currentSampleRate;
	currentSampleRate = rate;
	if (device != nullptr)
		currentBufferSize = device->getCurrentBufferSizeSamples();
	setupPitchDetector();
	ltcDecoder.reset(ltc_decoder_create(jmax(1, static_cast<int>(std::round(rate / curLTCFPS.load()))), 32));
}

void AudioModule::audioDeviceStopped()
{
	ltcSamplesSinceLastFrame = 0;
	pendingLTCPlaying = false;
}

void AudioModule::timerCallback()
{
	const uint64_t serial = pendingLTCSerial.load();
	if (serial != lastPublishedLTCSerial)
	{
		lastPublishedLTCSerial = serial;
		ltcTime->setValue(pendingLTCTime.load());
	}
	ltcPlaying->setValue(pendingLTCPlaying.load());

	if ((++inputEnsureTick % 25) == 0 && observedInputChannels.load() == 0)
		ensureActiveInputChannels();
}

void AudioModule::changeListenerCallback(ChangeBroadcaster*)
{
	// The device manager notifies before the new setup is applied. Read it on
	// the next turn, when the chosen microphone is actually open.
	if (ensuringInputChannel)
		return;

	ensuringInputChannel = true;
	WeakReference<ControllableContainer> safeThis(this);
	MessageManager::callAsync([safeThis]()
	{
		auto* module = dynamic_cast<AudioModule*>(safeThis.get());
		if (module == nullptr)
			return;

		module->ensuringInputChannel = false;
		module->keepInputWhileOutputChanges();
		module->ensureActiveInputChannels();
		module->updateAudioSetup();
	});
}

void AudioModule::keepInputWhileOutputChanges()
{
	AudioDeviceManager::AudioDeviceSetup setup;
	am.getAudioDeviceSetup(setup);

	const bool outputChanged = setup.outputDeviceName != heldOutputDevice;
	const bool inputDrifted = setup.inputDeviceName != heldInputDevice;
	const bool inputChannelsCleared = heldInputChannels.countNumberOfSetBits() > 0
		&& setup.inputChannels.countNumberOfSetBits() == 0;

	// Also keep a blank input. An output such as BlackHole has the same name as
	// an input, and the device list would otherwise select that input and ask
	// macOS for the microphone.
	if (haveHeldRouting && outputChanged && (inputDrifted || inputChannelsCleared))
	{
		auto restored = setup;
		restored.inputDeviceName = heldInputDevice;
		restored.inputChannels = heldInputChannels;
		if (heldInputDevice.isEmpty())
			restored.inputChannels.clear();
		restored.useDefaultInputChannels = false;

		ensuringInputChannel = true;
		const String error = am.setAudioDeviceSetup(restored, true);
		if (error.isNotEmpty())
		{
			am.setAudioDeviceSetup(setup, true);
			NLOGWARNING(niceName, "Could not keep input \"" + heldInputDevice + "\" with this output: " + error);
		}
		else
		{
			am.getAudioDeviceSetup(setup);
			const String kept = setup.inputDeviceName.isEmpty() ? "none" : setup.inputDeviceName;
			NLOG(niceName, "Kept input on " << kept << " while the output changed");
		}
		ensuringInputChannel = false;
	}

	heldOutputDevice = setup.outputDeviceName;
	heldInputDevice = setup.inputDeviceName;
	heldInputChannels = setup.inputChannels;
	haveHeldRouting = true;
}

void AudioModule::ensureActiveInputChannels()
{
	if (ensuringInputChannel)
		return;

	AudioDeviceManager::AudioDeviceSetup setup;
	am.getAudioDeviceSetup(setup);
	if (setup.inputDeviceName.isEmpty())
	{
		lastEnsuredInputDevice.clear();
		inputEnsureAttempts = 0;
		micPermissionRequestInFlight = false;
		inputOpenedWithPermission = false;
		return;
	}

	if (setup.inputDeviceName != lastEnsuredInputDevice)
	{
		lastEnsuredInputDevice = setup.inputDeviceName;
		inputEnsureAttempts = 0;
		inputOpenedWithPermission = false;
	}

	if (micPermissionRequestInFlight)
		return;

#if JUCE_MAC
	// AVFoundation's permission status does not follow the CoreAudio input
	// this module actually opens. A denied status here still leaves the
	// System Settings switch on, so always open the selected input afterwards.
	micPermissionRequestInFlight = true;
	WeakReference<ControllableContainer> safeThis(this);
	SpeechBridge::requestMicrophoneAccess([safeThis](bool)
	{
		auto* module = dynamic_cast<AudioModule*>(safeThis.get());
		if (module == nullptr)
			return;

		module->micPermissionRequestInFlight = false;
		module->openSelectedInputChannels();
	});
#else
	openSelectedInputChannels();
#endif
}

void AudioModule::openSelectedInputChannels()
{
	if (ensuringInputChannel)
		return;

	AudioDeviceManager::AudioDeviceSetup setup;
	am.getAudioDeviceSetup(setup);
	if (setup.inputDeviceName.isEmpty())
		return;

	int activeChannels = 0;
	if (auto* device = am.getCurrentAudioDevice())
		activeChannels = device->getActiveInputChannels().countNumberOfSetBits();

	// Leave a selection the user already made alone. Analysis follows those
	// channels: one stays that channel, several become a mix of just those.
	if (activeChannels > 0)
	{
		inputOpenedWithPermission = true;
		return;
	}

	if (inputEnsureAttempts >= 3)
		return;

	// Choosing an input keeps the startup default of zero channels, so the
	// callback runs for playback while the microphone buffer stays empty.
	// Re-open the channels already chosen in the setup. If none are chosen,
	// enable only the first input instead of every channel on the device.
	setup.useDefaultInputChannels = false;
	if (setup.inputChannels.countNumberOfSetBits() == 0)
		setup.inputChannels.setBit(0, true);

	++inputEnsureAttempts;
	ensuringInputChannel = true;
	const String error = am.setAudioDeviceSetup(setup, true);
	ensuringInputChannel = false;

	activeChannels = 0;
	if (auto* device = am.getCurrentAudioDevice())
		activeChannels = device->getActiveInputChannels().countNumberOfSetBits();

	inputOpenedWithPermission = error.isEmpty() && activeChannels > 0;
	if (error.isNotEmpty())
		NLOGWARNING(niceName, "Could not open the microphone: " + error);
	else if (inputOpenedWithPermission)
		NLOG(niceName, "Microphone input open, " << activeChannels << (activeChannels == 1 ? " channel" : " channels"));
}

void AudioModule::itemAdded(FFTAnalyzer* item)
{
	fftCC.addParameter(item->value);
}

void AudioModule::itemsAdded(Array<FFTAnalyzer*> items)
{
	for (auto& item : items) fftCC.addParameter(item->value);
}

void AudioModule::itemRemoved(FFTAnalyzer* item)
{
	fftCC.removeControllable(item->value);
}

void AudioModule::itemsRemoved(Array<FFTAnalyzer*> items)
{
	for (auto& item : items) fftCC.removeControllable(item->value);
}


int AudioModule::getNoteForFrequency(float freq)
{
	return (int)(69 + 12 * log2(freq / 440)); //A = 440
}

AudioModuleHardwareSettings::AudioModuleHardwareSettings(AudioDeviceManager* am) :
	ControllableContainer("Hardware Settings"),
	am(am)
{
}

InspectableEditor* AudioModuleHardwareSettings::getEditorInternal(bool isRoot, Array<Inspectable*> inspectables)
{
	return new AudioModuleHardwareEditor(this, isRoot);
}



// MIXER


MixerProcessor::MixerProcessor(AudioModule* m, bool isInput) :
	AudioProcessor(),
	audioModule(m),
	isInput(isInput)
{
	gains = isInput ? &audioModule->inputVolumes : &audioModule->outputVolumes;
}

void MixerProcessor::prepareToPlay(double sampleRate, int maximumExpectedSamplesPerBlock)
{
}

void MixerProcessor::releaseResources()
{

}

void MixerProcessor::processBlock(AudioBuffer<float>& buffer, MidiBuffer& midiMessages)
{
	prevGains.resize(gains->size());

	for (int i = 0; i < buffer.getNumChannels() && i < gains->size(); i++)
	{
		float newGain = gains->getUnchecked(i)->floatValue();
		buffer.applyGainRamp(i, 0, buffer.getNumSamples(), prevGains[i], newGain);
		prevGains.set(i, newGain);
	}

	if (!isInput && audioModule != nullptr)
		audioModule->captureOutputForAnalysis(buffer);
}

double MixerProcessor::getTailLengthSeconds() const
{
	return 0.0;
}

bool MixerProcessor::acceptsMidi() const
{
	return false;
}

bool MixerProcessor::producesMidi() const
{
	return false;
}

AudioProcessorEditor* MixerProcessor::createEditor()
{
	return nullptr;
}

bool MixerProcessor::hasEditor() const
{
	return false;
}

int MixerProcessor::getNumPrograms()
{
	return 0;
}

int MixerProcessor::getCurrentProgram()
{
	return 0;
}

void MixerProcessor::setCurrentProgram(int index)
{
}

const String MixerProcessor::getProgramName(int index)
{
	return String();
}

void MixerProcessor::changeProgramName(int index, const String& newName)
{
}

void MixerProcessor::getStateInformation(juce::MemoryBlock& destData)
{
}

void MixerProcessor::setStateInformation(const void* data, int sizeInBytes)
{
}
