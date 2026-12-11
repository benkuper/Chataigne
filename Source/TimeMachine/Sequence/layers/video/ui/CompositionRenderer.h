/*
  ==============================================================================

	CompositionRenderer.h
	GL compositor for the video signal.

	The message thread snapshots the active timeline cues. The holder's GL thread
	uses that snapshot to render each video into a framebuffer and composite the
	textures for each registered CompositionSurface. It reads the result back into
	an image for the surface to paint.

	Surfaces are plain JUCE components (no native OpenGL child windows) : that
	keeps them glitch-free inside organicui panels.

  ==============================================================================
*/

#pragma once

#include "JuceHeader.h"
#include "../VideoGLContext.h"
#include <memory>

class VideoLayer;
class VideoLayerClip;
class VideoPlayerEngine;
class Sequence;

namespace CompositionRenderer
{
	struct Cue
	{
		// Used as identities by the GL thread. Timeline objects stay on the message thread.
		const Sequence* sequence = nullptr;
		const VideoLayer* layer = nullptr;
		const VideoLayerClip* clip = nullptr;
		VideoPlayerEngine* engine = nullptr;
		juce::String filePath;
		float opacity = 1.0f;
		float scaleX = 1.0f;
		float scaleY = 1.0f;
		float xPercent = 0.0f;
		float yPercent = 0.0f;
		int blendMode = 0;
		uint64_t outputId = 0;
		double thumbnailTime = -1.0;
		double thumbnailSpacing = 0.35;
		std::function<void(const juce::Image&)> cacheThumbnail;
		// Probe / poster cues: decode + thumbnail only, never composite to outputs.
		bool thumbnailOnly = false;
	};

	struct SceneSettings
	{
		bool blackBackground = false;
		bool testCard = false;
		// Real pixel resolution of the monitor the test card is shown on. The
		// card prints it instead of a hardcoded value.
		int testCardMonitorWidth = 0;
		int testCardMonitorHeight = 0;

		bool featherEnabled = false;
		float featherAmount = 1.0f; // 0..1 strength at the very edge
		float featherLeft = 0;      // fade widths, in % of width/height
		float featherRight = 0;
		float featherTop = 0;
		float featherBottom = 0;

		// Output warp (Video monitor out). Corners/mesh are normalized 0..1 with
		// (0,0) = top-left of the window and (1,1) = bottom-right.
		bool cornerCorrection = false;
		float cornerTL[2] { 0.0f, 0.0f };
		float cornerTR[2] { 1.0f, 0.0f };
		float cornerBR[2] { 1.0f, 1.0f };
		float cornerBL[2] { 0.0f, 1.0f };

		// Phase-2 mesh warp. When enabled, meshPoints replaces the single quad.
		// Grid is (meshCols+1) by (meshRows+1) control points, row-major, xy pairs.
		bool meshWarp = false;
		enum class MeshWarpMode { Bezier = 0, Linear = 1 };
		MeshWarpMode meshWarpMode = MeshWarpMode::Bezier;
		int meshCols = 4; // subdivisions on X (2..8)
		int meshRows = 4; // subdivisions on Y (2..8)
		static constexpr int kMaxMeshDiv = 8;
		static constexpr int kMaxMeshPoints = (kMaxMeshDiv + 1) * (kMaxMeshDiv + 1);
		float meshPoints[kMaxMeshPoints * 2] {};
		bool meshPointsValid = false;

		void resetCorners()
		{
			cornerTL[0] = 0.0f; cornerTL[1] = 0.0f;
			cornerTR[0] = 1.0f; cornerTR[1] = 0.0f;
			cornerBR[0] = 1.0f; cornerBR[1] = 1.0f;
			cornerBL[0] = 0.0f; cornerBL[1] = 1.0f;
		}

