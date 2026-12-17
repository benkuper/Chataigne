/*
  ==============================================================================

	AudioModule.h
	Created: 6 Feb 2017 8:46:11pm
	Author:  Ben

  ==============================================================================
*/

#pragma once

#include <atomic>

#define AUDIO_INPUT_GRAPH_ID AudioProcessorGraph::NodeID(1)
#define AUDIO_OUTPUT_GRAPH_ID AudioProcessorGraph::NodeID(2)
#define AUDIO_INPUTMIXER_GRAPH_ID AudioProcessorGraph::NodeID(3)
#define AUDIO_OUTPUTMIXER_GRAPH_ID AudioProcessorGraph::NodeID(4)

class AudioModuleHardwareSettings :
	public ControllableContainer
{
public:
	AudioModuleHardwareSettings(AudioDeviceManager* am);
	~AudioModuleHardwareSettings() {}
	AudioDeviceManager* am;

	InspectableEditor* getEditorInternal(bool isRoot, Array<Inspectable*> inspectables = Array<Inspectable*>()) override;
};

class AudioModule;

class MixerProcessor :
	public AudioProcessor
{
public:
	MixerProcessor(AudioModule* audioModule, bool isInput);

	AudioModule* audioModule;
	bool isInput;
	Array<FloatParameter*>* gains;
	Array<float> prevGains;

	// Hérité via AudioProcessor
	virtual const String getName() const override { return "Mixer"; }
	virtual void prepareToPlay(double sampleRate, int maximumExpectedSamplesPerBlock) override;
	virtual void releaseResources() override;
	virtual void processBlock(AudioBuffer<float>& buffer, MidiBuffer& midiMessages) override;
	virtual double getTailLengthSeconds() const override;
	virtual bool acceptsMidi() const override;
	virtual bool producesMidi() const override;
	virtual AudioProcessorEditor* createEditor() override;
	virtual bool hasEditor() const override;
	virtual int getNumPrograms() override;
	virtual int getCurrentProgram() override;
	virtual void setCurrentProgram(int index) override;
	virtual const String getProgramName(int index) override;
	virtual void changeProgramName(int index, const String& newName) override;
	virtual void getStateInformation(juce::MemoryBlock& destData) override;
	virtual void setStateInformation(const void* data, int sizeInBytes) override;
};

