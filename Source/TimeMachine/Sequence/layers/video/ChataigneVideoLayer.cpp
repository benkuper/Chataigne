/*
  ==============================================================================

    ChataigneVideoLayer.cpp
    Created: 26 Sep 2026

  ==============================================================================
*/

#include "TimeMachine/TimeMachineIncludes.h"
#include "MPVPlayer.h"
#include "Module/modules/video/NDIOutModule.h"
#include "Module/ModuleIncludes.h"

ChataigneVideoLayer::ChataigneVideoLayer(ChataigneSequence* sequence, var params) :
	VideoLayer(sequence, params),
	chataigneSequence(sequence)
{
	if (ModuleManager::getInstanceWithoutCreating() != nullptr)
		ModuleManager::getInstance()->addBaseManagerListener(this);

	// VideoLayer::createVideoPlayer() is called from the base constructor, where
	// virtual dispatch can only reach the base implementation : the engine created
	// there is always the NullVideoPlayer. Swap in the real one now that the
	// object is fully constructed.
	if (moviePlayer != nullptr)
	{
		moviePlayer->removeListener(this);
		moviePlayer.reset(createVideoPlayer());
		moviePlayer->addListener(this);
	}
	if (overlapPlayer != nullptr)
	{
		overlapPlayer->removeListener(this);
		overlapPlayer.reset(createVideoPlayer());
		overlapPlayer->addListener(this);
	}

	uiHeight->setValue(130);
	alpha = addFloatParameter("Alpha", "Visual opacity of this video layer", 1.0f, 0.0f, 1.0f);
	ndiOutput = addTargetParameter("NDI Output", "Select the NDI output object for video and audio", ModuleManager::getInstance());
	ndiOutput->targetType = TargetParameter::CONTAINER;
	ndiOutput->maxDefaultSearchLevel = 4;
	ndiOutput->defaultContainerTypeCheckFunc = [](ControllableContainer* cc)
		{ return dynamic_cast<NDIOutput*>(cc) != nullptr; };
	ndiOutput->typesFilter.add("NDI Output");
	updateNDIOutput();

	spoutOutput = addBoolParameter("Spout Output", "Publish this layer as a Spout texture on Windows (Syphon on macOS)", false);
	spoutName = addStringParameter("Spout Name", "Shared texture sender name", "Chataigne - Video Layer");
	spoutWidth = addIntParameter("Spout Width", "Shared texture width", 1280, 16, 8192);
	spoutHeight = addIntParameter("Spout Height", "Shared texture height", 720, 16, 8192);
	sharedTextureOutput.reset(new CompositionRenderer::SharedTextureOutput(chataigneSequence, this));
	updateSharedTextureOutput();

	// Fresh layers default to the first Sound Card when one exists. The panel
	// can still switch to None; saved projects restore the stored choice.
	if (ModuleManager::getInstanceWithoutCreating() != nullptr)
	{
		for (auto& m : ModuleManager::getInstance()->items)
		{
			if (AudioModule* am = dynamic_cast<AudioModule*>(m))
			{
				setAudioModule(am);
				break;
			}
		}
	}
}

ChataigneVideoLayer::~ChataigneVideoLayer()
{
	clearItem();

	sharedTextureOutput.reset();
	// The mpv engine must be torn down on the message thread, with its deferred
	// GL cleanup running on the holder's OpenGL thread once mpv's asynchronous
	// stop command has completed (see MPVDeferredCleaner). Simply letting the
	// unique_ptr in VideoLayer die here would call mpv_terminate_destroy() with
	// no GL context current and could also run on the wrong thread.
	if (moviePlayer != nullptr)
	{
		moviePlayer->removeListener(this);
		std::unique_ptr<MPVPlayer> mpvPlayer(static_cast<MPVPlayer*>(moviePlayer.release()));
		if (mpvPlayer != nullptr)
			MPVPlayer::destroyAfterShutdown(std::move(mpvPlayer));
	}
	if (overlapPlayer != nullptr)
	{
		overlapPlayer->removeListener(this);
		std::unique_ptr<MPVPlayer> mpvPlayer(static_cast<MPVPlayer*>(overlapPlayer.release()));
		MPVPlayer::destroyAfterShutdown(std::move(mpvPlayer));
	}
}

void ChataigneVideoLayer::clearItem()
{
	if (ModuleManager::getInstanceWithoutCreating() != nullptr)
		ModuleManager::getInstance()->removeBaseManagerListener(this);
	setAudioModule(nullptr);
	VideoLayer::clearItem();
}

void ChataigneVideoLayer::setAudioModule(AudioModule* newModule)
{
	if (newModule != nullptr && newModule->isBeingDestroyed) newModule = nullptr;
	if (audioModule == newModule)
	{
		// Players may have been recreated; re-push without notifying the panel.
		applyAudioModuleToPlayers();
		return;
	}

	if (audioModule != nullptr)
		audioModule->removeAudioModuleListener(this);

	audioModule = newModule;

	if (audioModule != nullptr)
		audioModule->addAudioModuleListener(this);

	applyAudioModuleToPlayers();
	videoLayerListeners.call(&ChataigneVideoLayerListener::targetAudioModuleChanged, this);
}

void ChataigneVideoLayer::applyAudioModuleToPlayers()
{
	if (moviePlayer != nullptr)
		static_cast<MPVPlayer*>(moviePlayer.get())->setTargetAudioModule(audioModule);
	if (overlapPlayer != nullptr)
		static_cast<MPVPlayer*>(overlapPlayer.get())->setTargetAudioModule(audioModule);
}

