// SPDX-License-Identifier: GPL-3.0-or-later
// nfsc-android: the frame-rate target (Settings > Graphics > Presentation >
// Target FPS: Auto, 30, 60, 90 and 120 where the display has them, no cap).
//
// How the game is tied to 60 (game/carbon/frame_time.cpp): its main loop hands
// each frame its measured time, and the world runs a fixed-step accumulator of
// 1/60 s steps (sub_82529BE0: below one step nothing runs, else k = acc x 60
// steps, 1 to 8), with no interpolation: a frame's picture is its steps'
// state. The runtime gives each frame whole guest vblanks of 1/60 s (the guest
// vblank is a 60 Hz clock, video::GuestVblank). More than 60 pictures a second
// are Smooth Motion's in-between pictures (game/carbon/hfr.cpp, Most Wanted's
// path A): the world, the physics, the AI, the race clock, the audio and the
// movies stay at 60 steps a second exactly as at 60, and each step is drawn
// once more between the last one and it, from the cars' and cameras' poses
// blended half-way (the render's side effects put back after it). Measured on
// the Galaxy S25 Ultra (at 120 Hz).
//
// 30 is the runtime's own 30 (one guest vblank every other refresh, two steps
// a frame, the speed kept); no cap turns V-Sync off (the newest picture at
// once; still 60 a second from the game). 90/120 turn Smooth Motion on: the
// setting is read at launch (D3D's command buffers are sized for it then), so
// it applies from the next start; each step is then drawn as often as the
// display shows pictures between two guest vblanks: 2 at 120 Hz (the guest
// vblank locked to every 2nd refresh, timed by the driver's reports,
// VK_GOOGLE_display_timing), 1-2 at 90 Hz (its grid). The chosen rate is kept:
// no going back to 60 for the load, the heat or our settings (the owner's call);
// every step gets its in-between picture, always (with generated ones chosen,
// one made for each of the game's pictures instead, video/frame_gen.h; 2 s
// without only after a resume from the background or a new refresh grid);
// NFSC_HFR_ADAPTIVE=1 brings
// back the load check (an even 60 while two pictures a step don't fit, judged
// as at 80 % of the top clocks) and the thermal rule. Auto stays adaptive (60,
// or 30 while hot). 144 isn't offered (Smooth Motion doesn't pace it evenly).
//
// The system may keep the display at 60 for the app whatever it asks
// (HeldAt60). On the moto g06 power (Android 15, MediaTek) the system's game
// detection ("[GameDetection] ... flag: game" in the logcat) sets the user's
// peak refresh rate to 60 while a game is in front (back to 120 when it
// closes): DisplayModeDirector's PRIORITY_USER_SETTING_PEAK_REFRESH_RATE vote
// (0-60 Hz) outranks the app's mode request (preferredDisplayModeId at 90 Hz,
// PRIORITY_APP_REQUEST_BASE_MODE_REFRESH_RATE) and SurfaceFlinger's policy is
// 0-60 Hz, so no request of the app's (the window's mode, the surface's
// setFrameRate) gets 90 or 120 there (nfsc-hz, 2026-11-29). Then the game runs
// as at 60: nothing in between (the presenter's refresh multiple is 1 already),
// nothing made, logged once; our menu says so and shows the display's rate.
// What the player chose and settings.toml stay as saved.
#ifdef __ANDROID__
#include "port.h"
#include "port_fps.h"
#include "port_jni.h"
#include "port_settings.h"

#include <game/hfr.h>
#include <game/carbon/hfr_carbon.h>
#include <user/settings.h>
#include <video/presenter.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace port
{
    int TargetFps() { return P().fps; }
}

namespace port::fps
{
    bool HighRateReady()
    {
        // Verified on the Galaxy S25 Ultra at 120 Hz (nfsc-g120, G120.md): the world at 60 steps, an in-between
        // picture each (kept at the chosen rate: game/carbon/hfr.cpp s_fixedRate). NFSMW_HFR_CARBON=0: off (above 60 only asks
        // the display for its rate, as before).
        const char* v = std::getenv("NFSMW_HFR_CARBON");
        return hfr::carbon::kHooksReady && !(v && v[0] == '0') && !SafeMode();
    }

