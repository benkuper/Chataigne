/*
  ==============================================================================

	VideoGLContext.cpp
	Ported from MapGyver's GlContextHolder (OpenGLManager), stripped of the
	MapGyver-specific parts (Ultralight, RMPSettings fps limit).

  ==============================================================================
*/

#include "VideoGLContext.h"

#include "Common/CommonIncludes.h"
#include "ui/CompositionRenderer.h"

#if JUCE_MAC
#include <dlfcn.h>
#endif

using namespace juce;
using namespace juce::gl;

namespace
{
#if JUCE_MAC
	// Loaded at runtime so this unity build does not include CoreGraphics
	// headers after `using namespace juce` (that makes Point ambiguous).
	struct MacRefreshTime
	{
		int64_t timeValue;
		int32_t timeScale;
		int32_t flags;
	};

	using MacDisplayLinkRef = void*;
	using MacDisplayCallback = int (*)(MacDisplayLinkRef, const void*, const void*, uint64_t, uint64_t*, void*);

	struct MacDisplayLinkApi
	{
		int (*create)(uint32_t, MacDisplayLinkRef*) = nullptr;
		int (*setCallback)(MacDisplayLinkRef, MacDisplayCallback, void*) = nullptr;
		int (*start)(MacDisplayLinkRef) = nullptr;
		int (*stop)(MacDisplayLinkRef) = nullptr;
		void (*release)(MacDisplayLinkRef) = nullptr;
		MacRefreshTime (*nominalPeriod)(MacDisplayLinkRef) = nullptr;
		uint32_t (*mainDisplay)() = nullptr;

		bool resolve()
		{
			dlopen("/System/Library/Frameworks/CoreVideo.framework/CoreVideo", RTLD_LAZY);
			dlopen("/System/Library/Frameworks/CoreGraphics.framework/CoreGraphics", RTLD_LAZY);
			create = reinterpret_cast<decltype(create)>(dlsym(RTLD_DEFAULT, "CVDisplayLinkCreateWithCGDisplay"));
			setCallback = reinterpret_cast<decltype(setCallback)>(dlsym(RTLD_DEFAULT, "CVDisplayLinkSetOutputCallback"));
			start = reinterpret_cast<decltype(start)>(dlsym(RTLD_DEFAULT, "CVDisplayLinkStart"));
			stop = reinterpret_cast<decltype(stop)>(dlsym(RTLD_DEFAULT, "CVDisplayLinkStop"));
			release = reinterpret_cast<decltype(release)>(dlsym(RTLD_DEFAULT, "CVDisplayLinkRelease"));
			nominalPeriod = reinterpret_cast<decltype(nominalPeriod)>(dlsym(RTLD_DEFAULT, "CVDisplayLinkGetNominalOutputVideoRefreshPeriod"));
			mainDisplay = reinterpret_cast<decltype(mainDisplay)>(dlsym(RTLD_DEFAULT, "CGMainDisplayID"));
			return create != nullptr && setCallback != nullptr && start != nullptr && stop != nullptr
				&& release != nullptr && nominalPeriod != nullptr && mainDisplay != nullptr;
		}
	};
#endif

	// Paces on-screen paints to the display refresh. The holder's 1x1 context
	// does not block on vsync; this link is the clock the picture follows.
	class VideoDisplayLink : private AsyncUpdater
	{
	public:
		void start()
		{
#if JUCE_MAC
			if (link != nullptr) return;

			static const auto resolvedApi = []
			{
				MacDisplayLinkApi result;
				return result.resolve() ? result : MacDisplayLinkApi{};
			}();
			if (resolvedApi.create == nullptr) return;
			api = resolvedApi;

			MacDisplayLinkRef created = nullptr;
			if (api.create(api.mainDisplay(), &created) != 0 || created == nullptr)
				return;

			link = created;
			api.setCallback(link, &outputCallback, this);

			const MacRefreshTime nominal = api.nominalPeriod(link);
			constexpr int indefinite = 1;
			if ((nominal.flags & indefinite) == 0 && nominal.timeScale > 0 && nominal.timeValue > 0)
				periodMs.store(jlimit(4.0, 40.0, 1000.0 * (double)nominal.timeValue / (double)nominal.timeScale));

			if (api.start(link) != 0)
			{
				api.release(link);
				link = nullptr;
				return;
			}

			NLOG("Video", "Display link period " << String(periodMs.load(), 2) << " ms");
			CompositionRenderer::setDisplayLinkPacing(true);
#endif
		}

