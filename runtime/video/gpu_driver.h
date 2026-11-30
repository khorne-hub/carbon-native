// SPDX-License-Identifier: GPL-3.0-or-later
// nfsc-android: the GPU driver (Settings > Graphics > GPU driver), as the MH ports have it: the system's Vulkan
// driver, as always, unless the player chose one of their own (Turnip for an Adreno, PanVK for a Mali, any GPU), at
// their own risk, from the next start.
//
//   - A driver comes as a .zip with meta.json and its library (the format of the emulators' driver packages). The app
//     (DriverImport.java, through Settings > Graphics > Import a driver) unpacks it into files/gpu_drivers/<folder>/
//     with driver.txt (its name and version, its library, what meta.json says of it).
//   - The choice is Prefs::gpuDriver (nfsc-port.ini's gpu_driver=, saved with SAVE like the rest); NFSC_GPU_DRIVER=
//     <folder>|system (env.txt, tests) decides for one start and leaves the saved choice alone.
//   - Open, before the first Vulkan call: libadrenotools (the APK's libadrenotools.so with its hooks
//     libhook_impl.so and libmain_hook.so, android/thirdparty/libadrenotools) opens a private copy of the system's
//     libvulkan.so whose loading of the GPU's driver opens the player's library instead (only its
//     ADRENOTOOLS_DRIVER_CUSTOM hook, the same on any GPU), and the runtime's Vulkan calls go through that copy
//     (vk_dispatch.h). The system's otherwise: nothing changes from before.
//   - A driver that doesn't work must not leave the game unable to start. Before it is opened, files/gpu_drivers/
//     trial and running name it; trial goes once the game has drawn kFramesToTrust frames with it. Found at the next
//     start with it still chosen (that start never drew so far: a crash, a hang), or a start in safe mode
//     (NFSC_SAFE_MODE: the last start ended within its first minute) after one with it, the driver is given up: the
//     choice goes back to the system's, failed names it and why (the menu says so once), and the system's runs. A
//     library that can't be opened, an instance or a device it can't make, or a device made without any library of
//     its folder loaded (the system's in its place, silently) give it up at once; the first three restart the app
//     on the system's.
// files/gpu_drivers/: <folder>/{driver.txt, <library>.so...}, trial, running, failed.
#pragma once
#ifdef __ANDROID__
#include <SDL3/SDL_video.h>
#include <vulkan/vulkan.h>

#include <string>
#include <vector>

namespace video::driver
{
    // The presenter, before its first Vulkan call: the driver for this start.
    void Open();
    // The player's driver runs this start (its loader is the one in use).
    bool PlayersRunning();
    // The window's surface on the loader in use (SDL's own is the system's).
    bool CreateSurface(SDL_Window* window, VkInstance instance, VkSurfaceKHR* surface);
    // The device is made: the driver in use, in the log (and the bug reports' system lines); a player's driver that
    // didn't load is given up.
    void DeviceMade(VkPhysicalDevice physical, uint32_t apiVersion);
    // The player's driver couldn't make the instance, find a device or make it (`what`): given up, and the app
    // started again on the system's. False when the system's runs (nothing done).
    bool Failed(const char* what);
    // port::Update, each frame drawn.
    void Frame();

    struct Installed
    {
        std::string folder;   // under files/gpu_drivers
        std::string name;     // as its meta.json names it, with its version
        std::string library;  // its library in the folder
        std::string about;    // meta.json's description and author, if any
    };
    // The installed drivers, read again.
    std::vector<Installed> List();

    struct Status
    {
        bool made = false;           // the device is made (gpu and driver known)
        bool loader = false;         // the app carries libadrenotools.so (a driver of one's own can run)
        std::string gpu;             // the device's name
        std::string driver;          // the driver that runs, as it calls itself (name, info, Vulkan version)
        std::string running;         // the player's driver that runs: its name; empty: the system's
        std::string runningFolder;   //   its folder
        std::string failed, failedWhy;  // a player's driver given up (at this start or one before), and why
    };
    Status GetStatus();
    // The menu showed the failure: not again.
    void FailureSeen();
    // Deletes an installed driver's folder.
    bool Remove(const std::string& folder);
}
#endif
