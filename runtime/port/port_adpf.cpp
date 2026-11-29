// SPDX-License-Identifier: GPL-3.0-or-later
// nfsc-android: see port_adpf.h.
//
// Why: the Galaxy S25 Ultra (Snapdragon 8 Elite) ran the command processor, on a prime core of its own, at 1.0-1.8
// GHz of 4.47 (WALT spreads a thread that sleeps between batches over the frame): 8-9 ms of busy time a picture,
// fine at 60, too much for two pictures a step at 120 (the load check dropped Smooth Motion to 60 within seconds).
// A performance hint session with the step's work and a target of a share of the step tells the system what the
// frame needs: it raises the cores' clocks (and, Android 15+, the GPU's with its time) just enough, and lowers them
// when a step has room, which a fixed boost wouldn't. Nothing of the system's settings is touched; the session ends
// with the app. NFSC_ADPF=0: off; =alt: the session only in even 120-frame windows (closed in the odd ones), for an
// A/B in one run ("[adpf] alt: session on/off at frame N").
#ifdef __ANDROID__
#include "port_adpf.h"
#include "port_jni.h"
#include <gpu/command_processor.h>

#include <algorithm>
#include <cmath>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <dlfcn.h>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>
#include <pthread.h>
#include <sched.h>
#include <unistd.h>

namespace
{
    struct Manager;
    struct Session;
    struct WorkDuration;
    struct ThermalManager;
    using GetManager = Manager* (*)();
    using CreateSession = Session* (*)(Manager*, const int32_t*, size_t, int64_t);
    using UpdateTarget = int (*)(Session*, int64_t);
    using ReportActual = int (*)(Session*, int64_t);
    using CloseSession = void (*)(Session*);
    using SetThreads = int (*)(Session*, const pid_t*, size_t);
    using ReportActual2 = int (*)(Session*, WorkDuration*);
    using WorkCreate = WorkDuration* (*)();
    using WorkSet = void (*)(WorkDuration*, int64_t);
    using ThermalAcquire = ThermalManager* (*)();
    using ThermalHeadroomFn = float (*)(ThermalManager*, int);
    using ThermalStatusFn = int (*)(ThermalManager*);

    struct Api
    {
        GetManager getManager = nullptr;
        CreateSession create = nullptr;
        UpdateTarget update = nullptr;
        ReportActual report = nullptr;
        CloseSession close = nullptr;
        SetThreads setThreads = nullptr;
        ReportActual2 report2 = nullptr;
        WorkCreate workCreate = nullptr;
        WorkSet workStart = nullptr, workTotal = nullptr, workCpu = nullptr, workGpu = nullptr;
        ThermalAcquire thermalAcquire = nullptr;
        ThermalHeadroomFn thermalHeadroom = nullptr;
        ThermalStatusFn thermalStatus = nullptr;
    } s_api;

    std::mutex s_mutex;  // the session (the manager thread renews it; the command processor reports to it)
    Session* s_session = nullptr;
    WorkDuration* s_work = nullptr;
    int64_t s_target = 0;
    std::vector<pid_t> s_tids;
    ThermalManager* s_thermal = nullptr;
    std::atomic<float> s_headroom{ -1.0f };
    std::atomic<int> s_status{ -1 };
    std::atomic<uint64_t> s_gpuMax{ 0 };
    // Totals for the log line (command processor thread).
    std::atomic<uint64_t> s_steps{ 0 }, s_cpuSum{ 0 }, s_gpuSum{ 0 }, s_over{ 0 };

    const bool s_on = [] { const char* v = std::getenv("NFSC_ADPF"); return !(v && v[0] == '0'); }();
    const bool s_alt = [] { const char* v = std::getenv("NFSC_ADPF"); return v && strcmp(v, "alt") == 0; }();
    // The share of the step the work should take (NFSC_ADPF_SHARE, percent).
    const double s_share = [] { const char* v = std::getenv("NFSC_ADPF_SHARE"); const int p = v ? std::atoi(v) : 85; return std::clamp(p, 40, 100) / 100.0; }();