		void initMeshFromCorners()
		{
			const int cols = juce::jlimit(1, kMaxMeshDiv, meshCols);
			const int rows = juce::jlimit(1, kMaxMeshDiv, meshRows);
			meshCols = cols;
			meshRows = rows;
			for (int j = 0; j <= rows; ++j)
			{
				const float v = (float) j / (float) rows;
				const float leftX = cornerTL[0] + (cornerBL[0] - cornerTL[0]) * v;
				const float leftY = cornerTL[1] + (cornerBL[1] - cornerTL[1]) * v;
				const float rightX = cornerTR[0] + (cornerBR[0] - cornerTR[0]) * v;
				const float rightY = cornerTR[1] + (cornerBR[1] - cornerTR[1]) * v;
				for (int i = 0; i <= cols; ++i)
				{
					const float u = (float) i / (float) cols;
					const int idx = (j * (cols + 1) + i) * 2;
					meshPoints[idx] = leftX + (rightX - leftX) * u;
					meshPoints[idx + 1] = leftY + (rightY - leftY) * u;
				}
			}
			meshPointsValid = true;
		}
	};

	// Message thread. Publish the timeline state and remove retiring players
	// before their deferred OpenGL cleanup.
	void updateActiveCues();
	void clearActiveCues();
	void removePlayer(VideoPlayerEngine* player);

	// Holder GL thread. Create mpv render contexts for any player that already
	// has a file queued but was loaded before the first GL frame.
	void prepareDeferredPlayerGL();

	// Holder GL thread. Render the layers and all output surfaces from one snapshot.
	void renderFrame();
	void releaseGLResources();
	// Message thread. Paint on-screen surfaces whose image changed since the
	// previous display refresh. NDI/OMT do not use this.
	void presentOnVsync();
	// Message thread. When a display link is pacing presentation, UI surfaces
	// stop their own 16 ms repaint timers and playback players lock to that refresh.
	void setDisplayLinkPacing(bool enabled);
	// Any thread. True only after a display link has started. Windows and Linux
	// stay false and keep the b4 presentation clock.
	bool isDisplayLinkPacing();
	// Message thread. After detaching the holder, finish any retirements that
	// were queued while the message loop was shutting down.
	void drainRetiredSurfaces();

