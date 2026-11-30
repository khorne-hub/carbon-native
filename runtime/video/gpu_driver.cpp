// SPDX-License-Identifier: GPL-3.0-or-later
// nfsc-android: the GPU driver, the system's or the player's own (gpu_driver.h).
#ifdef __ANDROID__
#ifndef VK_USE_PLATFORM_ANDROID_KHR
#define VK_USE_PLATFORM_ANDROID_KHR  // (vkCreateAndroidSurfaceKHR, for the surface on the player's loader)
#endif
#include <vulkan/vulkan.h>

#include "gpu_driver.h"
#include "vk_dispatch.h"

#include <port/port_settings.h>
#include <report/report.h>

#include <SDL3/SDL.h>
#include <SDL3/SDL_system.h>
#include <SDL3/SDL_vulkan.h>
#include <dlfcn.h>
#include <jni.h>
#include <link.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>

namespace video::driver
{
    namespace
    {
        namespace fs = std::filesystem;

        // Frames drawn with the player's driver before it is trusted (trial goes): the logos' first seconds.
        constexpr uint64_t kFramesToTrust = 300;
        constexpr int kAdrenotoolsDriverCustom = 1 << 0;  // (adrenotools/priv.h ADRENOTOOLS_DRIVER_CUSTOM)
        using OpenLibvulkan = void* (*)(int, int, const char*, const char*, const char*, const char*, const char*, void**);

        std::mutex s_mutex;  // (s_status: the menu reads it)
        Status s_status;
        std::string s_root;   // files/gpu_drivers
        std::string s_hooks;  // the APK's native library folder (libadrenotools.so and its hooks)
        std::string s_folder, s_library, s_name;  // the player's driver this start tries
        // s_own: the runtime's Vulkan calls go through libadrenotools' copy of libvulkan.so (from Open on, whatever
        // happens: its objects are its own); s_players: the player's driver runs there.
        bool s_opened = false, s_own = false, s_players = false, s_env = false, s_trusted = false;
        uint64_t s_frames = 0;

        std::string Path(const std::string& name) { return s_root + "/" + name; }

        bool Exists(const std::string& path)
        {
            struct stat st{};
            return stat(path.c_str(), &st) == 0;
        }

        std::vector<std::string> Lines(const std::string& path)
        {
            std::vector<std::string> out;
            std::ifstream in(path);
            std::string line;
            while (std::getline(in, line))
            {
                while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
                    line.pop_back();
                out.push_back(line);
            }
            return out;
        }

        std::string FirstLine(const std::string& path)
        {
            const std::vector<std::string> l = Lines(path);
            return l.empty() ? std::string() : l[0];
        }

        bool WriteText(const std::string& path, const std::string& text)
        {
            {
                std::ofstream out(path + ".tmp", std::ios::binary | std::ios::trunc);
                if (!(out << text))
                    return false;
            }
            return std::rename((path + ".tmp").c_str(), path.c_str()) == 0;
        }

        // The saved choice in nfsc-port.ini (gpu_driver=), read before the port's options load (the device is made
        // before port::Init).
        fs::path Ini() { return port::DataDir() / "nfsc-port.ini"; }

        std::string SavedChoice()
        {
            for (const std::string& line : Lines(Ini().string()))
                if (line.rfind("gpu_driver=", 0) == 0)
                    return line.substr(11);
            return {};
        }

        // The choice back to the system's: in the options (their file's gpu_driver= line, nothing else of it touched),
        // unless NFSC_GPU_DRIVER chose for this start.
        void ForgetChoice()
        {
            port::P().gpuDriver.clear();
            if (s_env)
                return;
            std::ifstream in(Ini(), std::ios::binary);
            if (!in)
                return;
            std::stringstream all;
            all << in.rdbuf();
            in.close();
            std::string text = all.str(), out;
            bool changed = false;
            for (size_t at = 0; at < text.size();)
            {
                size_t end = text.find('\n', at);
                end = end == std::string::npos ? text.size() : end + 1;
                std::string line = text.substr(at, end - at);
                if (line.rfind("gpu_driver=", 0) == 0)
                {
                    const bool cr = line.find('\r') != std::string::npos;
                    line = std::string("gpu_driver=") + (cr ? "\r" : "") + (line.back() == '\n' ? "\n" : "");
                    changed = true;
                }
                out += line;
                at = end;
            }
            if (changed && !WriteText(Ini().string(), out))
                fprintf(stderr, "[gpu driver] could not write the choice back to the system's in %s\n", Ini().string().c_str());
        }