    template <typename T>
    void Sym(void* lib, T& out, const char* name)
    {
        out = reinterpret_cast<T>(dlsym(lib, name));
    }

    uint64_t ReadU64(const char* path)
    {
        FILE* f = fopen(path, "r");
        if (!f)
            return 0;
        unsigned long long v = 0;
        if (fscanf(f, "%llu", &v) != 1)
            v = 0;
        fclose(f);
        return v;
    }

    bool Heavy(const std::string& name)
    {
        if (name == "nfsmw-main" || name == "nfsmw-cp" || name.rfind("nfsmw-rec", 0) == 0)
            return true;
        return name.size() > 2 && name[0] == 'g' && name[1] >= '0' && name[1] <= '9' && name.find('-') != std::string::npos;
    }

    // Our heavy threads busy 10 % of a core or more over the last 2 s, the busiest first (at most 6).
    std::vector<pid_t> HeavyThreads(std::unordered_map<int, uint64_t>& last, std::string& names)
    {
        struct Seen { pid_t tid; uint64_t delta; std::string name; };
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
                const size_t n = fread(buf, 1, sizeof(buf) - 1, f);
                fclose(f);
                buf[n] = 0;
                char* open = strchr(buf, '(');
                char* close = strrchr(buf, ')');
                if (!open || !close || close < open)
                    continue;
                std::string name(open + 1, close);
                unsigned long long utime = 0, stime = 0;
                if (sscanf(close + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %llu %llu", &utime, &stime) != 2)
                    continue;
                const uint64_t ticks = utime + stime;
                auto it = last.find(tid);
                const uint64_t delta = it == last.end() ? 0 : ticks - it->second;
                last[tid] = ticks;
                if (Heavy(name) && delta >= 20)  // 20 of 200 ticks: 10 % of a core
                    seen.push_back({ tid, delta, name });
            }
            closedir(d);
        }
        std::sort(seen.begin(), seen.end(), [](const Seen& a, const Seen& b) { return a.delta > b.delta; });
        if (seen.size() > 6)
            seen.resize(6);
        std::vector<pid_t> tids;
        names.clear();
        for (const Seen& s : seen)
        {
            tids.push_back(s.tid);
            names += (names.empty() ? "" : ", ") + s.name + " " + std::to_string(s.delta / 2) + "%";
        }
        std::sort(tids.begin(), tids.end());
        return tids;
    }

