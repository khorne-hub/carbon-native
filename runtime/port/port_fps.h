// SPDX-License-Identifier: GPL-3.0-or-later
// nfsc-android: the frame-rate target (port_fps.cpp says how it maps).
#pragma once

#include <string>

namespace port::fps
{
    // After the settings load and whenever the menu changes the rate.
    void Apply();
    // Whether the game can draw more than 60 pictures a second (Smooth Motion
    // for Carbon, phase 2). False: above 60 only the display runs faster.
    bool HighRateReady();
    // Whether the display has a mode within 1 Hz of `hz` (Display.getSupportedModes, at the current size).
    bool DisplayHas(int hz);
    // The display's rates, lowest first ("60, 90, 120").
    std::string Rates();
    // The display's rate as the app sees it, once a second (port.cpp Update). 90/120 chosen and the display at 60 Hz
    // or less for 2 s (sooner once seen in this run): held at 60, logged once, checked again at each change.
    void NoteDisplayRate(float hz);
    // 90/120 chosen while the system keeps the display at 60 Hz or less for this app (a moto g06 power: its game
    // detection caps games at 60, above the app's request): the game runs as at 60, nothing in between, nothing made.
    // The choice and settings.toml stay as saved. Any thread.
    bool HeldAt60();
    // The display's rate at the last check (0: not known yet).
    float DisplayHz();
    // Main thread, each frame (port.cpp Update): with 90/120 chosen, the panel at that rate while in-between pictures
    // are shown (video::BetweenPicturesDue), at 60 Hz otherwise (port_fps.cpp says why).
    void PanelTick();
    // A rate asked in the last 3 s: the display's rate is read more often meanwhile (port.cpp), so the guest vblank's
    // lock follows a switch within a tenth of a second.
    bool PanelSwitching();
}