		void stop()
		{
			CompositionRenderer::setDisplayLinkPacing(false);
#if JUCE_MAC
			if (link == nullptr) return;
			if (api.stop != nullptr) api.stop(link);
			if (api.release != nullptr) api.release(link);
			link = nullptr;
			cancelPendingUpdate();
#endif
		}

		double refreshPeriodMs() const { return periodMs.load(); }

	private:
#if JUCE_MAC
		static int outputCallback(MacDisplayLinkRef, const void*, const void*, uint64_t, uint64_t*, void* context)
		{
			static_cast<VideoDisplayLink*>(context)->triggerAsyncUpdate();
			return 0;
		}

		MacDisplayLinkApi api;
		MacDisplayLinkRef link = nullptr;
#endif
		std::atomic<double> periodMs { 1000.0 / 60.0 };

		void handleAsyncUpdate() override
		{
			CompositionRenderer::presentOnVsync();
		}
	};

	VideoDisplayLink& videoDisplayLink()
	{
		static VideoDisplayLink link;
		return link;
	}
}

juce_ImplementSingleton(VideoGLContext)

// ==============================================================================
// VideoGLSurface
// ==============================================================================

VideoGLSurface::VideoGLSurface(VideoGLContext* _holder) :
	holder(_holder)
{
	setOpaque(true);
}

VideoGLSurface::~VideoGLSurface()
{
	hideGL();
}

void VideoGLSurface::showGL()
{
	if (isShowingGL) return;

	if (holder == nullptr) return;

	isShowingGL = true;
	context.setRenderer(this);
	context.setContinuousRepainting(true);
	context.setComponentPaintingEnabled(false);

	// The holder attaches us, but only once its own native context exists so
	// that setNativeSharedContext() is called before attachTo() (JUCE asserts
	// on that order, and without a real share context we would sample textures
	// belonging to another context, which flickers).
	holder->registerSharedRenderer(this);
}

void VideoGLSurface::attachSharedContext(void* nativeContextToShare)
{
	if (!isShowingGL || isAttachedToComponent) return;
	if (nativeContextToShare == nullptr) return;

	context.setNativeSharedContext(nativeContextToShare);
	context.attachTo(*this);
	isAttachedToComponent = true;

	NLOG("Video", "GL surface attached, sharing holder context");
}

void VideoGLSurface::hideGL()
{
	if (!isShowingGL) return;

	isShowingGL = false;

	if (isAttachedToComponent)
	{
		context.detach();
		isAttachedToComponent = false;
	}

	if (holder != nullptr)
		holder->unregisterSharedRenderer(this);
}

void VideoGLSurface::newOpenGLContextCreated()
{
#if JUCE_WINDOWS
	if (glDebugMessageControl != nullptr)
	{
		glDebugMessageControl(GL_DEBUG_SOURCE_API, GL_DEBUG_TYPE_OTHER, GL_DEBUG_SEVERITY_NOTIFICATION, 0, 0, GL_FALSE);
	}
	glDisable(GL_DEBUG_OUTPUT);
#endif

	renderVideoGL();
}

void VideoGLSurface::renderOpenGL()
{
	renderVideoGL();

	// Diagnostics : surface a GL error instead of silently rendering nothing.
	static int frameCount = 0;
	if ((frameCount++ % 120) == 0)
	{
		const GLenum error = glGetError();
		if (error != GL_NO_ERROR)
			NLOGERROR("Video", "GL surface error 0x" << juce::String::toHexString((int) error));
	}
}

void VideoGLSurface::openGLContextClosing()
{
}

// ==============================================================================
// VideoGLContext
// ==============================================================================