void ChataigneVideoLayer::audioModuleWillBeDestroyed(AudioModule* module)
{
	if (audioModule == module) setAudioModule(nullptr);
}

void ChataigneVideoLayer::itemAdded(Module* m)
{
	AudioModule* am = dynamic_cast<AudioModule*>(m);
	if (audioModule == nullptr && am != nullptr) setAudioModule(am);
}

void ChataigneVideoLayer::itemsAdded(Array<Module*> modules)
{
	if (audioModule != nullptr) return;
	for (auto& m : modules)
	{
		if (AudioModule* am = dynamic_cast<AudioModule*>(m))
		{
			setAudioModule(am);
			break;
		}
	}
}

void ChataigneVideoLayer::itemRemoved(Module* m)
{
	if (audioModule == m) setAudioModule(nullptr);
}

void ChataigneVideoLayer::itemsRemoved(Array<Module*> modules)
{
	for (auto& m : modules)
	{
		if (audioModule == m)
		{
			setAudioModule(nullptr);
			break;
		}
	}
}

float ChataigneVideoLayer::getVolumeFactor()
{
	if (audioModule == nullptr) return VideoLayer::getVolumeFactor();
	return VideoLayer::getVolumeFactor() * audioModule->outVolume->floatValue();
}

void ChataigneVideoLayer::updateSharedTextureOutput()
{
	if (sharedTextureOutput != nullptr)
		sharedTextureOutput->configure(spoutOutput->boolValue(), spoutName->stringValue(), spoutWidth->intValue(), spoutHeight->intValue());
}

void ChataigneVideoLayer::updateNDIOutput()
{
	NDIOutput* output = ndiOutput != nullptr ? ndiOutput->getTargetContainerAs<NDIOutput>() : nullptr;
	const uint64_t id = output != nullptr ? output->routeId : 0;
	if (ndiRouteId.exchange(id, std::memory_order_relaxed) == id) return;
	if (moviePlayer != nullptr)
		static_cast<MPVPlayer*>(moviePlayer.get())->setNdiRouteId(id);
	if (overlapPlayer != nullptr)
		static_cast<MPVPlayer*>(overlapPlayer.get())->setNdiRouteId(id);
}

void ChataigneVideoLayer::syncPlaybackState()
{
	// Also synchronize targets resolved after loading the project.
	updateNDIOutput();
	applyAudioModuleToPlayers();
	VideoLayer::syncPlaybackState();
}

void ChataigneVideoLayer::onContainerParameterChangedInternal(Parameter* p)
{
	VideoLayer::onContainerParameterChangedInternal(p);
	if (p == ndiOutput) updateNDIOutput();
	if (p == spoutOutput || p == spoutName || p == spoutWidth || p == spoutHeight)
		updateSharedTextureOutput();
}

void ChataigneVideoLayer::afterLoadJSONDataInternal()
{
	VideoLayer::afterLoadJSONDataInternal();
	updateNDIOutput();
	applyAudioModuleToPlayers();
}

var ChataigneVideoLayer::getJSONData(bool includeNonOverriden)
{
	var data = VideoLayer::getJSONData(includeNonOverriden);
	data.getDynamicObject()->setProperty("audioModule", audioModule != nullptr ? audioModule->shortName : "");
	return data;
}

void ChataigneVideoLayer::loadJSONDataInternal(var data)
{
	VideoLayer::loadJSONDataInternal(data);
	if (data.getDynamicObject() != nullptr && data.getDynamicObject()->hasProperty("audioModule"))
	{
		const String name = data.getProperty("audioModule", "").toString();
		if (name.isEmpty()) setAudioModule(nullptr);
		else setAudioModule(dynamic_cast<AudioModule*>(ModuleManager::getInstance()->getItemWithName(name)));
	}
	else if (audioModule == nullptr && ModuleManager::getInstanceWithoutCreating() != nullptr)
	{
		// Legacy projects had an implicit first-Sound-Card route. Keep that
		// default once, then the saved choice (including None) takes over.
		for (auto& m : ModuleManager::getInstance()->items)
		{
			if (AudioModule* am = dynamic_cast<AudioModule*>(m))
			{
				setAudioModule(am);
				break;
			}
		}
	}
}

VideoLayerClip* ChataigneVideoLayer::createVideoClip()
{
	VideoLayerClip* clip = new VideoLayerClip();
	// The clip already has an Opacity parameter. Display it as Alpha without
	// changing its saved address, so existing projects retain their values.
	clip->opacity->setCustomShortName("opacity");
	clip->opacity->setNiceName("Alpha");
	return clip;
}

VideoPlayerEngine* ChataigneVideoLayer::createVideoPlayer()
{
	auto* player = new MPVPlayer();
	player->setNdiRouteId(ndiRouteId.load(std::memory_order_relaxed));
	// Only push a module when we have one. Calling setTargetAudioModule(nullptr)
	// during construction used to switch macOS from CoreAudio to the PCM pipe.
	if (audioModule != nullptr)
		player->setTargetAudioModule(audioModule);
	return player;
}

SequenceLayerPanel* ChataigneVideoLayer::getPanel()
{
	return new ChataigneVideoLayerPanel(this);
}

SequenceLayerTimeline* ChataigneVideoLayer::getTimelineUI()
{
	return new VideoLayerTimeline(this);
}
