/*
  ==============================================================================

	MPVPlayer.h
	Ported from MapGyver (Golden-Geek), adapted to Chataigne :
	- AudioManager is replaced by the host AudioModule (resolved from the
	  ModuleManager). The PCM pipe also feeds NDI without a Sound Card.
	- GlContextHolder is replaced by VideoGLContext (Chataigne source).

  ==============================================================================
*/

#pragma once

#include "Module/ModuleIncludes.h"

#include "mpv/client.h"
#include "mpv/render_gl.h"

#include "juce_timeline/timeline/Sequence/Layer/layers/video/VideoPlayerEngine.h"
#include "VideoAudioProcessor.h"

#include <vector>
#include <atomic>
#include <cstdint>

class MPVPlayer;
class VideoLayerClip;
class VideoGLContext;

class MPVTimers :
	public Timer
{
public:
	juce_DeclareSingleton(MPVTimers, true);
	MPVTimers();
	~MPVTimers();

	Array<MPVPlayer*> players;

	void registerMPV(MPVPlayer* vm);
	void unregisterMPV(MPVPlayer* vm);
	// Holder GL thread, once per presented refresh. Tells libmpv when the
	// display actually flipped so display-sync can repeat frames evenly.
	// Players that stayed on desync ignore it.
	void reportPresentedFrames();
	// Message thread. Switch existing players to display-desync once a display
	// link is pacing. No effect on Windows and Linux, where no link starts.
	void enableDisplaySync();

	void timerCallback() override;

private:
	juce::CriticalSection playersLock;
};

