// SPDX-License-Identifier: GPL-3.0-or-later
// nfsc-android: the frame-rate target (Settings > Performance > Frame rate:
// 30, 60, 90, 120, 144, no cap).
//
// How the game is tied to 60 (game/carbon/frame_time.cpp): its main loop hands
// each frame its measured time, and the world runs a fixed-step accumulator of
// 1/60 s steps (sub_82529BE0: below one step nothing runs, else k = acc x 60
// steps, 1 to 8), with no interpolation: a frame's picture is its steps'
// state. The runtime gives each frame whole guest vblanks of 1/60 s (the guest
// vblank is a 60 Hz clock, video::GuestVblank). Drawing more than 60 pictures a
// second therefore needs in-between pictures, as SpeedBreaker for Most Wanted's
// Smooth Motion draws (game/hfr.cpp, path A: the cars' render matrices and
// the cameras blended between two steps, the render's side effects put back);
// for Carbon upstream has none yet (game/carbon/hfr.cpp is a stub) and its
// addresses must be found with the game (PREP.md, phase 2).
//
// So, until then and on purpose (the physics and the timers stay as the game
// was made for): above 60 the game still steps and draws at 60, and the display
// is asked for the chosen rate (each picture shown for whole refreshes: 2 at
// 120 Hz, the presenter's refresh fit); 30 is the runtime's own 30 (one guest
// vblank every other refresh, two steps a frame, the speed kept); no cap turns
// V-Sync off (the newest picture at once; still 60 a second from the game).
// Smooth Motion for Carbon (game/carbon/hfr.cpp, nfsc-120): its core and the
// presenter's side are in; the hooks into the game's code are connected once
// they are found in the XEX (game/carbon/hfr_carbon.h, SB_CARBON_HFR_HOOKS).
// Then a target above 60 (not "no cap": that has no V-Sync to time pictures
// by) turns it on: the setting is read at launch (D3D's command buffers are
// sized for it then), so it applies from the next start. Each step is then
// drawn as often as the display shows pictures between two guest vblanks:
// 2 at 120 Hz (the guest vblank locked to every 2nd refresh, timed by the
// driver's reports, VK_GOOGLE_display_timing), 1-2 at 90 Hz (its grid); 144
// Hz isn't offered (SteamOS measured it uneven), so 144 shows 60 pictures.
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

namespace port
{
    int TargetFps() { return P().fps; }
}

namespace port::fps
{
    bool HighRateReady()
    {
        // Carbon's Smooth Motion hooks are found but not yet verified with the game on a 120 Hz phone: until they
        // are, above 60 only asks the display for its rate (no in-between pictures). NFSMW_HFR_CARBON=1 tries them.
        const char* v = std::getenv("NFSMW_HFR_CARBON");
        return hfr::carbon::kHooksReady && v && v[0] == '1' && !SafeMode();
    }

    void Apply()
    {
        // Safe mode: 60 at most, for this start only (the choice stays saved).
        const int fps = SafeMode() && (P().fps == 0 || P().fps > 60) ? 60 : P().fps;
        // The game's rate (the runtime's Frame Rate: 30, 60 or Auto).
        const int game = fps == 30 ? 30 : fps < 0 ? settings::kFrameRateAuto : 60;
        if (settings::GetInt(settings::Id::FrameRate) != game)
            settings::Set(settings::Id::FrameRate, game);
        // No cap: V-Sync off; any cap: on (the display paces the pictures).
        const bool vsync = fps != 0;
        if (settings::GetBool(settings::Id::VSync) != vsync)
            settings::Set(settings::Id::VSync, vsync ? 1.0 : 0.0);
        // Smooth Motion above 60 (from the next start), where it is connected.
        const bool smooth = fps > 60 && HighRateReady();
        if (settings::GetBool(settings::Id::SmoothMotion) != smooth)
            settings::Set(settings::Id::SmoothMotion, smooth ? 1.0 : 0.0);
        // The display: the chosen rate (0: the fastest it has), or 60.
        const float hz = fps == 0 ? 1000.0f : fps > 60 ? float(fps) : 60.0f;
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