    namespace
    {
        // The display's rates (Display.getSupportedModes at the current size, each once), lowest first.
        const std::vector<int>& RateList()
        {
            static std::vector<int> rates;
            static bool read = false;
            if (!read)
            {
                const std::string text = jni::RefreshRates();
                read = !text.empty();
                rates.clear();
                for (const char* p = text.c_str(); *p;)
                {
                    char* end = nullptr;
                    const long r = std::strtol(p, &end, 10);
                    if (end == p)
                    {
                        p++;
                        continue;
                    }
                    if (r > 0 && std::find(rates.begin(), rates.end(), int(r)) == rates.end())
                        rates.push_back(int(r));
                    p = end;
                }
                std::sort(rates.begin(), rates.end());
            }
            return rates;
        }

        // The target in effect: safe mode, 60 at most, for this start only (the choice stays saved).
        int Chosen() { return SafeMode() && (P().fps == 0 || P().fps > 60) ? 60 : P().fps; }

        std::atomic<bool> s_held{ false };
        std::atomic<float> s_displayHz{ 0.0f };
        std::chrono::steady_clock::time_point s_lowSince{};
        bool s_heldSeen = false;  // held once in this run: the next time from the first check (no 2 s again)

        // The panel's rate as asked (jni::SetRefreshRate: Apply, PanelTick) and when, and the rate the target asks
        // while in-between pictures are shown (Apply's).
        float s_askedHz = 0.0f, s_highHz = 0.0f;
        std::chrono::steady_clock::time_point s_askedAt{};
        bool s_panelFollows = false;  // PanelTick decides: 90/120 chosen, no NFSC_PANEL_HZ

        void Ask(float hz, const char* why, bool force = false)
        {
            if (hz == s_askedHz && !force)
                return;
            s_askedHz = hz;
            s_askedAt = std::chrono::steady_clock::now();
            jni::SetRefreshRate(hz);
            static int lines = 0;
            if (why && lines < 200)
            {
                lines++;
                fprintf(stderr, "[port] display asked for %s: %s\n", hz >= 1000.0f ? "its fastest rate" : (std::to_string(int(hz)) + " Hz").c_str(), why);
            }
        }
    }

    // The panel follows what is shown (the owner, 2026-11-29: "si el juego da o está a 60 fps, que la pantalla no esté
    // a 120 Hz", the battery and the heat a 120 Hz panel costs showing 60). With 90/120 chosen, the chosen rate while
    // in-between pictures are shown (video::BetweenPicturesDue: generated ones with the game's HUD up, redrawn ones
    // every step, our menus closed), 60 Hz otherwise: menus, the pause, loads, movies, results, our menu. Up at once,
    // down after a second without any. The game's rate, the target, the in-between pictures and settings.toml are as
    // before: only the panel changes (the guest vblank's lock follows it in half a second, video/refresh_fit.h
    // SetKnownHz). Auto, 60 and 30 ask 60 Hz and no cap its fastest, as before. Main thread, each frame.
    void PanelTick()
    {
        if (!s_panelFollows)
            return;
        const bool due = video::BetweenPicturesDue();
        Ask(due ? s_highHz : 60.0f, due ? "in-between pictures shown" : "60 shown (no in-between pictures for a second)");
    }

    bool PanelSwitching()
    {
        return s_askedAt != std::chrono::steady_clock::time_point{} && std::chrono::steady_clock::now() - s_askedAt < std::chrono::seconds(3);
    }

    bool DisplayHas(int hz)
    {
        for (const int r : RateList())
            if (std::abs(r - hz) <= 1)
                return true;
        return false;
    }

    std::string Rates()
    {
        std::string s;
        for (const int r : RateList())
            s += (s.empty() ? "" : ", ") + std::to_string(r);
        return s;
    }

    bool HeldAt60() { return s_held.load(std::memory_order_relaxed); }
    float DisplayHz() { return s_displayHz.load(std::memory_order_relaxed); }

