/*
  ==============================================================================

    ChataigneVideoLayer.h
    Created: 26 Sep 2026

  ==============================================================================
*/

#pragma once

#include "Module/ModuleIncludes.h"
#include <atomic>
#include <cstdint>

class ChataigneSequence;
class ChataigneVideoLayer;
namespace CompositionRenderer { class SharedTextureOutput; }

class ChataigneVideoLayerListener
{
public:
	virtual ~ChataigneVideoLayerListener() {}
	virtual void targetAudioModuleChanged(ChataigneVideoLayer*) {}
};

class ChataigneVideoLayer :
	public VideoLayer,
	public ModuleManager::ManagerListener,
	public AudioModule::AudioModuleListener
{
public:
	ChataigneVideoLayer(ChataigneSequence* sequence, var params);
	~ChataigneVideoLayer();

	ChataigneSequence* chataigneSequence;
	FloatParameter* alpha = nullptr;
	// Exclusive program destination: Video monitor out module or NDI Output.
	// Short name kept as ndiOutput so older projects restore their NDI target.
	TargetParameter* videoOutput = nullptr;
	// Cue routing id for CompositionSurface filters (0 = None).
	std::atomic<uint64_t> videoRouteId { 0 };
	void updateVideoOutput();
	void syncPlaybackState() override;

	AudioModule* audioModule = nullptr;
	void setAudioModule(AudioModule* newModule);
	void applyAudioModuleToPlayers();

	BoolParameter* spoutOutput;
	StringParameter* spoutName;
	IntParameter* spoutWidth;
	IntParameter* spoutHeight;
	std::unique_ptr<CompositionRenderer::SharedTextureOutput> sharedTextureOutput;

	void updateSharedTextureOutput();
	void onContainerParameterChangedInternal(Parameter* p) override;
	void afterLoadJSONDataInternal() override;
	void clearItem() override;

	void itemAdded(Module* m) override;
	void itemsAdded(Array<Module*> modules) override;
	void itemRemoved(Module* m) override;
	void itemsRemoved(Array<Module*> modules) override;
	void audioModuleWillBeDestroyed(AudioModule* module) override;
	void audioModuleEnabledChanged(AudioModule* module) override;

	float getVolumeFactor() override;

	var getJSONData(bool includeNonOverriden = false) override;
	void loadJSONDataInternal(var data) override;

	// Factory : provides the mpv-backed engine for the base VideoLayer.
	virtual VideoPlayerEngine* createVideoPlayer() override;
	VideoLayerClip* createVideoClip() override;
	void generateClipThumbnails(VideoLayerClip* clip) override;

	virtual SequenceLayerPanel* getPanel() override;
	virtual SequenceLayerTimeline* getTimelineUI() override;

	static ChataigneVideoLayer* create(Sequence* sequence, var params) { return new ChataigneVideoLayer((ChataigneSequence*)sequence, params); }

	virtual String getTypeString() const override { return "Video"; }

	ListenerList<ChataigneVideoLayerListener> videoLayerListeners;
	void addVideoLayerListener(ChataigneVideoLayerListener* l) { videoLayerListeners.add(l); }
	void removeVideoLayerListener(ChataigneVideoLayerListener* l) { videoLayerListeners.remove(l); }

private:
	void releasePlayer(std::unique_ptr<VideoPlayerEngine>&);
	void releasePlayersIfEmpty();

	JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ChataigneVideoLayer)
};