        // The player's driver isn't used: the system's runs, the choice goes back to it, and the menu will say why
        // (once).
        void GiveUp(const std::string& why)
        {
            fprintf(stderr, "[gpu driver] %s did not work (%s): the system's driver instead\n", s_name.c_str(), why.c_str());
            WriteText(Path("failed"), s_name + "\n" + why + "\n");
            unlink(Path("trial").c_str());
            unlink(Path("running").c_str());
            ForgetChoice();
            s_players = false;
            std::lock_guard lock(s_mutex);
            s_status.failed = s_name;
            s_status.failedWhy = why;
            s_status.running.clear();
            s_status.runningFolder.clear();
        }

        // The APK's native library folder: libSDL3.so's (extracted there: extractNativeLibs). libspeedbreaker.so
        // itself is in the app's files.
        std::string HookDir()
        {
            Dl_info sdl{};
            if (!dladdr(reinterpret_cast<void*>(&SDL_Init), &sdl) || !sdl.dli_fname)
                return {};
            const std::string path = sdl.dli_fname;
            return path.substr(0, path.rfind('/') + 1);
        }

        // Is a library of the driver's folder loaded? (By the folder's own part of the path: the linker keeps the
        // real one, /data/data/..., where the app was given /data/user/0/...)
        int FoundInFolder(struct dl_phdr_info* info, size_t, void* data)
        {
            return info->dlpi_name && std::strstr(info->dlpi_name, static_cast<const char*>(data)) != nullptr;
        }

        // NfscActivity.restartGame: the app again (not a start that went wrong: no safe mode).
        void RestartApp()
        {
            JNIEnv* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
            jobject activity = static_cast<jobject>(SDL_GetAndroidActivity());
            if (!env || !activity)
                return;
            jclass cls = env->GetObjectClass(activity);
            if (jmethodID m = env->GetMethodID(cls, "restartGame", "()V"))
                env->CallVoidMethod(activity, m);
            else
                fprintf(stderr, "[gpu driver] the app can't restart itself (an older app): the next start uses the system's\n");
            if (env->ExceptionCheck())
                env->ExceptionClear();
            env->DeleteLocalRef(cls);
            env->DeleteLocalRef(activity);
        }

        std::string VulkanVersion(uint32_t v)
        {
            char s[32];
            snprintf(s, sizeof(s), "Vulkan %u.%u.%u", VK_API_VERSION_MAJOR(v), VK_API_VERSION_MINOR(v), VK_API_VERSION_PATCH(v));
            return s;
        }
    }

