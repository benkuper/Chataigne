/*
  ==============================================================================

	Sequence.cpp
	Created: 28 Oct 2016 8:13:19pm
	Author:  bkupe

  ==============================================================================
*/

#include "TimeMachine/TimeMachineIncludes.h"
#include "ChataigneSequence.h"
#include "Common/LTC/LTCAudioGenerator.h"

namespace
{
class ChataigneSequenceBlockLayer : public SequenceBlockLayer
{
public:
	using SequenceBlockLayer::SequenceBlockLayer;

	void sequenceCurrentTimeChanged(Sequence*, float, bool) override
	{
		updateCurrentBlock();
		if (isClearing || !enabled->boolValue() || !sequence->enabled->boolValue()) return;

		const ScopedLock lock(blockLock);
		if (currentBlock == nullptr || currentBlockRef.wasObjectDeleted()) return;
		Sequence* child = currentBlock->getTargetSequence();
		if (child == nullptr || child == sequence) return;

		const double time = currentBlock->getRelativeTime(sequence->currentTime->floatValue(), true)
			+ currentBlock->sequenceStartOffset->floatValue();
		if (!sequence->isPlaying->boolValue())
		{
			child->setCurrentTime(time, true, true);
			return;
		}

		// Parent and child clocks can differ by a frame between updates. Seeking
		// backward for every tiny difference repeatedly restarts child audio (#292).
		const double tolerance = jmax(0.005, 2.0 / jmax(1, sequence->fps->intValue()));
		if (sequence->isSeeking || !child->isPlaying->boolValue()
			|| time + tolerance < child->currentTime->doubleValue())
		{
			child->setCurrentTime(time, true, true);
			child->playTrigger->trigger();
		}
	}

	static SequenceBlockLayer* create(Sequence* sequence, var params)
	{
		return new ChataigneSequenceBlockLayer(sequence, params);
	}
};
}

class LTCAudioSender : public AudioIODeviceCallback
{
public:
	~LTCAudioSender() override { setDeviceManager(nullptr, nullptr); }

	void setDeviceManager(AudioDeviceManager* newManager, BoolParameter* newEnabledParameter)
	{
		if (manager == newManager) return;
		if (manager != nullptr) manager->removeAudioCallback(this);
		manager = newManager;
		moduleEnabled = newEnabledParameter;
		wasOutputActive = false;
		if (manager != nullptr) manager->addAudioCallback(this);
	}

	void setPositionSnapshot(double position) { startPosition = position; }

	void configure(int newRate, int newChannel, double position, double newSpeed, bool newPlaying)
	{
		rate = newRate;
		channel = newChannel;
		startPosition = position;
		speed = newSpeed;
		playing = newPlaying;
		++transportSerial;
	}

	void audioDeviceAboutToStart(AudioIODevice* device) override
	{
		const double sampleRate = device != nullptr ? device->getCurrentSampleRate() : 0.0;
		generator.prepare(sampleRate, rate.load());
		seenTransportSerial = 0;
		wasOutputActive = false;
	}

	void audioDeviceStopped() override { seenTransportSerial = 0; wasOutputActive = false; }

	void audioDeviceIOCallbackWithContext(const float* const*, int, float* const* outputs,
		int numOutputs, int numSamples, const AudioIODeviceCallbackContext&) override
	{
		for (int i = 0; i < numOutputs; ++i)
			if (outputs[i] != nullptr) FloatVectorOperations::clear(outputs[i], numSamples);

		const uint64_t serial = transportSerial.load();
		if (serial != seenTransportSerial)
		{
			generator.setRate(rate.load());
			generator.reset(startPosition.load());
			seenTransportSerial = serial;
		}

		const int output = channel.load() - 1;
		const bool active = playing.load() && moduleEnabled != nullptr && moduleEnabled->boolValue()
			&& output >= 0 && output < numOutputs && outputs[output] != nullptr;
		if (!active)
		{
			wasOutputActive = false;
			return;
		}
		if (!wasOutputActive) generator.reset(startPosition.load());
		wasOutputActive = true;
		generator.render(outputs[output], numSamples, speed.load());
	}

private:
	AudioDeviceManager* manager = nullptr;
	BoolParameter* moduleEnabled = nullptr;
	LTCAudioGenerator generator;
	std::atomic<int> rate{ LTC_TV_525_60 };
	std::atomic<int> channel{ 1 };
	std::atomic<double> startPosition{ 0.0 };
	std::atomic<double> speed{ 1.0 };
	std::atomic<bool> playing{ false };
	std::atomic<uint64_t> transportSerial{ 1 };
	uint64_t seenTransportSerial = 0;
	bool wasOutputActive = false;
};

