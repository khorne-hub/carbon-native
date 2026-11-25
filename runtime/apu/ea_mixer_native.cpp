// SpeedBreaker runtime. GPL-3.0-or-later (see COPYING).
//
// NFS: Carbon: EA SND's mixer kernels done natively (C++, NEON on arm64).
//
// The game's sound thread spends most of a phone core mixing (the Moto g06
// in free roam: 520-770 ms of CPU a second), ~80% of it in EA's recompiled
// DSP code: small loops over 256-sample blocks (gain, mix into a bus, linear
// resampling, lattice/biquad/one-pole filters, PCM16 and EA-XA ADPCM to
// float, the final interleave and clamp, memcpy) and the loops around them.
// Recompiled, every guest register lives in the context and every
// load/store is a volatile byte-swapped access, so a loop of 4 PPC
// instructions per sample costs 40-50 host ones. Here each of those kernels
// is written again from what it computes, with the guest's buffers read and
// written in place; where a kernel calls the game (a voice's source, the
// mix function, the ops of EA's parameter program), it calls the game's own
// code with the registers its code passes.
//
// The same result: each kernel rounds as the recompiled code does
// (single-precision PPC ops are float ops; fmadds/fnmsubs in double, then
// rounded to float, as the recompiler emits them; VMX ops flush denormals),
// except the recurrent filters and the decoders, which by default round
// fmadds/fnmsubs once in single precision as the console's FPU does (see
// s_fmaSingle). A kernel that meets something it doesn't handle
// (overlapping buffers, odd sizes, misaligned VMX data) runs the recompiled
// function instead.
//
// NFSMW_NATIVE_MIXER: 1 (default) native; 0 the recompiled code;
//   check = run both on the same input (native first, then the game's on
//   the restored buffers; the double rounding), keep the game's result and
//   log any difference; alt = native and recompiled in turns of 5 s.
// NFSMW_MIXER_FMA=double: every kernel bit for bit as the recompiled code.
// NFSMW_NATIVE_MIXER_SKIP=<kernel>,...: those stay recompiled (by name or
//   address, e.g. mixadd or 826CD708).
// NFSMW_MIXER_WORK=1: every 5 s the sound thread's work (CPU time in its two
//   work functions, without its waits), native and recompiled apart (alt).
// NFSMW_MIXER_STATS=1: also calls and time per kernel (costly: two clock
//   reads a call) and the counts of the parameter program's ops.
#include <stdafx.h>

#ifdef SB_GAME_CARBON
#include <report/report.h>
#include <cpu/indirect.h>
#include <cctype>
#include <cmath>
#if defined(__aarch64__) || defined(_M_ARM64)
#include <arm_neon.h>
#define EA_NEON 1
#endif

extern "C" PPC_FUNC(__imp__sub_826CD708);
extern "C" PPC_FUNC(__imp__sub_826AA250);
extern "C" PPC_FUNC(__imp__sub_826C6818);
extern "C" PPC_FUNC(__imp__sub_826CD360);
extern "C" PPC_FUNC(__imp__sub_826BE968);
extern "C" PPC_FUNC(__imp__sub_826BE9A0);
extern "C" PPC_FUNC(__imp__sub_826CE528);
extern "C" PPC_FUNC(__imp__sub_82943000);
extern "C" PPC_FUNC(__imp__sub_8279C050);
extern "C" PPC_FUNC(__imp__sub_826CB010);
extern "C" PPC_FUNC(__imp__sub_826D1408);
extern "C" PPC_FUNC(__imp__sub_826B3CF8);
extern "C" PPC_FUNC(__imp__sub_826B3F00);
extern "C" PPC_FUNC(__imp__sub_826CC858);
extern "C" PPC_FUNC(__imp__sub_826C89E8);

extern "C" PPC_FUNC(__imp__sub_826A7EA0);
extern "C" PPC_FUNC(__imp__sub_822B6910);
extern "C" PPC_FUNC(__imp__sub_826D0F90);
extern "C" PPC_FUNC(__imp__sub_826D14B0);
extern "C" PPC_FUNC(__imp__sub_826B54E0);
extern "C" PPC_FUNC(__imp__sub_826AE8F0);
extern "C" PPC_FUNC(__imp__sub_826CE578);
namespace
{
    // ---- guest memory (big-endian), plain accesses ----
    inline uint32_t LdU32(const uint8_t* base, uint32_t a)
    {
        uint32_t v;
        memcpy(&v, base + a, 4);
        return __builtin_bswap32(v);
    }
    inline uint32_t LdU16(const uint8_t* base, uint32_t a)
    {
        uint16_t v;
        memcpy(&v, base + a, 2);
        return __builtin_bswap16(v);
    }
    inline float LdF(const uint8_t* base, uint32_t a) { return std::bit_cast<float>(LdU32(base, a)); }
    inline void StU32(uint8_t* base, uint32_t a, uint32_t v)
    {
        v = __builtin_bswap32(v);
        memcpy(base + a, &v, 4);
    }
    inline void StF(uint8_t* base, uint32_t a, float f) { StU32(base, a, std::bit_cast<uint32_t>(f)); }

    // The recompiler's fmadds / fnmsubs: computed in double, rounded to float.
    inline float Fmadds(double a, double c, double b) { return float(std::fma(a, c, b)); }   // a*c + b
    inline float Fnmsubs(double a, double c, double b) { return float(-std::fma(a, c, -b)); } // -(a*c - b)
    // The console's own rounding (one fused single-precision step), for the
    // filters whose every sample waits on the last one (NFSMW_MIXER_FMA=single):
    // the recompiler's double step costs two conversions in that chain.
    template<class C>
    inline float Madd(C a, C c, C b)
    {
        if constexpr (std::is_same_v<C, float>)
            return std::fma(a, c, b);
        else
            return float(std::fma(a, c, b));
    }
    template<class C>
    inline float Nmsub(C a, C c, C b)
    {
        if constexpr (std::is_same_v<C, float>)
            return -std::fma(a, c, -b);
        else
            return float(-std::fma(a, c, -b));
    }

    // [a, a+na) and [b, b+nb) share a byte (guest addresses, no wrap).
    inline bool Overlap(uint32_t a, uint32_t na, uint32_t b, uint32_t nb)
    {
        return uint64_t(a) < uint64_t(b) + nb && uint64_t(b) < uint64_t(a) + na;
    }

    struct Range
    {
        uint32_t addr, size;
    };

    enum class Mode
    {
        Off,
        On,
        Check,
        Alt
    };

    Mode ReadMode()
    {
        const char* v = std::getenv("NFSMW_NATIVE_MIXER");
        if (v == nullptr || v[0] == '\0' || strcmp(v, "1") == 0)
            return Mode::On;
        if (strcmp(v, "0") == 0)
            return Mode::Off;
        if (strcmp(v, "check") == 0)
            return Mode::Check;
        if (strcmp(v, "alt") == 0)
            return Mode::Alt;
        return Mode::On;
    }
    const Mode s_mode = ReadMode();
    const bool s_stats = [] {
        const char* v = std::getenv("NFSMW_MIXER_STATS");
        return v && v[0] == '1';
    }();
    // NFSMW_MIXER_WORK=1: only the sound thread's work (two clock reads a block), not every kernel's calls.
    const bool s_work = [] {
        const char* v = std::getenv("NFSMW_MIXER_WORK");
        return (v && v[0] == '1') || s_stats;
    }();
    // The recurrent filters (lattice2, biquad, one-pole) and the ADPCM
    // decoders round fmadds/fnmsubs once in single precision by default, as
    // the console's FPU does (fused, one rounding): every sample waits on the
    // last one, and the recompiler's way (in double, then to float) costs two
    // conversions in that chain (2-4x slower). They differ from the
    // recompiled code only where its double rounding lands on a float tie
    // (an ulp, a few times in a billion) and in the sign of an exact zero.
    // NFSMW_MIXER_FMA=double: as the recompiled code, bit for bit (check mode
    // always compares that way).
    const bool s_fmaSingle = [] {
        const char* v = std::getenv("NFSMW_MIXER_FMA");
        return !(v && strcmp(v, "double") == 0) && s_mode != Mode::Check;
    }();
    inline bool FloatExact(std::initializer_list<double> values)
    {
        for (double d : values)
            if (double(float(d)) != d && !std::isnan(d))
                return false;
        return true;
    }

    using NativeFn = bool (*)(PPCContext&, uint8_t*);
    using RangesFn = int (*)(PPCContext&, uint8_t*, Range*);  // the bytes it may write; -1: don't check this call

    // What to compare after a call in check mode, besides the written bytes.
    enum : uint32_t
    {
        kOutR3 = 1,
        kOutF1 = 2
    };

    struct Kernel
    {
        const char* name;
        uint32_t addr;
        PPCFunc* original;
        NativeFn native;
        RangesFn ranges;
        uint32_t outRegs;
        bool enabled = true;
        std::atomic<uint64_t> callsNative{ 0 }, callsOriginal{ 0 }, fallbacks{ 0 };
        std::atomic<uint64_t> nsNative{ 0 }, nsOriginal{ 0 };
        std::atomic<uint64_t> checked{ 0 }, mismatches{ 0 }, mismatchWords{ 0 };
        double maxDiff = 0;
        int reported = 0;
    };

    inline uint64_t NowNs()
    {
        return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
    }

    void MaybeLog();

    // NFSMW_MIXER_STATS: the sound thread's real work, apart from its waits (its CPU time in ms/s also counts
    // the waits, which spin): thread CPU time inside sub_826AA250 (the voices) and sub_826C6818 (a mixer block),
    // the outermost call only, split by whether the native kernels were on when it started.
    std::atomic<uint64_t> s_workNative{ 0 }, s_workOriginal{ 0 }, s_workNativeWall{ 0 }, s_workOriginalWall{ 0 };
    thread_local int t_workDepth = 0;
    inline uint64_t ThreadCpuNs()
    {
#ifdef CLOCK_THREAD_CPUTIME_ID
        timespec ts;
        clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
        return uint64_t(ts.tv_sec) * 1000000000ull + uint64_t(ts.tv_nsec);
#else
        return 0;
#endif
    }
    bool NativeNow();
    void Timed(PPCFunc* f, PPCContext& ctx, uint8_t* base);

    // In check mode: per thread scratch for the saved bytes.
    struct CheckScratch
    {
        std::vector<uint8_t> before, native;
    };
    thread_local CheckScratch t_check;

