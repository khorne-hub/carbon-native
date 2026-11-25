// SPDX-License-Identifier: GPL-3.0-or-later
// nfsc-android: the frame-rate target (port_fps.cpp says how it maps).
#pragma once

namespace port::fps
{
    // After the settings load and whenever the menu changes the rate.
    void Apply();
    // Whether the game can draw more than 60 pictures a second (Smooth Motion
    // for Carbon, phase 2). False: above 60 only the display runs faster.
    bool HighRateReady();
    // Whether the display has a mode within 1 Hz of `hz` (Display.getSupportedModes, at the current size).
    bool DisplayHas(int hz);
}