ChataigneSequence::ChataigneSequence() :
	Sequence(),
	masterAudioModule(nullptr),
	masterAudioLayer(nullptr),
	ltcAudioModule(nullptr),
	mtcFPS(nullptr)
{
	recordMode = addBoolParameter("Record", "Record armed sequence layers during playback", false);
	recordMode->isSavable = false;

	prevCueSafeTime = addFloatParameter("Prev Cue Safe Time", "Within this many seconds after a cue, Prev Cue skips that cue and goes to the one before it.", 0.5, 0);
	prevCueSafeTime->defaultUI = FloatParameter::TIME;
	prevCue->setAttribute("description", "Jump to the previous cue, skipping the cue you just passed within Prev Cue Safe Time.");

	midiSyncDevice = new MIDIDeviceParameter("Sync Devices", "MIDI Devices to send and/or receive MTC to sync the sequence with external systems.");
	midiSyncDevice->canBeDisabledByUser = true;
	midiSyncDevice->enabled = false;
	addParameter(midiSyncDevice);

	mtcFPS = addEnumParameter("MTC Framerate", "The framerate at which the MTC is sent");
	mtcFPS->addOption("30", MidiMessage::fps30)->addOption("30 drop", MidiMessage::fps30drop)->addOption("25", MidiMessage::fps25)->addOption("24", MidiMessage::fps24);


	ltcModuleTarget = addTargetParameter("LTC Sync Module", "Choose an Audio Module to use as LTC Sync for this sequence", ModuleManager::getInstance(), false);
	ltcModuleTarget->canBeDisabledByUser = true;
	ltcModuleTarget->targetType = TargetParameter::CONTAINER;
	ltcModuleTarget->maxDefaultSearchLevel = 0;
	ltcSyncTolerance = addFloatParameter("LTC Sync Tolerance", "The maximum time difference (in seconds) allowed between the LTC time and the sequence time before a jump is made", 0.25f, 0.05f, 1.0f);
	ltcOutOfRangeMode = addEnumParameter("LTC Out of Range Mode", "Behavior when LTC time is out of the sequence time range");
	ltcOutOfRangeMode->addOption("Do Nothing", DO_NOTHING)->addOption("Jump to Closest", JUMP_TO_CLOSEST)->addOption("Jump to 0", JUMP_TO_START)->addOption("Jump to End", JUMP_TO_END);
	ltcMode = addEnumParameter("LTC Mode", "Either receiving or sending LTC");
	ltcMode->addOption("Receive", RECEIVE)->addOption("Send", SEND)->addOption("Both", BOTH);
	ltcSendFPS = addEnumParameter("Send FPS", "The framerate to use to send LTC");
	ltcSendFPS->addOption("24", LTC_TV_FILM_24)->addOption("25", LTC_TV_625_50)->addOption("29.97 drop", LTCAudioGenerator::fps2997Drop)->addOption("30 (525_60)", LTC_TV_525_60)->addOption("30 (1125_60)", LTC_TV_1125_60);
	ltcSendFPS->setDefaultValue("30 (525_60)", true);
	ltcOutputChannel = addIntParameter("LTC Output Channel", "Output channel on the selected Sound Card (1 is its first active output). Use a dedicated output for LTC.", 1, 1, 64);

	syncOffset = addFloatParameter("Sync Offset", "The time to offset when sending and receiving", 0, 0);
	syncOffset->defaultUI = FloatParameter::TIME;
	reverseOffset = addBoolParameter("Reverse Offset", "This allows negative offset", false);

	spoutOutput = addBoolParameter("Spout Output", "Publish this sequence as a Spout texture on Windows (Syphon on macOS)", false);
	spoutName = addStringParameter("Spout Name", "Shared texture sender name", "Chataigne - Sequence");
	spoutWidth = addIntParameter("Spout Width", "Shared texture width", 1280, 16, 8192);
	spoutHeight = addIntParameter("Spout Height", "Shared texture height", 720, 16, 8192);
	sharedTextureOutput.reset(new CompositionRenderer::SharedTextureOutput(this, nullptr));
	updateSharedTextureOutput();
	resetTimeOnMTCStopped = addBoolParameter("Reset on MTC Stop", "If checked, sequence will stop and reset time when MTC doesn't send data anymore. If not checked, sequence will just keep its current time", false);
	ltcSender.reset(new LTCAudioSender());



	std::function<bool(ControllableContainer*)> typeCheckFunc = [](ControllableContainer* cc) { return dynamic_cast<AudioModule*>(cc) != nullptr; };
	ltcModuleTarget->defaultContainerTypeCheckFunc = typeCheckFunc;

	layerManager->factory.defs.add(SequenceLayerManager::LayerDefinition::createDef("", "Trigger", &ChataigneTriggerLayer::create, this));
	layerManager->factory.defs.add(SequenceLayerManager::LayerDefinition::createDef("", Mapping1DLayer::getTypeStringStatic(), &Mapping1DLayer::create, this));
	layerManager->factory.defs.add(SequenceLayerManager::LayerDefinition::createDef("", Mapping2DLayer::getTypeStringStatic(), &Mapping2DLayer::create, this));
	layerManager->factory.defs.add(SequenceLayerManager::LayerDefinition::createDef("", "Audio", &ChataigneAudioLayer::create, this, true));
	layerManager->factory.defs.add(SequenceLayerManager::LayerDefinition::createDef("", "Video", &ChataigneVideoLayer::create, this, false, true));
	layerManager->factory.defs.add(SequenceLayerManager::LayerDefinition::createDef("", ColorMappingLayer::getTypeStringStatic(), &ColorMappingLayer::create, this));
	layerManager->factory.defs.add(SequenceLayerManager::LayerDefinition::createDef("", CVValuesLayer::getTypeStringStatic(), &CVValuesLayer::create, this));
	layerManager->factory.defs.add(SequenceLayerManager::LayerDefinition::createDef("", "Sequences", &ChataigneSequenceBlockLayer::create, this)->addParam("manager", ChataigneSequenceManager::getInstance()->getControlAddress()));

	layerManager->addBaseManagerListener(this);

	std::function<TimeCue* (float, TimeCueManager*)> customCreateCueFunc = [](float t, TimeCueManager* m) { return new ChataigneCue(t, m); };
	cueManager->customCreateCueFunc = customCreateCueFunc;

	ChataigneSequenceManager::getInstance()->snapKeysToFrames->addParameterListener(this);
}

