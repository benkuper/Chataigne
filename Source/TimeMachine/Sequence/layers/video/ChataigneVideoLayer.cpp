/*
  ==============================================================================

    ChataigneVideoLayer.cpp
    Created: 26 Sep 2026

  ==============================================================================
*/

#include "TimeMachine/TimeMachineIncludes.h"
#include "MPVPlayer.h"
#include "Module/modules/video/NDIOutModule.h"
#include "Module/modules/video/OMTOutModule.h"
#include "Module/modules/video/VideoMonitorOutModule.h"
#include "Module/modules/video/VideoInputModule.h"
#include "Module/modules/video/VideoInputPlayerEngine.h"
#include "juce_organicui/manager/ui/BaseItemMinimalUI.h"

namespace
{
	bool isVideoInputContainer(ControllableContainer* cc)
	{
		return dynamic_cast<VideoInputModule*>(cc) != nullptr;
	}
}

namespace
{
	VideoMonitorOutModule* findFirstVideoMonitor()
	{
		if (ModuleManager::getInstanceWithoutCreating() == nullptr) return nullptr;
		for (auto* m : ModuleManager::getInstance()->items)
			if (auto* monitor = dynamic_cast<VideoMonitorOutModule*>(m))
				return monitor;
		return nullptr;
	}

	bool isVideoDestinationContainer(ControllableContainer* cc)
	{
		if (dynamic_cast<NDIOutput*>(cc) != nullptr) return true;
		if (dynamic_cast<VideoMonitorOutModule*>(cc) != nullptr) return true;
		if (dynamic_cast<OMTOutModule*>(cc) != nullptr) return true;
		// One (or zero) stream: pick the module itself, like Video monitor out.
		// Multiple streams: leave the module as a submenu so each NDI Output stays choosable.
		if (auto* ndi = dynamic_cast<NDIOutModule*>(cc))
			return ndi->outputs.items.size() <= 1;
		return false;
	}

	// Module-level NDI out → first output (same one-click UX as Video monitor out).
	NDIOutput* resolveNdiOutput(ControllableContainer* cc)
	{
		if (auto* output = dynamic_cast<NDIOutput*>(cc))
			return output;
		if (auto* module = dynamic_cast<NDIOutModule*>(cc))
			return module->outputs.items.isEmpty() ? nullptr : module->outputs.items.getFirst();
		return nullptr;
	}
}

ChataigneVideoLayerClip::ChataigneVideoLayerClip() :
	vstChain(std::make_shared<VSTChain>())
{
	addChildControllableContainer(vstChain.get());
	sourceModule = addTargetParameter("Input Module",
		"Optional live video input module (NDI in, OMT in, VDC) to play in this block instead of a file",
		ModuleManager::getInstance());
	sourceModule->targetType = TargetParameter::CONTAINER;
	sourceModule->maxDefaultSearchLevel = 3;
	sourceModule->defaultContainerTypeCheckFunc = &isVideoInputContainer;
	sourceModule->typesFilter.add("NDI in");
	sourceModule->typesFilter.add("OMT in");
	sourceModule->typesFilter.add("Video Device");
}

void ChataigneVideoLayerClip::onContainerParameterChangedInternal(Parameter* p)
{
	VideoLayerClip::onContainerParameterChangedInternal(p);
	if (p == sourceModule) clipListeners.call(&ClipListener::clipSourceLoaded, this);
}

ChataigneVideoLayerClipManagerUI::ChataigneVideoLayerClipManagerUI(VideoLayerTimeline* timeline, VideoLayerClipManager* manager) :
	VideoLayerClipManagerUI(timeline, manager)
{
}

void ChataigneVideoLayerClipManagerUI::showMenuAndAddItem(bool isFromAddButton, juce::Point<int> mouseDownPos)
{
	menuAddPos = mouseDownPos;
	VideoLayerClipManagerUI::showMenuAndAddItem(isFromAddButton, mouseDownPos);
}

void ChataigneVideoLayerClipManagerUI::addMenuExtraItems(juce::PopupMenu& p, int startIndex)
{
	juce::PopupMenu sub;
	int id = startIndex;
	if (ModuleManager::getInstanceWithoutCreating() != nullptr)
		for (auto* m : ModuleManager::getInstance()->items)
			if (dynamic_cast<VideoInputModule*>(m) != nullptr)
				sub.addItem(id++, m->niceName);

	if (id == startIndex) sub.addItem(startIndex, "No video input modules", false, false);
	p.addSubMenu("Video Input", sub);
}

