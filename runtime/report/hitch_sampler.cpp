// SpeedBreaker runtime. GPL-3.0-or-later (see COPYING). See report.h.
//
// NFSC_HITCH_SAMPLES=<ms>[,<s>] (measurement; off by default, nothing runs
// then): where the game's threads spent a frame of <ms> or more (from <s>
// seconds after the first frame). Every guest thread (g<n>-...) and the
// runtime's own (nfsmw-*, SDLThread) get a timer on their own CPU clock that
// signals them (SIGPROF) after each 1 ms they run; the kernel checks those at
// its tick, so it is at most one sample a tick of running (4 ms on the moto
// g06: the counts are samples, not ms). The handler keeps the interrupted pc
// in a ring (the last few seconds). At such a frame's end the samples inside
// it are counted per thread and per pc and the top ones logged as offsets in
// this library ([hitchsamples]), to name offline (llvm-symbolizer on the same
// .so: the stripped one keeps .symtab). The game's main thread (g2), the
// command processor, our main thread and SDL's are also polled every 2 ms
// (schedstat, stat): time run, time waiting for a core, R/S/D, page faults.
// Measured with it (Moto, race start): the game's main thread ran ~150 ms of
// the 200 ms GO frame, spread over dozens of the game's functions; a race
// load's frames: ~1,000-1,260 major page faults each (D state a third of the
// time) in the game's decompressor (sub_82460420): its memory paged back in.
#include <stdafx.h>
#if defined(__linux__) && defined(__aarch64__)
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <dlfcn.h>
#include <signal.h>
#include <sys/syscall.h>
#include <thread>
#include <ucontext.h>
#include <unistd.h>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <algorithm>
#include <string>

namespace report::hitchsamples
{
    namespace
    {
        struct Sample { uint64_t ns; uint64_t pc; uint32_t tid; };
        constexpr uint32_t kRing = 1u << 16;
        Sample s_ring[kRing];
        std::atomic<uint64_t> s_next{ 0 };
        uintptr_t s_base = 0;
        const double s_thresholdMs = [] { const char* v = std::getenv("NFSC_HITCH_SAMPLES"); return v ? std::atof(v) : 0.0; }();
        // NFSC_HITCH_SAMPLES=<ms>,<s>: only frames from <s> seconds after the first frame on (the menus' long frames first
        // used up the dumps).
        const double s_fromS = [] { const char* v = std::getenv("NFSC_HITCH_SAMPLES"); const char* c = v ? std::strchr(v, ',') : nullptr; return c ? std::atof(c + 1) : 0.0; }();
        uint64_t s_firstNs = 0;
        std::atomic<bool> s_started{ false };
        std::atomic<int> s_dumps{ 0 };

        uint64_t NowNs()
        {
            struct timespec ts;
            clock_gettime(CLOCK_MONOTONIC, &ts);
            return uint64_t(ts.tv_sec) * 1000000000ull + uint64_t(ts.tv_nsec);
        }

        void OnProf(int, siginfo_t*, void* context)
        {
            const int saved = errno;
            const uint64_t i = s_next.fetch_add(1, std::memory_order_relaxed);
            Sample& s = s_ring[i & (kRing - 1)];
            s.ns = NowNs();
            s.pc = static_cast<ucontext_t*>(context)->uc_mcontext.pc;
            s.tid = uint32_t(syscall(SYS_gettid));
            errno = saved;
        }

        bool Wanted(const std::string& name)
        {
            if (name.size() > 1 && name[0] == 'g' && name[1] >= '0' && name[1] <= '9')
                return true;
            return name.rfind("nfsmw-", 0) == 0 || name == "SDLThread";
        }

        std::string NameOf(uint32_t tid)
        {
            char path[64];
            snprintf(path, sizeof(path), "/proc/self/task/%u/comm", tid);
            FILE* f = fopen(path, "r");
            if (!f)
                return "?";
            char buf[32] = {};
            if (!fgets(buf, sizeof(buf), f))
                buf[0] = 0;
            fclose(f);
            std::string s = buf;
            while (!s.empty() && (s.back() == '\n' || s.back() == '\r'))
                s.pop_back();
            return s;
        }

        // The chain's threads (the game's main thread g2, the command processor, our main) polled every 2 ms:
        // the scheduler's run time and run-queue wait (schedstat), the state, minor and major faults (stat).
        struct Poll { uint64_t ns, execNs, delayNs; uint32_t minflt, majflt; uint8_t slot; char state; };
        constexpr uint32_t kPolls = 1u << 15;
        Poll s_polls[kPolls];
        std::atomic<uint64_t> s_pollNext{ 0 };
        constexpr int kSlots = 4;
        uint32_t s_slotTid[kSlots] = {};
        std::string s_slotName[kSlots];

