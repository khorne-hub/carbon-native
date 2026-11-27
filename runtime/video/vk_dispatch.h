// SPDX-License-Identifier: GPL-3.0-or-later
// nfsc-android: the runtime's Vulkan calls through a loader chosen at the start. The runtime calls Vulkan's functions
// directly (vkCreateInstance, vkCmdDraw...), as libvulkan.so exports them. On Android each of those (the list of
// vk_exports_android.inc) is a trampoline of our own instead, hidden in libspeedbreaker.so, that jumps through a table:
// the system's libvulkan.so from the library's load, as before (the same functions, one branch like the linker's
// PLT), or another copy of libvulkan.so for this start, the one libadrenotools opens to load a driver of the player's
// own (gpu_driver.h). Every Vulkan call then goes to the same loader, and so to the same driver.
#pragma once
#ifdef __ANDROID__

namespace video::vkd
{
    // The table from `lib` (a dlopen handle of a libvulkan.so): before any Vulkan object exists. A function `lib`
    // lacks keeps the system's. False when `lib` has no vkGetInstanceProcAddr (the table is left as it was).
    bool Use(void* lib);
    // Back to the system's libvulkan.so (the table as at the library's load).
    void UseSystem();
}
#endif
