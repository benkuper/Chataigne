/*
  ==============================================================================

    Sequence.h
    Created: 28 Oct 2016 8:13:19pm
    Author:  bkupe

  ==============================================================================
*/

#pragma once

#include <atomic>
#include "Module/ModuleIncludes.h"

class ChataigneAudioLayer;

class AudioModule;
class MTCSender;
class MIDIDeviceParameter;
class LTCAudioSender;
namespace CompositionRenderer { class SharedTextureOutput; }

class ChataigneSequence :
	public Sequence,
	public SequenceLayerManager::ManagerListener,
	public ChataigneAudioLayerListener,
	public MTCReceiver::MTCListener,
	public AudioModule::AudioModuleListener
{
public:
	ChataigneSequence();
	virtual ~ChataigneSequence();

	AudioModule * masterAudioModule;
	ChataigneAudioLayer* masterAudioLayer;
	BoolParameter* recordMode;
	FloatParameter* prevCueSafeTime;

	MIDIDeviceParameter* midiSyncDevice;
	std::unique_ptr<MTCSender> mtcSender;
	std::unique_ptr<MTCReceiver> mtcReceiver;
	std::atomic<bool> applyingIncomingMTC{ false };
	EnumParameter* mtcFPS;
	BoolParameter* resetTimeOnMTCStopped;

	AudioModule* ltcAudioModule;
	TargetParameter* ltcModuleTarget;
	FloatParameter* ltcSyncTolerance;
	enum LTCOutOfRangeMode { DO_NOTHING, JUMP_TO_CLOSEST, JUMP_TO_START, JUMP_TO_END };
	EnumParameter* ltcOutOfRangeMode;
	enum LTCSyncMode { RECEIVE, SEND, BOTH};
	EnumParameter* ltcMode;
	EnumParameter* ltcSendFPS;
	IntParameter* ltcOutputChannel;
	std::unique_ptr<LTCAudioSender> ltcSender;

	FloatParameter* syncOffset;
	BoolParameter* reverseOffset;

	BoolParameter* spoutOutput;
	StringParameter* spoutName;
	IntParameter* spoutWidth;
	IntParameter* spoutHeight;
	std::unique_ptr<CompositionRenderer::SharedTextureOutput> sharedTextureOutput;
	void updateSharedTextureOutput();

	virtual void clearItem() override;

	void setMasterAudioModule(AudioModule * module);
	void audioModuleWillBeDestroyed(AudioModule* module) override;

	void updateTargetAudioLayer(ChataigneAudioLayer* excludeLayer = nullptr);
	void setMasterAudioLayer(ChataigneAudioLayer* layer);

	void targetAudioModuleChanged(ChataigneAudioLayer* layer) override;

	void itemAdded(SequenceLayer* layer) override;
	void itemsAdded(Array<SequenceLayer*> layers) override;
	void itemRemoved(SequenceLayer* layer) override;
	void itemsRemoved(Array<SequenceLayer*> layers) override;
	void itemsReordered() override;
	void evaluateCVValues();
	void fileLoaded() override;
	bool evaluatingCVValues = false;
	CriticalSection cvValuesEvaluationLock;

	void checkForNewAudioLayer(SequenceLayer* layer, bool showMenuIfNoAudioModule = true);
	
    virtual bool timeIsDrivenByAudio() override;

	void addNewMappingLayerFromValues(Array<Point<float>> keys);

	void updateLayersSnapKeys();

	void setupMidiSyncDevices();

	void setLTCAudioModule(AudioModule* am);
	void updateLTCSender();

	virtual void onContainerParameterChangedInternal(Parameter *) override;
	virtual void onControllableStateChanged(Controllable* c) override;


	virtual void onContainerTriggerTriggered(Trigger *) override;
	virtual void onExternalParameterValueChanged(Parameter *) override;

	virtual void mtcStarted() override;
	virtual void mtcStopped() override;
	virtual void mtcTimeUpdated(bool isFullFrame) override;

	JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ChataigneSequence)
};