    void RunChecked(Kernel& k, PPCContext& ctx, uint8_t* base)
    {
        if (k.ranges == nullptr)
        {
            // Calls the game's code in the middle (can't run twice): native only.
            if (!k.native(ctx, base))
                k.original(ctx, base);
            return;
        }
        Range r[6];
        const int n = k.ranges(ctx, base, r);
        size_t total = 0;
        for (int i = 0; i < n; i++)
            total += r[i].size;
        if (n < 0 || total > (8u << 20))
        {
            k.original(ctx, base);
            return;
        }
        auto& s = t_check;
        s.before.resize(total);
        s.native.resize(total);
        size_t o = 0;
        for (int i = 0; i < n; i++)
        {
            memcpy(s.before.data() + o, base + r[i].addr, r[i].size);
            o += r[i].size;
        }
        const PPCContext entry = ctx;
        if (!k.native(ctx, base))
        {
            k.fallbacks.fetch_add(1, std::memory_order_relaxed);
            ctx = entry;
            ctx.fpscr.setcsr(ctx.fpscr.csr);
            k.original(ctx, base);
            return;
        }
        const uint64_t nr3 = ctx.r3.u64;
        const uint64_t nf1 = ctx.f1.u64;
        o = 0;
        for (int i = 0; i < n; i++)
        {
            memcpy(s.native.data() + o, base + r[i].addr, r[i].size);
            memcpy(base + r[i].addr, s.before.data() + o, r[i].size);
            o += r[i].size;
        }
        ctx = entry;
        ctx.fpscr.setcsr(ctx.fpscr.csr);
        k.original(ctx, base);
        k.checked.fetch_add(1, std::memory_order_relaxed);
        // Compare, word by word (the kernels write 32-bit words; memcpy bytes).
        uint64_t words = 0;
        double maxDiff = 0;
        uint32_t firstAddr = 0, firstGame = 0, firstNative = 0;
        o = 0;
        for (int i = 0; i < n; i++)
        {
            const uint8_t* g = base + r[i].addr;
            const uint8_t* nv = s.native.data() + o;
            if (memcmp(g, nv, r[i].size) != 0)
            {
                for (uint32_t b = 0; b + 4 <= r[i].size; b += 4)
                {
                    uint32_t gw, nw;
                    memcpy(&gw, g + b, 4);
                    memcpy(&nw, nv + b, 4);
                    if (gw == nw)
                        continue;
                    gw = __builtin_bswap32(gw);
                    nw = __builtin_bswap32(nw);
                    if (words++ == 0)
                    {
                        firstAddr = r[i].addr + b;
                        firstGame = gw;
                        firstNative = nw;
                    }
                    const double d = std::fabs(double(std::bit_cast<float>(gw)) - double(std::bit_cast<float>(nw)));
                    if (d > maxDiff || std::isnan(d))
                        maxDiff = std::isnan(d) ? 1e30 : d;
                }
                if (r[i].size & 3)
                    words += memcmp(g + (r[i].size & ~3u), nv + (r[i].size & ~3u), r[i].size & 3) != 0;
            }
            o += r[i].size;
        }
        bool regs = true;
        if ((k.outRegs & kOutR3) && ctx.r3.u64 != nr3)
            regs = false;
        if ((k.outRegs & kOutF1) && ctx.f1.u64 != nf1)
            regs = false;
        if (words || !regs)
        {
            k.mismatches.fetch_add(1, std::memory_order_relaxed);
            k.mismatchWords.fetch_add(words, std::memory_order_relaxed);
            if (maxDiff > k.maxDiff)
                k.maxDiff = maxDiff;
            if (k.reported < 8)
            {
                k.reported++;
                fprintf(stderr, "[mixer] check %s (%08X): %llu word(s) differ (first at %08X: game %08X %g, native %08X %g, max diff %g)%s; "
                    "regs r3 %llX/%llX f1 %g/%g\n", k.name, k.addr, (unsigned long long)words, firstAddr, firstGame,
                    double(std::bit_cast<float>(firstGame)), firstNative, double(std::bit_cast<float>(firstNative)), maxDiff,
                    regs ? "" : ", return registers differ", (unsigned long long)ctx.r3.u64, (unsigned long long)nr3,
                    ctx.f1.f64, std::bit_cast<double>(nf1));
            }
        }
    }

    uint64_t NowNs();
    void Timed(PPCFunc* f, PPCContext& ctx, uint8_t* base)
    {
        if (!s_work || t_workDepth++ > 0)
        {
            f(ctx, base);
            if (s_work)
                t_workDepth--;
            return;
        }
        const bool native = s_mode != Mode::Off && NativeNow();
        const uint64_t c0 = ThreadCpuNs(), w0 = NowNs();
        f(ctx, base);
        const uint64_t c = ThreadCpuNs() - c0, w = NowNs() - w0;
        (native ? s_workNative : s_workOriginal).fetch_add(c, std::memory_order_relaxed);
        (native ? s_workNativeWall : s_workOriginalWall).fetch_add(w, std::memory_order_relaxed);
        t_workDepth--;
        static uint64_t lastLog = 0;
        if (!s_stats && w0 - lastLog >= 5000000000ull)
        {
            if (lastLog != 0)
            {
                const double secs = double(w0 - lastLog) * 1e-9;
                const uint64_t wn = s_workNative.exchange(0), wo = s_workOriginal.exchange(0);
                const uint64_t wnw = s_workNativeWall.exchange(0), wow = s_workOriginalWall.exchange(0);
                fprintf(stderr, "[mixer] sound thread work: %.1f ms/s CPU (%.1f wall) with native kernels, %.1f ms/s CPU (%.1f wall) recompiled\n",
                    wn * 1e-6 / secs, wnw * 1e-6 / secs, wo * 1e-6 / secs, wow * 1e-6 / secs);
            }
            lastLog = w0;
        }
        if (s_stats)
            MaybeLog();
    }

    bool NativeNow()
    {
        if (s_mode != Mode::Alt)
            return s_mode == Mode::On;
        static thread_local uint32_t calls = 0;
        static thread_local bool native = false;
        if ((calls++ & 1023) == 0)
            native = (uint64_t(report::SessionSeconds()) / 5) & 1;
        return native;
    }

    void Run(Kernel& k, PPCContext& ctx, uint8_t* base)
    {
        if (!k.enabled || s_mode == Mode::Off)
        {
            if (s_stats)
            {
                const uint64_t t0 = NowNs();
                k.original(ctx, base);
                k.nsOriginal.fetch_add(NowNs() - t0, std::memory_order_relaxed);
                k.callsOriginal.fetch_add(1, std::memory_order_relaxed);
                MaybeLog();
            }
            else
                k.original(ctx, base);
            return;
        }
        if (s_mode == Mode::Check)
        {
            RunChecked(k, ctx, base);
            MaybeLog();
            return;
        }
        const bool native = NativeNow();
        if (!s_stats)
        {
            if (!native || !k.native(ctx, base))
                k.original(ctx, base);
            return;
        }
        const uint64_t t0 = NowNs();
        if (native && k.native(ctx, base))
        {
            k.nsNative.fetch_add(NowNs() - t0, std::memory_order_relaxed);
            k.callsNative.fetch_add(1, std::memory_order_relaxed);
        }
        else
        {
            if (native)
                k.fallbacks.fetch_add(1, std::memory_order_relaxed);
            k.original(ctx, base);
            k.nsOriginal.fetch_add(NowNs() - t0, std::memory_order_relaxed);
            k.callsOriginal.fetch_add(1, std::memory_order_relaxed);
        }
        MaybeLog();
    }

    // =====================================================================
    // The kernels. Register names are the guest's (the recompiled code's
    // arguments); every one returns false to leave the call to the game's
    // code.
    // =====================================================================

#ifdef EA_NEON
    inline float32x4_t LdF4(const uint8_t* base, uint32_t a)
    {
        return vreinterpretq_f32_u8(vrev32q_u8(vld1q_u8(base + a)));
    }
    inline void StF4(uint8_t* base, uint32_t a, float32x4_t v)
    {
        vst1q_u8(base + a, vrev32q_u8(vreinterpretq_u8_f32(v)));
    }
#endif

#ifdef EA_NEON
    // out[i] = fmadds(in[i], g, out[i]) for 4 samples, rounded as the recompiler does (double fma, then float).
    inline float32x4_t Fmadds4(float32x4_t x, float64x2_t g, float32x4_t o)
    {
        const float64x2_t lo = vfmaq_f64(vcvt_f64_f32(vget_low_f32(o)), vcvt_f64_f32(vget_low_f32(x)), g);
        const float64x2_t hi = vfmaq_f64(vcvt_high_f64_f32(o), vcvt_high_f64_f32(x), g);
        return vcvt_high_f32_f64(vcvt_f32_f64(lo), hi);
    }
#endif
    // Scalar mix-add (fmadds a sample at a time), in place or apart.
    inline void MixAddRun(uint8_t* base, uint32_t out, uint32_t in, uint32_t bytes, double g)
    {
        uint32_t b = 0;
#ifdef EA_NEON
        const float64x2_t gv = vdupq_n_f64(g);
        for (; b + 16 <= bytes; b += 16)
            StF4(base, out + b, Fmadds4(LdF4(base, in + b), gv, LdF4(base, out + b)));
#endif
        for (; b < bytes; b += 4)
            StF(base, out + b, Fmadds(LdF(base, in + b), g, LdF(base, out + b)));
    }

    // sub_826CD708: out[i] += in[i] * gain. r3 out, r4 in, r6 count, f1 gain.
    // VMX when both are 128-byte aligned and the count is a multiple of 64
    // (vmulfp then vaddfp, denormals flushed, the gain as a float); else
    // fmadds a sample at a time.
    bool MixAdd(PPCContext& ctx, uint8_t* base)
    {
        const uint32_t out = ctx.r3.u32, in = ctx.r4.u32;
        const int32_t n = ctx.r6.s32;
        if (n <= 0 || n > (1 << 20))
            return false;
        const uint32_t bytes = uint32_t(n) * 4;
        if (out != in && Overlap(out, bytes, in, bytes))
            return false;
        if (((out | in) & 127) == 0 && (n & 63) == 0)
        {
            ctx.fpscr.disableFlushMode();
            const float g = float(ctx.f1.f64);
            ctx.fpscr.enableFlushMode();
#ifdef EA_NEON
            const float32x4_t gv = vdupq_n_f32(g);
            for (uint32_t b = 0; b < bytes; b += 32)
            {
                const float32x4_t x0 = LdF4(base, in + b), x1 = LdF4(base, in + b + 16);
                const float32x4_t o0 = LdF4(base, out + b), o1 = LdF4(base, out + b + 16);
                StF4(base, out + b, vaddq_f32(vmulq_f32(gv, x0), o0));
                StF4(base, out + b + 16, vaddq_f32(vmulq_f32(gv, x1), o1));
            }
#else
            for (uint32_t b = 0; b < bytes; b += 4)
            {
                const float m = g * LdF(base, in + b);
                StF(base, out + b, m + LdF(base, out + b));
            }
#endif
            return true;
        }
        ctx.fpscr.disableFlushMode();
        MixAddRun(base, out, in, bytes, ctx.f1.f64);
        return true;
    }
    int MixAddRanges(PPCContext& ctx, uint8_t*, Range* r)
    {
        const int32_t n = ctx.r6.s32;
        if (n <= 0 || n > (1 << 20))
            return -1;
        r[0] = { ctx.r3.u32, uint32_t(n) * 4 };
        return 1;
    }

    // sub_826CD360: out[i] = in[i] * gain. r3 out, r4 in, r6 count, f1 gain.
    // The same two paths as MixAdd (the VMX one zeroes each 128-byte line of
    // out with dcbzl before writing all of it).
    bool Scale(PPCContext& ctx, uint8_t* base)
    {
        const uint32_t out = ctx.r3.u32, in = ctx.r4.u32;
        const int32_t n = ctx.r6.s32;
        if (n <= 0 || n > (1 << 20))
            return false;
        const uint32_t bytes = uint32_t(n) * 4;
        if (out != in && Overlap(out, bytes, in, bytes))
            return false;
        if (((out | in) & 127) == 0 && (n & 63) == 0)
        {
            ctx.fpscr.disableFlushMode();
            const float g = float(ctx.f1.f64);
            ctx.fpscr.enableFlushMode();
#ifdef EA_NEON
            const float32x4_t gv = vdupq_n_f32(g);
            for (uint32_t b = 0; b < bytes; b += 32)
            {
                const float32x4_t x0 = LdF4(base, in + b), x1 = LdF4(base, in + b + 16);
                StF4(base, out + b, vmulq_f32(gv, x0));
                StF4(base, out + b + 16, vmulq_f32(gv, x1));
            }
#else
            for (uint32_t b = 0; b < bytes; b += 4)
                StF(base, out + b, g * LdF(base, in + b));
#endif
            ctx.r3.u64 = out + bytes;
            return true;
        }
        ctx.fpscr.disableFlushMode();
        const double g = ctx.f1.f64;
        for (uint32_t b = 0; b < bytes; b += 4)
            StF(base, out + b, float(double(LdF(base, in + b)) * g));
        return true;
    }

