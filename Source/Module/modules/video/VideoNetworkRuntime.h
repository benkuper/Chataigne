#pragma once

#include <juce_core/juce_core.h>
#include "../../../../External/ndi/include/Processing.NDI.Lib.h"
#define OMT_DYNAMIC_LOAD
#include "../../../../External/omt/include/libomt.h"
#include <mutex>

namespace VideoNetworkRuntime
{
    inline bool openLibrary(juce::DynamicLibrary& library, const juce::StringArray& names,
                            const juce::StringArray& environmentVariables,
                            const juce::StringArray& extraDirectories = {})
    {
        using namespace juce;
        const auto executable = File::getSpecialLocation(File::currentExecutableFile).getParentDirectory();
        StringArray directories { executable.getFullPathName() };
#if JUCE_MAC
        directories.add(executable.getSiblingFile("Frameworks").getFullPathName());
#elif JUCE_LINUX
        directories.add(executable.getSiblingFile("lib").getFullPathName());
#endif
        for (const auto& variable : environmentVariables)
        {
            const auto directory = SystemStats::getEnvironmentVariable(variable, {});
            if (directory.isNotEmpty()) directories.add(directory);
        }
        for (const auto& directory : extraDirectories)
            if (directory.isNotEmpty()) directories.add(directory);
#if ! JUCE_WINDOWS
        directories.add("/usr/local/lib");
#endif
        for (const auto& directory : directories)
            for (const auto& name : names)
                if (library.open(File(directory).getChildFile(name).getFullPathName())) return true;
        for (const auto& name : names)
            if (library.open(name)) return true;
        return false;
    }

    struct NDI
    {
        juce::DynamicLibrary library;
        std::mutex lock;
        bool ready = false;
#define CHATAIGNE_NDI_FUNCTION(name) decltype(&NDIlib_##name) name = nullptr;
        CHATAIGNE_NDI_FUNCTION(initialize)
        CHATAIGNE_NDI_FUNCTION(is_supported_CPU)
        CHATAIGNE_NDI_FUNCTION(send_create)
        CHATAIGNE_NDI_FUNCTION(send_destroy)
        CHATAIGNE_NDI_FUNCTION(send_get_no_connections)
        CHATAIGNE_NDI_FUNCTION(send_send_video_v2)
        CHATAIGNE_NDI_FUNCTION(send_send_video_async_v2)
        CHATAIGNE_NDI_FUNCTION(send_send_audio_v2)
        CHATAIGNE_NDI_FUNCTION(find_create_v2)
        CHATAIGNE_NDI_FUNCTION(find_wait_for_sources)
        CHATAIGNE_NDI_FUNCTION(find_get_current_sources)
        CHATAIGNE_NDI_FUNCTION(find_destroy)
        CHATAIGNE_NDI_FUNCTION(recv_create_v3)
        CHATAIGNE_NDI_FUNCTION(recv_destroy)
        CHATAIGNE_NDI_FUNCTION(recv_connect)
        CHATAIGNE_NDI_FUNCTION(recv_capture_v2)
        CHATAIGNE_NDI_FUNCTION(recv_free_video_v2)
#undef CHATAIGNE_NDI_FUNCTION

        bool load()
        {
            const std::lock_guard<std::mutex> guard(lock);
            if (ready) return true;
#if JUCE_WINDOWS
            const juce::StringArray names { NDILIB_LIBRARY_NAME };
#elif JUCE_MAC
            const juce::StringArray names { "libndi.dylib", "libndi.6.dylib", "libndi.5.dylib" };
#else
            const juce::StringArray names { "libndi.so.6", "libndi.so.5", "libndi.so" };
#endif
            // Debug Silicon builds do not always copy libndi into Frameworks (release CI does).
            // Also look next to the repo SDK and a common NDI Tools install.
            juce::StringArray extraDirs;
#if JUCE_MAC
            {
                using namespace juce;
                const File exe = File::getSpecialLocation(File::currentExecutableFile);
                // .../Builds/<exporter>/build/<Config>/Chataigne.app/Contents/MacOS
                const File appBundle = exe.getParentDirectory().getParentDirectory().getParentDirectory();
                const File buildsExporter = appBundle.getParentDirectory().getParentDirectory().getParentDirectory();
                const File repoRoot = buildsExporter.getParentDirectory().getParentDirectory();
                const File sdkLib = repoRoot.getChildFile("External/ndi/lib/osx");
                if (sdkLib.isDirectory()) extraDirs.add(sdkLib.getFullPathName());
                const File ndiLauncher = File("/Applications/NDI Launcher.app/Contents/Frameworks");
                if (ndiLauncher.isDirectory()) extraDirs.add(ndiLauncher.getFullPathName());
                const File installedApp = File("/Applications/Chataigne.app/Contents/Frameworks");
                if (installedApp.isDirectory()) extraDirs.add(installedApp.getFullPathName());
            }
#endif
            if (!openLibrary(library, names, { "NDI_RUNTIME_DIR_V6", "NDI_RUNTIME_DIR_V5" }, extraDirs)) return false;
#define CHATAIGNE_NDI_LOAD(name) name = reinterpret_cast<decltype(name)>(library.getFunction("NDIlib_" #name)); if (!name) return false;
            CHATAIGNE_NDI_LOAD(initialize)
            CHATAIGNE_NDI_LOAD(is_supported_CPU)
            CHATAIGNE_NDI_LOAD(send_create)
            CHATAIGNE_NDI_LOAD(send_destroy)
            CHATAIGNE_NDI_LOAD(send_get_no_connections)
            CHATAIGNE_NDI_LOAD(send_send_video_v2)
            CHATAIGNE_NDI_LOAD(find_create_v2)
            CHATAIGNE_NDI_LOAD(find_wait_for_sources)
            CHATAIGNE_NDI_LOAD(find_get_current_sources)
            CHATAIGNE_NDI_LOAD(find_destroy)
            CHATAIGNE_NDI_LOAD(recv_create_v3)
            CHATAIGNE_NDI_LOAD(recv_destroy)
            CHATAIGNE_NDI_LOAD(recv_connect)
            CHATAIGNE_NDI_LOAD(recv_capture_v2)
            CHATAIGNE_NDI_LOAD(recv_free_video_v2)
            // Optional on older runtimes ; fall back to synchronous send.
            send_send_video_async_v2 = reinterpret_cast<decltype(send_send_video_async_v2)>(
                library.getFunction("NDIlib_send_send_video_async_v2"));
            CHATAIGNE_NDI_LOAD(send_send_audio_v2)
#undef CHATAIGNE_NDI_LOAD
            ready = is_supported_CPU() && initialize();
            return ready;
        }