    void Open()
    {
        if (s_opened)
            return;
        s_opened = true;
        const char* home = SDL_GetAndroidInternalStoragePath();
        s_root = std::string(home ? home : ".") + "/gpu_drivers";
        mkdir(s_root.c_str(), 0700);
        s_hooks = HookDir();
        const bool loader = !s_hooks.empty() && Exists(s_hooks + "libadrenotools.so");
        {
            std::lock_guard lock(s_mutex);
            s_status.loader = loader;
            const std::vector<std::string> failed = Lines(Path("failed"));
            if (!failed.empty() && !failed[0].empty())
            {
                s_status.failed = failed[0];
                s_status.failedWhy = failed.size() > 1 ? failed[1] : "";
            }
        }
        std::string folder;
        if (const char* e = std::getenv("NFSC_GPU_DRIVER"))
        {
            s_env = true;
            folder = std::strcmp(e, "system") == 0 ? "" : e;
            fprintf(stderr, "[gpu driver] NFSC_GPU_DRIVER: %s for this start (the saved choice, \"%s\", kept)\n",
                folder.empty() ? "the system's" : folder.c_str(), SavedChoice().c_str());
        }
        else
            folder = SavedChoice();
        if (folder.empty() || folder.find('/') != std::string::npos || folder[0] == '.')
        {
            unlink(Path("trial").c_str());
            unlink(Path("running").c_str());
            fprintf(stderr, "[gpu driver] the system's%s\n", loader ? "" : " (this app has no libadrenotools.so: no driver of one's own)");
            return;
        }
        if (!fs::is_directory(Path(folder)))
        {
            // (Removed since it was chosen: quietly the system's again.)
            fprintf(stderr, "[gpu driver] %s, chosen, is no longer installed: the system's\n", folder.c_str());
            s_name = folder;
            ForgetChoice();
            return;
        }
        const std::vector<std::string> info = Lines(Path(folder + "/driver.txt"));
        s_name = !info.empty() && !info[0].empty() ? info[0] : folder;
        s_folder = folder;
        s_library = info.size() > 1 ? info[1] : "";
        const std::string trial = FirstLine(Path("trial")), running = FirstLine(Path("running"));
        if (s_library.empty() || s_library.find('/') != std::string::npos || !Exists(Path(folder + "/" + s_library)))
            return GiveUp("its library " + s_library + " is not in its folder");
        if (trial == folder)
            return GiveUp("the last start with it ended before it had drawn " + std::to_string(kFramesToTrust) + " frames");
        if (port::SafeMode() && running == folder)
            return GiveUp("the last start with it ended within its first minute (safe mode)");
        if (!loader)
            return GiveUp("this version of the app has no libadrenotools.so");
        void* tools = dlopen((s_hooks + "libadrenotools.so").c_str(), RTLD_NOW | RTLD_LOCAL);
        auto open = tools ? reinterpret_cast<OpenLibvulkan>(dlsym(tools, "adrenotools_open_libvulkan")) : nullptr;
        if (!open)
        {
            const char* error = dlerror();
            return GiveUp(std::string("libadrenotools.so could not be opened: ") + (error ? error : "no reason given"));
        }
        WriteText(Path("trial"), folder + "\n");  // (goes once it has drawn: Frame)
        WriteText(Path("running"), folder + "\n");
        const std::string dir = Path(folder) + "/";
        void* lib = open(RTLD_NOW, kAdrenotoolsDriverCustom, nullptr, s_hooks.c_str(), dir.c_str(), s_library.c_str(), nullptr, nullptr);
        if (!lib)
        {
            const char* error = dlerror();
            return GiveUp(std::string("libadrenotools could not open it: ") + (error ? error : "no reason given"));
        }
        if (!vkd::Use(lib))
            return GiveUp("its libvulkan.so has no vkGetInstanceProcAddr");
        s_own = s_players = true;
        {
            std::lock_guard lock(s_mutex);
            s_status.running = s_name;
            s_status.runningFolder = folder;
        }
        fprintf(stderr, "[gpu driver] the player's: %s (%s in files/gpu_drivers/%s), through libadrenotools; at the player's own risk\n",
            s_name.c_str(), s_library.c_str(), folder.c_str());
    }

    bool PlayersRunning() { return s_players; }

