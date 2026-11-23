// SPDX-License-Identifier: GPL-3.0-or-later
// nfsc-android: the touch controls for racing and their editor.
//
// Controls (each can be moved, scaled, faded, hidden and saved in profiles):
//   steering: a wheel to turn with a thumb, two arrows, a slider, or tilting
//     the phone (the accelerometer; calibrated rest angle, range, deadzone);
//   gas and brake: analog pedals (how far up the pedal the finger is), or
//     digital; nitro, Speedbreaker, handbrake, camera, look back, pause (Start)
//     and the shift paddles, plus a combo button (gas + nitro);
// What each one presses is a pad button or trigger (the game's own controls:
// verify the defaults with the game, phase 2). The touch state is merged into
// player 1's pad by hid/input.cpp (MergeTouch), as the keyboard's is.
#pragma once
#include <SDL3/SDL_events.h>
#include <cstdint>
#include <string>
#include <vector>

namespace port::touch
{
    void Init();
    bool ProcessEvent(const SDL_Event& e);  // true: a finger on a control (not the UI's)
    void Update(double dt);
    void Draw();                            // the controls, or the editor
    bool Visible();                         // drawn this frame
    void ReleaseAll();                      // all fingers off (a menu opened, the app paused)
    // Off: fingers aren't taken and nothing is drawn (the missing-game screen),
    // the editor aside. On by default.
    void SetActive(bool on);
    // The editor (Settings > Touch > Edit layout, or the missing-game screen).
    void BeginEdit();
    void EndEdit();  // saves the profile
    bool Editing();
    // Profiles: touch_<name>.txt in the data folder.
    std::vector<std::string> Profiles();
    bool LoadProfile(const std::string& name);
    bool SaveProfile(const std::string& name);
    bool DeleteProfile(const std::string& name);
    void ResetLayout();
    std::string ExportText();               // the current layout as text (export)
    bool ImportText(const std::string& text);
    // Tilt: the current raw angle (degrees) and whether a sensor is there.
    bool TiltAvailable();
    float TiltAngle();
    void CalibrateTilt();                   // the current angle becomes the centre
    // hid/input.cpp, player 1: OR the touch buttons in (XInput bits) and take
    // the touch axes where a control is held.
    void Merge(uint16_t& buttons, float& lx, float& ly, float& rx, float& ry, float& lt, float& rt);
}