    // sub_826BE968: out[i] += in[i] * gain, a sample at a time (fmadds).
    // r3 count, r5 in, r6 out, f1 gain.
    bool MixAddScalar(PPCContext& ctx, uint8_t* base)
    {
        const int32_t n = ctx.r3.s32;
        const uint32_t in = ctx.r5.u32, out = ctx.r6.u32;
        if (n > (1 << 20))
            return false;
        if (n <= 0)
            return true;
        const uint32_t bytes = uint32_t(n) * 4;
        if (out != in && Overlap(out, bytes, in, bytes))
            return false;
        ctx.fpscr.disableFlushMode();
        MixAddRun(base, out, in, bytes, ctx.f1.f64);
        return true;
    }
    int MixAddScalarRanges(PPCContext& ctx, uint8_t*, Range* r)
    {
        const int32_t n = ctx.r3.s32;
        if (n > (1 << 20))
            return -1;
        r[0] = { ctx.r6.u32, uint32_t(std::max(n, 0)) * 4 };
        return 1;
    }

    // sub_826BE9A0: 16-bit PCM (big-endian) to float, no scaling.
    // r3 count, r4 in, r5 out.
    bool Pcm16(PPCContext& ctx, uint8_t* base)
    {
        const int32_t n = ctx.r3.s32;
        const uint32_t in = ctx.r4.u32, out = ctx.r5.u32;
        if (n > (1 << 20))
            return false;
        if (n <= 0)
            return true;
        if (Overlap(out, uint32_t(n) * 4, in, uint32_t(n) * 2))
            return false;
        int32_t i = 0;
#ifdef EA_NEON
        for (; i + 8 <= n; i += 8)
        {
            const int16x8_t s = vreinterpretq_s16_u8(vrev16q_u8(vld1q_u8(base + in + uint32_t(i) * 2)));
            StF4(base, out + uint32_t(i) * 4, vcvtq_f32_s32(vmovl_s16(vget_low_s16(s))));
            StF4(base, out + uint32_t(i) * 4 + 16, vcvtq_f32_s32(vmovl_s16(vget_high_s16(s))));
        }
#endif
        for (; i < n; i++)
            StF(base, out + uint32_t(i) * 4, float(int16_t(LdU16(base, in + uint32_t(i) * 2))));
        return true;
    }
    int Pcm16Ranges(PPCContext& ctx, uint8_t*, Range* r)
    {
        const int32_t n = ctx.r3.s32;
        if (n > (1 << 20))
            return -1;
        r[0] = { ctx.r5.u32, uint32_t(std::max(n, 0)) * 4 };
        return 1;
    }

    // sub_826CE528: the final 5.1 mix (256 frames, a global) clamped to
    // [min, max] (both globals): below min -> min, else above max -> max.
    constexpr uint32_t kFinalMix = 0x82C61C00, kFinalMixBytes = 6144;
    constexpr uint32_t kClampMax = 0x8205E220, kClampMin = 0x8205E220 + 532;
    bool Clamp(PPCContext& ctx, uint8_t* base)
    {
        ctx.fpscr.disableFlushMode();
        const float lo = LdF(base, kClampMin), hi = LdF(base, kClampMax);
        uint32_t b = 0;
#ifdef EA_NEON
        const float32x4_t lov = vdupq_n_f32(lo), hiv = vdupq_n_f32(hi);
        for (; b < kFinalMixBytes; b += 16)
        {
            const float32x4_t x = LdF4(base, kFinalMix + b);
            const uint32x4_t below = vcltq_f32(x, lov), above = vcgtq_f32(x, hiv);
            StF4(base, kFinalMix + b, vbslq_f32(below, lov, vbslq_f32(above, hiv, x)));
        }
#endif
        for (; b < kFinalMixBytes; b += 4)
        {
            const float x = LdF(base, kFinalMix + b);
            if (x < lo)
                StF(base, kFinalMix + b, lo);
            else if (x > hi)
                StF(base, kFinalMix + b, hi);
        }
        return true;
    }
    int ClampRanges(PPCContext&, uint8_t*, Range* r)
    {
        r[0] = { kFinalMix, kFinalMixBytes };
        return 1;
    }

    // sub_82943000 and sub_8279C050: the CRT's memcpy (r3 dst, r4 src, r5
    // bytes; returns dst). Overlapping copies stay with the game's code.
    // (sub_82943000 zeroes whole destination lines with dcbzl on long copies, so a long copy onto itself isn't a no-op
    // there: those stay with the game's code.)
    template<uint32_t kSelfMax>
    bool MemcpyT(PPCContext& ctx, uint8_t* base)
    {
        const uint32_t dst = ctx.r3.u32, src = ctx.r4.u32, n = ctx.r5.u32;
        if (n == 0 || (dst == src && n <= kSelfMax))
            return true;  // nothing changes
        if (n > (64u << 20) || uint64_t(dst) + n > 0x100000000ull || uint64_t(src) + n > 0x100000000ull)
            return false;
        if (Overlap(dst, n, src, n))
            return false;
        memcpy(base + dst, base + src, n);  // r3 (dst, as the caller passed it) is what both return
        return true;
    }
    bool Memcpy(PPCContext& ctx, uint8_t* base) { return MemcpyT<64>(ctx, base); }
    bool Memcpy2(PPCContext& ctx, uint8_t* base) { return MemcpyT<0xFFFFFFFFu>(ctx, base); }
    int MemcpyRanges(PPCContext& ctx, uint8_t*, Range* r)
    {
        const uint32_t n = ctx.r5.u32;
        if (n > (8u << 20) || uint64_t(ctx.r3.u32) + n > 0x100000000ull)
            return -1;
        r[0] = { ctx.r3.u32, n };
        return 1;
    }

    // sub_826CB010: linear resampling, 16.16 fixed point. r4 count, r5 the
    // source, r6 out, r7 -> the source index (u32), r8 -> the fraction (the
    // high half of a u32), r9 the step. out = a + (b - a) * (frac * k), k a
    // global (~1/65536); the index and fraction are written back (the
    // fraction as frac << 16).
    constexpr uint32_t kFracScale = 0x820C7E18;
    bool Resample(PPCContext& ctx, uint8_t* base)
    {
        const int32_t n = ctx.r4.s32;
        const uint32_t src = ctx.r5.u32, out = ctx.r6.u32, pPos = ctx.r7.u32, pFrac = ctx.r8.u32;
        const uint32_t step = ctx.r9.u32;
        if (n > (1 << 20))
            return false;
        uint32_t pos = LdU32(base, pPos);
        uint32_t frac = LdU16(base, pFrac);
        if (n > 0)
        {
            const uint32_t bytes = uint32_t(n) * 4;
            // The source span it reads: from pos, at most (n * step) >> 16 + 2 samples on.
            const uint64_t span = ((uint64_t(n) * step + frac) >> 16) + 2;
            if (span > (1u << 22))
                return false;
            const uint32_t srcFirst = src + (pos << 2), srcBytes = uint32_t(span * 4);
            if (Overlap(out, bytes, srcFirst, srcBytes) || Overlap(out, bytes, pPos, 4) || Overlap(out, bytes, pFrac, 4) ||
                Overlap(srcFirst, srcBytes, pPos, 4) || Overlap(srcFirst, srcBytes, pFrac, 4))
                return false;
            ctx.fpscr.disableFlushMode();
            const float k = LdF(base, kFracScale);
            for (uint32_t b = 0; b < bytes; b += 4)
            {
                const uint32_t addr = src + (pos << 2);
                const float a = LdF(base, addr), c = LdF(base, addr + 4);
                const float t = float(frac) * k;
                const uint32_t next = frac + step;
                pos += next >> 16;
                frac = next & 0xFFFF;
                StF(base, out + b, Fmadds(c - a, t, a));
            }
        }
        StU32(base, pPos, pos);
        StU32(base, pFrac, frac << 16);
        return true;
    }
    int ResampleRanges(PPCContext& ctx, uint8_t*, Range* r)
    {
        const int32_t n = ctx.r4.s32;
        if (n > (1 << 20))
            return -1;
        r[0] = { ctx.r6.u32, uint32_t(std::max(n, 0)) * 4 };
        r[1] = { ctx.r7.u32, 4 };
        r[2] = { ctx.r8.u32, 4 };
        return 3;
    }

    // sub_826D1408: the same resampling with the step split in two registers
    // (r8 low half << 16 | r9 high half) and the fraction kept in the low
    // half of *r7 while it runs. r3 count, r4 source, r5 out, r6 -> index,
    // r7 -> fraction. Leaves r3 = the step.
    bool Resample2(PPCContext& ctx, uint8_t* base)
    {
        const int32_t n = ctx.r3.s32;
        const uint32_t src = ctx.r4.u32, out = ctx.r5.u32, pPos = ctx.r6.u32, pFrac = ctx.r7.u32;
        const uint32_t step = ((ctx.r8.u32 << 16) & 0xFFFF0000u) | ((ctx.r9.u32 >> 16) & 0xFFFFu);
        if (n > (1 << 20))
            return false;
        uint32_t frac = LdU16(base, pFrac);
        uint32_t pos = LdU32(base, pPos);
        if (n > 0)
        {
            const uint32_t bytes = uint32_t(n) * 4;
            const uint64_t span = ((uint64_t(n) * step + frac) >> 16) + 2;
            if (span > (1u << 22))
                return false;
            const uint32_t srcFirst = src + (pos << 2), srcBytes = uint32_t(span * 4);
            if (Overlap(out, bytes, srcFirst, srcBytes) || Overlap(out, bytes, pPos, 4) || Overlap(out, bytes, pFrac, 4) ||
                Overlap(pPos, 4, pFrac, 4) || Overlap(srcFirst, srcBytes, pPos, 4) || Overlap(srcFirst, srcBytes, pFrac, 4))
                return false;
            ctx.fpscr.disableFlushMode();
            const float k = LdF(base, kFracScale);
            for (uint32_t b = 0; b < bytes; b += 4)
            {
                const uint32_t addr = src + (pos << 2);
                const float a = LdF(base, addr), c = LdF(base, addr + 4);
                const float t = float(frac) * k;
                StF(base, out + b, Fmadds(c - a, t, a));
                const uint32_t next = frac + step;
                pos += next >> 16;
                frac = next & 0xFFFF;
            }
            StU32(base, pPos, pos);
        }
        StU32(base, pFrac, frac << 16);
        ctx.r3.u64 = step;
        return true;
    }
    int Resample2Ranges(PPCContext& ctx, uint8_t*, Range* r)
    {
        const int32_t n = ctx.r3.s32;
        if (n > (1 << 20))
            return -1;
        r[0] = { ctx.r5.u32, uint32_t(std::max(n, 0)) * 4 };
        r[1] = { ctx.r6.u32, 4 };
        r[2] = { ctx.r7.u32, 4 };
        return 3;
    }

    // Four buffers of `bytes` each, pairwise apart.
    inline bool Apart(uint32_t bytes, std::initializer_list<uint32_t> bufs)
    {
        for (auto a = bufs.begin(); a != bufs.end(); ++a)
            for (auto b = a + 1; b != bufs.end(); ++b)
                if (Overlap(*a, bytes, *b, bytes))
                    return false;
        return true;
    }