ChataigneSequence::~ChataigneSequence()
{
	if (ChataigneSequenceManager::getInstanceWithoutCreating())
	{
		ChataigneSequenceManager::getInstance()->snapKeysToFrames->removeParameterListener(this);
	}
	clearItem();
}

void ChataigneSequence::updateSharedTextureOutput()
{
	if (sharedTextureOutput != nullptr)
		sharedTextureOutput->configure(spoutOutput->boolValue(), spoutName->stringValue(), spoutWidth->intValue(), spoutHeight->intValue());
}

void ChataigneSequence::clearItem()
{
	setLTCAudioModule(nullptr);
	sharedTextureOutput.reset();

	// Stop the playback thread before destroying layers. Layers are
	// SequenceListeners; async time/play callbacks must not land on them mid-delete.
	if (isPlaying != nullptr && isPlaying->boolValue())
		isPlaying->setValue(false);
	stopThread(500);

	BaseItem::clearItem();

	// Tear down layers while this derived object is still fully alive.
	// Otherwise ~Sequence destroys layerManager after ManagerListener is gone,
	// and BaseManager::clear still notifies itemRemoved → use-after-free.
	if (layerManager != nullptr)
	{
		layerManager->removeBaseManagerListener(this);
		if (layerManager->items.size() > 0)
		{
			// SequenceLayer::~SequenceLayer skips removeSequenceListener when
			// isClearing (needed for late ~Sequence member teardown, after
			// sequenceListeners is already destroyed). Unregister explicitly
			// here so setMasterAudioModule / other notifies cannot UAF.
			for (auto* layer : layerManager->items)
				removeSequenceListener(layer);

			layerManager->clear();
		}
	}

	setMasterAudioLayer(nullptr);
	Sequence::clearItem();
}

