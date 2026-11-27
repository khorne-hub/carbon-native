// SPDX-License-Identifier: GPL-3.0-or-later
// nfsc-android: the runtime's Vulkan calls through the loader in use (vk_dispatch.h).
#ifdef __ANDROID__
#include "vk_dispatch.h"

#include <dlfcn.h>

#include <cstdio>

#if defined(__aarch64__)
// The table: one pointer per function, filled from the system's libvulkan.so when the library loads.
extern "C"
{
#define SB_VK(name) __attribute__((visibility("hidden"))) void* sb_vkp_##name = nullptr;
#include "vk_exports_android.inc"
#undef SB_VK
}

// The trampolines: each takes the name Vulkan's headers declare, hidden (the runtime's calls bind to it when the
// library is linked; nothing outside sees it), and jumps through its pointer with the caller's registers, stack and
// return address untouched, as the linker's PLT stub would (x16, a BTI landing pad for that branch's target).
#define SB_VK(name)                                                                                                    \
    asm(".pushsection .text." #name ",\"ax\",%progbits\n"                                                              \
        ".balign 16\n"                                                                                                 \
        ".globl " #name "\n"                                                                                           \
        ".hidden " #name "\n"                                                                                          \
        ".type " #name ", %function\n" #name ":\n"                                                                     \
        "    hint #34\n"                                                                                               \
        "    adrp x16, sb_vkp_" #name "\n"                                                                             \
        "    ldr x16, [x16, :lo12:sb_vkp_" #name "]\n"                                                                 \
        "    br x16\n"                                                                                                 \
        ".size " #name ", . - " #name "\n"                                                                             \
        ".popsection\n");
#include "vk_exports_android.inc"
#undef SB_VK

namespace
{
    struct Entry
    {
        const char* name;
        void** slot;
    };
    const Entry kEntries[] = {
#define SB_VK(name) { #name, &sb_vkp_##name },
#include "vk_exports_android.inc"
#undef SB_VK
    };

    void* s_system = nullptr;

    void* SystemLib()
    {
        if (!s_system)
            s_system = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
        return s_system;
    }

    // At the library's load, before anything of the runtime runs: the system's, as the linker would have bound them.
    __attribute__((constructor(101))) void FillFromSystem()
    {
        void* lib = SystemLib();
        int missing = 0;
        for (const Entry& e : kEntries)
            if (!(*e.slot = lib ? dlsym(lib, e.name) : nullptr))
                missing++;
        if (!lib || missing)
            fprintf(stderr, "[vulkan] the system's libvulkan.so: %s, %d of %zu functions missing\n", lib ? "open" : dlerror(),
                missing, sizeof(kEntries) / sizeof(kEntries[0]));
    }
}

namespace video::vkd
{
    bool Use(void* lib)
    {
        if (!lib || !dlsym(lib, "vkGetInstanceProcAddr"))
            return false;
        void* system = SystemLib();
        int own = 0;
        for (const Entry& e : kEntries)
        {
            void* p = dlsym(lib, e.name);
            own += p != nullptr;
            *e.slot = p ? p : system ? dlsym(system, e.name) : nullptr;
        }
        fprintf(stderr, "[vulkan] calls through another libvulkan.so: %d of %zu functions its own\n", own,
            sizeof(kEntries) / sizeof(kEntries[0]));
        return true;
    }

    void UseSystem() { FillFromSystem(); }
}
#else
namespace video::vkd
{
    bool Use(void*) { return false; }
    void UseSystem() {}
}
#endif
#endif