    // sub_826B3CF8: a lattice stage over a block. r3 count, r6 in, r7 s, r8 t,
    // r9 out, r10 mode (0: out =, else out +=), f1 c1, f2 c2. With
    // flush(x) = (x + 1e-18) - 1e-18 (a global), for each sample:
    //   s = flush(s); t = flush(in - s * c1); out (=|+=) (t * c1 + s) * c2
    // (written back to s and t too). Needs the four buffers apart.
    constexpr uint32_t kDenormGuard = 0x820C7F28;
    bool Lattice(PPCContext& ctx, uint8_t* base)
    {
        const int32_t n = ctx.r3.s32;
        const uint32_t in = ctx.r6.u32, s = ctx.r7.u32, t = ctx.r8.u32, out = ctx.r9.u32;
        const bool add = ctx.r10.u32 != 0;
        if (n > (1 << 20))
            return false;
        if (n <= 0)
            return true;
        const uint32_t bytes = uint32_t(n) * 4;
        if (!Apart(bytes, { in, s, t, out }))
            return false;
        ctx.fpscr.disableFlushMode();
        const float k = LdF(base, kDenormGuard);
        const double c1 = ctx.f1.f64, c2 = ctx.f2.f64;
        uint32_t b0 = 0;
#ifdef EA_NEON
        // Four at a time: the double steps in two float64x2 halves, each rounded to float as the scalar code does
        // (the negation after the rounding, so a zero keeps the game's sign).
        {
            const float32x4_t kv = vdupq_n_f32(k);
            const float64x2_t c1v = vdupq_n_f64(c1), c2v = vdupq_n_f64(c2);
            auto lo = [](float32x4_t v) { return vcvt_f64_f32(vget_low_f32(v)); };
            auto hi = [](float32x4_t v) { return vcvt_high_f64_f32(v); };
            auto narrow = [](float64x2_t l, float64x2_t h) { return vcvt_high_f32_f64(vcvt_f32_f64(l), h); };
            for (; b0 + 16 <= bytes; b0 += 16)
            {
                const float32x4_t sv = vsubq_f32(vaddq_f32(LdF4(base, s + b0), kv), kv);
                StF4(base, s + b0, sv);
                const float32x4_t inv = LdF4(base, in + b0);
                float32x4_t m = narrow(vfmaq_f64(vnegq_f64(lo(inv)), lo(sv), c1v), vfmaq_f64(vnegq_f64(hi(inv)), hi(sv), c1v));
                __asm__("" : "+w"(m));  // keep the negation after the rounding
                const float32x4_t tv = vsubq_f32(vaddq_f32(vnegq_f32(m), kv), kv);
                StF4(base, t + b0, tv);
                const float32x4_t u = narrow(vfmaq_f64(lo(sv), lo(tv), c1v), vfmaq_f64(hi(sv), hi(tv), c1v));
                if (add)
                {
                    const float32x4_t o = LdF4(base, out + b0);
                    StF4(base, out + b0, narrow(vfmaq_f64(lo(o), lo(u), c2v), vfmaq_f64(hi(o), hi(u), c2v)));
                }
                else
                    StF4(base, out + b0, narrow(vmulq_f64(lo(u), c2v), vmulq_f64(hi(u), c2v)));
            }
        }
#endif
        for (uint32_t b = b0; b < bytes; b += 4)
        {
            const float sv = (LdF(base, s + b) + k) - k;
            StF(base, s + b, sv);
            const float tv = (Fnmsubs(sv, c1, LdF(base, in + b)) + k) - k;
            StF(base, t + b, tv);
            const float u = Fmadds(tv, c1, sv);
            if (add)
                StF(base, out + b, Fmadds(u, c2, LdF(base, out + b)));
            else
                StF(base, out + b, float(double(u) * c2));
        }
        ctx.r3.u64 = 0;
        return true;
    }
    int LatticeRanges(PPCContext& ctx, uint8_t*, Range* r)
    {
        const int32_t n = ctx.r3.s32;
        if (n > (1 << 20))
            return -1;
        const uint32_t bytes = uint32_t(std::max(n, 0)) * 4;
        r[0] = { ctx.r7.u32, bytes };
        r[1] = { ctx.r8.u32, bytes };
        r[2] = { ctx.r9.u32, bytes };
        return 3;
    }

    // sub_826B3F00: a two-coefficient lattice with its state in f5, then a
    // one-zero filter. r3 count, r9 in, r10 x (n + 1 samples: x[0] is the
    // last block's), f1-f4 c1-c4, f5 state; on the caller's stack: +84 y,
    // +92 out, +100 mode (0: out =, else out +=). For each sample:
    //   state = (in - state * c1) - x[i+1] * c2  -> y[i]
    //   out (=|+=) (x[i] * c3 + x[i+1]) * c4
    // Returns the state in f1.
    template<class C>
    bool Lattice2T(PPCContext& ctx, uint8_t* base)
    {
        const int32_t n = ctx.r3.s32;
        const uint32_t sp = ctx.r1.u32;
        const uint32_t in = ctx.r9.u32, x = ctx.r10.u32;
        const uint32_t y = LdU32(base, sp + 84), out = LdU32(base, sp + 92);
        const bool add = LdU32(base, sp + 100) != 0;
        if (n > (1 << 20))
            return false;
        C state = C(ctx.f5.f64);
        if (n > 0)
        {
            const uint32_t bytes = uint32_t(n) * 4;
            if (!Apart(bytes, { in, y, out }) || Overlap(x, bytes + 4, in, bytes) || Overlap(x, bytes + 4, y, bytes) ||
                Overlap(x, bytes + 4, out, bytes))
                return false;
            ctx.fpscr.disableFlushMode();
            const C c1 = C(ctx.f1.f64), c2 = C(ctx.f2.f64), c3 = C(ctx.f3.f64), c4 = C(ctx.f4.f64);
            float x0 = LdF(base, x);
            for (uint32_t b = 0; b < bytes; b += 4)
            {
                const float x1 = LdF(base, x + b + 4);
                float st = Nmsub<C>(state, c1, LdF(base, in + b));
                st = Nmsub<C>(x1, c2, st);
                StF(base, y + b, st);
                state = st;
                const float z = Madd<C>(x0, c3, x1);
                if (add)
                    StF(base, out + b, Madd<C>(z, c4, LdF(base, out + b)));
                else
                    StF(base, out + b, float(double(z) * c4));
                x0 = x1;
            }
        }
        ctx.f1.f64 = state;
        return true;
    }
    bool Lattice2(PPCContext& ctx, uint8_t* base)
    {
        if (s_fmaSingle && FloatExact({ ctx.f1.f64, ctx.f2.f64, ctx.f3.f64, ctx.f4.f64, ctx.f5.f64 }))
            return Lattice2T<float>(ctx, base);
        return Lattice2T<double>(ctx, base);
    }
    int Lattice2Ranges(PPCContext& ctx, uint8_t* base, Range* r)
    {
        const int32_t n = ctx.r3.s32;
        if (n > (1 << 20))
            return -1;
        const uint32_t bytes = uint32_t(std::max(n, 0)) * 4;
        r[0] = { LdU32(base, ctx.r1.u32 + 84), bytes };
        r[1] = { LdU32(base, ctx.r1.u32 + 92), bytes };
        return 2;
    }

    // sub_826CC858: a biquad over the channels of a bus, 256 samples each.
    // r3 the state (per channel c: x[-1], x[-2] at +8c, y[-1], y[-2] at
    // +48+8c), r4 the bus (+0x3000C -> the input buffer, +0x30010 -> the
    // output one; each: +4 the data, +14 the stride per channel in floats),
    // r5 the coefficients (a1, a2, b0, b1, b2), r6 the channel count. Then
    // keeps the last two samples of each channel and swaps the two buffers.
    // From the third sample on, 1e-18 is added before the feedback terms
    // (the game's guard against denormals).
    constexpr uint32_t kBusIn = 0x3000C, kBusOut = 0x30010;
    struct BiquadArgs
    {
        uint32_t state, coefs, nch, inDesc, outDesc, in, inStride, out, outStride;
    };
    bool BiquadSetup(PPCContext& ctx, uint8_t* base, BiquadArgs& a)
    {
        a.state = ctx.r3.u32;
        a.coefs = ctx.r5.u32;
        a.nch = ctx.r6.u32;
        if (a.nch > 6)
            return false;  // more and a channel's x state would run into the y state
        a.inDesc = LdU32(base, ctx.r4.u32 + kBusIn);
        a.outDesc = LdU32(base, ctx.r4.u32 + kBusOut);
        a.in = LdU32(base, a.inDesc + 4);
        a.inStride = LdU16(base, a.inDesc + 14) * 4;
        a.out = LdU32(base, a.outDesc + 4);
        a.outStride = LdU16(base, a.outDesc + 14) * 4;
        return true;
    }
    template<class C>
    bool BiquadT(PPCContext& ctx, uint8_t* base)
    {
        BiquadArgs a;
        if (!BiquadSetup(ctx, base, a))
            return false;
        const uint32_t pIn = ctx.r4.u32 + kBusIn, pOut = ctx.r4.u32 + kBusOut;
        if (a.nch != 0)
        {
            const uint32_t inSpan = a.inStride * (a.nch - 1) + 1024, outSpan = a.outStride * (a.nch - 1) + 1024;
            const uint32_t stateSpan = 48 + 8 * a.nch;
            if (Overlap(a.in, inSpan, a.out, outSpan) || Overlap(a.state, stateSpan, a.out, outSpan) ||
                Overlap(a.state, stateSpan, a.in, inSpan) || Overlap(a.coefs, 20, a.out, outSpan) ||
                Overlap(a.coefs, 20, a.state, stateSpan) || Overlap(pIn, 8, a.out, outSpan) || Overlap(pIn, 8, a.state, stateSpan))
                return false;
            if (a.outStride < 1024 && a.nch > 1)
                return false;  // channels that share samples
            ctx.fpscr.disableFlushMode();
            const C a1 = LdF(base, a.coefs), a2 = LdF(base, a.coefs + 4), b0 = LdF(base, a.coefs + 8),
                b1 = LdF(base, a.coefs + 12), b2 = LdF(base, a.coefs + 16);
            const float k = LdF(base, kDenormGuard);
            for (uint32_t c = 0; c < a.nch; c++)
            {
                const uint32_t x = a.in + a.inStride * c, y = a.out + a.outStride * c;
                const uint32_t st = a.state + 8 * c;
                const float xm1 = LdF(base, st), xm2 = LdF(base, st + 4);
                const float ym1 = LdF(base, st + 48), ym2 = LdF(base, st + 52);
                const float x0 = LdF(base, x), x1 = LdF(base, x + 4);
                float f = float(b0 * x0);
                f = Madd<C>(xm2, b2, f);
                f = Madd<C>(xm1, b1, f);
                f = Nmsub<C>(ym1, a1, f);
                const float y0 = Nmsub<C>(ym2, a2, f);
                f = float(double(xm1) * b2);
                f = Madd<C>(x1, b0, f);
                f = Madd<C>(b1, x0, f);
                f = Nmsub<C>(a1, y0, f);
                const float y1 = Nmsub<C>(ym1, a2, f);
                StF(base, y, y0);
                StF(base, y + 4, y1);
                float p2 = x0, p1 = x1, q2 = y0, q1 = y1;
                for (uint32_t b = 8; b < 1024; b += 4)
                {
                    const float xv = LdF(base, x + b);
                    float g = float(double(p2) * b2);
                    g = Madd<C>(p1, b1, g);
                    g = Madd<C>(xv, b0, g);
                    g = g + k;
                    g = Nmsub<C>(q1, a1, g);
                    g = Nmsub<C>(q2, a2, g);
                    StF(base, y + b, g);
                    p2 = p1;
                    p1 = xv;
                    q2 = q1;
                    q1 = g;
                }
            }
            for (uint32_t c = 0; c < a.nch; c++)
            {
                const uint32_t x = a.in + a.inStride * c, y = a.out + a.outStride * c;
                const uint32_t st = a.state + 8 * c;
                StU32(base, st + 4, LdU32(base, x + 1016));
                StU32(base, st, LdU32(base, x + 1020));
                StU32(base, st + 52, LdU32(base, y + 1016));
                StU32(base, st + 48, LdU32(base, y + 1020));
            }
        }
        StU32(base, pIn, a.outDesc);
        StU32(base, pOut, a.inDesc);
        return true;
    }
    bool Biquad(PPCContext& ctx, uint8_t* base)
    {
        return s_fmaSingle ? BiquadT<float>(ctx, base) : BiquadT<double>(ctx, base);
    }
    int BiquadRanges(PPCContext& ctx, uint8_t* base, Range* r)
    {
        BiquadArgs a;
        if (!BiquadSetup(ctx, base, a))
            return -1;
        int n = 0;
        r[n++] = { ctx.r4.u32 + kBusIn, 8 };
        if (a.nch)
        {
            r[n++] = { a.state, 48 + 8 * a.nch };
            r[n++] = { a.out, a.outStride * (a.nch - 1) + 1024 };
        }
        return n;
    }