void ChataigneSequence::setMasterAudioModule(AudioModule* module)
{
	if (module != nullptr && module->isBeingDestroyed) module = nullptr;
	if (masterAudioModule == module) return;

	if (masterAudioModule != nullptr)
	{
		masterAudioModule->enabled->removeParameterListener(this);
		if (masterAudioModule != ltcAudioModule) masterAudioModule->removeAudioModuleListener(this);
	}

	masterAudioModule = module;

	if (masterAudioModule != nullptr)
	{
		masterAudioModule->addAudioModuleListener(this);
		masterAudioModule->enabled->addParameterListener(this);
		setAudioDeviceManager(&masterAudioModule->am);
	}
	else
	{
		setAudioDeviceManager(nullptr);
	}


	sequenceListeners.call(&SequenceListener::sequenceMasterAudioModuleChanged, this);
}

void ChataigneSequence::audioModuleWillBeDestroyed(AudioModule* module)
{
	if (ltcAudioModule == module) setLTCAudioModule(nullptr);
	if (masterAudioModule == module) setMasterAudioModule(nullptr);
}

void ChataigneSequence::updateTargetAudioLayer(ChataigneAudioLayer* excludeLayer)
{
	if (masterAudioLayer == nullptr)
	{
		for (auto& i : layerManager->items)
		{
			if (i == excludeLayer) continue;
			ChataigneAudioLayer* a = dynamic_cast<ChataigneAudioLayer*>(i);
			if (a != nullptr && a->audioModule != nullptr)
			{
				setMasterAudioLayer(a);
				return;
			}
		}

		setMasterAudioLayer(nullptr);
	}
	else
	{
		if (masterAudioLayer->audioModule == nullptr)
		{
			//DBG("master is not null but has no audioModule, setting master to null and searching");
			masterAudioLayer = nullptr;
			updateTargetAudioLayer();
		}
		else
		{
			//DBG("master has changed its module");
			setMasterAudioLayer(masterAudioLayer); //force refresh
		}
	}
}

void ChataigneSequence::setMasterAudioLayer(ChataigneAudioLayer* layer)
{
	masterAudioLayer = layer;
	setMasterAudioModule(masterAudioLayer != nullptr ? masterAudioLayer->audioModule : nullptr);
}

void ChataigneSequence::targetAudioModuleChanged(ChataigneAudioLayer* layer)
{
	updateTargetAudioLayer();
}

void ChataigneSequence::itemAdded(SequenceLayer* layer)
{
	checkForNewAudioLayer(layer, true);
}

void ChataigneSequence::itemsAdded(Array<SequenceLayer*> layers)
{
	int showMenu = true;
	for (auto& l : layers)
	{
		checkForNewAudioLayer(l, showMenu);
		showMenu = false;
	}
}

void ChataigneSequence::itemRemoved(SequenceLayer* layer)
{
	ChataigneAudioLayer* a = dynamic_cast<ChataigneAudioLayer*>(layer);
	if (a != nullptr)
	{
		a->removeAudioLayerListener(this);
		if (masterAudioLayer == a)
		{
			masterAudioLayer = nullptr;
			updateTargetAudioLayer(a);
		}
	}
	if (dynamic_cast<CVValuesLayer*>(layer)) evaluateCVValues();
}

void ChataigneSequence::itemsRemoved(Array<SequenceLayer*> layers)
{
	for (auto& layer : layers)
	{
		ChataigneAudioLayer* a = dynamic_cast<ChataigneAudioLayer*>(layer);
		if (a != nullptr)
		{
			a->removeAudioLayerListener(this);
			if (masterAudioLayer == a)
			{
				masterAudioLayer = nullptr;
				updateTargetAudioLayer(a);
			}
		}
	}
	evaluateCVValues();
}


