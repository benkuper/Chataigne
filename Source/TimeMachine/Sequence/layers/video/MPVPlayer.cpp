/*
  ==============================================================================

	MPVPlayer.cpp
	Ported from MapGyver (Golden-Geek), adapted to Chataigne :
	- AudioManager is replaced by the host AudioModule (resolved from the
	  ModuleManager). The PCM pipe also feeds NDI without a Sound Card.
	- GlContextHolder is replaced by VideoGLContext (Chataigne source).

  ==============================================================================
*/

#include "TimeMachine/TimeMachineIncludes.h"
#include "MPVPlayer.h"
#include "MPVRuntimeCompat.h"
#include "Module/modules/video/NDIOutModule.h"
#include <chrono>
#include <cstring>
#if !JUCE_WINDOWS
#include <cerrno>
#include <dlfcn.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#include "VideoGLContext.h"
#include "ui/CompositionRenderer.h"

#include <map>
#include <vector>
#include <memory>

using namespace juce;
using namespace juce::gl;

namespace {
	constexpr uint64_t kReqDuration = 1;
	constexpr uint64_t kReqWidth = 2;
	constexpr uint64_t kReqHeight = 3;
	constexpr uint64_t kReqChannels = 4;
	constexpr uint64_t kReqShutdownStop = 5;
	constexpr uint64_t kReqSampleRate = 6;

	constexpr int kMaskDuration = 1 << 0;
	constexpr int kMaskWidth = 1 << 1;
	constexpr int kMaskHeight = 1 << 2;
	// Size alone is enough to start presenting frames. Duration must also be
	// settled before notifyFileLoaded — otherwise VideoLayer applies 0 and
	// clamps new clips to 0.1s. Do NOT wait on audio-params: stills / video-only
	// files can leave those replies late or missing (blank Composition).
	constexpr int kMaskSize = kMaskWidth | kMaskHeight;
	constexpr int kMaskFileReady = kMaskDuration | kMaskSize;
}

class MPVDeferredCleaner final : private Timer
{
public:
	static MPVDeferredCleaner& getInstance()
	{
		auto*& instance = instanceStorage();
		if (instance == nullptr)
			instance = new MPVDeferredCleaner();
		return *instance;
	}

	static void drainAndDelete()
	{
		auto*& instance = instanceStorage();
		if (instance == nullptr)
			return;

		instance->drain();
		delete instance;
		instance = nullptr;
	}

	static bool hasPendingPlayers()
	{
		auto* instance = instanceStorage();
		return instance != nullptr && !instance->players.empty();
	}

	void add(std::unique_ptr<MPVPlayer> player)
	{
		jassert(MessageManager::getInstance()->isThisTheMessageThread());
		players.push_back(std::move(player));
		startTimer(10);
	}

	void drain()
	{
		jassert(MessageManager::getInstance()->isThisTheMessageThread());
		stopTimer();

		// This path is used only while the application is exiting. Never enter MPV
		// or wait for its GL/decoder threads here: detach application-owned resources
		// and leave the native handles for the operating system's process teardown.
		for (auto& player : players)
		{
			player->abandonForProcessExit();
			(void)player.release();
		}
		players.clear();
	}

private:
	std::vector<std::unique_ptr<MPVPlayer>> players;

	static MPVDeferredCleaner*& instanceStorage()
	{
		static MPVDeferredCleaner* instance = nullptr;
		return instance;
	}

	void cleanupReadyPlayers()
	{
		for (int i = (int)players.size(); --i >= 0;)
		{
			auto* player = players[(size_t)i].get();
			if (!player->isShutdownComplete())
				continue;

			const auto cleanup = player->deferredCleanup.load();
			if (cleanup == MPVPlayer::DeferredCleanup::waitingForGL)
				continue;

			// Finish any frame that still holds this player before freeing it.
			// Queue the cleanup once. The holder stays alive until the player dies.
			if (cleanup == MPVPlayer::DeferredCleanup::waitingForStop
				&& player->glHolder != nullptr && player->glHolder->getRawContext() != nullptr)
			{
				player->deferredCleanup.store(MPVPlayer::DeferredCleanup::waitingForGL);
				player->glHolder->callOnGLThread([player](juce::OpenGLContext&)
					{
						player->clearGL();
						player->deferredCleanup.store(MPVPlayer::DeferredCleanup::ready);
					}, false);
				continue;
			}

			if (!player->isGLInit())
				players.erase(players.begin() + i);
		}
	}

	void timerCallback() override
	{
		// Do not rely solely on MPVTimers: that singleton is deliberately torn
		// down during application shutdown.
		for (auto& player : players)
			player->pullEvents();

		cleanupReadyPlayers();

		if (players.empty())
			stopTimer();
	}
};

// ==============================================================================
// HELPER: OpenGL proc address for libmpv
// ==============================================================================
void* get_gl_proc_address(void* /*ctx*/, const char* name)
{
	// Prefer the active JUCE context loader on every platform. Platform-only
	// lookups miss extension entry points and can leave mpv_render_context_create
	// half-initialised (blank composition until something else warms GL).
	if (OpenGLHelpers::isContextActive())
	{
		if (void* p = OpenGLHelpers::getExtensionFunction(name))
			return p;
	}

#if JUCE_WINDOWS
	static HMODULE glModule = []() -> HMODULE
	{
		if (HMODULE existing = GetModuleHandleA("opengl32.dll"))
			return existing;
		return LoadLibraryA("opengl32.dll");
	}();

	using wglProc = void* (__stdcall*)(const char*);
	static wglProc wgl_get_proc_address = glModule != nullptr
		? (wglProc) GetProcAddress(glModule, "wglGetProcAddress")
		: nullptr;

	void* p = nullptr;
	if (wgl_get_proc_address != nullptr)
		p = wgl_get_proc_address(name);

	if (p == nullptr || p == (void*) 0x1 || p == (void*) 0x2 || p == (void*) 0x3 || p == (void*) -1)
		p = glModule != nullptr ? (void*) GetProcAddress(glModule, name) : nullptr;

	return p;
#else
	void* symbol = dlsym(RTLD_DEFAULT, name);
#if JUCE_MAC
	if (symbol == nullptr)
	{
		static void* glLib = dlopen("/System/Library/Frameworks/OpenGL.framework/OpenGL", RTLD_LAZY | RTLD_LOCAL);
		if (glLib != nullptr)
			symbol = dlsym(glLib, name);
	}
#endif
#if JUCE_LINUX
	if (symbol == nullptr)
	{
		using GLXGetProcAddress = void* (*)(const unsigned char*);
		auto glxGetProcAddress = reinterpret_cast<GLXGetProcAddress>(dlsym(RTLD_DEFAULT, "glXGetProcAddressARB"));
		if (glxGetProcAddress != nullptr)
			symbol = glxGetProcAddress(reinterpret_cast<const unsigned char*>(name));
	}
#endif
	return symbol;
#endif
}

static void wakeVideoGLHolder()
{
	if (auto* holder = VideoGLContext::getInstanceWithoutCreating())
		holder->requestRender();
}


void mpv_update(void* ctx) { ((MPVPlayer*)ctx)->onMPVUpdate(); }
void mpv_wakeup(void* ctx) { ((MPVPlayer*)ctx)->onMPVWakeup(); }
// ==============================================================================


MPVPlayer::MPVPlayer(Mode mode) :
	playerMode(mode)
{
}

void MPVPlayer::startAudioPipe()
{
	if (pipeThread == nullptr)
	{
		const auto id = Uuid().toString();
#if JUCE_WINDOWS
		uniquePipePath = "\\\\.\\pipe\\mpv_audio_" + id;
#else
		uniquePipePath = File::getSpecialLocation(File::tempDirectory)
			.getChildFile("chataigne_mpv_audio_" + id).getFullPathName();
#endif
		pipeThread = std::make_unique<AudioPipeThread>(this, uniquePipePath);
	}

	if (!pipeThread->isThreadRunning()) pipeThread->startThread();
}

MPVPlayer::~MPVPlayer()
{
	clear();
}

void MPVPlayer::clear()
{
	NDIOutModule::removeAudioSource(this);
	if (MPVTimers::getInstanceWithoutCreating())
		MPVTimers::getInstance()->unregisterMPV(this);

	// Stop the reader before the audio graph destroys the processor it feeds.
	if (pipeThread) {
		pipeThread->shutdown();
		pipeThread.reset();
	}

	detachFromAudioModule();

	if (mpv_gl)
	{
		// mpv_render_context_free() must run on the GL thread that created the
		// render context, otherwise the driver may corrupt the shared context.
		if (glHolder != nullptr && juce::OpenGLContext::getCurrentContext() != &glHolder->context)
			glHolder->callOnGLThread([this](juce::OpenGLContext&) { clearGL(); }, true);
		else
			clearGL();
	}

	if (mpv)
	{
		mpv_terminate_destroy(mpv);
		mpv = nullptr;
	}

	if (auto* holder = std::exchange(glHolder, nullptr)) holder->releaseRendering();
}

void MPVPlayer::clearGL()
{
	if (mpv_gl == nullptr)
		return;

	// The OpenGL render context must be destroyed while the same OpenGL
	// context used to create it is current. VideoMedia calls this from its
	// openGLContextClosing callback before unregistering from the GL thread.
	stopGLUpdates();
	mpv_render_context_free(mpv_gl);
	mpv_gl = nullptr;
	glFramePending = false;
}

void MPVPlayer::stopGLUpdates()
{
	if (mpv_gl != nullptr)
		mpv_render_context_set_update_callback(mpv_gl, nullptr, nullptr);
}

void MPVPlayer::destroyAfterShutdown(std::unique_ptr<MPVPlayer> player)
{
	if (player != nullptr && player->mpv != nullptr)
	{
		CompositionRenderer::removePlayer(player.get());
		if (auto* timers = MPVTimers::getInstanceWithoutCreating())
			timers->unregisterMPV(player.get());
		MPVDeferredCleaner::getInstance().add(std::move(player));
	}
}

void MPVPlayer::drainDeferredPlayers()
{
	MPVDeferredCleaner::drainAndDelete();
}

bool MPVPlayer::hasDeferredPlayers()
{
	return MPVDeferredCleaner::hasPendingPlayers();
}