    // sub_826C89E8: a one-pole smoother, y = y * a + in * b (y, a, b at r3 +
    // 28/32/36), written to out too. r3 the object, r4 count, r5 in, r6 out.
    // With a source at r3 + 8 it first calls it (its first word, with r5 =
    // out, r6 = in, r7 the byte at r3 + 26) and filters only if that returns
    // > 0. Returns the count, or the source's result when it's <= 0.
    template<class C>
    bool OnePoleT(PPCContext& ctx, uint8_t* base)
    {
        const uint32_t obj = ctx.r3.u32, in = ctx.r5.u32, out = ctx.r6.u32;
        const int32_t n = ctx.r4.s32;
        if (n > (1 << 20))
            return false;
        const uint32_t bytes = uint32_t(std::max(n, 0)) * 4;
        const uint32_t st = obj + 28;
        if (n > 0 && (Overlap(st, 12, out, bytes) || Overlap(st, 12, in, bytes) || (in != out && Overlap(in, bytes, out, bytes))))
            return false;
        const uint64_t count = ctx.r4.u64, lr = ctx.lr;
        const uint32_t source = LdU32(base, obj + 8);
        if (source != 0)
        {
            const uint32_t r1 = ctx.r1.u32;
            ctx.r3.u64 = source;
            ctx.r5.u64 = out;
            ctx.r6.u64 = in;
            ctx.r7.u64 = base[obj + 26];
            ctx.r1.u64 = r1 - 128;
            ctx.lr = 0x826C8A2C;
            PPCCallIndirect(ctx, base, LdU32(base, source));
            ctx.r1.u64 = r1;
            ctx.lr = lr;
            if (ctx.r3.s32 <= 0)
                return true;
        }
        if (n > 0)
        {
            ctx.fpscr.disableFlushMode();
            float y = LdF(base, st);
            const float ca = LdF(base, st + 4);
            const C cb = LdF(base, st + 8);
            for (uint32_t b = 0; b < bytes; b += 4)
            {
                y = Madd<C>(LdF(base, in + b), cb, ca * y);
                StF(base, out + b, y);
            }
            StF(base, st, y);
        }
        ctx.r3.u64 = count;
        return true;
    }
    bool OnePole(PPCContext& ctx, uint8_t* base)
    {
        return s_fmaSingle ? OnePoleT<float>(ctx, base) : OnePoleT<double>(ctx, base);
    }
    int OnePoleRanges(PPCContext& ctx, uint8_t* base, Range* r)
    {
        const int32_t n = ctx.r4.s32;
        if (n > (1 << 20) || LdU32(base, ctx.r3.u32 + 8) != 0)
            return -1;  // a source can't run twice
        r[0] = { ctx.r3.u32 + 28, 4 };
        r[1] = { ctx.r6.u32, uint32_t(std::max(n, 0)) * 4 };
        return 2;
    }

    // sub_826A7EA0: EA's little program runner (the voices' parameter
    // graph): r3 the program, r4 the frame. Each step: an op number (a byte;
    // 255 ends), called through the game's table at 0x82B69EC8 with r3 = the
    // frame, then the byte after it says how many (from, to) word pairs
    // follow: frame[to] = from == -1 ? the op's result : frame[from]; then a
    // word to move the frame by. The ops stay the game's code; this is the
    // loop around them (it ran ~6% of the sound thread recompiled), with the
    // registers the ops see set as the game's loop has them.
    constexpr uint32_t kOpTable = 0x82B69EC8;
    constexpr uint32_t kOpZero = 0x8205E0D0, kOpHalf = 0x820639DC;

    // The busiest of the program's ops (~60% of its ~130 thousand a second in free roam), done here instead of
    // calling them: r3 is the frame (f), the result goes back in r3. false: not one of these (or the table no longer
    // points at the game's own), call it.
    bool InlineOp(uint32_t target, uint64_t frame, PPCContext& ctx, uint8_t* base)
    {
        const uint32_t f = uint32_t(frame);
        switch (target)
        {
        case 0x826A6488:  // op 10: frame[20] against two ranges, with a latch at +16 (and +17 = "just entered")
        {
            const int32_t v = int32_t(LdU32(base, f + 20));
            if (v >= int32_t(LdU32(base, f)) && v <= int32_t(LdU32(base, f + 4)))
            {
                if (base[f + 16] == 0)
                {
                    base[f + 16] = 1;
                    base[f + 17] = 1;
                    ctx.r3.u64 = 1;
                    return true;
                }
            }
            else if (v >= int32_t(LdU32(base, f + 8)) && v <= int32_t(LdU32(base, f + 12)))
                base[f + 16] = 0;
            base[f + 17] = 0;
            ctx.r3.u64 = 0;
            return true;
        }
        case 0x826A6AE8:  // op 17: the word at f + 4 * (i + 1) for 1 <= i = frame[4] <= the byte at f, else 0
        {
            const int32_t i = int32_t(LdU32(base, f + 4));
            ctx.r3.u64 = (i <= 0 || i > int32_t(base[f])) ? 0 : LdU32(base, f + ((uint32_t(i + 1) << 2) & 0xFFFFFFFCu));
            return true;
        }
        case 0x826A6D60:  // op 36: frame[0] + frame[1] (64-bit, as the game's add leaves it)
            ctx.r3.u64 = uint64_t(LdU32(base, f + 4)) + uint64_t(LdU32(base, f));
            return true;
        case 0x826A6CB8:  // op 35: round(frame[0] (float) * frame[2] * frame[1]) half away from zero, fctiwz
        {
            ctx.fpscr.disableFlushMode();
            const float a = float(double(int32_t(LdU32(base, f + 8))));
            const float b = float(double(int32_t(LdU32(base, f + 4))));
            float x = (a * b) * LdF(base, f);
            const float half = LdF(base, kOpHalf);
            x = x < LdF(base, kOpZero) ? x - half : x + half;
            const double d = x;
            const int32_t r = d > 2147483647.0 ? INT32_MAX : !(d > -2147483649.0) ? INT32_MIN : int32_t(d);
            ctx.r3.u64 = uint32_t(r);
            return true;
        }
        }
        return false;
    }
    std::atomic<uint64_t> s_opCalls[256];
    bool Interp(PPCContext& ctx, uint8_t* base)
    {
        uint64_t pc = ctx.r3.u64;
        if (base[uint32_t(pc)] == 255)
            return true;
        const uint64_t r29 = ctx.r29.u64, r30 = ctx.r30.u64, r31 = ctx.r31.u64, lr = ctx.lr;
        uint64_t frame = ctx.r4.u64;
        const uint32_t sp = ctx.r1.u32 - 112;
        StU32(base, sp, ctx.r1.u32);  // the back chain, as stwu leaves it
        ctx.r1.u32 = sp;
        ctx.r29.s64 = int64_t(-2101936128) - 24888;  // the table, as the game's lis/addi make it
        while (true)
        {
            const uint32_t op = base[uint32_t(pc)];
            if (s_stats)
                s_opCalls[op].fetch_add(1, std::memory_order_relaxed);
            const uint32_t target = LdU32(base, kOpTable + op * 4);
            ctx.r3.u64 = frame;
            ctx.r30.u64 = frame;
            ctx.r31.u64 = pc;
            ctx.r11.u64 = target;
            ctx.ctr.u64 = target;
            ctx.lr = 0x826A7EE0;
            if (!InlineOp(target, frame, ctx, base))
                PPCCallIndirect(ctx, base, target);
            const uint32_t f = uint32_t(frame);
            uint64_t p = pc + 4;
            for (uint32_t i = 0; i < base[uint32_t(pc) + 1]; i++, p += 8)
            {
                const uint32_t from = LdU32(base, uint32_t(p)), to = LdU32(base, uint32_t(p) + 4);
                StU32(base, to + f, from == 0xFFFFFFFFu ? ctx.r3.u32 : LdU32(base, from + f));
            }
            pc = p + 4;
            frame = uint64_t(LdU32(base, uint32_t(p))) + frame;
            if (base[uint32_t(pc)] == 255)
                break;
        }
        ctx.r1.u32 = sp + 112;
        ctx.r29.u64 = r29;
        ctx.r30.u64 = r30;
        ctx.r31.u64 = r31;
        ctx.lr = lr;
        return true;
    }

    // EA's XA ADPCM: each sample = v + s[-1] * c1 + s[-2] * c2, v from the
    // game's table of shifted nibbles (16 floats per shift), c1/c2 from its
    // coefficient tables, both picked by the frame's header. The two
    // products go in in the order the game's (unrolled) code has them.
    template<class C>
    inline float XaStep(bool c1First, float s1, float s2, C c1, C c2, float v)
    {
        return c1First ? Madd<C>(s2, c2, Madd<C>(s1, c1, v)) : Madd<C>(s1, c1, Madd<C>(s2, c2, v));
    }

    // sub_822B6910: one 19-byte block of 32 samples (EA's XAS layout): r3 the
    // decoder, r4 the block number. The data at [r3 + 36] + 19 * block; the
    // first two samples are in the header (12 bits + the shift/coefficient
    // nibbles), then 15 bytes of nibbles (high first). Floats to r3 + 48,
    // then as 16-bit PCM (saturated, truncated) to r3 + 176; r3 + 44 = the
    // block number.
    constexpr uint32_t kXasCoef1 = 0x82B78BC4, kXasCoef2 = 0x82B78BD4, kXasValues = 0x82B78BE8;
    template<class C>
    bool XasBlockT(PPCContext& ctx, uint8_t* base)
    {
        const uint32_t obj = ctx.r3.u32;
        const uint32_t data = LdU32(base, obj + 36) + uint32_t(ctx.r4.u64 * 19);
        if (((obj + 48) & 15) != 0 || Overlap(data, 19, obj + 44, 196))
            return false;  // the game converts with aligned vector loads
        StU32(base, obj + 44, ctx.r4.u32);
        const uint8_t* b = base + data;
        ctx.fpscr.disableFlushMode();
        float s[32];
        s[0] = float(int32_t(uint32_t(int32_t(int8_t(b[1]))) << 8) + int32_t(b[0] & 0xF0));
        s[1] = float(int32_t(uint32_t(int32_t(int8_t(b[3]))) << 8) + int32_t(b[2] & 0xF0));
        const uint32_t ci = (b[0] & 0x0F) * 4;
        const C c1 = LdF(base, kXasCoef1 + ci), c2 = LdF(base, kXasCoef2 + ci);
        const uint32_t vt = kXasValues + (b[2] & 0x0F) * 64;
        float v[16];
        for (int i = 0; i < 16; i++)
            v[i] = LdF(base, vt + i * 4);
        // Which product goes in first, sample by sample in a group of ten (five bytes).
        float s1 = s[1], s2 = s[0];
        int j = 2;
        auto step = [&](bool c1First, uint32_t nib) {
            const float x = XaStep<C>(c1First, s1, s2, c1, c2, v[nib]);
            s[j++] = x;
            s2 = s1;
            s1 = x;
        };
        for (int g = 0; g < 3; g++)
        {
            const uint8_t* q = b + 4 + 5 * g;
            step(false, q[0] >> 4);
            step(false, q[0] & 15);
            step(true, q[1] >> 4);
            step(false, q[1] & 15);
            step(true, q[2] >> 4);
            step(false, q[2] & 15);
            step(false, q[3] >> 4);
            step(true, q[3] & 15);
            step(false, q[4] >> 4);
            step(true, q[4] & 15);
        }
        for (int j = 0; j < 32; j++)
            StF(base, obj + 48 + j * 4, s[j]);
#ifdef EA_NEON
        ctx.fpscr.enableFlushModeUnconditional();
        for (int j = 0; j < 32; j += 8)
        {
            const int16x8_t v = vcombine_s16(vqmovn_s32(vcvtq_s32_f32(vld1q_f32(s + j))), vqmovn_s32(vcvtq_s32_f32(vld1q_f32(s + j + 4))));
            vst1q_u8(base + obj + 176 + j * 2, vrev16q_u8(vreinterpretq_u8_s16(v)));
        }
#else
        for (int j = 0; j < 32; j++)
        {
            const float x = s[j];
            int32_t i = std::isnan(x) ? 0 : x >= 2147483648.0f ? INT32_MAX : x <= -2147483648.0f ? INT32_MIN : int32_t(x);
            i = std::clamp(i, -32768, 32767);
            const uint16_t be = __builtin_bswap16(uint16_t(int16_t(i)));
            memcpy(base + obj + 176 + j * 2, &be, 2);
        }
#endif
        return true;
    }
    bool XasBlock(PPCContext& ctx, uint8_t* base)
    {
        return s_fmaSingle ? XasBlockT<float>(ctx, base) : XasBlockT<double>(ctx, base);
    }
    int XasBlockRanges(PPCContext& ctx, uint8_t*, Range* r)
    {
        r[0] = { ctx.r3.u32 + 44, 196 };
        return 1;
    }