void ChataigneSequence::checkForNewAudioLayer(SequenceLayer* layer, bool showMenuIfNoAudioModule)
{
#if ORGANICUI_USE_MCP
	// Remote authoring may intentionally prepare media before choosing hardware.
	// Report an unassigned output through diagnostics instead of asking a dialog.
	if (organic::mcp::Registry::executingContext() != nullptr) showMenuIfNoAudioModule = false;
#endif
	ChataigneAudioLayer* audioLayer = dynamic_cast<ChataigneAudioLayer*>(layer);
	if (audioLayer != nullptr)
	{
		audioLayer->addAudioLayerListener(this);

		//if already an audio module, assign it
		if (!isCurrentlyLoadingData)
		{
			for (auto& i : ModuleManager::getInstance()->items)
			{
				AudioModule* a = dynamic_cast<AudioModule*>(i);
				if (a != nullptr)
				{
					audioLayer->setAudioModule(a);
					break;
				}
			}

			if (audioLayer->audioModule == nullptr && showMenuIfNoAudioModule)
			{
				AlertWindow::showAsync(
					MessageBoxOptions().withIconType(AlertWindow::WarningIcon)
					.withTitle("Sound Card Module is required")
					.withMessage("This Audio layer needs a Sound Card module to be able to actually output sound. Do you want to create one now ?")
					.withButton("Yes")
					.withButton("No"),
					[this, audioLayer](int result)
					{
						if (result == 1)
						{
							AudioModule* m = AudioModule::create();
							ModuleManager::getInstance()->addItem(m);
							audioLayer->setAudioModule(m);
						}

						if (audioLayer->audioModule != nullptr) updateTargetAudioLayer();
					}
				);
			}
		}
		else
		{
			if (audioLayer->audioModule != nullptr) updateTargetAudioLayer();
		}
	}
}



bool ChataigneSequence::timeIsDrivenByAudio()
{
	return Sequence::timeIsDrivenByAudio() && masterAudioModule != nullptr && masterAudioModule->enabled->boolValue();
}

void ChataigneSequence::evaluateCVValues()
{
	const ScopedLock evaluationLock(cvValuesEvaluationLock);
	if (evaluatingCVValues || isClearing || isCurrentlyLoadingData || Engine::mainEngine->isLoadingFile || Engine::mainEngine->isClearing) return;
	const ScopedValueSetter<bool> guard(evaluatingCVValues, true);
	const ScopedLock layersLock(layerManager->items.getLock());
	const ScopedLock groupsLock(CVGroupManager::getInstance()->items.getLock());
	const double time = currentTime->doubleValue();
	Array<CVValuesLayer::Output> outputs;
	for (auto* item : layerManager->items)
	{
		auto* layer = dynamic_cast<CVValuesLayer*>(item);
		if (!layer) continue;
		if (auto* messageManager = MessageManager::getInstanceWithoutCreating())
			if (messageManager->isThisTheMessageThread() && layer->snapshotDirty.load()) layer->rebuildSnapshot();
		layer->updateActiveBlocks(time);
		for (const auto& output : layer->evaluate(time))
		{
			int index = -1;
			for (int i = 0; i < outputs.size(); ++i)
				if (outputs[i].target == output.target) { index = i; break; }
			if (index >= 0) outputs.set(index, output);
			else outputs.add(output);
		}
	}
	Array<CVGroup*> stopped;
	for (const auto& output : outputs)
	{
		auto* parameter = output.target.get();
		CVGroup* group = nullptr;
		for (auto* candidate : CVGroupManager::getInstance()->items)
			if (static_cast<ControllableContainer*>(candidate) == output.group.get()) { group = candidate; break; }
		if (!parameter || !group) continue;
		const ScopedLock valuesLock(group->values.items.getLock());
		bool present = false;
		for (auto* variable : group->values.items) if (variable->controllable == output.target.get()) { present = true; break; }
		if (!present) continue;
		if (!stopped.contains(group))
		{
			if (group->isThreadRunning()) group->stopInterpolation();
			stopped.add(group);
		}
		parameter->setValue(output.value);
	}
}