void MPVPlayer::abandonForProcessExit()
{
	// Do not call any MPV API here: this method exists specifically for an MPV
	// instance which stopped responding. The layer already disabled GL updates
	// before it transferred ownership to the deferred cleaner, and this object is
	// intentionally kept alive until the process exits.

	if (auto* timers = MPVTimers::getInstanceWithoutCreating())
		timers->unregisterMPV(this);

	if (pipeThread)
	{
		pipeThread->shutdown();
		pipeThread.reset();
	}

	detachFromAudioModule();
}

void MPVPlayer::setupMPV()
{
	mpv = MPVRuntimeCompat::createClient();
	if (!mpv)
	{
		NLOGERROR("MPV Player", "Could not create mpv context");
		return;
	}

	auto setOption = [this](const char* name, const char* value)
		{
			const int optionResult = mpv_set_option_string(mpv, name, value);
			if (optionResult < 0)
				NLOGWARNING("MPV Player", "Could not set " << name << "=" << value << ": " << mpv_error_string(optionResult));
		};

	// This is a GUI application. Verbose terminal logging adds work for every
	// active decoder and has nowhere useful to go.
	setOption("terminal", "no");
	mpv_set_option_string(mpv, "force-window", "no");
	mpv_set_option_string(mpv, "keep-open", "yes");
	mpv_set_option_string(mpv, "keep-open-pause", "yes");
	setOption("image-display-duration", "inf");

	if (playerMode == Mode::Probe)
	{
		// Headless metadata probe: vo=libmpv without a render context never
		// finishes FILE_LOADED, so clip length stayed at the 10s default.
		setOption("vo", "null");
		setOption("ao", "null");
		setOption("hwdec", "no");
		setOption("sid", "no");
		usingCoreAudio = false;
		usingAudioPipe = false;
	}
	else
	{
		mpv_set_option_string(mpv, "vo", "libmpv");
		mpv_set_option_string(mpv, "hr-seek", "yes");
		mpv_set_option_string(mpv, "hr-seek-framedrop", "yes");
		// Timeline drives play/pause/seek; we present into an FBO. Syncing video
		// to the audio clock (video-sync=audio) made playback hitch for several
		// seconds whenever CoreAudio was opening / buffering after a Sound Card
		// route. display-resample would retune that audio. display-desync locks
		// the picture to a reported refresh and leaves audio on its own clock.
		// It is only used while a display link is pacing that report. Without
		// one (Windows, Linux, or a Mac link that failed to start) playback
		// stays on desync, the clock the Windows build is stable on.
		setOption("video-timing-offset", "0");
		usesDisplaySync.store(false, std::memory_order_relaxed);
		if (CompositionRenderer::isDisplayLinkPacing()
			&& mpv_set_option_string(mpv, "video-sync", "display-desync") >= 0)
		{
			setOption("video-sync-max-video-change", "0.2");
			usesDisplaySync.store(true, std::memory_order_relaxed);
		}
		else
			setOption("video-sync", "desync");
		setOption("framedrop", "vo");
		setOption("opengl-swapinterval", "0");
		// Keep decoding while paused so Play does not wait to refill the queues.
		setOption("vd-queue-enable", "yes");
		setOption("ad-queue-enable", "yes");
		setOption("vd-queue-max-bytes", "50MiB");
		setOption("ad-queue-max-bytes", "4MiB");

		// Leave the alpha channel untouched so layers clipped in the compositor keep
		// their transparency. The default blends the frame over a checkerboard
		// pattern ("tiles"), which paints squares over every transparent area.
		if (mpv_set_option_string(mpv, "background", "none") < 0)
			setOption("background", "0/0/0/0"); // mpv before 0.38 uses a color value.

		// Embedded vo=libmpv into a JUCE FBO: zero-copy hwdec often fails to interop
		// (d3d11va on Windows, videotoolbox on macOS) and leaves a blank composition
		// that may recover later when mpv falls back. Force software decode so the
		// first frame is deterministic on every platform.
		mpv_set_option_string(mpv, "hwdec", "no");
		mpv_set_option_string(mpv, "gpu-api", "opengl");

		setOption("vd-lavc-dr", "no");
		setOption("hwdec-extra-frames", "8");
		setOption("vd-lavc-threads", "4");

		setOption("demuxer-max-bytes", "32MiB");
		setOption("demuxer-max-back-bytes", "8MiB");
		setOption("cache-secs", "10");

		AudioModule* am = targetAudioModule;
		double sampleRate = am != nullptr && am->currentSampleRate > 0 ? (double)am->currentSampleRate : 48000.0;
		pcmSampleRate.store((int)sampleRate, std::memory_order_relaxed);

		// Start silent on every platform. Windows used to open ao=pcm here, but
		// that can block the mpv core on the named-pipe open and then FILE_LOADED
		// never arrives (blank composition, endless reload). PCM is enabled later
		// from refreshAudioBackend() once the file has loaded / NDI needs it.
		setOption("ao", "null");
		usingCoreAudio = false;
		usingAudioPipe = false;
	}

	int result = mpv_initialize(mpv);

	if (result != MPV_ERROR_SUCCESS)
	{
		NLOGERROR("MPV Player", "could not initialize mpv context : " << result << " (" << mpv_error_string(result) << ")");
		mpv_terminate_destroy(mpv);
		mpv = nullptr;
		return;
	}

	mpv_observe_property(mpv, 0, "time-pos", MPV_FORMAT_DOUBLE);
	mpv_observe_property(mpv, 0, "pause", MPV_FORMAT_FLAG);
	mpv_observe_property(mpv, 0, "eof-reached", MPV_FORMAT_FLAG);
	mpv_observe_property(mpv, 0, "idle-active", MPV_FORMAT_FLAG);
	mpv_observe_property(mpv, 0, "seeking", MPV_FORMAT_FLAG);
	// Late size publication (stills / slow demux) must update the compositor; a
	// one-shot async get at FILE_LOADED can still see 0x0.
	mpv_observe_property(mpv, 0, "width", MPV_FORMAT_INT64);
	mpv_observe_property(mpv, 0, "height", MPV_FORMAT_INT64);
	mpv_set_wakeup_callback(mpv, mpv_wakeup, this);
}

void MPVPlayer::loadFile()
{
	if (mpv == nullptr || filePath.isEmpty()) return;

	// A previous unload() leaves shutdownRequested/Complete set. Clear them
	// even on the deferred-GL path — otherwise Composition's isShuttingDown
	// guards skip setupGL forever and video stays blank (test card still works).
	shutdownRequested = false;
	shutdownCommandComplete = false;
	shutdownComplete = false;

	// Playback uses vo=libmpv and must not loadfile until the render context
	// exists — otherwise FILE_LOADED/frames never reach the compositor (blank
	// Composition Video). Probe mode uses vo=null and can load headlessly.
	if (playerMode == Mode::Playback && mpv_gl == nullptr)
	{
		NLOG("MPV Player", "Deferring loadfile until GL is ready : '" << filePath << "'");
		// Offscreen continuous-repaint can sleep on macOS; poke the holder so
		// setupGL/loadfile are not stuck waiting for an unrelated UI redraw.
		wakeVideoGLHolder();
		return;
	}

	// mpv starts a freshly loaded file in the paused/playing state the core
	// currently has. Chataigne drives playback explicitly from the timeline
	// (syncPlaybackState calls play() only while the sequence is playing), so mpv
	// must never auto-play on its own : force paused before the load, otherwise
	// videos would start running the instant a clip is dropped on the timeline.
	{
		int paused = 1;
		mpv_set_property_async(mpv, 0, "pause", MPV_FORMAT_FLAG, &paused);
		pausedState.store(true, std::memory_order_relaxed);
	}
	eofReached = false;
	// Prefer opening already at the snippet in-point. Without start=, mpv
	// decodes frame 0 first and the later absolute seek is visible as a flash.
	// Keep position cache invalid until playerFileLoaded force-seeks — an
	// optimistic cache equal to start would skip that seek if start= fails.
	const double start = jmax(0.0, pendingLoadStart);
	lastTimePos.store(-1.0, std::memory_order_relaxed);
	lastSeekTarget.store(-1.0, std::memory_order_relaxed);

	// Apply the in-point as a property, then loadfile without option args.
	// mpv 0.38+ changed loadfile to <url> <flags> <index> <options>; passing
	// "start=..." as the 4th argument makes newer libmpv treat it as the playlist
	// index ("must be an integer") so FILE_LOADED never arrives. Setting `start`
	// as a property works on both old and new libmpv.
	pendingLoadStartOpt = String(start, 6);
	mpv_set_property_string(mpv, "start", pendingLoadStartOpt.toRawUTF8());

	const char* cmd[] = {
		"loadfile",
		filePath.toRawUTF8(),
		"replace",
		nullptr
	};
	shutdownRequested = false;
	shutdownCommandComplete = false;
	shutdownComplete = false;
	fileInfo.fileLoaded = false;
	fileInfo.width = 0;
	fileInfo.height = 0;
	fileInfo.duration = 0;
	fileInfo.numChannels = 0;
	sizeRetryCount = 0;
	sizeRetryPending = false;
	pendingFileInfoMask = 0;
	fileMetaQueryActive = false;
	fileListenersNotified = false;
	audioBackendReadyForFile = false;
	// Keep CoreAudio open across loadfile. Cycling null→coreaudio on every clip
	// entry (e.g. play from 0 into a clip that starts later) hitching video/audio
	// for a couple of seconds while the device reopened.
	pipeStagingReset.store(true, std::memory_order_release);
	NLOG("MPV Player", "loadfile '" << filePath << "' start=" << start);
	mpv_command_async(mpv, 0, cmd);
}

void MPVPlayer::setupGL()
{
	if (mpv == nullptr)
	{
		NLOGERROR("MPV Player", "setupGL called without an mpv context");
		return;
	}

	if (mpv_gl != nullptr)
		return;

	if (!OpenGLHelpers::isContextActive())
	{
		NLOGWARNING("MPV Player", "setupGL skipped : no active OpenGL context");
		wakeVideoGLHolder();
		return;
	}

	int result = MPVRuntimeCompat::createOpenGLContext(&mpv_gl, mpv, get_gl_proc_address);

	if (result != MPV_ERROR_SUCCESS)
	{
		mpv_gl = nullptr;
		NLOGERROR("MPV Player", "failed to initialize mpv GL context : " << result << " (" << mpv_error_string(result) << ")");
		return;
	}

	mpv_render_context_set_update_callback(mpv_gl, mpv_update, this);
	tickGL();

	// Playback engines defer loadfile until this point (render context ready).
	if (!fileInfo.fileLoaded && filePath.isNotEmpty())
		loadFile();
}