    // sub_826D0F90: EA's XA frames (1 header byte + 14 bytes = 28 samples),
    // decoded in place after the last two samples. r3 the decoder: +0 the
    // samples left, +4/+8 the last two samples, +12 the data, +16 the output.
    // The history goes to the two floats before the output first; each frame
    // takes 28 off the count and keeps its last two samples. A frame whose
    // header is 0xEE (raw samples) is left to the game's code (the whole call).
    constexpr uint32_t kXaCoef1 = 0x82B67FD4, kXaCoef2 = 0x82B67FE4, kXaValues = 0x82B67FF8;
    template<class C>
    bool XaFramesT(PPCContext& ctx, uint8_t* base)
    {
        const uint32_t obj = ctx.r3.u32;
        const int32_t count = int32_t(LdU32(base, obj));
        const uint32_t data = LdU32(base, obj + 12), out = LdU32(base, obj + 16);
        const uint32_t frames = count > 0 ? uint32_t(count + 27) / 28 : 0;
        if (count > (1 << 22))
            return false;
        for (uint32_t f = 0; f < frames; f++)
            if (base[data + 15 * f] == 0xEE)
                return false;
        if (Overlap(out - 8, 8 + frames * 112, data, frames * 15) || Overlap(out - 8, 8 + frames * 112, obj, 20) ||
            Overlap(data, frames * 15, obj, 20))
            return false;
        ctx.fpscr.disableFlushMode();
        float s2 = LdF(base, obj + 8), s1 = LdF(base, obj + 4);
        StF(base, out - 8, s2);
        StF(base, out - 4, s1);
        uint32_t o = out;
        for (uint32_t f = 0; f < frames; f++)
        {
            const uint8_t* b = base + data + 15 * f;
            const uint32_t ci = (b[0] >> 4) * 4;
            const C c1 = LdF(base, kXaCoef1 + ci), c2 = LdF(base, kXaCoef2 + ci);
            const uint32_t vt = kXaValues + (b[0] & 0x0F) * 64;
            float v[16];
            for (int i = 0; i < 16; i++)
                v[i] = LdF(base, vt + i * 4);
            for (int i = 1; i <= 14; i++, o += 8)
            {
                const float hi = Madd<C>(s1, c1, Madd<C>(s2, c2, v[b[i] >> 4]));
                const float lo = Madd<C>(hi, c1, Madd<C>(s1, c2, v[b[i] & 0x0F]));
                StF(base, o, hi);
                StF(base, o + 4, lo);
                s2 = hi;
                s1 = lo;
            }
        }
        if (frames)
        {
            StU32(base, obj, uint32_t(count - int32_t(frames) * 28));
            StF(base, obj + 4, s1);
            StF(base, obj + 8, s2);
            StU32(base, obj + 12, data + frames * 15);
            StU32(base, obj + 16, o);
        }
        return true;
    }
    bool XaFrames(PPCContext& ctx, uint8_t* base)
    {
        return s_fmaSingle ? XaFramesT<float>(ctx, base) : XaFramesT<double>(ctx, base);
    }
    int XaFramesRanges(PPCContext& ctx, uint8_t* base, Range* r)
    {
        const uint32_t obj = ctx.r3.u32;
        const int32_t count = int32_t(LdU32(base, obj));
        if (count > (1 << 22))
            return -1;
        const uint32_t frames = count > 0 ? uint32_t(count + 27) / 28 : 0;
        r[0] = { obj, 20 };
        r[1] = { LdU32(base, obj + 16) - 8, 8 + frames * 112 };
        return 2;
    }

    // sub_826D14B0: out = in * gain over a 256-sample block (r3 out, r4 in),
    // the gain going from f1 by f2 a sample over the first 64 samples, then
    // held at f1 + 64 * f2. VMX: lanes start at f1, f1 + f2, f1 + 2 f2,
    // f1 + 3 f2 and each group of four adds k * 4 f2 (k from the game's
    // tables of 1..8, vmaddfp unfused), denormals flushed. Needs out on a
    // 128-byte line (the game zeroes each line with dcbzl) and in on 16.
    constexpr uint32_t kRampK1 = 0x8204EC64, kRampK2 = 0x82062C1C, kRampK3 = 0x8205E224, kRampK4 = 0x8206398C;
    constexpr uint32_t kRampTable = 0x820BC030;  // 8 vectors: 1..8
    bool RampGain(PPCContext& ctx, uint8_t* base)
    {
        const uint32_t out = ctx.r3.u32, in = ctx.r4.u32;
        if ((out & 127) != 0 || (in & 15) != 0 || (out != in && Overlap(out, 1024, in, 1024)))
            return false;
        ctx.fpscr.disableFlushMode();
        const double f1 = ctx.f1.f64, f2 = ctx.f2.f64;
        const float held = float(std::fma(f2, double(LdF(base, kRampK1)), f1));
        const float step = float(f2 * double(LdF(base, kRampK2)));
        float lanes[4] = { float(f1), float(f1 + f2), float(std::fma(f2, double(LdF(base, kRampK3)), f1)),
            float(std::fma(f2, double(LdF(base, kRampK4)), f1)) };
        ctx.fpscr.enableFlushMode();
#ifdef EA_NEON
        float32x4_t v0 = vld1q_f32(lanes);
        const float32x4_t st = vdupq_n_f32(step);
        float32x4_t t[8];
        for (int j = 0; j < 8; j++)
            t[j] = LdF4(base, kRampTable + 16 * j);
        for (uint32_t k = 0; k < 256; k += 128)
        {
            float32x4_t x[8];
            for (int j = 0; j < 8; j++)
                x[j] = LdF4(base, in + k + 16 * j);
            StF4(base, out + k, vmulq_f32(v0, x[0]));
            for (int j = 1; j < 8; j++)
                StF4(base, out + k + 16 * j, vmulq_f32(vaddq_f32(vmulq_f32(t[j - 1], st), v0), x[j]));
            v0 = vaddq_f32(vmulq_f32(t[7], st), v0);
        }
        const float32x4_t hv = vdupq_n_f32(held);
        for (uint32_t b = 256; b < 1024; b += 16)
            StF4(base, out + b, vmulq_f32(hv, LdF4(base, in + b)));
#else
        float g[4] = { lanes[0], lanes[1], lanes[2], lanes[3] };
        for (uint32_t k = 0; k < 256; k += 128)
        {
            float x[32];
            for (int i = 0; i < 32; i++)
                x[i] = LdF(base, in + k + 4 * i);
            for (int j = 0; j < 8; j++)
                for (int l = 0; l < 4; l++)
                {
                    const float gain = j == 0 ? g[l] : LdF(base, kRampTable + 16 * (j - 1) + 4 * l) * step + g[l];
                    StF(base, out + k + 16 * j + 4 * l, gain * x[4 * j + l]);
                }
            for (int l = 0; l < 4; l++)
                g[l] = LdF(base, kRampTable + 16 * 7 + 4 * l) * step + g[l];
        }
        for (uint32_t b = 256; b < 1024; b += 4)
            StF(base, out + b, held * LdF(base, in + b));
#endif
        return true;
    }
    int RampGainRanges(PPCContext& ctx, uint8_t*, Range* r)
    {
        r[0] = { ctx.r3.u32, 1024 };
        return 1;
    }

    // sub_826B54E0: 16-bit PCM (a ring buffer) to float planes, x 2^-15.
    // r4 out (left), r5 the right plane (stereo), r6 the ring, r7 a byte
    // offset into it (even), r8 the channels (1: mono, else interleaved
    // stereo), r9 samples (frames) from ring + offset, r10 then from the ring's
    // start. VMX for blocks of 16 samples (32 frames in stereo), vcfsx exact;
    // the rest a sample at a time (x the global 2^-15). Before writing, the
    // game zeroes 32 bytes every 128 of the left plane with dcbz when it's on
    // a 128-byte line (in stereo further than the left plane reaches): done
    // the same. The ring's start must be on 16 bytes (aligned loads there).
    constexpr uint32_t kPcmScale = 0x820C7F24;
    struct PlanesArgs
    {
        uint32_t outL, outR, ring, src, n1, n2, total, zeroCount, zeroSpan;
        bool stereo;
    };
    bool PlanesSetup(PPCContext& ctx, PlanesArgs& a)
    {
        a.outL = ctx.r4.u32;
        a.outR = ctx.r5.u32;
        a.ring = ctx.r6.u32;
        a.src = a.ring + uint32_t((ctx.r7.s32 >> 1) << 1);
        a.stereo = ctx.r8.s32 != 1;
        if (ctx.r9.s32 < 0 || ctx.r10.s32 < 0 || ctx.r9.s32 > (1 << 16) || ctx.r10.s32 > (1 << 16))
            return false;
        a.n1 = ctx.r9.u32;
        a.n2 = ctx.r10.u32;
        a.total = a.n1 + a.n2;
        const uint32_t per = a.stereo ? 16 : 32;
        a.zeroCount = (a.outL & 127) == 0 && a.total >= per ? a.total / per : 0;
        a.zeroSpan = a.zeroCount ? 128 * (a.zeroCount - 1) + 32 : 0;
        return true;
    }
    bool Planes(PPCContext& ctx, uint8_t* base)
    {
        PlanesArgs a;
        if (!PlanesSetup(ctx, a))
            return false;
        const uint32_t ch = a.stereo ? 2 : 1;
        const uint32_t blk = a.stereo ? 32 : 16;
        if (a.n2 >= blk && (a.ring & 15) != 0)
            return false;
        const uint32_t outBytes = std::max(a.total * 4, a.zeroSpan);
        if (Overlap(a.outL, outBytes, a.src, a.n1 * 2 * ch) || Overlap(a.outL, outBytes, a.ring, a.n2 * 2 * ch) ||
            (a.stereo && (Overlap(a.outR, a.total * 4, a.src, a.n1 * 4) || Overlap(a.outR, a.total * 4, a.ring, a.n2 * 4) ||
                Overlap(a.outR, a.total * 4, a.outL, a.total * 4))))
            return false;
        for (uint32_t k = 0; k < a.zeroCount; k++)
            memset(base + ((a.outL + 128 * k) & ~31u), 0, 32);
        ctx.fpscr.disableFlushMode();
        const float scale = LdF(base, kPcmScale);
        uint32_t oL = a.outL, oR = a.outR;
        auto segment = [&](uint32_t src, uint32_t n) {
            uint32_t i = 0;
            const uint32_t vec = (n / blk) * blk;
#ifdef EA_NEON
            if (!a.stereo)
                for (; i < vec; i += 8, oL += 32)
                {
                    const int16x8_t s = vreinterpretq_s16_u8(vrev16q_u8(vld1q_u8(base + src + i * 2)));
                    StF4(base, oL, vcvtq_n_f32_s32(vmovl_s16(vget_low_s16(s)), 15));
                    StF4(base, oL + 16, vcvtq_n_f32_s32(vmovl_s16(vget_high_s16(s)), 15));
                }
            else
                for (; i < vec; i += 8, oL += 32, oR += 32)
                {
                    const int16x8x2_t s = vld2q_s16((const int16_t*)(base + src + i * 4));
                    const int16x8_t l = vreinterpretq_s16_u8(vrev16q_u8(vreinterpretq_u8_s16(s.val[0])));
                    const int16x8_t r = vreinterpretq_s16_u8(vrev16q_u8(vreinterpretq_u8_s16(s.val[1])));
                    StF4(base, oL, vcvtq_n_f32_s32(vmovl_s16(vget_low_s16(l)), 15));
                    StF4(base, oL + 16, vcvtq_n_f32_s32(vmovl_s16(vget_high_s16(l)), 15));
                    StF4(base, oR, vcvtq_n_f32_s32(vmovl_s16(vget_low_s16(r)), 15));
                    StF4(base, oR + 16, vcvtq_n_f32_s32(vmovl_s16(vget_high_s16(r)), 15));
                }
#else
            for (; i < vec; i++, oL += 4)
            {
                StF(base, oL, float(int16_t(LdU16(base, src + i * 2 * ch))) * (1.0f / 32768.0f));
                if (a.stereo)
                {
                    StF(base, oR, float(int16_t(LdU16(base, src + i * 4 + 2))) * (1.0f / 32768.0f));
                    oR += 4;
                }
            }
#endif
            for (; i < n; i++, oL += 4)
            {
                StF(base, oL, float(int16_t(LdU16(base, src + i * 2 * ch))) * scale);
                if (a.stereo)
                {
                    StF(base, oR, float(int16_t(LdU16(base, src + i * 4 + 2))) * scale);
                    oR += 4;
                }
            }
        };
        segment(a.src, a.n1);
        segment(a.ring, a.n2);
        return true;
    }
    int PlanesRanges(PPCContext& ctx, uint8_t*, Range* r)
    {
        PlanesArgs a;
        if (!PlanesSetup(ctx, a))
            return -1;
        r[0] = { a.outL, std::max(a.total * 4, a.zeroSpan) };
        if (!a.stereo)
            return 1;
        r[1] = { a.outR, a.total * 4 };
        return 2;
    }