class AudioModule :
	public Module,
	public AudioIODeviceCallback,
	public ChangeListener,
	public Timer,
	public FFTAnalyzerManager::ManagerListener
{
public:
	AudioModule(const String& name = "Sound Card");
	~AudioModule();

	AudioModuleHardwareSettings hs;
	AudioDeviceManager am;
	AudioProcessorPlayer player;
	AudioProcessorGraph graph;
	bool playerCallbackRegistered;
	bool ensuringInputChannel = false;
	juce::String lastEnsuredInputDevice;
	juce::String heldInputDevice;
	juce::String heldOutputDevice;
	juce::BigInteger heldInputChannels;
	bool haveHeldRouting = false;
	int inputEnsureAttempts = 0;
	int inputEnsureTick = 0;
	std::atomic<int> observedInputChannels { -1 };

	MixerProcessor* inputMixer;
	MixerProcessor* outputMixer;

	double currentSampleRate;
	int currentBufferSize;

	BoolParameter* keepLastDetectedValues;

	int uidIncrement;

	const int analysisSamples = 1024;
	int curBufferIndex;
	AudioBuffer<float> buffer;

	//Parameters
	FloatParameter* inputGain;
	FloatParameter* activityThreshold;
	FloatParameter* outVolume;

	ControllableContainer inputVolumesCC;
	Array<FloatParameter*> inputVolumes;
	ControllableContainer outputVolumesCC;
	Array<FloatParameter*> outputVolumes;

	EnablingControllableContainer monitorParams;
	FloatParameter* monitorVolume;
	Array<BoolParameter*> monitorOutChannels;
	Array<int> selectedMonitorOutChannels;
	int numActiveMonitorOutputs;

	enum PitchDetectionMethod { NONE, MPM, YIN };
	EnumParameter* pitchDetectionMethod;
	EnumParameter* pitchDetectionSource;
	bool isPitchOutputSource();

	//Values
	FloatParameter* detectedVolume;
	ControllableContainer channelsCC;
	Array<FloatParameter*> channelVolumes;

	ControllableContainer noteCC;
	FloatParameter* frequency;
	IntParameter* pitch;
	EnumParameter* note;
	IntParameter* octave;

	ControllableContainer fftCC;

	EnablingControllableContainer ltcParamsCC;
	EnumParameter* ltcFPS;
	std::atomic<double> curLTCFPS; //avoid accessing enum in audio thread
	IntParameter* ltcChannel;
	BoolParameter* ltcUseDate;

	ControllableContainer ltcCC;
	BoolParameter* ltcPlaying;
	FloatParameter* ltcTime;
	std::atomic<int64_t> ltcSamplesSinceLastFrame;
	std::atomic<double> pendingLTCTime{ 0.0 };
	std::atomic<bool> pendingLTCPlaying{ false };
	std::atomic<uint64_t> pendingLTCSerial{ 0 };
	uint64_t lastPublishedLTCSerial = 0;

	FFTAnalyzerManager analyzerManager;

	std::unique_ptr<PitchDetector> pitchDetector;
	std::unique_ptr<LTCDecoder> ltcDecoder;

	void initSetup();
	void setPlayerActive(bool shouldBeActive);

	virtual void updateAudioSetup();
	void updateSelectedMonitorChannels();
	void captureOutputForAnalysis(const juce::AudioBuffer<float>& buffer);
	void ensureActiveInputChannels();
	void openSelectedInputChannels();
	void keepInputWhileOutputChanges();
	bool micPermissionRequestInFlight = false;
	bool inputOpenedWithPermission = false;

	static constexpr int maxOutputAnalysisSamples = 8192;
	float outputAnalysisBlock[maxOutputAnalysisSamples];
	float inputAnalysisBlock[maxOutputAnalysisSamples];
	int outputAnalysisSamples = 0;

	void setupPitchDetector();

	void onControllableFeedbackUpdateInternal(ControllableContainer* cc, Controllable* c) override;
	void onContainerParameterChangedInternal(Parameter* p) override;


	var getJSONData(bool includeNonOverriden = false) override;
	void loadJSONDataInternal(var data) override;

	// Inherited via AudioIODeviceCallback
	virtual void audioDeviceIOCallbackWithContext(const float* const* inputChannelData,
		int numInputChannels,
		float* const* outputChannelData,
		int numOutputChannels,
		int numSamples,
		const AudioIODeviceCallbackContext& context) override;

	virtual void audioDeviceAboutToStart(AudioIODevice* device) override;
	virtual void audioDeviceStopped() override;
	void timerCallback() override;

	// Inherited via ChangeListener
	virtual void changeListenerCallback(ChangeBroadcaster* source) override;


	void itemAdded(FFTAnalyzer* item) override;
	void itemsAdded(Array<FFTAnalyzer*> items) override;
	void itemRemoved(FFTAnalyzer* item) override;
	void itemsRemoved(Array<FFTAnalyzer*> items) override;


	static AudioModule* create() { return new AudioModule(); }
	virtual String getDefaultTypeString() const override { return AudioModule::getTypeStringStatic(); }
	static String getTypeStringStatic() { return "Sound Card"; }

	class AudioModuleListener
	{
	public:
		virtual ~AudioModuleListener() {}
		virtual void audioModuleWillBeDestroyed(AudioModule*) {}
		virtual void audioModuleEnabledChanged(AudioModule*) {}
		virtual void monitorSetupChanged() {}
		virtual void audioSetupChanged() {}
	};

	ListenerList<AudioModuleListener> audioModuleListeners;
	void addAudioModuleListener(AudioModuleListener* newListener) { audioModuleListeners.add(newListener); }
	void removeAudioModuleListener(AudioModuleListener* listener) { audioModuleListeners.remove(listener); }




private:
	int getNoteForFrequency(float freq);

	JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(AudioModule)
};