    // Event lines from this thread's 2 s tick, for a bug report about heat, stutter or a closed game: no frame pays
    // for them. The thermal status as it changes; the GPU's top clock the system allows now (kgsl devfreq max_freq,
    // Adreno) and the CPU clusters' (cpufreq scaling_max_freq) when they move; the battery every 5 % or 2 C, and
    // when it's plugged or unplugged (asked every 30 s); and, once, how Android says the app's last runs ended.
    void NoteSystem(int tick)
    {
        static int status = -100;
        if (const int now = s_status.load(std::memory_order_relaxed); now != status)
        {
            static const char* names[] = { "none", "light", "moderate", "severe", "critical", "emergency", "shutdown" };
            if (status != -100 || now > 0)
                fprintf(stderr, "[thermal] status %d -> %d (%s), headroom %.2f\n", status == -100 ? 0 : status, now,
                    now >= 0 && now <= 6 ? names[now] : "unknown", double(s_headroom.load(std::memory_order_relaxed)));
            status = now;
        }
        static uint64_t gpuCap = 0;
        if (const uint64_t cap = ReadU64("/sys/class/kgsl/kgsl-3d0/devfreq/max_freq"); cap && cap != gpuCap)
        {
            fprintf(stderr, "[thermal] the GPU's top clock allowed now: %llu MHz (was %llu, the GPU's own top %llu)\n",
                (unsigned long long)(cap / 1000000), (unsigned long long)(gpuCap / 1000000),
                (unsigned long long)(port::adpf::GpuMaxHz() / 1000000));
            gpuCap = cap;
        }
        static std::string cpuCaps;
        std::string caps;
        for (int policy = 0; policy < 16; policy++)
        {
            char path[96];
            snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpufreq/policy%d/scaling_max_freq", policy);
            if (const uint64_t khz = ReadU64(path))
            {
                char part[48];
                snprintf(part, sizeof(part), "%spolicy%d %.2f GHz", caps.empty() ? "" : ", ", policy, double(khz) / 1e6);
                caps += part;
            }
        }
        if (caps != cpuCaps)
        {
            fprintf(stderr, "[thermal] the CPU clusters' top clocks allowed%s: %s\n", cpuCaps.empty() ? "" : " now", caps.c_str());
            cpuCaps = caps;
        }
        if (tick % 15 == 1)
        {
            static int lastLevel = -100, lastPlugged = -100;
            static float lastTemp = -100.0f;
            const port::jni::Battery b = port::jni::BatteryState();
            if (b.level >= 0 && (std::abs(b.level - lastLevel) >= 5 || b.plugged != lastPlugged || std::abs(b.tempC - lastTemp) >= 2.0f))
            {
                fprintf(stderr, "[battery] %d %%, %s%s, %.1f C\n", b.level,
                    b.plugged == 0 ? "on battery" : b.plugged == 1 ? "plugged in (AC)" : b.plugged == 2 ? "plugged in (USB)"
                        : b.plugged == 4 ? "on a wireless charger" : "plugged in",
                    b.status == 2 ? ", charging" : b.status == 5 ? ", full" : b.status == 4 ? ", not charging" : "", double(b.tempC));
                lastLevel = b.level;
                lastPlugged = b.plugged;
                lastTemp = b.tempC;
            }
        }
        if (tick == 1)
        {
            const std::string ends = port::jni::ExitHistory(5);
            fprintf(stderr, "[exit] how Android says this app's last runs ended, newest first: %s\n",
                ends.empty() ? "nothing kept (or Android 10 and older)" : ends.c_str());
        }
    }

    void Loop()
    {
        pthread_setname_np(pthread_self(), "nfsmw-adpf");
        Manager* manager = s_api.getManager ? s_api.getManager() : nullptr;
        if (!manager)
            fprintf(stderr, "[adpf] no performance hint manager on this device: the clocks are the system's alone\n");
        std::unordered_map<int, uint64_t> last;
        int tick = 0;
        bool altOn = true;
        for (uint64_t quarter = 1;; quarter++)
        {
            // 250 ms ticks: NFSC_ADPF=alt follows the 120-frame windows; the rest every 2 s.
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
            if (s_alt && manager)
            {
                const uint64_t frame = gpu::FrameCount();
                const bool want = frame / 120 % 2 == 1;
                if (want != altOn)
                {
                    altOn = want;
                    std::lock_guard lock(s_mutex);
                    if (!want && s_session)
                    {
                        s_api.close(s_session);
                        s_session = nullptr;
                    }
                    if (want && !s_session && !s_tids.empty())
                        s_session = s_api.create(manager, s_tids.data(), s_tids.size(), s_target ? s_target : 14'000'000);
                    fprintf(stderr, "[adpf] alt: session %s at frame %llu\n", want ? "on" : "off", (unsigned long long)frame);
                }
            }
            if (quarter % 8 != 0)
                continue;
            tick++;
            if (s_thermal)
            {
                if (s_api.thermalHeadroom)
                    s_headroom.store(s_api.thermalHeadroom(s_thermal, 10), std::memory_order_relaxed);
                if (s_api.thermalStatus)
                    s_status.store(s_api.thermalStatus(s_thermal), std::memory_order_relaxed);
            }
            NoteSystem(tick);
            if (!manager)
                continue;
            std::string names;
            std::vector<pid_t> tids = HeavyThreads(last, names);
            if (tids.empty())
                continue;
            {
                std::lock_guard lock(s_mutex);
                if (tids != s_tids && s_alt && !altOn)
                    s_tids = tids;  // taken when the session opens again
                else if (tids != s_tids)
                {
                    const int64_t target = s_target ? s_target : 14'000'000;
                    bool done = false;
                    if (s_session && s_api.setThreads)
                        done = s_api.setThreads(s_session, tids.data(), tids.size()) == 0;
                    if (!done)
                    {
                        if (s_session)
                            s_api.close(s_session);
                        s_session = s_api.create(manager, tids.data(), tids.size(), target);
                        s_target = target;
                    }
                    s_tids = tids;
                    static int logged = 0;
                    if (logged++ < 12)
                        fprintf(stderr, "[adpf] performance hint session %s for: %s\n", s_session ? "on" : "NOT made", names.c_str());
                }
            }
            if (tick % 5 == 0)
            {
                const uint64_t n = s_steps.exchange(0), cpu = s_cpuSum.exchange(0), gpu = s_gpuSum.exchange(0), over = s_over.exchange(0);
                fprintf(stderr, "[adpf] %llu steps: the command processor %.2f ms, the GPU %.2f ms a step, %llu over the target %.2f ms; "
                                "thermal headroom %.2f (status %d); GPU %llu MHz of %llu\n",
                    (unsigned long long)n, n ? double(cpu) / double(n) / 1e6 : 0.0, n ? double(gpu) / double(n) / 1e6 : 0.0,
                    (unsigned long long)over, double(s_target) / 1e6, double(s_headroom.load()), s_status.load(),
                    (unsigned long long)(port::adpf::GpuHz() / 1000000), (unsigned long long)(port::adpf::GpuMaxHz() / 1000000));
            }
        }
    }
}