    bool CreateSurface(SDL_Window* window, VkInstance instance, VkSurfaceKHR* surface)
    {
        if (!s_own)
            return SDL_Vulkan_CreateSurface(window, instance, nullptr, surface);
        auto* native = static_cast<ANativeWindow*>(
            SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_ANDROID_WINDOW_POINTER, nullptr));
        if (!native)
            return SDL_SetError("no Android window");
        VkAndroidSurfaceCreateInfoKHR ci{ VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR };
        ci.window = native;
        const VkResult r = vkCreateAndroidSurfaceKHR(instance, &ci, nullptr, surface);
        return r == VK_SUCCESS ? true : SDL_SetError("vkCreateAndroidSurfaceKHR: %d", int(r));
    }

    void DeviceMade(VkPhysicalDevice physical, uint32_t apiVersion)
    {
        VkPhysicalDeviceProperties props;
        vkGetPhysicalDeviceProperties(physical, &props);
        std::string driver;
        if (apiVersion >= VK_API_VERSION_1_2)
        {
            VkPhysicalDeviceDriverProperties dp{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES };
            VkPhysicalDeviceProperties2 p2{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 };
            p2.pNext = &dp;
            vkGetPhysicalDeviceProperties2(physical, &p2);
            driver = dp.driverName;
            if (dp.driverInfo[0])
                driver += std::string(driver.empty() ? "" : ", ") + dp.driverInfo;
        }
        if (driver.empty())
        {
            char v[32];
            snprintf(v, sizeof(v), "driver version %08X", props.driverVersion);
            driver = v;
        }
        driver += ", " + VulkanVersion(props.apiVersion);
        if (s_players)
        {
            // A library that couldn't be opened, or one named as the system's (Android's own interface has that one
            // loaded already), leaves the system's driver in its place without an error (the MHGU port saw it).
            std::string mark = "/gpu_drivers/" + s_folder + "/";
            if (!dl_iterate_phdr(FoundInFolder, mark.data()))
                GiveUp("no library of its folder is loaded: the system's driver opened in its place");
        }
        fprintf(stderr, "[gpu driver] in use: %s: %s (%s)\n",
            s_players ? ("the player's, " + s_name + " (" + s_library + ")").c_str() : "the system's", driver.c_str(), props.deviceName);
        report::SetSystemItem("GPU driver", s_players ? "the player's: " + s_name + " (" + s_library + ")" : std::string("the system's"));
        std::lock_guard lock(s_mutex);
        s_status.made = true;
        s_status.gpu = props.deviceName;
        s_status.driver = driver;
    }

    bool Failed(const char* what)
    {
        if (!s_players)
            return false;
        GiveUp(std::string(what) + " failed with it");
        if (s_env)
        {
            // (NFSC_GPU_DRIVER would choose it again at the restart, and again: no restart, the next start is the tester's)
            fprintf(stderr, "[gpu driver] NFSC_GPU_DRIVER chose it: no restart\n");
            return true;
        }
        fprintf(stderr, "[gpu driver] the app starts again with the system's driver\n");
        RestartApp();
        return true;
    }

    void Frame()
    {
        if (!s_players || s_trusted || ++s_frames < kFramesToTrust)
            return;
        s_trusted = true;
        unlink(Path("trial").c_str());
        fprintf(stderr, "[gpu driver] %s works: %llu frames drawn with it\n", s_name.c_str(), static_cast<unsigned long long>(s_frames));
    }

    std::vector<Installed> List()
    {
        std::vector<Installed> list;
        if (s_root.empty())
            return list;
        std::error_code ec;
        for (const fs::directory_entry& e : fs::directory_iterator(s_root, ec))
        {
            const std::string folder = e.path().filename().string();
            if (!e.is_directory(ec) || folder.empty() || folder[0] == '.')  // (.new: an import under way)
                continue;
            const std::vector<std::string> info = Lines(Path(folder + "/driver.txt"));
            if (info.size() < 2 || info[1].empty() || !Exists(Path(folder + "/" + info[1])))
                continue;
            list.push_back({ folder, info[0].empty() ? folder : info[0], info[1], info.size() > 2 ? info[2] : "" });
        }
        std::sort(list.begin(), list.end(), [](const Installed& a, const Installed& b) { return a.name < b.name; });
        return list;
    }

    Status GetStatus()
    {
        std::lock_guard lock(s_mutex);
        return s_status;
    }

    void FailureSeen()
    {
        if (!s_root.empty())
            unlink(Path("failed").c_str());
    }

    bool Remove(const std::string& folder)
    {
        if (s_root.empty() || folder.empty() || folder.find('/') != std::string::npos || folder[0] == '.')
            return false;
        std::error_code ec;
        fs::remove_all(Path(folder), ec);
        fprintf(stderr, "[gpu driver] %s removed%s%s\n", folder.c_str(), ec ? ": " : "", ec ? ec.message().c_str() : "");
        return !ec;
    }
}
#endif
