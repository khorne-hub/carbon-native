// SpeedBreaker runtime. GPL-3.0-or-later (see COPYING).
//
// nfsc-android: Smooth Motion for NFS: Carbon (game/hfr.h), Most Wanted's
// (game/hfr.cpp) on Carbon. The game-independent part is in
// game/carbon/hfr_core.h; the hooks into Carbon's code are listed in
// game/carbon/hfr_carbon.h and compiled only once they are found in the XEX
// (SB_CARBON_HFR_HOOKS, phase 2). Until then hfr::Enabled() is false for every
// run, so the engine's callers (the renderer's Auto, the command processor's
// frame costs, the presenter's grid, the vblank's picture target) take their
// 60-pictures path, exactly as with upstream's stub.
//
// The frame (Carbon: sub_82452D78) steps the world, updates the cameras and
// the cars' render copies, then calls the render entry. For an in-between
// picture at fraction t (Begin/EndInBetween around one more call of the
// render entry, before the real one):
//   - each car's matrix as drawn is blended t of the way from before this
//     frame's update to after it; each camera of the last real picture from
//     that pose to its current one, its FOV too; each particle from where it
//     was at the last step. Views derived from those follow by themselves;
//   - what every render changes is put back afterwards (Addresses::perRender:
//     the render's clock, the eye adaptation, the cameras' own history, the
//     particle buffers' gate, the trail rings), so the real picture is drawn
//     exactly as at 60. Where the game renders on two threads the in-between
//     picture's state is put back only once its passes have been played
//     (WaitPlayed), as the game's next frame would wait;
//   - its swap waits for no guest vblank (SwapCallback), so the guest vblank,
//     the game's frame clock, still releases one swap a step: the real one.
// A frame that runs no world step (or several: a hitch) draws no in-between
// picture; the load check (hfr_core.h LoadCheck) drops to an even 60 when
// two pictures a step don't fit, and comes back. On Android a rate the player
// chose (Target FPS 90/120) is kept instead (s_fixedRate): no load check, no
// thermal rule and no even 60 for seconds; the steps that get an in-between
// picture are all that fit, a half second at a time (video/between_share.h),
// never at the cost of the game's own pictures.
//
// NFSMW_HFR=1 (or Settings > Smooth Motion; on Android, a target above 60
// in our frame-rate menu): on, where the hooks are connected. Diagnostics, as
// Most Wanted's: NFSMW_HFR_PICTURES=<2-4>, NFSMW_HFR_FRACTIONS=<list>,
// NFSMW_HFR_BLEND=0|cars|cameras|particles, NFSMW_HFR_LOAD=0,
// NFSMW_HFR_SKIP=<passes>, NFSMW_HFR_LITE=<passes>, NFSMW_HFR_RENDER2=1,
// NFSMW_HFR_SECONDARY/PRIMARY=<n>, NFSMW_HFR_STALE_LUMINANCE=0;
// NFSMW_HFR_PROBE=1 (no hooks needed): logs where Carbon keeps the car's
// matrix as drawn and which function writes it (phase 2's first run).
#include <stdafx.h>
#include <game/hfr.h>
#include <game/frame_time.h>
#include "hfr_carbon.h"

#include <kernel/function.h>
#include <kernel/write_watch.h>
#include <user/settings.h>
#include <ui/ui.h>
#include <cpu/guest_time.h>
#include <video/presenter.h>
#include <video/vblank_lock.h>
#include <video/between_share.h>
#include <gpu/picture_kind.h>
#ifdef __ANDROID__
#include <kernel/heap.h>
#include <port/port.h>
#include <port/port_adpf.h>
#include <port/port_settings.h>
#include <port/port_touch.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

namespace
{
    namespace core = hfr::core;
    namespace hc = hfr::carbon;
    using hc::kAddr;

    bool s_enabled = false;
    bool s_render2 = false;
    const bool s_probe = [] { const char* v = std::getenv("NFSMW_HFR_PROBE"); return v && v[0] == '1'; }();
    const int s_forcedPictures = [] {
        const char* v = std::getenv("NFSMW_HFR_PICTURES");
        const int n = v ? std::atoi(v) : 0;
        return n >= 2 && n <= 4 ? n : 0;
    }();
    // NFSMW_HFR_FRACTIONS="<f>,<f>|<f>|...": the fractions each step draws, in turn (DIAGNOSTIC).
    const std::vector<std::vector<float>> s_forcedFractions = [] {
        std::vector<std::vector<float>> out;
        if (const char* v = std::getenv("NFSMW_HFR_FRACTIONS"))
        {
            std::vector<float> step;
            for (const char* p = v; *p;)
            {
                char* end = nullptr;
                const float f = std::strtof(p, &end);
                if (end == p)
                    break;
                if (f > 0.0f && f <= 1.0f && step.size() < 4)
                    step.push_back(f);
                p = end;
                if (*p == ',')
                    p++;
                else if (*p == '|' || !*p)
                {
                    if (!step.empty())
                        out.push_back(step);
                    step.clear();
                    if (*p)
                        p++;
                }
            }
            if (!step.empty())
                out.push_back(step);
        }
        return out;
    }();
    const core::BlendWhat s_blend = [] {
        const char* v = std::getenv("NFSMW_HFR_BLEND");
        const bool all = !v || std::strcmp(v, "1") == 0;
        return core::BlendWhat{ all || (v && !std::strcmp(v, "cars")), all || (v && !std::strcmp(v, "cameras")),
            all || (v && !std::strcmp(v, "particles")) };
    }();
    const bool s_loadCheck = [] { const char* v = std::getenv("NFSMW_HFR_LOAD"); return !(v && v[0] == '0'); }();
#if defined(__APPLE__)
    constexpr bool kApple = true;
#else
    constexpr bool kApple = false;
#endif
    // Passes an in-between picture leaves out: the luminance measurement
    // always (its reading is the last real one's anyway), the lite set while
    // full ones are too heavy (the environment map and the mirror; the shadow
    // maps kept: half a step old, the car's own shadow flickered on the Deck).
    // Only the passes whose hooks are connected can be left out.
    constexpr uint32_t kSkippable = 0
#ifdef SB_CARBON_HFR_SHADOW_PASS
        | core::kSkipShadow
#endif
#ifdef SB_CARBON_HFR_MIRROR_PASS
        | core::kSkipMirror
#endif
#ifdef SB_CARBON_HFR_ENV_PASS
        | core::kSkipEnv
#endif
#ifdef SB_CARBON_HFR_LUM_MEASURE
        | core::kSkipLum
#endif
        ;
    const uint32_t s_forcedSkip = [] { const char* v = std::getenv("NFSMW_HFR_SKIP"); return (v ? core::ParseSkip(v) : uint32_t(core::kSkipLum)) & kSkippable; }();
    const uint32_t s_liteSkip = [] {
        const char* v = std::getenv("NFSMW_HFR_LITE");
        return (v ? core::ParseSkip(v) : uint32_t(kApple ? core::kSkipShadow | core::kSkipEnv | core::kSkipMirror : core::kSkipEnv | core::kSkipMirror)) & kSkippable;
    }();
    std::atomic<uint32_t> s_activeSkip{ 0 };
    std::atomic<uint64_t> s_skipped[4];

    // Set by the main loop thread around an in-between picture; read by the
    // render thread too (its swap: VdSwap, and the swap callback's FIFO).
    std::atomic<bool> s_inBetween{ false };
    std::atomic<float> s_fraction{ 0.0f };
    std::atomic<float> s_ownFraction{ 0.0f };
    std::atomic<int64_t> s_target{ 0 };
    int64_t s_targets[4] = {};

    // Main loop thread only.
    core::Poses s_poses{ hc::kLayout };
    core::Journal s_journal;
    std::unordered_set<uint32_t> s_savedCameras;
    core::BlendStats s_blendStats;
    core::Fractions s_fractions;
    core::Overruns s_overruns;
    uint32_t s_step = 0, s_lastRealStep = 0, s_threadedFrames = 0;
    bool s_lastDrewBetween = false;
    struct Stats
    {
        uint64_t frames = 0, skippedNoStep = 0, skippedSteps = 0, skippedStart = 0, skippedLoad = 0, settles = 0, ownPictures = 0, threaded = 0,
                 waitTimeouts = 0;
        double waitMs = 0, waitMaxMs = 0, waitBeforeMs = 0;
    } s_stats;