namespace port::adpf
{
    void Start()
    {
        static std::once_flag once;
        std::call_once(once, [] {
            void* lib = dlopen("libandroid.so", RTLD_NOW);
            if (lib)
            {
                Sym(lib, s_api.thermalAcquire, "AThermal_acquireManager");
                Sym(lib, s_api.thermalHeadroom, "AThermal_getThermalHeadroom");
                Sym(lib, s_api.thermalStatus, "AThermal_getCurrentThermalStatus");
                if (s_api.thermalAcquire)
                    s_thermal = s_api.thermalAcquire();
                if (s_on)
                {
                    Sym(lib, s_api.getManager, "APerformanceHint_getManager");
                    Sym(lib, s_api.create, "APerformanceHint_createSession");
                    Sym(lib, s_api.update, "APerformanceHint_updateTargetWorkDuration");
                    Sym(lib, s_api.report, "APerformanceHint_reportActualWorkDuration");
                    Sym(lib, s_api.close, "APerformanceHint_closeSession");
                    Sym(lib, s_api.setThreads, "APerformanceHint_setThreads");
                    Sym(lib, s_api.report2, "APerformanceHint_reportActualWorkDuration2");
                    Sym(lib, s_api.workCreate, "AWorkDuration_create");
                    Sym(lib, s_api.workStart, "AWorkDuration_setWorkPeriodStartTimestampNanos");
                    Sym(lib, s_api.workTotal, "AWorkDuration_setActualTotalDurationNanos");
                    Sym(lib, s_api.workCpu, "AWorkDuration_setActualCpuDurationNanos");
                    Sym(lib, s_api.workGpu, "AWorkDuration_setActualGpuDurationNanos");
                    if (!s_api.create || !s_api.update || !s_api.report || !s_api.close)
                        s_api.getManager = nullptr;
                    if (s_api.report2 && s_api.workCreate && s_api.workStart && s_api.workTotal && s_api.workCpu && s_api.workGpu)
                        s_work = s_api.workCreate();
                }
            }
            uint64_t top = ReadU64("/sys/class/kgsl/kgsl-3d0/devfreq/max_freq");
            if (FILE* f = fopen("/sys/class/kgsl/kgsl-3d0/devfreq/available_frequencies", "r"))
            {
                unsigned long long v;
                while (fscanf(f, "%llu", &v) == 1)
                    top = std::max<uint64_t>(top, v);
                fclose(f);
            }
            s_gpuMax.store(top, std::memory_order_relaxed);
            fprintf(stderr, "[adpf] performance hints %s%s; thermal headroom %s; GPU clock %s (top %llu MHz)\n",
                !s_on ? "off (NFSC_ADPF=0)" : s_api.getManager ? "on" : "not on this device", s_work ? " (with the GPU's time)" : "",
                s_thermal ? "read" : "unknown", GpuHz() ? "read" : "unknown", (unsigned long long)(top / 1000000));
            std::thread(Loop).detach();
        });
    }