void MPVPlayer::tickGL()
{
	if (mpv_gl == nullptr)
	{
		setupGL();
		return;
	}

	// Keep advanced-control unblocked while loadfile / FILE_LOADED finish.
	if ((mpv_render_context_update(mpv_gl) & MPV_RENDER_UPDATE_FRAME) != 0)
		glFramePending = true;
}

void MPVPlayer::renderGL(juce::OpenGLFrameBuffer& frameBuffer)
{
	renderFrameGL(frameBuffer, true);
}

bool MPVPlayer::renderFrameGL(juce::OpenGLFrameBuffer& frameBuffer, bool forceRedraw)
{
	if (mpv_gl == nullptr)
	{
		setupGL();
		return false;
	}

	// advanced-control requires update() on the render thread, including while
	// a deferred load is still waiting for FILE_LOADED / video size.
	tickGL();

	if (!fileInfo.fileLoaded || (!glFramePending && !forceRedraw))
		return false;

	mpv_render_frame_info nextFrame {};
	mpv_render_param infoParam[] = {
		{ MPV_RENDER_PARAM_NEXT_FRAME_INFO, &nextFrame },
		{ MPV_RENDER_PARAM_INVALID, nullptr }
	};
	const bool frameInfoOk = mpv_render_context_get_info(mpv_gl, infoParam[0]) >= 0;
	// A display-sync repeat is the same picture held for another refresh.
	// Rendering it keeps mpv's queue moving, but it must not force another
	// full-frame readback.
	const bool repeatFrame = frameInfoOk
		&& (nextFrame.flags & MPV_RENDER_FRAME_INFO_REPEAT) != 0;

	int frameBufferToPasstoMPV = static_cast<int>(frameBuffer.getFrameBufferID());
	mpv_opengl_fbo mpfbo{
		frameBufferToPasstoMPV,
		frameBuffer.getWidth(),
		frameBuffer.getHeight(),
		0x8058 // Internal format RGBA8
	};

	int flip_y = 1;
	int blockForTarget = 0; // never sleep inside render() on the holder GL thread
	mpv_render_param params[] = {
		{MPV_RENDER_PARAM_OPENGL_FBO, &mpfbo},
		{MPV_RENDER_PARAM_FLIP_Y, &flip_y},
		{MPV_RENDER_PARAM_BLOCK_FOR_TARGET_TIME, &blockForTarget},
		{MPV_RENDER_PARAM_INVALID, nullptr}
	};

	glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
	glDisable(GL_SCISSOR_TEST);
	glDisable(GL_BLEND);

	const int result = mpv_render_context_render(mpv_gl, params);
	if (result != MPV_ERROR_SUCCESS)
	{
		NLOGERROR("MPV Player", "mpv rendering error : " << result << " (" << mpv_error_string(result) << ")");
		return false;
	}

	glFramePending = false;
	// The FBO fill is not the display flip. reportPresentedFrame() runs once
	// per refresh from the holder, when the screen actually takes the frame.
	return !repeatFrame;
}

void MPVPlayer::enableDisplaySync()
{
	if (usesDisplaySync.load(std::memory_order_relaxed)) return;
	if (playerMode != Mode::Playback || mpv == nullptr) return;
	if (mpv_set_property_string(mpv, "video-sync", "display-desync") < 0) return;
	mpv_set_property_string(mpv, "video-sync-max-video-change", "0.2");
	usesDisplaySync.store(true, std::memory_order_release);
}

void MPVPlayer::reportPresentedFrame()
{
	if (!usesDisplaySync.load(std::memory_order_acquire)) return;
	if (playerMode != Mode::Playback || mpv_gl == nullptr) return;
	if (!fileInfo.fileLoaded || shutdownRequested.load(std::memory_order_relaxed)) return;
	mpv_render_context_report_swap(mpv_gl);
}

bool MPVPlayer::load(const String& path, double startTime)
{
	if (path.isEmpty()) return false;
	if (mpv == nullptr)
	{
		setupMPV();
		if (mpv == nullptr) return false;

		setPlaySpeedInternal(currentSpeed);
		applyVolumeToMpv();
		setLoop(shouldLoop);
		if (playerMode == Mode::Playback)
		{
			refreshAudioBackend();
			glHolder = VideoGLContext::getInstanceWithoutCreating();
			if (glHolder != nullptr) glHolder->retainRendering();
		}
		MPVTimers::getInstance()->registerMPV(this);
	}
	pendingSameFileNotify = false;
	pendingLoadStart = jmax(0.0, startTime);

	// Several clips of a layer can point at the same file (splitting a clip leaves
	// its source on both halves). Re-issuing loadfile for a path the player already
	// holds restarts the decoder and flashes black frames while mpv re-opens the
	// file : keep the running decoder and seek to the new snippet in-point.
	if (filePath == path && fileInfo.fileLoaded)
	{
		NLOG("MPV Player", "load '" << path << "' already loaded, keeping decoder (start="
			<< pendingLoadStart << ")");
		pendingSameFileNotify = true;
		setPositionForced(pendingLoadStart);
		return true;
	}

	filePath = path;
	// Cancel teardown state as soon as a new path is armed (before deferred GL).
	shutdownRequested = false;
	shutdownCommandComplete = false;
	shutdownComplete = false;

	NLOG("MPV Player", "load '" << path << "' start=" << pendingLoadStart
		<< " (gl ready : " << (mpv_gl != nullptr ? "yes" : "no")
		<< ", mode : " << (playerMode == Mode::Probe ? "probe" : "playback") << ")");

	// Probe: load immediately (vo=null). Playback: loadFile() no-ops until setupGL().
	loadFile();

	return true;
}

void MPVPlayer::unload()
{
	NDIOutModule::removeAudioSource(this);
	pendingSameFileNotify = false;
	pendingPlayAfterSeek = false;
	seekingState.store(false, std::memory_order_relaxed);
	lastTimePos.store(0.0, std::memory_order_relaxed);
	lastSeekTarget.store(-1.0, std::memory_order_relaxed);
	eofReached = false;
	if (audioProcessor != nullptr) audioProcessor->onAudioFlush(0);
	if (mpv)
	{
		shutdownRequested = true;
		shutdownCommandComplete = false;
		shutdownComplete = false;
		const char* cmd[] = { "stop", NULL };
		if (mpv_command_async(mpv, kReqShutdownStop, cmd) < 0)
			shutdownComplete = true;
	}
	fileInfo.fileLoaded = false;
	fileInfo.duration = 0;
	fileMetaQueryActive = false;
	fileListenersNotified = false;
	pendingFileInfoMask = 0;
	// Clear path so deferred GL / display-wait wakes do not treat this player as
	// still loading after unload (sequence delete / layer teardown).
	filePath = {};
	pendingLoadStart = 0.0;
	pendingLoadStartOpt = {};
	sizeRetryPending = false;
}

void MPVPlayer::play()
{
	if (mpv == nullptr) return;
	// Unpausing into an in-flight hr-seek stalls video then audio. Defer until
	// seeking clears (pullEvents / seeking property will retry).
	if (isSeeking())
	{
		pendingPlayAfterSeek = true;
		return;
	}
	pendingPlayAfterSeek = false;
	// Always re-assert pause=0. After keep-open EOF, mpv can be paused while our
	// pausedState still says playing — skipping the set left loop wraps frozen
	// for clips that start at sequence time 0 (no unload/reload to reset state).
	pausedState.store(false, std::memory_order_relaxed);
	int paused = 0;
	mpv_set_property_async(mpv, 0, "pause", MPV_FORMAT_FLAG, &paused);
}

void MPVPlayer::pause()
{
	pendingPlayAfterSeek = false;
	NDIOutModule::removeAudioSource(this);
	if (mpv == nullptr) return;
	int paused = 1;
	pausedState = true;
	mpv_set_property_async(mpv, 0, "pause", MPV_FORMAT_FLAG, &paused);
}

void MPVPlayer::stop()
{
	pause();
	setPosition(0.0);
}

bool MPVPlayer::isPlaying() const
{
	if (mpv == nullptr) return false;
	return !pausedState.load(std::memory_order_relaxed);
}

void MPVPlayer::setPositionForced(double pos)
{
	// Invalidate the skip cache so trimmed snippet in-points always issue a seek,
	// even when lastTimePos still looks like the previous clip's position.
	lastSeekTarget.store(-1.0, std::memory_order_relaxed);
	lastTimePos.store(-1.0, std::memory_order_relaxed);
	setPosition(pos);
}