VideoGLContext::VideoGLContext() :
	timeAtRender(0)
{
	offScreenRenderComponent.setSize(1, 1); // (1, 1) is the minimum size for an OpenGL context (on Windows at least)
}

VideoGLContext::~VideoGLContext()
{
	detach();
}

void VideoGLContext::setup(juce::Component* topLevelComponent)
{
	offScreenRenderComponent.setWantsKeyboardFocus(false);
	offScreenRenderComponent.setInterceptsMouseClicks(false, false);
	topLevelComponent->addComponentListener(this);
	parent = topLevelComponent;
	if (renderUsers.load() > 0) triggerAsyncUpdate();
}

void VideoGLContext::retainRendering()
{
	if (renderUsers.fetch_add(1) == 0) triggerAsyncUpdate();
}

void VideoGLContext::releaseRendering()
{
	const int previous = renderUsers.fetch_sub(1);
	jassert(previous > 0);
	if (previous == 1) triggerAsyncUpdate();
}

void VideoGLContext::handleAsyncUpdate()
{
	if (parent != nullptr && renderUsers.load() > 0)
	{
		if (!rendering) startRendering();
		applySharedContexts();
	}
	else
	{
		stopRendering();
	}
}

void VideoGLContext::startRendering()
{
	rendering = true;
	if (!gpuPreferenceApplied)
	{
		VideoGPUPreference::applyBestAvailable();
		gpuPreferenceApplied = true;
	}

	parent->addAndMakeVisible(offScreenRenderComponent);
	timeAtRender = 0;
	context.setRenderer(this);
	context.setContinuousRepainting(true);
	context.setComponentPaintingEnabled(false);
	videoDisplayLink().start();
	context.attachTo(offScreenRenderComponent);
	startTimerHz(60);
}

void VideoGLContext::stopRendering()
{
	if (!rendering) return;
	rendering = false;
	stopTimer();
	videoDisplayLink().stop();
	context.detach();
	context.setRenderer(nullptr);
	if (auto* host = offScreenRenderComponent.getParentComponent())
		host->removeChildComponent(&offScreenRenderComponent);
	CompositionRenderer::clearActiveCues();
	CompositionRenderer::drainRetiredSurfaces();
}

//==============================================================================
// The context holder MUST explicitly call detach in its destructor

void VideoGLContext::detach()
{
	jassert(juce::MessageManager::getInstance()->isThisTheMessageThread());
	cancelPendingUpdate();
	stopRendering();

	if (parent != nullptr) parent->removeComponentListener(this);
	parent = nullptr;

	{
		const juce::ScopedLock arrayLock(clients.getLock());
		const int n = clients.size();
		for (int i = 0; i < n; ++i)
			if (juce::Component* comp = clients[i]->c)
				comp->removeComponentListener(this);
	}
}

//==============================================================================
// Clients MUST call unregisterOpenGlRenderer manually in their destructors!!

void VideoGLContext::registerOpenGlRenderer(juce::OpenGLRenderer* child, int priority)
{
	jassert(juce::MessageManager::getInstance()->isThisTheMessageThread());

	if (child == nullptr) return;

	const juce::ScopedLock arrayLock(clients.getLock());
	if (findClientIndexForRenderer(child) < 0)
	{
		juce::Component* c = dynamic_cast<juce::Component*>(child);
		Client::State state = c == nullptr ? Client::State::running : Client::State::suspended;
		clients.add(new Client(child, c, state, priority));
		std::sort(clients.begin(), clients.end(), [](const Client* a, const Client* b) { return a->glPriority < b->glPriority; });
		if (c != nullptr) c->addComponentListener(this);
		retainRendering();
	}
}

void VideoGLContext::unregisterOpenGlRenderer(juce::OpenGLRenderer* child)
{
	jassert(juce::MessageManager::getInstance()->isThisTheMessageThread());

	Client* client = nullptr;
	{
		const juce::ScopedLock arrayLock(clients.getLock());
		const int index = findClientIndexForRenderer(child);
		if (index >= 0)
			client = clients[index];

		if (client != nullptr)
		{
			const juce::ScopedLock stateChangeLock(stateChangeCriticalSection);
			client->nextState = Client::State::suspended;
			if (client->c != nullptr)
				client->c->removeComponentListener(this);
		}
	}

	if (client != nullptr)
	{
		if (context.getRawContext() != nullptr)
			context.executeOnGLThread([this](juce::OpenGLContext&) { checkComponents(false, false); }, true);

		const juce::ScopedLock arrayLock(clients.getLock());
		client->c = nullptr;
		clients.removeObject(client);
		releaseRendering();
	}
}