        bool ReadPoll(uint32_t tid, Poll& p)
        {
            char path[64], buf[512];
            snprintf(path, sizeof(path), "/proc/self/task/%u/schedstat", tid);
            FILE* f = fopen(path, "r");
            if (!f)
                return false;
            unsigned long long exec = 0, delay = 0;
            const int n = fscanf(f, "%llu %llu", &exec, &delay);
            fclose(f);
            if (n != 2)
                return false;
            snprintf(path, sizeof(path), "/proc/self/task/%u/stat", tid);
            f = fopen(path, "r");
            if (!f)
                return false;
            const size_t len = fread(buf, 1, sizeof(buf) - 1, f);
            fclose(f);
            buf[len] = 0;
            const char* r = std::strrchr(buf, ')');
            if (!r)
                return false;
            // ") S ppid pgrp session tty tpgid flags minflt cminflt majflt"
            char state = 0;
            unsigned long long ppid, pgrp, sess, tty, tpgid, flags, minflt = 0, cminflt, majflt = 0;
            if (sscanf(r + 1, " %c %llu %llu %llu %llu %llu %llu %llu %llu %llu", &state, &ppid, &pgrp, &sess, &tty, &tpgid, &flags, &minflt, &cminflt,
                    &majflt) != 10)
                return false;
            p.execNs = exec;
            p.delayNs = delay;
            p.state = state;
            p.minflt = uint32_t(minflt);
            p.majflt = uint32_t(majflt);
            return true;
        }

        void Arm(uint32_t tid)
        {
            // The thread's CPU clock (as pthread_getcpuclockid makes it: per thread, sched).
            const clockid_t clock = clockid_t((~uint32_t(tid) << 3) | 6);
            struct sigevent sev{};
            sev.sigev_notify = SIGEV_THREAD_ID;
            sev.sigev_signo = SIGPROF;
            sev._sigev_un._tid = int(tid);
            int timer = 0;  // (the kernel's timer id)
            if (syscall(SYS_timer_create, clock, &sev, &timer) != 0)
                return;
            struct itimerspec it{};
            it.it_value.tv_nsec = 1000000;
            it.it_interval.tv_nsec = 1000000;
            syscall(SYS_timer_settime, timer, 0, &it, nullptr);
        }