void MPVPlayer::setPosition(double pos)
{
	if (mpv == nullptr) return;

	// Avoid re-seeks to the same position : the base layer re-issues setPosition()
	// on every sync tick while scrubbing even when nothing moved, and each seek
	// forces mpv to decode from the target keyframe (expensive).
	// Also skip the post-load seek-to-0 when lastSeekTarget is still -1 — that
	// useless hr-seek delayed first frame, thumbnails, and Play by ~1–2s.
	const double lastTarget = lastSeekTarget.load(std::memory_order_relaxed);
	const double currentPos = lastTimePos.load(std::memory_order_relaxed);
	// Never skip after EOF: keep-open parks on the last frame and a loop back to
	// 0 must hr-seek even when lastTimePos already reads ~0.
	if (!eofReached
		&& currentPos >= 0.0
		&& std::fabs(pos - currentPos) < 0.02
		&& pausedState.load(std::memory_order_relaxed)
		&& (lastTarget < 0.0 || std::fabs(pos - lastTarget) < 0.05))
	{
		lastSeekTarget.store(jmax(0.0, pos), std::memory_order_relaxed);
		return;
	}

	const double seekDelta = currentPos >= 0.0 ? std::fabs(pos - currentPos) : std::fabs(pos);

	// Only drop the NDI audio source on large jumps. Soft drift resyncs (~300ms)
	// used to call removeAudioSource every time, which silenced NDI and could
	// interact badly with keep-open / eof callbacks.
	if (seekDelta > 0.25)
	{
		NDIOutModule::removeAudioSource(this);
		pipeStagingReset.store(true, std::memory_order_release);
	}

	lastSeekWallMs.store(Time::getMillisecondCounter(), std::memory_order_relaxed);
	// Do not force seekingState=true here — trust mpv's "seeking" property.
	// Leaving eofReached set would skip the next near-identical seek-to-0 check
	// incorrectly; clear it as soon as we commit to leaving the last frame.
	eofReached = false;

	// Cache the target immediately so getPosition() never blocks behind the
	// (asynchronous) seek we are about to enqueue.
	lastSeekTarget.store(jmax(0.0, pos), std::memory_order_relaxed);
	if (pos >= 0.0) lastTimePos.store(pos, std::memory_order_relaxed);
	// Flush the Sound Card FIFO only on hard jumps. Soft drift seeks reopen
	// mpv's ao=pcm and were wiping the FIFO every ~0.5s (chirps / silence).
	if (audioProcessor != nullptr && seekDelta > 0.25)
		audioProcessor->onAudioFlush(0);
	mpv_node args[3];
	args[0].format = MPV_FORMAT_STRING; args[0].u.string = const_cast<char*> ("seek");
	args[1].format = MPV_FORMAT_DOUBLE; args[1].u.double_ = pos;
	args[2].format = MPV_FORMAT_STRING; args[2].u.string = const_cast<char*> ("absolute");

	mpv_node command;
	mpv_node_list list{ 3, args };
	command.format = MPV_FORMAT_NODE_ARRAY;
	command.u.list = &list;

	mpv_command_node_async(mpv, 0, &command);
}

bool MPVPlayer::isSeeking() const
{
	return seekingState.load(std::memory_order_relaxed);
}

void MPVPlayer::setPlaySpeedInternal(double speed)
{
	if (mpv == nullptr) return;
	pendingSpeed = speed;
	mpv_set_property_async(mpv, 0, "speed", MPV_FORMAT_DOUBLE, &pendingSpeed);
}

double MPVPlayer::getPosition() const
{
	return lastTimePos.load(std::memory_order_relaxed);
}

double MPVPlayer::getDuration() const
{
	return fileInfo.duration;
}

void MPVPlayer::setPlaySpeed(float speed)
{
	// syncPlaybackState used to re-apply speed every ~33ms. Re-setting the
	// property that often resets mpv A/V sync (few video frames, long freeze
	// while audio keeps running, then a hitch when they catch up).
	if (std::fabs(speed - currentSpeed) < 0.0005f)
		return;
	currentSpeed = speed;
	setPlaySpeedInternal((double) speed);
}

float MPVPlayer::getPlaySpeed() const
{
	return currentSpeed;
}

void MPVPlayer::setVolume(float volume)
{
	if (std::fabs(volume - currentVolume) < 0.0005f && mpv != nullptr)
		return;
	currentVolume = volume;
	applyVolumeToMpv();
}

void MPVPlayer::applyVolumeToMpv()
{
	if (mpv == nullptr) return;
	// Async + member storage: a sync set_property here raced the GL render
	// thread (libmpv lock) while fades updated volume every sync tick.
	// Always push — backend switches (null↔CoreAudio/PCM) can leave mpv at 0
	// while currentVolume is unchanged, so setVolume()'s early-out must not skip.
	pendingVolumePercent = (double) currentVolume * 100.0;
	mpv_set_property_async(mpv, 0, "volume", MPV_FORMAT_DOUBLE, &pendingVolumePercent);
}

float MPVPlayer::getVolume() const
{
	return currentVolume;
}

void MPVPlayer::setLoop(bool loop)
{
	shouldLoop = loop;
	if (mpv == nullptr) return;
	const char* value = loop ? "inf" : "no";
	mpv_set_property_string(mpv, "loop-file", value);
}

bool MPVPlayer::getLoop() const
{
	return shouldLoop;
}

int MPVPlayer::getVideoWidth() const
{
	return fileInfo.width;
}

int MPVPlayer::getVideoHeight() const
{
	return fileInfo.height;
}

int MPVPlayer::getNumChannels() const
{
	return fileInfo.numChannels;
}

AudioProcessor* MPVPlayer::getAudioProcessor()
{
	return audioProcessor;
}


void MPVPlayer::tearDownAudioGraph()
{
	// Wait for any pipe write that already acquired the processor, and stop
	// publishing it before the graph can release its node.
	{
		const ScopedLock lock(pipeProcessorLock);
		audioProcessor = nullptr;
	}
	if (auto* module = std::exchange(audioModuleResolved, nullptr))
		if (!module->isBeingDestroyed) module->graph.removeNode(audioNodeID);
}

void MPVPlayer::detachFromAudioModule()
{
	tearDownAudioGraph();
	if (auto* module = std::exchange(targetAudioModule, nullptr))
		module->removeAudioModuleListener(this);
}

void MPVPlayer::setTargetAudioModule(AudioModule* module)
{
	if (module != nullptr && module->isBeingDestroyed) module = nullptr;
	// syncPlaybackState re-applies the module every tick; skip when unchanged so
	// we do not hammer refreshAudioBackend / setVolume sixty times a second.
	if (targetAudioModule == module)
		return;

	detachFromAudioModule();
	targetAudioModule = module;

	if (targetAudioModule != nullptr)
	{
		// Track the target even when CoreAudio bypasses the JUCE graph.
		targetAudioModule->addAudioModuleListener(this);
		if (targetAudioModule->currentSampleRate > 0)
			pcmSampleRate.store((int)targetAudioModule->currentSampleRate, std::memory_order_relaxed);
	}

	refreshAudioBackend();
}

void MPVPlayer::setNdiRouteId(uint64_t id)
{
	if (ndiRouteId.exchange(id, std::memory_order_relaxed) == id) return;
	NDIOutModule::removeAudioSource(this);
	refreshAudioBackend();
}

void MPVPlayer::refreshAudioBackend()
{
	if (mpv == nullptr) return;

	const bool needNdiPipe = ndiRouteId.load(std::memory_order_relaxed) != 0;
	// A disabled Sound Card must behave like "no Sound Card" for local AO —
	// setPlayerActive(false) only stops the JUCE graph; macOS CoreAudio bypasses it.
	const bool soundCardLive = targetAudioModule != nullptr
		&& !targetAudioModule->isBeingDestroyed
		&& targetAudioModule->enabled->boolValue();
	const bool fileReadyForPcm = audioBackendReadyForFile || fileInfo.fileLoaded;
#if JUCE_MAC
	// macOS local Sound Card → CoreAudio after the file is loaded. NDI still
	// needs the PCM pipe. Stay on null until then (opening CoreAudio before
	// loadfile leaves the AO silent).
	const bool wantCoreAudio = !needNdiPipe && soundCardLive;
	const bool wantSilent = !needNdiPipe && !soundCardLive;
#else
	// Windows has no CoreAudio path. Keep ao=null until FILE_LOADED — opening
	// ao=pcm too early blocks the core on the named pipe and prevents load.
	const bool wantCoreAudio = false;
	const bool wantSilent = !fileReadyForPcm || (!needNdiPipe && !soundCardLive);
#endif

	if (wantCoreAudio)
	{
		if (usingAudioPipe || audioProcessor != nullptr)
			tearDownAudioGraph();
		usingAudioPipe = false;
		pipeStagingReset.store(true, std::memory_order_release);
		if (!usingCoreAudio)
		{
			// Open as soon as a Sound Card is selected (even before the first
			// loadfile) so the first delayed clip entry is not a cold device open.
			// stream-silence keeps the unit alive across pause / gaps / reload.
			mpv_set_property_string(mpv, "audio-stream-silence", "yes");
			const int err = mpv_set_property_string(mpv, "ao", "coreaudio");
			if (err < 0)
				NLOGWARNING("MPV Player", "Could not set ao=coreaudio: " << mpv_error_string(err));
			else
				NLOG("MPV Player", "audio backend: CoreAudio + stream-silence (Sound Card, no NDI)");
			usingCoreAudio = true;
		}
		else
		{
			// Re-assert after loadfile — mpv can drop audible output across replace
			// while leaving the AO handle open.
			mpv_set_property_string(mpv, "audio-stream-silence", "yes");
		}
		applyVolumeToMpv();
		return;
	}

	if (wantSilent)
	{
		tearDownAudioGraph();
		pipeStagingReset.store(true, std::memory_order_release);
		if (usingCoreAudio || usingAudioPipe)
		{
			mpv_set_property_string(mpv, "audio-stream-silence", "no");
			mpv_set_property_string(mpv, "ao", "null");
			NLOG("MPV Player", "audio backend: null (no Sound Card, no NDI)");
		}
		usingCoreAudio = false;
		usingAudioPipe = false;
		// ao=null is enough — do not force mpv volume to 0. That left volume
		// stuck silent after Sound Card was added because setVolume() early-outs
		// when currentVolume is unchanged.
		return;
	}

	// FIFO reader must exist before ao=pcm — otherwise mpv's open() blocks the
	// calling (UI) thread when switching from CoreAudio for NDI.
	startAudioPipe();

	if (usingCoreAudio)
	{
		mpv_set_property_string(mpv, "audio-stream-silence", "no");
		mpv_set_property_string(mpv, "ao", "null");
		usingCoreAudio = false;
	}
	if (!usingAudioPipe)
	{
		if (targetAudioModule != nullptr && targetAudioModule->currentSampleRate > 0)
			mpv_set_property_string(mpv, "audio-samplerate",
				String((int)targetAudioModule->currentSampleRate).toRawUTF8());
		mpv_set_property_string(mpv, "ao-pcm-waveheader", "no");
		mpv_set_property_string(mpv, "ao-pcm-file", uniquePipePath.toRawUTF8());
		mpv_set_property_string(mpv, "audio-format", "float");
		mpv_set_property_string(mpv, "audio-channels", "stereo");
		// No audio-stream-silence on PCM (floods FIFO while paused → dead NDI).
		mpv_set_property_string(mpv, "audio-stream-silence", "no");
		const int err = mpv_set_property_string(mpv, "ao", "pcm");
		if (err < 0)
			NLOGWARNING("MPV Player", "Could not set ao=pcm: " << mpv_error_string(err));
		NLOG("MPV Player", "audio backend: PCM pipe"
			<< (needNdiPipe ? " (NDI)" : "")
			<< (targetAudioModule != nullptr ? " + Sound Card graph" : ""));
		usingAudioPipe = true;
		pipeStagingReset.store(true, std::memory_order_release);
		applyVolumeToMpv();
	}

	if (soundCardLive && (fileInfo.fileLoaded || fileInfo.numChannels > 0))
		setupAudio();
	else
		tearDownAudioGraph();
}

