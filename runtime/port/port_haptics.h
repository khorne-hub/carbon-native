// SPDX-License-Identifier: GPL-3.0-or-later
// nfsc-android: the game's rumble on the phone's own vibrator (Touch > Game rumble on the phone, Prefs::phoneRumble),
// with or without a controller, as our Monster Hunter ports' PhoneRumble (MHGU runtime/haptics.c). Android's Vibrator
// is reached by JNI from here (no class of the app's: an APK from before has all it needs).
#pragma once
#include <cstdint>

namespace port::haptics
{
    // hid/input.cpp, every frame (the main thread): player 1's rumble as the game asked for it (XInput's two motors,
    // before the controller's Vibration setting). `allowed` false: one of our screens is up or the game is frozen,
    // and the phone stops. Short one-shots renewed while it lasts (a stalled thread can't leave the phone buzzing);
    // nothing crosses JNI while nothing changes.
    void Rumble(uint16_t low, uint16_t high, bool allowed);
    // At once (the app going to the background).
    void Stop();
    // A short pulse at the strength chosen, for the menu's row (feel it while choosing).
    void Sample();
}
