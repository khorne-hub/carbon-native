// SpeedBreaker runtime. GPL-3.0-or-later (see COPYING).
#include <stdafx.h>
#include "host_cpu.h"

#ifdef __linux__
#include <sched.h>
#include <sys/prctl.h>
#endif
#ifdef __ANDROID__
#include <dirent.h>
#include <thread>
#include <unordered_map>
#endif

namespace hostcpu
{
#ifdef __linux__
    namespace
    {
        // Set by ReserveFastCore before any other thread exists, read-only after.
        bool s_reserving = false;
        cpu_set_t s_reserved, s_shared;

        uint64_t ReadCpuValue(int cpu, const char* file)
        {
            char path[96];
            snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/%s", cpu, file);
            FILE* f = fopen(path, "r");
            if (!f)
                return 0;
            unsigned long long value = 0;
            if (fscanf(f, "%llu", &value) != 1)
                value = 0;
            fclose(f);
            return value;
        }

        std::string CpuList(const cpu_set_t& set)
        {
            std::string list;
            for (int cpu = 0; cpu < CPU_SETSIZE; cpu++)
                if (CPU_ISSET(cpu, &set))
                    list += (list.empty() ? "" : ",") + std::to_string(cpu);
            return list;
        }
    }
#endif

#ifdef __ANDROID__
    namespace
    {
        // Android phones with big and little cores (cpu_capacity): the busiest of our heavy threads (the command
        // processor, the game's main thread and its guest threads g<N>-...) on the big cores, our other ones on the
        // little ones, chosen again every 2 s from their CPU time (/proc/self/task). The scheduler left them on
        // little cores at ~50 % load each: on the Moto g06 (two Cortex-A75, six A55) the command processor, the
        // game's render thread (g2) and its main thread all ran on A55s. Threads that aren't ours (the driver's,
        // ART's) are left as they are. NFSMW_BIG_CORES=0: off (then the reservation below, as before).
        cpu_set_t s_bigSet, s_littleSet;
        int s_bigCount = 0;

        bool OursHeavyCandidate(const std::string& name)
        {
            if (name == "nfsmw-main" || name == "nfsmw-cp")
                return true;
            // Guest threads: "g<N>-<entry>".
            return name.size() > 2 && name[0] == 'g' && name[1] >= '0' && name[1] <= '9' && name.find('-') != std::string::npos;
        }

        bool Ours(const std::string& name)
        {
            return OursHeavyCandidate(name) || name.rfind("nfsmw-", 0) == 0 || name == "SDLThread" || name == "SDLAudioP1";
        }