void MPVPlayer::setupAudio()
{
	AudioModule* am = targetAudioModule;
	if (am == nullptr || am->isBeingDestroyed || !am->enabled->boolValue() || am->currentSampleRate <= 0)
	{
		tearDownAudioGraph();
		return;
	}

	// MPV forces stereo PCM. audio-params/channel-count can still be 0 when the
	// async property reply fails or arrives late — don't leave Sound Card silent.
	if (fileInfo.numChannels <= 0)
		fileInfo.numChannels = 2;

	const bool isFirstSetup = audioProcessor == nullptr || audioModuleResolved != am;
	if (isFirstSetup)
	{
		tearDownAudioGraph();
		audioNodeID = AudioProcessorGraph::NodeID(am->uidIncrement++);
		std::unique_ptr<VideoAudioProcessor> processor(new VideoAudioProcessor(this));
		auto node = am->graph.addNode(std::move(processor), audioNodeID);
		if (node == nullptr) return;
		audioModuleResolved = am;
		{
			const ScopedLock lock(pipeProcessorLock);
			audioProcessor = static_cast<VideoAudioProcessor*>(node->getProcessor());
		}
	}
	else
	{
		// Reconfigure the existing node after an audio-device change. Allocating a
		// new node here leaked the previous processor and duplicated connections.
		am->graph.disconnectNode(audioNodeID);
	}

	int sampleRate = (int)am->currentSampleRate;
	int bufferSize = am->currentBufferSize;
	if (sampleRate <= 0) sampleRate = 48000;
	if (bufferSize <= 0) bufferSize = 512;
	int numChannels = 2; // We enforced 2 channels in MPV options
	pcmSampleRate.store(sampleRate, std::memory_order_relaxed);

	// Prepare the processor
	audioProcessor->setPlayConfigDetails(0, numChannels, sampleRate, bufferSize);
	audioProcessor->prepareToPlay(sampleRate, bufferSize);

	// Connect to Output Mixer
	int numOutputs = am->graph.getMainBusNumOutputChannels();
	if (numOutputs <= 0) numOutputs = numChannels;
	int outChannels = jmin(numChannels, numOutputs);
	for (int ch = 0; ch < outChannels; ++ch)
	{
		if (am->graph.canConnect({ { audioNodeID, ch }, { AUDIO_OUTPUTMIXER_GRAPH_ID, ch } }))
		{
			am->graph.addConnection({ { audioNodeID, ch }, { AUDIO_OUTPUTMIXER_GRAPH_ID, ch } });
		}
	}

	if (pipeThread != nullptr && !pipeThread->isThreadRunning())
		pipeThread->startThread();
}

void MPVPlayer::audioSetupChanged()
{
	// CoreAudio bypasses the Sound Card graph; device rate/buffer changes do
	// not require an ao switch (and forcing audio-samplerate there sounded grainy).
	if (usingCoreAudio)
		return;

	if (targetAudioModule != nullptr && targetAudioModule->currentSampleRate > 0)
	{
		const int rate = (int)targetAudioModule->currentSampleRate;
		pcmSampleRate.store(rate, std::memory_order_relaxed);
		if (mpv != nullptr)
			mpv_set_property_string(mpv, "audio-samplerate", String(rate).toRawUTF8());
	}
	refreshAudioBackend();
}

void MPVPlayer::audioModuleEnabledChanged(AudioModule* module)
{
	if (module == targetAudioModule)
		refreshAudioBackend();
}

void MPVPlayer::audioModuleWillBeDestroyed(AudioModule* module)
{
	// The owning VideoLayer clears its selection and switches the backend.
	// Detach here even if that layer has already handed us to the cleaner.
	if (module == targetAudioModule) detachFromAudioModule();
}


void MPVPlayer::onMPVUpdate()
{
	// libmpv invokes this callback from an arbitrary internal thread. JUCE's
	// listener lists may only be traversed from their owning message thread.
	frameUpdatePending.store(true, std::memory_order_release);
	// Do not call JUCE from here; pullEvents() wakes the holder GL thread.
}

void MPVPlayer::onMPVWakeup()
{
}

int MPVPlayer::getMPVIntProperty(const char* name)
{
	if (mpv == nullptr) return 0;
	int64_t result = 0;
	mpv_get_property(mpv, name, MPV_FORMAT_INT64, &result);
	return (int)result;
}

double MPVPlayer::getMPVDoubleProperty(const char* name) const
{
	if (mpv == nullptr) return 0;
	double result = 0;
	mpv_get_property(mpv, name, MPV_FORMAT_DOUBLE, &result);
	return result;
}

String MPVPlayer::getMPVStringProperty(const char* name)
{
	if (mpv == nullptr) return "";
	char* result = nullptr;
	mpv_get_property(mpv, name, MPV_FORMAT_STRING, &result);
	String strResult = String(result);
	mpv_free(result);
	return strResult;
}


