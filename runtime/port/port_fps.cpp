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
#ifdef __ANDROID__
#include "port.h"
#include "port_fps.h"
#include "port_jni.h"
#include "port_settings.h"

#include <game/hfr.h>
#include <game/carbon/hfr_carbon.h>
#include <user/settings.h>

#include <cstdio>
#include <cstdlib>
#include <string>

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

    bool DisplayHas(int hz)
    {
        static std::string rates;
        static bool read = false;
        if (!read)
        {
            rates = jni::RefreshRates();
            read = !rates.empty();
        }
        for (const char* p = rates.c_str(); *p;)
        {
            char* end = nullptr;
            const long r = std::strtol(p, &end, 10);
            if (end == p)
            {
                p++;
                continue;
            }
            if (std::labs(r - hz) <= 1)
                return true;
            p = end;
        }
        return false;
    }

    void Apply()
    {
        // Safe mode: 60 at most, for this start only (the choice stays saved).
        const int fps = SafeMode() && (P().fps == 0 || P().fps > 60) ? 60 : P().fps;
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
        if (settings::GetBool(settings::Id::SmoothMotion) != smooth && !std::getenv("NFSC_FPS"))  // (NFSC_FPS: settings.toml left as saved)
            settings::Set(settings::Id::SmoothMotion, smooth ? 1.0 : 0.0);
        // The display: the chosen rate (0: the fastest it has), or 60.
        float hz = fps == 0 ? 1000.0f : fps > 60 ? float(fps) : 60.0f;
        // NFSC_PANEL_HZ=<hz> (env.txt, measurements only): the display asked for that rate instead (the game's own
        // rate as chosen: 60 on a 120 Hz panel, each frame held 2 refreshes).
        if (const char* v = std::getenv("NFSC_PANEL_HZ"); v && std::atoi(v) >= 30)
            hz = float(std::atoi(v));
        jni::SetRefreshRate(hz);
        jni::SetSustained(P().sustained);
        jni::KeepScreenOn(P().keepOn);
        fprintf(stderr, "[port] frame rate: target %s; the game draws %d a second%s; display asked for %s\n",
            fps > 0 ? std::to_string(fps).c_str() : fps < 0 ? "auto" : "no cap", game ? game : 60,
            fps > 60 && !HighRateReady() ? " (Smooth Motion for Carbon: its hooks, phase 2)"
            : smooth && !hfr::Enabled() ? ", Smooth Motion from the next start"
            : hfr::Enabled() ? ", and up to as many pictures as the display shows with Smooth Motion" : "",
            fps == 0 ? "its fastest rate" : std::to_string(int(hz)).append(" Hz").c_str());
    }
}
#endif