    core::LoadCheck s_load;
    constexpr int64_t kCutHoldNs = core::LoadCheck::kCutHoldNs;
    // Android: the rate the player chose in our menu (90/120) is kept whatever the pictures cost or the phone's
    // temperature (the owner: "si yo elijo 120 fps que corra siempre así"; "que el juego corra a lo que dé el
    // celular"): no even 60 from the load check, the thermal rule, our settings or the vblank lock's hold moving. The
    // steps that get an in-between picture are all that fit (s_share), so the pictures shown stay between the game's
    // own and the chosen rate, as the phone gives, and the in-between pictures never take the game under its own rate
    // (the owner's Galaxy at 120 with its GPU held at 222 MHz: the pause menu's redrawn pictures took the game from ~50
    // to 30 a second). Only a refresh grid measured anew (90 Hz) and a resume from the background still hold them back
    // for kCutHoldNs (2 s), right after it, while the timing is measured again.
    // NFSC_HFR_ADAPTIVE=1 (env.txt): the load check and the thermal rule as before (an A/B switch).
    bool s_fixedRate = false;
    // The chosen rate's share of steps with an in-between picture (video/between_share.h; main loop thread), from the
    // frame costs the command processor's thread notes (NoteFrameCost, at each real picture's swap) a half second at a
    // time: the game's real pictures, those after an in-between one, and their costs (as judged at 80 % of the top
    // clocks, or at the system's cap).
    video::BetweenShare s_share;
    // NFSC_HFR_SHARE=0 (env.txt, an A/B switch): every step its in-between pictures at a chosen rate, whatever they cost the
    // game (as in the 1.0.0 candidates).
    const bool s_shareOn = [] { const char* v = std::getenv("NFSC_HFR_SHARE"); return !(v && v[0] == '0'); }();
    struct ShareWindow
    {
        std::atomic<uint64_t> frames{ 0 }, between{ 0 }, withUs{ 0 }, withoutUs{ 0 };
    } s_shareWin;
    int64_t s_shareAt = 0, s_shareLogAt = 0;
    double s_realCostMs = 0.0;  // a real picture's frame cost without an in-between one (ms; the windows' average)
    uint64_t s_shareLeftOut = 0;
    // A resume of the guest clocks that was our own screens closing (the settings, the controls' editor): the world
    // stood still, so no cut and only a short settle after it.
    int64_t s_quietResumeNs = 0;

    int64_t SteadyNs()
    {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }
    core::Mem M(uint8_t* base) { return core::Mem{ base }; }

