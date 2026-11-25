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
//   turns. check = the recompiled functions, and on every call of a
//   rewritten leaf (no calls, guest memory only through loads and stores)
//   first the recompiled code and the rewrite each on its own copy of the
//   registers with their guest stores kept aside (an overlay their loads see),
//   compared register by register and store by store; differences logged.
#include <stdafx.h>
#include <game/frame_time.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <atomic>
#include <format>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>
#if defined(__linux__)
#include <dirent.h>
#endif

// 1: the recompiled functions; 2: those, after a check (read on every rewritten function's entry).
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
    // NFSMW_FAST_REGS=check: a run's guest stores, by byte (open addressing; full = the call isn't compared).
    struct Overlay
    {
        static constexpr uint32_t kSize = 4096;
        uint32_t addr[kSize];
        uint8_t value[kSize];
        bool used[kSize] = {};
        uint32_t count = 0;
        bool full = false;
        std::vector<uint32_t> slots;
        void Clear()
        {
            for (uint32_t i : slots)
                used[i] = false;
            slots.clear();
            count = 0;
            full = false;
        }
        int Find(uint32_t a) const
        {
            for (uint32_t i = (a * 2654435761u) >> 20, n = 0; n < kSize; i = (i + 1) & (kSize - 1), n++)
            {
                if (!used[i])
                    return -1 - int(i);
                if (addr[i] == a)
                    return int(i);
            }
            return -1 - int(kSize);
        }
        void Put(uint32_t a, uint8_t v)
        {
            int k = Find(a);
            if (k >= 0)
            {
                value[k] = v;
                return;
            }
            uint32_t i = uint32_t(-1 - k);
            if (i >= kSize || count >= kSize / 2)
            {
                full = true;
                return;
            }
            used[i] = true;
            addr[i] = a;
            value[i] = v;
            slots.push_back(i);
            count++;
        }
    };
    thread_local Overlay* t_overlay;
    thread_local Overlay t_ovA, t_ovB;

    struct CheckStats
    {
        std::atomic<uint64_t> calls{ 0 }, skipped{ 0 }, differences{ 0 }, logged{ 0 };
    };
    CheckStats s_check;
    std::mutex s_checkMutex;
    std::unordered_map<uint32_t, uint64_t> s_checkedFunctions;

    // The first register field that differs ("" when none).
    std::string DiffContext(const PPCContext& a, const PPCContext& b)
    {
#define SB_CK_R(n) if (a.n.u64 != b.n.u64) return std::format(#n " {:016X} / {:016X}", a.n.u64, b.n.u64);
        SB_CK_R(r0) SB_CK_R(r1) SB_CK_R(r2) SB_CK_R(r3) SB_CK_R(r4) SB_CK_R(r5) SB_CK_R(r6) SB_CK_R(r7)
        SB_CK_R(r8) SB_CK_R(r9) SB_CK_R(r10) SB_CK_R(r11) SB_CK_R(r12) SB_CK_R(r13) SB_CK_R(r14) SB_CK_R(r15)
        SB_CK_R(r16) SB_CK_R(r17) SB_CK_R(r18) SB_CK_R(r19) SB_CK_R(r20) SB_CK_R(r21) SB_CK_R(r22) SB_CK_R(r23)
        SB_CK_R(r24) SB_CK_R(r25) SB_CK_R(r26) SB_CK_R(r27) SB_CK_R(r28) SB_CK_R(r29) SB_CK_R(r30) SB_CK_R(r31)
        SB_CK_R(f0) SB_CK_R(f1) SB_CK_R(f2) SB_CK_R(f3) SB_CK_R(f4) SB_CK_R(f5) SB_CK_R(f6) SB_CK_R(f7)
        SB_CK_R(f8) SB_CK_R(f9) SB_CK_R(f10) SB_CK_R(f11) SB_CK_R(f12) SB_CK_R(f13) SB_CK_R(f14) SB_CK_R(f15)
        SB_CK_R(f16) SB_CK_R(f17) SB_CK_R(f18) SB_CK_R(f19) SB_CK_R(f20) SB_CK_R(f21) SB_CK_R(f22) SB_CK_R(f23)
        SB_CK_R(f24) SB_CK_R(f25) SB_CK_R(f26) SB_CK_R(f27) SB_CK_R(f28) SB_CK_R(f29) SB_CK_R(f30) SB_CK_R(f31)
        SB_CK_R(ctr) SB_CK_R(reserved)
#undef SB_CK_R
        const PPCVRegister* va = &a.v0;
        const PPCVRegister* vb = &b.v0;
        for (int i = 0; i < 128; i++)
            if (memcmp(va[i].u8, vb[i].u8, 16) != 0)
                return std::format("v{}", i);
        const PPCCRRegister* ca = &a.cr0;
        const PPCCRRegister* cb = &b.cr0;
        for (int i = 0; i < 8; i++)
            if (ca[i].lt != cb[i].lt || ca[i].gt != cb[i].gt || ca[i].eq != cb[i].eq || ca[i].so != cb[i].so)
                return std::format("cr{} {}{}{}{} / {}{}{}{}", i, ca[i].lt, ca[i].gt, ca[i].eq, ca[i].so, cb[i].lt, cb[i].gt, cb[i].eq, cb[i].so);
        if (a.xer.so != b.xer.so || a.xer.ov != b.xer.ov || a.xer.ca != b.xer.ca)
            return "xer";
        if (a.lr != b.lr)
            return std::format("lr {:X} / {:X}", a.lr, b.lr);
        if (a.msr != b.msr)
            return "msr";
        if (a.fpscr.csr != b.fpscr.csr)
            return "fpscr";
        return {};
    }

    std::string DiffOverlays(const Overlay& a, const Overlay& b)
    {
        for (uint32_t i : a.slots)
        {
            int k = b.Find(a.addr[i]);
            if (k < 0)
                return std::format("store to {:08X} only in the recompiled run", a.addr[i]);
            if (b.value[k] != a.value[i])
                return std::format("store to {:08X}: {:02X} / {:02X}", a.addr[i], a.value[i], b.value[k]);
        }
        for (uint32_t i : b.slots)
            if (a.Find(b.addr[i]) < 0)
                return std::format("store to {:08X} only in the rewrite", b.addr[i]);
        return {};
    }
}