        void Run()
        {
            pthread_setname_np(pthread_self(), "nfsc-sampler");
            std::unordered_set<uint32_t> armed;
            for (uint64_t tick = 0;; tick++)
            {
                if (tick % 500 == 0)
                    if (DIR* d = opendir("/proc/self/task"))
                    {
                        while (dirent* e = readdir(d))
                        {
                            const uint32_t tid = uint32_t(std::atoi(e->d_name));
                            if (tid == 0 || armed.count(tid))
                                continue;
                            const std::string name = NameOf(tid);
                            if (!Wanted(name))
                                continue;
                            armed.insert(tid);
                            Arm(tid);
                            int slot = name.rfind("g2-", 0) == 0 ? 0 : name == "nfsmw-cp" ? 1 : name == "nfsmw-main" ? 2 : name == "SDLThread" && !s_slotTid[3] ? 3 : -1;
                            if (slot >= 0 && (slot != 0 || !s_slotTid[0]))
                            {
                                s_slotName[slot] = name + "/" + std::to_string(tid);
                                s_slotTid[slot] = tid;
                            }
                        }
                        closedir(d);
                    }
                const uint64_t now = NowNs();
                for (int k = 0; k < kSlots; k++)
                {
                    Poll p{};
                    if (!s_slotTid[k] || !ReadPoll(s_slotTid[k], p))
                        continue;
                    p.ns = now;
                    p.slot = uint8_t(k);
                    s_polls[s_pollNext.fetch_add(1, std::memory_order_relaxed) & (kPolls - 1)] = p;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        }
    }

    void FrameDone(double frameMs, uint64_t frame)
    {
        if (s_thresholdMs <= 0)
            return;
        if (!s_started.exchange(true))
        {
            Dl_info dl{};
            if (dladdr(reinterpret_cast<void*>(&FrameDone), &dl))
                s_base = reinterpret_cast<uintptr_t>(dl.dli_fbase);
            struct sigaction sa{};
            sa.sa_sigaction = OnProf;
            sa.sa_flags = SA_SIGINFO | SA_RESTART;
            sigemptyset(&sa.sa_mask);
            sigaction(SIGPROF, &sa, nullptr);
            s_firstNs = NowNs();
            std::thread(Run).detach();
            fprintf(stderr, "[hitchsamples] on: frames of %.0f ms or more, 1 ms of each thread's CPU a sample (library at %p)\n", s_thresholdMs,
                reinterpret_cast<void*>(s_base));
            return;
        }
        if (frameMs < s_thresholdMs || s_dumps.load() >= 12 || NowNs() - s_firstNs < uint64_t(s_fromS * 1e9))
            return;
        s_dumps++;
        const uint64_t end = NowNs(), start = end - uint64_t(frameMs * 1e6);
        const uint64_t last = s_next.load(std::memory_order_acquire);
        std::unordered_map<uint32_t, std::unordered_map<uint64_t, uint32_t>> byThread;
        std::unordered_map<uint32_t, uint32_t> perThread;
        for (uint64_t i = last > kRing ? last - kRing : 0; i < last; i++)
        {
            const Sample s = s_ring[i & (kRing - 1)];
            if (s.ns < start || s.ns > end)
                continue;
            byThread[s.tid][s.pc]++;
            perThread[s.tid]++;
        }
        std::vector<std::pair<uint32_t, uint32_t>> threads(perThread.begin(), perThread.end());
        std::sort(threads.begin(), threads.end(), [](auto& a, auto& b) { return a.second > b.second; });
        std::string line;
        for (auto& [tid, n] : threads)
            line += " " + NameOf(tid) + "/" + std::to_string(tid) + " " + std::to_string(n);
        fprintf(stderr, "[hitchsamples] frame %llu took %.1f ms: samples per thread:%s\n", (unsigned long long)frame, frameMs, line.c_str());
        {
            const uint64_t lastPoll = s_pollNext.load(std::memory_order_acquire);
            for (int k = 0; k < kSlots; k++)
            {
                const Poll* first = nullptr;
                const Poll* end2 = nullptr;
                uint32_t states[4] = {};  // R S D other
                for (uint64_t i = lastPoll > kPolls ? lastPoll - kPolls : 0; i < lastPoll; i++)
                {
                    const Poll& p = s_polls[i & (kPolls - 1)];
                    if (p.slot != k || p.ns < start || p.ns > end)
                        continue;
                    if (!first)
                        first = &p;
                    end2 = &p;
                    states[p.state == 'R' ? 0 : p.state == 'S' ? 1 : p.state == 'D' ? 2 : 3]++;
                }
                if (first && end2 != first)
                    fprintf(stderr, "[hitchsamples]   %s: over %.1f ms polled, ran %.1f ms, waited for a core %.1f ms, the rest asleep; "
                        "polls R/S/D/other %u/%u/%u/%u; %u minor and %u major page faults\n", s_slotName[k].c_str(), double(end2->ns - first->ns) / 1e6,
                        double(end2->execNs - first->execNs) / 1e6, double(end2->delayNs - first->delayNs) / 1e6, states[0], states[1], states[2], states[3],
                        end2->minflt - first->minflt, end2->majflt - first->majflt);
            }
        }
        int shown = 0;
        for (auto& [tid, n] : threads)
        {
            if (shown++ >= 4 || n < 5)
                break;
            std::vector<std::pair<uint64_t, uint32_t>> pcs(byThread[tid].begin(), byThread[tid].end());
            std::sort(pcs.begin(), pcs.end(), [](auto& a, auto& b) { return a.second > b.second; });
            std::string top;
            for (size_t k = 0; k < pcs.size() && k < 40; k++)
            {
                char buf[96];
                Dl_info dl{};
                const char* name = dladdr(reinterpret_cast<void*>(pcs[k].first), &dl) && dl.dli_sname ? dl.dli_sname : nullptr;
                if (dl.dli_fbase && reinterpret_cast<uintptr_t>(dl.dli_fbase) == s_base)
                    snprintf(buf, sizeof(buf), " +%llx", (unsigned long long)(pcs[k].first - s_base));
                else
                    snprintf(buf, sizeof(buf), " %s:%llx", dl.dli_fname ? std::strrchr(dl.dli_fname, '/') ? std::strrchr(dl.dli_fname, '/') + 1 : dl.dli_fname : "?",
                        (unsigned long long)(pcs[k].first - reinterpret_cast<uintptr_t>(dl.dli_fbase)));
                top += buf;
                if (name)
                    top += std::string("(") + std::string(name).substr(0, 40) + ")";
                top += "x" + std::to_string(pcs[k].second);
            }
            fprintf(stderr, "[hitchsamples]   %s/%u (%u):%s\n", NameOf(tid).c_str(), tid, n, top.c_str());
        }
    }
}
#else
namespace report::hitchsamples
{
    void FrameDone(double, uint64_t) {}
}
#endif
