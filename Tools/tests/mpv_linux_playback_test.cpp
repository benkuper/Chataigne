#include "TimeMachine/Sequence/layers/video/MPVRuntimeCompat.h"

#include <GL/glx.h>
#include <chrono>
#include <clocale>
#include <cstring>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>

namespace
{
void check(bool condition, const char* message)
{
    if (!condition)
        throw std::runtime_error(message);
}

void checkMPV(int result, const char* operation)
{
    if (result < 0)
        throw std::runtime_error(std::string(operation) + " failed: " + mpv_error_string(result));
}

void* getProcAddress(void*, const char* name)
{
    return reinterpret_cast<void*>(glXGetProcAddressARB(reinterpret_cast<const GLubyte*>(name)));
}

struct TestGL
{
    TestGL()
    {
        display = XOpenDisplay(nullptr);
        check(display != nullptr, "Could not open the test X display");
        int attributes[]{ GLX_RGBA, GLX_RED_SIZE, 8, GLX_GREEN_SIZE, 8, GLX_BLUE_SIZE, 8, None };
        auto* visual = glXChooseVisual(display, DefaultScreen(display), attributes);
        check(visual != nullptr, "No GLX RGB visual");
        const auto root = RootWindow(display, visual->screen);
        colormap = XCreateColormap(display, root, visual->visual, AllocNone);
        XSetWindowAttributes settings{};
        settings.colormap = colormap;
        window = XCreateWindow(display, root, 0, 0, 64, 64, 0, visual->depth,
            InputOutput, visual->visual, CWColormap, &settings);
        context = glXCreateContext(display, visual, nullptr, True);
        XFree(visual);
        check(context != nullptr, "Could not create the test GL context");
        XMapWindow(display, window);
        XSync(display, False);
        check(glXMakeCurrent(display, window, context) != False, "Could not activate the test GL context");
    }

    ~TestGL()
    {
        glXMakeCurrent(display, None, nullptr);
        glXDestroyContext(display, context);
        XDestroyWindow(display, window);
        XFreeColormap(display, colormap);
        XCloseDisplay(display);
    }

    Display* display = nullptr;
    GLXContext context = nullptr;
    Window window = 0;
    Colormap colormap = 0;
};
}

int main(int argc, char** argv)
{
    try
    {
        check(argc == 2, "Expected the path to the test video");
        TestGL gl;
        check(std::setlocale(LC_ALL, "") != nullptr, "Could not activate the test locale");
        check(std::strcmp(std::localeconv()->decimal_point, ",") == 0, "Test needs a comma-decimal locale");
        const std::string characterLocale = std::setlocale(LC_CTYPE, nullptr);

        std::unique_ptr<mpv_handle, decltype(&mpv_terminate_destroy)> client(
            MPVRuntimeCompat::createClient(), mpv_terminate_destroy);
        check(client != nullptr, "libmpv rejected the test locale");
        check(std::strcmp(std::localeconv()->decimal_point, ".") == 0, "Numeric locale was not normalized");
        check(characterLocale == std::setlocale(LC_CTYPE, nullptr), "Character locale changed");
        checkMPV(mpv_set_option_string(client.get(), "vo", "libmpv"), "Set video output");
        checkMPV(mpv_set_option_string(client.get(), "ao", "null"), "Disable audio device");
        checkMPV(mpv_set_option_string(client.get(), "hwdec", "no"), "Set software decoding");
        checkMPV(mpv_set_option_string(client.get(), "pause", "yes"), "Pause at the first frame");
        checkMPV(mpv_initialize(client.get()), "Initialize libmpv");

        mpv_render_context* rawRenderer = nullptr;
        checkMPV(MPVRuntimeCompat::createOpenGLContext(&rawRenderer, client.get(), getProcAddress),
            "Create libmpv GL context");
        std::unique_ptr<mpv_render_context, decltype(&mpv_render_context_free)> renderer(
            rawRenderer, mpv_render_context_free);

        const char* load[]{ "loadfile", argv[1], nullptr };
        checkMPV(mpv_command_async(client.get(), 0, load), "Load the test video");

        mpv_opengl_fbo target{ 0, 64, 64, 0 };
        int blockForTarget = 0;
        mpv_render_param renderParams[]{
            { MPV_RENDER_PARAM_OPENGL_FBO, &target },
            { MPV_RENDER_PARAM_BLOCK_FOR_TARGET_TIME, &blockForTarget },
            { MPV_RENDER_PARAM_INVALID, nullptr }
        };
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (std::chrono::steady_clock::now() < deadline)
        {
            if (mpv_render_context_update(renderer.get()) & MPV_RENDER_UPDATE_FRAME)
            {
                checkMPV(mpv_render_context_render(renderer.get(), renderParams), "Render a video frame");
                unsigned char pixel[4]{};
                glReadPixels(32, 32, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
                if (pixel[0] > 170 && pixel[1] < 80 && pixel[2] < 80)
                {
                    const auto version = mpv_client_api_version();
                    std::cout << "Rendered a frame with libmpv "
                              << (version >> 16) << '.' << (version & 0xFFFF)
                              << " under a comma-decimal user locale\n";
                    return 0;
                }
            }
            const auto* event = mpv_wait_event(client.get(), 0.02);
            if (event->event_id == MPV_EVENT_END_FILE)
            {
                const auto* end = static_cast<const mpv_event_end_file*>(event->data);
                if (end != nullptr && end->reason == MPV_END_FILE_REASON_ERROR)
                    checkMPV(end->error, "Decode the test video");
            }
        }
        throw std::runtime_error("No decoded frame reached the OpenGL framebuffer");
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