void ChataigneSequence::itemsReordered() { evaluateCVValues(); }

void ChataigneSequence::fileLoaded()
{
	for (auto* item : layerManager->items)
		if (auto* layer = dynamic_cast<CVValuesLayer*>(item)) layer->rebuildSnapshot();
	evaluateCVValues();
	Sequence::fileLoaded();
}

void ChataigneSequence::addNewMappingLayerFromValues(Array<Point<float>> keys)
{
	Mapping1DLayer* layer = (Mapping1DLayer*)layerManager->addItem(layerManager->factory.create("Mapping"));
	layer->automation->addFromPointsAndSimplifyBezier(keys, false);
}

void ChataigneSequence::updateLayersSnapKeys()
{
	bool snap = ChataigneSequenceManager::getInstance()->snapKeysToFrames->boolValue();

	Array<AutomationMappingLayer*> aLayers = layerManager->getItemsWithType<AutomationMappingLayer>();
	for (auto& l : aLayers)
	{
		if (l->automation != nullptr) l->automation->setUnitSteps(snap ? fps->intValue() : 0);
	}
}

void ChataigneSequence::setupMidiSyncDevices()
{
	MIDIOutputDevice* output = midiSyncDevice->enabled ? midiSyncDevice->outputDevice : nullptr;
	if (mtcSender != nullptr && mtcSender->device != output) mtcSender.reset();
	if (output != nullptr && mtcSender == nullptr)
	{
		mtcSender.reset(new MTCSender(output));
		mtcSender->setSpeedFactor(playSpeed->floatValue());
		if (mtcFPS != nullptr) mtcSender->setFPS(mtcFPS->getValueDataAsEnum<MidiMessage::SmpteTimecodeType>());
		const double time = jmax(0.0, static_cast<double>(currentTime->floatValue() - syncOffset->floatValue() * (reverseOffset->boolValue() ? -1 : 1)));
		if (isPlaying->boolValue()) mtcSender->start(time);
		else mtcSender->setPosition(time);
	}

	MIDIInputDevice* input = midiSyncDevice->enabled ? midiSyncDevice->inputDevice : nullptr;
	if (mtcReceiver != nullptr && mtcReceiver->device != input) mtcReceiver.reset();
	if (input != nullptr && mtcReceiver == nullptr)
	{
		mtcReceiver.reset(new MTCReceiver(input));
		mtcReceiver->addMTCListener(this);
	}
}

void ChataigneSequence::setLTCAudioModule(AudioModule* am)
{
	if (am != nullptr && am->isBeingDestroyed) am = nullptr;
	if (ltcAudioModule == am)
	{
		if (am != nullptr) updateLTCSender();
		return;
	}
	if (ltcAudioModule != nullptr)
	{
		ltcAudioModule->ltcTime->removeParameterListener(this);
		ltcAudioModule->ltcPlaying->removeParameterListener(this);
		if (ltcAudioModule != masterAudioModule) ltcAudioModule->removeAudioModuleListener(this);
	}

	ltcAudioModule = am;

	if (ltcAudioModule != nullptr)
	{
		ltcAudioModule->addAudioModuleListener(this);
		ltcAudioModule->ltcTime->addParameterListener(this);
		ltcAudioModule->ltcPlaying->addParameterListener(this);
	}
	updateLTCSender();
}

void ChataigneSequence::updateLTCSender()
{
	if (ltcSender == nullptr) return;
	const auto mode = ltcMode->getValueDataAsEnum<LTCSyncMode>();
	AudioDeviceManager* manager = ltcAudioModule != nullptr && ltcModuleTarget->enabled && mode != RECEIVE ? &ltcAudioModule->am : nullptr;
	ltcSender->setDeviceManager(manager, manager != nullptr ? ltcAudioModule->enabled : nullptr);
	const double offset = syncOffset->floatValue() * (reverseOffset->boolValue() ? -1 : 1);
	ltcSender->configure(ltcSendFPS->getValueDataAsEnum<int>(), ltcOutputChannel->intValue(),
		jmax(0.0, static_cast<double>(currentTime->floatValue()) - offset), playSpeed->floatValue(),
		manager != nullptr && isPlaying->boolValue());
}

