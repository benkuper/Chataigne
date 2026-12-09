#pragma once

#include "mpv/client.h"
#include "mpv/render_gl.h"

#if defined(__linux__)
#include <clocale>
#include <cstring>
#include <mutex>
#endif

namespace MPVRuntimeCompat
{
	inline mpv_handle* createClient()
	{
#if defined(__linux__)
		// libmpv reads the process-wide numeric locale, not a thread override.
		// Keep it at C for playback, probing and thumbnail generation. Leave
		// the character, message and other locale categories alone.
		static std::mutex creationMutex;
		const std::lock_guard<std::mutex> lock(creationMutex);
		const auto* numeric = std::setlocale(LC_NUMERIC, nullptr);
		if (numeric == nullptr || std::strcmp(numeric, "C") != 0)
			std::setlocale(LC_NUMERIC, "C");
#endif
		return mpv_create();
	}

	inline int createOpenGLContext(mpv_render_context** renderer, mpv_handle* client,
		void* (*getProcAddress)(void*, const char*), void* userdata = nullptr)
	{
		mpv_opengl_init_params current{};
		current.get_proc_address = getProcAddress;
		current.get_proc_address_ctx = userdata;
		void* initParams = &current;

#if defined(__linux__)
		// MPV_CLIENT_API_VERSION 2.0 removed extra_exts. Jammy's libmpv.so.1
		// still reads the third field despite our newer vendored headers.
		struct OpenGLInitV1
		{
			decltype(current.get_proc_address) getProcAddress;
			void* userdata;
			const char* extraExtensions;
		};
		OpenGLInitV1 legacy{ getProcAddress, userdata, nullptr };
		if (mpv_client_api_version() < MPV_MAKE_VERSION(2, 0))
			initParams = &legacy;
#endif

		int advancedControl = 1;
		mpv_render_param params[]{
			{ MPV_RENDER_PARAM_API_TYPE, const_cast<char*>(MPV_RENDER_API_TYPE_OPENGL) },
			{ MPV_RENDER_PARAM_OPENGL_INIT_PARAMS, initParams },
			// Enabled at creation. Callers must pump update() even before FILE_LOADED.
			{ MPV_RENDER_PARAM_ADVANCED_CONTROL, &advancedControl },
			{ MPV_RENDER_PARAM_INVALID, nullptr }
		};
		return mpv_render_context_create(renderer, client, params);
	}
}
