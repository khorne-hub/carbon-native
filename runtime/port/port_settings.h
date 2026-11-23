// SPDX-License-Identifier: GPL-3.0-or-later
// nfsc-android: the port's own options (nfsc-port.ini beside the runtime's
// settings.toml), and the language of our screens. The runtime's own options
// (resolution, V-Sync, FSR, volume, deadzones...) stay in settings.toml: our
// menu sets those through user/settings.h.
#pragma once
#include <array>
#include <cstdint>
#include <filesystem>
#include <string>

namespace port
{
    enum class Lang : uint8_t { Es, En };
    enum class Steer : uint8_t { Wheel, Buttons, Slider, Tilt };

    // The pad buttons our controls and the mapping speak of (SDL_GamepadButton
    // values, so they go straight to SDL's virtual pad).
    constexpr int kPadButtons = 15;

    struct Prefs
    {
        Lang lang = Lang::Es;
        // Frame rate: 30, 60, 90, 120, 144, or 0 (no cap). Above 60 needs the
        // game's high-frame-rate mode (port_fps.cpp: phase 2); until then the
        // game runs at 60 and the display is asked for the rate.
        int fps = 60;               // -1: Auto (the runtime's: 60, or 30 while hot)
        bool sustained = false;     // Android's sustained performance mode (steady clocks, cooler)
        bool keepOn = true;         // the screen stays on while the app is in front
        bool fpsCounter = false;
        // Touch controls.
        bool touch = true;
        Steer steer = Steer::Wheel;
        float tiltRange = 30.0f;    // degrees of tilt for full lock
        float tiltDeadzone = 2.0f;  // degrees
        float tiltCenter = 0.0f;    // the calibrated rest angle (degrees)
        float steerSmooth = 0.35f;  // 0: raw, 1: very smooth
        float steerSpeed = 3.0f;    // Buttons mode: full lock in 1/n s
        float opacity = 0.75f;
        bool haptics = true;
        bool hideWithPad = true;    // hide the touch controls while a controller is used
        bool analogPedals = true;   // the pedals' depth is how far up the finger is
        std::string profile = "default";
        // Controller mapping: for each target button (SDL_GamepadButton), the
        // physical one that presses it.
        std::array<int8_t, kPadButtons> padMap{};
        // System.
        int logCapMb = 8;           // the log is cut at this size
        int logsKept = 10;          // older sessions' logs deleted
        uint32_t uiScale = 100;     // %, our screens
    };

    Prefs& P();
    void LoadPrefs();
    bool SavePrefs();
    std::filesystem::path DataDir();   // XDG_DATA_HOME/speedbreaker-carbon
    std::filesystem::path GameDir();   // NFSMW_GAME_DIR

    // Our text, in the language chosen: L("Spanish", "English").
    inline const char* L(const char* es, const char* en) { return P().lang == Lang::Es ? es : en; }
}