void MPVPlayer::pullEvents()
{
	const bool hadFrame = frameUpdatePending.exchange(false, std::memory_order_acq_rel);
	if (hadFrame)
		notifyFrameUpdate();

	// Wake the holder when a frame landed, a deferred load is waiting on GL, or
	// we still need video size before the compositor can present. Never wake
	// after unload/shutdown — that re-enters CompositionRenderer while layers
	// and sequences are being deleted.
	const bool shuttingDown = shutdownRequested.load(std::memory_order_relaxed);
	const bool waitingForDisplay = !shuttingDown
		&& playerMode == Mode::Playback
		&& filePath.isNotEmpty()
		&& (!fileInfo.fileLoaded || fileInfo.width <= 0 || fileInfo.height <= 0 || mpv_gl == nullptr);
	if (!shuttingDown && (hadFrame || waitingForDisplay))
		wakeVideoGLHolder();

	// load() short-circuited because the file was already loaded : the layer waits
	// for this callback to finalize its clip bookkeeping (duration, loadedClip), and
	// no mpv event will ever arrive for it. Fired from here so the layer has already
	// armed its pending clip when the notification reaches it.
	if (pendingSameFileNotify)
	{
		pendingSameFileNotify = false;
		if (mpv != nullptr && fileInfo.fileLoaded) notifyFileLoaded();
	}

	// Seek settled without a seeking=false event (or we missed it): finish deferred play.
	if (pendingPlayAfterSeek && !isSeeking())
		play();

	if (mpv == nullptr) return;

	if (sizeRetryPending && fileMetaQueryActive && (pendingFileInfoMask & kMaskSize) == kMaskSize)
	{
		sizeRetryPending = false;
		mpv_get_property_async(mpv, kReqWidth, "width", MPV_FORMAT_INT64);
		mpv_get_property_async(mpv, kReqHeight, "height", MPV_FORMAT_INT64);
		if ((sizeRetryCount % 3) == 0)
		{
			mpv_get_property_async(mpv, kReqWidth, "video-params/w", MPV_FORMAT_INT64);
			mpv_get_property_async(mpv, kReqHeight, "video-params/h", MPV_FORMAT_INT64);
		}
	}

	auto tryFinalizeFileLoaded = [this](const char* via)
	{
		// Ignore size observes that arrive before FILE_LOADED arms the query.
		if (!fileMetaQueryActive)
			return;

		const bool sizeSettled = (pendingFileInfoMask & kMaskSize) == 0;
		const bool durationSettled = (pendingFileInfoMask & kMaskDuration) == 0;

		if (sizeSettled && !fileInfo.fileLoaded)
		{
			if (fileInfo.width <= 0 || fileInfo.height <= 0)
			{
				// Demuxer has not published size yet. Retry on later pullEvents
				// ticks (not inline) so we also keep pumping advanced-control.
				if (sizeRetryCount < 60)
				{
					++sizeRetryCount;
					pendingFileInfoMask |= kMaskSize;
					sizeRetryPending = true;
					wakeVideoGLHolder();
					return;
				}

				NLOGWARNING("MPV Player", "No video size after FILE_LOADED for '" << filePath << "'");
			}

			// Display-ready as soon as size is known — Composition checks
			// isFileLoaded(). Waiting on duration here blanked preview/output
			// while the test card still worked.
			fileInfo.fileLoaded = true;
			sizeRetryPending = false;
			if (playerMode == Mode::Playback && !audioBackendReadyForFile)
			{
				audioBackendReadyForFile = true;
				refreshAudioBackend();
			}
			else if (playerMode == Mode::Probe)
			{
				audioBackendReadyForFile = true;
			}
			wakeVideoGLHolder();
		}

		// Clip length / layer bookkeeping still needs the duration reply so
		// applyMediaInfoToClip does not clamp to 0.1s. Never sync-get duration
		// here: pullEvents can run on the GL thread via tickGL, and a blocking
		// mpv_get_property under advanced-control deadlocks the UI.
		if (!sizeSettled || !durationSettled || fileListenersNotified)
			return;

		NLOG("MPV Player", "file info : duration=" << fileInfo.duration
					<< " " << fileInfo.width << "x" << fileInfo.height
					<< " channels=" << fileInfo.numChannels
					<< (playerMode == Mode::Playback && fileInfo.duration <= 0.0 ? " (duration pending/zero)" : "")
					<< (playerMode == Mode::Probe ? " (probe)" : "")
					<< (via != nullptr ? String(" ") + via : String()));
		fileListenersNotified = true;
		fileMetaQueryActive = false;
		notifyFileLoaded();
		wakeVideoGLHolder();
	};

	while (true)
	{
		mpv_event* e = mpv_wait_event(mpv, 0);
		if (e->event_id == MPV_EVENT_NONE) break;

		switch (e->event_id)
		{
		case MPV_EVENT_START_FILE:
			playbackActive = true;
			break;

		case MPV_EVENT_FILE_LOADED:
		{
			// Opening CoreAudio after load can re-fire FILE_LOADED. Ignore those
			// so we do not clear fileLoaded / re-query / re-notify the layer.
			if (audioBackendReadyForFile)
				break;

			NLOG("MPV Player", "FILE_LOADED '" << filePath << "'");
			fileInfo.fileLoaded = false;
			fileInfo.width = 0;
			fileInfo.height = 0;
			fileInfo.duration = 0;
			fileInfo.numChannels = 0;
			sizeRetryCount = 0;
			fileMetaQueryActive = true;
			fileListenersNotified = false;
			pendingFileInfoMask = kMaskFileReady;
			// Container width/height are available at FILE_LOADED for stills and
			// most videos. video-params can stay 0 until a frame is decoded, which
			// would deadlock if we waited on it before allowing renderGL.
			mpv_get_property_async(mpv, kReqWidth, "width", MPV_FORMAT_INT64);
			mpv_get_property_async(mpv, kReqHeight, "height", MPV_FORMAT_INT64);
			mpv_get_property_async(mpv, kReqDuration, "duration", MPV_FORMAT_DOUBLE);
			mpv_get_property_async(mpv, kReqChannels, "audio-params/channel-count", MPV_FORMAT_INT64);
			mpv_get_property_async(mpv, kReqSampleRate, "audio-params/samplerate", MPV_FORMAT_INT64);
			eofReached = false;
			wakeVideoGLHolder();
		}
		break;

		case MPV_EVENT_GET_PROPERTY_REPLY:
		{
			auto* prop = static_cast<mpv_event_property*>(e->data);
			switch (e->reply_userdata)
			{
			case kReqDuration:
				if (e->error == MPV_ERROR_SUCCESS && prop && prop->format == MPV_FORMAT_DOUBLE && prop->data)
					fileInfo.duration = *static_cast<double*>(prop->data);
				pendingFileInfoMask &= ~kMaskDuration;
				break;
			case kReqWidth:
				if (e->error == MPV_ERROR_SUCCESS && prop && prop->format == MPV_FORMAT_INT64 && prop->data)
					fileInfo.width = (int)*static_cast<int64_t*>(prop->data);
				pendingFileInfoMask &= ~kMaskWidth;
				break;
			case kReqHeight:
				if (e->error == MPV_ERROR_SUCCESS && prop && prop->format == MPV_FORMAT_INT64 && prop->data)
					fileInfo.height = (int)*static_cast<int64_t*>(prop->data);
				pendingFileInfoMask &= ~kMaskHeight;
				break;
			case kReqChannels:
				if (e->error == MPV_ERROR_SUCCESS && prop && prop->format == MPV_FORMAT_INT64 && prop->data)
					fileInfo.numChannels = (int)*static_cast<int64_t*>(prop->data);
				break;
			case kReqSampleRate:
				if (e->error == MPV_ERROR_SUCCESS && prop && prop->format == MPV_FORMAT_INT64 && prop->data)
				{
					const int rate = (int)*static_cast<int64_t*>(prop->data);
					if (rate > 0)
					{
						pcmSampleRate.store(rate, std::memory_order_relaxed);
						NLOG("MPV Player", "audio-params/samplerate=" << rate
							<< " (device target "
							<< (targetAudioModule != nullptr ? (int)targetAudioModule->currentSampleRate : 0)
							<< ")");
					}
				}
				break;
			default:
				break;
			}

			tryFinalizeFileLoaded(nullptr);
		}
		break;

		case MPV_EVENT_COMMAND_REPLY:
			if (e->reply_userdata == kReqShutdownStop && shutdownRequested.load())
			{
				shutdownCommandComplete = true;
				// MPV defines COMMAND_REPLY as completion of the asynchronous
				// command. Once stop has completed, the render context can be
				// released without waiting for a second notification which is
				// not emitted when there was no active file.
				shutdownComplete = true;
			}
			break;

		case MPV_EVENT_END_FILE:
		{
			auto* endFile = static_cast<mpv_event_end_file*>(e->data);
			NLOG("MPV Player", "END_FILE reason=" << (endFile != nullptr ? (int)endFile->reason : -1)
					  << " error=" << (endFile != nullptr ? mpv_error_string(endFile->error) : "?"));
			playbackActive = false;
			if (shutdownRequested.load() && shutdownCommandComplete.load())
				shutdownComplete = true;
			// Ignore EOF/error right after a seek : keep-open transitions otherwise
			// feed VideoLayer::playerFileEnd and start a seek/play loop.
			const uint32 sinceSeek = Time::getMillisecondCounter() - lastSeekWallMs.load(std::memory_order_relaxed);
			if (sinceSeek < 500) break;
			if (endFile != nullptr && (endFile->reason == MPV_END_FILE_REASON_EOF
				|| endFile->reason == MPV_END_FILE_REASON_ERROR))
				notifyFileEnd();
		}
		break;

		case MPV_EVENT_IDLE:
			playbackActive = false;
			if (shutdownRequested.load() && shutdownCommandComplete.load())
				shutdownComplete = true;
			break;

		case MPV_EVENT_SHUTDOWN:
			playbackActive = false;
			shutdownComplete = true;
			break;

		case MPV_EVENT_LOG_MESSAGE:
		{
			auto* logMessage = static_cast<mpv_event_log_message*>(e->data);
			if (logMessage != nullptr && logMessage->level != nullptr
				&& (std::strcmp(logMessage->level, "error") == 0
					|| std::strcmp(logMessage->level, "fatal") == 0))
			{
				NLOGERROR("MPV Player", String(logMessage->prefix) << " : " << String(logMessage->text));
			}
		}
		break;

		case MPV_EVENT_PROPERTY_CHANGE:
		{
			mpv_event_property* prop = (mpv_event_property*)e->data;
			const char* name = prop != nullptr ? prop->name : nullptr;
			if (name == nullptr) break;

			// Hot path (time-pos @ display rate): avoid juce::String allocations.
			if (std::strcmp(name, "time-pos") == 0)
			{
				if (prop->format == MPV_FORMAT_DOUBLE && prop->data != nullptr)
				{
					const double time = *static_cast<double*>(prop->data);
					lastTimePos.store(time, std::memory_order_relaxed);
					notifyTimeChanged(time);
				}
			}
			else if (std::strcmp(name, "pause") == 0)
			{
				if (prop->format == MPV_FORMAT_FLAG)
					pausedState = prop->data != nullptr && *static_cast<int*>(prop->data) != 0;
			}
			else if (std::strcmp(name, "eof-reached") == 0)
			{
				if (prop->format != MPV_FORMAT_FLAG) break;
				const int reached = prop->data != nullptr ? *static_cast<int*>(prop->data) : 0;
				if (reached != 0 && !eofReached)
				{
					eofReached = true;
					const uint32 sinceSeek = Time::getMillisecondCounter() - lastSeekWallMs.load(std::memory_order_relaxed);
					if (sinceSeek >= 500)
						notifyFileEnd();
				}
				else if (reached == 0)
				{
					eofReached = false;
				}
			}
			else if (std::strcmp(name, "idle-active") == 0)
			{
				if (prop->format != MPV_FORMAT_FLAG) break;
				const bool isIdle = prop->data != nullptr && *static_cast<int*>(prop->data) != 0;
				playbackActive = !isIdle;
				if (isIdle && shutdownRequested.load() && shutdownCommandComplete.load())
					shutdownComplete = true;
			}
			else if (std::strcmp(name, "seeking") == 0)
			{
				if (prop->format != MPV_FORMAT_FLAG) break;
				const bool seeking = prop->data != nullptr && *static_cast<int*>(prop->data) != 0;
				seekingState.store(seeking, std::memory_order_relaxed);
				if (!seeking && pendingPlayAfterSeek)
					play();
			}
			else if (std::strcmp(name, "width") == 0 || std::strcmp(name, "height") == 0)
			{
				if (prop->format != MPV_FORMAT_INT64 || prop->data == nullptr) break;
				const int value = (int) *static_cast<int64_t*>(prop->data);
				if (value <= 0) break;
				if (std::strcmp(name, "width") == 0) fileInfo.width = value;
				else fileInfo.height = value;

				if (!fileInfo.fileLoaded && fileInfo.width > 0 && fileInfo.height > 0)
				{
					// Size is known via observe; still require the duration reply
					// before notifyFileLoaded so clip length is not clamped to 0.1s.
					pendingFileInfoMask &= ~kMaskSize;
					sizeRetryPending = false;
					tryFinalizeFileLoaded("(size observe)");
				}
				else if (fileInfo.fileLoaded)
				{
					wakeVideoGLHolder();
				}
			}
		}
		break;

		}
	}
}




// PIPE THREAD

MPVPlayer::AudioPipeThread::AudioPipeThread(MPVPlayer* owner, String path)
	: Thread("MPV Audio Pipe"), owner(owner), pipePath(path)
{
#if JUCE_WINDOWS
	// 1. Create the Named Pipe immediately so it exists when MPV tries to open it
	pipeHandle = CreateNamedPipeA(
		pipePath.toRawUTF8(),
		PIPE_ACCESS_INBOUND,        // Read only
		PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_NOWAIT,
		1,                          // Max instances (1)
		65536, 65536,               // Buffer sizes (64k)
		0,
		NULL
	);
	if (pipeHandle != INVALID_HANDLE_VALUE)
		ConnectNamedPipe(pipeHandle, NULL); // PIPE_NOWAIT starts listening immediately.
#else
	if (::mkfifo(pipePath.toRawUTF8(), 0600) != 0 && errno != EEXIST)
		NLOGERROR("MPV Player", "Could not create audio FIFO : " << pipePath);
	// Keep a RDWR endpoint alive so a later ao=pcm open never blocks waiting
	// for run() — critical when NDI forces CoreAudio → PCM on the UI thread.
	keeperFd = ::open(pipePath.toRawUTF8(), O_RDWR | O_NONBLOCK);
	if (keeperFd < 0)
		NLOGERROR("MPV Player", "Could not open audio FIFO keeper : " << pipePath);
#endif

	// ~16k floats = 8k stereo frames (~170ms @ 48k) per read reduces wakeups.
	readBuffer.resize(16384);
	// > ao_pcm device_buffer (1<<16 samples) so the unpause burst fits without
	// blocking mpv's fwrite on the OS FIFO.
	stagingBuffer.resize(48000 * 2 * 3); // 3s stereo float @ 48k
}

