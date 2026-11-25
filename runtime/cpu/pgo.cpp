// SpeedBreaker runtime. GPL-3.0-or-later (see COPYING).
//
// Profile-guided optimization (SB_PGO=generate, CMakeLists.txt): the
// instrumented build's profile. LLVM's profile runtime writes it at exit,
// which an Android app never reaches (it's killed), so a thread writes it
// every NFSMW_PGO_EVERY seconds (default 15) to NFSMW_PGO_FILE (default
// $XDG_DATA_HOME/../pgo.profraw, the app's files/ on Android), through a .tmp
// renamed over it: a run killed at any moment leaves the last whole one.
// scripts/pgo/pgo.sh merges them (llvm-profdata) into the profile a build uses.
// NFSMW_PGO_SKIP=<s>: the counters zeroed once after s seconds (the start-up
// left out). Any other build: nothing.
#include <stdafx.h>

#ifdef SB_PGO_GENERATE
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <sys/stat.h>

extern "C" int __llvm_profile_write_file(void);
extern "C" void __llvm_profile_set_filename(const char*);
extern "C" void __llvm_profile_reset_counters(void);

namespace
{
    std::string ProfilePath()
    {
        if (const char* f = std::getenv("NFSMW_PGO_FILE"); f && f[0])
            return f;
        if (const char* d = std::getenv("XDG_DATA_HOME"); d && d[0])
            return std::string(d) + "/../pgo.profraw";
        return "pgo.profraw";
    }

    void Loop()
    {
        double every = 15.0, skip = 0.0;
        if (const char* e = std::getenv("NFSMW_PGO_EVERY"))
            every = std::max(2.0, atof(e));
        if (const char* s = std::getenv("NFSMW_PGO_SKIP"))
            skip = std::max(0.0, atof(s));
        const std::string path = ProfilePath(), tmp = path + ".tmp";
        auto t0 = std::chrono::steady_clock::now();
        bool skipped = skip <= 0.0;
        for (unsigned n = 1;;)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            if (!skipped && secs >= skip)
            {
                __llvm_profile_reset_counters();
                skipped = true;
                fprintf(stderr, "[pgo] counters zeroed at %.0f s\n", secs);
                t0 = std::chrono::steady_clock::now();
                continue;
            }
            if (!skipped || secs < every)
                continue;
            t0 = std::chrono::steady_clock::now();
            __llvm_profile_set_filename(tmp.c_str());
            int err = __llvm_profile_write_file();
            struct stat st = {};
            if (err == 0 && stat(tmp.c_str(), &st) == 0 && rename(tmp.c_str(), path.c_str()) == 0)
                fprintf(stderr, "[pgo] profile %u written: %s (%lld bytes, %.2f s)\n", n, path.c_str(), (long long)st.st_size,
                    std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
            else
                fprintf(stderr, "[pgo] profile %u NOT written (%d): %s\n", n, err, tmp.c_str());
            n++;
        }
    }

    const bool s_started = [] {
        std::thread(Loop).detach();
        return true;
    }();
}
#endif