void ChataigneVideoLayerClipManagerUI::handleMenuExtraItemsResult(int result, int startIndex)
{
	const int wanted = result - startIndex;
	if (wanted < 0 || ModuleManager::getInstanceWithoutCreating() == nullptr) return;

	int index = 0;
	for (auto* m : ModuleManager::getInstance()->items)
		if (auto* in = dynamic_cast<VideoInputModule*>(m))
			if (index++ == wanted) { addModuleClip(in, menuAddPos.x); return; }
}

VideoLayerClip* ChataigneVideoLayerClipManagerUI::addModuleClip(VideoInputModule* module, float x)
{
	if (module == nullptr) return nullptr;
	const float time = timeline->getTimeForX(x);
	auto* clip = dynamic_cast<ChataigneVideoLayerClip*>(manager->addBlockAt(time));
	if (clip == nullptr) return nullptr;

	clip->setCoreLength(10.0f, false, false);
	clip->sourceModule->setValueFromTarget(module);
	clip->setNiceName(module->niceName);
	return clip;
}

bool ChataigneVideoLayerClipManagerUI::isInterestedInDragSource(const juce::DragAndDropTarget::SourceDetails& d)
{
	auto* sui = dynamic_cast<BaseItemMinimalUI<Module>*>(d.sourceComponent.get());
	return sui != nullptr && dynamic_cast<VideoInputModule*>(sui->item) != nullptr;
}

void ChataigneVideoLayerClipManagerUI::itemDragEnter(const juce::DragAndDropTarget::SourceDetails&)
{
	fileDropMode = true;
	repaint();
}

void ChataigneVideoLayerClipManagerUI::itemDragMove(const juce::DragAndDropTarget::SourceDetails&)
{
	fileDropMode = true;
	repaint();
}

void ChataigneVideoLayerClipManagerUI::itemDragExit(const juce::DragAndDropTarget::SourceDetails&)
{
	fileDropMode = false;
	repaint();
}

void ChataigneVideoLayerClipManagerUI::itemDropped(const juce::DragAndDropTarget::SourceDetails& d)
{
	fileDropMode = false;
	repaint();
	auto* sui = dynamic_cast<BaseItemMinimalUI<Module>*>(d.sourceComponent.get());
	if (sui == nullptr) return;
	if (auto* in = dynamic_cast<VideoInputModule*>(sui->item)) addModuleClip(in, d.localPosition.x);
}

ChataigneVideoLayerTimeline::ChataigneVideoLayerTimeline(VideoLayer* layer) :
	VideoLayerTimeline(layer)
{
	cmMUI.reset(new ChataigneVideoLayerClipManagerUI(this, &layer->clipManager));
	addAndMakeVisible(cmMUI.get());
	cmMUI->setBounds(getLocalBounds());
	updateMiniModeUI();
}

ChataigneVideoLayer::ChataigneVideoLayer(ChataigneSequence* sequence, var params) :
	VideoLayer(sequence, params),
	chataigneSequence(sequence),
	modulePlayer(std::make_unique<VideoInputPlayerEngine>()),
	moduleOverlapPlayer(std::make_unique<VideoInputPlayerEngine>())
{
	modulePlayer->addListener(this);
	moduleOverlapPlayer->addListener(this);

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
	if (probePlayer != nullptr)
	{
		probePlayer->removeListener(this);
		// Headless vo=null probe: playback engines use vo=libmpv and never finish
		// FILE_LOADED without a GL render context, so length stayed at 10s.
		probePlayer.reset(new MPVPlayer(MPVPlayer::Mode::Probe));
		probePlayer->addListener(this);
	}

	uiHeight->setValue(130);
	alpha = addFloatParameter("Alpha", "Visual opacity of this video layer", 1.0f, 0.0f, 1.0f);

	videoOutput = addTargetParameter("Video Output",
		"Exclusive destination for this layer: Video monitor out, NDI out (or a specific NDI Output), or OMT out",
		ModuleManager::getInstance());
	videoOutput->targetType = TargetParameter::CONTAINER;
	videoOutput->maxDefaultSearchLevel = 4;
	videoOutput->defaultContainerTypeCheckFunc = &isVideoDestinationContainer;
	// Prefer the module itself (like Video monitor out). Nested "NDI Output"
	// items stay available when a module has multiple streams.
	videoOutput->typesFilter.add("NDI out");
	videoOutput->typesFilter.add("NDI Output");
	videoOutput->typesFilter.add("Video monitor out");
	videoOutput->typesFilter.add("OMT out");
	// Keep the legacy short name so projects that saved an NDI Output restore it.
	videoOutput->setCustomShortName("ndiOutput");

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

	// Default local destination: first Video monitor out, else None.
	if (videoOutput->targetContainer == nullptr)
	{
		if (auto* monitor = findFirstVideoMonitor())
			videoOutput->setValueFromTarget(monitor);
	}
	updateVideoOutput();
}