    void ReportStep(int64_t cpuNs, int64_t gpuNs, int64_t periodNs)
    {
        if (cpuNs <= 0 || periodNs <= 0)
            return;
        s_steps.fetch_add(1, std::memory_order_relaxed);
        s_cpuSum.fetch_add(uint64_t(cpuNs), std::memory_order_relaxed);
        s_gpuSum.fetch_add(uint64_t(std::max<int64_t>(gpuNs, 0)), std::memory_order_relaxed);
        std::lock_guard lock(s_mutex);
        if (!s_session)
            return;
        const int64_t target = int64_t(double(periodNs) * s_share);
        if (std::abs(target - s_target) > s_target / 50)
        {
            s_api.update(s_session, target);
            s_target = target;
        }
        if (std::max(cpuNs, gpuNs) > s_target)
            s_over.fetch_add(1, std::memory_order_relaxed);
        if (s_work && gpuNs > 0)
        {
            const int64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
            s_api.workStart(s_work, std::max<int64_t>(now - periodNs, 1));
            s_api.workTotal(s_work, std::max(cpuNs, gpuNs));
            s_api.workCpu(s_work, cpuNs);
            s_api.workGpu(s_work, gpuNs);
            if (s_api.report2(s_session, s_work) == 0)
                return;
        }
        s_api.report(s_session, cpuNs);
    }

    // cur / min(refShare x top, the cap the system sets now): how much faster (< 1) or slower than at the reference
    // clock the work ran. Under a thermal cap below the reference the cap is the reference: what can't rise won't.
    double CpuClockFactor(double refShare)
    {
        const int cpu = sched_getcpu();
        if (cpu < 0 || cpu >= 64)
            return 0.0;
        static uint64_t top[64] = {};
        char path[96];
        if (!top[cpu])
        {
            snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", cpu);
            top[cpu] = ReadU64(path);
            if (!top[cpu])
                top[cpu] = ~0ull;
        }
        if (top[cpu] == ~0ull)
            return 0.0;
        snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_cur_freq", cpu);
        const uint64_t cur = ReadU64(path);
        snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_max_freq", cpu);
        const uint64_t cap = ReadU64(path);
        double ref = double(top[cpu]) * refShare;
        if (cap && double(cap) < ref)
            ref = double(cap);
        return cur && ref > 0 ? double(cur) / ref : 0.0;
    }

    double GpuClockFactor(double refShare)
    {
        const uint64_t top = GpuMaxHz(), cur = top ? GpuHz() : 0;
        if (!cur)
            return 0.0;
        double ref = double(top) * refShare;
        if (const uint64_t cap = ReadU64("/sys/class/kgsl/kgsl-3d0/devfreq/max_freq"); cap && double(cap) < ref)
            ref = double(cap);
        return double(cur) / ref;
    }

    uint64_t GpuHz()
    {
        return ReadU64("/sys/class/kgsl/kgsl-3d0/devfreq/cur_freq");
    }

    uint64_t GpuMaxHz()
    {
        return s_gpuMax.load(std::memory_order_relaxed);
    }

    float ThermalHeadroom()
    {
        return s_headroom.load(std::memory_order_relaxed);
    }

    int ThermalStatus()
    {
        return s_status.load(std::memory_order_relaxed);
    }
}
#endif