        void BalanceLoop()
        {
            pthread_setname_np(pthread_self(), "nfsmw-cores");
            std::unordered_map<int, uint64_t> last;
            std::unordered_map<int, int> placed;  // tid -> 1 big, 0 little
            int logged = 0;
            for (;;)
            {
                std::this_thread::sleep_for(std::chrono::seconds(2));
                struct Seen { int tid; uint64_t delta; std::string name; };
                std::vector<Seen> seen;
                if (DIR* d = opendir("/proc/self/task"))
                {
                    while (dirent* e = readdir(d))
                    {
                        if (e->d_name[0] < '0' || e->d_name[0] > '9')
                            continue;
                        const int tid = atoi(e->d_name);
                        char path[64], buf[512];
                        snprintf(path, sizeof(path), "/proc/self/task/%d/stat", tid);
                        FILE* f = fopen(path, "r");
                        if (!f)
                            continue;
                        size_t n = fread(buf, 1, sizeof(buf) - 1, f);
                        fclose(f);
                        buf[n] = 0;
                        char* open = strchr(buf, '(');
                        char* close = strrchr(buf, ')');
                        if (!open || !close || close < open)
                            continue;
                        std::string name(open + 1, close);
                        // After ") ": state, then fields 4.. ; utime and stime are fields 14 and 15.
                        unsigned long long utime = 0, stime = 0;
                        if (sscanf(close + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %llu %llu", &utime, &stime) != 2)
                            continue;
                        const uint64_t ticks = utime + stime;
                        auto it = last.find(tid);
                        const uint64_t delta = it == last.end() ? 0 : ticks - it->second;
                        last[tid] = ticks;
                        if (Ours(name))
                            seen.push_back({ tid, delta, name });
                    }
                    closedir(d);
                }
                std::sort(seen.begin(), seen.end(), [](const Seen& a, const Seen& b) { return a.delta > b.delta; });
                // As many as there are big cores, and one more (the three of a two-big-core phone add up to ~1.7
                // cores of work at 30 fps), each busy at least 15 % of a core (30 of 200 ticks).
                // NFSMW_BIG_THREADS=<name>,...: exactly those on the big cores (a guest thread by its "g<N>"
                // prefix: g2 is g2-<entry>), every other one of ours on the little ones (to compare placements).
                static const std::vector<std::string> fixed = [] {
                    std::vector<std::string> names;
                    if (const char* v = std::getenv("NFSMW_BIG_THREADS"))
                        for (const char* p = v; *p;)
                        {
                            const char* e = strchr(p, ',');
                            names.emplace_back(p, e ? size_t(e - p) : strlen(p));
                            p = e ? e + 1 : p + strlen(p);
                        }
                    return names;
                }();
                auto fixedBig = [&](const std::string& name) {
                    for (const std::string& f : fixed)
                        if (name == f || (name.size() > f.size() && name.compare(0, f.size(), f) == 0 && name[f.size()] == '-'))
                            return true;
                    return false;
                };
                int heavy = 0;
                std::string text;
                for (const Seen& s : seen)
                {
                    const bool big = !fixed.empty() ? fixedBig(s.name)
                                                    : OursHeavyCandidate(s.name) && heavy < s_bigCount + 1 && s.delta >= 30;
                    if (big)
                        heavy++;
                    const int want = big ? 1 : 0;
                    auto p = placed.find(s.tid);
                    if (p != placed.end() && p->second == want)
                        continue;
                    if (sched_setaffinity(s.tid, sizeof(cpu_set_t), big ? &s_bigSet : &s_littleSet) == 0)
                    {
                        placed[s.tid] = want;
                        if (big)
                            text += std::format(" {} ({}%)", s.name, s.delta / 2);
                    }
                }
                if (!text.empty() && logged < 20)
                {
                    logged++;
                    fprintf(stderr, "[cpu] big cores now for:%s\n", text.c_str());
                }
            }
        }

        // Starts the balancer when the CPU has little cores; false: it doesn't.
        bool StartBigCoreBalancer(const cpu_set_t& allowed)
        {
            const char* v = std::getenv("NFSMW_BIG_CORES");
            if (v && v[0] == '0')
                return false;
            uint64_t most = 0;
            for (int cpu = 0; cpu < CPU_SETSIZE; cpu++)
                if (CPU_ISSET(cpu, &allowed))
                    most = std::max(most, ReadCpuValue(cpu, "cpu_capacity"));
            if (most == 0)
                return false;
            CPU_ZERO(&s_bigSet);
            CPU_ZERO(&s_littleSet);
            int little = 0;
            for (int cpu = 0; cpu < CPU_SETSIZE; cpu++)
                if (CPU_ISSET(cpu, &allowed))
                {
                    if (ReadCpuValue(cpu, "cpu_capacity") * 10 >= most * 7)
                    {
                        CPU_SET(cpu, &s_bigSet);
                        s_bigCount++;
                    }
                    else
                    {
                        CPU_SET(cpu, &s_littleSet);
                        little++;
                    }
                }
            if (little == 0 || s_bigCount == 0 || s_bigCount > 4)
                return false;
            fprintf(stderr, "[cpu] big cores %s, little ones %s: our busiest threads on the big ones (every 2 s)\n",
                CpuList(s_bigSet).c_str(), CpuList(s_littleSet).c_str());
            std::thread(BalanceLoop).detach();
            return true;
        }
    }
#endif

    void ReserveFastCore()
    {
#ifdef __linux__
        // NFSMW_CP_OWN_CORE=0: never; =fast: only on CPUs with fast and slow
        // cores (the rule until 2026-09-29, when alike cores got one too).
        const char* mode = std::getenv("NFSMW_CP_OWN_CORE");
        if (mode && mode[0] == '0')
            return;
#ifdef __ANDROID__
        {
            cpu_set_t all;
            if (sched_getaffinity(0, sizeof(all), &all) == 0 && StartBigCoreBalancer(all))
                return;  // (no core of its own: the balancer places the command processor too)
        }
#endif
        bool fastOnly = mode && strcmp(mode, "fast") == 0;
        cpu_set_t allowed;
        if (sched_getaffinity(0, sizeof(allowed), &allowed) != 0)
            return;
        // Each CPU's top speed: cpuinfo_max_freq (Intel's hybrid cores), or
        // where that is the same on every core, as amd-pstate reports it, the
        // CPPC highest performance (196 on two of the Steam Machine's cores,
        // 144 on the other four; 255 on each of the Deck's). A file that reads
        // 0 everywhere isn't there: the other one tells.
        struct Cpu { int cpu; uint64_t speed, core, capacity; };
        std::vector<Cpu> cpus, read;
        for (const char* file : { "cpufreq/cpuinfo_max_freq", "acpi_cppc/highest_perf" })
        {
            read.clear();
            for (int cpu = 0; cpu < CPU_SETSIZE; cpu++)
                if (CPU_ISSET(cpu, &allowed))
#ifdef __ANDROID__
                    // Android phones have no SMT, and their core_id counts within a cluster (the Moto g06's cpu 1, a
                    // Cortex-A55, and cpu 7, an A75, are both core 1 of package 0): each CPU is a core of its own, or
                    // the command processor got a little core with its big one ("cpus 1,7") and ran there.
                    read.push_back({ cpu, ReadCpuValue(cpu, file), uint64_t(cpu), ReadCpuValue(cpu, "cpu_capacity") });
#else
                    read.push_back({ cpu, ReadCpuValue(cpu, file),
                        ReadCpuValue(cpu, "topology/physical_package_id") << 32 | ReadCpuValue(cpu, "topology/core_id"),
                        ReadCpuValue(cpu, "cpu_capacity") });
#endif
            if (std::all_of(read.begin(), read.end(), [](const Cpu& c) { return c.speed == 0; }))
                continue;
            cpus = read;
            if (std::any_of(cpus.begin(), cpus.end(), [&](const Cpu& c) { return c.speed != cpus[0].speed; }))
                break;
        }
        if (cpus.empty())
            return;
        auto [low, high] = std::minmax_element(cpus.begin(), cpus.end(), [](const Cpu& a, const Cpu& b) { return a.speed < b.speed; });
        if (low->speed == 0)
            return;
        std::vector<uint64_t> cores, fastCores;
        for (const Cpu& c : cpus)
        {
            if (std::find(cores.begin(), cores.end(), c.core) == cores.end())
                cores.push_back(c.core);
            if (c.speed * 100 >= high->speed * 95 && std::find(fastCores.begin(), fastCores.end(), c.core) == fastCores.end())
                fastCores.push_back(c.core);
        }
        // A real split into fast and slow cores (the Steam Machine's slow
        // ones top out at 73%) needs at least two fast physical cores, so the
        // game's own threads keep one. Cores alike (a desktop Ryzen's
        // preferred-core ranking differs by a few percent, the Deck's not at
        // all) need at least four, so the other threads keep three: the
        // whole game uses up to 2.3 cores in the fly-in, the command
        // processor one of them. On the Deck its busy time fell 2-6%, with
        // fewer late frames. The reserved core is the fast one
        // with the most capacity (ARM: the kernel's cpu_capacity, which
        // weighs a core's size too; the Steam Frame's Cortex-X4, cpu 7, tops
        // out at 3.05 GHz to its A720s' 3.15 but does 20% more), then the
        // last (cpu 0's core stays shared; x86 has no cpu_capacity).
        bool split = low->speed * 100 <= high->speed * 85;
        if (split ? cpus.size() < 6 || fastCores.size() < 2 : fastOnly || cores.size() < 4)
            return;
        uint64_t core = 0, capacity = 0;
        for (const Cpu& c : cpus)
            if (std::find(fastCores.begin(), fastCores.end(), c.core) != fastCores.end() &&
                (c.capacity > capacity || (c.capacity == capacity && c.core > core)))
            {
                core = c.core;
                capacity = c.capacity;
            }
        CPU_ZERO(&s_reserved);
        s_shared = allowed;
        for (const Cpu& c : cpus)
            if (c.core == core)
            {
                CPU_SET(c.cpu, &s_reserved);
                CPU_CLR(c.cpu, &s_shared);
            }
        if (sched_setaffinity(0, sizeof(s_shared), &s_shared) != 0)
            return;
        s_reserving = true;
        fprintf(stderr, "[cpu] command processor: cpus %s (a %score of its own); other threads: cpus %s\n",
            CpuList(s_reserved).c_str(), split ? "fast " : "", CpuList(s_shared).c_str());
#endif
    }

    void UseReservedCore(const char* who)
    {
#ifdef __linux__
        if (s_reserving && sched_setaffinity(0, sizeof(s_reserved), &s_reserved) != 0)
            fprintf(stderr, "[cpu] %s: could not move to its reserved core\n", who);
#else
        (void)who;
#endif
    }

    void LeaveReservedCore()
    {
#ifdef __linux__
        if (s_reserving)
            sched_setaffinity(0, sizeof(s_shared), &s_shared);
#endif
    }

    void TightenTimerSlack()
    {
#ifdef __linux__
        thread_local bool done = false;
        if (!done)
        {
            prctl(PR_SET_TIMERSLACK, 1000UL, 0, 0, 0);
            done = true;
        }
#endif
    }
}
