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
// HighRateReady() is where Smooth Motion for Carbon plugs in.
#ifdef __ANDROID__
#include "port.h"
#include "port_fps.h"
#include "port_jni.h"
#include "port_settings.h"

#include <user/settings.h>

#include <cstdio>

namespace port
{
    int TargetFps() { return P().fps; }
}

namespace port::fps
{
    bool HighRateReady()
    {
        return false;  // phase 2: Smooth Motion for Carbon (game/carbon/hfr.cpp)
    }

    void Apply()
    {
        const int fps = P().fps;
        // The game's rate (the runtime's Frame Rate: 30, 60 or Auto).
        const int game = fps == 30 ? 30 : fps < 0 ? settings::kFrameRateAuto : 60;
        if (settings::GetInt(settings::Id::FrameRate) != game)
            settings::Set(settings::Id::FrameRate, game);
        // No cap: V-Sync off; any cap: on (the display paces the pictures).
        const bool vsync = fps != 0;
        if (settings::GetBool(settings::Id::VSync) != vsync)
            settings::Set(settings::Id::VSync, vsync ? 1.0 : 0.0);
        // The display: the chosen rate (0: the fastest it has), or 60.
        const float hz = fps == 0 ? 1000.0f : fps > 60 ? float(fps) : 60.0f;
        jni::SetRefreshRate(hz);
        jni::SetSustained(P().sustained);
        jni::KeepScreenOn(P().keepOn);
        fprintf(stderr, "[port] frame rate: target %s; the game draws %d a second%s; display asked for %s\n",
            fps > 0 ? std::to_string(fps).c_str() : fps < 0 ? "auto" : "no cap", game ? game : 60, fps > 60 && !HighRateReady() ? " (Smooth Motion for Carbon: phase 2)" : "",
            fps == 0 ? "its fastest rate" : std::to_string(int(hz)).append(" Hz").c_str());
    }
}
#endif