    // sub_826AE8F0: one block of EA's mixer (r3 the output channels' buffer
    // pointers, r4 the block's samples). With the mixer's globals (the state at
    // 0x82C61960, the buses at 0x82C61BAC, the bus count at 0x82B69C60): the
    // buses' and channels' buffers cleared/primed (memset, sub_826ADAC0), each
    // playing voice (92-byte records, type 2) pulled from its source and mixed
    // into the channels and buses through the mixer's mix function, the
    // after-mix callback, then every channel copied out and scaled by the
    // master gain (a global, 2^-15 for 16-bit-range buses). The calls are the
    // game's own, with the arguments its code passes; the loops, the copy and
    // the scaling (11% of the sound thread recompiled) are native.
    constexpr uint32_t kMix = 0x82C61960, kMixBuses = 0x82C61BAC, kMixBusCount = 0x82B69C60;
    constexpr uint32_t kMixZero = 0x8205E0D0, kMixMaster = 0x820C8490;
    void CallGuest(PPCContext& ctx, uint8_t* base, uint32_t target, uint32_t lr)
    {
        ctx.lr = lr;
        PPCCallIndirect(ctx, base, target);
    }
    bool MixBlock(PPCContext& ctx, uint8_t* base)
    {
        const uint32_t outs = ctx.r3.u32;
        const uint64_t nReg = ctx.r4.u64;
        const int32_t n = ctx.r4.s32;
        if (n < 0 || n > 4096)
            return false;
        // What the game's code keeps across its calls, as it has it (restored at the end).
        const PPCRegister r19 = ctx.r19, r20 = ctx.r20, r22 = ctx.r22, r23 = ctx.r23, r31 = ctx.r31;
        const uint64_t f31 = ctx.f31.u64, lr = ctx.lr;
        const uint32_t sp = ctx.r1.u32;
        const uint32_t frame = sp - 208;
        StU32(base, frame, sp);  // the back chain
        ctx.r1.u32 = frame;
        ctx.r19.u64 = ctx.r3.u64;
        ctx.r20.u64 = nReg;
        ctx.r22.s64 = int64_t(-2100953088) + 7084;   // lis -32058 (0x82C60000) / addi 7084
        ctx.r23.s64 = int64_t(-2101936128);          // lis -32073
        ctx.r31.s64 = int64_t(-2100953088) + 6496;
        ctx.fpscr.disableFlushMode();
        const float zero = LdF(base, kMixZero);
        ctx.f31.f64 = zero;
        const uint32_t m = kMix;
        const uint32_t bytes = uint32_t(n) * 4;
        // A: the buses with a level of their own.
        {
            const int32_t buses = int32_t(LdU32(base, kMixBusCount));
            const uint32_t busPtrs = LdU32(base, kMixBuses);
            for (int32_t i = 0; i < buses; i++)
            {
                if (LdU32(base, LdU32(base, m + 20) + 4 * i) == 0)
                    continue;
                const uint32_t level = LdU32(base, m + 256) + 4 * i;
                if (LdF(base, level) == zero)
                    continue;
                ctx.r3.u64 = level;
                ctx.r4.u64 = LdU32(base, busPtrs + 4 * i);
                CallGuest(ctx, base, 0x826ADAC0, 0x826AE968);
            }
        }
        // B: the channels cleared, then primed with their own level.
        for (uint32_t c = 0; c < base[m + 9]; c++)
        {
            const uint32_t level = m + 232 + 4 * c;
            ctx.r3.u64 = LdU32(base, level - 24);
            ctx.r4.u64 = 0;
            ctx.r5.u64 = bytes;
            CallGuest(ctx, base, 0x8279C520, 0x826AE99C);
            if (LdF(base, level) != zero)
            {
                ctx.r3.u64 = level;
                ctx.r4.u64 = LdU32(base, level - 24);
                CallGuest(ctx, base, 0x826ADAC0, 0x826AE9B4);
            }
        }
        // C: the voices.
        for (uint32_t v = 0; v < base[m + 8]; v++)
        {
            const uint32_t rec = LdU32(base, m + 260) + 92 * v;
            if (base[rec] != 2)
                continue;
            uint32_t skip = 0;
            uint64_t want = nReg;
            if (base[rec + 1] != 0)
            {
                ctx.r3.u64 = rec;
                CallGuest(ctx, base, 0x826ADE20, 0x826AEA04);
                skip = ctx.r3.u32;
                want = nReg - ctx.r3.u64;
                base[rec + 1] = 0;
            }
            if (uint32_t(want) == 0)
                continue;
            const uint32_t source = LdU32(base, rec + 64);
            ctx.r3.u64 = source;
            ctx.r4.u64 = want;
            ctx.r5.u64 = LdU32(base, m + 176);
            ctx.r6.u64 = LdU32(base, m + 180);
            ctx.r7.u64 = 0;
            ctx.r11.u64 = LdU32(base, source);
            ctx.ctr.u64 = ctx.r11.u64;
            CallGuest(ctx, base, ctx.r11.u32, 0x826AEA44);
            const int32_t got = ctx.r3.s32;
            const uint64_t gotReg = ctx.r3.u64;
            if (got < 0)
            {
                ctx.r3.u64 = v;
                CallGuest(ctx, base, 0x826AE748, 0x826AEA54);
                continue;
            }
            if (got == 0)
                continue;
            StF(base, rec + 60, LdF(base, LdU32(base, m + 180) + 4 * uint32_t(got) - 4));
            for (uint32_t c = 0; c < base[m + 9]; c++)
            {
                const float gain = LdF(base, rec + 28 + 4 * c);
                if (gain == zero)
                    continue;
                ctx.f1.f64 = gain;
                ctx.r3.u64 = gotReg;
                ctx.r5.u64 = LdU32(base, m + 180);
                ctx.r6.u64 = LdU32(base, m + 208 + 4 * c) + 4 * skip;
                ctx.r11.u64 = LdU32(base, m + 264);
                ctx.ctr.u64 = ctx.r11.u64;
                CallGuest(ctx, base, ctx.r11.u32, 0x826AEABC);
            }
            for (int32_t i = 0; i < int32_t(LdU32(base, kMixBusCount)); i++)
            {
                if (LdU32(base, LdU32(base, m + 20) + 4 * i) == 0)
                    continue;
                const float gain = LdF(base, LdU32(base, rec + 56) + 4 * i);
                if (gain == zero)
                    continue;
                ctx.f1.f64 = gain;
                ctx.r3.u64 = gotReg;
                ctx.r5.u64 = LdU32(base, m + 180);
                ctx.r6.u64 = LdU32(base, LdU32(base, kMixBuses) + 4 * i) + 4 * skip;
                ctx.r11.u64 = LdU32(base, m + 264);
                ctx.ctr.u64 = ctx.r11.u64;
                CallGuest(ctx, base, ctx.r11.u32, 0x826AEB28);
                StU32(base, kMixBuses + 4, 0);
            }
        }
        // The after-mix callback.
        if (const uint32_t cb = LdU32(base, m + 16))
        {
            ctx.r3.u64 = nReg;
            ctx.r11.u64 = cb;
            ctx.ctr.u64 = cb;
            CallGuest(ctx, base, cb, 0x826AEB74);
        }
        // D + E: each channel copied out, then scaled by the master gain (fmuls: a float multiply). With the
        // buffers apart (or a channel copied onto itself), in one pass: out = bus * master.
        ctx.fpscr.disableFlushMode();
        const float master = LdF(base, kMixMaster);
        const uint32_t nch = base[m + 9];
        bool apart = true;
        for (uint32_t c = 0; c < nch && apart; c++)
        {
            const uint32_t dc = LdU32(base, outs + 4 * c), sc = LdU32(base, m + 208 + 4 * c);
            if (dc != sc && Overlap(dc, bytes, sc, bytes))
                apart = false;
            for (uint32_t d = 0; d < nch && apart; d++)
                if (d != c && (Overlap(dc, bytes, LdU32(base, outs + 4 * d), bytes) || Overlap(dc, bytes, LdU32(base, m + 208 + 4 * d), bytes)))
                    apart = false;
        }
        auto scale = [&](uint32_t dst, uint32_t src) {
            uint32_t b = 0;
#ifdef EA_NEON
            const float32x4_t g = vdupq_n_f32(master);
            for (; b + 16 <= bytes; b += 16)
                StF4(base, dst + b, vmulq_f32(LdF4(base, src + b), g));
#endif
            for (; b < bytes; b += 4)
                StF(base, dst + b, LdF(base, src + b) * master);
        };
        if (apart)
        {
            for (uint32_t c = 0; c < nch; c++)
            {
                const uint32_t dst = LdU32(base, outs + 4 * c);
                scale(dst, LdU32(base, m + 208 + 4 * c));
                ctx.r3.u64 = dst;
            }
        }
        else
        {
            for (uint32_t c = 0; c < base[m + 9]; c++)
            {
                const uint32_t dst = LdU32(base, outs + 4 * c), src = LdU32(base, m + 208 + 4 * c);
                ctx.r3.u64 = dst;
                ctx.r4.u64 = src;
                ctx.r5.u64 = bytes;
                CallGuest(ctx, base, 0x8279C050, 0x826AEBA4);
            }
            ctx.fpscr.disableFlushMode();
            for (uint32_t c = 0; c < base[m + 9]; c++)
            {
                const uint32_t p = LdU32(base, outs + 4 * c);
                scale(p, p);
            }
        }
        ctx.r1.u32 = sp;
        ctx.r19 = r19;
        ctx.r20 = r20;
        ctx.r22 = r22;
        ctx.r23 = r23;
        ctx.r31 = r31;
        ctx.f31.u64 = f31;
        ctx.lr = lr;
        return true;
    }