    // Wait for the render thread to have played the frame it is playing
    // (its passes, its end-of-frame pass and its Present), as the game's next
    // frame does (game/hfr.cpp WaitPlayed: saving or blending before it has
    // finished put the real pictures one exposure behind the in-between ones).
    void WaitPlayed(uint8_t* base, bool before)
    {
        if (!kAddr.renderThreaded || !PPC_LOAD_U32(kAddr.renderThreaded))
            return;
        if (!before)
            s_stats.threaded++;
        const auto t0 = std::chrono::steady_clock::now();
        for (int spins = 0; kAddr.framePlaying && PPC_LOAD_U32(kAddr.framePlaying) == 1; spins++)
        {
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            if (ms > 10'000.0)
            {
                s_stats.waitTimeouts++;
                fprintf(stderr, "[hfr] render thread still playing after 10 s: going on without it\n");
                break;
            }
            if (spins < 64)
                std::this_thread::yield();
            else
                std::this_thread::sleep_for(std::chrono::microseconds(50));
        }
        std::atomic_thread_fence(std::memory_order_acquire);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        (before ? s_stats.waitBeforeMs : s_stats.waitMs) += ms;
        if (!before)
            s_stats.waitMaxMs = std::max(s_stats.waitMaxMs, ms);
    }

    void SavePerRender(uint8_t* base, core::Journal& j)
    {
        for (const auto& r : kAddr.perRender)
            j.Save(M(base), r.address, r.bytes);
    }

    // The player's view's camera (views[1]'s, +64): what the camera diagnostics (NFSC_HFR_CAMDIAG=1) follow.
    uint32_t PlayerCamera(uint8_t* base)
    {
        return kAddr.views ? PPC_LOAD_U32(kAddr.views + kAddr.viewBytes + kAddr.viewCamera) : 0;
    }
    const bool s_camDiag = [] { const char* v = std::getenv("NFSC_HFR_CAMDIAG"); return v && v[0] == '1'; }();
    // The player's camera's updates (Camera::SetCameraMatrix) by where they come: outside the render entry, in an
    // in-between picture's render, in the real picture's; and who called the last of each (main loop thread).
    bool s_inRealRender = false;
    uint32_t s_renderedStep = ~0u;  // the world step count the last render entry ran at
    struct CamUpdates
    {
        uint64_t outside = 0, between = 0, real = 0, afterRender = 0;
        uint32_t lrOutside = 0, lrBetween = 0, lrReal = 0;
        uint32_t chainBefore[10] = {}, chainAfter[10] = {};  // return addresses up the guest stack, the last of each
    } s_camUpdates;
    void GuestChain(uint8_t* base, uint32_t sp, uint32_t (&out)[10])
    {
        for (int i = 0; i < 10; i++)
        {
            const uint32_t prev = sp ? PPC_LOAD_U32(sp) : 0;
            if (!prev || prev <= sp || prev - sp > 0x10000)
            {
                out[i] = 0;
                continue;
            }
            out[i] = PPC_LOAD_U32(prev - 8);
            sp = prev;
        }
    }
    std::string ChainText(const uint32_t (&c)[10])
    {
        std::string t;
        char b[16];
        for (uint32_t a : c)
            if (a)
                snprintf(b, sizeof b, " %08X", a), t += b;
        return t;
    }

    void BeginInBetween(uint8_t* base, float t)
    {
        WaitPlayed(base, true);
        gpu::picture_kind::BetweenStarts();  // (the pictures before it have all been played, their swaps written)
        s_journal.Clear();
        s_savedCameras.clear();
        SavePerRender(base, s_journal);
        s_blendStats.watch = PlayerCamera(base);
        s_poses.Between(M(base), t, s_step, s_journal, s_savedCameras, s_blend, s_blendStats);
        // RenderFlares writes each car's trail ring once a render.
        if (kAddr.carInfo != 0 && kAddr.trailRingBytes != 0)
            s_poses.ForEachCarAt(s_step, [&](uint32_t object) {
                if (const uint32_t info = PPC_LOAD_U32(object + kAddr.carInfo))
                    s_journal.Save(M(base), info + kAddr.trailRing, kAddr.trailRingBytes);
            });
        s_fraction.store(t, std::memory_order_relaxed);
        s_inBetween.store(true, std::memory_order_release);
    }

    void EndInBetween(uint8_t* base)
    {
        WaitPlayed(base, false);
        s_journal.RestoreAll(M(base));
        s_savedCameras.clear();
        s_inBetween.store(false, std::memory_order_release);
        s_fraction.store(0.0f, std::memory_order_relaxed);
    }

    void BeginOwn(uint8_t* base, float t)
    {
        WaitPlayed(base, true);
        s_poses.BeginOwn(M(base), t, s_step, s_blend);
        s_stats.ownPictures++;
        s_ownFraction.store(t, std::memory_order_release);
    }

    void EndOwn(uint8_t* base)
    {
        WaitPlayed(base, false);
        s_poses.EndOwn(M(base));
        s_ownFraction.store(0.0f, std::memory_order_release);
    }

    // Cuts (our settings open or just closed, a resume from suspension, a
    // refresh grid measured anew): an even 60 until the timing holds again.
    void CheckCuts()
    {
        if (kApple)
            return;
        static bool settingsWere = false, gridWas = false, oursWere = false;
        static int64_t resumeSeen = 0, oursAt = 0;
        const bool settings = ui::SettingsOpen();
        bool ours = settings;  // one of our screens up (the settings, the controls' editor): the game frozen under it
#ifdef __ANDROID__
        ours = ours || port::touch::Editing();
#endif
        const int64_t resumed = guesttime::LastResumeNs();
        double gp = 0;
        int64_t gg = 0;
        const bool grid = video::HfrGrid(gp, gg);
        if (ours || oursWere)
            oursAt = SteadyNs();
        oursWere = ours;
        if (s_fixedRate)
        {
            // The chosen rate: our screens freeze the game whole (no world steps, so no in-between pictures under
            // them), and closing them is no cut; a resume from the background and a new refresh grid are.
            bool quiet = SteadyNs() - oursAt < 1'000'000'000;
#ifdef __ANDROID__
            const int64_t own = port::OwnScreenResumeNs();
            quiet = quiet || (own && resumed >= own && resumed - own < 100'000'000);
#endif
            if (resumed != resumeSeen && quiet)
                s_quietResumeNs = resumed;
            else if (resumed != resumeSeen || (grid && !gridWas))
                s_load.RequestSixty(kCutHoldNs, 2);
        }
        else if (settings || settings != settingsWere || resumed != resumeSeen || (grid && !gridWas))
            s_load.RequestSixty(kCutHoldNs, 2);
#ifdef __ANDROID__
        // A hot phone (Android's thermal status severe or worse, or the 10 s forecast past the throttling point):
        // an even 60 for 30 s at a time, so the in-between pictures don't keep it hot. Not at a chosen rate.
        const int thermal = port::adpf::ThermalStatus();
        const float headroom = port::adpf::ThermalHeadroom();
        if (!s_fixedRate && (thermal >= 3 || headroom >= 1.0f))
        {
            static int64_t logged = 0;
            const int64_t now = SteadyNs();
            if (now - logged > 30'000'000'000)
            {
                logged = now;
                fprintf(stderr, "[hfr] the phone is hot (thermal status %d, headroom %.2f): 60 for now\n", thermal, double(headroom));
            }
            s_load.RequestSixty(30'000'000'000, 2);
        }
#endif
        settingsWere = settings;
        resumeSeen = resumed;
        gridWas = grid;
    }

    // The chosen rate's share (s_share), a window at a time (main loop thread): the game's real pictures a second
    // against its full rate (a guest vblank's step), the share of them after an in-between picture, and what the
    // frame costs leave room for: a step's two pictures within kShareBudget of its period (a real picture's cost
    // without one, and an in-between picture's share of it: LoadCheck::BetweenShare).
    void UpdateShare(int64_t now, double stepNs)
    {
        using Share = video::BetweenShare;
        constexpr double kShareBudget = 0.95;
        if (!s_shareAt || now - s_shareAt > 3 * Share::kWindowNs)
        {
            // (a start, a load or our screens: no window of the game's; what was counted goes)
            s_shareAt = now;
            s_shareWin.frames = 0, s_shareWin.between = 0, s_shareWin.withUs = 0, s_shareWin.withoutUs = 0;
            return;
        }
        const int64_t dt = now - s_shareAt;
        if (dt < Share::kWindowNs)
            return;
        s_shareAt = now;
        const uint64_t frames = s_shareWin.frames.exchange(0), between = std::min<uint64_t>(s_shareWin.between.exchange(0), frames);
        const double withMs = double(s_shareWin.withUs.exchange(0)) / 1000.0, withoutMs = double(s_shareWin.withoutUs.exchange(0)) / 1000.0;
        if (frames < 4)
            return;
        const double k = std::clamp(double(s_load.BetweenShare()), 0.25, 1.25);
        double c0 = 0.0;
        if (frames - between >= 4)
            c0 = withoutMs / double(frames - between);
        else if (between >= 4)
            c0 = withMs / double(between) / (1.0 + k);
        if (c0 > 0.0)
            s_realCostMs = s_realCostMs > 0.0 ? 0.6 * s_realCostMs + 0.4 * c0 : c0;
        const double stepMs = stepNs > 0 ? stepNs / 1e6 : 1000.0 / 60.0;
        Share::Window w;
        w.rate = double(frames) * 1e9 / double(dt);
        w.full = 1000.0 / stepMs;
        w.drawn = double(between) / double(frames);
        w.fit = s_realCostMs > 0.0 ? std::clamp((kShareBudget * stepMs / s_realCostMs - 1.0) / k, 0.0, 1.0) : 1.0;
        if (s_share.Update(now, w))
        {
            static int lines = 0;
            if (lines++ < 200)
                fprintf(stderr, "[hfr] in-between pictures for fewer steps: the game at %.1f a second with them on %.0f %% of its steps (its own "
                                "rate %.1f): at most %.0f %% for now, more again after %.0f s at its rate\n",
                    w.rate, w.drawn * 100.0, s_share.FellOwn(), s_share.Cap() * 100.0, s_share.HoldSeconds());
        }
        if (!s_shareLogAt)
            s_shareLogAt = now;
        if (now - s_shareLogAt >= 10'000'000'000)
        {
            s_shareLogAt = now;
            uint64_t windows = 0, falls = 0;
            double average = 0.0;
            s_share.TakeStats(windows, average, falls);
            fprintf(stderr, "[hfr] chosen rate, last 10 s: in-between pictures for %.0f %% of the steps on average (now %.0f %%: room in the "
                            "costs for %.0f %%, a real picture %.1f ms, an in-between one %.2f of it; the cap %.0f %%), %llu falls for the "
                            "game's rate, %llu steps left out\n",
                average * 100.0, s_share.Share() * 100.0, s_share.Fit() * 100.0, s_realCostMs, k, s_share.Cap() * 100.0,
                (unsigned long long)falls, (unsigned long long)s_shareLeftOut);
            s_shareLeftOut = 0;
        }
    }

    int StepFractions(float f[4], uint32_t steps)
    {
        if (s_enabled)
            CheckCuts();
        core::FractionInput in;
        in.enabled = s_enabled;
        in.nowNs = SteadyNs();
        // Generated in-between pictures (video/frame_gen.h): while the presenter makes them from the game's own, none
        // is drawn here (as the load check's even 60). Where it makes none (the HUD down: the free roam's idle
        // camera, a race's end, the menus) Smooth Motion draws them as before.
        in.overloaded = s_load.Overloaded() || video::FrameGenMaking();
#ifdef __ANDROID__
        // With generated pictures chosen, never a redrawn scene in a race with the HUD up (the owner: two whole scenes
        // a step, twice the GPU, more heat): the HUD seen in the last 3 s while racing keeps them off, so a moment
        // without it (a part hidden, frame generation's own checks) doesn't bring them in. The menus, the pause, the
        // movies and a race's start and end (no HUD) keep Smooth Motion's.
        {
            static int64_t hudSeen = 0;
            if (video::FrameGenMaking())
                hudSeen = in.nowNs;
            if (hudSeen && in.nowNs - hudSeen < 3'000'000'000 && port::FrameGenWanted() && port::touch::RacingUnpaused())
                in.overloaded = true;
        }
#endif
        in.settleOn = !kApple;
        // A chosen rate: after a hitch (under a second) or our screens closing, only a few steps without in-between
        // pictures (the world is where it was); a load (a longer gap) keeps the settle's second.
        in.settleShortSteps = s_fixedRate ? 6 : 0;
        in.quietResumeNs = s_quietResumeNs;
        in.forcedPictures = s_forcedPictures;
        in.forced = &s_forcedFractions;
        in.picturesPerStep = video::HfrPicturesPerStep();
        in.grid = video::HfrGrid(in.gridPeriodNs, in.gridNs);
        in.stepNs = video::GuestVblank().PeriodNs();
        in.lastVblankNs = video::LastGuestVblank();
        in.steps = steps;
        bool settled = false;
        int n = s_fractions.Next(in, f, s_targets, settled);
        if (settled)
        {
            s_stats.settles++;
            s_load.NoteHitch(in.nowNs);
        }
        if (s_enabled && s_fixedRate && s_shareOn)
        {
            UpdateShare(in.nowNs, in.stepNs);
            // A step left out of the share: its own picture only, at its own place (a grid's last target). (Only steps
            // that would draw them take from it: one world step since the last real picture, RenderEntry.)
            if (n > 1 && steps == 1 && !s_share.Take())
            {
                f[0] = f[n - 1];
                s_targets[0] = s_targets[n - 1];
                for (int i = 1; i < 4; i++)
                    s_targets[i] = 0;
                n = 1;
                s_shareLeftOut++;
            }
        }
        return n;
    }

    // The emitter system's particles (hc::Addresses).
    template <typename F>
    void ForEachParticle(uint8_t* base, F&& fn)
    {
        if (!kAddr.emitterSystem || int32_t(PPC_LOAD_U32(kAddr.emitterSystem)) <= 0)
            return;
        uint32_t guard = 0;
        for (uint32_t i = 0; i < kAddr.emitterLists; i++)
        {
            const uint32_t head = kAddr.emitterSystem + kAddr.emitterListHeads + i * 8;
            for (uint32_t node = PPC_LOAD_U32(head); node && node != head && guard < 200000; node = PPC_LOAD_U32(node), guard++)
            {
                const uint32_t emitter = PPC_LOAD_U32(node + 8);
                if (!emitter)
                    continue;
                const uint32_t list = emitter + kAddr.emitterParticles;
                for (uint32_t p = PPC_LOAD_U32(list); p && p != list && guard < 200000; p = PPC_LOAD_U32(p), guard++)
                    fn(p);
            }
        }
    }

    void LogLine()
    {
        if (!s_enabled || s_stats.frames < 600)
            return;
        const core::BlendStats& b = s_blendStats;
        const double pics = b.pictures ? double(b.pictures) : 1.0;
        fprintf(stderr, "[hfr] %llu frames, %llu in-between pictures, %llu steps drawn only between (none in %llu frames without a world step, "
                        "%llu with several, %llu starting the render thread, %llu for the load; %llu settles; %llu on the render thread: waited "
                        "%.2f ms each before, %.2f after, max %.2f, %llu timeouts): %.2f cars blended a picture (%llu cuts), %.2f cameras (%llu "
                        "cuts), %.1f particles of %.1f; tracking %zu cars, %zu cameras\n",
            (unsigned long long)s_stats.frames, (unsigned long long)b.pictures, (unsigned long long)s_stats.ownPictures,
            (unsigned long long)s_stats.skippedNoStep, (unsigned long long)s_stats.skippedSteps, (unsigned long long)s_stats.skippedStart,
            (unsigned long long)s_stats.skippedLoad, (unsigned long long)s_stats.settles, (unsigned long long)s_stats.threaded,
            s_stats.threaded ? s_stats.waitBeforeMs / double(s_stats.threaded) : 0.0, s_stats.threaded ? s_stats.waitMs / double(s_stats.threaded) : 0.0,
            s_stats.waitMaxMs, (unsigned long long)s_stats.waitTimeouts, double(b.cars) / pics, (unsigned long long)b.carCuts, double(b.cameras) / pics,
            (unsigned long long)b.cameraCuts, double(b.particlesBlended) / pics, double(b.particles) / pics, s_poses.Cars(), s_poses.Cameras());
        if (s_camDiag)
            fprintf(stderr, "[hfr] cameras left as they are: %llu recorded at the step or later, %llu older, %llu not moved; the player's camera "
                            "%08X: %llu blended, %llu at the step or later, %llu older, %llu not moved, %llu cuts, %llu not recorded; its "
                            "updates %llu outside the render (%08X), %llu in in-between pictures (%08X), %llu in real ones (%08X)\n",
                (unsigned long long)b.cameraNewer, (unsigned long long)b.cameraOld, (unsigned long long)b.cameraSame, b.watch,
                (unsigned long long)b.watchBlended, (unsigned long long)b.watchNewer, (unsigned long long)b.watchOld,
                (unsigned long long)b.watchSame, (unsigned long long)b.watchCut, (unsigned long long)b.watchMissing,
                (unsigned long long)s_camUpdates.outside, s_camUpdates.lrOutside, (unsigned long long)s_camUpdates.between,
                s_camUpdates.lrBetween, (unsigned long long)s_camUpdates.real, s_camUpdates.lrReal);
        if (s_camDiag)
            fprintf(stderr, "[hfr] the player's camera: %llu updates after the render entry of their step; up the stack before it:%s; after it:%s%c",
                (unsigned long long)s_camUpdates.afterRender, ChainText(s_camUpdates.chainBefore).c_str(), ChainText(s_camUpdates.chainAfter).c_str(), 10);
        s_camUpdates = {};
        s_stats = {};
        s_blendStats = {};
        s_poses.Prune(s_step);
    }

    using Original = void (*)(PPCContext&, uint8_t*);

    // The cars' render connections (hc::Addresses::carList: a vector, +4 its
    // first pointer, +12 its count).
    template <typename F>
    [[maybe_unused]] void ForEachListedCar(uint8_t* base, F&& fn)
    {
        if (!kAddr.carList)
            return;
        const uint32_t first = PPC_LOAD_U32(kAddr.carList + 4), count = PPC_LOAD_U32(kAddr.carList + 12);
        if (!first || count > 256)
            return;
        for (uint32_t i = 0; i < count; i++)
            if (const uint32_t object = PPC_LOAD_U32(first + 4 * i))
                fn(object);
    }

    // The frame's render entry (hc: RENDER_ENTRY), after the world's steps
    // and the cameras' and cars' updates: the step's in-between pictures, then
    // its own (game/hfr.cpp's hook of sub_823AFC68, line for line).
    // NFSMW_HFR_TRACE=1: every 5 s, what the render entry saw (calls, renders, world steps, the render thread's flag).
    const bool s_trace = [] { const char* v = std::getenv("NFSMW_HFR_TRACE"); return v && v[0] == '1'; }();
    void Trace(uint8_t* base, bool renders, int pictures)
    {
        static uint64_t calls = 0, rendered = 0, pics[5] = {};
        static uint32_t stepsAt = 0;
        static int64_t last = 0;
        calls++;
        rendered += renders;
        pics[std::clamp(pictures, 0, 4)]++;
        const int64_t now = SteadyNs();
        if (!last)
        {
            last = now;
            stepsAt = hc::WorldSteps();
        }
        if (now - last < 5'000'000'000)
            return;
        const uint32_t steps = hc::WorldSteps();
        fprintf(stderr, "[hfr] trace: %llu render entries (%llu render), %u world steps, pictures 0/1/2/3/4 %llu/%llu/%llu/%llu/%llu; threaded %u, "
                        "playing %u, skip %u, enabled %d, overloaded %d level %d, per step %d\n",
            (unsigned long long)calls, (unsigned long long)rendered, steps - stepsAt, (unsigned long long)pics[0], (unsigned long long)pics[1],
            (unsigned long long)pics[2], (unsigned long long)pics[3], (unsigned long long)pics[4], PPC_LOAD_U32(kAddr.renderThreaded),
            PPC_LOAD_U32(kAddr.framePlaying), PPC_LOAD_U32(kAddr.renderSkip), s_enabled, s_load.Overloaded(), s_load.Level(),
            video::HfrPicturesPerStep());
        calls = rendered = 0;
        std::fill(std::begin(pics), std::end(pics), 0);
        stepsAt = steps;
        last = now;
    }

    [[maybe_unused]] void RenderEntry(PPCContext& ctx, uint8_t* base, Original original)
    {
        float ownFraction = 1.0f;  // < 1: this step's own picture drawn between (no real picture)
        bool drew = false;
        int64_t lastTarget = 0;
        const bool renders = !kAddr.renderSkip || PPC_LOAD_U32(kAddr.renderSkip) == 0;
        int tracedPictures = 0;
        if (s_render2 && renders)
        {
            s_step = hc::WorldSteps();
#ifndef SB_CARBON_HFR_CAR_UPDATE
            // No car update hook: each car's matrix as drawn now (the world's
            // step done) is its pose after; its pose before was kept after the
            // last real picture (ForEachListedCar below).
            if (s_enabled)
                ForEachListedCar(base, [&](uint32_t object) { s_poses.CarAfter(M(base), object, s_step); });
#endif
            if (s_enabled)
            {
                const game::FrameTimeStats ft = game::GetFrameTimeStats();
                if (s_overruns.Note(ft.frames, ft.multiStep, ft.noStep, s_lastDrewBetween, SteadyNs(), s_load.ResumedAt()))
                    s_load.NoteOverran();
                if (s_blend.particles)
                    s_poses.TrackParticles(M(base), s_step, [&](auto&& fn) { ForEachParticle(base, fn); });
            }
            float fractions[4];
            const int pictures = StepFractions(fractions, s_step - s_lastRealStep);
            s_activeSkip.store(s_enabled ? s_forcedSkip | (s_load.Level() >= 1 ? s_liteSkip : 0u) : 0u, std::memory_order_relaxed);
            const bool ownBetween = fractions[pictures - 1] < 0.999f;
            tracedPictures = pictures;
            if (s_enabled && pictures == 1 && !ownBetween)
            {
                s_stats.frames++;
                if (s_load.Overloaded())
                    s_stats.skippedLoad++;
            }
            if (pictures > 1 || ownBetween)
            {
                s_stats.frames++;
                // One world step since the last real picture: in-between
                // pictures of it; none (paused) or several (a hitch): the real one only.
                const uint32_t steps = s_step - s_lastRealStep;
                // Nor the first frames the render thread plays (a race or a
                // cutscene starting: they build what they draw first).
                s_threadedFrames = kAddr.renderThreaded && PPC_LOAD_U32(kAddr.renderThreaded) ? s_threadedFrames + 1 : 0;
                if (s_threadedFrames == 1 || s_threadedFrames == 2)
                    s_stats.skippedStart++;
                else if (steps == 1 || !s_enabled)
                {
                    if (s_enabled && ownBetween)
                        ownFraction = fractions[pictures - 1];
                    lastTarget = s_targets[pictures - 1];
                    drew = pictures > 1 || ownFraction < 1.0f;
                    for (int i = 0; i + 1 < pictures; i++)
                    {
                        const float t = fractions[i];
                        if (s_enabled)
                        {
                            BeginInBetween(base, t);
                            s_target.store(s_targets[i], std::memory_order_relaxed);
                        }
                        else
                        {
                            WaitPlayed(base, true);
                            s_fraction.store(t, std::memory_order_relaxed);
                            s_inBetween.store(true, std::memory_order_release);
                        }
                        original(ctx, base);
                        if (s_enabled)
                            EndInBetween(base);
                        else
                        {
                            WaitPlayed(base, false);
                            s_inBetween.store(false, std::memory_order_release);
                        }
                    }
                }
                else if (steps == 0)
                    s_stats.skippedNoStep++;
                else
                    s_stats.skippedSteps++;
            }
            s_lastRealStep = s_step;
            s_lastDrewBetween = drew;
        }
        if (ownFraction < 1.0f)
            BeginOwn(base, ownFraction);
        // The step's own picture's refresh, set after the last picture has been played.
        if (lastTarget != s_target.load(std::memory_order_relaxed))
        {
            if (ownFraction >= 1.0f)
                WaitPlayed(base, true);
            s_target.store(lastTarget, std::memory_order_relaxed);
        }
        // The world steps this picture shows, for its swap (VdSwap takes them: the presenter's game-time pace).
        if (renders)
            game::NoteRenderSteps(hc::WorldSteps());
        s_inRealRender = true;
        original(ctx, base);
        s_inRealRender = false;
        if (renders)
            s_renderedStep = hc::WorldSteps();
        if (ownFraction < 1.0f)
            EndOwn(base);
#ifndef SB_CARBON_HFR_CAR_UPDATE
        if (s_enabled && renders)
            ForEachListedCar(base, [&](uint32_t object) { s_poses.CarBefore(M(base), object); });
#endif
        LogLine();
        if (s_trace)
            Trace(base, renders, tracedPictures);
    }

    // A car's render update (hc: CAR_UPDATE): its matrix as drawn before and after.
    [[maybe_unused]] void CarUpdate(PPCContext& ctx, uint8_t* base, Original original)
    {
        if (!s_enabled)
            return original(ctx, base);
        const uint32_t object = ctx.r3.u32;
        s_poses.CarBefore(M(base), object);
        original(ctx, base);
        s_poses.CarAfter(M(base), object, hc::WorldSteps());
    }

    // A view index of the shadow maps' or the environment map's passes,
    // left out of this in-between picture: the view keeps the real
    // picture's setup (else the main view looks the old targets up through
    // the blended cameras: 0.6-1.6 px off in Most Wanted's NIS pans).
    bool KeepView(uint32_t view)
    {
        if (!s_enabled || !kAddr.views || !kAddr.viewBytes || !s_inBetween.load(std::memory_order_acquire) || view < kAddr.views)
            return false;
        const uint32_t bytes = kAddr.viewBytes, index = bytes ? (view - kAddr.views) / bytes : 0;
        const uint32_t m = s_activeSkip.load(std::memory_order_relaxed);
        return ((m & core::kSkipShadow) && kAddr.shadowViewLast != 0 && index >= kAddr.shadowViewFirst && index <= kAddr.shadowViewLast) ||
            ((m & core::kSkipEnv) && kAddr.envViewLast != 0 && index >= kAddr.envViewFirst && index <= kAddr.envViewLast);
    }
    [[maybe_unused]] bool KeepShadowFit()
    {
        return s_enabled && (s_activeSkip.load(std::memory_order_relaxed) & core::kSkipShadow) && s_inBetween.load(std::memory_order_acquire);
    }
    [[maybe_unused]] bool Skip(uint32_t pass)
    {
        if (!(s_activeSkip.load(std::memory_order_relaxed) & pass) || !s_inBetween.load(std::memory_order_acquire))
            return false;
        s_skipped[pass == core::kSkipShadow ? 0 : pass == core::kSkipMirror ? 1 : pass == core::kSkipEnv ? 2 : 3].fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    // A view's setup (hc: VIEW_SETUP): records the camera each view of a real picture used.
    [[maybe_unused]] void ViewSetup(PPCContext& ctx, uint8_t* base, Original original)
    {
        const uint32_t view = ctx.r4.u32;
        if (KeepView(view))
            return;
        if (s_enabled && !s_inBetween.load(std::memory_order_acquire) && s_ownFraction.load(std::memory_order_acquire) == 0.0f && view &&
            kAddr.viewCamera)
            if (const uint32_t camera = PPC_LOAD_U32(view + kAddr.viewCamera))
                s_poses.CameraUsed(M(base), camera, hc::WorldSteps());
        original(ctx, base);
    }

    // A camera's update (hc: CAMERA_UPDATE; f1 its dt): during an in-between
    // picture the camera is put back afterwards, and it is given t of the
    // dt, so its velocity (the motion blur's) stays the step's.
#ifdef __ANDROID__
    // nfsc-android: the touch camera (port_touch.h CameraYaw, CameraPitch):
    // the player's view turned round the point it looks at (the car), about
    // the world's up (z), and raised or lowered round it, about the camera's
    // right across the ground. The matrix Camera::SetCameraMatrix takes (r4)
    // is world to camera with row vectors (its position is -t R^-1, as the
    // function derives it): V' = T(-c) Rz Ra T(c) V, written to a matrix of
    // our own so the caller's is left as it was (its mover keeps its own
    // state; let go, the game's camera is back at once).
    void OrbitCamera(PPCContext& ctx, uint8_t* base)
    {
        const float yaw = port::touch::CameraYaw(), pitch = port::touch::CameraPitch();
        if ((yaw == 0.0f && pitch == 0.0f) || !ctx.r3.u32 || !ctx.r4.u32)
            return;
        constexpr uint32_t kViews = 0x82FD7090, kViewBytes = 112, kViewCamera = 64, kPlayerView = 1;
        if (ctx.r3.u32 != PPC_LOAD_U32(kViews + kViewBytes * kPlayerView + kViewCamera))
            return;
        static uint32_t scratch = 0;
        if (!scratch)
            if (void* p = g_userHeap.Alloc(64))
                scratch = g_memory.MapVirtual(p);
        if (!scratch)
            return;
        auto load = [&](uint32_t a) { const uint32_t u = PPC_LOAD_U32(a); float f; memcpy(&f, &u, 4); return f; };
        float v[16], c[3];
        for (int i = 0; i < 16; i++)
            v[i] = load(ctx.r4.u32 + i * 4);
        // The pivot: the camera's position (-R t: R the 3x3, t row 3) plus its forward axis (R's column 2, the
        // Direction the function derives) across the ground, a chase camera's distance on. (The camera's own
        // target, +96, lies its target distance on, far past the car: turning round it threw the view across
        // the map.)
        const float px = -(v[0] * v[12] + v[1] * v[13] + v[2] * v[14]);
        const float py = -(v[4] * v[12] + v[5] * v[13] + v[6] * v[14]);
        const float pz = -(v[8] * v[12] + v[9] * v[13] + v[10] * v[14]);
        const float fx = v[2], fy = v[6], fz = v[10], fl = std::sqrt(fx * fx + fy * fy);
        if (!(fl > 1e-3f) || !std::isfinite(px + py + pz))
            return;
        constexpr float kChase = 5.0f;  // metres: Carbon's chase cameras sit some 4.5-7 m behind the car
        // (On the view's ray, kChase across the ground on: about the car.)
        c[0] = px + fx / fl * kChase;
        c[1] = py + fy / fl * kChase;
        c[2] = pz + fz / fl * kChase;
        // Rz (row vectors, about z): rows (cs, sn, 0), (-sn, cs, 0), (0, 0, 1). Ra about a = the camera's right
        // across the ground, (ax, ay, 0): Rodrigues' matrix, transposed for row vectors.
        const float cs = std::cos(yaw), sn = std::sin(yaw);
        const float rz[9] = { cs, sn, 0, -sn, cs, 0, 0, 0, 1 };
        float ra[9] = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
        const float rl = std::sqrt(v[0] * v[0] + v[4] * v[4]);
        if (pitch != 0.0f && rl > 1e-3f)
        {
            const float ax = v[0] / rl, ay = v[4] / rl, pc = std::cos(pitch), ps = std::sin(pitch), k = 1.0f - pc;
            const float r[9] = { pc + k * ax * ax, k * ax * ay, -ps * ay, k * ax * ay, pc + k * ay * ay, ps * ax, ps * ay, -ps * ax, pc };
            memcpy(ra, r, sizeof(ra));
        }
        // The world turned first (Rz), then tilted about the camera's own right (Ra): for the camera, raised
        // about its right axis and then carried round the car, so the horizon stays level (the other order rolled
        // the view when both were applied).
        float rot[9];
        for (int r = 0; r < 3; r++)
            for (int k = 0; k < 3; k++)
                rot[r * 3 + k] = rz[r * 3] * ra[k] + rz[r * 3 + 1] * ra[3 + k] + rz[r * 3 + 2] * ra[6 + k];
        // M (row vectors): the 3x3 rot, then (c - c rot, 1).
        float m[16] = { rot[0], rot[1], rot[2], 0, rot[3], rot[4], rot[5], 0, rot[6], rot[7], rot[8], 0, 0, 0, 0, 1 };
        for (int k = 0; k < 3; k++)
            m[12 + k] = c[k] - (c[0] * rot[k] + c[1] * rot[3 + k] + c[2] * rot[6 + k]);
        float out[16];
        for (int r = 0; r < 4; r++)
            for (int k = 0; k < 4; k++)
                out[r * 4 + k] = m[r * 4] * v[k] + m[r * 4 + 1] * v[4 + k] + m[r * 4 + 2] * v[8 + k] + m[r * 4 + 3] * v[12 + k];
        for (int i = 0; i < 16; i++)
        {
            uint32_t u;
            memcpy(&u, &out[i], 4);
            PPC_STORE_U32(scratch + i * 4, u);
        }
        ctx.r4.u64 = scratch;
    }
#endif

    [[maybe_unused]] void CameraUpdate(PPCContext& ctx, uint8_t* base, Original original)
    {
#ifdef __ANDROID__
        OrbitCamera(ctx, base);
#endif
        if (s_camDiag && ctx.r3.u32 && ctx.r3.u32 == PlayerCamera(base))
        {
            if (s_inBetween.load(std::memory_order_acquire))
                s_camUpdates.between++, s_camUpdates.lrBetween = uint32_t(ctx.lr);
            else if (s_inRealRender)
                s_camUpdates.real++, s_camUpdates.lrReal = uint32_t(ctx.lr);
            else
            {
                s_camUpdates.outside++, s_camUpdates.lrOutside = uint32_t(ctx.lr);
                if (hc::WorldSteps() == s_renderedStep)
                {
                    s_camUpdates.afterRender++;
                    GuestChain(base, ctx.r1.u32, s_camUpdates.chainAfter);
                }
                else
                    GuestChain(base, ctx.r1.u32, s_camUpdates.chainBefore);
            }
        }
        if (s_enabled && s_inBetween.load(std::memory_order_acquire) && ctx.r3.u32)
        {
            if (s_savedCameras.insert(ctx.r3.u32).second)
                s_journal.Save(M(base), ctx.r3.u32, std::max<uint32_t>(hc::kLayout.cameraBytes, 64));
            if (s_blend.cameras)
                ctx.f1.f64 *= s_fraction.load(std::memory_order_relaxed);
        }
        else if (const float own = s_ownFraction.load(std::memory_order_acquire); s_enabled && own > 0.0f && s_blend.cameras)
            ctx.f1.f64 *= own;
        original(ctx, base);
    }

    // D3D's device creation (hc: DEVICE_CREATE, r4 D3DRING_BUFFER_PARAMETERS:
    // +4 the primary ring's size (0: 32 KB), +8 its memory, +12 the secondary
    // buffer's size (0: 2 MB), +16 its memory, +20 its segments (0: 32)): two
    // pictures a step need twice the room (Most Wanted's render thread spun
    // for ring space through the in-between picture's playback): both made
    // NFSMW_HFR_SECONDARY / NFSMW_HFR_PRIMARY (default 4) times larger.
    [[maybe_unused]] void DeviceCreate(PPCContext& ctx, uint8_t* base, Original original)
    {
        if (const uint32_t params = ctx.r4.u32; params && s_enabled)
        {
            auto factor = [](const char* name) {
                const char* v = std::getenv(name);
                return v ? uint32_t(std::clamp(std::atoi(v), 1, 8)) : 2u;  // Carbon asks for 6 MB in 96 segments already (MW: 2 MB, x4)
            };
            const uint32_t secondary = PPC_LOAD_U32(params + 12), segments = PPC_LOAD_U32(params + 20), primary = PPC_LOAD_U32(params + 4);
            if (const uint32_t f = factor("NFSMW_HFR_SECONDARY"); f > 1 && !PPC_LOAD_U32(params + 16))
            {
                PPC_STORE_U32(params + 12, (secondary ? secondary : 2u << 20) * f);
                PPC_STORE_U32(params + 20, (segments ? segments : 32u) * f);
            }
            if (const uint32_t f = factor("NFSMW_HFR_PRIMARY"); f > 1 && !PPC_LOAD_U32(params + 8))
                PPC_STORE_U32(params + 4, (primary ? primary : 32768u) * f);
            fprintf(stderr, "[hfr] D3D command buffers for two pictures a step: primary %u bytes, secondary %u in %u segments\n",
                PPC_LOAD_U32(params + 4), PPC_LOAD_U32(params + 12), PPC_LOAD_U32(params + 20));
        }
        original(ctx, base);
    }

    // The eye adaptation's luminance readback (hc: LUM_READ; r3 the target,
    // the average in f1): an in-between picture takes the last real one's
    // (its exposure is put back anyway); a real one whose target the GPU
    // hasn't resolved yet takes the other target (a frame old) or the last
    // reading, at most 3 in a row (Most Wanted's stalls at 120: 3-6 ms each).
    [[maybe_unused]] void LuminanceRead(PPCContext& ctx, uint8_t* base, Original original)
    {
        static double last = 0.0;
        if (s_enabled && s_inBetween.load(std::memory_order_acquire))
        {
            ctx.f1.f64 = last;
            return;
        }
        static const bool staleOk = [] { const char* v = std::getenv("NFSMW_HFR_STALE_LUMINANCE"); return !(v && v[0] == '0'); }();
        static int stale = 0;
        static uint32_t targets[2] = {};
        const uint32_t target = ctx.r3.u32;
        if (target != targets[0])
        {
            targets[1] = targets[0];
            targets[0] = target;
        }
        if (s_enabled && staleOk && writewatch::GpuWritePending(target & 0x1FFFFFFF, 4096))
        {
            const uint32_t other = targets[1];
            if (other && other != target && !writewatch::GpuWritePending(other & 0x1FFFFFFF, 4096))
            {
                ctx.r3.u32 = other;
                original(ctx, base);
                last = ctx.f1.f64;
                stale = 0;
                return;
            }
            if (stale < 3)
            {
                stale++;
                ctx.f1.f64 = last;
                return;
            }
        }
        stale = 0;
        original(ctx, base);
        last = ctx.f1.f64;
    }

    // In-between swaps go out at once (SwapCallback): VdSwap's record of each
    // swap, in order (render thread), against the callbacks (command processor).
    struct SwapRecord
    {
        uint32_t frame;
        bool between;
    };
    std::mutex s_swapMutex;
    std::deque<SwapRecord> s_swaps;
    std::atomic<uint64_t> s_immediateSwaps{ 0 }, s_unmatchedSwaps{ 0 };

    // NFSMW_HFR_PROBE=1: the matrices RenderFlares reads (each car's matrix as
    // drawn), and the copies that write them.
    std::mutex s_probeMutex;
    std::unordered_set<uint32_t> s_probeSources, s_probeWriters;
}

namespace hfr
{
    void Init()
    {
#ifdef __ANDROID__
        port::adpf::Start();
#endif
        // Verified on the Galaxy S25 Ultra (port/port_fps.cpp HighRateReady): NFSMW_HFR_CARBON=0 turns it off.
        const char* verified = std::getenv("NFSMW_HFR_CARBON");
        bool wanted = settings::GetBool(settings::Id::SmoothMotion);
#ifdef __ANDROID__
        // Android: our frame-rate target decides (Settings > Graphics > Target FPS above 60), not settings.toml's
        // smooth_motion (the menu's change only reached it once the runtime's settings were saved: a launch at 120
        // ran at 60). NFSMW_HFR=0/1 still forces it for a run.
        if (!std::getenv("NFSMW_HFR"))
            wanted = port::PeekTargetFps() > 60;
#endif
        const bool asked = wanted && !(verified && verified[0] == '0') && !std::getenv("NFSC_SAFE_MODE");
        s_enabled = hc::kHooksReady && asked;
        if (asked && !hc::kHooksReady)
            fprintf(stderr, "[hfr] Smooth Motion asked for, but NFS: Carbon's hooks aren't connected yet (game/carbon/hfr_carbon.h, "
                            "SB_CARBON_HFR_HOOKS): off, the game at 60 pictures a second\n");
#ifdef __ANDROID__
        if (s_enabled)
        {
            const char* adaptive = std::getenv("NFSC_HFR_ADAPTIVE");
            // (Steady frame rate, port::SteadyWanted: the adaptive rule, the player's choice.)
            s_fixedRate = !(adaptive && adaptive[0] == '1') && !port::SteadyWanted();
            fprintf(stderr, "[hfr] %s\n", s_fixedRate ? "the chosen rate is kept: no going back to 60 for the load, the heat or our settings; "
                                                        "in-between pictures for every step they fit in, never at the cost of the game's own "
                                                        "(2 s only after a resume or a new refresh grid; NFSC_HFR_ADAPTIVE=1: adaptive as before; "
                                                        "NFSC_HFR_SHARE=0: every step, whatever they cost)"
                                                      : "adaptive (NFSC_HFR_ADAPTIVE=1): back to 60 while two pictures a step don't fit or "
                                                        "the phone is hot");
        }
#endif
        if (s_enabled)
        {
            s_load.Configure({ s_loadCheck, !kApple, (s_liteSkip & ~s_forcedSkip) != 0, s_fixedRate });
            fprintf(stderr, "[hfr] Smooth Motion (NFS: Carbon): each world step drawn as often as the display shows pictures between two "
                            "guest vblanks; in-between pictures leave out %s, and %s more while the load check finds them too heavy\n",
                core::SkipNames(s_forcedSkip).c_str(), core::SkipNames(s_liteSkip & ~s_forcedSkip).c_str());
        }
        const char* v = std::getenv("NFSMW_HFR_RENDER2");
        s_render2 = s_enabled || (hc::kHooksReady && v && v[0] == '1');
        if (s_probe)
            fprintf(stderr, "[hfr] NFSMW_HFR_PROBE=1: logging the cars' matrices as drawn and what writes them\n");
    }
    bool Enabled() { return s_enabled; }
    bool Render2() { return s_render2; }
    bool InBetween() { return s_inBetween.load(std::memory_order_acquire); }
    float InBetweenFraction() { return s_fraction.load(std::memory_order_relaxed); }
    float OwnFraction() { return s_ownFraction.load(std::memory_order_acquire); }
    int64_t PictureTarget() { return s_target.load(std::memory_order_relaxed); }
    void NoteSwap(float) {}
    void NoteFrameCost(double cpMs, double gpuMs, bool hadBetween)
    {
#ifdef __ANDROID__
        // Android's performance hints: the step's work against a share of its period (port/port_adpf.cpp).
        const double stepNs = video::GuestVblank().PeriodNs() * double(video::GuestVblankDivider());
        port::adpf::ReportStep(int64_t(cpMs * 1e6), int64_t(gpuMs * 1e6), int64_t(stepNs > 0 ? stepNs : 1e9 / 60.0));
#endif
        if (!s_enabled)
            return;
#ifdef __ANDROID__
        // A phone's clocks follow the load (DVFS): the same work takes twice as long at half the clock, and the
        // governors keep the GPU ~80 % busy whatever the frame rate. The costs are judged as at kRefShare of the top
        // clocks (the command processor's core's, the GPU's), or at the cap the system sets when lower (a hot
        // phone: the Galaxy's GPU capped at 525-734 MHz, its prime cores at 1.96 GHz): two pictures a step that fit
        // there are affordable, the clocks will rise to them; ones that need more are not (the phone would run hot).
        constexpr double kRefShare = 0.8;
        if (const double c = port::adpf::CpuClockFactor(kRefShare); c > 0.05)
            cpMs *= c;
        if (const double g = port::adpf::GpuClockFactor(kRefShare); g > 0.05 && gpuMs > 0)
            gpuMs *= g;
#endif
        if (s_fixedRate)
        {
            const uint64_t us = uint64_t(std::max(0.0, std::max(cpMs, gpuMs)) * 1000.0);
            s_shareWin.frames.fetch_add(1, std::memory_order_relaxed);
            if (hadBetween)
            {
                s_shareWin.between.fetch_add(1, std::memory_order_relaxed);
                s_shareWin.withUs.fetch_add(us, std::memory_order_relaxed);
            }
            else
                s_shareWin.withoutUs.fetch_add(us, std::memory_order_relaxed);
        }
        s_load.Note(cpMs, gpuMs, hadBetween, SteadyNs(), [](const std::string& line) { fprintf(stderr, "[hfr] %s\n", line.c_str()); });
    }
    void NotePictureCost(bool between, double cpMs, uint64_t draws, uint64_t passes)
    {
        if (!s_enabled)
            return;
        s_load.NotePictureCost(between, cpMs);
        static uint64_t pictures = 0, n[2] = {}, d[2] = {}, p[2] = {};
        static double cp[2] = {};
        const int k = between ? 1 : 0;
        n[k]++;
        d[k] += draws;
        p[k] += passes;
        cp[k] += cpMs;
        if (++pictures % 1200)
            return;
        auto avg = [&](int i, double v) { return n[i] ? v / double(n[i]) : 0.0; };
        fprintf(stderr, "[hfr] command processor per picture: in-between %llu, %.2f ms, %.0f draws, %.1f passes; real %llu, %.2f ms, %.0f draws, "
                        "%.1f passes; passes left out: %llu shadow, %llu mirror, %llu environment, %llu luminance; %llu in-between swaps made "
                        "immediate, %llu callbacks without a record\n",
            (unsigned long long)n[1], avg(1, cp[1]), avg(1, double(d[1])), avg(1, double(p[1])), (unsigned long long)n[0], avg(0, cp[0]),
            avg(0, double(d[0])), avg(0, double(p[0])), (unsigned long long)s_skipped[0].exchange(0), (unsigned long long)s_skipped[1].exchange(0),
            (unsigned long long)s_skipped[2].exchange(0), (unsigned long long)s_skipped[3].exchange(0),
            (unsigned long long)s_immediateSwaps.exchange(0), (unsigned long long)s_unmatchedSwaps.exchange(0));
        n[0] = n[1] = d[0] = d[1] = p[0] = p[1] = 0;
        cp[0] = cp[1] = 0;
    }
    // The presenter (off Apple's systems): a picture shown on another
    // refresh than the others (a ghost): an even 60 at once, for a while.
    void NoteLatePicture()
    {
        if (s_enabled && !kApple)
            s_load.NoteLatePicture();
    }
    // The vblank lock moved new frames to another refresh: a cut of ours. Not at a chosen rate (on the owner's Galaxy
    // it came as the HUD went up or down, 2 s at 60 each time): the in-between pictures follow the lock's new hold.
    void NoteHoldChange()
    {
        if (s_enabled && !kApple && !s_fixedRate)
            s_load.RequestSixty(kCutHoldNs, 2);
    }
}

namespace hfr::carbon
{
    void NoteSwapRecorded(uint32_t frontVirtual, bool between)
    {
        if (!s_enabled)
            return;
        std::lock_guard lock(s_swapMutex);
        s_swaps.push_back({ frontVirtual & 0x1FFFF000u, between });
        static int logged = 0;
        if (logged < 6 && ++logged)
            fprintf(stderr, "[hfr] swap recorded: front %08X%s\n", frontVirtual, between ? " (in-between)" : "");
        while (s_swaps.size() > 16)
            s_swaps.pop_front();
    }

    // D3D's swap interrupt callback's argument (game/carbon/movie_pacing.cpp):
    // the frame's address in the high 20 bits, the interval code in bits 8-11
    // (1: ONE), the "immediate" threshold (percent of a vblank) in the low
    // byte; the callback targets one interval after the last frame's target
    // (device +16180), or the vblank under way when that has passed and less
    // of it has gone than the threshold, and flips at once when the target is
    // the vblank under way. An in-between picture: the last target put an
    // interval back and the threshold at 100%, so it is flipped now and the
    // next real picture targets the next vblank, as Most Wanted's immediate
    // in-between swaps. TO VERIFY with the game (SMOOTH.md 4): the reading of
    // the callback is upstream's.
    void SwapCallback(uint8_t* base, uint32_t& argument)
    {
        if (!s_enabled)
            return;
        bool between = false, found = false;
        {
            std::lock_guard lock(s_swapMutex);
            // Carbon's game passes 0 as the frame's address (the argument is
            // 0x100: interval ONE, threshold 0; measured), so the callbacks
            // are paired with the VdSwaps in order: one each, both in the
            // order the ring has them. A frame address, when there is one,
            // still has to match.
            const uint32_t frame = argument & 0x1FFFF000u;
            while (!s_swaps.empty())
            {
                const SwapRecord r = s_swaps.front();
                s_swaps.pop_front();
                if (frame == 0 || r.frame == frame)
                {
                    between = r.between;
                    found = true;
                    break;
                }
            }
        }
        if (!found)
        {
            if (s_unmatchedSwaps.fetch_add(1, std::memory_order_relaxed) < 6)
                fprintf(stderr, "[hfr] swap callback %08X (frame %08X) matches no recorded swap\n", argument, argument & 0x1FFFF000u);
            return;
        }
        if (!between)
            return;
        // VdGlobalDevice's import (0x82000988) points at the device pointer (movie_pacing.cpp).
        constexpr uint32_t kDevicePointer = 0x82000988, kDeviceVblanks = 16172, kDeviceTarget = 16180;
        const uint32_t device = PPC_LOAD_U32(PPC_LOAD_U32(kDevicePointer));
        if (!device)
            return;
        const uint32_t interval = std::max<uint32_t>((argument >> 8) & 0xF, 1);
        PPC_STORE_U32(device + kDeviceTarget, PPC_LOAD_U32(device + kDeviceVblanks) - interval);
        argument = (argument & ~0xFFu) | 100u;
        s_immediateSwaps.fetch_add(1, std::memory_order_relaxed);
    }

    void ProbeRingWrite(uint8_t* base, uint32_t info, uint32_t src)
    {
        if (!s_probe)
            return;
        std::lock_guard lock(s_probeMutex);
        if (s_probeSources.size() < 64 && s_probeSources.insert(src).second)
            fprintf(stderr, "[hfr] probe: RenderFlares (CarRenderInfo %08X) reads a car's matrix as drawn at %08X (CarRenderInfo %+d)\n", info, src,
                int(int64_t(src) - int64_t(info)));
    }

    void ProbeMatrixCopy(uint8_t* base, uint32_t lr, uint32_t dst, uint32_t src)
    {
        if (!s_probe)
            return;
        std::lock_guard lock(s_probeMutex);
        if (s_probeSources.count(dst) && s_probeWriters.size() < 32 && s_probeWriters.insert(lr).second)
            fprintf(stderr, "[hfr] probe: the matrix copy returning to %08X writes it (%08X from %08X): the car's render update\n", lr, dst, src);
    }
}

#if SB_CARBON_HFR_HOOKS
// The hooks (hfr_carbon.h's names). Each overrides the recompiled function
// (weak) and calls its body, __imp__<name>, through the code above.
#define SB_CHFR_CAT2(a, b) a##b
#define SB_CHFR_CAT(a, b) SB_CHFR_CAT2(a, b)
#define SB_CHFR_IMP(name) SB_CHFR_CAT(__imp__, name)
#define SB_CHFR_DECL(name) extern "C" PPC_FUNC(SB_CHFR_IMP(name))
#define SB_CHFR_HOOK(name, body) \
    SB_CHFR_DECL(name); \
    PPC_FUNC(name) { body(ctx, base, SB_CHFR_IMP(name)); }
#define SB_CHFR_SKIP_HOOK(name, test) \
    SB_CHFR_DECL(name); \
    PPC_FUNC(name) \
    { \
        if (test) \
            return; \
        SB_CHFR_IMP(name)(ctx, base); \
    }

SB_CHFR_HOOK(SB_CARBON_HFR_RENDER_ENTRY, RenderEntry)
#ifdef SB_CARBON_HFR_CAR_UPDATE
SB_CHFR_HOOK(SB_CARBON_HFR_CAR_UPDATE, CarUpdate)
#endif
SB_CHFR_HOOK(SB_CARBON_HFR_VIEW_SETUP, ViewSetup)
SB_CHFR_HOOK(SB_CARBON_HFR_CAMERA_UPDATE, CameraUpdate)
#ifdef SB_CARBON_HFR_DEVICE_CREATE
SB_CHFR_HOOK(SB_CARBON_HFR_DEVICE_CREATE, DeviceCreate)
#endif
#ifdef SB_CARBON_HFR_LUM_READ
SB_CHFR_HOOK(SB_CARBON_HFR_LUM_READ, LuminanceRead)
#endif
#ifdef SB_CARBON_HFR_LUM_MEASURE
SB_CHFR_SKIP_HOOK(SB_CARBON_HFR_LUM_MEASURE, Skip(core::kSkipLum))
#endif
#ifdef SB_CARBON_HFR_SHADOW_PASS
SB_CHFR_SKIP_HOOK(SB_CARBON_HFR_SHADOW_PASS, Skip(core::kSkipShadow))
#endif
#ifdef SB_CARBON_HFR_SHADOW_FIT_A
SB_CHFR_SKIP_HOOK(SB_CARBON_HFR_SHADOW_FIT_A, KeepShadowFit())
#endif
#ifdef SB_CARBON_HFR_SHADOW_FIT_B
SB_CHFR_SKIP_HOOK(SB_CARBON_HFR_SHADOW_FIT_B, KeepShadowFit())
#endif
#ifdef SB_CARBON_HFR_MIRROR_PASS
SB_CHFR_SKIP_HOOK(SB_CARBON_HFR_MIRROR_PASS, Skip(core::kSkipMirror))
#endif
#ifdef SB_CARBON_HFR_ENV_PASS
SB_CHFR_SKIP_HOOK(SB_CARBON_HFR_ENV_PASS, Skip(core::kSkipEnv))
#endif
#endif
