/*
  ==============================================================================

    VideoMonitorOutModule.h
    Created: 28 Sep 2026

    Hardware module that opens a borderless full-screen output window on a chosen
    monitor, duplicating the composition signal (the same picture the Composition
    Video panel shows). Black background by default.

    The whole signal (composition, test card overlay, edge feather, corner/mesh
    warp) is produced by a CompositionSurface on the shared OpenGL context.

    Options :
    - Monitor : which monitor the window appears on ("None" closes it)
    - Test Card : generative SMPTE-style test card overlaid on the signal
    - Edge feather : optional fade of the window edges to black
    - Corner correction : 4-point keystone / output warp
    - Mesh warp : denser control grid for soft mapping, with Bezier or Linear mode

  ==============================================================================
*/

#pragma once

#include "JuceHeader.h"
#include "TimeMachine/Sequence/layers/video/ui/CompositionRenderer.h"

class VideoMonitorOutModule;

class VideoMonitorOutWindow :
	public juce::Component
{
public:
	VideoMonitorOutWindow(VideoMonitorOutModule* _module);
	~VideoMonitorOutWindow();

	void resized() override;
	void paintOverChildren(juce::Graphics& g) override;
	void mouseDown(const juce::MouseEvent& e) override;
	void mouseDrag(const juce::MouseEvent& e) override;
	void mouseUp(const juce::MouseEvent& e) override;
	bool keyPressed(const juce::KeyPress& key) override;

	// Pushes the module's Test Card / Edge Feather / warp parameters into the surface.
	void updateSettings();
	void updateEditInteraction();
	void stopPresentation();

private:
	void updateMonitorResolution(CompositionRenderer::SceneSettings& scene) const;
	int hitTestHandle(juce::Point<float> localPos) const;
	void applyHandleDrag(int handleIndex, juce::Point<float> localPos);
	juce::Point<float> handlePositionNorm(int handleIndex) const;
	juce::Point<float> handleDisplayPos(int handleIndex) const;
	int handleCount() const;
	bool isEditingMesh() const;

	VideoMonitorOutModule* module;
	CompositionRenderer::CompositionSurface::Ptr surface;

	int dragHandle = -1;
	juce::Point<float> dragStartPoint;
	juce::Point<float> dragStartPosition;
	int dragHandleCount = 0;
	int dragMeshColumns = 0;
	bool dragIsMesh = false;

	JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(VideoMonitorOutWindow)
};

class VideoMonitorOutModule :
	public Module
#if JUCE_WINDOWS
	, public KeyboardHooker::Listener
#endif
{
public:
	VideoMonitorOutModule();
	~VideoMonitorOutModule();

	// Stable id for exclusive layer routing / CompositionSurface filtering.
	uint64_t routeId = 0;

	EnumParameter* monitor = nullptr;
	BoolParameter* testCard = nullptr;

	BoolParameter* featherEnabled = nullptr;
	FloatParameter* featherAmount = nullptr;
	FloatParameter* featherLeft = nullptr;
	FloatParameter* featherRight = nullptr;
	FloatParameter* featherTop = nullptr;
	FloatParameter* featherBottom = nullptr;

	BoolParameter* cornerCorrection = nullptr;
	FloatParameter* cornerTLX = nullptr;
	FloatParameter* cornerTLY = nullptr;
	FloatParameter* cornerTRX = nullptr;
	FloatParameter* cornerTRY = nullptr;
	FloatParameter* cornerBRX = nullptr;
	FloatParameter* cornerBRY = nullptr;
	FloatParameter* cornerBLX = nullptr;
	FloatParameter* cornerBLY = nullptr;
	BoolParameter* editCorners = nullptr;
	Trigger* resetCorners = nullptr;

	BoolParameter* meshWarp = nullptr;
	EnumParameter* meshWarpMode = nullptr;
	IntParameter* meshCols = nullptr;
	IntParameter* meshRows = nullptr;
	BoolParameter* editMesh = nullptr;
	Trigger* resetMesh = nullptr;

	// Runtime mesh points (normalized 0..1). Saved via getJSONData/loadJSONData.
	float meshPoints[CompositionRenderer::SceneSettings::kMaxMeshPoints * 2] {};
	bool meshPointsValid = false;

	std::unique_ptr<VideoMonitorOutWindow> window;

	void closeVideoOutputWindow();
	void destroyWindow();
	void resetCornerParams();
	void resetMeshPoints();
	void ensureMeshInitialized();
	void syncCornersIntoMeshBoundary();

	// Copy warp / feather / test-card look into a CompositionSurface (monitor window
	// or Composition Video panel preview of this destination).
	void applyOutputLookTo(CompositionRenderer::SceneSettings& settings) const;

	// Pixel size of the active output (window bounds, else selected/main display).
	// Used by Composition Video to letterbox the preview to the same aspect.
	bool getOutputSize(int& width, int& height) const;

	String getTypeString() const override { return "Video monitor out"; }
	static VideoMonitorOutModule* create() { return new VideoMonitorOutModule(); }

	void onContainerParameterChangedInternal(Parameter* p) override;
	void onControllableFeedbackUpdateInternal(ControllableContainer* cc, Controllable* c) override;
	void clearItem() override;

	var getJSONData(bool includeNonOverriden = false) override;
	void loadJSONDataItemInternal(var data) override;

private:
	void updateMonitorOptions();
	void updateWindow();
	void onWarpParamChanged();

#if JUCE_WINDOWS
	void keyChanged(int keyCode, bool pressed) override;
#endif
};