	// A display surface that hosts the composition : a plain JUCE component.
	// It has no OpenGL context of its own — it is composited on the holder GL
	// thread (renderSurfaces) and publishes a CPU image that paint() blits, so
	// it can live safely inside organicui panels without a native GL child
	// window glitching the UI.
	class CompositionSurface :
		public juce::Component,
		private juce::Timer,
		private juce::AsyncUpdater
	{
	public:
		enum class Presentation { buffered, display };
		using Ptr = std::shared_ptr<CompositionSurface>;
		static Ptr create(VideoGLContext* holder, Presentation presentation = Presentation::buffered);
		~CompositionSurface() override;

		void setSceneSettings(const SceneSettings&);

		// Optional filtering (preview panel).
		std::atomic<Sequence*> sequenceFilter { nullptr };
		std::atomic<VideoLayer*> layerFilter { nullptr };
		// VideoRouteId of the destination to show. With lockOutputFilter, 0 = none.
		std::atomic<uint64_t> outputFilter { 0 };
		std::atomic<bool> lockOutputFilter { false }; // true: match outputFilter only; false: 0 = unrestricted

		// Minimum milliseconds between CPU read-backs on the holder GL thread.
		// Displays follow the holder cadence. NDI/OMT should match their output FPS so unused
		// glReadPixels are not done at 60 Hz while sending at 15–30.
		void setReadbackIntervalMs(int ms);
		int getReadbackIntervalMs() const;

		// NDI/OMT heads are not on-screen Components : skip the 60 Hz UI timer
		// and the CPU row-flip used only for JUCE painting.
		void setUIRepaintEnabled(bool enabled);

		// Message thread. Starts or stops inclusion in the composition.
		void showGL();
		void hideGL();

		// Holder GL thread only : composites this surface and reads the result
		// back into latestImage (painted on the message thread).
		void renderSurfaceGL(const juce::Array<Cue>& cues);
		void releaseResourcesGL();
		juce::Image getLatestImage();

		// Latest BGRA pixels in GL order (bottom row first). For NDI, point at
		// the last row with a negative line stride to avoid a CPU flip.
		bool getLatestBGRASize(int& width, int& height, int& rowBytes);
		// dest must already be large enough (rowBytes*height); returns false if empty/too small.
		bool copyLatestBGRATo(juce::uint8* dest, size_t destBytes, int& width, int& height, int& rowBytes);

		void paint(juce::Graphics& g) override;
		void resized() override;
		void presentLatestOnVsync();
		void followDisplayLink();

	private:
		CompositionSurface(VideoGLContext* holder, Presentation presentation);
		std::weak_ptr<CompositionSurface> self;
		std::atomic<uint64_t> logicalSize { 0 };
		void timerCallback() override;
		void handleAsyncUpdate() override;
		void publishDisplayFrame(int w, int h);
		SceneSettings getSceneSettings() const;
		SceneSettings settings;
		juce::CriticalSection settingsLock;
		struct CompositedLayer
		{
			uint64_t frameId;
			GLuint texture;
			juce::Rectangle<float> bounds;
			float opacity;
			int blendMode;
			bool operator==(const CompositedLayer& other) const
			{
				return frameId == other.frameId && texture == other.texture && bounds == other.bounds
					&& opacity == other.opacity && blendMode == other.blendMode;
			}
		};
		juce::Array<CompositedLayer> currentLayers, publishedLayers;
		SceneSettings publishedScene;
		bool hasPublishedDisplayFrame = false;
#if JUCE_WINDOWS
		std::atomic<uint64_t> displayPaintSize { 0 }; // physical width and height packed together
#endif

		// Test card. The static part (checkerboard, grid, diagonals, circles,
		// greyscale ramp, colour ramp, logo, wordmark, resolution) is baked once
		// per size; only the diagonal white sweep and the clock are refreshed per
		// frame, each as its own small texture, so nothing has to be re-rasterised
		// at full resolution while the card is on screen.
		void renderTestCardGL(const SceneSettings& scene, juce::OpenGLFrameBuffer*& src,
			juce::OpenGLFrameBuffer& ping, juce::OpenGLFrameBuffer& pong,
			int w, int h);

		VideoGLContext* vidHolder = nullptr;
		const Presentation presentation;

		std::atomic<bool> isShown { false };

		struct GLTargets
		{
			juce::OpenGLFrameBuffer pingFB, pongFB;
			GLuint testCardStaticTexture = 0;
			GLuint testCardSweepTexture = 0;
			GLuint testCardClockTexture = 0;
			void release();
		};
		std::unique_ptr<GLTargets> glTargets;
		int fbWidth = 0;
		int fbHeight = 0;

		// Static part of the test card, re-baked when the surface size or the
		// reported monitor resolution changes.
		int testCardStaticWidth = 0;
		int testCardStaticHeight = 0;
		juce::String testCardStaticLabel;

		// Clock : re-uploaded only when the printed string changes.
		int testCardClockWidth = 0;
		int testCardClockHeight = 0;
		juce::String testCardClockLabel;

		// Image last produced on the holder GL thread, painted on the UI thread.
		juce::Image latestImage;
		std::atomic<juce::uint32> imageGeneration { 0 };
		juce::uint32 paintedGeneration = 0;
		juce::Image displayBackImage;
		juce::CriticalSection imageLock;

		// Persistent GL read-back (BGRA, bottom-up). Avoids per-frame malloc.
		juce::HeapBlock<juce::uint8> pixelBuffer;
		size_t pixelCapacity = 0;
		int pixelWidth = 0;
		int pixelHeight = 0;
		int pixelRowBytes = 0;

		// Per-surface read-back throttle (holder thread) : caps CPU read-backs
		// while the holder composites continuously.
		uint32 lastReadbackTime = 0;
		std::atomic<int> readbackIntervalMs { 16 };
		std::atomic<bool> uiRepaintEnabled { true };

		JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(CompositionSurface)
	};

	// Publishes the same GL composition used by the preview and monitor panels
	// through the existing Spout/Syphon sender.
	class SharedTextureOutput : private SharedTextureSender::SharedTextureListener
	{
	public:
		SharedTextureOutput(Sequence* sequenceFilter, VideoLayer* layerFilter);
		~SharedTextureOutput() override;
		void configure(bool enabled, const juce::String& name, int width, int height);

	private:
		void drawSharedTexture(juce::Graphics& g, juce::Rectangle<int> bounds) override;
		Sequence* const sequenceFilter;
		VideoLayer* const layerFilter;
		CompositionSurface::Ptr surface;
		SharedTextureSender* sender = nullptr;
	};
}