void VideoGLContext::registerSharedRenderer(VideoGLSurface* r)
{
	if (r == nullptr || !sharedRenderers.addIfNotAlreadyThere(r)) return;
	retainRendering();
	applySharedContexts();
}

void VideoGLContext::unregisterSharedRenderer(VideoGLSurface* r)
{
	if (sharedRenderers.removeAllInstancesOf(r) > 0) releaseRendering();
}

void VideoGLContext::applySharedContexts()
{
	jassert(juce::MessageManager::getInstance()->isThisTheMessageThread());

	// getRawContext() is only valid once the holder's CachedImage has created the
	// native context on its render thread. Until then we simply retry later.
	if (!canRenderVideo.load()) return;
	void* const raw = context.getRawContext();
	if (raw == nullptr) return;

	for (auto* r : sharedRenderers)
		if (r != nullptr)
			r->attachSharedContext(raw);
}

//==============================================================================

void VideoGLContext::checkComponents(bool isClosing, bool isDrawing)
{
	if (!isClosing && !canRenderVideo.load()) return;

	juce::Array<Client*> initClients, runningClients;

	{
		juce::ScopedLock arrayLock(clients.getLock());
		juce::ScopedLock stateLock(stateChangeCriticalSection);

		const int n = clients.size();

		for (int i = 0; i < n; ++i)
		{
			Client* client = clients[i];
			if (client->r != nullptr)
			{
				Client::State nextState = (isClosing ? Client::State::suspended : client->nextState);

				if (client->currentState == Client::State::running && nextState == Client::State::running)   runningClients.add(client);
				else if (client->currentState == Client::State::suspended && nextState == Client::State::running)   initClients.add(client);
				else if (client->currentState == Client::State::running && nextState == Client::State::suspended)
				{
					client->r->openGLContextClosing();
				}

				client->currentState = nextState;
			}
		}
	}

	for (int i = 0; i < initClients.size(); ++i)
		initClients.getReference(i)->r->newOpenGLContextCreated();

	if (runningClients.size() > 0 && isDrawing)
	{
		for (int i = 0; i < runningClients.size(); ++i)
			runningClients.getReference(i)->r->renderOpenGL();
	}
}

//==============================================================================

void VideoGLContext::componentParentHierarchyChanged(juce::Component& component)
{
	if (Client* client = findClientForRenderer(dynamic_cast<juce::OpenGLRenderer*>(&component)))
	{
		juce::ScopedLock stateChangeLock(stateChangeCriticalSection);
		client->nextState = (parent != nullptr && parent->isParentOf(&component) && component.isVisible() ? Client::State::running : Client::State::suspended);
	}
}

void VideoGLContext::componentVisibilityChanged(juce::Component& component)
{
	if (Client* client = findClientForRenderer(dynamic_cast<juce::OpenGLRenderer*>(&component)))
	{
		juce::ScopedLock stateChangeLock(stateChangeCriticalSection);
		client->nextState = (parent != nullptr && parent->isParentOf(&component) && component.isVisible() ? Client::State::running : Client::State::suspended);
	}
}

void VideoGLContext::componentBeingDeleted(juce::Component& component)
{
	if (&component == parent)
	{
		parent = nullptr;
		triggerAsyncUpdate();
		return;
	}

	Client* client = nullptr;
	{
		const juce::ScopedLock arrayLock(clients.getLock());
		const int index = findClientIndexForComponent(&component);
		if (index >= 0)
			client = clients[index];

		if (client != nullptr)
		{
			jassert(client->nextState == Client::State::suspended);
			const juce::ScopedLock stateChangeLock(stateChangeCriticalSection);
			client->nextState = Client::State::suspended;
			component.removeComponentListener(this);
		}
	}

	if (client != nullptr)
	{
		if (context.getRawContext() != nullptr)
			context.executeOnGLThread([this](juce::OpenGLContext&) { checkComponents(false, false); }, true);

		const juce::ScopedLock arrayLock(clients.getLock());
		client->c = nullptr;
		clients.removeObject(client);
		releaseRendering();
	}
}