MPVPlayer::AudioPipeThread::~AudioPipeThread()
{
	shutdown();
}

void MPVPlayer::AudioPipeThread::shutdown()
{
	stopThread(1000);
#if JUCE_WINDOWS
	if (pipeHandle != INVALID_HANDLE_VALUE) {
		DisconnectNamedPipe(pipeHandle);
		CloseHandle(pipeHandle);
		pipeHandle = INVALID_HANDLE_VALUE;
	}
#else
	if (fifoFd >= 0)
	{
		::close(fifoFd);
		fifoFd = -1;
	}
	if (keeperFd >= 0)
	{
		::close(keeperFd);
		keeperFd = -1;
	}
	::unlink(pipePath.toRawUTF8());
#endif
}

void MPVPlayer::AudioPipeThread::run()
{
	// ao_pcm always reports free_samples=65536 and is untimed, so on unpause mpv
	// bursts ~1.5s of PCM into the FIFO in one go. If we wait on Sound Card space
	// *before* draining the OS pipe, fwrite() blocks the mpv playback thread and
	// video freezes for that whole burst. Drain OS pipe → staging first; only then
	// push to Sound Card / NDI at device (or wall-clock) rate.
	setPriority(Priority::high);
	auto nextAudioDue = std::chrono::steady_clock::now();

	size_t stagingRead = 0;
	size_t stagingCount = 0; // floats currently buffered
	const size_t stagingCap = stagingBuffer.size();

	auto stagingFreeFloats = [&]() -> size_t
	{
		return stagingCap > stagingCount ? stagingCap - stagingCount : 0;
	};

	auto pushToStaging = [&](const float* src, size_t floats) -> size_t
	{
		size_t written = 0;
		while (written < floats && stagingCount < stagingCap)
		{
			const size_t writePos = (stagingRead + stagingCount) % stagingCap;
			const size_t contiguous = jmin(floats - written,
				jmin(stagingCap - writePos, stagingCap - stagingCount));
			std::memcpy(stagingBuffer.data() + writePos, src + written, contiguous * sizeof(float));
			stagingCount += contiguous;
			written += contiguous;
		}
		return written;
	};

	auto deliverFromStaging = [this, &nextAudioDue, &stagingRead, &stagingCount, stagingCap]() -> bool
	{
		if (owner == nullptr || stagingCount < 2) return false;

		bool hasSoundCard;
		float* interleaved;
		int accepted;
		{
			const ScopedLock lock(owner->pipeProcessorLock);
			const int framesAvailable = (int)(stagingCount / 2);
			auto* processor = owner->audioProcessor;
			hasSoundCard = processor != nullptr;
			int toSend = framesAvailable;

			if (hasSoundCard)
			{
				const int freeFrames = processor->getFreeFrames();
				if (freeFrames <= 0) return false;
				toSend = jmin(toSend, freeFrames);
			}
			else
			{
				// Wall-clock gate: don't deliver early, but never sleep here — the
				// outer loop must keep draining the OS FIFO so mpv does not block.
				const auto now = std::chrono::steady_clock::now();
				if (now < nextAudioDue) return false;
				toSend = jmin(toSend, jmax(256, owner->pcmSampleRate.load(std::memory_order_relaxed) / 50));
			}

			if (toSend <= 0) return false;

			// Contiguous slice from the ring (may be shorter than toSend).
			const int contiguousFrames = (int)jmin((size_t)toSend, (stagingCap - stagingRead) / 2);
			if (contiguousFrames <= 0)
			{
				// Wrap pointer to 0 when a single float would remain unaligned.
				if (stagingRead + 1 >= stagingCap && stagingCount >= 2)
					stagingRead = 0;
				return false;
			}

			interleaved = stagingBuffer.data() + stagingRead;
			accepted = contiguousFrames;
			if (hasSoundCard)
			{
				accepted = processor->onAudioPlay(interleaved, (unsigned int)contiguousFrames, 0);
				if (accepted <= 0) return false;
			}
		}

		const uint64_t route = owner->ndiRouteId.load(std::memory_order_relaxed);
		if (route != 0)
			NDIOutModule::publishAudio(owner, route, interleaved, accepted,
				owner->pcmSampleRate.load(std::memory_order_relaxed));

		const size_t consumedFloats = (size_t)accepted * 2;
		stagingRead = (stagingRead + consumedFloats) % stagingCap;
		stagingCount -= consumedFloats;

		if (!hasSoundCard)
		{
			const int sampleRate = jmax(1, owner->pcmSampleRate.load(std::memory_order_relaxed));
			const auto now = std::chrono::steady_clock::now();
			if (nextAudioDue < now - std::chrono::milliseconds(200)) nextAudioDue = now;
			nextAudioDue += std::chrono::duration_cast<std::chrono::steady_clock::duration>(
				std::chrono::duration<double>((double)accepted / sampleRate));
		}
		return accepted > 0;
	};

#if JUCE_WINDOWS
	if (pipeHandle == INVALID_HANDLE_VALUE) return;
	size_t pendingBytes = 0;

	while (!threadShouldExit())
	{
		if (owner != nullptr && owner->pipeStagingReset.exchange(false, std::memory_order_acq_rel))
		{
			stagingRead = 0;
			stagingCount = 0;
			pendingBytes = 0;
			nextAudioDue = std::chrono::steady_clock::now();
		}

		if (!connected)
		{
			connected = ConnectNamedPipe(pipeHandle, NULL) ? true : GetLastError() == ERROR_PIPE_CONNECTED;
			if (!connected) { wait(5); continue; }
		}

		bool didWork = false;
		DWORD bytesAvail = 0;
		if (PeekNamedPipe(pipeHandle, NULL, 0, NULL, &bytesAvail, NULL))
		{
			while ((bytesAvail > 0 || pendingBytes > 0) && stagingFreeFloats() >= 2)
			{
				DWORD bytesRead = 0;
				auto* bytes = reinterpret_cast<char*>(readBuffer.data());
				const size_t capacity = readBuffer.size() * sizeof(float);
				if (bytesAvail > 0 && pendingBytes < capacity)
				{
					const DWORD bytesToRead = jmin((DWORD)(capacity - pendingBytes), bytesAvail);
					if (!ReadFile(pipeHandle, bytes + pendingBytes, bytesToRead, &bytesRead, NULL))
						bytesRead = 0;
					bytesAvail = bytesAvail > bytesRead ? bytesAvail - bytesRead : 0;
				}
				const size_t totalBytes = pendingBytes + (size_t)bytesRead;
				const size_t wholeFloats = (totalBytes / sizeof(float));
				const size_t pushed = pushToStaging(readBuffer.data(), wholeFloats);
				const size_t consumed = pushed * sizeof(float);
				pendingBytes = totalBytes > consumed ? totalBytes - consumed : 0;
				if (pendingBytes > 0 && consumed > 0)
					std::memmove(bytes, bytes + consumed, pendingBytes);
				if (pushed > 0) didWork = true;
				if (pushed == 0) break;
				if (bytesAvail == 0 && pendingBytes < sizeof(float) * 2) break;
			}
		}
		else
		{
			DisconnectNamedPipe(pipeHandle);
			connected = false;
			pendingBytes = 0;
			ConnectNamedPipe(pipeHandle, NULL);
			continue;
		}

		if (deliverFromStaging()) didWork = true;
		if (!didWork) wait(1);
	}
#else
	// O_RDWR keeps a "writer" on the FIFO so mpv closing ao=pcm on seek/load
	// does not deliver EOF to us. O_RDONLY caused silence + chirps on every reopen.
	fifoFd = ::open(pipePath.toRawUTF8(), O_RDWR | O_NONBLOCK);
	if (fifoFd < 0) return;

	size_t pendingBytes = 0;
	while (!threadShouldExit())
	{
		if (owner != nullptr && owner->pipeStagingReset.exchange(false, std::memory_order_acq_rel))
		{
			stagingRead = 0;
			stagingCount = 0;
			pendingBytes = 0;
			nextAudioDue = std::chrono::steady_clock::now();
		}

		bool didWork = false;

		// Always drain the OS FIFO into staging first — never wait on Sound Card
		// before this, or mpv blocks on write and video freezes (~1.5s).
		for (;;)
		{
			if (stagingFreeFloats() < 2) break;

			pollfd pfd { fifoFd, POLLIN, 0 };
			const int pr = ::poll(&pfd, 1, 0);
			if (pr < 0)
			{
				if (errno == EINTR) continue;
				break;
			}
			if ((pfd.revents & (POLLERR | POLLNVAL)) != 0) break;
			if ((pfd.revents & POLLIN) == 0 && pendingBytes == 0) break;

			auto* bytes = reinterpret_cast<char*>(readBuffer.data());
			const size_t capacity = readBuffer.size() * sizeof(float);
			ssize_t count = 0;
			if (pendingBytes < capacity && (pfd.revents & POLLIN) != 0)
				count = ::read(fifoFd, bytes + pendingBytes, capacity - pendingBytes);

			if (count < 0)
			{
				if (errno == EAGAIN || errno == EWOULDBLOCK)
				{
					if (pendingBytes == 0) break;
					count = 0;
				}
				else break;
			}

			const size_t totalBytes = pendingBytes + (size_t) jmax((ssize_t) 0, count);
			if (totalBytes < sizeof(float))
			{
				pendingBytes = totalBytes;
				break;
			}

			const size_t wholeFloats = totalBytes / sizeof(float);
			const size_t pushed = pushToStaging(readBuffer.data(), wholeFloats);
			const size_t consumed = pushed * sizeof(float);
			pendingBytes = totalBytes > consumed ? totalBytes - consumed : 0;
			if (pendingBytes > 0 && consumed > 0)
				memmove(bytes, bytes + consumed, pendingBytes);
			if (pushed > 0) didWork = true;
			if (pushed == 0) break;
			if (count == 0) break;
		}

		if (deliverFromStaging()) didWork = true;

		if (!didWork)
		{
			pollfd pfd { fifoFd, POLLIN, 0 };
			::poll(&pfd, 1, stagingCount >= 2 ? 1 : 20);
		}
	}
#endif
}



