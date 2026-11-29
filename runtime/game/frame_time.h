// SpeedBreaker runtime. GPL-3.0-or-later (see COPYING).
//
// Game time in whole vblanks (frame_time.cpp): each guest vblank is one world
// step, at any display rate the vblank locks to.
#pragma once
#include <cstdint>

namespace game
{
    // Since launch, for the [perf] line: game frames (main loop iterations),
    // those whose world ran no step or two and more, and those given whole
    // vblanks of time.
    // heldOne / extra (Carbon): frames whose guest vblanks and given steps disagree, the pairing behind a picture
    // the display holds 33 ms showing one step and the next 16.7 ms showing two (the car "shaking": TEMBLOR.md):
    // frames that saw 2+ vblanks and were given one, and frames that saw 0-1 and were given 2+.
    struct FrameTimeStats
    {
        uint64_t frames, noStep, multiStep, snapped, heldOne = 0, extra = 0;
    };
    FrameTimeStats GetFrameTimeStats();

    // The game time the main loop has handed its frames since launch, in ms:
    // each frame's measured time, or the whole vblanks GameFrameTime gives it
    // (1/60 s each). It moves once a frame, at the frame's start, paused or
    // not; the game draws the frame after (the nitrous trails, game/light_trails.h).
    double FrameClockMs();
}