ChataigneVideoLayer::~ChataigneVideoLayer()
{
	clearItem();

	releasePlayer(moviePlayer);
	releasePlayer(overlapPlayer);
	releasePlayer(probePlayer);
}

void ChataigneVideoLayer::releasePlayer(std::unique_ptr<VideoPlayerEngine>& slot)
{
	if (slot == nullptr) return;
	slot->removeListener(this);
	if (auto* mpv = dynamic_cast<MPVPlayer*>(slot.get()))
	{
		// Defer GL cleanup until mpv has acknowledged its async stop command.
		mpv->stopGLUpdates();
		slot.release();
		MPVPlayer::destroyAfterShutdown(std::unique_ptr<MPVPlayer>(mpv));
		return;
	}
	slot.reset();
}

void ChataigneVideoLayer::clearItem()
{
	if (ModuleManager::getInstanceWithoutCreating() != nullptr)
		ModuleManager::getInstance()->removeBaseManagerListener(this);
	setAudioModule(nullptr);

	// Stop GL update callbacks and drop composition cues before hideGL/unload.
	// Otherwise the holder keeps waking into this layer while the message thread
	// is trying to tear the Spout/preview surface down.
	auto prepRelease = [](std::unique_ptr<VideoPlayerEngine>& slot)
	{
		if (slot == nullptr) return;
		if (auto* mpv = dynamic_cast<MPVPlayer*>(slot.get()))
			mpv->stopGLUpdates();
		CompositionRenderer::removePlayer(slot.get());
	};
	prepRelease(moviePlayer);
	prepRelease(overlapPlayer);
	prepRelease(probePlayer);

	// Drop Spout/Syphon surface before unload (hideGL must not run under the
	// GL thread's long surfacesLock hold — see CompositionRenderer::renderFrame).
	sharedTextureOutput.reset();

	CompositionRenderer::removePlayer(modulePlayer.get());
	CompositionRenderer::removePlayer(moduleOverlapPlayer.get());
	modulePlayer->unload();
	moduleOverlapPlayer->unload();
	loadedModuleClip = nullptr;
	loadedModuleOverlapClip = nullptr;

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

void ChataigneVideoLayer::applyEffectChainsToPlayers()
{
	auto getChain = [](VideoLayerClip* clip) -> std::shared_ptr<VSTChain>
	{
		if (auto* videoClip = dynamic_cast<ChataigneVideoLayerClip*>(clip)) return videoClip->vstChain;
		return nullptr;
	};
	if (moviePlayer != nullptr) static_cast<MPVPlayer*>(moviePlayer.get())->setEffectChain(getChain(currentClip.get()));
	if (overlapPlayer != nullptr) static_cast<MPVPlayer*>(overlapPlayer.get())->setEffectChain(getChain(overlapClip.get()));
}

void ChataigneVideoLayer::audioModuleWillBeDestroyed(AudioModule* module)
{
	if (audioModule == module) setAudioModule(nullptr);
}

void ChataigneVideoLayer::audioModuleEnabledChanged(AudioModule* module)
{
	if (audioModule != module) return;
	// Push volume=0 (or restore) immediately; players also refresh AO via their own listener.
	lastAppliedVolume = -1.0f;
	lastAppliedOverlapVolume = -1.0f;
	applyVolumeToPlayer();
}

void ChataigneVideoLayer::itemAdded(Module* m)
{
	AudioModule* am = dynamic_cast<AudioModule*>(m);
	if (audioModule == nullptr && am != nullptr) setAudioModule(am);

	if (videoOutput != nullptr && videoOutput->targetContainer == nullptr)
		if (auto* monitor = dynamic_cast<VideoMonitorOutModule*>(m))
			videoOutput->setValueFromTarget(monitor);
}

void ChataigneVideoLayer::itemsAdded(Array<Module*> modules)
{
	if (audioModule == nullptr)
	{
		for (auto& m : modules)
		{
			if (AudioModule* am = dynamic_cast<AudioModule*>(m))
			{
				setAudioModule(am);
				break;
			}
		}
	}

	if (videoOutput != nullptr && videoOutput->targetContainer == nullptr)
	{
		for (auto& m : modules)
		{
			if (auto* monitor = dynamic_cast<VideoMonitorOutModule*>(m))
			{
				videoOutput->setValueFromTarget(monitor);
				break;
			}
		}
	}
}

void ChataigneVideoLayer::itemRemoved(Module* m)
{
	if (audioModule == m) setAudioModule(nullptr);
	if (videoOutput != nullptr && videoOutput->targetContainer == m)
		videoOutput->resetValue();
}

void ChataigneVideoLayer::itemsRemoved(Array<Module*> modules)
{
	for (auto& m : modules)
	{
		if (audioModule == m) setAudioModule(nullptr);
		if (videoOutput != nullptr && videoOutput->targetContainer == m)
			videoOutput->resetValue();
	}
}

float ChataigneVideoLayer::getVolumeFactor()
{
	if (audioModule == nullptr) return VideoLayer::getVolumeFactor();
	if (!audioModule->enabled->boolValue()) return 0.0f;
	return VideoLayer::getVolumeFactor() * audioModule->outVolume->floatValue();
}

void ChataigneVideoLayer::updateSharedTextureOutput()
{
	if (sharedTextureOutput != nullptr)
		sharedTextureOutput->configure(spoutOutput->boolValue(), spoutName->stringValue(), spoutWidth->intValue(), spoutHeight->intValue());
}

void ChataigneVideoLayer::updateVideoOutput()
{
	uint64_t route = 0;
	uint64_t ndiForPlayer = 0;

	if (videoOutput != nullptr)
	{
		if (NDIOutput* output = resolveNdiOutput(videoOutput->targetContainer))
		{
			route = output->routeId;
			ndiForPlayer = route;
		}
		else if (VideoMonitorOutModule* monitor = videoOutput->getTargetContainerAs<VideoMonitorOutModule>())
		{
			route = monitor->routeId;
		}
		else if (OMTOutModule* omt = videoOutput->getTargetContainerAs<OMTOutModule>())
		{
			route = omt->routeId;
		}
	}

	videoRouteId.store(route, std::memory_order_relaxed);
	if (moviePlayer != nullptr)
		static_cast<MPVPlayer*>(moviePlayer.get())->setNdiRouteId(ndiForPlayer);
	if (overlapPlayer != nullptr)
		static_cast<MPVPlayer*>(overlapPlayer.get())->setNdiRouteId(ndiForPlayer);
}

bool ChataigneVideoLayer::clipUsesModule(const VideoLayerClip* clip) const
{
	auto* cv = dynamic_cast<ChataigneVideoLayerClip*>(const_cast<VideoLayerClip*>(clip));
	return cv != nullptr && cv->sourceModule != nullptr
		&& dynamic_cast<VideoInputModule*>(cv->sourceModule->targetContainer.get()) != nullptr;
}

void ChataigneVideoLayer::syncModulePlayback()
{
	auto syncOne = [this](VideoLayerClip* clip, VideoPlayerEngine* engine, WeakReference<VideoLayerClip>& loadedRef)
	{
		if (engine == nullptr) return;
		if (!clipUsesModule(clip))
		{
			if (loadedRef != nullptr)
			{
				engine->unload();
				loadedRef = nullptr;
			}
			return;
		}

		auto* mod = dynamic_cast<VideoInputModule*>(static_cast<ChataigneVideoLayerClip*>(clip)->sourceModule->targetContainer.get());
		if (mod == nullptr)
		{
			engine->unload();
			loadedRef = nullptr;
			return;
		}

		if (loadedRef != clip)
		{
			static_cast<VideoInputPlayerEngine*>(engine)->setModule(mod);
			engine->load(engine->getFilePath(), 0.0);
			loadedRef = clip;
		}

		if (sequence->isPlaying->boolValue() && enabled->boolValue()) engine->play();
		else engine->pause();
	};

	syncOne(currentClip.get(), modulePlayer.get(), loadedModuleClip);
	syncOne(overlapClip.get(), moduleOverlapPlayer.get(), loadedModuleOverlapClip);
}

void ChataigneVideoLayer::syncPlaybackState()
{
	// Also synchronize targets resolved after loading the project.
	updateVideoOutput();
	applyAudioModuleToPlayers();
	updateCurrentClip();

	syncModulePlayback();
	if (clipUsesModule(currentClip.get()))
	{
		// The playhead is inside a live input block : keep mpv idle.
		if (loadedClip != nullptr || moviePlayer->isPlaying())
		{
			moviePlayer->pause();
			loadedClip = nullptr;
			pendingLoadClip = nullptr;
		}
		return;
	}

	VideoLayer::syncPlaybackState();
	applyEffectChainsToPlayers();
	releasePlayersIfEmpty();
}

void ChataigneVideoLayer::releasePlayersIfEmpty()
{
	if (isClearing || !clipManager.items.isEmpty()) return;

	auto renewPlayer = [this](std::unique_ptr<VideoPlayerEngine>& slot, MPVPlayer::Mode mode)
	{
		auto* player = static_cast<MPVPlayer*>(slot.get());
		if (player == nullptr || player->mpv == nullptr) return false;
		player->unload();
		releasePlayer(slot);
		slot.reset(mode == MPVPlayer::Mode::Probe ? new MPVPlayer(mode) : createVideoPlayer());
		slot->addListener(this);
		return true;
	};

	const bool renewedMovie = renewPlayer(moviePlayer, MPVPlayer::Mode::Playback);
	const bool renewedOverlap = renewPlayer(overlapPlayer, MPVPlayer::Mode::Playback);
	if (renewPlayer(probePlayer, MPVPlayer::Mode::Probe))
	{
		pendingProbeClip = nullptr;
		probeNeedsPoster = false;
		probePosterWaitTicks = 0;
	}
	if (renewedMovie || renewedOverlap) updateVideoOutput();
}

void ChataigneVideoLayer::onContainerParameterChangedInternal(Parameter* p)
{
	VideoLayer::onContainerParameterChangedInternal(p);
	if (p == videoOutput) updateVideoOutput();
	if (p == spoutOutput || p == spoutName || p == spoutWidth || p == spoutHeight)
		updateSharedTextureOutput();
}

void ChataigneVideoLayer::afterLoadJSONDataInternal()
{
	VideoLayer::afterLoadJSONDataInternal();
	applyAudioModuleToPlayers();
	updateVideoOutput();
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

	// After controllables load: if no destination was restored, use first monitor.
	if (videoOutput != nullptr && videoOutput->targetContainer == nullptr)
		if (auto* monitor = findFirstVideoMonitor())
			videoOutput->setValueFromTarget(monitor);
}

VideoLayerClip* ChataigneVideoLayer::createVideoClip()
{
	VideoLayerClip* clip = new ChataigneVideoLayerClip();
	// The clip already has an Opacity parameter. Display it as Alpha without
	// changing its saved address, so existing projects retain their values.
	clip->opacity->setCustomShortName("opacity");
	clip->opacity->setNiceName("Alpha");
	return clip;
}

VideoPlayerEngine* ChataigneVideoLayer::createVideoPlayer()
{
	auto* player = new MPVPlayer(MPVPlayer::Mode::Playback);
	// NDI route is applied in updateVideoOutput() after the destination exists.
	// Only push a Sound Card when we have one — setTargetAudioModule(nullptr)
	// during construction used to switch macOS from CoreAudio to the PCM pipe.
	if (audioModule != nullptr)
		player->setTargetAudioModule(audioModule);
	return player;
}

void ChataigneVideoLayer::generateClipThumbnails(VideoLayerClip* clip)
{
	MPVPlayer::generateClipThumbnailsAsync(clip);
}

SequenceLayerPanel* ChataigneVideoLayer::getPanel()
{
	return new ChataigneVideoLayerPanel(this);
}

SequenceLayerTimeline* ChataigneVideoLayer::getTimelineUI()
{
	return new ChataigneVideoLayerTimeline(this);
}