        static NDI& get()
        {
            // Keep process-wide SDK services alive while any module can use them.
            static auto* runtime = new NDI();
            return *runtime;
        }
    };

    struct OMT
    {
        juce::DynamicLibrary library, codec;
        std::mutex lock;
        bool ready = false;
        bool libraryLoaded = false, codecLoaded = false;
#define CHATAIGNE_OMT_FUNCTION(name) decltype(&omt_##name) name = nullptr;
        CHATAIGNE_OMT_FUNCTION(send_create)
        CHATAIGNE_OMT_FUNCTION(send_destroy)
        CHATAIGNE_OMT_FUNCTION(send_setsenderinformation)
        CHATAIGNE_OMT_FUNCTION(send)
        CHATAIGNE_OMT_FUNCTION(discovery_getaddresses)
        CHATAIGNE_OMT_FUNCTION(receive_create)
        CHATAIGNE_OMT_FUNCTION(receive)
        CHATAIGNE_OMT_FUNCTION(receive_destroy)
#undef CHATAIGNE_OMT_FUNCTION

        bool load()
        {
            const std::lock_guard<std::mutex> guard(lock);
            if (ready) return true;
#if JUCE_WINDOWS
            if (juce::SystemStats::getOperatingSystemType() < juce::SystemStats::Windows10) return false;
            const juce::StringArray names { "libomt.dll" }, codecs { "libvmx.dll" };
#elif JUCE_MAC
            const juce::StringArray names { "libomt.dylib" }, codecs { "libvmx.dylib" };
#else
            const juce::StringArray names { "libomt.so" }, codecs { "libvmx.so" };
#endif
            // Debug Silicon builds do not always copy OMT into Frameworks (release CI does).
            // Also look next to the repo SDK, like NDI.
            juce::StringArray extraDirs;
#if JUCE_MAC
            {
                using namespace juce;
                const File exe = File::getSpecialLocation(File::currentExecutableFile);
                const File appBundle = exe.getParentDirectory().getParentDirectory().getParentDirectory();
                const File buildsExporter = appBundle.getParentDirectory().getParentDirectory().getParentDirectory();
                const File repoRoot = buildsExporter.getParentDirectory().getParentDirectory();
                const File sdkLib = repoRoot.getChildFile("External/omt/lib/osx");
                if (sdkLib.isDirectory()) extraDirs.add(sdkLib.getFullPathName());
                const File installedApp = File("/Applications/Chataigne.app/Contents/Frameworks");
                if (installedApp.isDirectory()) extraDirs.add(installedApp.getFullPathName());
            }
#endif
            // A missing codec can otherwise terminate the NativeAOT runtime on first send.
            if (!codecLoaded) codecLoaded = openLibrary(codec, codecs, { "CHATAIGNE_OMT_RUNTIME_DIR" }, extraDirs);
            if (!codecLoaded) return false;
            if (!libraryLoaded) libraryLoaded = openLibrary(library, names, { "CHATAIGNE_OMT_RUNTIME_DIR" }, extraDirs);
            if (!libraryLoaded) return false;
#define CHATAIGNE_OMT_LOAD(name) name = reinterpret_cast<decltype(name)>(library.getFunction("omt_" #name)); if (!name) return false;
            CHATAIGNE_OMT_LOAD(send_create)
            CHATAIGNE_OMT_LOAD(send_destroy)
            CHATAIGNE_OMT_LOAD(send_setsenderinformation)
            CHATAIGNE_OMT_LOAD(send)
            CHATAIGNE_OMT_LOAD(discovery_getaddresses)
            CHATAIGNE_OMT_LOAD(receive_create)
            CHATAIGNE_OMT_LOAD(receive)
            CHATAIGNE_OMT_LOAD(receive_destroy)
#undef CHATAIGNE_OMT_LOAD
            ready = true;
            return true;
        }

        static OMT& get()
        {
            // NativeAOT shared libraries cannot safely be unloaded with dlclose.
            static auto* runtime = new OMT();
            return *runtime;
        }
    };
}
