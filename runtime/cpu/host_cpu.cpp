// SpeedBreaker runtime. GPL-3.0-or-later (see COPYING).
#include <stdafx.h>
#include "host_cpu.h"

#ifdef __linux__
#include <sched.h>
#include <sys/prctl.h>
#endif
#ifdef __ANDROID__
#include <dirent.h>
#include <mutex>
#include <sys/resource.h>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <unistd.h>
#include <gpu/command_processor.h>
#include <game/movie_pacing.h>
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

        // What the game's threads do, for placement and priorities (NoteFileRead, NoteGuestPriority).
        std::mutex s_noteMutex;
        std::unordered_map<int, uint64_t> s_fileBytes;       // host tid -> bytes read from the game's files
        std::unordered_map<uint32_t, int> s_guestPriority;   // guest thread id (g<N>) -> the game's base priority

        // Priorities (NFSMW_NICE=1, the default; =0 off; =alt only in even 120-frame windows, for an A/B in one run):
        // the frame's chain gets the big cores first when they're short (the Moto g06's two A75 for ~2.6 cores of
        // work): the command processor nice -10, the game's render thread (g2) -8, its main thread and our Vulkan
        // recording thread -4; the threads that load (a guest thread that read 1 MB or more of the game's files in
        // the last 2 s, or that the game itself gave a priority below normal) +10, and on the little cores. Their
        // zone loads took the command processor's core for 110-140 ms at a time (frames of 268-668 ms).
        int NiceMode()
        {
            static const int mode = [] {
                const char* v = std::getenv("NFSMW_NICE");
                return !v ? 1 : strcmp(v, "alt") == 0 ? 2 : v[0] == '1' ? 1 : 0;
            }();
            return mode;
        }

        // The nice values of the command processor, the render thread (g2) and the main thread (with our Vulkan
        // recording thread): NFSMW_NICE_VALUES="cp,g2,main" (default -10,-8,-4). NFSMW_NICE_B="cp,g2,main": with
        // NFSMW_NICE=alt, the odd 120-frame windows use these instead of no priorities (an A/B of two sets).
        // nfsc-cpu8: with exactly two big cores the command processor is -20 by default. On the Moto g06 (two A75,
        // held at 850-1087 MHz while it charges) the command processor and g2 took each other's core ~120 times a
        // second (atrace: the command processor 50 ms/s off its core after g2 took it), and the command processor is
        // the frame's critical path in the heavy scenes (the game waits for it). -20 against -10 in turns (NFSMW_NICE=alt
        // with NFSMW_NICE_B), three races, 49 pairs of 120-frame windows: the command processor 1.8 ms a frame less
        // (-2.8, -1.6, -0.9 by race), the game 0.6 frames a second more; its seconds under 28 about the same (100 to 103).
        struct NiceSet { int cp = -10, g2 = -8, main = -4; };
        NiceSet ParseNice(const char* v, NiceSet d)
        {
            if (v)
                sscanf(v, "%d,%d,%d", &d.cp, &d.g2, &d.main);
            return d;
        }
        NiceSet DefaultNice()
        {
            NiceSet d;
            if (s_bigCount == 2)
                d.cp = -20;
            return d;
        }
        // (Read once the balancer knows the big cores.)
        const NiceSet& NiceA()
        {
            static const NiceSet n = ParseNice(std::getenv("NFSMW_NICE_VALUES"), DefaultNice());
            return n;
        }
        const char* const s_niceBText = std::getenv("NFSMW_NICE_B");
        const NiceSet& NiceB()
        {
            static const NiceSet n = ParseNice(s_niceBText, NiceA());
            return n;
        }

        bool GuestThreadName(const std::string& name, uint32_t& id)
        {
            if (name.size() < 3 || name[0] != 'g' || name[1] < '0' || name[1] > '9' || name.find('-') == std::string::npos)
                return false;
            id = uint32_t(strtoul(name.c_str() + 1, nullptr, 10));
            return true;
        }

        void BalanceLoop()
        {
            pthread_setname_np(pthread_self(), "nfsmw-cores");
            std::unordered_map<int, uint64_t> last, lastLog, lastWait, lastFile, lastFileLog;
            std::unordered_map<int, int> placed;  // tid -> 1 big, 0 little
            std::unordered_map<int, int> niceSet, niceOriginal;
            std::unordered_map<int, uint64_t> loaderUntil;
            std::unordered_set<int> loaders;
            int logged = 0, loaderLogged = 0;
            static const bool threadLog = [] { const char* v = std::getenv("NFSMW_THREAD_LOG"); return v && v[0] == '1'; }();
            for (uint64_t tick = 1;; tick++)
            {
                // 250 ms ticks: priorities follow the A/B windows closely; placement every 2 s as before.
                std::this_thread::sleep_for(std::chrono::milliseconds(250));
                const bool placeTick = tick % 8 == 0, logTick = threadLog && tick % 4 == 0;
                struct Seen { int tid; uint64_t delta, ticks; std::string name; };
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
                        uint64_t delta = 0;
                        if (placeTick)
                        {
                            auto it = last.find(tid);
                            delta = it == last.end() ? 0 : ticks - it->second;
                            last[tid] = ticks;
                        }
                        if (Ours(name) || threadLog)
                            seen.push_back({ tid, delta, ticks, name });
                    }
                    closedir(d);
                }
                std::unordered_map<int, uint64_t> files;
                {
                    std::lock_guard lock(s_noteMutex);
                    files = s_fileBytes;
                }
                // A movie plays (an XMV frame in the last second).
                const int64_t movieNs = game::LastMovieFrameNs();
                const bool movie = movieNs &&
                    std::chrono::steady_clock::now().time_since_epoch() - std::chrono::nanoseconds(movieNs) < std::chrono::seconds(1);
                if (placeTick)
                {
                    // Loaders: guest threads (not g2, the render thread) that read 1 MB or more in the last 2 s, or
                    // that the game gave a priority below normal; they stay loaders for 10 s after their last read.
                    // None while a movie plays: the player's threads read the movie as they decode it (a 1280x720
                    // WMV, ~0.8 MB a second) and were taken for loaders, its decoder on the little cores at nice 10
                    // (1.0.0.2: on the Moto g06 the PSA movie took 18 s for its 11.4, the picture behind the sound;
                    // the decoder ~95 % of a little core).
                    if (movie)
                        loaderUntil.clear();
                    for (const Seen& s : seen)
                    {
                        uint32_t id = 0;
                        if (!GuestThreadName(s.name, id) || id == 2)
                            continue;
                        const uint64_t bytes = files.count(s.tid) ? files[s.tid] : 0;
                        const uint64_t read = bytes - (lastFile.count(s.tid) ? lastFile[s.tid] : 0);
                        lastFile[s.tid] = bytes;
                        int priority = 0;
                        {
                            std::lock_guard lock(s_noteMutex);
                            auto p = s_guestPriority.find(id);
                            priority = p == s_guestPriority.end() ? 0 : p->second;
                        }
                        if (!movie && (read >= (1u << 20) || priority < 0))
                            loaderUntil[s.tid] = tick + 40;
                    }
                    loaders.clear();
                    for (auto& [tid, until] : loaderUntil)
                        if (until > tick)
                            loaders.insert(tid);
                }
                const int mode = NiceMode();
                const bool oddWindow = gpu::FrameCount() / 120 % 2 == 1;
                // With NFSMW_NICE_B, =alt alternates two sets of priorities (B in the odd windows), never none.
                const bool niceOn = mode == 1 || (mode == 2 && (oddWindow || s_niceBText));
                const NiceSet& nice = mode == 2 && s_niceBText && oddWindow ? NiceB() : NiceA();
                static bool niceWas = false;
                static std::vector<Seen> ours;  // ranked at the last placement tick
                if (placeTick || niceOn != niceWas)
                {
                    niceWas = niceOn;
                    if (placeTick)
                    {
                        ours.clear();
                        for (const Seen& s : seen)
                            if (Ours(s.name))
                                ours.push_back(s);
                        std::sort(ours.begin(), ours.end(), [](const Seen& a, const Seen& b) { return a.delta > b.delta; });
                    }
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
                    // With priorities on, the frame's chain (the command processor, the render thread g2) has the
                    // big cores; the other busy ones (the audio thread g10, the main thread) may run on any core, so
                    // the scheduler moves them to a little one when the big ones are taken (round 4: CP + g2 on the
                    // A75s, g10 on an A55, was the best placement, 29.0 fps against 25.1); a loader, the little ones.
                    // While a movie plays the busy ones have the big cores too: the chain is light then, and the
                    // movie's decoder is the one that must keep up with the sound (Moto g06: "any core" left the PSA
                    // movie at 12.8 s for its 11.4; the big cores, 11.6).
                    static cpu_set_t allSet = [] {
                        cpu_set_t a;
                        CPU_ZERO(&a);
                        CPU_OR(&a, &s_bigSet, &s_littleSet);
                        return a;
                    }();
                    for (const Seen& s : ours)
                    {
                        const bool loader = niceOn && loaders.count(s.tid);
                        uint32_t id = 0;
                        const bool chain = s.name == "nfsmw-cp" || (GuestThreadName(s.name, id) && id == 2);
                        int want = 0;  // 0 little, 1 big, 2 any
                        if (!fixed.empty())
                            want = fixedBig(s.name) ? 1 : 0;
                        else if (niceOn)
                            want = loader ? 0 : chain ? 1 : OursHeavyCandidate(s.name) && heavy++ < s_bigCount + 1 && s.delta >= 30 ? (movie ? 1 : 2) : 0;
                        else
                            want = OursHeavyCandidate(s.name) && heavy++ < s_bigCount + 1 && s.delta >= 30 ? 1 : 0;
                        auto p = placed.find(s.tid);
                        if (p != placed.end() && p->second == want)
                            continue;
                        if (sched_setaffinity(s.tid, sizeof(cpu_set_t), want == 1 ? &s_bigSet : want == 2 ? &allSet : &s_littleSet) == 0)
                        {
                            placed[s.tid] = want;
                            if (want)
                                text += std::format(" {}{} ({}%)", s.name, want == 2 ? " (any core)" : "", s.delta / 2);
                        }
                    }
                    if (!text.empty() && logged < 20)
                    {
                        logged++;
                        fprintf(stderr, "[cpu] big cores now for:%s\n", text.c_str());
                    }
                }
                // Priorities, every tick (they follow NFSMW_NICE=alt's windows).
                if (mode != 0)
                    for (const Seen& s : seen)
                    {
                        if (!Ours(s.name))
                            continue;
                        uint32_t id = 0;
                        int want = 0;
                        if (niceOn)
                        {
                            if (s.name == "nfsmw-cp")
                                want = nice.cp;
                            else if (GuestThreadName(s.name, id) && id == 2)
                                want = nice.g2;
                            else if (s.name == "nfsmw-main" || s.name.rfind("nfsmw-rec", 0) == 0)
                                want = nice.main;
                            else if (loaders.count(s.tid))
                                want = 10;
                            else if (niceSet.find(s.tid) == niceSet.end())
                                continue;  // never changed: left as it is
                            else
                                want = niceOriginal[s.tid];  // was a loader
                        }
                        auto set = niceSet.find(s.tid);
                        if (!niceOn && set == niceSet.end())
                            continue;
                        if (niceOriginal.find(s.tid) == niceOriginal.end())
                        {
                            errno = 0;
                            const int now = getpriority(PRIO_PROCESS, id_t(s.tid));
                            niceOriginal[s.tid] = errno ? 0 : now;
                        }
                        if (!niceOn)
                            want = niceOriginal[s.tid];
                        if (set != niceSet.end() && set->second == want)
                            continue;
                        if (setpriority(PRIO_PROCESS, id_t(s.tid), want) == 0)
                        {
                            niceSet[s.tid] = want;
                            if (loaders.count(s.tid) && want > 0 && loaderLogged++ < 20)
                                fprintf(stderr, "[cpu] %s loads the game's files: nice %d, little cores\n", s.name.c_str(), want);
                        }
                        else
                        {
                            static int failed = 0;
                            if (failed++ < 4)
                                fprintf(stderr, "[cpu] nice %d for %s refused: %s\n", want, s.name.c_str(), strerror(errno));
                        }
                    }
                if (logTick)
                {
                    // [threads] every second (NFSMW_THREAD_LOG=1): every thread of the process busy 5 % or more,
                    // with its time waiting for a core (schedstat, w<ms>) and what it read from the game's files;
                    // * = a loader.
                    struct Row { uint64_t cpu; std::string text; };
                    std::vector<Row> rows;
                    for (const Seen& s : seen)
                    {
                        const uint64_t cpu = s.ticks - (lastLog.count(s.tid) ? lastLog[s.tid] : s.ticks);
                        lastLog[s.tid] = s.ticks;
                        uint64_t waitNs = 0;
                        char path[64];
                        snprintf(path, sizeof(path), "/proc/self/task/%d/schedstat", s.tid);
                        if (FILE* f = fopen(path, "r"))
                        {
                            unsigned long long run = 0, wait = 0;
                            if (fscanf(f, "%llu %llu", &run, &wait) == 2)
                                waitNs = wait;
                            fclose(f);
                        }
                        const uint64_t waitDelta = waitNs - (lastWait.count(s.tid) ? lastWait[s.tid] : waitNs);
                        lastWait[s.tid] = waitNs;
                        const uint64_t file = files.count(s.tid) ? files[s.tid] : 0;
                        const uint64_t fileDelta = file - (lastFileLog.count(s.tid) ? lastFileLog[s.tid] : 0);
                        lastFileLog[s.tid] = file;
                        if (cpu >= 5 || waitDelta >= 50'000'000 || fileDelta)
                            rows.push_back({ cpu, std::format(" {}{} {}% w{}{}", s.name, loaders.count(s.tid) ? "*" : "", cpu,
                                waitDelta / 1'000'000, fileDelta ? std::format(" f{}k", fileDelta >> 10) : std::string()) });
                    }
                    std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.cpu > b.cpu; });
                    std::string line;
                    for (const Row& r : rows)
                        line += r.text;
                    fprintf(stderr, "[threads] %s:%s\n", !niceOn ? "plain" : &nice == &NiceB() ? "nice-b" : "nice", line.c_str());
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
            if (NiceMode() != 0)
                fprintf(stderr, "[cpu] priorities: command processor nice %d, g2 %d, main thread %d\n", NiceA().cp, NiceA().g2, NiceA().main);
            std::thread(BalanceLoop).detach();
            return true;
        }

        // The command processor's core when the phone's own limits make another one faster (NFSMW_CP_FOLLOW=1; =alt:
        // its own core in even 120-frame [perf] windows, the fastest in odd ones, for an A/B in one run; =0 off). The
        // reserved core is the one with the most capacity at its top speed: on the Snapdragon 8 Elite a prime core
        // (cpu 6-7, 4.47 GHz; the other six 3.53). A power profile caps the clusters apart: Samsung's Game Booster
        // "battery saver" holds the primes at 1.40 GHz while the command processor needs ~10 ms of a 16.7 ms frame
        // there. Every second each core's speed now (cpu_capacity x scaling_max_freq / cpuinfo_max_freq) is compared
        // and the command processor goes to the fastest when it beats its own core by 15 % or more (the last CPU of
        // that cluster); every other thread of ours keeps every other core, as the reservation does.
        struct CoreCap { int cpu; uint64_t capacity, topFreq; };
        std::vector<CoreCap> s_capCores;
        std::mutex s_coreMutex;  // s_reserved / s_shared once the follower moves them
        cpu_set_t s_allowedAll;
        int s_homeCpu = -1, s_cpCpu = -1;
        std::atomic<int> s_cpTid{ 0 };

        int FollowMode()
        {
            static const int mode = [] {
                const char* v = std::getenv("NFSMW_CP_FOLLOW");
                return !v ? 0 : std::strcmp(v, "alt") == 0 ? 2 : v[0] == '1' ? 1 : 0;
            }();
            return mode;
        }

        uint64_t SpeedNow(const CoreCap& c)
        {
            const uint64_t cap = ReadCpuValue(c.cpu, "cpufreq/scaling_max_freq");
            const uint64_t f = cap && c.topFreq ? std::min(cap, c.topFreq) : c.topFreq;
            return c.topFreq ? c.capacity * f / c.topFreq : c.capacity;
        }

        void MoveCommandProcessor(int cpu, const std::string& why)
        {
            cpu_set_t reserved, shared = s_allowedAll;
            CPU_ZERO(&reserved);
            CPU_SET(cpu, &reserved);
            CPU_CLR(cpu, &shared);
            {
                std::lock_guard lock(s_coreMutex);
                s_reserved = reserved;
                s_shared = shared;
            }
            const int cpTid = s_cpTid.load();
            if (DIR* d = opendir("/proc/self/task"))
            {
                while (dirent* e = readdir(d))
                {
                    if (e->d_name[0] < '0' || e->d_name[0] > '9')
                        continue;
                    const int tid = atoi(e->d_name);
                    sched_setaffinity(tid, sizeof(cpu_set_t), tid == cpTid ? &reserved : &shared);
                }
                closedir(d);
            }
            static int logged = 0;
            if (logged++ < 40)
                fprintf(stderr, "[cpu] command processor now on cpu %d (%s)\n", cpu, why.c_str());
            s_cpCpu = cpu;
        }

        void FollowLoop()
        {
            pthread_setname_np(pthread_self(), "nfsmw-cpcore");
            while (s_cpTid.load() == 0)
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
            uint64_t lastWindow = ~0ull;
            for (;;)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(FollowMode() == 2 ? 100 : 1000));
                const CoreCap* best = nullptr;
                uint64_t bestSpeed = 0, homeSpeed = 0, nowSpeed = 0;
                bool homeSeen = false, nowSeen = false;
                for (const CoreCap& c : s_capCores)
                {
                    const uint64_t v = SpeedNow(c);
                    if (v >= bestSpeed)  // (ties: the last CPU, as the reservation picks)
                    {
                        bestSpeed = v;
                        best = &c;
                    }
                    if (c.cpu == s_homeCpu)
                    {
                        homeSpeed = v;
                        homeSeen = true;
                    }
                    if (c.cpu == s_cpCpu)
                    {
                        nowSpeed = v;
                        nowSeen = true;
                    }
                }
                if (!best || !homeSeen || !nowSeen)
                    continue;
                int want = s_cpCpu;
                if (FollowMode() == 2)
                {
                    const uint64_t window = gpu::FrameCount() / 120;
                    if (window == lastWindow)
                        continue;
                    lastWindow = window;
                    want = window % 2 == 1 && bestSpeed * 100 >= homeSpeed * 115 ? best->cpu : s_homeCpu;
                    if (want != s_cpCpu)
                        MoveCommandProcessor(want, std::format("alt window {}: speed {} (cpu {} {})", window % 2,
                            want == s_homeCpu ? homeSpeed : bestSpeed, best->cpu, bestSpeed));
                    continue;
                }
                if (bestSpeed * 100 >= nowSpeed * 115)
                    want = best->cpu;
                else if (s_cpCpu != s_homeCpu && homeSpeed >= nowSpeed)
                    want = s_homeCpu;  // (back home once its core is as fast again)
                if (want != s_cpCpu)
                    MoveCommandProcessor(want, std::format("speed at the caps now {} against {} on cpu {}",
                        want == s_homeCpu ? homeSpeed : bestSpeed, nowSpeed, s_cpCpu));
            }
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
#ifdef __ANDROID__
        if (split && FollowMode() != 0 && CPU_COUNT(&s_reserved) == 1)
        {
            s_allowedAll = allowed;
            for (const Cpu& c : cpus)
                s_capCores.push_back({ c.cpu, c.capacity ? c.capacity : 1024, ReadCpuValue(c.cpu, "cpufreq/cpuinfo_max_freq") });
            for (int cpu = 0; cpu < CPU_SETSIZE; cpu++)
                if (CPU_ISSET(cpu, &s_reserved))
                    s_homeCpu = s_cpCpu = cpu;
            fprintf(stderr, "[cpu] command processor follows the cores' caps (NFSMW_CP_FOLLOW=%s)\n", FollowMode() == 2 ? "alt" : "1");
            std::thread(FollowLoop).detach();
        }