void ChataigneSequence::onContainerParameterChangedInternal(Parameter* p)
{
	Sequence::onContainerParameterChangedInternal(p);
	if (p == currentTime || p == enabled || p == isPlaying) evaluateCVValues();
	if (p == isPlaying && !isPlaying->boolValue()) recordMode->setValue(false);
	if (p == recordMode && isPlaying->boolValue())
	{
		for (auto* layer : layerManager->items)
		{
			if (auto* mapping = dynamic_cast<AutomationMappingLayer*>(layer))
				mapping->sequencePlayStateChangedInternal(this);
			else if (auto* audio = dynamic_cast<ChataigneAudioLayer*>(layer))
				audio->updateRecordingState();
		}
	}

	if (p == spoutOutput || p == spoutName || p == spoutWidth || p == spoutHeight)
		updateSharedTextureOutput();

	if (p == fps)
	{
		updateLayersSnapKeys();
	}
	else if (mtcSender != nullptr && midiSyncDevice->enabled)
	{
		float time = jmax<float>(0, currentTime->floatValue() - (syncOffset->floatValue() * (reverseOffset->boolValue() ? -1 : 1)));

		if (p == currentTime)
		{
			if ((!isPlaying->boolValue() || isSeeking) && !applyingIncomingMTC.load()) mtcSender->setPosition(time, true);
		}
		else if (p == playSpeed) mtcSender->setSpeedFactor(playSpeed->floatValue());
		else if (p == isPlaying)
		{
			if (isPlaying->boolValue()) mtcSender->start(time);
			else mtcSender->pause(false);
		}
		else if (p == syncOffset || p == reverseOffset)
		{
			mtcSender->setPosition(time, true);
		}
	}

	if (p == midiSyncDevice)
	{
		setupMidiSyncDevices();
	}
	else if (p == mtcFPS)
	{
		if (mtcSender != nullptr)
		{
			mtcSender->setFPS(mtcFPS->getValueDataAsEnum<MidiMessage::SmpteTimecodeType>());
			mtcSender->setPosition(jmax(0.0f, currentTime->floatValue() - syncOffset->floatValue() * (reverseOffset->boolValue() ? -1 : 1)));
		}
	}

	if (p == ltcModuleTarget)
	{
		if (ltcModuleTarget->enabled) setLTCAudioModule((AudioModule*)ltcModuleTarget->targetContainer.get());
		else setLTCAudioModule(nullptr);
	}
	else if (p == ltcMode || p == ltcSendFPS || p == ltcOutputChannel || p == isPlaying
		|| p == playSpeed || p == syncOffset || p == reverseOffset
		|| (p == currentTime && (!isPlaying->boolValue() || isSeeking)))
	{
		updateLTCSender();
	}
	else if (p == currentTime && ltcSender != nullptr)
	{
		const double offset = syncOffset->floatValue() * (reverseOffset->boolValue() ? -1 : 1);
		ltcSender->setPositionSnapshot(jmax(0.0, static_cast<double>(currentTime->floatValue()) - offset));
	}
}

void ChataigneSequence::onControllableStateChanged(Controllable* c)
{
	Sequence::onControllableStateChanged(c);
	if (c == midiSyncDevice)
	{
		setupMidiSyncDevices();
	}
	else if (c == ltcModuleTarget)
	{
		if (ltcModuleTarget->enabled) setLTCAudioModule((AudioModule*)ltcModuleTarget->targetContainer.get());
		else setLTCAudioModule(nullptr);
	}
}

void ChataigneSequence::onContainerTriggerTriggered(Trigger* t)
{
	if (t == prevCue)
	{
		const double position = currentTime->doubleValue();
		double previous = -1;
		double beforePrevious = -1;
		for (auto* cue : cueManager->items)
		{
			if (!cue->enabled->boolValue()) continue;

			// Compare positions at the same precision used when seeking.
			const double cueTime = currentTime->getStepSnappedValueFor(cue->time->doubleValue());
			if (cueTime > position) continue;
			if (cueTime > previous)
			{
				beforePrevious = previous;
				previous = cueTime;
			}
			else if (cueTime < previous && cueTime > beforePrevious)
			{
				beforePrevious = cueTime;
			}
		}

		if (beforePrevious >= 0 && position <= previous + prevCueSafeTime->doubleValue())
			previous = beforePrevious;
		if (previous >= 0 && previous < position)
			setCurrentTime(previous, true, true, TimeChangeKind::Cue);
		return;
	}

	Sequence::onContainerTriggerTriggered(t);
	if (t == stopTrigger)
	{
		if (mtcSender != nullptr) mtcSender->stop();
	}
}