// ==============================================================================
// Offline timeline filmstrip (headless mpv + screenshot-raw)
// ==============================================================================

namespace
{
	std::atomic<int> runningThumbnailJobs { 0 };

	class MPVThumbnailJob : public Thread
	{
	public:
		MPVThumbnailJob(WeakReference<VideoLayerClip> clipToFill, String mediaPath,
			double mediaDuration, double startOffset, double coreSeconds) :
			Thread("MPV thumbnail strip"),
			clip(std::move(clipToFill)),
			path(std::move(mediaPath)),
			duration(mediaDuration),
			offset(startOffset),
			coreLength(coreSeconds)
		{
		}

		void run() override
		{
			struct Guard
			{
				MPVThumbnailJob* job;
				~Guard()
				{
					runningThumbnailJobs.fetch_sub(1, std::memory_order_relaxed);
					auto* j = job;
					MessageManager::callAsync([j] { delete j; });
				}
			} guard { this };

			if (path.isEmpty() || duration <= 0.05 || threadShouldExit()) return;

			mpv_handle* mpv = MPVRuntimeCompat::createClient();
			if (mpv == nullptr) return;

			auto setOpt = [mpv](const char* name, const char* value)
			{
				mpv_set_option_string(mpv, name, value);
			};

			setOpt("terminal", "no");
			setOpt("force-window", "no");
			setOpt("vo", "null");
			setOpt("ao", "null");
			setOpt("hwdec", "no");
			setOpt("pause", "yes");
			setOpt("keep-open", "yes");
			setOpt("hr-seek", "yes");
			setOpt("sid", "no");

			if (mpv_initialize(mpv) < 0)
			{
				mpv_terminate_destroy(mpv);
				return;
			}

			const char* loadCmd[] = { "loadfile", path.toRawUTF8(), nullptr };
			mpv_command(mpv, loadCmd);

			const auto deadline = Time::getMillisecondCounter() + 8000;
			bool loaded = false;
			while (Time::getMillisecondCounter() < deadline && !threadShouldExit())
			{
				mpv_event* e = mpv_wait_event(mpv, 0.05);
				if (e->event_id == MPV_EVENT_FILE_LOADED) { loaded = true; break; }
				if (e->event_id == MPV_EVENT_END_FILE)
				{
					auto* end = static_cast<mpv_event_end_file*>(e->data);
					if (end != nullptr && end->reason == MPV_END_FILE_REASON_ERROR) break;
				}
			}
			if (!loaded || threadShouldExit())
			{
				mpv_terminate_destroy(mpv);
				return;
			}

			const double span = juce::jmax(0.1, juce::jmin(duration - offset, coreLength > 0.1 ? coreLength : duration));
			const int count = juce::jlimit(1, 16, juce::roundToInt(span / 0.75) + 1);

			for (int i = 0; i < count && !threadShouldExit(); ++i)
			{
				const double t = offset + span * ((count == 1) ? 0.0 : (double) i / (double) (count - 1));
				const double clamped = juce::jlimit(0.0, juce::jmax(0.0, duration - 0.05), t);

				if (!seekAndWait(mpv, clamped)) continue;

				Image frame = grabFrame(mpv);
				if (!frame.isValid()) continue;

				WeakReference<VideoLayerClip> clipRef = clip;
				const double sourceTime = clamped;
				MessageManager::callAsync([clipRef, sourceTime, frame]
				{
					if (auto* live = clipRef.get())
						live->cacheThumbnail(sourceTime, frame);
				});
			}

			mpv_terminate_destroy(mpv);
		}

	private:
		static bool seekAndWait(mpv_handle* mpv, double timePos)
		{
			mpv_observe_property(mpv, 0, "seeking", MPV_FORMAT_FLAG);
			mpv_set_property(mpv, "time-pos", MPV_FORMAT_DOUBLE, &timePos);

			const auto deadline = Time::getMillisecondCounter() + 2500;
			bool sawSeekTrue = false;
			while (Time::getMillisecondCounter() < deadline)
			{
				mpv_event* e = mpv_wait_event(mpv, 0.05);
				if (e->event_id == MPV_EVENT_PROPERTY_CHANGE)
				{
					auto* prop = static_cast<mpv_event_property*>(e->data);
					if (prop != nullptr && prop->name != nullptr && String(prop->name) == "seeking"
						&& prop->format == MPV_FORMAT_FLAG && prop->data != nullptr)
					{
						const int seeking = *static_cast<int*>(prop->data);
						if (seeking != 0) sawSeekTrue = true;
						else if (sawSeekTrue)
						{
							Thread::sleep(40);
							return true;
						}
					}
				}
				else if (e->event_id == MPV_EVENT_NONE)
				{
					int seeking = 1;
					if (mpv_get_property(mpv, "seeking", MPV_FORMAT_FLAG, &seeking) >= 0 && seeking == 0)
					{
						Thread::sleep(40);
						return true;
					}
				}
			}

			// Timeout: still try a grab; some files never flip seeking.
			Thread::sleep(40);
			return true;
		}

		static Image grabFrame(mpv_handle* mpv)
		{
			const char* cmd[] = { "screenshot-raw", "video", nullptr };
			mpv_node result {};
			if (mpv_command_ret(mpv, cmd, &result) < 0)
				return {};

			Image image;
			if (result.format == MPV_FORMAT_NODE_MAP && result.u.list != nullptr)
			{
				int w = 0, h = 0, stride = 0;
				String format;
				const uint8* data = nullptr;
				size_t dataBytes = 0;

				auto* list = result.u.list;
				for (int i = 0; i < list->num; ++i)
				{
					const String key = list->keys[i] != nullptr ? String(list->keys[i]) : String();
					mpv_node& value = list->values[i];
					if (key == "w" && value.format == MPV_FORMAT_INT64) w = (int) value.u.int64;
					else if (key == "h" && value.format == MPV_FORMAT_INT64) h = (int) value.u.int64;
					else if (key == "stride" && value.format == MPV_FORMAT_INT64) stride = (int) value.u.int64;
					else if (key == "format" && value.format == MPV_FORMAT_STRING) format = value.u.string;
					else if (key == "data" && value.format == MPV_FORMAT_BYTE_ARRAY && value.u.ba != nullptr)
					{
						data = static_cast<const uint8*>(value.u.ba->data);
						dataBytes = value.u.ba->size;
					}
				}

				if (w > 0 && h > 0 && stride > 0 && data != nullptr && dataBytes >= (size_t) stride * (size_t) h)
				{
					image = Image(Image::ARGB, w, h, true);
					Image::BitmapData bd(image, Image::BitmapData::writeOnly);
					const bool bgra = format.containsIgnoreCase("bgra") || format.containsIgnoreCase("bgr0");
					for (int y = 0; y < h; ++y)
					{
						const uint8* src = data + (size_t) y * (size_t) stride;
						auto* dst = reinterpret_cast<PixelARGB*>(bd.getLinePointer(y));
						for (int x = 0; x < w; ++x)
						{
							const uint8 b = bgra ? src[x * 4 + 0] : src[x * 4 + 2];
							const uint8 g = src[x * 4 + 1];
							const uint8 r = bgra ? src[x * 4 + 2] : src[x * 4 + 0];
							dst[x] = PixelARGB(0xff, r, g, b);
						}
					}
				}
			}

			mpv_free_node_contents(&result);
			return image;
		}

		WeakReference<VideoLayerClip> clip;
		String path;
		double duration = 0;
		double offset = 0;
		double coreLength = 0;
	};
}

void MPVPlayer::generateClipThumbnailsAsync(VideoLayerClip* clip)
{
	if (clip == nullptr || clip->isStillImage()) return;
	const String path = clip->filePath != nullptr ? clip->filePath->getAbsolutePath() : String();
	if (path.isEmpty() || !File(path).existsAsFile()) return;
	if (clip->clipDuration <= 0.05) return;

	// Cap concurrent strip jobs so multi-drop does not spawn a decoder storm.
	int expected = runningThumbnailJobs.load(std::memory_order_relaxed);
	for (;;)
	{
		if (expected >= 2) return;
		if (runningThumbnailJobs.compare_exchange_weak(expected, expected + 1, std::memory_order_relaxed))
			break;
	}

	auto* job = new MPVThumbnailJob(clip, path, clip->clipDuration,
		clip->clipStartOffset != nullptr ? clip->clipStartOffset->doubleValue() : 0.0,
		clip->coreLength != nullptr ? clip->coreLength->doubleValue() : clip->clipDuration);
	job->startThread(Thread::Priority::background);
}

// MPV Timers

juce_ImplementSingleton(MPVTimers);

MPVTimers::MPVTimers()
{
}

MPVTimers::~MPVTimers() {
	stopTimer();
	const juce::ScopedLock lock(playersLock);
	players.clear();
}

void MPVTimers::registerMPV(MPVPlayer* vm)
{
	const juce::ScopedLock lock(playersLock);
	players.addIfNotAlreadyThere(vm);
	if (!isTimerRunning()) startTimerHz(60);
}

void MPVTimers::unregisterMPV(MPVPlayer* vm)
{
	const juce::ScopedLock lock(playersLock);
	players.removeAllInstancesOf(vm);
	if (players.isEmpty()) stopTimer();
}

void MPVTimers::enableDisplaySync()
{
	juce::Array<MPVPlayer*> copy;
	{
		const juce::ScopedLock lock(playersLock);
		copy = players;
	}
	for (auto* p : copy)
		if (p != nullptr)
			p->enableDisplaySync();
}

void MPVTimers::reportPresentedFrames()
{
	const juce::ScopedLock lock(playersLock);
	for (auto* p : players)
		if (p != nullptr)
			p->reportPresentedFrame();
}

void MPVTimers::timerCallback()
{
	juce::Array<MPVPlayer*> copy;
	{
		const juce::ScopedLock lock(playersLock);
		copy = players;
	}
	for (auto p : copy)
		p->pullEvents();
}