extern "C" uint64_t SbCkLoad(uint8_t* base, uint32_t address, int size)
{
    uint64_t v = 0;
    for (int i = 0; i < size; i++)
    {
        uint32_t a = address + uint32_t(i);
        int k = t_overlay ? t_overlay->Find(a) : -1;
        v = (v << 8) | (k >= 0 ? t_overlay->value[k] : base[a]);
    }
    return v;
}

extern "C" void SbCkStore(uint8_t* base, uint32_t address, uint64_t value, int size)
{
    (void)base;
    for (int i = 0; i < size; i++)
        t_overlay->Put(address + uint32_t(i), uint8_t(value >> (8 * (size - 1 - i))));
}

// The recompiled code (helpers inlined) and the rewrite of a leaf, each on its own copy of ctx with its stores in an
// overlay, compared; then the recompiled function for real (the game goes on with its result).
extern "C" void SbFastCheck(PPCContext& ctx, uint8_t* base, PPCFunc* fast, PPCFunc* orig, PPCFunc* real, uint32_t guest)
{
    static thread_local PPCContext a, b;
    a = ctx;
    b = ctx;
    uint32_t csr = ctx.fpscr.getcsr();
    t_ovA.Clear();
    t_overlay = &t_ovA;
    orig(a, base);
    ctx.fpscr.setcsr(csr);
    t_ovB.Clear();
    t_overlay = &t_ovB;
    fast(b, base);
    ctx.fpscr.setcsr(csr);
    t_overlay = nullptr;
    if (t_ovA.full || t_ovB.full)
        s_check.skipped++;
    else
    {
        s_check.calls++;
        std::string d = DiffContext(a, b);
        if (d.empty())
            d = DiffOverlays(t_ovA, t_ovB);
        if (!d.empty())
        {
            s_check.differences++;
            if (s_check.logged++ < 40)
                fprintf(stderr, "[fastregs] check: sub_%08X differs: %s (r3 %08X r4 %08X r5 %08X)\n", guest, d.c_str(),
                    ctx.r3.u32, ctx.r4.u32, ctx.r5.u32);
        }
        std::lock_guard lock(s_checkMutex);
        s_checkedFunctions[guest]++;
    }
    real(ctx, base);
}

namespace
{
    enum class Mode
    {
        On,
        Off,
        Alt,
        Check
    };

    Mode ReadMode()
    {
        const char* v = std::getenv("NFSMW_FAST_REGS");
        if (v && strcmp(v, "0") == 0)
            return Mode::Off;
        if (v && strcmp(v, "alt") == 0)
            return Mode::Alt;
        if (v && strcmp(v, "check") == 0)
            return Mode::Check;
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

    void LogCheck()
    {
        std::lock_guard lock(s_checkMutex);
        fprintf(stderr, "[fastregs] check: %llu calls compared in %zu functions, %llu differences, %llu skipped (over 2048 bytes stored)\n",
            (unsigned long long)s_check.calls.load(), s_checkedFunctions.size(), (unsigned long long)s_check.differences.load(),
            (unsigned long long)s_check.skipped.load());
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
            if (mode == Mode::Check)
            {
                LogCheck();
                continue;
            }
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
        g_sbFastRegsOff = mode == Mode::Off ? 1 : mode == Mode::Check ? 2 : 0;
        const char* log = std::getenv("NFSMW_FAST_REGS_LOG");
        if (mode == Mode::Alt || mode == Mode::Check || (log && log[0] == '1'))
        {
            double period = 10.0;
            if (const char* p = std::getenv("NFSMW_FAST_REGS_PERIOD"))
                period = std::max(1.0, atof(p));
            std::thread(Loop, mode, mode == Mode::Alt ? period : 10.0).detach();
        }
        return true;
    }();
}