    // sub_826CE578: the mix's channel planes (r4: +4 the data, +14 the stride
    // in floats) interleaved into the final 5.1 buffer (the global the clamp
    // reads), 256 frames, in the console's channel order: planes 0 2 1 5 3 4.
    // r5 the channel count: 6 here; 4, 2 and 1 stay with the game's code.
    // Leaves r3 = the buffer (sign-extended, as its lis/addi make it) and, as
    // the game's code does, r3 in the caller's home slot.
    bool Interleave(PPCContext& ctx, uint8_t* base)
    {
        if (ctx.r5.u32 != 6)
            return false;
        const uint32_t desc = ctx.r4.u32;
        const uint32_t stride = LdU16(base, desc + 14) * 4, data = LdU32(base, desc + 4);
        if (Overlap(kFinalMix, kFinalMixBytes, data, stride * 5 + 1024) || Overlap(kFinalMix, kFinalMixBytes, ctx.r1.u32 + 20, 4))
            return false;
        StU32(base, ctx.r1.u32 + 20, ctx.r3.u32);
        static constexpr uint32_t kPlane[6] = { 0, 2, 1, 5, 3, 4 };
        uint32_t* out = reinterpret_cast<uint32_t*>(base + kFinalMix);
        const uint8_t* p[6];
        for (int s = 0; s < 6; s++)
            p[s] = base + data + stride * kPlane[s];
        for (uint32_t i = 0; i < 256; i++)
            for (int s = 0; s < 6; s++)
                memcpy(out + 6 * i + s, p[s] + 4 * i, 4);
        ctx.r3.s64 = int64_t(-2100953088) + 7168;
        return true;
    }
    int InterleaveRanges(PPCContext& ctx, uint8_t*, Range* r)
    {
        if (ctx.r5.u32 != 6)
            return -1;
        r[0] = { kFinalMix, kFinalMixBytes };
        r[1] = { ctx.r1.u32 + 20, 4 };
        return 2;
    }

    // ---- the table ----
    Kernel s_kernels[] = {
        { "mixadd", 0x826CD708, __imp__sub_826CD708, MixAdd, MixAddRanges, 0 },
        { "scale", 0x826CD360, __imp__sub_826CD360, Scale, MixAddRanges, 0 },
        { "mixadd1", 0x826BE968, __imp__sub_826BE968, MixAddScalar, MixAddScalarRanges, 0 },
        { "pcm16", 0x826BE9A0, __imp__sub_826BE9A0, Pcm16, Pcm16Ranges, 0 },
        { "clamp", 0x826CE528, __imp__sub_826CE528, Clamp, ClampRanges, 0 },
        { "memcpy", 0x82943000, __imp__sub_82943000, Memcpy, MemcpyRanges, kOutR3 },
        { "memcpy2", 0x8279C050, __imp__sub_8279C050, Memcpy2, MemcpyRanges, kOutR3 },
        { "resample", 0x826CB010, __imp__sub_826CB010, Resample, ResampleRanges, 0 },
        { "resample2", 0x826D1408, __imp__sub_826D1408, Resample2, Resample2Ranges, kOutR3 },
        { "lattice", 0x826B3CF8, __imp__sub_826B3CF8, Lattice, LatticeRanges, 0 },
        { "lattice2", 0x826B3F00, __imp__sub_826B3F00, Lattice2, Lattice2Ranges, kOutF1 },
        { "biquad", 0x826CC858, __imp__sub_826CC858, Biquad, BiquadRanges, 0 },
        { "onepole", 0x826C89E8, __imp__sub_826C89E8, OnePole, OnePoleRanges, kOutR3 },
        { "interp", 0x826A7EA0, __imp__sub_826A7EA0, Interp, nullptr, 0 },
        { "xas", 0x822B6910, __imp__sub_822B6910, XasBlock, XasBlockRanges, 0 },
        { "xa", 0x826D0F90, __imp__sub_826D0F90, XaFrames, XaFramesRanges, 0 },
        { "ramp", 0x826D14B0, __imp__sub_826D14B0, RampGain, RampGainRanges, 0 },
        { "planes", 0x826B54E0, __imp__sub_826B54E0, Planes, PlanesRanges, 0 },
        { "mixblock", 0x826AE8F0, __imp__sub_826AE8F0, MixBlock, nullptr, 0 },
        { "interleave", 0x826CE578, __imp__sub_826CE578, Interleave, InterleaveRanges, 0 },
    };
    enum KernelId
    {
        kMixAdd,
        kScale,
        kMixAdd1,
        kPcm16,
        kClamp,
        kMemcpy,
        kMemcpy2,
        kResample,
        kResample2,
        kLattice,
        kLattice2,
        kBiquad,
        kOnePole,
        kInterp,
        kXas,
        kXa,
        kRamp,
        kPlanes,
        kMixBlock,
        kInterleave,
        kKernelCount
    };
    static_assert(std::size(s_kernels) == kKernelCount);

    const bool s_init = [] {
        if (const char* skip = std::getenv("NFSMW_NATIVE_MIXER_SKIP"))
        {
            std::string list = std::string(",") + skip + ",";
            for (char& c : list)
                c = char(std::tolower((unsigned char)c));
            for (auto& k : s_kernels)
            {
                char addr[16];
                snprintf(addr, sizeof(addr), ",%08x,", k.addr);
                if (list.find(std::string(",") + k.name + ",") != std::string::npos || list.find(addr) != std::string::npos)
                    k.enabled = false;
            }
        }
        const char* mode = s_mode == Mode::Off ? "off (the game's recompiled code)"
            : s_mode == Mode::Check ? "check (both run, the game's result kept, differences logged)"
            : s_mode == Mode::Alt ? "alt (native and recompiled in turns of 5 s)"
            : "on";
        std::string skipped;
        for (auto& k : s_kernels)
            if (!k.enabled)
                skipped += std::string(skipped.empty() ? "" : ", ") + k.name;
        fprintf(stderr, "[mixer] EA's mixer kernels natively (NFSMW_NATIVE_MIXER): %s, %zu kernels, filters rounded %s%s%s%s\n", mode,
            std::size(s_kernels), s_fmaSingle ? "in single precision as the console" : "as the recompiled code (NFSMW_MIXER_FMA=double)",
            skipped.empty() ? "" : "; recompiled: ", skipped.c_str(), s_stats ? "; stats every 5 s" : "");
        return true;
    }();

    std::atomic<uint64_t> s_lastLogNs{ 0 };
    std::mutex s_logMutex;

    void MaybeLog()
    {
        const uint64_t now = NowNs();
        uint64_t last = s_lastLogNs.load(std::memory_order_relaxed);
        if (last == 0)
        {
            s_lastLogNs.compare_exchange_strong(last, now);
            return;
        }
        if (now - last < 5000000000ull || !s_lastLogNs.compare_exchange_strong(last, now))
            return;
        std::lock_guard lock(s_logMutex);
        const double secs = double(now - last) * 1e-9;
        // One line per kernel (the log cuts long lines).
        std::vector<std::string> lines;
        double totalNative = 0, totalOriginal = 0;
        for (auto& k : s_kernels)
        {
            const uint64_t cn = k.callsNative.exchange(0), co = k.callsOriginal.exchange(0), fb = k.fallbacks.exchange(0);
            const uint64_t nn = k.nsNative.exchange(0), no = k.nsOriginal.exchange(0);
            const uint64_t ch = k.checked.exchange(0), mm = k.mismatches.exchange(0), mw = k.mismatchWords.exchange(0);
            if (cn + co + ch == 0)
                continue;
            totalNative += nn * 1e-6 / secs;
            totalOriginal += no * 1e-6 / secs;
            if (s_mode == Mode::Check)
                lines.push_back(std::format("{} {}/{}{}", k.name, mm, ch, mm ? std::format(" ({} words, max {:.3g})", mw, k.maxDiff) : ""));
            else
                lines.push_back(std::format("{} native {:.0f}/s {:.3f} ms/s {:.2f} us, recompiled {:.0f}/s {:.3f} ms/s {:.2f} us, fallbacks {:.0f}/s",
                    k.name, cn / secs, nn * 1e-6 / secs, cn ? nn * 1e-3 / cn : 0.0, co / secs, no * 1e-6 / secs, co ? no * 1e-3 / co : 0.0,
                    fb / secs));
        }
        if (s_mode == Mode::Check)
        {
            std::string all;
            for (auto& l : lines)
                all += " " + l;
            fprintf(stderr, "[mixer] check (mismatched calls/checked):%s\n", all.c_str());
        }
        else
        {
            fprintf(stderr, "[mixer] %.1f s: native %.2f ms/s, recompiled %.2f ms/s\n", secs, totalNative, totalOriginal);
            const uint64_t wn = s_workNative.exchange(0), wo = s_workOriginal.exchange(0);
            const uint64_t wnw = s_workNativeWall.exchange(0), wow = s_workOriginalWall.exchange(0);
            fprintf(stderr, "[mixer] sound thread work: %.1f ms/s CPU (%.1f wall) with native kernels, %.1f ms/s CPU (%.1f wall) recompiled\n",
                wn * 1e-6 / secs, wnw * 1e-6 / secs, wo * 1e-6 / secs, wow * 1e-6 / secs);
            for (auto& l : lines)
                fprintf(stderr, "[mixer]   %s\n", l.c_str());
        }
        // The program runner's ops, the busiest first.
        std::vector<std::pair<uint64_t, uint32_t>> ops;
        for (uint32_t i = 0; i < 256; i++)
            if (const uint64_t c = s_opCalls[i].exchange(0))
                ops.push_back({ c, i });
        if (!ops.empty())
        {
            std::sort(ops.rbegin(), ops.rend());
            std::string o;
            for (size_t i = 0; i < ops.size() && i < 12; i++)
                o += std::format(" {}:{:.0f}/s", ops[i].second, ops[i].first / secs);
            fprintf(stderr, "[mixer] program ops:%s\n", o.c_str());
        }
    }
}

#define EA_HOOK(addr, id) \
    PPC_FUNC(sub_##addr) { Run(s_kernels[id], ctx, base); }

PPC_FUNC(sub_826AA250) { Timed(__imp__sub_826AA250, ctx, base); }
PPC_FUNC(sub_826C6818) { Timed(__imp__sub_826C6818, ctx, base); }
EA_HOOK(826CD708, kMixAdd)
EA_HOOK(826CD360, kScale)
EA_HOOK(826BE968, kMixAdd1)
EA_HOOK(826BE9A0, kPcm16)
EA_HOOK(826CE528, kClamp)
EA_HOOK(82943000, kMemcpy)
EA_HOOK(8279C050, kMemcpy2)
EA_HOOK(826CB010, kResample)
EA_HOOK(826D1408, kResample2)
EA_HOOK(826B3CF8, kLattice)
EA_HOOK(826B3F00, kLattice2)
EA_HOOK(826CC858, kBiquad)
EA_HOOK(826C89E8, kOnePole)

EA_HOOK(826A7EA0, kInterp)
EA_HOOK(822B6910, kXas)
EA_HOOK(826D0F90, kXa)
EA_HOOK(826D14B0, kRamp)
EA_HOOK(826B54E0, kPlanes)
EA_HOOK(826AE8F0, kMixBlock)
EA_HOOK(826CE578, kInterleave)
#endif
