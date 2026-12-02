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
#include <cstring>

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
	constexpr int kMaskChannels = 1 << 3;
	constexpr int kMaskAll = kMaskDuration | kMaskWidth | kMaskHeight | kMaskChannels;
}

static bool isModuleAlive(Module* m)
{
	if (m == nullptr || ModuleManager::getInstanceWithoutCreating() == nullptr) return false;
	return ModuleManager::getInstance()->items.contains(m);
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

			VideoGLContext* glHolder = VideoGLContext::getInstanceWithoutCreating();
			if (glHolder == nullptr)
				continue;

			// MPV has completed the asynchronous stop command, so freeing the render
			// context no longer waits for an active video chain. Waiting for this short
			// GL task keeps ownership on the message thread and avoids leaving a raw
			// pointer in MessageManager::callAsync during application shutdown.
			glHolder->callOnGLThread([player](juce::OpenGLContext&)
				{
					player->clearGL();
				}, true);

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
// HELPER: Windows OpenGL Loading
// ==============================================================================
void* get_gl_proc_address(void* ctx, const char* name) {

#if JUCE_WINDOWS
	static HMODULE glModule = GetModuleHandleA("opengl32.dll");
	using wglProc = void* (__stdcall*)(const char*);
	static wglProc wgl_get_proc_address = (wglProc)GetProcAddress(glModule, "wglGetProcAddress");

	void* p = nullptr;
	if (wgl_get_proc_address) p = wgl_get_proc_address(name);
	if (p == nullptr || p == (void*)0x1 || p == (void*)0x2 || p == (void*)0x3 || p == (void*)-1) {
		p = (void*)GetProcAddress(glModule, name);
	}
	return p;
#else
	// OpenGL symbols are provided by the active JUCE context on macOS/Linux.
	void* symbol = dlsym(RTLD_DEFAULT, name);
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


void mpv_update(void* ctx) { ((MPVPlayer*)ctx)->onMPVUpdate(); }
void mpv_wakeup(void* ctx) { ((MPVPlayer*)ctx)->onMPVWakeup(); }
// ==============================================================================


MPVPlayer::MPVPlayer()
{
	// 1. Setup Unique Pipe Name
	Uuid uuid;
#if JUCE_WINDOWS
	uniquePipePath = "\\\\.\\pipe\\mpv_audio_" + uuid.toString();
#else
	uniquePipePath = File::getSpecialLocation(File::tempDirectory)
		.getChildFile("chataigne_mpv_audio_" + uuid.toString()).getFullPathName();
#endif

	// 2. Start the pipe drain before MPV can open ao=pcm. Even on the macOS
	// CoreAudio path the thread must be alive: enabling NDI switches to PCM at
	// runtime, and opening ao=pcm with no FIFO reader blocks the UI thread.
	pipeThread.reset(new AudioPipeThread(this, uniquePipePath));
	pipeThread->startThread();

	setupMPV();

	MPVTimers::getInstance()->registerMPV(this);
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

	tearDownAudioGraph();
	targetAudioModule = nullptr;

	if (mpv_gl)
	{
		// mpv_render_context_free() must run on the GL thread that created the
		// render context, otherwise the driver may corrupt the shared context.
		auto* glHolder = VideoGLContext::getInstanceWithoutCreating();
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
}

void MPVPlayer::stopGLUpdates()
{
	if (mpv_gl != nullptr)
		mpv_render_context_set_update_callback(mpv_gl, nullptr, nullptr);
}

void MPVPlayer::destroyAfterShutdown(std::unique_ptr<MPVPlayer> player)
{
	if (player != nullptr)
	{
		// The cleaner's blocking GL task lets the current frame finish before deletion.
		CompositionRenderer::removePlayer(player.get());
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

	tearDownAudioGraph();
	targetAudioModule = nullptr;
}

void MPVPlayer::setupMPV()
{
	mpv = mpv_create();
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
	mpv_set_option_string(mpv, "vo", "libmpv");
	mpv_set_option_string(mpv, "force-window", "yes");
	mpv_set_option_string(mpv, "hr-seek", "yes");
	mpv_set_option_string(mpv, "hr-seek-framedrop", "yes");
	mpv_set_option_string(mpv, "keep-open", "yes");
	mpv_set_option_string(mpv, "keep-open-pause", "yes");

	// Leave the alpha channel untouched so layers clipped in the compositor keep
	// their transparency. The default blends the frame over a checkerboard
	// pattern ("tiles"), which paints squares over every transparent area.
	if (mpv_set_option_string(mpv, "background", "none") < 0)
		setOption("background", "0/0/0/0"); // mpv before 0.38 uses a color value.

	// "auto" is good, but sometimes picks copy-back methods.
	// "nvdec" (Nvidia) or "vaapi" (Intel/Linux) are strictly keep-in-VRAM.
	// "auto-safe" defaults to the best available hardware method.
	mpv_set_option_string(mpv, "hwdec", "auto-safe");

	// 2. GPU CONTEXT
	// Explicitly tell MPV we are in an OpenGL environment so it attempts
	// to map the HW surface directly to a GL Texture.
	mpv_set_option_string(mpv, "gpu-api", "opengl");

	// Do not force every decoder to reserve a large direct-rendering surface pool.
	// Multiple simultaneous 4K videos otherwise consume several GB of GPU memory.
	setOption("vd-lavc-dr", "no");
	setOption("hwdec-extra-frames", "1");
	setOption("vd-lavc-threads", "4");

	// Bound the per-player demux cache while retaining useful network history.
	setOption("demuxer-max-bytes", "32MiB");
	setOption("demuxer-max-back-bytes", "8MiB");
	setOption("cache-secs", "10");

	// --- AUDIO ROUTING CONFIGURATION ---
	// Prefer the Sound Card device rate when known. setupMPV often runs before the
	// layer assigns a module; setTargetAudioModule refreshes this afterwards.
	AudioModule* am = targetAudioModule;
	double sampleRate = am != nullptr && am->currentSampleRate > 0 ? (double)am->currentSampleRate : 48000.0;

	pcmSampleRate.store((int)sampleRate, std::memory_order_relaxed);

#if JUCE_MAC
	// Start silent. Opening CoreAudio here then loadfile leaves the AO dead until
	// a None→Sound Card toggle. refreshAudioBackend opens CoreAudio after the
	// file is actually loaded (same transition the working toggle did).
	setOption("ao", "null");
	usingCoreAudio = false;
	usingAudioPipe = false;
#else
	// Windows / others: PCM pipe for Sound Card graph + NDI.
	setOption("audio-samplerate", String((int)sampleRate).toRawUTF8());
	setOption("audio-format", "float");
	setOption("audio-channels", "stereo");
	usingAudioPipe = true;
	usingCoreAudio = false;
	setOption("ao", "pcm");
	setOption("ao-pcm-waveheader", "no");
	setOption("ao-pcm-file", uniquePipePath.toRawUTF8());
#endif

	int result = mpv_initialize(mpv);

	if (result != MPV_ERROR_SUCCESS)
	{
		NLOGERROR("MPV Player", "could not initialize mpv context : " << result << " (" << mpv_error_string(result) << ")");
		return;
	}

	mpv_observe_property(mpv, 0, "time-pos", MPV_FORMAT_DOUBLE);
	mpv_observe_property(mpv, 0, "pause", MPV_FORMAT_FLAG);
	mpv_observe_property(mpv, 0, "eof-reached", MPV_FORMAT_FLAG);
	mpv_observe_property(mpv, 0, "idle-active", MPV_FORMAT_FLAG);
	mpv_set_wakeup_callback(mpv, mpv_wakeup, this);
}

void MPVPlayer::loadFile()
{
	if (mpv_gl == nullptr)
	{
		NLOGWARNING("MPV Player", "Not loading now, needs GL to be initialized");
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
	}

	const char* cmd[] = { "loadfile", filePath.toRawUTF8(), NULL };
	shutdownRequested = false;
	shutdownCommandComplete = false;
	shutdownComplete = false;
	fileInfo.fileLoaded = false;
	audioBackendReadyForFile = false;
#if JUCE_MAC
	// Close CoreAudio across loadfile so post-load refresh can open it cleanly
	// (null→coreaudio). Leaving it open is what stayed silent after load.
	if (usingCoreAudio)
	{
		mpv_set_property_string(mpv, "ao", "null");
		usingCoreAudio = false;
	}
#endif
	NLOG("MPV Player", "loadfile '" << filePath << "'");
	mpv_command_async(mpv, 0, cmd);
}

void MPVPlayer::setupGL()
{
	mpv_opengl_init_params gl_init_params[1] = { get_gl_proc_address, nullptr };
	mpv_render_param params[]{
		{MPV_RENDER_PARAM_API_TYPE, const_cast<char*>(MPV_RENDER_API_TYPE_OPENGL)},
		{MPV_RENDER_PARAM_OPENGL_INIT_PARAMS, &gl_init_params},
		{MPV_RENDER_PARAM_INVALID, nullptr}
	};

	int result = mpv_render_context_create(&mpv_gl, mpv, params);

	if (result != MPV_ERROR_SUCCESS)
	{
		NLOGERROR("MPV Player", "failed to initialize mpv GL context : " << result << " (" << mpv_error_string(result) << ")");
		return;
	}

	mpv_render_context_set_update_callback(mpv_gl, mpv_update, this);

	// FLIP_Y and frame-timing overrides are only honoured in advanced-control mode.
	{
		const char* advancedControl = "yes";
		mpv_render_param advancedParam{ MPV_RENDER_PARAM_ADVANCED_CONTROL, const_cast<char*>(advancedControl) };
		mpv_render_context_set_parameter(mpv_gl, advancedParam);
	}

	loadFile();
}

void MPVPlayer::renderGL(juce::OpenGLFrameBuffer& frameBuffer)
{
	if (mpv_gl == nullptr)
	{
		setupGL();
		return;
	}

	if (!fileInfo.fileLoaded)
	{
		return;
	}

	// libmpv must be polled before every render : it returns true when a new frame is
	// available. Skipping this call is what makes mpv stop producing frames entirely.
	mpv_render_context_update(mpv_gl);

	int frameBufferToPasstoMPV = static_cast<int>(frameBuffer.getFrameBufferID());
	mpv_opengl_fbo mpfbo{
		frameBufferToPasstoMPV,
		frameBuffer.getWidth(),
		frameBuffer.getHeight(),
		0x8058 // Internal format RGBA8
	};

	int flip_y = 1;
	mpv_render_param params[] = {
		{MPV_RENDER_PARAM_OPENGL_FBO, &mpfbo},
		{MPV_RENDER_PARAM_FLIP_Y, &flip_y},
		{MPV_RENDER_PARAM_INVALID, nullptr}
	};

	glPixelStorei(GL_UNPACK_ALIGNMENT, 4); // FIX ALIGNMENT
	glDisable(GL_SCISSOR_TEST);
	glDisable(GL_BLEND);

	int result = mpv_render_context_render(mpv_gl, params);

	if (result != MPV_ERROR_SUCCESS)
	{
		NLOGERROR("MPV Player", "mpv rendering error : " << result << " (" << mpv_error_string(result) << ")");
	}
	else
	{
		static bool reportedFirstRender = false;
		if (!reportedFirstRender)
		{
			reportedFirstRender = true;
			NLOG("MPV Player", "first mpv GL frame rendered into " << frameBuffer.getWidth() << "x" << frameBuffer.getHeight());
		}
	}

	// Tells mpv the frame was presented, so it can schedule the next one.
	mpv_render_context_report_swap(mpv_gl);
}

bool MPVPlayer::load(const String& path)
{
	if (path.isEmpty()) return false;
	if (mpv == nullptr) return false;
	pendingSameFileNotify = false;

	// Several clips of a layer can point at the same file (splitting a clip leaves
	// its source on both halves). Re-issuing loadfile for a path the player already
	// holds restarts the decoder and flashes black frames while mpv re-opens the
	// file : keep the running decoder and just tell the layer its clip is ready.
	if (filePath == path && fileInfo.fileLoaded)
	{
		NLOG("MPV Player", "load '" << path << "' already loaded, keeping decoder");
		pendingSameFileNotify = true;
		return true;
	}

	filePath = path;

	NLOG("MPV Player", "load '" << path << "' (gl ready : " << (mpv_gl != nullptr ? "yes" : "no") << ")");

	// The GL context may not exist yet : the holder calls setupGL() as soon as
	// this player takes part in a cue, and setupGL() calls loadFile(). Accepting
	// the path here is what lets the layer complete its (asynchronous) load
	// bookkeeping - returning false would leave the clip without duration.
	if (mpv_gl != nullptr)
		loadFile();

	return true;
}

void MPVPlayer::unload()
{
	NDIOutModule::removeAudioSource(this);
	pendingSameFileNotify = false;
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
}

void MPVPlayer::play()
{
	if (mpv == nullptr) return;
	// Idempotent : VideoLayer::syncPlaybackState can call play() often. Re-arming
	// pause=0 and logging every time hides real transport bugs and adds noise.
	if (!pausedState.load(std::memory_order_relaxed)) return;
	int paused = 0;
	pausedState = false;
	NLOG("MPV Player", "play");
	mpv_set_property_async(mpv, 0, "pause", MPV_FORMAT_FLAG, &paused);
}

void MPVPlayer::pause()
{
	NDIOutModule::removeAudioSource(this);
	if (mpv == nullptr) return;
	int paused = 1;
	pausedState = true;
	NLOG("MPV Player", "pause");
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

void MPVPlayer::setPosition(double pos)
{
	if (mpv == nullptr) return;

	// Avoid re-seeks to the same position : the base layer re-issues setPosition()
	// on every sync tick while scrubbing even when nothing moved, and each seek
	// forces mpv to decode from the target keyframe (expensive).
	const double lastTarget = lastSeekTarget.load(std::memory_order_relaxed);
	const double currentPos = lastTimePos.load(std::memory_order_relaxed);
	if (lastTarget >= 0.0 && std::fabs(pos - lastTarget) < 0.005
		&& std::fabs(pos - currentPos) < 0.02
		&& pausedState.load(std::memory_order_relaxed))
		return;

	const double seekDelta = std::fabs(pos - currentPos);

	// Only drop the NDI audio source on large jumps. Soft drift resyncs (~300ms)
	// used to call removeAudioSource every time, which silenced NDI and could
	// interact badly with keep-open / eof callbacks.
	if (seekDelta > 0.25)
		NDIOutModule::removeAudioSource(this);

	lastSeekWallMs.store(Time::getMillisecondCounter(), std::memory_order_relaxed);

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

void MPVPlayer::setPlaySpeedInternal(double speed)
{
	if (mpv == nullptr) return;
	mpv_set_property_async(mpv, 0, "speed", MPV_FORMAT_DOUBLE, const_cast<double*>(&speed));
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
	currentSpeed = speed;
	setPlaySpeedInternal((double)speed);
}

float MPVPlayer::getPlaySpeed() const
{
	return currentSpeed;
}

void MPVPlayer::setVolume(float volume)
{
	currentVolume = volume;
	if (mpv == nullptr) return;
	double vol = volume * 100.0;
	mpv_set_property(mpv, "volume", MPV_FORMAT_DOUBLE, &vol);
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
	// Drop the published pointer first so the pipe thread stops calling into the
	// processor before the graph deletes it (buffer-size changes hit this path).
	VideoAudioProcessor* dying = audioProcessor;
	audioProcessor = nullptr;

	if (audioModuleResolved != nullptr)
	{
		if (audioListenerRegistered)
		{
			if (isModuleAlive(audioModuleResolved))
				audioModuleResolved->removeAudioModuleListener(this);
			audioListenerRegistered = false;
		}
		if (dying != nullptr && isModuleAlive(audioModuleResolved))
			audioModuleResolved->graph.removeNode(audioNodeID);
		audioModuleResolved = nullptr;
	}
}

void MPVPlayer::setTargetAudioModule(AudioModule* module)
{
	if (module != nullptr && module->isBeingDestroyed) module = nullptr;
	// syncPlaybackState re-applies the module every tick; skip when unchanged so
	// we do not hammer refreshAudioBackend / setVolume sixty times a second.
	if (targetAudioModule == module)
		return;

	tearDownAudioGraph();
	targetAudioModule = module;

	if (targetAudioModule != nullptr && targetAudioModule->currentSampleRate > 0)
		pcmSampleRate.store((int)targetAudioModule->currentSampleRate, std::memory_order_relaxed);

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
#if JUCE_MAC
	// macOS local Sound Card → CoreAudio after the file is loaded. NDI still
	// needs the PCM pipe. Stay on null until then (opening CoreAudio before
	// loadfile leaves the AO silent).
	const bool wantCoreAudio = !needNdiPipe && targetAudioModule != nullptr;
	const bool wantSilent = !needNdiPipe && targetAudioModule == nullptr;
#else
	const bool wantCoreAudio = false;
	const bool wantSilent = false;
	juce::ignoreUnused(wantSilent);
#endif

	if (wantCoreAudio)
	{
		if (usingAudioPipe || audioProcessor != nullptr)
			tearDownAudioGraph();
		usingAudioPipe = false;
		if (!fileInfo.fileLoaded)
		{
			if (usingCoreAudio)
			{
				mpv_set_property_string(mpv, "ao", "null");
				usingCoreAudio = false;
			}
			return;
		}
		if (!usingCoreAudio)
		{
			const int err = mpv_set_property_string(mpv, "ao", "coreaudio");
			if (err < 0)
				NLOGWARNING("MPV Player", "Could not set ao=coreaudio: " << mpv_error_string(err));
			else
				NLOG("MPV Player", "audio backend: CoreAudio (Sound Card, no NDI)");
			usingCoreAudio = true;
			setVolume(currentVolume);
		}
		return;
	}

#if JUCE_MAC
	if (wantSilent)
	{
		tearDownAudioGraph();
		if (usingCoreAudio || usingAudioPipe)
		{
			mpv_set_property_string(mpv, "ao", "null");
			NLOG("MPV Player", "audio backend: null (no Sound Card, no NDI)");
		}
		usingCoreAudio = false;
		usingAudioPipe = false;
		double vol = 0;
		mpv_set_property(mpv, "volume", MPV_FORMAT_DOUBLE, &vol);
		return;
	}
#endif

	// FIFO reader must exist before ao=pcm — otherwise mpv's open() blocks the
	// calling (UI) thread when switching from CoreAudio for NDI.
	if (pipeThread != nullptr && !pipeThread->isThreadRunning())
		pipeThread->startThread();

	if (usingCoreAudio)
	{
		mpv_set_property_string(mpv, "ao", "null");
		usingCoreAudio = false;
	}
	if (!usingAudioPipe)
	{
		if (targetAudioModule != nullptr && targetAudioModule->currentSampleRate > 0)
			mpv_set_property_string(mpv, "audio-samplerate",
				String((int)targetAudioModule->currentSampleRate).toRawUTF8());
		mpv_set_property_string(mpv, "audio-format", "float");
		mpv_set_property_string(mpv, "audio-channels", "stereo");
		mpv_set_property_string(mpv, "ao-pcm-waveheader", "no");
		mpv_set_property_string(mpv, "ao-pcm-file", uniquePipePath.toRawUTF8());
		const int err = mpv_set_property_string(mpv, "ao", "pcm");
		if (err < 0)
			NLOGWARNING("MPV Player", "Could not set ao=pcm: " << mpv_error_string(err));
		NLOG("MPV Player", "audio backend: PCM pipe"
			<< (needNdiPipe ? " (NDI)" : "")
			<< (targetAudioModule != nullptr ? " + Sound Card graph" : ""));
		usingAudioPipe = true;
		setVolume(currentVolume);
	}

	if (targetAudioModule != nullptr && (fileInfo.fileLoaded || fileInfo.numChannels > 0))
		setupAudio();
	else
		tearDownAudioGraph();
}

void MPVPlayer::setupAudio()
{
	AudioModule* am = targetAudioModule;
	if (am == nullptr || am->isBeingDestroyed || am->currentSampleRate <= 0)
	{
		tearDownAudioGraph();
		return;
	}

	// MPV forces stereo PCM. audio-params/channel-count can still be 0 when the
	// async property reply fails or arrives late — don't leave Sound Card silent.
	if (fileInfo.numChannels <= 0)
		fileInfo.numChannels = 2;

	if (!usingAudioPipe && mpv != nullptr)
	{
		if (mpv_set_property_string(mpv, "ao", "pcm") < 0)
			return;
		usingAudioPipe = true;
	}

	const bool isFirstSetup = audioProcessor == nullptr || audioModuleResolved != am;
	if (isFirstSetup)
	{
		tearDownAudioGraph();
		audioNodeID = AudioProcessorGraph::NodeID(am->uidIncrement++);
		std::unique_ptr<VideoAudioProcessor> processor(new VideoAudioProcessor(this));
		audioProcessor = processor.get();
		am->graph.addNode(std::move(processor), audioNodeID);
		audioModuleResolved = am;

		if (!audioListenerRegistered)
		{
			am->addAudioModuleListener(this);
			audioListenerRegistered = true;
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

void MPVPlayer::audioModuleWillBeDestroyed(AudioModule* module)
{
	// The owning VideoLayer clears its selection; just detach the graph node here
	// so we do not touch the dying module after this callback returns.
	if (module == audioModuleResolved || module == targetAudioModule)
	{
		if (audioListenerRegistered && module == audioModuleResolved)
			audioListenerRegistered = false; // module is removing us
		audioModuleResolved = nullptr;
		audioProcessor = nullptr;
		targetAudioModule = nullptr;
	}
}


void MPVPlayer::onMPVUpdate()
{
	// libmpv invokes this callback from an arbitrary internal thread. JUCE's
	// listener lists may only be traversed from their owning message thread.
	frameUpdatePending.store(true, std::memory_order_release);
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
	if (frameUpdatePending.exchange(false, std::memory_order_acq_rel))
	{
		notifyFrameUpdate();
	}

	// load() short-circuited because the file was already loaded : the layer waits
	// for this callback to finalize its clip bookkeeping (duration, loadedClip), and
	// no mpv event will ever arrive for it. Fired from here so the layer has already
	// armed its pending clip when the notification reaches it.
	if (pendingSameFileNotify)
	{
		pendingSameFileNotify = false;
		if (mpv != nullptr && fileInfo.fileLoaded) notifyFileLoaded();
	}

	if (mpv == nullptr) return;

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
			pendingFileInfoMask = kMaskAll;
			mpv_get_property_async(mpv, kReqDuration, "duration", MPV_FORMAT_DOUBLE);
			mpv_get_property_async(mpv, kReqWidth, "width", MPV_FORMAT_INT64);
			mpv_get_property_async(mpv, kReqHeight, "height", MPV_FORMAT_INT64);
			mpv_get_property_async(mpv, kReqChannels, "audio-params/channel-count", MPV_FORMAT_INT64);
			mpv_get_property_async(mpv, kReqSampleRate, "audio-params/samplerate", MPV_FORMAT_INT64);
			eofReached = false;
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
				pendingFileInfoMask &= ~kMaskChannels;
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

			if (pendingFileInfoMask == 0 && !fileInfo.fileLoaded)
			{
				NLOG("MPV Player", "file info : duration=" << fileInfo.duration
							<< " " << fileInfo.width << "x" << fileInfo.height
							<< " channels=" << fileInfo.numChannels);
				fileInfo.fileLoaded = true;
				// Open CoreAudio once per load (null→coreaudio). Guard against
				// ao changes re-firing FILE_LOADED and looping forever.
				if (!audioBackendReadyForFile)
				{
					audioBackendReadyForFile = true;
					refreshAudioBackend();
				}
				notifyFileLoaded();
			}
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
	// Sound Card attached: device callback is the only clock. Push into the FIFO
	// as mpv writes and wait only on backpressure — never wall-clock pace against
	// CoreAudio (that dual-clock beat produced chirps/bloops).
	// No Sound Card: wall-clock pace so NDI / pipe drain stay realtime.
	setPriority(Priority::high);
	auto nextAudioDue = std::chrono::steady_clock::now();

	auto waitForOutputSpace = [this](int minFrames) -> bool
	{
		while (!threadShouldExit())
		{
			auto* proc = owner != nullptr ? owner->audioProcessor : nullptr;
			if (proc == nullptr) return true;
			if (proc->getFreeFrames() >= minFrames) return true;
			wait(1);
		}
		return false;
	};

	auto deliverFrames = [this, &nextAudioDue](float* interleaved, int frames) -> int
	{
		if (frames <= 0 || owner == nullptr) return 0;

		const bool hasSoundCard = owner->audioProcessor != nullptr;
		int accepted = frames;
		if (hasSoundCard)
		{
			accepted = owner->audioProcessor->onAudioPlay(interleaved, (unsigned int)frames, 0);
			if (accepted <= 0) return 0;
		}

		const uint64_t route = owner->ndiRouteId.load(std::memory_order_relaxed);
		if (route != 0)
			NDIOutModule::publishAudio(owner, route, interleaved, accepted,
				owner->pcmSampleRate.load(std::memory_order_relaxed));

		if (!hasSoundCard)
		{
			const int sampleRate = jmax(1, owner->pcmSampleRate.load(std::memory_order_relaxed));
			const auto now = std::chrono::steady_clock::now();
			if (nextAudioDue < now - std::chrono::milliseconds(200)) nextAudioDue = now;
			nextAudioDue += std::chrono::duration_cast<std::chrono::steady_clock::duration>(
				std::chrono::duration<double>((double)accepted / sampleRate));
			while (!threadShouldExit() && std::chrono::steady_clock::now() < nextAudioDue)
				wait(1);
		}
		return accepted;
	};

#if JUCE_WINDOWS
	if (pipeHandle == INVALID_HANDLE_VALUE) return;
	size_t pendingBytes = 0;

	while (!threadShouldExit())
	{
		if (!connected)
		{
			connected = ConnectNamedPipe(pipeHandle, NULL) ? true : GetLastError() == ERROR_PIPE_CONNECTED;
			if (!connected) { wait(5); continue; }
		}

		const int minChunk = jmax(256, owner->pcmSampleRate.load(std::memory_order_relaxed) / 50);
		if (!waitForOutputSpace(minChunk)) break;

		DWORD bytesAvail = 0;
		if (PeekNamedPipe(pipeHandle, NULL, 0, NULL, &bytesAvail, NULL))
		{
			if (bytesAvail > 0 || pendingBytes > 0)
			{
				DWORD bytesRead = 0;
				auto* bytes = reinterpret_cast<char*>(readBuffer.data());
				const size_t capacity = readBuffer.size() * sizeof(float);
				if (bytesAvail > 0)
				{
					const DWORD bytesToRead = jmin((DWORD)(capacity - pendingBytes), bytesAvail);
					if (!ReadFile(pipeHandle, bytes + pendingBytes, bytesToRead, &bytesRead, NULL))
						bytesRead = 0;
				}
				const size_t totalBytes = pendingBytes + (size_t)bytesRead;
				const int numFrames = (int)(totalBytes / (sizeof(float) * 2));
				const int accepted = deliverFrames(readBuffer.data(), numFrames);
				const size_t consumed = (size_t)accepted * sizeof(float) * 2;
				pendingBytes = totalBytes > consumed ? totalBytes - consumed : 0;
				if (pendingBytes > 0 && consumed > 0)
					std::memmove(bytes, bytes + consumed, pendingBytes);
				if (accepted == 0 && numFrames > 0) wait(1);
			}
			else wait(2);
		}
		else
		{
			DisconnectNamedPipe(pipeHandle);
			connected = false;
			pendingBytes = 0;
			ConnectNamedPipe(pipeHandle, NULL);
		}
	}
#else
	// O_RDWR keeps a "writer" on the FIFO so mpv closing ao=pcm on seek/load
	// does not deliver EOF to us. O_RDONLY caused silence + chirps on every reopen.
	fifoFd = ::open(pipePath.toRawUTF8(), O_RDWR | O_NONBLOCK);
	if (fifoFd < 0) return;

	size_t pendingBytes = 0;
	while (!threadShouldExit())
	{
		const int minChunk = jmax(256, owner->pcmSampleRate.load(std::memory_order_relaxed) / 50);
		if (!waitForOutputSpace(minChunk)) break;

		pollfd pfd { fifoFd, POLLIN, 0 };
		const int pr = ::poll(&pfd, 1, 20);
		if (pr < 0)
		{
			if (errno == EINTR) continue;
			wait(5);
			continue;
		}

		if ((pfd.revents & (POLLERR | POLLNVAL)) != 0)
		{
			wait(5);
			continue;
		}

		if ((pfd.revents & POLLIN) == 0 && pendingBytes == 0)
			continue;

		auto* bytes = reinterpret_cast<char*>(readBuffer.data());
		const size_t capacity = readBuffer.size() * sizeof(float);
		ssize_t count = 0;
		if (pendingBytes < capacity && (pfd.revents & POLLIN) != 0)
			count = ::read(fifoFd, bytes + pendingBytes, capacity - pendingBytes);

		if (count < 0)
		{
			if (errno == EAGAIN || errno == EWOULDBLOCK)
			{
				if (pendingBytes == 0) continue;
				count = 0;
			}
			else
			{
				wait(5);
				continue;
			}
		}

		if (count == 0 && pendingBytes == 0)
			continue;

		const size_t totalBytes = pendingBytes + (size_t) jmax((ssize_t) 0, count);
		const int frames = (int)(totalBytes / (sizeof(float) * 2));
		if (frames <= 0)
		{
			pendingBytes = totalBytes;
			continue;
		}

		const int accepted = deliverFrames(readBuffer.data(), frames);
		const size_t consumed = (size_t)accepted * sizeof(float) * 2;
		pendingBytes = totalBytes > consumed ? totalBytes - consumed : 0;
		if (pendingBytes > 0 && consumed > 0)
			memmove(bytes, bytes + consumed, pendingBytes);
		if (accepted == 0 && frames > 0) wait(1);
	}
#endif
}



// MPV Timers

juce_ImplementSingleton(MPVTimers);

MPVTimers::MPVTimers()
{
	startTimerHz(60);
}

MPVTimers::~MPVTimers() {
	stopTimer();
	players.clear();
}

void MPVTimers::registerMPV(MPVPlayer* vm)
{
	players.addIfNotAlreadyThere(vm);
}

void MPVTimers::unregisterMPV(MPVPlayer* vm)
{
	players.removeAllInstancesOf(vm);
}

void MPVTimers::timerCallback()
{
	for (auto p : players)
	{
		p->pullEvents();
	}
}