    void NoteDisplayRate(float hz)
    {
        if (!(hz > 0.0f))
            return;
        s_displayHz.store(hz, std::memory_order_relaxed);
        const int fps = Chosen();
        const auto now = std::chrono::steady_clock::now();
        // 60 asked by PanelTick (nothing in between shown): the display at 60 says nothing about the system's hold.
        if (fps > 60 && hz <= 61.5f && s_askedHz <= 61.5f)
        {
            s_lowSince = {};
            return;
        }
        // (61.5: the refresh fit's limit for 60 Hz, video/refresh_fit.h. A switch the system grants takes ~0.6 s:
        // 2 s keep it from counting, at the start or a change in our menu, counted from the ask.)
        if (fps > 60 && hz <= 61.5f && now - s_askedAt < std::chrono::seconds(2))
            return;
        if (fps <= 60 || hz > 61.5f)
        {
            s_lowSince = {};
            if (s_held.exchange(false, std::memory_order_relaxed))
                fprintf(stderr, "[port] frame rate: the display runs at %.0f Hz now, target %s: no longer held at 60\n", hz,
                    fps > 0 ? std::to_string(fps).c_str() : fps < 0 ? "auto" : "no cap");
            return;
        }
        if (s_lowSince == std::chrono::steady_clock::time_point{})
            s_lowSince = now;
        if (s_held.load(std::memory_order_relaxed) || (!s_heldSeen && now - s_lowSince < std::chrono::seconds(2)))
            return;
        s_held.store(true, std::memory_order_relaxed);
        s_heldSeen = true;
        fprintf(stderr, "[port] frame rate: target %d, but the display stays at %.0f Hz: the system keeps it there for this app "
                        "(its own limit, above the app's request for %d Hz); the game runs as at 60: nothing in between, nothing "
                        "made (the choice and settings.toml as saved)\n",
            fps, hz, fps);
    }

    void Apply()
    {
        const int fps = Chosen();
        // The game's rate (the runtime's Frame Rate: 30, 60 or Auto).
        // Steady frame rate (SteadyWanted): 60, or 90/120 with generated in-between pictures, as Auto (an even 30
        // when 60 isn't held; at 120 the presenter then makes three pictures between each two of the game's).
        const bool steady = SteadyWanted() && (fps == 60 || (fps > 60 && FrameGenWanted()));
        const int game = fps == 30 ? 30 : fps < 0 || steady ? settings::kFrameRateAuto : 60;
        if (settings::GetInt(settings::Id::FrameRate) != game)
            settings::Set(settings::Id::FrameRate, game);
        // No cap: V-Sync off; any cap: on (the display paces the pictures).
        const bool vsync = fps != 0;
        if (settings::GetBool(settings::Id::VSync) != vsync)
            settings::Set(settings::Id::VSync, vsync ? 1.0 : 0.0);
        // Smooth Motion above 60 (from the next start), where it is connected.
        const bool smooth = fps > 60 && HighRateReady();
        // (The stored value, what settings.toml gets: GetBool is the one in effect, the start's. Compared with it,
        // 120 -> 60 -> 120 in one run left smooth_motion=false saved, and Redrawn asked for a restart.)
        if ((settings::GetStoredValue(settings::Id::SmoothMotion) != 0.0) != smooth && !std::getenv("NFSC_FPS"))  // (NFSC_FPS: settings.toml left as saved)
            settings::Set(settings::Id::SmoothMotion, smooth ? 1.0 : 0.0);
        // The display: the chosen rate (0: the fastest it has), or 60.
        float hz = fps == 0 ? 1000.0f : fps > 60 ? float(fps) : 60.0f;
        // NFSC_PANEL_HZ=<hz> (env.txt, measurements only): the display asked for that rate instead (the game's own
        // rate as chosen: 60 on a 120 Hz panel, each frame held 2 refreshes).
        const char* panel = std::getenv("NFSC_PANEL_HZ");
        if (panel && std::atoi(panel) >= 30)
            hz = float(std::atoi(panel));
        // 90/120: the chosen rate only while in-between pictures are shown (PanelTick), else 60. (Asked again even
        // when the same: a resume's new surface needs its own request.)
        s_highHz = hz;
        s_panelFollows = fps > 60 && !(panel && std::atoi(panel) >= 30);
        Ask(s_panelFollows && !video::BetweenPicturesDue() ? 60.0f : hz, nullptr, true);
        jni::SetSustained(P().sustained);
        jni::KeepScreenOn(P().keepOn);
        fprintf(stderr, "[port] frame rate: target %s; the game draws %d a second%s; display asked for %s\n",
            fps > 0 ? std::to_string(fps).c_str() : fps < 0 ? "auto" : "no cap", game ? game : 60,
            fps > 60 && !HighRateReady() ? " (Smooth Motion for Carbon: its hooks, phase 2)"
            : smooth && !hfr::Enabled() ? ", Smooth Motion from the next start"
            : hfr::Enabled() ? ", and up to as many pictures as the display shows with Smooth Motion" : "",
            fps == 0 ? "its fastest rate" : s_panelFollows ? (std::to_string(int(hz)) + " Hz while in-between pictures are shown, 60 Hz otherwise").c_str()
                                          : std::to_string(int(hz)).append(" Hz").c_str());
    }
}
#endif