class MPVPlayer :
	public VideoPlayerEngine,
	public AudioModule::AudioModuleListener
{
public:
	// Playback: libmpv VO + audio for the timeline. Probe: headless vo=null used
	// only to read duration/metadata without a render context.
	enum class Mode { Playback, Probe };

	explicit MPVPlayer(Mode mode = Mode::Playback);
	~MPVPlayer();

	Mode getMode() const { return playerMode; }

	String filePath;
	// Media in-point for the next/current loadfile (trimmed snippet start).
	double pendingLoadStart = 0.0;
	// Kept alive while issuing the async start property / loadfile.
	String pendingLoadStartOpt;

	mpv_handle* mpv = nullptr;
	mpv_render_context* mpv_gl = nullptr;

	int currentPos = 0;

	void clear();

	// VideoPlayerEngine interface implementation
	bool load(const String& filePath, double startTime = 0.0) override;
	void unload() override;
	void play() override;
	void pause() override;
	void stop() override;
	bool isPlaying() const override;
	bool reachedEOF() const override { return eofReached; }
	void setPosition(double pos) override;
	void setPositionForced(double pos) override;
	double getPosition() const override;
	double getDuration() const override;
	bool isSeeking() const override;
	void setPlaySpeed(float speed) override;
	float getPlaySpeed() const override;
	void setVolume(float volume) override;
	void applyVolumeToMpv();
	float getVolume() const override;
	void setLoop(bool loop) override;
	bool getLoop() const override;
	int getVideoWidth() const override;
	int getVideoHeight() const override;
	int getNumChannels() const override;
	void setupGL() override;
	// Pump mpv_render_context_update before FILE_LOADED (advanced-control).
	void tickGL();
	void renderGL(juce::OpenGLFrameBuffer& frameBuffer) override;
	bool renderFrameGL(juce::OpenGLFrameBuffer& frameBuffer, bool forceRedraw);
	bool isFileLoaded() const override { return fileInfo.fileLoaded; }
	juce::String getFilePath() const override { return filePath; }
	bool isGLInit() const override { return mpv_gl != nullptr; }
	AudioProcessor* getAudioProcessor() override;
	void pullEvents() override;

	// MPV-specific methods
	void loadFile();
	void stopGLUpdates();
	void clearGL();
	bool isShutdownComplete() const { return shutdownComplete.load(); }
	bool isShuttingDown() const { return shutdownRequested.load(std::memory_order_relaxed); }
	void abandonForProcessExit();

	static void destroyAfterShutdown(std::unique_ptr<MPVPlayer> player);
	static void drainDeferredPlayers();
	static bool hasDeferredPlayers();

	// Offline filmstrip for the timeline clip bar (message-thread safe callbacks).
	static void generateClipThumbnailsAsync(VideoLayerClip* clip);

	// MPV Stuff
	void onMPVUpdate();
	void onMPVWakeup();
	void reportPresentedFrame();
	void enableDisplaySync();

	// Internal state
	bool shouldLoop = false;
	float currentVolume = 1.0f;
	float currentSpeed = 1.0f;
	// Stable storage for mpv_set_property_async (must outlive the call queue).
	double pendingSpeed = 1.0;
	double pendingVolumePercent = 100.0;

	//Audio
	class AudioPipeThread : public Thread
	{
	public:
		AudioPipeThread(MPVPlayer* owner, String pipePath);
		~AudioPipeThread() override;
		void run() override;
		void shutdown();

	private:
		bool connected = false;
		MPVPlayer* owner;
		String pipePath;
#if JUCE_WINDOWS
		HANDLE pipeHandle = INVALID_HANDLE_VALUE;
#else
		int fifoFd = -1;
		// Held open from construction so ao=pcm can open the FIFO for write
		// even before run() starts (CoreAudio→NDI switch used to deadlock).
		int keeperFd = -1;
#endif
		std::vector<float> readBuffer;
		// Absorbs ao_pcm's ~64k-sample start burst so fwrite() never blocks the
		// mpv playback thread (that stall froze video for ~1.5s while audio ran).
		std::vector<float> stagingBuffer;
	};

	std::unique_ptr<AudioPipeThread> pipeThread;
	String uniquePipePath;
	// Pipe thread drops staged PCM on seek/flush/AO switch (silence must not linger).
	std::atomic<bool> pipeStagingReset{ false };

	// Audio Processor Graph
	CriticalSection pipeProcessorLock;
	AudioProcessorGraph::NodeID audioNodeID;
	VideoAudioProcessor* audioProcessor = nullptr;
	AudioModule* audioModuleResolved = nullptr;
	// Layer-selected Sound Card target. nullptr = no local audio module.
	AudioModule* targetAudioModule = nullptr;
	bool usingAudioPipe = false;
	bool usingCoreAudio = false;
	// One-shot per loadfile: applying CoreAudio (or cycling ao) can re-fire
	// FILE_LOADED; without this guard refreshAudioBackend loops forever.
	bool audioBackendReadyForFile = false;

	// NDI routing and mpv PCM sample rate (read by the PCM pipe thread).
	std::atomic<uint64_t> ndiRouteId { 0 };
	std::atomic<int> pcmSampleRate { 48000 };

	void setTargetAudioModule(AudioModule* module);
	void setEffectChain(std::shared_ptr<VSTChain> chain);
	void detachFromAudioModule();
	void setNdiRouteId(uint64_t id);
	void tearDownAudioGraph();
	void setupAudio();
	// Sound Card and NDI both use the PCM pipe into the Sound Card graph.
	void refreshAudioBackend();
	void audioSetupChanged() override;
	void audioModuleEnabledChanged(AudioModule* module) override;
	void audioModuleWillBeDestroyed(AudioModule* module) override;

	//Helpers
	int getMPVIntProperty(const char* name);
	double getMPVDoubleProperty(const char* name) const;
	String getMPVStringProperty(const char* name);
	void setPlaySpeedInternal(double speed);

	struct FileInfo
	{
		bool fileLoaded = false;
		int width = 0;
		int height = 0;
		double duration = 0;
		int numChannels = 0;
	};
	FileInfo fileInfo;
	int pendingFileInfoMask = 0;
	// True between FILE_LOADED async meta query and notifyFileLoaded.
	bool fileMetaQueryActive = false;
	// Size can make isFileLoaded()/display ready before duration settles; this
	// tracks whether VideoLayer has been notified (needs duration for clip length).
	bool fileListenersNotified = false;
	int sizeRetryCount = 0;
	bool sizeRetryPending = false;
	Mode playerMode = Mode::Playback;
	// Set by load() when it was asked for the file the player already holds (two
	// clips of a layer can share a source, e.g. after a clip was split) : the layer
	// is notified of the load from pullEvents() instead of by an mpv event.
	bool pendingSameFileNotify = false;
	bool eofReached = false;
	std::atomic<bool> playbackActive{ false };
	// Cached mpv state, fed by observed properties : lets isPlaying()/getPosition()
	// return without a blocking mpv_get_property round-trip on the message thread.
	std::atomic<bool> pausedState{ true };
	std::atomic<double> lastTimePos{ 0.0 };
	std::atomic<double> lastSeekTarget{ -1.0 };
	std::atomic<juce::uint32> lastSeekWallMs{ 0 };
	std::atomic<bool> seekingState{ false };
	// play() while a seek is in flight — unpause once seeking clears.
	bool pendingPlayAfterSeek = false;
	std::atomic<bool> shutdownRequested{ false };
	std::atomic<bool> shutdownCommandComplete{ false };
	std::atomic<bool> shutdownComplete{ false };

	std::atomic<bool> frameUpdatePending{ false };
	bool glFramePending = false; // holder GL thread only
	// Set only when video-sync=display-desync was accepted. report_swap stays
	// off for desync, which is the clock Windows keeps.
	std::atomic<bool> usesDisplaySync { false };

private:
	friend class MPVDeferredCleaner;
	void setupMPV();
	void startAudioPipe();
	VideoGLContext* glHolder = nullptr;
	enum class DeferredCleanup { waitingForStop, waitingForGL, ready };
	std::atomic<DeferredCleanup> deferredCleanup { DeferredCleanup::waitingForStop };
};