//==============================================================================

void VideoGLContext::newOpenGLContextCreated()
{
	const char* version = (const char*)glGetString(GL_VERSION);
	const char* vendor = (const char*)glGetString(GL_VENDOR);
	const char* renderer = (const char*)glGetString(GL_RENDERER);

	String openGLInfo = "OpenGL Version: " + String(version) + "\n"
		"Vendor: " + String(vendor) + "\n"
		"Renderer: " + String(renderer);

	NLOG("Video", "OpenGL init :\n" << openGLInfo);

	const bool supported = context.areShadersAvailable() && glCreateShader != nullptr
		&& glGenFramebuffers != nullptr && glBindFramebuffer != nullptr;
	canRenderVideo.store(supported);
	if (!supported)
	{
		NLOGERROR("Video", "Video rendering requires OpenGL shaders and framebuffer support. " << openGLInfo);
		return;
	}

#if JUCE_MAC
	// setSwapInterval before attach never reached the native context, so JUCE
	// left this 1x1 view at interval 1. An occluded view then sleeps in 16 ms
	// steps, which walks against the real refresh. The display link paces us.
	context.setSwapInterval(0);
#endif

	// The holder's native context only exists now : hand it to the surfaces that
	// registered earlier (message thread, because it creates their contexts).
	triggerAsyncUpdate();

#if JUCE_WINDOWS
	if (glDebugMessageControl != nullptr)
	{
		glDebugMessageControl(GL_DEBUG_SOURCE_API, GL_DEBUG_TYPE_OTHER, GL_DEBUG_SEVERITY_NOTIFICATION, 0, 0, GL_FALSE);
	}
	glDisable(GL_DEBUG_OUTPUT);
#endif

	CompositionRenderer::renderFrame();

	checkComponents(false, false);
}

void VideoGLContext::renderOpenGL()
{
	if (!canRenderVideo.load()) return;

	const double t = Time::getMillisecondCounterHiRes();
	// A running display link measures the refresh, so a second render inside
	// that period is dropped. Without one, keep the 16 ms ceiling: rendering
	// faster than the readback only burns GPU time and stalls the message thread.
	const double minGapMs = CompositionRenderer::isDisplayLinkPacing()
		? videoDisplayLink().refreshPeriodMs() * 0.5
		: 16.0;
	if (t - timeAtRender < minGapMs) return;
	timeAtRender = t;

	CompositionRenderer::renderFrame();

	checkComponents(false, true);
}

void VideoGLContext::timerCallback()
{
	CompositionRenderer::updateActiveCues();
}

void VideoGLContext::openGLContextClosing()
{
	if (!canRenderVideo.exchange(false)) return;

	checkComponents(true, false);
	CompositionRenderer::releaseGLResources();
}

//==============================================================================

int VideoGLContext::findClientIndexForComponent(juce::Component* c) const
{
	const juce::ScopedLock arrayLock(clients.getLock());
	const int n = clients.size();
	for (int i = 0; i < n; ++i)
		if (c == clients[i]->c)
			return i;

	return -1;
}

int VideoGLContext::findClientIndexForRenderer(juce::OpenGLRenderer* r) const
{
	const juce::ScopedLock arrayLock(clients.getLock());
	const int n = clients.size();
	for (int i = 0; i < n; ++i)
		if (r == clients[i]->r)
			return i;

	return -1;
}

VideoGLContext::Client* VideoGLContext::findClientForRenderer(juce::OpenGLRenderer* r)
{
	const juce::ScopedLock arrayLock(clients.getLock());
	const int index = findClientIndexForRenderer(r);
	if (index >= 0 && index < clients.size())
		return clients[index];

	return nullptr;
}