#endif
#endif
    }

    void UseReservedCore(const char* who)
    {
#ifdef __linux__
#ifdef __ANDROID__
        s_cpTid.store(int(gettid()));
        cpu_set_t reserved;
        {
            std::lock_guard lock(s_coreMutex);
            reserved = s_reserved;
        }
#else
        const cpu_set_t& reserved = s_reserved;
#endif
        if (s_reserving && sched_setaffinity(0, sizeof(reserved), &reserved) != 0)
            fprintf(stderr, "[cpu] %s: could not move to its reserved core\n", who);
#else
        (void)who;
#endif
    }

    void LeaveReservedCore()
    {
#ifdef __linux__
#ifdef __ANDROID__
        cpu_set_t shared;
        {
            std::lock_guard lock(s_coreMutex);
            shared = s_shared;
        }
#else
        const cpu_set_t& shared = s_shared;
#endif
        if (s_reserving)
            sched_setaffinity(0, sizeof(shared), &shared);
#endif
    }

    void NoteFileRead(uint64_t bytes)
    {
#ifdef __ANDROID__
        const int tid = int(gettid());
        std::lock_guard lock(s_noteMutex);
        s_fileBytes[tid] += bytes;
#else
        (void)bytes;
#endif
    }

    void NoteGuestPriority(uint32_t guestId, int priority)
    {
#ifdef __ANDROID__
        std::lock_guard lock(s_noteMutex);
        s_guestPriority[guestId] = priority;
#else
        (void)guestId;
        (void)priority;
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