void ChataigneSequence::onExternalParameterValueChanged(Parameter* p)
{
	if (masterAudioModule != nullptr && p == masterAudioModule->enabled)
	{
		sequenceListeners.call(&SequenceListener::sequenceMasterAudioModuleChanged, this);
	}
	else if (p == ChataigneSequenceManager::getInstance()->snapKeysToFrames)
	{
		updateLayersSnapKeys();
	}
	else if (ltcAudioModule != nullptr)
	{
		LTCSyncMode ltcM = ltcMode->getValueDataAsEnum<LTCSyncMode>();
		if (ltcM == RECEIVE || ltcM == BOTH)
		{
			if (p == ltcAudioModule->ltcPlaying)
			{
				if (ltcAudioModule->ltcPlaying->boolValue())
				{
					double time = ltcAudioModule->ltcTime->floatValue() + (syncOffset->floatValue() * (reverseOffset->boolValue() ? -1 : 1));
					if (time >= 0 && time < totalTime->floatValue())
					{
						setCurrentTime(time, true, true);
						playTrigger->trigger();
					}
				}
				else
				{
					pauseTrigger->trigger();
				}
			}
			else if (p == ltcAudioModule->ltcTime)
			{
				double time = ltcAudioModule->ltcTime->floatValue() + (syncOffset->floatValue() * (reverseOffset->boolValue() ? -1 : 1));
				double diff = fabs(currentTime->floatValue() - time);
				if (time >= 0 && time < totalTime->floatValue()) // if in range
				{
					if (diff > ltcSyncTolerance->floatValue()) setCurrentTime(time, true, true); // only jump if over tolerance
					if (isPlaying->boolValue() == false && ltcAudioModule->ltcPlaying->boolValue()) playTrigger->trigger();
				}
				else { // out of range, check what to do
					switch (ltcOutOfRangeMode->getValueDataAsEnum<LTCOutOfRangeMode>())
					{
						default:
						case DO_NOTHING:
							break;
						case JUMP_TO_CLOSEST:
							if (time < 0) setCurrentTime(0, true, true);
							else if (time >= totalTime->floatValue()) setCurrentTime(totalTime->floatValue() - 0.001);
							break;
						case JUMP_TO_START:
							setCurrentTime(0);
							break;
						case JUMP_TO_END:
							setCurrentTime(totalTime->floatValue() - 0.001);
							break;
					}
				}
			}
		}
	}
}

void ChataigneSequence::mtcStarted()
{
	if (mtcReceiver == nullptr || isPlaying->boolValue()) return;
	double time = mtcReceiver->getTime() + (syncOffset->floatValue() * (reverseOffset->boolValue() ? -1 : 1));
	if (time >= 0 && time < totalTime->floatValue()) playTrigger->trigger();
}

void ChataigneSequence::mtcStopped()
{
	if (resetTimeOnMTCStopped->boolValue()) stopTrigger->trigger();
	else pauseTrigger->trigger();
}

void ChataigneSequence::mtcTimeUpdated(bool isFullFrame)
{
	if (mtcReceiver == nullptr) return;

	double time = mtcReceiver->getTime() + (syncOffset->floatValue() * (reverseOffset->boolValue() ? -1 : 1));
	if (time < 0 || time >= totalTime->floatValue()) return;
	const double diff = fabs(currentTime->floatValue() - time);
	applyingIncomingMTC = true;
	if (isFullFrame || !isPlaying->boolValue() || diff > 0.1)
		setCurrentTime(static_cast<float>(time), true, true);
	if (mtcReceiver->isPlaying && !isPlaying->boolValue()) playTrigger->trigger();
	applyingIncomingMTC = false;
}
