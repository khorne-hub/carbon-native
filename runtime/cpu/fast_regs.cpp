// SpeedBreaker runtime. GPL-3.0-or-later (see COPYING).
//
// Fast registers (recomp/CMakeLists.txt, scripts/fast_regs.py): the hot
// recompiled functions rewritten at build time with the guest registers as
// C++ locals. This is the switch they check on entry, and the log:
//
// NFSMW_FAST_REGS: 1 (default) the rewritten functions; 0 the recompiled
//   ones; alt = the two in turns of NFSMW_FAST_REGS_PERIOD seconds (default
//   10), each turn's game frames and CPU per thread in the log ([fastregs]),
//   to compare both in one run. NFSMW_FAST_REGS_LOG=1: that log without the
//   turns.
#include <stdafx.h>
#include <game/frame_time.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>
#if defined(__linux__)
#include <dirent.h>
#endif

// 1: the recompiled functions (read on every rewritten function's entry).
extern "C" unsigned char g_sbFastRegsOff = 0;

#ifdef SB_FAST_REGS
struct SbFastEntry
{
    uint32_t guest;
    PPCFunc* fast;
};
extern "C" const SbFastEntry g_sbFastTable[];
extern "C" const unsigned g_sbFastCount;
#endif

namespace
{
    enum class Mode
    {
        On,
        Off,
        Alt
    };

    Mode ReadMode()
    {
        const char* v = std::getenv("NFSMW_FAST_REGS");
        if (v && strcmp(v, "0") == 0)
            return Mode::Off;
        if (v && strcmp(v, "alt") == 0)
            return Mode::Alt;
        return Mode::On;
    }

    // The process's threads: name and CPU time so far (ns, schedstat).
    std::map<int, std::pair<std::string, uint64_t>> ReadThreads()
    {
        std::map<int, std::pair<std::string, uint64_t>> out;
#if defined(__linux__)
        DIR* dir = opendir("/proc/self/task");
        if (!dir)
            return out;
        while (dirent* e = readdir(dir))
        {
            int tid = atoi(e->d_name);
            if (tid <= 0)
                continue;
            char path[64], name[64] = {};
            snprintf(path, sizeof path, "/proc/self/task/%d/comm", tid);
            if (FILE* f = fopen(path, "r"))
            {
                if (fgets(name, sizeof name, f))
                    name[strcspn(name, "\n")] = 0;
                fclose(f);
            }
            snprintf(path, sizeof path, "/proc/self/task/%d/schedstat", tid);
            unsigned long long ns = 0;
            if (FILE* f = fopen(path, "r"))
            {
                if (fscanf(f, "%llu", &ns) != 1)
                    ns = 0;
                fclose(f);
            }
            out[tid] = { name, ns };
        }
        closedir(dir);
#endif
        return out;
    }

    void LogLinked()
    {
#ifdef SB_FAST_REGS
        std::unordered_map<uint32_t, PPCFunc*> host;
        for (const PPCFuncMapping* m = PPCFuncMappings; m->host; m++)
            host[uint32_t(m->guest)] = m->host;
        unsigned linked = 0, other = 0;
        for (const SbFastEntry* e = g_sbFastTable; e->fast; e++)
        {
            auto it = host.find(e->guest);
            if (it != host.end() && it->second == e->fast)
                linked++;
            else
                other++;
        }
        fprintf(stderr, "[fastregs] %u rewritten functions: %u in use, %u not (a runtime hook or the recompiled one won the link)\n",
            g_sbFastCount, linked, other);
#else
        fprintf(stderr, "[fastregs] not built (SB_FAST_REGS off or no config/carbon/fast_functions.txt)\n");
#endif
    }

    void Loop(Mode mode, double period)
    {
        // After the log is set up.
        std::this_thread::sleep_for(std::chrono::seconds(5));
        LogLinked();
        auto threads = ReadThreads();
        uint64_t frames = game::GetFrameTimeStats().frames;
        auto t0 = std::chrono::steady_clock::now();
        for (;;)
        {
            std::this_thread::sleep_for(std::chrono::duration<double>(period));
            bool off = g_sbFastRegsOff != 0;
            if (mode == Mode::Alt)
                __atomic_store_n(&g_sbFastRegsOff, uint8_t(off ? 0 : 1), __ATOMIC_RELAXED);
            auto t1 = std::chrono::steady_clock::now();
            double secs = std::chrono::duration<double>(t1 - t0).count();
            auto now = ReadThreads();
            uint64_t f = game::GetFrameTimeStats().frames;
            // Busy threads by name (game threads gN-*, nfsmw-*, ...), ms of CPU a second.
            std::map<std::string, double> busy;
            double total = 0;
            for (auto& [tid, v] : now)
            {
                auto it = threads.find(tid);
                uint64_t before = it != threads.end() ? it->second.second : 0;
                double ms = double(v.second - before) / 1e6 / secs;
                total += ms;
                if (ms >= 15)
                    busy[v.first] += ms;
            }
            std::string text;
            for (auto& [name, ms] : busy)
                text += std::format(", {} {:.0f}", name, ms);
            fprintf(stderr, "[fastregs] %s %.1f s: %.1f fps | CPU ms/s: total %.0f%s\n", off ? "recompiled" : "fast", secs,
                double(f - frames) / secs, total, text.c_str());
            threads = std::move(now);
            frames = f;
            t0 = t1;
        }
    }

    const bool s_started = [] {
        Mode mode = ReadMode();
        g_sbFastRegsOff = mode == Mode::Off ? 1 : 0;
        const char* log = std::getenv("NFSMW_FAST_REGS_LOG");
        if (mode == Mode::Alt || (log && log[0] == '1'))
        {
            double period = 10.0;
            if (const char* p = std::getenv("NFSMW_FAST_REGS_PERIOD"))
                period = std::max(1.0, atof(p));
            std::thread(Loop, mode, mode == Mode::Alt ? period : 10.0).detach();
        }
        return true;
    }();
}
