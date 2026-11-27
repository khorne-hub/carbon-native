// SPDX-License-Identifier: GPL-3.0-or-later
// nfsc-android: the touch controls for racing and their editor.
//
// Racing (as mobile racing games): steering on the left (arrows by default; a
// wheel, a slider or tilting the phone), gas and brake pedals on the right
// (analog: how far up the pedal the finger is), nitro, handbrake,
// Speedbreaker, look back, change view, pause and EVENT; crew, map, reset,
// the shift paddles and a gas + nitro combo are in the editor, hidden. A drag
// on the free part of the screen turns the camera round the car.
// Menus (the game's front end and its pause menu, found from the game's state
// on its own): tap to choose (A), slide to move (the D-pad), two fingers
// sideways for tabs (LB / RB), BACK, and MORE for X / Y / LB / RB / LT / RT /
// START; or, with Touch > Controller-style controls, a D-pad and A/B/X/Y.
// The gear, in the top row by PAUSE, in the race and the menus: a clean tap opens
// our menu (as Android's Back), held on it opens this editor; with the controls
// hidden (a controller, Touch off) it stays alone, fainter, as in our Monster
// Hunter ports. The editor also moves and sizes the FPS counter.
// Each control can be moved, scaled, faded, hidden and saved in profiles. The
// touch state is merged into player 1's pad by hid/input.cpp (MergeTouch), as
// the keyboard's is.
#pragma once
#include <SDL3/SDL_events.h>
#include <imgui.h>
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
    // The editor (Settings > Touch > Edit layout, the missing-game screen, a long press on the gear).
    void BeginEdit();
    // The editor on its layer of the game's HUD (Settings > Customize the game's HUD).
    void BeginEditHud();
    void EndEdit();  // saves the profile
    void CancelEdit();  // the layout and profile as the editor opened, nothing written
    void EditorBack();  // Back in the editor: the question closes; else with changes it asks, without them it cancels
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
    // The touch camera (a drag on the free part of the screen while racing, or a controller's right stick):
    // radians to turn the player's view round the car (game/carbon/hfr.cpp, the camera hook), 0 when none. The
    // game has no free look of its own (its camera actions are look back, pull back and change view; the right
    // stick up and down shifts gears).
    float CameraYaw();
    // And to raise it over the car (+) or lower it (-), round the same point.
    float CameraPitch();
    // hid/input.cpp, every frame: player 1's controller right stick (-1..1, XInput's way: up positive), its
    // deadzone applied; while racing it moves the camera as the drag does.
    void PadCamera(float rx, float ry);
    // The game racing (its flow state 6) and not paused: the renderer's 3D resolution (port::SceneScalePercent) applies.
    bool RacingUnpaused();
    // Racing, its pause menu included: the renderer's 3D resolution holds there too (the world behind the pause
    // menu is drawn again each frame and blurred: at 1x it cost a Mali-G57 ~130 ms of GPU a frame, 7-9 fps).
    // NFSC_PAUSE_FULL=1: the pause at 1x, as before.
    bool RacingScene();
    // The editor moved a part of the game's HUD just now: the game, frozen under the editor, runs 50 ms of every
    // 100 for a moment so it draws its HUD where it now goes (as our Monster Hunter ports' editor does).
    bool HudPreviewRuns();
    // The FPS counter's plate (theme::DrawPerfHud): its top left corner, in pixels, and its size (1: as it comes). The
    // editor moves and sizes it as a control, kept in the profile; not moved, its own place at the top left.
    void CounterPlace(ImVec2& corner, float& scale);
}
