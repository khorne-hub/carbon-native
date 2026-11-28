// SPDX-License-Identifier: GPL-3.0-or-later
// nfsc-android: the touch controls for racing and their editor (port_touch.h).
#ifdef __ANDROID__
#include <stdafx.h>
#include "port_touch.h"
#include "port_jni.h"
#include "port_pics.h"
#include "port_settings.h"
#include "port_theme.h"

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_internal.h>  // IM_PI
#include <ui/ui.h>
#include <user/settings.h>
#include <kernel/memory.h>
#if SB_GAME_CARBON
#include <game/hud_layout.h>
#include <game/ultrawide.h>
#include <video/picture_fit.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <atomic>
#include <mutex>
#include <sstream>
#include <array>
#include <map>

namespace port::touch
{
    namespace
    {
        using namespace port::theme;

        // XInput's button bits (what the game reads).
        enum : uint16_t
        {
            kUp = 0x0001, kDown = 0x0002, kLeft = 0x0004, kRight = 0x0008, kStart = 0x0010, kBack = 0x0020,
            kLS = 0x0040, kRS = 0x0080, kLB = 0x0100, kRB = 0x0200, kA = 0x1000, kB = 0x2000, kX = 0x4000, kY = 0x8000,
            // Not XInput buttons (its 0x0400/0x0800 are unused): the right stick held up / down, which is how
            // Carbon shifts gear (Merge turns them into the stick).
            kRsUp = 0x0400, kRsDown = 0x0800,
        };
        // Counter: the FPS counter's plate (Settings > Performance > the counter, drawn by theme::DrawPerfHud), which
        // the editor moves and sizes as a control; it presses nothing and our controls don't draw it.
        enum class Kind : uint8_t { Steer, Gas, Brake, Button, Counter };
        // Which screen a control belongs to: the race's, the menus' (the game's front end, or its pause menu
        // during a race), or both.
        enum Layer : uint8_t { kRace = 0, kMenu = 1, kBoth = 2, kGameHud = 3 /* the editor's layer of the game's own HUD */ };
        // Which set a control is in: the default racing-game controls (gestures in the menus), the controller-style
        // ones (a D-pad and A/B/X/Y in the menus: Touch > Controller-style controls), or both.
        enum Style : uint8_t { kAnyStyle = 0, kRacingStyle = 1, kPadStyle = 2 };

        struct Control
        {
            const char* id;
            Kind kind;
            const char* es;
            const char* en;
            float x, y, size;    // centre (fraction of the screen), scale
            uint16_t bits;       // Button: what it presses
            bool gasToo = false; // the combo: gas as well
            bool visible = true;
            float alpha = 1.0f;
            uint8_t layer = kRace;
            uint8_t style = kAnyStyle;  // the racing-game set, the controller-style set (Touch > style), or both
            bool extra = false;         // the menus' "more" buttons: shown while MORE is open
            // Live.
            SDL_FingerID finger = 0;
            bool held = false;
            float value = 0;     // pedals: depth; steer: -1..1
            float startX = 0;    // the wheel: where the thumb landed
            uint64_t downAt = 0; // when the finger landed (a quick tap is held a moment: MinHold)
            uint16_t pressBits = 0;  // what it presses, decided as the finger lands (Bits)
            bool slid = false;       // pressed by a finger that landed on another control and slid onto it
            bool tapOnly = false;    // a menu's button: it acts as the finger lets go, if it hasn't slid (TapOnly)
            float x0 = 0, y0 = 0;    // where that finger landed
        };

        // The gear: our menu (AJUSTES), as Android's Back opens it (the owner's call, 2026-11-27: as in our Monster
        // Hunter ports). Until the player moves it, its place depends on the screen's shape (GearSpot); these are the
        // values that say "not moved" in a layout (a saved one without it gets them: ImportText starts from Defaults).
        // (0.06 of the height, a little above the row's 0.08: under it the game's menus have their titles - ACTIVE
        // CREW MEMBER, the car select's TOP SPEED - on the Moto.)
        constexpr float kGearX = 0.5575f, kGearY = 0.06f;

        // Defaults. The game's own controls are to be checked with it (phase 2):
        // gas RT, brake/reverse LT, steering the left stick; the buttons below
        // are a first guess, each changeable in the editor's mapping.
        std::vector<Control> Defaults()
        {
            return {
                // The game's own default (Options > Controls, configuration 1): RT gas, LT brake/reverse, left
                // stick steer, B nitrous, X speedbreaker, A handbrake, Y crew member, LB look back, RB change
                // view, Back reset car, Start pause, right stick up/down shift, D-pad up engage event / shop,
                // D-pad left world map.
                // Racing: as mobile racing games lay them out. Steering on the left (arrows; the wheel, a slider
                // or tilting in Touch > Steering), the pedals on the right with nitro above the gas, the handbrake
                // beside the brake, Speedbreaker above it; look back, the camera and pause small along the top
                // edge, EVENT for the career's races. The rest is in the editor, hidden.
                { "steer", Kind::Steer, "DIRECCIÓN", "STEER", 0.155f, 0.80f, 1.0f, 0 },
                { "brake", Kind::Brake, "FRENO", "BRAKE", 0.715f, 0.78f, 1.0f, 0 },
                { "gas", Kind::Gas, "ACELERADOR", "GAS", 0.885f, 0.74f, 1.0f, 0 },
                { "nitro", Kind::Button, "NITRO", "NITRO", 0.885f, 0.38f, 1.0f, kB },
                { "speedbreaker", Kind::Button, "SPEED", "SPEED", 0.715f, 0.46f, 0.9f, kX },
                { "handbrake", Kind::Button, "F. MANO", "E-BRAKE", 0.565f, 0.84f, 0.85f, kA },
                { "lookback", Kind::Button, "ATRÁS", "LOOK", 0.055f, 0.48f, 0.75f, kLB },
                { "camera", Kind::Button, "CÁMARA", "CAMERA", 0.945f, 0.10f, 0.7f, kRB },
                { "pause", Kind::Button, "PAUSA", "PAUSE", 0.50f, 0.08f, 0.7f, kStart, false, true, 1.0f, kBoth },
                { "engage", Kind::Button, "EVENTO", "EVENT", 0.385f, 0.08f, 0.7f, kUp },
                // (Shown since 2026-11-25, in the top row: below it, on 4:3, it sat on the game's mirror.)
                { "crew", Kind::Button, "EQUIPO", "CREW", 0.27f, 0.08f, 0.7f, kY },
                { "map", Kind::Button, "MAPA", "MAP", 0.055f, 0.10f, 0.7f, kLeft, false, false },
                { "reset", Kind::Button, "REINICIAR", "RESET", 0.615f, 0.08f, 0.7f, kBack, false, false },
                { "shiftup", Kind::Button, "CAMBIO +", "SHIFT +", 0.615f, 0.58f, 0.75f, kRsUp, false, false },
                { "shiftdown", Kind::Button, "CAMBIO -", "SHIFT -", 0.505f, 0.66f, 0.75f, kRsDown, false, false },
                { "combo", Kind::Button, "GAS+NITRO", "GAS+NITRO", 0.80f, 0.17f, 0.8f, kB, true, false },
                // The menus, racing style: tap to choose, slide to move, two fingers sideways to change tabs
                // (gestures, see Gesture*), BACK; MORE opens the few buttons some screens ask for.
                { "back", Kind::Button, "VOLVER", "BACK", 0.06f, 0.30f, 0.8f, kB, false, true, 1.0f, kMenu, kRacingStyle },
                { "more", Kind::Button, "MÁS", "MORE", 0.94f, 0.10f, 0.7f, 0, false, true, 1.0f, kMenu, kRacingStyle },
                { "mx", Kind::Button, "X", "X", 0.835f, 0.25f, 0.62f, kX, false, true, 1.0f, kMenu, kRacingStyle, true },
                { "my", Kind::Button, "Y", "Y", 0.94f, 0.25f, 0.62f, kY, false, true, 1.0f, kMenu, kRacingStyle, true },
                { "mlb", Kind::Button, "LB", "LB", 0.835f, 0.39f, 0.62f, kLB, false, true, 1.0f, kMenu, kRacingStyle, true },
                { "mrb", Kind::Button, "RB", "RB", 0.94f, 0.39f, 0.62f, kRB, false, true, 1.0f, kMenu, kRacingStyle, true },
                { "mlt", Kind::Button, "LT", "LT", 0.835f, 0.53f, 0.62f, 0, false, true, 1.0f, kMenu, kRacingStyle, true },
                { "mrt", Kind::Button, "RT", "RT", 0.94f, 0.53f, 0.62f, 0, false, true, 1.0f, kMenu, kRacingStyle, true },
                { "mstart", Kind::Button, "START", "START", 0.8875f, 0.67f, 0.62f, kStart, false, true, 1.0f, kMenu, kRacingStyle, true },
                // The menus, controller style (Touch > Controller-style controls): the D-pad, A accept, B back,
                // X / Y / LB / RB / LT / RT what each screen's legend says.
                { "up", Kind::Button, "ARRIBA", "UP", 0.13f, 0.46f, 0.85f, kUp, false, true, 1.0f, kMenu, kPadStyle },
                { "down", Kind::Button, "ABAJO", "DOWN", 0.13f, 0.80f, 0.85f, kDown, false, true, 1.0f, kMenu, kPadStyle },
                { "left", Kind::Button, "IZQUIERDA", "LEFT", 0.055f, 0.63f, 0.85f, kLeft, false, true, 1.0f, kMenu, kPadStyle },
                { "right", Kind::Button, "DERECHA", "RIGHT", 0.205f, 0.63f, 0.85f, kRight, false, true, 1.0f, kMenu, kPadStyle },
                { "a", Kind::Button, "A", "A", 0.865f, 0.80f, 0.85f, kA, false, true, 1.0f, kMenu, kPadStyle },
                { "b", Kind::Button, "B", "B", 0.945f, 0.63f, 0.85f, kB, false, true, 1.0f, kMenu, kPadStyle },
                { "x", Kind::Button, "X", "X", 0.785f, 0.63f, 0.85f, kX, false, true, 1.0f, kMenu, kPadStyle },
                { "y", Kind::Button, "Y", "Y", 0.865f, 0.46f, 0.85f, kY, false, true, 1.0f, kMenu, kPadStyle },
                { "lt", Kind::Button, "LT", "LT", 0.055f, 0.10f, 0.7f, 0, false, true, 1.0f, kMenu, kPadStyle },
                { "lb", Kind::Button, "LB", "LB", 0.165f, 0.10f, 0.7f, kLB, false, true, 1.0f, kMenu, kPadStyle },
                { "rb", Kind::Button, "RB", "RB", 0.835f, 0.10f, 0.7f, kRB, false, true, 1.0f, kMenu, kPadStyle },
                { "rt", Kind::Button, "RT", "RT", 0.945f, 0.10f, 0.7f, 0, false, true, 1.0f, kMenu, kPadStyle },
                // Back to the race's controls (when the pause menu was closed with its own Resume and the game
                // didn't say so).
                { "torace", Kind::Button, "A LA CARRERA", "TO THE RACE", 0.62f, 0.08f, 0.7f, 0, false, true, 1.0f, kMenu, kPadStyle },
                // Our menu, in the race and in the game's menus, either style; a little smaller than the top row's
                // buttons (as the MH ports' settings button beside theirs). Last: drawn over the others, picked first
                // in the editor.
                { "gear", Kind::Button, "AJUSTES", "SETTINGS", kGearX, kGearY, 0.6f, 0, false, true, 1.0f, kBoth },
                // The FPS counter (the owner's call, 2026-11-27, as in our MH ports): at 0, 0 (not moved) its own place,
                // the top left corner, as before.
                { "fps", Kind::Counter, "CONTADOR FPS", "FPS COUNTER", 0.0f, 0.0f, 1.0f, 0, false, true, 1.0f, kBoth },
            };
        }

        std::mutex s_mutex;          // the live state: Merge reads it on the input thread
        std::vector<Control> s_controls = Defaults();
        float s_steerOut = 0;        // smoothed steering
        bool s_steerHeld = false;
        float s_steerTarget = 0;
        uint16_t s_buttons = 0;
        float s_gas = 0, s_brake = 0;
        bool s_any = false;          // anything held (Merge takes the axes)
        // Touch > Gas as a lever (Prefs::analogPedals): the gas stays where the finger left it (0..1); racing only.
        float s_gasLever = 0;
        // Speedbreaker as a switch (the owner's call, 2026-11-25): a tap turns it on and it stays on, another turns it
        // off. The game toggles it itself on each press of X (see GameSpeedbreaker), so a tap is one short press and
        // the button is lit while the game's speedbreaker is on (it goes off by itself: meter empty, race over).
        bool s_speedWas = false;     // the game's, last frame (its changes logged)
        // A controller's stick past the threshold (the touch controls hide while one is used): since when, per axis
        // (a single reading out there is the Anbernic's own stick twitching, not a player: the prologue's lost controls).
        uint64_t s_axisSince[8] = {};
        uint64_t s_gasTapAt = 0;     // the last quick tap on the lever (two in a row: back to 0)
        // Arrows (Buttons mode): fingers on the left and right arrows.
        SDL_FingerID s_leftFinger = 0, s_rightFinger = 0;
        // Tilt.
        SDL_Sensor* s_accel = nullptr;
        bool s_triedSensor = false;
        float s_tilt = 0;            // degrees, the raw angle
        // A controller in use hides the controls (P().hideWithPad).
        uint64_t s_lastPad = 0, s_lastTouch = 1;
        // The editor (s_editing: above).
        int s_selected = -1;
        SDL_FingerID s_dragFinger = 0;
        float s_dragDX = 0, s_dragDY = 0;
        bool s_dragArmed = false;    // picked, not moved yet: it moves once the finger is past the slop
        float s_dragX0 = 0, s_dragY0 = 0;
        ImVec2 s_barA, s_barB;       // the toolbar's rectangle (last frame)
        bool s_barBottom = false, s_profilesRow = false;
        // Where the player dragged the toolbar by its title line (its top-left corner), so it never covers a control for
        // good; (-1, -1): at the top or the bottom (Bar up / Bar down put it back there). Its size, the last frame's; where
        // it was when the finger took it (the finger keeps its spot on it, also after pushing it against an edge).
        ImVec2 s_barAt(-1, -1), s_barSize(0, 0), s_barGrab(0, 0);
        std::vector<std::string> s_profileList;
        int s_profileIndex = 0;

        // The game's flow state (NFS: Carbon's GameFlowManager, 0x82C7B04C +32): 6 while racing (or driving in the
        // career's world), anything else in the front end and the loading screens.
        constexpr uint32_t kGameFlowState = 0x82C7B06C;
        bool s_pauseMenu = false;     // PAUSA pressed during a race: the menus' controls until the race's come back
        bool s_wasRacing = false;
        int s_editLayer = kRace;      // the layer the editor shows
        bool s_editing = false;
        // The editor's changes wait for SAVE: its layout and profile as it opened (CANCEL / Back puts them back).
        std::vector<Control> s_editSaved;
        std::string s_editProfile;
        bool s_editAsk = false;  // "save the changes?" over the editor
        bool s_moreOpen = false;      // the menus' MORE buttons shown
        // The gear: a clean tap on it just now (our menu opens once the fingers' lock is let go: ProcessEvent), and
        // whether it is in the layout (not hidden in the editor): read by Visible, any thread.
        bool s_gearTap = false;
        std::atomic<bool> s_gearShown{ true };
        constexpr uint64_t kGearHoldMs = 700;  // held this long: the editor instead (as the MH ports' settings button)

        // The game's own HUD, part by part where the player put it (game/hud_layout.h): kept in the profile with the
        // controls, one layout a screen shape (4:3, 20:9 and 19.5:9 put the HUD and the controls in other places).
#if SB_GAME_CARBON
        namespace hud = game::hud;
        constexpr int kHudParts = hud::kPartCount;
        using HudPlace = hud::Place;
#else
        constexpr int kHudParts = 1;
        struct HudPlace
        {
            float dx = 0, dy = 0, k = 1;
            bool hidden = false;
            bool operator==(const HudPlace&) const = default;
        };
#endif
        using HudPlaces = std::array<HudPlace, kHudParts>;
        std::map<std::string, HudPlaces> s_hudSaved;  // the profile's layouts, by screen shape (AspectKey)
        HudPlaces s_hud{};            // the one in use (this screen's), given to the game
        std::string s_hudAspect;      // its shape
        std::map<std::string, HudPlaces> s_hudEditSaved;  // the editor's: as it opened
        int s_hudSel = -1;            // the part picked in the editor
        SDL_FingerID s_hudFinger = 0, s_hudPinch = 0;
        float s_hudLastX = 0, s_hudLastY = 0, s_hudPinchD0 = 0, s_hudPinchK0 = 1;
        bool s_hudArmed = false;     // a part picked, not moved yet (past the slop it moves)
        float s_hudX0 = 0, s_hudY0 = 0;
        uint64_t s_hudChangedMs = 0;  // a part moved in the editor then (the game runs a moment to draw it: HudPreviewRuns)
#if SB_GAME_CARBON
        // The defaults by screen shape (width / height in [lo, hi)): the parts moved off the corners the default
        // controls take. FE px, measured with the game (the Anbernic's 4:3, the Moto's 20:9).
        struct HudDefault
        {
            float lo, hi;
            int part;
            float dx, dy, k;
        };
        //   4:3 (the Anbernic; up to 1.6): the tachometer (under the gas pedal) at 75 % to the right edge between
        //   NITRO and the gas; its two meters (under the gas) above the brake.
        //   Wider (the Moto's 20:9, the Galaxy's 19.5:9, 16:9): the tachometer (under the brake) at 75 % in the gap
        //   between the two pedals, its meters above it.
        //   Both: the minimap (under the arrows) and its heat meter up to the top left corner, clear of BACK and the
        //   top row's buttons; the pursuit's icons (above the minimap in the game: under it now; the wingman's
        //   meter shows there in races) to its right, under the top row.
        constexpr HudDefault kHudDefaults[] = {
            { 1.0f, 1.6f, hud::kTach, 64.0f, -152.0f, 0.75f },
            { 1.0f, 1.6f, hud::kNitro, -63.0f, -73.0f, 1.0f },
            { 1.0f, 1.6f, hud::kMinimap, 27.0f, -300.0f, 1.0f },
            { 1.0f, 1.6f, hud::kHeat, 27.0f, -300.0f, 1.0f },
            { 1.0f, 1.6f, hud::kBusted, 151.0f, 12.0f, 1.0f },
            { 1.6f, 4.0f, hud::kTach, 29.0f, -30.0f, 0.75f },
            { 1.6f, 4.0f, hud::kNitro, 41.0f, -67.0f, 1.0f },
            { 1.6f, 4.0f, hud::kMinimap, -73.0f, -276.0f, 1.0f },
            { 1.6f, 4.0f, hud::kHeat, -73.0f, -276.0f, 1.0f },
            { 1.6f, 4.0f, hud::kBusted, 91.0f, 56.0f, 1.0f },
        };
#endif

        // Gestures on the free part of the screen. Menus (racing style): a tap is A, a slide steps the D-pad
        // (again every so far the finger goes on), two fingers sideways are LB / RB. Racing: a drag turns the
        // camera round the car (across) and raises or lowers it (up and down), let go and it comes back.
        struct Gesture
        {
            SDL_FingerID finger = 0, second = 0;
            float x0 = 0, y0 = 0;     // where it landed
            float ax = 0, ay = 0;     // the last step's anchor
            float sx0 = 0;            // the second finger's start (x)
            uint64_t t0 = 0, lastStep = 0;
            bool moved = false, two = false, camera = false;
            float camX = 0, camY = 0;  // the camera: -1..1 (across; up and down, + the finger going down)
            float far = 0;            // the farthest the finger got from where it landed
        } s_g;
        // Pulses: a button pressed for a moment (the game reads the pad once a frame: at 10 fps a press must last
        // 100+ ms), queued so the same button twice is two presses.
        struct Pulse { uint16_t bits; float gas, brake; uint64_t from, to; };
        std::vector<Pulse> s_pulses;
        uint16_t s_pulseBits = 0;
        float s_pulseGas = 0, s_pulseBrake = 0;
        // What a gesture did, for its trace on the screen.
        struct Mark { float x, y; int dir; uint64_t at; };  // dir: -1 tap, 0..3 up/down/left/right, 4/5 LB/RB
        std::vector<Mark> s_marks;
        uint64_t s_layerSince = 0;    // the menus' hint shows for a while after they come up
        bool s_hintAgain = false;     // show it again from now (the session's first tap in the menus)
        int s_lastLayer = -1;
        float s_camOut = 0;           // the camera's turn, -1..1, eased
        float s_camOutY = 0;          // its height, -1..1, eased
        constexpr float kCameraRise = 0.7f, kCameraLower = 0.2f;  // radians at a full drag up / down
        std::atomic<float> s_camYaw{ 0.0f };    // radians, for the game's camera hook (CameraYaw)
        std::atomic<float> s_camPitch{ 0.0f };  // radians (CameraPitch)
        // A controller's right stick (PadCamera), its deadzone applied: the camera as the drag moves it.
        std::atomic<float> s_padCamX{ 0.0f }, s_padCamY{ 0.0f };
        // A long press on an empty spot hides every control (the gear too), another shows them again (Prefs::longPressHide,
        // as our MH ports' LongPressHide): a finger alone on the screen, landed where no control is and kept still for
        // kHideHoldMs (a ring fills round it from kHideRingMs on). Hidden, the free part of the screen is the whole of it:
        // a drag still turns the camera, the menus' gestures still work; nothing else is pressed. The editor shows them.
        struct LongPress
        {
            SDL_FingerID finger = 0;
            float x0 = 0, y0 = 0;
            uint64_t t0 = 0;
            bool done = false;  // it acted: once a press
        } s_lp;
        std::vector<SDL_FingerID> s_down;  // the fingers on the screen (outside our menu)
        bool s_userHidden = false;
        uint64_t s_hideNoteUntil = 0;      // the line saying how to show them again, until then
        bool s_hideNoteFirst = false;      // the first time ever: where to turn it off too
        constexpr uint64_t kHideHoldMs = 750, kHideRingMs = 250;
        // The player's pictures on the buttons (Touch > Button images, port_pics.h): a control's id -> the picture's
        // name; kept in the profile with the layout. The editor's as it opened (CANCEL puts it back), its Picture panel.
        std::map<std::string, std::string> s_images, s_editImages;
        bool s_picOpen = false, s_picDelete = false;
        int s_picPage = 0;

        bool Racing()
        {
            if (!g_memory.base)
                return false;
            uint32_t v;
            memcpy(&v, g_memory.base + kGameFlowState, 4);
            return __builtin_bswap32(v) == 6;
        }
        // The game paused (its pause menu, the world map, anything that stops the race): the game's pause count,
        // 0x82C6432C (raised by 0x821FCED0, lowered by 0x821FCF28, read as "paused" by 0x821FCEB0: > 0). Found
        // by dumping the game's data racing and paused (memdump_now): 0 in every race dump and 1 in every paused
        // one, in two sessions. 0 here would fall back to the PAUSA button's own toggle (s_pauseMenu).
        constexpr uint32_t kPausedFlag = 0x82C6432C;
        bool GameKnowsPause() { return kPausedFlag != 0; }
        bool GamePaused()
        {
            if (!kPausedFlag || !g_memory.base)
                return false;
            uint32_t v;
            memcpy(&v, g_memory.base + kPausedFlag, 4);
            return int32_t(__builtin_bswap32(v)) > 0;
        }
        // The game's speedbreaker on. NFS: Carbon toggles it on a PRESS of X (GAMEACTION_GAMEBREAKER, action 11: as
        // Most Wanted's PInput, each press calls IPlayer::ToggleGameBreaker; holding X does nothing more and letting
        // go does nothing): LocalPlayer::ToggleGameBreaker (sub_8252C9D0: off if on; on only at 30 mph or more with
        // some meter) -> SetGameBreaker (sub_8252C7A8, LocalPlayer+0x78) -> the EPursuitBreaker event (constructor
        // sub_82434038), which keeps the state it set in this byte (its only reader and writer). Off again by itself:
        // the meter empty (DoGameBreaker), ResetGameBreaker (sub_8252CB10: a race starting), the player leaving the
        // car or the race (OnDetached sub_8252C558, the destructor sub_8252C650).
        constexpr uint32_t kSpeedbreakerOn = 0x82FF2DC0;
        bool GameSpeedbreaker()
        {
#if SB_GAME_CARBON
            return g_memory.base && Racing() && g_memory.base[kSpeedbreakerOn] != 0;
#else
            return false;
#endif
        }
        int ActiveLayer() { return s_editing ? s_editLayer : (Racing() && !s_pauseMenu && !GamePaused()) ? kRace : kMenu; }
        bool PadStyle() { return P().padStyle; }
        bool OnLayer(const Control& c)
        {
            if (s_userHidden && !s_editing)
                return false;  // (hidden by a long press)
            const int l = ActiveLayer();
            if (c.layer != kBoth && c.layer != l)
                return false;
            if (c.style == kRacingStyle && PadStyle())
                return false;
            if (c.style == kPadStyle && !PadStyle())
                return false;
            if (c.extra && !s_moreOpen && !s_editing)
                return false;
            // The FPS counter: a control only in the editor, while it is on (as the MH ports' editor frames it while it
            // shows).
            if (c.kind == Kind::Counter)
                return s_editing && settings::GetBool(settings::Id::PerformanceOverlay);
            if (!std::strcmp(c.id, "torace"))
                return s_editing || Racing();
            // Pause in the front end: only controller style (racing style has START under MORE).
            if (!std::strcmp(c.id, "pause") && l == kMenu && !PadStyle() && !s_editing)
                return Racing();
            return true;
        }

        float W() { return ImGui::GetIO().DisplaySize.x; }
        float H() { return ImGui::GetIO().DisplaySize.y; }
        float Unit() { return std::min(H(), W() * 0.6f); }  // the controls' size unit

        bool IsGear(const Control& c) { return !std::strcmp(c.id, "gear"); }
        // Where the gear is until the player moves it, in the top row with the game's PAUSE: on a wide screen (the
        // Moto's 20:9, the Galaxy's 19.5:9, 16:9) between PAUSE and RESET's place (RESET hidden by default; TO THE
        // RACE there in the controller-style menus), left of the race's time and position (from 0.70 of the width,
        // HUD boxes of the Galaxy's log); narrower (the Anbernic's 4:3: the buttons there are sized by the width, so it
        // doesn't fit between them) the row's next place, 0.73, over the race's time and position (lower on 4:3,
        // 0.18-0.25 of the height) and left of the controller-style menus' RB.
        ImVec2 GearSpot() { return ImVec2((W() < 1.6f * H() ? 0.73f : kGearX) * W(), kGearY * H()); }
        // The FPS counter's plate at its size (theme::DrawPerfHud's), in pixels.
        ImVec2 CounterSize(const Control& c) { return ImVec2(kPerfHudW * S() * c.size, kPerfHudH * S() * c.size); }
        // A control's centre, in pixels.
        ImVec2 Centre(const Control& c)
        {
            if (IsGear(c) && std::fabs(c.x - kGearX) < 1e-4f && std::fabs(c.y - kGearY) < 1e-4f)
                return GearSpot();
            if (c.kind == Kind::Counter)
            {
                // Not moved (0, 0): its own place, the top left corner within the safe area, as before; else where the
                // player put it, whole on the screen.
                const ImVec2 sz = CounterSize(c);
                if (c.x == 0.0f && c.y == 0.0f)
                {
                    const ImVec2 wp = ImGui::GetMainViewport()->WorkPos;
                    return ImVec2(wp.x + 14.0f * S() + sz.x * 0.5f, wp.y + 10.0f * S() + sz.y * 0.5f);
                }
                return ImVec2(std::clamp(c.x * W(), sz.x * 0.5f, std::max(sz.x * 0.5f, W() - sz.x * 0.5f)),
                    std::clamp(c.y * H(), sz.y * 0.5f, std::max(sz.y * 0.5f, H() - sz.y * 0.5f)));
            }
            return ImVec2(c.x * W(), c.y * H());
        }

        float Radius(const Control& c)
        {
            switch (c.kind)
            {
            case Kind::Steer: return 0.17f * Unit() * c.size;
            case Kind::Gas: case Kind::Brake: return 0.16f * Unit() * c.size;
            default: return 0.075f * Unit() * c.size;
            }
        }

        // Each control's touch area, in pixels.
        void Rect(const Control& c, ImVec2& a, ImVec2& b)
        {
            const ImVec2 o = Centre(c);
            const float cx = o.x, cy = o.y, r = Radius(c);
            // (The pedals a little wider than they were (0.42), the owner, 2026-11-27.)
            if (c.kind == Kind::Gas || c.kind == Kind::Brake)
            {
                a = ImVec2(cx - r * 0.50f, cy - r);
                b = ImVec2(cx + r * 0.50f, cy + r);
            }
            else if (c.kind == Kind::Steer && P().steer == Steer::Slider)
            {
                a = ImVec2(cx - r * 1.5f, cy - r * 0.45f);
                b = ImVec2(cx + r * 1.5f, cy + r * 0.45f);
            }
            // (The arrows a little lower than they were (0.55), the owner, 2026-11-27.)
            else if (c.kind == Kind::Steer && P().steer == Steer::Buttons)
            {
                a = ImVec2(cx - r * 1.35f, cy - r * 0.45f);
                b = ImVec2(cx + r * 1.35f, cy + r * 0.45f);
            }
            else if (c.kind == Kind::Counter)
            {
                const ImVec2 sz = CounterSize(c);
                a = ImVec2(cx - sz.x * 0.5f, cy - sz.y * 0.5f);
                b = ImVec2(cx + sz.x * 0.5f, cy + sz.y * 0.5f);
            }
            else
            {
                a = ImVec2(cx - r, cy - r);
                b = ImVec2(cx + r, cy + r);
            }
        }

        bool Hit(const Control& c, float px, float py, float slack)
        {
            ImVec2 a, b;
            Rect(c, a, b);
            const float m = slack * Radius(c);
            if (c.kind == Kind::Button || (c.kind == Kind::Steer && P().steer == Steer::Wheel))
            {
                const float dx = px - (a.x + b.x) * 0.5f, dy = py - (a.y + b.y) * 0.5f, r = (b.x - a.x) * 0.5f + m;
                return dx * dx + dy * dy <= r * r;
            }
            return px >= a.x - m && px <= b.x + m && py >= a.y - m && py <= b.y + m;
        }

        bool s_active = true;
        bool Shown() { return s_active && P().touch && !(P().hideWithPad && s_lastPad > s_lastTouch); }
        // The controls hidden (a controller in use, or Touch controls off): the gear alone stays, a little fainter, and
        // answers, as our Monster Hunter ports' settings button does (the way to our menu without Back).
        // (Not while a long press hid everything: the gear too, as our MH ports' settings button.)
        bool GearAlone() { return s_active && !s_editing && !Shown() && !s_userHidden; }
        // The free part of the screen has gestures here (menus in racing style; racing, the camera's drag).
        bool GesturesHere() { return (ActiveLayer() == kMenu && !PadStyle()) || (ActiveLayer() == kRace && P().dragCamera); }

        // The gas as a lever (Touch > Gas as a lever); else the pedals are buttons: pressed is full, let go is nothing.
        bool Lever() { return P().analogPedals; }

        float PedalDepth(const Control& c, float py)
        {
            if (!Lever() || c.kind != Kind::Gas)
                return 1.0f;
            // The lever: the finger's height on it, the bottom tenth 0 (let go), the top tenth full.
            ImVec2 a, b;
            Rect(c, a, b);
            const float t = std::clamp((b.y - py) / (b.y - a.y), 0.0f, 1.0f);
            return t < 0.1f ? 0.0f : t > 0.9f ? 1.0f : (t - 0.1f) / 0.8f;
        }

        // What a button presses now: PAUSA in the game's pause menu is its Back (the menu takes B to resume, not
        // START), so the same button pauses and resumes.
        uint16_t Bits(const Control& c)
        {
            if (c.bits == kStart && !std::strcmp(c.id, "pause") && Racing() && GamePaused())
                return kB;
            return c.bits;
        }

        void Recompute()  // s_mutex held
        {
            uint16_t buttons = 0;
            float gas = 0, brake = 0;
            bool any = false;
            for (const Control& c : s_controls)
            {
                if (!c.held || c.tapOnly)
                    continue;  // (a menu's button presses nothing until the finger lets go: LetGo)
                any = true;
                if (c.kind == Kind::Gas)
                    gas = std::max(gas, c.value);
                else if (c.kind == Kind::Brake)
                    brake = std::max(brake, c.value);
                else if (c.kind == Kind::Button)
                {
                    buttons |= c.pressBits;
                    if (c.gasToo || !std::strcmp(c.id, "rt") || !std::strcmp(c.id, "mrt"))
                        gas = 1.0f;
                    if (!std::strcmp(c.id, "lt") || !std::strcmp(c.id, "mlt"))
                        brake = 1.0f;
                }
            }
            s_buttons = buttons | s_pulseBits;
            s_gas = std::max(gas, s_pulseGas);
            s_brake = std::max(brake, s_pulseBrake);
            s_any = any || s_steerHeld || P().steer == Steer::Tilt || s_pulseBits || s_g.camera || s_gasLever > 0;
        }

        uint64_t NowMs() { return SDL_GetTicks(); }

        // How long a short press must last for the game to see it: it reads the pad once a frame, so at least two
        // and a bit of its frames (a 4 GB Mali phone's menus ran at 6-8 fps: 130 ms presses were lost), 130-600 ms.
        uint64_t PressMs(uint64_t least)
        {
            return std::clamp<uint64_t>(uint64_t(ui::RecentFrameMs() * 2.3f), least, 600);
        }

        // A press for a moment, after the same button's last one and a gap (two presses, not one long one).
        void QueuePulse(uint16_t bits, float gas = 0, float brake = 0, bool buzz = true)  // s_mutex held
        {
            uint64_t from = NowMs();
            const uint64_t press = PressMs(130), gap = std::clamp<uint64_t>(uint64_t(ui::RecentFrameMs() * 1.5f), 90, 400);
            for (const Pulse& p : s_pulses)
                if ((p.bits & bits) || (gas > 0 && p.gas > 0) || (brake > 0 && p.brake > 0))
                    from = std::max(from, p.to + gap);
            if (s_pulses.size() < 16)
                s_pulses.push_back({ bits, gas, brake, from, from + press });
            if (buzz && P().haptics)
                jni::Vibrate(8);
        }

        void StepPulses()  // s_mutex held
        {
            const uint64_t now = NowMs();
            uint16_t bits = 0;
            float gas = 0, brake = 0;
            std::erase_if(s_pulses, [&](const Pulse& p) { return p.to <= now; });
            for (const Pulse& p : s_pulses)
                if (p.from <= now)
                {
                    bits |= p.bits;
                    gas = std::max(gas, p.gas);
                    brake = std::max(brake, p.brake);
                }
            s_pulseBits = bits;
            s_pulseGas = gas;
            s_pulseBrake = brake;
        }

        void AddMark(float x, float y, int dir)
        {
            if (s_marks.size() > 24)
                s_marks.erase(s_marks.begin());
            s_marks.push_back({ x, y, dir, NowMs() });
        }

        // --- Gestures on the free part of the screen ------------------------
        float StepDistance() { return 0.07f * std::min(W(), H()); }  // a slide this long is one step

        void GestureDown(SDL_FingerID f, float px, float py)  // s_mutex held
        {
            if (s_g.finger && !s_g.second && ActiveLayer() == kMenu)
            {
                s_g.second = f;  // two fingers: tabs
                s_g.two = true;
                s_g.sx0 = px;
                return;
            }
            if (s_g.finger)
                return;
            s_g = {};
            s_g.finger = f;
            s_g.x0 = s_g.ax = px;
            s_g.y0 = s_g.ay = py;
            s_g.t0 = NowMs();
            s_g.camera = ActiveLayer() == kRace && P().dragCamera;
        }

        void GestureMove(SDL_FingerID f, float px, float py)  // s_mutex held
        {
            if (f == s_g.second && s_g.two)
            {
                const float dx = px - s_g.sx0;
                if (std::fabs(dx) >= StepDistance() * 1.2f)
                {
                    QueuePulse(dx > 0 ? kRB : kLB);  // the fingers go right: the next tab
                    AddMark(px, py, dx > 0 ? 5 : 4);
                    s_g.sx0 = px;
                    s_g.moved = true;
                }
                return;
            }
            if (f != s_g.finger)
                return;
            s_g.far = std::max(s_g.far, std::hypot(px - s_g.x0, py - s_g.y0));
            if (s_g.camera)
            {
                // Across: the camera turns with the finger (a quarter of the screen: all the way); up and down
                // (a third of the screen's height: all the way) it rises or comes down.
                s_g.camX = std::clamp((px - s_g.x0) / (0.25f * W()) * P().cameraSpeed, -1.0f, 1.0f);
                s_g.camY = std::clamp((py - s_g.y0) / (0.33f * H()) * P().cameraSpeed, -1.0f, 1.0f);
                s_g.moved = s_g.moved || std::hypot(px - s_g.x0, py - s_g.y0) > 0.02f * W();
                return;
            }
            if (s_g.two)
                return;
            const float dx = px - s_g.ax, dy = py - s_g.ay;
            // The first step at a short slide; another only after twice that much more and 300 ms (a flick is
            // one step, a finger kept moving steps on).
            const bool first = !s_g.moved;
            const float step = first ? StepDistance() : StepDistance() * 2.0f;
            if (std::max(std::fabs(dx), std::fabs(dy)) < step || (!first && NowMs() - s_g.lastStep < 300))
                return;
            s_g.lastStep = NowMs();
            int dir;
            if (std::fabs(dx) > std::fabs(dy))
                dir = dx > 0 ? 3 : 2;
            else
                dir = dy > 0 ? 1 : 0;
            static const uint16_t kDirBits[4] = { kUp, kDown, kLeft, kRight };
            QueuePulse(kDirBits[dir]);
            AddMark(px, py, dir);
            static const char* const kDirName[4] = { "up", "down", "left", "right" };
            fprintf(stderr, "[touch] menu: a slide steps %s (%.1f dp from where it landed, %llu ms)\n", kDirName[dir],
                std::hypot(px - s_g.x0, py - s_g.y0) / theme::Dp(), (unsigned long long)(NowMs() - s_g.t0));
            s_g.ax = px;
            s_g.ay = py;
            s_g.moved = true;
        }

        // A clean tap on one of the menus' buttons (VOLVER, MÁS and its buttons, PAUSA in the game's pause): what it does.
        void MenuTapAction(Control& c)  // s_mutex held
        {
            if (IsGear(c))
                s_gearTap = true;  // (our menu: ProcessEvent, once the lock is let go)
            else if (!std::strcmp(c.id, "more"))
            {
                s_moreOpen = !s_moreOpen;
                if (P().haptics)
                    jni::Vibrate(12);
            }
            else if (const uint16_t bits = Bits(c))
                QueuePulse(bits);
            else if (!std::strcmp(c.id, "mrt") || !std::strcmp(c.id, "mlt"))
                QueuePulse(0, c.id[1] == 'r' ? 1.0f : 0.0f, c.id[1] == 'l' ? 1.0f : 0.0f);
            if (c.extra)
                s_moreOpen = false;  // one of MORE's buttons pressed: they fold away again
        }

        // Our button under a point (the visible ones of the layer on screen; slack 0.15: as a finger landing finds them).
        Control* ButtonAt(float px, float py, float slack = 0.15f)  // s_mutex held
        {
            for (Control& c : s_controls)
                if (c.kind == Kind::Button && c.visible && OnLayer(c) && Hit(c, px, py, slack))
                    return &c;
            return nullptr;
        }

        void GestureUp(SDL_FingerID f, float px, float py)  // s_mutex held
        {
            if (f == s_g.second)
            {
                s_g.second = 0;
                return;
            }
            if (f != s_g.finger)
                return;
            // A tap is A only if it is clean, as in our menus (theme::TouchSlop, 8 dp): before (2026-11-25) a short
            // stroke up to 0.6 of a step (17 dp on these phones) quickly let go was taken as a tap and accepted.
            s_g.far = std::max(s_g.far, std::hypot(px - s_g.x0, py - s_g.y0));
            const uint64_t held = NowMs() - s_g.t0;
            const bool tap = !s_g.moved && !s_g.two && held < 600 && s_g.far <= theme::TouchSlop();
            // Never A on one of our buttons: a tap that landed on one (and still reached the gestures) is that
            // button's, VOLVER always B (nfsc-gpu5, 2026-11-25: taps on VOLVER in the game's menus were taken as A and
            // accepted RESUME CAREER / WORLD MAP).
            Control* on = tap && ActiveLayer() == kMenu && !PadStyle() ? ButtonAt(s_g.x0, s_g.y0) : nullptr;
            if (on)
            {
                fprintf(stderr, "[touch] menu: let go on %s (moved %.1f dp, %llu ms): its press, not A\n", on->id, s_g.far / theme::Dp(),
                    (unsigned long long)held);
                MenuTapAction(*on);
                s_g = {};
                return;
            }
            // Just off one (within 60 % more of its radius): nothing, not A (a thumb that meant VOLVER and landed a
            // little wide mustn't accept what the game has highlighted).
            if (Control* near = tap && ActiveLayer() == kMenu && !PadStyle() ? ButtonAt(s_g.x0, s_g.y0, 0.6f) : nullptr)
            {
                fprintf(stderr, "[touch] menu: let go just off %s (moved %.1f dp, %llu ms): nothing, not A\n", near->id,
                    s_g.far / theme::Dp(), (unsigned long long)held);
                s_g = {};
                return;
            }
            if (ActiveLayer() == kMenu && !PadStyle())
                fprintf(stderr, "[touch] menu: let go %s (moved %.1f dp, %llu ms%s%s)\n", tap ? "-> A" : "(no A)", s_g.far / theme::Dp(),
                    (unsigned long long)held, s_g.moved ? ", it stepped" : "", s_g.two ? ", two fingers" : "");
            if (tap && ActiveLayer() == kMenu && !PadStyle())
            {
                QueuePulse(kA);
                AddMark(px, py, -1);
                // The first tap of the session (it skips the movies or takes PRESS START): the gestures' hint
                // again, for the screens that come next (the alias, the first menus).
                static bool firstTap = true;
                if (firstTap)
                {
                    firstTap = false;
                    s_hintAgain = true;
                }
            }
            s_g = {};
        }

        bool IsSpeedbreaker(const Control& c) { return !std::strcmp(c.id, "speedbreaker") && ActiveLayer() == kRace; }

        // The menus' buttons (racing style: BACK, MORE and its buttons; PAUSE in the game's pause menu) act on a clean
        // tap, as the finger lets go: a slide that sets off on one (BACK sits where a thumb starts a stroke) moves the
        // menu instead (the gestures), and pressed nothing. Before (2026-11-25) they pressed as the finger landed. The
        // race's controls, and the controller-style D-pad and buttons, still press as the finger lands.
        // The gear too, everywhere: only a clean tap on it opens our menu, a finger sliding over it or off it never does.
        bool TapOnly(const Control& c)
        {
            if (c.kind == Kind::Button && !s_editing && IsGear(c))
                return true;
            return c.kind == Kind::Button && !s_editing && ActiveLayer() == kMenu && (c.style == kRacingStyle || !std::strcmp(c.id, "pause"));
        }

        void Press(Control& c, SDL_FingerID f, float px, float py)
        {
            c.finger = f;
            c.held = true;
            c.downAt = SDL_GetTicks();
            c.tapOnly = TapOnly(c);
            if (c.tapOnly)
            {
                c.pressBits = 0;
                c.x0 = px;
                c.y0 = py;
                return;
            }
            c.pressBits = Bits(c);
            if (IsSpeedbreaker(c))
            {
                // One short press of X whatever the finger does (the game switches it on a press: GameSpeedbreaker);
                // a finger kept on it holds nothing. Before (e7cd4d0), X held from one tap to the next: the second
                // tap only let X go, which the game ignores, so it never went off by a tap (the owner's bug,
                // 2026-11-25), and the button stayed lit after the game had switched it off.
                const bool was = GameSpeedbreaker();
                QueuePulse(c.pressBits, 0, 0, false);
                c.pressBits = 0;
                fprintf(stderr, "[touch] speedbreaker: a tap (the game's is %s: it switches it)\n", was ? "on" : "off");
            }
            if (c.kind == Kind::Gas || c.kind == Kind::Brake)
                c.value = PedalDepth(c, py);
            else if (c.kind == Kind::Steer)
            {
                c.startX = px;
                s_steerHeld = true;
            }
            if (c.kind == Kind::Gas && Lever())
                s_gasLever = c.value;
            if (c.kind == Kind::Brake && Lever())
                s_gasLever = 0;  // braking lets the gas lever go, as a foot off the pedal
            if (c.kind == Kind::Button && P().haptics)
                jni::Vibrate(12);
            if (!std::strcmp(c.id, "torace"))
                s_pauseMenu = false;
            else if (!std::strcmp(c.id, "pause") && Racing() && !GameKnowsPause())
                s_pauseMenu = !s_pauseMenu;  // Start pauses; again (the pause menu's own resume) gives the race back
            else if (!std::strcmp(c.id, "more"))
                s_moreOpen = !s_moreOpen;
        }

        void SteerFrom(Control& c, float px, SDL_FingerID f)  // s_mutex held
        {
            const float r = Radius(c), cx = c.x * W();
            switch (P().steer)
            {
            case Steer::Wheel: s_steerTarget = std::clamp((px - c.startX) / (r * 0.9f), -1.0f, 1.0f); break;
            case Steer::Slider: s_steerTarget = std::clamp((px - cx) / (r * 1.35f), -1.0f, 1.0f); break;
            case Steer::Buttons:
                if (px < cx)
                    s_leftFinger = f;
                else
                    s_rightFinger = f;
                break;
            default: break;
            }
        }

        // A finger on a control moved: a pedal's depth (the lever's only while the finger is on it: slid off onto
        // another control, it stays where it was left), the steering.
        void MoveOn(Control& c, SDL_FingerID f, float px, float py)  // s_mutex held
        {
            if (c.tapOnly)
            {
                if (std::hypot(px - c.x0, py - c.y0) <= theme::TouchSlop())
                    return;
                if (IsGear(c))
                    fprintf(stderr, "[touch] gear: not pressed (the finger slid %.1f dp)\n", std::hypot(px - c.x0, py - c.y0) / theme::Dp());
                else
                    fprintf(stderr, "[touch] menu: %s not pressed (the finger slid: it moves the menu)\n", c.id);
                c.tapOnly = false;
                c.held = false;
                c.finger = 0;
                // (From the gear, the gestures of where it is: the menus' steps, the race's camera; none with the
                // touch controls off, the gear alone.)
                if (!s_g.finger && (!IsGear(c) || (P().touch && GesturesHere())))
                {
                    GestureDown(f, c.x0, c.y0);
                    GestureMove(f, px, py);
                }
                return;
            }
            if ((c.kind == Kind::Gas || c.kind == Kind::Brake) && Lever() && !Hit(c, px, py, 0.15f))
                return;
            if (c.kind == Kind::Gas || c.kind == Kind::Brake)
            {
                c.value = PedalDepth(c, py);
                if (c.kind == Kind::Gas && Lever())
                    s_gasLever = c.value;
            }
            else if (c.kind == Kind::Steer)
            {
                if (P().steer == Steer::Buttons)
                {
                    // Sliding across switches arrows.
                    const bool left = px < c.x * W();
                    s_leftFinger = left ? f : (s_leftFinger == f ? 0 : s_leftFinger);
                    s_rightFinger = !left ? f : (s_rightFinger == f ? 0 : s_rightFinger);
                }
                else
                    SteerFrom(c, px, f);
            }
        }

        // A finger let go of a control (or slid off one it had slid onto).
        void LetGo(Control& c, SDL_FingerID f)  // s_mutex held
        {
            // A tap shorter than a game frame or two (10-20 fps on a Mali) would be missed: a button let go
            // sooner than kMinHoldMs stays pressed until then.
            const uint64_t kMinHoldMs = PressMs(160);
            const uint64_t now = SDL_GetTicks();
            if (c.tapOnly)
            {
                c.tapOnly = false;
                c.held = false;
                c.finger = 0;
                if (IsGear(c))
                    fprintf(stderr, "[touch] gear: a clean tap (%llu ms, %s)\n", (unsigned long long)(now - c.downAt), ActiveLayer() == kRace ? "racing" : "the menus");
                else
                    fprintf(stderr, "[touch] menu: %s (a clean tap, %llu ms)\n", c.id, (unsigned long long)(now - c.downAt));
                MenuTapAction(c);
                return;
            }
            if (c.kind == Kind::Button && (c.bits || c.gasToo) && now - c.downAt < kMinHoldMs && s_pulses.size() < 16)
                s_pulses.push_back({ c.pressBits, c.gasToo ? 1.0f : 0.0f, 0.0f, now, c.downAt + kMinHoldMs });
            c.held = false;
            c.finger = 0;
            c.value = 0;
            if (c.extra && !s_editing)
                s_moreOpen = false;  // one of MORE's buttons pressed: they fold away again
            if (c.kind == Kind::Gas && Lever())
            {
                // The lever stays where it was left; two quick taps in a row put it back to 0.
                if (now - c.downAt < 250)
                {
                    if (s_gasTapAt && now - s_gasTapAt < 450)
                    {
                        s_gasLever = 0;
                        s_gasTapAt = 0;
                    }
                    else
                        s_gasTapAt = now;
                }
                else
                    s_gasTapAt = 0;
            }
            if (c.kind == Kind::Steer)
            {
                s_steerHeld = false;
                s_steerTarget = 0;
                if (s_leftFinger == f) s_leftFinger = 0;
                if (s_rightFinger == f) s_rightFinger = 0;
            }
            c.slid = false;
        }

        // Sliding between controls, as in our Monster Hunter ports (the owner's call, 2026-11-25): the control the
        // finger landed on stays pressed while it stays down; another it slides onto is pressed as the finger comes
        // onto it and let go as the finger leaves it (onto a third, or off it), so one thumb holds the gas and
        // brakes, or gives nitro, and goes from one to the next. Racing only, from a button or a pedal (the steering
        // has its own slides); not onto PAUSE, EVENT, MAP, RESET or the gear (a slide that brushes them mustn't stop the
        // race).
        bool SlideTarget(const Control& c)
        {
            return c.kind != Kind::Steer && std::strcmp(c.id, "pause") && std::strcmp(c.id, "engage") && std::strcmp(c.id, "map") &&
                std::strcmp(c.id, "reset") && !IsGear(c);
        }
        void SlideOn(Control& first, Control* slid, SDL_FingerID f, float px, float py)  // s_mutex held
        {
            if (first.kind == Kind::Steer || ActiveLayer() != kRace || s_editing)
                return;
            Control* to = nullptr;
            for (int pass = 0; pass < 2 && !to; pass++)  // buttons first (they sit on top), then the pedals
                for (Control& c : s_controls)
                {
                    const bool wanted = pass == 0 ? c.kind == Kind::Button : (c.kind == Kind::Gas || c.kind == Kind::Brake);
                    if (!wanted || &c == &first || !c.visible || !OnLayer(c) || !SlideTarget(c) || (c.held && c.finger != f))
                        continue;
                    if (Hit(c, px, py, 0.0f))
                    {
                        to = &c;
                        break;
                    }
                }
            if (to && to != slid)
            {
                if (slid)
                    LetGo(*slid, f);
                Press(*to, f, px, py);
                to->slid = true;
                fprintf(stderr, "[touch] slid from %s onto %s\n", first.id, to->id);
            }
            else if (!to && slid && !Hit(*slid, px, py, 0.1f))
                LetGo(*slid, f);
        }

        // A finger landing can't be one that is still down: a gesture or a control still kept under its id is from a
        // lift we never saw (our menu or the system had the touch then), dropped quietly before it lands. Left there,
        // the stale gesture took the new finger's lift first, and a control kept "held" was passed over by the new
        // finger's hit test: a tap on VOLVER went to the gestures and was A.
        void DropStale(SDL_FingerID f)  // s_mutex held
        {
            if (f == s_g.finger)
            {
                fprintf(stderr, "[touch] a gesture left from a lift not seen (finger %llu): dropped\n", (unsigned long long)f);
                s_g = {};
            }
            else if (f == s_g.second)
                s_g.second = 0;
            for (Control& c : s_controls)
                if (c.held && c.finger == f)
                {
                    fprintf(stderr, "[touch] %s still held from a lift not seen (finger %llu): let go, pressing nothing\n", c.id, (unsigned long long)f);
                    c.tapOnly = false;
                    c.pressBits = 0;
                    c.downAt = 0;
                    LetGo(c, f);
                }
        }

        // --- A long press on an empty spot: the controls hidden, or shown again -----
        uint64_t NowMs();
        bool FreeAt(float px, float py)  // s_mutex held
        {
            for (const Control& c : s_controls)
                if (c.visible && OnLayer(c) && Hit(c, px, py, 0.15f))
                    return false;
            return true;
        }

        // Every finger event outside the editor and our menu, before the controls take it.
        void LongPressEvent(const SDL_Event& e)
        {
            const SDL_FingerID f = e.tfinger.fingerID;
            if (e.type == SDL_EVENT_FINGER_DOWN)
            {
                if (std::find(s_down.begin(), s_down.end(), f) == s_down.end())
                    s_down.push_back(f);
                s_lp = {};  // (a second finger: no long press)
                if (s_down.size() == 1 && P().longPressHide && P().touch && s_active && !s_editing)
                {
                    const float px = e.tfinger.x * W(), py = e.tfinger.y * H();
                    std::lock_guard lock(s_mutex);
                    if (FreeAt(px, py))
                        s_lp = { f, px, py, NowMs(), false };
                }
                return;
            }
            if (e.type == SDL_EVENT_FINGER_MOTION)
            {
                if (f == s_lp.finger && !s_lp.done && std::hypot(e.tfinger.x * W() - s_lp.x0, e.tfinger.y * H() - s_lp.y0) > theme::TouchSlop())
                    s_lp = {};  // (a drag: the camera's, a menu's step)
                return;
            }
            std::erase(s_down, f);
            if (f == s_lp.finger)
                s_lp = {};
        }

        // Every frame: the press held long enough acts.
        void StepLongPress()
        {
            if (!P().longPressHide && s_userHidden)
            {
                s_userHidden = false;  // (turned off while they were hidden: shown again)
                fprintf(stderr, "[touch] controls shown again (Long press hides the controls turned off)\n");
            }
            if (!s_lp.finger || s_lp.done || NowMs() - s_lp.t0 < kHideHoldMs)
                return;
            if (!P().longPressHide || s_editing || !s_active)
            {
                s_lp = {};
                return;
            }
            s_lp.done = true;
            s_userHidden = !s_userHidden;
            if (P().haptics)
                jni::Vibrate(20);
            fprintf(stderr, "[touch] controls %s by a long press\n", s_userHidden ? "hidden" : "shown again");
            s_hideNoteUntil = 0;
            if (s_userHidden)
            {
                s_hideNoteFirst = !P().hideHintSeen;
                s_hideNoteUntil = NowMs() + (s_hideNoteFirst ? 6000 : 2500);
                // (tests, env.txt NFSC_HINT_KEEP=1: the player's first time left for them)
                static const bool keep = [] { const char* v = std::getenv("NFSC_HINT_KEEP"); return v && v[0] == '1'; }();
                if (s_hideNoteFirst && !keep)
                {
                    P().hideHintSeen = true;
                    SavePrefs();
                }
            }
        }

        // --- The game's HUD: the editor's third layer ----------------------
        void DrawControl(ImDrawList* d, const Control& c, float alpha);
        void Dashed(ImDrawList* d, ImVec2 a, ImVec2 b, ImU32 col, float thick);
        // The screen's shape, as the profile keeps a layout for each ("1.33" the Anbernic's 4:3, "2.28" the Moto's
        // 20:9, "2.17" the Galaxy's 19.5:9).
        std::string AspectKey()
        {
            if (W() < 1.0f || H() < 1.0f)
                return "";
            char t[16];
            snprintf(t, sizeof(t), "%.2f", W() / H());
            return t;
        }

        // Where the game's HUD goes by default on a screen of this shape: clear of the default controls (kHudDefaults).
        HudPlaces DefaultHud(float aspect)
        {
            HudPlaces p{};
#if SB_GAME_CARBON
            // Development: hud_defaults.txt beside nfsc-port.ini ("lo hi part dx dy size" lines) instead of the table.
            std::vector<HudDefault> defs(std::begin(kHudDefaults), std::end(kHudDefaults));
            if (std::ifstream in(DataDir() / "hud_defaults.txt"); in)
            {
                defs.clear();
                std::string line;
                while (std::getline(in, line))
                {
                    std::istringstream l(line);
                    HudDefault d{};
                    std::string key;
                    if (!(l >> d.lo >> d.hi >> key >> d.dx >> d.dy >> d.k))
                        continue;
                    d.part = -1;
                    for (int i = 0; i < kHudParts; i++)
                        if (key == hud::Key(i))
                            d.part = i;
                    if (d.part >= 0)
                        defs.push_back(d);
                }
            }
            for (const HudDefault& d : defs)
                if (aspect >= d.lo && aspect < d.hi && d.part >= 0 && d.part < kHudParts)
                {
                    p[d.part].dx = d.dx;
                    p[d.part].dy = d.dy;
                    p[d.part].k = d.k;
                }
#else
            (void)aspect;
#endif
            return p;
        }

        void PushHud()
        {
#if SB_GAME_CARBON
            hud::Place a[kHudParts];
            for (int i = 0; i < kHudParts; i++)
                a[i] = s_hud[i];
            hud::SetPlaces(a);
#endif
        }

        // This screen's layout: the profile's for its shape (the nearest within 0.03), else the default one.
        void ApplyHud()
        {
            s_hudAspect = AspectKey();
            if (s_hudAspect.empty())
                return;
            const float a = float(atof(s_hudAspect.c_str()));
            const HudPlaces* best = nullptr;
            float bestD = 0.031f;
            for (const auto& [key, places] : s_hudSaved)
                if (const float d = std::fabs(float(atof(key.c_str())) - a); d < bestD)
                {
                    bestD = d;
                    best = &places;
                }
            s_hud = best ? *best : DefaultHud(a);
            PushHud();
            fprintf(stderr, "[touch] the game's HUD for %s: %s\n", s_hudAspect.c_str(), best ? "the profile's" : "the default one");
        }

        // A part changed in the editor: the game draws it so from its next frame (HudPreviewRuns lets it run a moment).
        // A part the editor sizes: all of them (the minimap's roads too: game/carbon/hud_layout.cpp).
        bool HudSizable(int part)
        {
            (void)part;
            return true;
        }

        void HudSet(int part, HudPlace at)
        {
            if (part < 0 || part >= kHudParts)
                return;
            if (!HudSizable(part))
                at.k = 1.0f;
            if (s_hud[part] == at)
                return;
            s_hud[part] = at;
            s_hudSaved[s_hudAspect] = s_hud;
            PushHud();
            s_hudChangedMs = SDL_GetTicks();
        }

        // The front end's screen (FE px) to this one's pixels: through the front end's matrix and the picture's
        // place on the screen (game/hud_layout.h, video/picture_fit.h).
        struct FeMap
        {
            float ox = 0, oy = 0, sx = 0, sy = 0;
            bool ok = false;
        };
        FeMap HudMap()
        {
            FeMap m;
#if SB_GAME_CARBON
            const float fx = game::FrontEndScaleX(), fy = std::fabs(game::FrontEndScaleY());
            if (!(fx > 0.0f) || !(fy > 0.0f) || W() < 1.0f || H() < 1.0f)
                return m;
            const video::PictureFit fit = video::PlacePicture(uint32_t(W()), uint32_t(H()), 1280.0f, 720.0f, game::AspectScaleX(), game::AspectScaleY());
            const float pw = fit.width > 0 ? float(fit.width) : W(), ph = fit.height > 0 ? float(fit.height) : H();
            m = { W() * 0.5f - fx * pw * 0.5f, H() * 0.5f - fy * ph * 0.5f, fx * pw / 640.0f, fy * ph / 480.0f, true };
#endif
            return m;
        }

#if SB_GAME_CARBON
        // A part where the editor has it: its box where the game puts it, sized about its centre and moved.
        bool PartRect(const hud::PartState& st, const HudPlace& at, const FeMap& m, ImVec2& a, ImVec2& b)
        {
            if (!m.ok || !st.seen || st.x1 <= st.x0 || st.y1 <= st.y0)
                return false;
            float ax, ay;
            hud::Anchor(st, ax, ay);
            const float x0 = (st.x0 - ax) * at.k + ax + at.dx, x1 = (st.x1 - ax) * at.k + ax + at.dx;
            const float y0 = (st.y0 - ay) * at.k + ay + at.dy, y1 = (st.y1 - ay) * at.k + ay + at.dy;
            a = ImVec2(m.ox + x0 * m.sx, m.oy + y0 * m.sy);
            b = ImVec2(m.ox + x1 * m.sx, m.oy + y1 * m.sy);
            return true;
        }

        // Kept on the screen: two thirds of it at least, each way.
        void KeepOnScreen(HudPlace& at, const hud::PartState& st, const FeMap& m)
        {
            ImVec2 a, b;
            if (!PartRect(st, at, m, a, b))
                return;
            const float mx = std::min((b.x - a.x) * 0.66f, W() * 0.5f), my = std::min((b.y - a.y) * 0.66f, H() * 0.5f);
            float shiftX = 0, shiftY = 0;
            if (b.x < mx)
                shiftX = mx - b.x;
            if (a.x > W() - mx)
                shiftX = W() - mx - a.x;
            if (b.y < my)
                shiftY = my - b.y;
            if (a.y > H() - my)
                shiftY = H() - my - a.y;
            at.dx += shiftX / m.sx;
            at.dy += shiftY / m.sy;
        }
#endif

        // The editor's fingers on the game's HUD: one drags the part it lands on, a second one anywhere sizes it
        // (a pinch).
        bool HudEditorEvent(const SDL_Event& e, float px, float py, bool inBar)
        {
#if SB_GAME_CARBON
            hud::PartState st[kHudParts];
            hud::Parts(st);
            const FeMap m = HudMap();
            const SDL_FingerID id = e.tfinger.fingerID;
            if (e.type == SDL_EVENT_FINGER_DOWN)
            {
                if (s_hudFinger && !s_hudPinch && s_hudSel >= 0)
                {
                    s_hudPinch = id;
                    s_hudPinchD0 = std::max(std::hypot(px - s_hudLastX, py - s_hudLastY), 1.0f);
                    s_hudPinchK0 = s_hud[s_hudSel].k;
                    return true;
                }
                if (inBar)
                    return false;
                int best = -1;
                float bestArea = 1e30f;
                const float pad = 12.0f * S();
                for (int p = 0; p < kHudParts; p++)
                {
                    ImVec2 a, b;
                    if (!PartRect(st[p], s_hud[p], m, a, b))
                        continue;
                    if (px < a.x - pad || px > b.x + pad || py < a.y - pad || py > b.y + pad)
                        continue;
                    const float area = (b.x - a.x) * (b.y - a.y);
                    if (area < bestArea)
                    {
                        bestArea = area;
                        best = p;
                    }
                }
                s_hudSel = best;
                if (best >= 0)
                {
                    s_hudFinger = id;
                    s_hudLastX = s_hudX0 = px;
                    s_hudLastY = s_hudY0 = py;
                    s_hudArmed = true;
                }
                return true;
            }
            if (e.type == SDL_EVENT_FINGER_MOTION)
            {
                if (s_hudSel < 0 || !m.ok)
                    return !inBar;
                if (id == s_hudPinch)
                {
                    const float d = std::hypot(px - s_hudLastX, py - s_hudLastY);
                    HudPlace at = s_hud[s_hudSel];
                    at.k = std::clamp(std::round(s_hudPinchK0 * d / s_hudPinchD0 * 20.0f) / 20.0f, 0.4f, 2.5f);
                    KeepOnScreen(at, st[s_hudSel], m);
                    HudSet(s_hudSel, at);
                    return true;
                }
                if (id == s_hudFinger)
                {
                    if (s_hudArmed && !s_hudPinch)
                    {
                        if (std::hypot(px - s_hudX0, py - s_hudY0) <= theme::TouchSlop())
                            return true;
                        s_hudArmed = false;  // from here, without a jump
                        s_hudLastX = px;
                        s_hudLastY = py;
                    }
                    if (!s_hudPinch)
                    {
                        HudPlace at = s_hud[s_hudSel];
                        at.dx += (px - s_hudLastX) / m.sx;
                        at.dy += (py - s_hudLastY) / m.sy;
                        KeepOnScreen(at, st[s_hudSel], m);
                        HudSet(s_hudSel, at);
                    }
                    s_hudLastX = px;
                    s_hudLastY = py;
                    return true;
                }
                return !inBar;
            }
            if (e.type == SDL_EVENT_FINGER_UP || e.type == SDL_EVENT_FINGER_CANCELED)
            {
                const bool ours = id == s_hudFinger || id == s_hudPinch;
                if (id == s_hudPinch)
                    s_hudPinch = 0;
                if (id == s_hudFinger)
                    s_hudFinger = s_hudPinch = 0;
                return ours || !inBar;
            }
#else
            (void)e, (void)px, (void)py;
#endif
            return !inBar;
        }

        // The editor's game-HUD layer: the game under a light veil, the race's controls faint (what the HUD must
        // stay clear of), each part of the game's HUD a neon box with its name; the picked one with brackets and its
        // size, a hidden one in the warm colour, struck through.
        void DrawHudLayer(ImDrawList* d)
        {
            const float s = S(), t = Time();
            d->AddRectFilled(ImVec2(0, 0), ImVec2(W(), H()), pal::Alpha(pal::VOID_, 0.28f));
            for (const Control& c : s_controls)
                if (c.visible && (c.layer == kRace || c.layer == kBoth) && c.style != kPadStyle && !c.extra)
                    DrawControl(d, c, 0.28f);
#if SB_GAME_CARBON
            hud::PartState st[kHudParts];
            hud::Parts(st);
            const FeMap m = HudMap();
            const bool es = P().lang == Lang::Es;
            int shown = 0;
            // The picked part last: its brackets and its name over the others' (the minimap's and the heat meter's
            // names meet).
            int order[kHudParts];
            for (int i = 0, n = 0; i < kHudParts; i++)
                if (i != s_hudSel)
                    order[n++] = i;
            if (s_hudSel >= 0 && s_hudSel < kHudParts)
                order[kHudParts - 1] = s_hudSel;
            for (const int p : order)
            {
                ImVec2 a, b;
                if (!PartRect(st[p], s_hud[p], m, a, b))
                    continue;
                shown++;
                const HudPlace& at = s_hud[p];
                const bool sel = p == s_hudSel;
                char tag[96];
                a = ImVec2(a.x - 4 * s, a.y - 4 * s);
                b = ImVec2(b.x + 4 * s, b.y + 4 * s);
                if (sel)
                {
                    const float len = 14 * s + 4 * s * std::sin(t * 5.0f);
                    d->AddRectFilled(a, b, pal::Alpha(pal::NEON, 0.10f));
                    Brackets(d, a, b, len, pal::Alpha(pal::HALO, 0.6f), 5.0f * s);
                    Brackets(d, a, b, len, at.hidden ? pal::WARM : pal::NEON, 2.2f * s);
                    snprintf(tag, sizeof(tag), "%s  %.0f%%%s", hud::Name(p, es), at.k * 100.0f, at.hidden ? (es ? "  ·  OCULTO" : "  ·  HIDDEN") : "");
                }
                else if (at.hidden)
                {
                    Dashed(d, a, b, pal::Alpha(pal::WARM, 0.85f), 1.3f * s);
                    NeonLine(d, a, b, pal::WARM, 2.0f * s, 0.8f, true);
                    snprintf(tag, sizeof(tag), "%s  ·  %s", hud::Name(p, es), es ? "OCULTO" : "HIDDEN");
                }
                else
                {
                    d->AddRectFilled(a, b, pal::Alpha(pal::NEON, 0.05f));
                    Dashed(d, a, b, pal::Alpha(pal::NEON, st[p].now ? 0.8f : 0.4f), 1.4f * s);
                    snprintf(tag, sizeof(tag), "%s%s", hud::Name(p, es), st[p].now ? "" : (es ? "  (no está ahora)" : "  (not up now)"));
                }
                // Its name below the box, or above it near the bottom.
                const ImVec2 te = HudExtent(13, tag, 0.08f);
                const bool above = b.y + te.y + 10 * s > H();
                const ImVec2 tp(std::clamp((a.x + b.x - te.x) * 0.5f, 4 * s, std::max(4 * s, W() - te.x - 4 * s)), above ? a.y - te.y - 6 * s : b.y + 4 * s);
                d->AddRectFilled(ImVec2(tp.x - 5 * s, tp.y - 2 * s), ImVec2(tp.x + te.x + 5 * s, tp.y + te.y + 2 * s), pal::Alpha(pal::VOID_, 0.7f));
                Hud(d, tp, 13, sel ? pal::NEON : at.hidden ? pal::WARM_SOFT : pal::TEXT, tag, sel ? 0.3f : 0.0f, 0.08f);
            }
            if (!shown)
            {
                const char* msg = L("El HUD del juego aparece en una carrera o en la ciudad: abrí el editor ahí para moverlo.",
                    "The game's HUD shows in a race or in the city: open the editor there to move it.");
                const ImVec2 te = HudExtent(16, msg, 0.06f);
                const ImVec2 tp(std::max(8 * s, (W() - te.x) * 0.5f), H() * 0.5f - te.y * 0.5f);
                d->AddRectFilled(ImVec2(tp.x - 16 * s, tp.y - 10 * s), ImVec2(tp.x + te.x + 16 * s, tp.y + te.y + 10 * s), pal::Alpha(pal::VOID_, 0.85f));
                Hud(d, tp, 16, pal::TEXT, msg, 0.0f, 0.06f);
            }
#endif
        }

        // --- The editor ---------------------------------------------------
        bool EditorEvent(const SDL_Event& e)
        {
            if (s_editAsk || s_picOpen)
                return false;  // the question (or the Picture panel) takes every touch (ImGui's)
            const float px = e.tfinger.x * W(), py = e.tfinger.y * H();
            const bool inBar = px >= s_barA.x && px <= s_barB.x && py >= s_barA.y && py <= s_barB.y;
            if (s_editLayer == kGameHud)
                return HudEditorEvent(e, px, py, inBar);
            if (e.type == SDL_EVENT_FINGER_DOWN)
            {
                if (inBar)
                    return false;  // the toolbar is ImGui's
                for (int i = int(s_controls.size()) - 1; i >= 0; i--)
                    if (OnLayer(s_controls[i]) && Hit(s_controls[i], px, py, 0.1f))
                    {
                        s_selected = i;
                        s_dragFinger = e.tfinger.fingerID;
                        s_dragDX = Centre(s_controls[i]).x - px;
                        s_dragDY = Centre(s_controls[i]).y - py;
                        s_dragArmed = true;
                        s_dragX0 = px;
                        s_dragY0 = py;
                        return true;
                    }
                s_selected = -1;
                return true;
            }
            if (e.type == SDL_EVENT_FINGER_MOTION && s_dragFinger == e.tfinger.fingerID && s_selected >= 0)
            {
                Control& c = s_controls[s_selected];
                if (s_dragArmed)
                {
                    if (std::hypot(px - s_dragX0, py - s_dragY0) <= theme::TouchSlop())
                        return true;
                    s_dragArmed = false;  // from here, without a jump
                    s_dragDX = Centre(c).x - px;
                    s_dragDY = Centre(c).y - py;
                }
                c.x = std::clamp((px + s_dragDX) / W(), 0.02f, 0.98f);
                c.y = std::clamp((py + s_dragDY) / H(), 0.03f, 0.97f);
                if (c.kind == Kind::Counter)
                {
                    const ImVec2 o = Centre(c);  // (the plate whole on the screen)
                    c.x = o.x / W();
                    c.y = o.y / H();
                }
                return true;
            }
            if ((e.type == SDL_EVENT_FINGER_UP || e.type == SDL_EVENT_FINGER_CANCELED) && s_dragFinger == e.tfinger.fingerID)
            {
                s_dragFinger = 0;
                return true;
            }
            return !inBar;
        }

        void RefreshProfiles()
        {
            s_profileList = Profiles();
            auto it = std::find(s_profileList.begin(), s_profileList.end(), P().profile);
            if (it == s_profileList.end())
            {
                s_profileList.push_back(P().profile);
                it = s_profileList.end() - 1;
            }
            s_profileIndex = int(it - s_profileList.begin());
        }

        const char* Label(const Control& c) { return P().lang == Lang::Es ? c.es : c.en; }

        // --- Drawing ------------------------------------------------------
        // Outlined neon: a lit line with a thin dark halo behind it (it reads on
        // a white sky as on a night street), a face that is nearly clear, line
        // icons of our own; a held control lights up and sends a ring out.
        struct Fx
        {
            float glow = 0;    // 0..1, eased toward held
            float ripple = 1;  // 0..1 since the last press (1: done)
            bool was = false;
        };
        std::vector<Fx> s_fx;

        const Fx& FxOf(const Control& c)
        {
            static const Fx none;
            const size_t i = size_t(&c - s_controls.data());
            return i < s_fx.size() ? s_fx[i] : none;
        }

        // Each frame, before drawing: the glows and rings follow the fingers.
        void StepFx()
        {
            const float dt = std::min(ImGui::GetIO().DeltaTime, 0.1f);
            if (s_fx.size() != s_controls.size())
                s_fx.resize(s_controls.size());
            const bool speedOn = GameSpeedbreaker() && ActiveLayer() == kRace;
            for (size_t i = 0; i < s_controls.size(); i++)
            {
                Fx& f = s_fx[i];
                // The speedbreaker's lit while the game's is on (a tap the game refused, under 30 mph or with the
                // meter empty, leaves it dark).
                const bool held = s_controls[i].held || (speedOn && !std::strcmp(s_controls[i].id, "speedbreaker") && (Bits(s_controls[i]) & kX));
                if (held && !f.was)
                    f.ripple = 0.0f;
                f.was = held;
                f.glow += ((held ? 1.0f : 0.0f) - f.glow) * (1.0f - std::exp(-dt * (held ? 30.0f : 9.0f)));
                f.ripple = std::min(1.0f, f.ripple + dt / 0.38f);
            }
        }

        ImU32 Lit(const Control& c) { return c.kind == Kind::Brake ? pal::WARM : pal::NEON; }

        // Lines in a unit box ([-1, 1], y down) round o, u pixels a unit.
        struct Pen
        {
            ImDrawList* d;
            ImVec2 o;
            float u, thick, alpha;
            ImU32 col;
            ImVec2 At(float x, float y) const { return ImVec2(o.x + x * u, o.y + y * u); }
            void Line(std::initializer_list<ImVec2> pts, bool closed = false) const
            {
                ImVec2 p[8];
                int n = 0;
                for (const ImVec2& q : pts)
                    if (n < 8)
                        p[n++] = At(q.x, q.y);
                NeonPolyline(d, p, n, closed, col, thick, alpha, true);
            }
            void Round(float x0, float y0, float x1, float y1, float r) const
            {
                d->PathRect(At(x0, y0), At(x1, y1), r * u);
                std::vector<ImVec2> p(d->_Path.begin(), d->_Path.end());
                d->PathClear();
                NeonPolyline(d, p.data(), int(p.size()), true, col, thick, alpha, true);
            }
            void Arc(float cx, float cy, float r, float a0, float a1) const { NeonArc(d, At(cx, cy), r * u, a0, a1, col, thick, alpha, true); }
            void Circle(float cx, float cy, float r) const { NeonCircle(d, At(cx, cy), r * u, col, thick, alpha, true); }
        };

        // The player's picture on a button (Touch > Button images): round, inside its ring. False: none (or no room for
        // its texture): the button's own icon.
        bool DrawPicture(ImDrawList* d, const Control& c, ImVec2 o, float r, float alpha)
        {
            auto it = s_images.find(c.id);
            ImTextureRef tex;
            ImVec2 size;
            if (it == s_images.end() || !pics::Texture(it->second, tex, size) || size.x < 1.0f || size.y < 1.0f)
                return false;
            // (the picture's middle square fills the circle)
            const float rr = r * 0.82f, k = std::min(size.x, size.y);
            const ImVec2 uv0((size.x - k) * 0.5f / size.x, (size.y - k) * 0.5f / size.y), uv1(1.0f - uv0.x, 1.0f - uv0.y);
            d->AddImageRounded(tex, ImVec2(o.x - rr, o.y - rr), ImVec2(o.x + rr, o.y + rr), uv0, uv1,
                IM_COL32(255, 255, 255, int(255.0f * std::clamp(alpha, 0.0f, 1.0f))), rr);
            return true;
        }

        // A button's icon (by its id), in a circle of radius r.
        void Icon(ImDrawList* d, const Control& c, ImVec2 o, float r, ImU32 col, float alpha)
        {
            if (DrawPicture(d, c, o, r, alpha))
                return;
            const float s = S();
            const Pen pen{ d, o, r * 0.5f, std::max(1.6f * s, r * 0.055f), alpha, col };
            const std::string id = c.id;
            if (id == "nitro")
            {
                // A bottle with its valve, a bolt on it.
                pen.Round(-0.42f, -0.30f, 0.42f, 0.98f, 0.22f);
                pen.Line({ ImVec2(-0.16f, -0.30f), ImVec2(-0.16f, -0.60f), ImVec2(0.16f, -0.60f), ImVec2(0.16f, -0.30f) });
                pen.Line({ ImVec2(0.0f, -0.60f), ImVec2(0.0f, -0.80f) });
                pen.Line({ ImVec2(-0.38f, -0.84f), ImVec2(0.38f, -0.84f) });
                pen.Line({ ImVec2(0.10f, -0.08f), ImVec2(-0.15f, 0.38f), ImVec2(0.10f, 0.38f), ImVec2(-0.12f, 0.80f) });
            }
            else if (id == "speedbreaker")
            {
                // A stopwatch: time slowed.
                pen.Circle(0.0f, 0.14f, 0.74f);
                pen.Line({ ImVec2(-0.17f, -0.86f), ImVec2(0.17f, -0.86f) });
                pen.Line({ ImVec2(0.0f, -0.86f), ImVec2(0.0f, -0.60f) });
                pen.Line({ ImVec2(0.55f, -0.46f), ImVec2(0.70f, -0.61f) });
                pen.Line({ ImVec2(0.0f, 0.14f), ImVec2(0.0f, -0.32f) });
                pen.Line({ ImVec2(0.0f, 0.14f), ImVec2(0.30f, 0.30f) });
                for (int k = 0; k < 4; k++)
                {
                    const float a = float(k) * IM_PI * 0.5f;
                    pen.Line({ ImVec2(std::cos(a) * 0.56f, 0.14f + std::sin(a) * 0.56f), ImVec2(std::cos(a) * 0.68f, 0.14f + std::sin(a) * 0.68f) });
                }
            }
            else if (id == "handbrake")
            {
                // A ring with a P, brackets either side.
                pen.Circle(0.0f, 0.0f, 0.54f);
                pen.Arc(0.0f, 0.0f, 0.86f, IM_PI * 0.72f, IM_PI * 1.28f);
                pen.Arc(0.0f, 0.0f, 0.86f, -IM_PI * 0.28f, IM_PI * 0.28f);
                pen.Line({ ImVec2(-0.15f, 0.30f), ImVec2(-0.15f, -0.30f), ImVec2(0.06f, -0.30f) });
                pen.Arc(0.06f, -0.13f, 0.17f, -IM_PI * 0.5f, IM_PI * 0.5f);
                pen.Line({ ImVec2(0.06f, 0.04f), ImVec2(-0.15f, 0.04f) });
            }
            else if (id == "camera")
            {
                // A film camera: body, lens, two reels.
                pen.Round(-0.86f, -0.30f, 0.36f, 0.56f, 0.14f);
                pen.Line({ ImVec2(0.36f, 0.02f), ImVec2(0.86f, -0.26f), ImVec2(0.86f, 0.50f), ImVec2(0.36f, 0.22f) });
                pen.Circle(-0.56f, -0.56f, 0.20f);
                pen.Circle(-0.10f, -0.56f, 0.20f);
            }
            else if (id == "lookback")
            {
                // A U-turn: look behind.
                pen.Line({ ImVec2(0.42f, 0.70f), ImVec2(0.42f, -0.06f) });
                pen.Arc(0.02f, -0.06f, 0.40f, 0.0f, -IM_PI);
                pen.Line({ ImVec2(-0.38f, -0.06f), ImVec2(-0.38f, 0.44f) });
                pen.Line({ ImVec2(-0.64f, 0.18f), ImVec2(-0.38f, 0.48f), ImVec2(-0.12f, 0.18f) });
            }
            else if (id == "pause")
            {
                pen.Round(-0.44f, -0.58f, -0.12f, 0.58f, 0.06f);
                pen.Round(0.12f, -0.58f, 0.44f, 0.58f, 0.06f);
            }
            else if (id == "shiftup" || id == "shiftdown")
            {
                // A chevron, and + or - under it.
                const float dir = id == "shiftup" ? 1.0f : -1.0f;
                pen.Line({ ImVec2(-0.55f, -0.10f + 0.15f * dir), ImVec2(0.0f, -0.10f - 0.40f * dir), ImVec2(0.55f, -0.10f + 0.15f * dir) });
                pen.Line({ ImVec2(-0.28f, 0.55f), ImVec2(0.28f, 0.55f) });
                if (dir > 0)
                    pen.Line({ ImVec2(0.0f, 0.27f), ImVec2(0.0f, 0.83f) });
            }
            else if (id == "up" || id == "down" || id == "left" || id == "right")
            {
                // A chevron the way it moves.
                const float dx = id == "left" ? -1.0f : id == "right" ? 1.0f : 0.0f, dy = id == "up" ? -1.0f : id == "down" ? 1.0f : 0.0f;
                const float px = -dy, py = dx;  // across
                pen.Line({ ImVec2(-dx * 0.25f + px * 0.55f, -dy * 0.25f + py * 0.55f), ImVec2(dx * 0.35f, dy * 0.35f),
                    ImVec2(-dx * 0.25f - px * 0.55f, -dy * 0.25f - py * 0.55f) });
            }
            else if (id == "torace")
            {
                // The wheel's rim and hub: back to driving.
                pen.Circle(0.0f, 0.0f, 0.70f);
                pen.Circle(0.0f, 0.0f, 0.18f);
                pen.Line({ ImVec2(-0.70f, 0.0f), ImVec2(-0.18f, 0.0f) });
                pen.Line({ ImVec2(0.18f, 0.0f), ImVec2(0.70f, 0.0f) });
                pen.Line({ ImVec2(0.0f, 0.18f), ImVec2(0.0f, 0.70f) });
            }
            else if (id == "crew")
            {
                // Two helmets side by side: the crew member.
                pen.Arc(-0.30f, 0.05f, 0.36f, -IM_PI, 0.0f);
                pen.Line({ ImVec2(-0.66f, 0.05f), ImVec2(-0.66f, 0.42f), ImVec2(0.06f, 0.42f), ImVec2(0.06f, 0.05f) });
                pen.Line({ ImVec2(-0.50f, 0.05f), ImVec2(-0.10f, 0.05f) });
                pen.Arc(0.36f, -0.22f, 0.32f, -IM_PI * 0.95f, -IM_PI * 0.05f);
                pen.Line({ ImVec2(0.68f, -0.22f), ImVec2(0.68f, 0.12f), ImVec2(0.22f, 0.12f) });
                pen.Line({ ImVec2(-0.62f, 0.72f), ImVec2(0.62f, 0.72f) });
            }
            else if (id == "engage")
            {
                // A flag on a pole: engage the event (or enter the shop).
                pen.Line({ ImVec2(-0.50f, 0.85f), ImVec2(-0.50f, -0.80f) });
                pen.Line({ ImVec2(-0.50f, -0.75f), ImVec2(0.65f, -0.62f), ImVec2(0.30f, -0.30f), ImVec2(0.65f, 0.02f), ImVec2(-0.50f, 0.02f) });
            }
            else if (id == "map")
            {
                // A folded map with a pin.
                pen.Line({ ImVec2(-0.80f, -0.55f), ImVec2(-0.28f, -0.75f), ImVec2(0.28f, -0.55f), ImVec2(0.80f, -0.75f), ImVec2(0.80f, 0.55f),
                    ImVec2(0.28f, 0.75f), ImVec2(-0.28f, 0.55f), ImVec2(-0.80f, 0.75f) }, true);
                pen.Line({ ImVec2(-0.28f, -0.75f), ImVec2(-0.28f, 0.55f) });
                pen.Line({ ImVec2(0.28f, -0.55f), ImVec2(0.28f, 0.75f) });
            }
            else if (id == "reset")
            {
                // A circular arrow: put the car back on the road.
                pen.Arc(0.0f, 0.05f, 0.62f, -IM_PI * 0.30f, IM_PI * 1.45f);
                pen.Line({ ImVec2(0.20f, -0.78f), ImVec2(0.56f, -0.40f), ImVec2(0.04f, -0.26f) });
            }
            else if (id == "combo")
            {
                // Full gas and nitro: chevrons up beside a bolt.
                pen.Line({ ImVec2(-0.80f, -0.05f), ImVec2(-0.45f, -0.40f), ImVec2(-0.10f, -0.05f) });
                pen.Line({ ImVec2(-0.80f, 0.35f), ImVec2(-0.45f, 0.00f), ImVec2(-0.10f, 0.35f) });
                pen.Line({ ImVec2(0.50f, -0.70f), ImVec2(0.18f, 0.06f), ImVec2(0.52f, 0.06f), ImVec2(0.22f, 0.74f) });
            }
            else if (id == "back")
            {
                // An arrow back: a chevron and its tail bent down, as a return key.
                pen.Line({ ImVec2(-0.28f, -0.62f), ImVec2(-0.70f, -0.22f), ImVec2(-0.28f, 0.18f) });
                pen.Line({ ImVec2(-0.68f, -0.22f), ImVec2(0.30f, -0.22f), ImVec2(0.62f, 0.06f), ImVec2(0.62f, 0.40f), ImVec2(0.34f, 0.66f), ImVec2(-0.10f, 0.66f) });
            }
            else if (id == "more")
            {
                // Three dots in a row; open: a cross.
                if (s_moreOpen)
                {
                    pen.Line({ ImVec2(-0.42f, -0.42f), ImVec2(0.42f, 0.42f) });
                    pen.Line({ ImVec2(-0.42f, 0.42f), ImVec2(0.42f, -0.42f) });
                }
                else
                    for (int k = -1; k <= 1; k++)
                        pen.Circle(float(k) * 0.52f, 0.0f, 0.13f);
            }
            else if (id == "gear")
            {
                // A gear: eight teeth with sloped flanks round a body lit through faintly (a part, not only its
                // outline), a machined groove and the bore, dark, so it reads as a hole. Held, it turns.
                constexpr int kTeeth = 8;
                const float glow = FxOf(c).glow, step = 2.0f * IM_PI / float(kTeeth);
                const float turn = step * 0.5f + glow * Time() * 1.8f;
                const float tip = 1.08f, root = 0.80f;
                ImVec2 p[kTeeth * 5];
                int n = 0;
                for (int k = 0; k < kTeeth; k++)
                {
                    const float a = turn + float(k) * step;
                    const auto at = [&](float rad, float ang) { return pen.At(std::cos(ang) * rad, std::sin(ang) * rad); };
                    p[n++] = at(root, a - 0.22f);
                    p[n++] = at(tip, a - 0.13f);
                    p[n++] = at(tip, a + 0.13f);
                    p[n++] = at(root, a + 0.22f);
                    p[n++] = at(root, a + step * 0.5f);  // (the root between two teeth, round)
                }
                d->AddConcavePolyFilled(p, n, pal::Alpha(pal::NEON, (0.16f + 0.24f * glow) * alpha));
                NeonPolyline(d, p, n, true, col, pen.thick, alpha, true);
                d->AddCircle(o, 0.55f * pen.u, pal::Alpha(col, 0.55f * alpha), 40, std::max(1.0f, pen.thick * 0.55f));
                d->AddCircleFilled(o, 0.31f * pen.u, pal::Alpha(pal::HALO, 0.55f * alpha), 28);
                pen.Circle(0.0f, 0.0f, 0.31f);
            }
            else
            {
                // A pad button's letters (A, B, X, Y, LB, RB, LT, RT): big, as on the pad; any other name small.
                const size_t n = std::strlen(c.en);
                const float size = n <= 2 ? std::clamp(r / s * (n == 1 ? 0.78f : 0.56f), 14.0f, 40.0f) : std::clamp(r / s * 0.26f, 10.0f, 18.0f);
                HudCentered(d, ImVec2(o.x - r, o.y - r), ImVec2(o.x + r, o.y + r), size, pal::Alpha(col, alpha), Label(c));
            }
        }

        // A label under a control, dark-edged (the editor's).
        void Caption(ImDrawList* d, ImVec2 centreTop, const char* t, ImU32 col, float alpha)
        {
            const float s = S();
            const ImVec2 te = HudExtent(12, t, 0.12f);
            const ImVec2 p(std::round(centreTop.x - te.x * 0.5f), std::round(centreTop.y));
            static const float off[4][2] = { { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 } };
            for (const auto& k : off)
                Hud(d, ImVec2(p.x + k[0] * s, p.y + k[1] * s), 12, pal::Alpha(pal::HALO, 0.75f * alpha), t, 0.0f, 0.12f);
            Hud(d, p, 12, pal::Alpha(col, alpha), t, 0.0f, 0.12f);
        }

        void Ripple(ImDrawList* d, ImVec2 o, float r, const Fx& f, ImU32 col, float alpha)
        {
            if (f.ripple >= 1.0f)
                return;
            const float t = f.ripple, e = 1.0f - (1.0f - t) * (1.0f - t);
            NeonCircle(d, o, r * (1.0f + 0.45f * e), col, 2.0f * S(), alpha * (1.0f - t) * 0.9f);
        }

        void DrawWheel(ImDrawList* d, const Control& c, float alpha)
        {
            const ImVec2 o(c.x * W(), c.y * H());
            const float r = Radius(c), s = S();
            const Fx& f = FxOf(c);
            const float angle = s_steerOut * 1.75f;  // about 100 degrees at full lock
            const float g = f.glow;
            d->AddCircleFilled(o, r, pal::Alpha(pal::HALO, 0.14f * alpha), 64);
            if (g > 0.01f)
                d->AddCircleFilled(o, r, pal::Alpha(pal::NEON, 0.06f * g * alpha), 64);
            // The rim: a lit outer line, a fine inner one, grips at 9 and 3.
            NeonCircle(d, o, r, pal::NEON, (2.4f + 0.8f * g) * s, alpha, true);
            d->AddCircle(o, r - 10 * s, pal::Alpha(pal::NEON, 0.35f * alpha), 64, 1.0f * s);
            for (int side = 0; side < 2; side++)
            {
                const float mid = angle + (side == 0 ? IM_PI : 0.0f);
                NeonArc(d, o, r - 5 * s, mid - 0.42f, mid + 0.42f, pal::NEON, 5.0f * s, alpha * (0.55f + 0.45f * g), true);
            }
            // How far it is turned, round the outside (warm near full lock).
            if (std::fabs(s_steerOut) > 0.01f)
            {
                const float top = -IM_PI * 0.5f;
                NeonArc(d, o, r + 10 * s, top, top + angle, std::fabs(s_steerOut) > 0.85f ? pal::WARM : pal::NEON, 3.0f * s, alpha, true);
            }
            // Three spokes and the hub, turned; the top mark warm.
            for (int k = 0; k < 3; k++)
            {
                const float a = angle + IM_PI * 0.5f + float(k) * IM_PI * 2.0f / 3.0f;
                const ImVec2 dir(std::cos(a), std::sin(a));
                NeonLine(d, ImVec2(o.x + dir.x * r * 0.27f, o.y + dir.y * r * 0.27f), ImVec2(o.x + dir.x * (r - 11 * s), o.y + dir.y * (r - 11 * s)),
                    pal::NEON, 1.8f * s, alpha * 0.8f, true);
            }
            NeonCircle(d, o, r * 0.25f, pal::NEON, 2.0f * s, alpha, true);
            if (g > 0.01f)
                d->AddCircleFilled(o, r * 0.25f, pal::Alpha(pal::NEON, 0.35f * g * alpha), 32);
            const float ma = angle - IM_PI * 0.5f;
            const ImVec2 mc(o.x + std::cos(ma) * r, o.y + std::sin(ma) * r);
            const ImVec2 tg(-std::sin(ma), std::cos(ma)), rd(std::cos(ma), std::sin(ma));
            const ImVec2 n0(mc.x + rd.x * 7 * s, mc.y + rd.y * 7 * s);
            const ImVec2 n1(mc.x - rd.x * 7 * s + tg.x * 7 * s, mc.y - rd.y * 7 * s + tg.y * 7 * s);
            const ImVec2 n2(mc.x - rd.x * 7 * s - tg.x * 7 * s, mc.y - rd.y * 7 * s - tg.y * 7 * s);
            d->AddTriangle(n0, n1, n2, pal::Alpha(pal::HALO, 0.6f * alpha), 3.0f * s);
            d->AddTriangleFilled(n0, n1, n2, pal::Alpha(pal::WARM, alpha));
            Ripple(d, o, r, f, pal::NEON, alpha);
        }

        void DrawArrows(ImDrawList* d, const Control& c, float alpha)
        {
            ImVec2 a, b;
            Rect(c, a, b);
            const float s = S(), mid = (a.x + b.x) * 0.5f, gap = 10 * s;
            for (int side = 0; side < 2; side++)
            {
                const bool held = side == 0 ? s_leftFinger != 0 : s_rightFinger != 0;
                const ImVec2 pa(side == 0 ? a.x : mid + gap, a.y), pb(side == 0 ? mid - gap : b.x, b.y);
                const float cut = 12 * s;
                const ImVec2 box[6] = { ImVec2(pa.x + cut, pa.y), ImVec2(pb.x, pa.y), ImVec2(pb.x, pb.y - cut), ImVec2(pb.x - cut, pb.y), ImVec2(pa.x, pb.y),
                    ImVec2(pa.x, pa.y + cut) };
                d->AddConvexPolyFilled(box, 6, pal::Alpha(held ? pal::NEON : pal::HALO, (held ? 0.22f : 0.14f) * alpha));
                {
                    const float in = 4.0f * s;
                    const ImVec2 inner[6] = { ImVec2(box[0].x, box[0].y + in), ImVec2(box[1].x - in, box[1].y + in), ImVec2(box[2].x - in, box[2].y),
                        ImVec2(box[3].x, box[3].y - in), ImVec2(box[4].x + in, box[4].y - in), ImVec2(box[5].x + in, box[5].y) };
                    d->AddPolyline(inner, 6, pal::Alpha(pal::HALO, 0.30f * alpha), ImDrawFlags_Closed, 6.0f * s);
                }
                NeonPolyline(d, box, 6, true, held ? pal::Mix(pal::NEON, pal::NEON_CORE, 0.35f) : pal::NEON, 2.2f * s, alpha, true);
                // Segments along the bottom edge, from the centre outwards (lit while held).
                for (int k = 0; k < 5; k++)
                {
                    const float t0 = 0.18f + 0.14f * float(k), x0 = side == 0 ? pb.x - (pb.x - pa.x) * t0 : pa.x + (pb.x - pa.x) * t0;
                    const float x1 = x0 + (side == 0 ? -1.0f : 1.0f) * (pb.x - pa.x) * 0.09f, y = pb.y - 9.0f * s;
                    d->AddLine(ImVec2(x0, y), ImVec2(x1, y), pal::Alpha(held ? pal::NEON_CORE : pal::NEON, (held ? 0.95f : 0.35f) * alpha), 3.0f * s);
                }
                const float cx = (pa.x + pb.x) * 0.5f, cy = (pa.y + pb.y) * 0.5f, h = (pb.y - pa.y) * 0.24f, dir = side == 0 ? -1.0f : 1.0f;
                for (int k = 0; k < 2; k++)
                {
                    const float x = cx + dir * (float(k) * h * 0.7f - h * 0.35f);
                    const ImVec2 p[3] = { ImVec2(x - dir * h * 0.45f, cy - h), ImVec2(x + dir * h * 0.45f, cy), ImVec2(x - dir * h * 0.45f, cy + h) };
                    NeonPolyline(d, p, 3, false, held ? pal::NEON_CORE : pal::NEON, 2.6f * s, alpha * (k == 0 ? 0.6f : 1.0f), true);
                }
            }
        }

        void DrawSlider(ImDrawList* d, const Control& c, float alpha, bool held)
        {
            ImVec2 a, b;
            Rect(c, a, b);
            const float s = S();
            const float cut = 10 * s;
            const ImVec2 box[6] = { ImVec2(a.x + cut, a.y), ImVec2(b.x, a.y), ImVec2(b.x, b.y - cut), ImVec2(b.x - cut, b.y), ImVec2(a.x, b.y), ImVec2(a.x, a.y + cut) };
            d->AddConvexPolyFilled(box, 6, pal::Alpha(pal::HALO, 0.14f * alpha));
            NeonPolyline(d, box, 6, true, held ? pal::Mix(pal::NEON, pal::NEON_CORE, 0.35f) : pal::NEON, 2.2f * s, alpha, true);
            const float cy = (a.y + b.y) * 0.5f, mid = (a.x + b.x) * 0.5f, half = (b.x - a.x) * 0.5f - 16 * s;
            for (int k = -4; k <= 4; k++)
            {
                const float x = mid + half * float(k) / 4.0f;
                d->AddLine(ImVec2(x, cy - (k == 0 ? 12 : 6) * s), ImVec2(x, cy + (k == 0 ? 12 : 6) * s), pal::Alpha(pal::NEON, (k == 0 ? 0.7f : 0.35f) * alpha), 1.5f * s);
            }
            const float kx = mid + s_steerOut * half;
            d->AddRectFilled(ImVec2(std::min(mid, kx), cy - 3 * s), ImVec2(std::max(mid, kx), cy + 3 * s), pal::Alpha(pal::NEON, 0.7f * alpha));
            NeonLine(d, ImVec2(kx, a.y + 7 * s), ImVec2(kx, b.y - 7 * s), std::fabs(s_steerOut) > 0.85f ? pal::WARM : pal::NEON, 4.0f * s, alpha, true);
        }

        // A convex outline (clockwise on the screen) moved out by g all round, its corners mitred: the same gap
        // along every side and chamfer (a pedal's ring when it is pressed grows evenly from the shape).
        void OffsetOutline(const ImVec2* p, int n, float g, ImVec2* out)
        {
            for (int i = 0; i < n; i++)
            {
                const ImVec2 a = p[(i + n - 1) % n], o = p[i], b = p[(i + 1) % n];
                ImVec2 e1(o.x - a.x, o.y - a.y), e2(b.x - o.x, b.y - o.y);
                const float l1 = std::max(std::hypot(e1.x, e1.y), 1e-3f), l2 = std::max(std::hypot(e2.x, e2.y), 1e-3f);
                const ImVec2 n1(e1.y / l1, -e1.x / l1), n2(e2.y / l2, -e2.x / l2);  // (outward: clockwise, y down)
                const float k = g / std::max(1.0f + n1.x * n2.x + n1.y * n2.y, 0.2f);
                out[i] = ImVec2(o.x + (n1.x + n2.x) * k, o.y + (n1.y + n2.y) * k);
            }
        }

        // The outline's left and right x at height y (its chamfers, top left and bottom right, cut in).
        void ChamferSpan(ImVec2 a, ImVec2 b, float cut, float y, float& x0, float& x1)
        {
            x0 = a.x + std::max(0.0f, cut - (y - a.y));
            x1 = b.x - std::max(0.0f, cut - (b.y - y));
        }

        void DrawPedal(ImDrawList* d, const Control& c, float alpha)
        {
            ImVec2 a, b;
            Rect(c, a, b);
            const float s = S();
            const bool gas = c.kind == Kind::Gas;
            const ImU32 lit = Lit(c);
            const Fx& f = FxOf(c);
            const float cut = 16 * s;
            const ImVec2 box[6] = { ImVec2(a.x + cut, a.y), ImVec2(b.x, a.y), ImVec2(b.x, b.y - cut), ImVec2(b.x - cut, b.y), ImVec2(a.x, b.y), ImVec2(a.x, a.y + cut) };
            d->AddConvexPolyFilled(box, 6, pal::Alpha(pal::HALO, 0.16f * alpha));
            {
                const float in = 4.0f * s;
                const ImVec2 inner[6] = { ImVec2(box[0].x, box[0].y + in), ImVec2(box[1].x - in, box[1].y + in), ImVec2(box[2].x - in, box[2].y),
                    ImVec2(box[3].x, box[3].y - in), ImVec2(box[4].x + in, box[4].y - in), ImVec2(box[5].x + in, box[5].y) };
                d->AddPolyline(inner, 6, pal::Alpha(pal::HALO, 0.30f * alpha), ImDrawFlags_Closed, 6.0f * s);
            }
            const bool lever = gas && Lever();
            const float level = lever ? (c.held ? c.value : s_gasLever) : c.held ? c.value : 0.0f;
            if (lever)
                for (int k = 1; k < 4; k++)
                {
                    const float y = b.y - (b.y - a.y) * (0.1f + 0.8f * float(k) / 4.0f);
                    d->AddLine(ImVec2(b.x - 14 * s, y), ImVec2(b.x - 4 * s, y), pal::Alpha(lit, 0.75f * alpha), 2.0f * s);
                }
            // The depth (a button: all of it while held; the lever: where it was left), from the bottom up, and its edge.
            if (level > 0.001f)
            {
                const float top = b.y - (b.y - a.y) * (lever ? 0.1f + 0.8f * level : level);
                d->PushClipRect(ImVec2(a.x, top), b, true);
                d->AddConvexPolyFilled(box, 6, pal::Alpha(lit, 0.10f * alpha));
                d->AddRectFilledMultiColor(ImVec2(a.x, top), b, pal::Alpha(lit, 0.08f * alpha), pal::Alpha(lit, 0.08f * alpha), pal::Alpha(lit, 0.40f * alpha),
                    pal::Alpha(lit, 0.40f * alpha));
                d->PopClipRect();
                // (Within the outline at that height, the chamfers too: held to the top it was wider on the left.)
                float x0, x1;
                ChamferSpan(a, b, cut, top, x0, x1);
                NeonLine(d, ImVec2(x0 + 5 * s, top), ImVec2(x1 - 5 * s, top), lit, 2.4f * s, alpha, true);
                if (lever)
                {
                    // The lever's mark: notches on both sides, so where it stands reads at a glance.
                    const float n = 7.0f * s;
                    const ImVec2 l[3] = { ImVec2(a.x - n, top - n), ImVec2(a.x + 2 * s, top), ImVec2(a.x - n, top + n) };
                    const ImVec2 r[3] = { ImVec2(b.x + n, top - n), ImVec2(b.x - 2 * s, top), ImVec2(b.x + n, top + n) };
                    d->AddTriangleFilled(l[0], l[1], l[2], pal::Alpha(pal::NEON_CORE, alpha));
                    d->AddTriangleFilled(r[0], r[1], r[2], pal::Alpha(pal::NEON_CORE, alpha));
                }
            }
            // Grip ridges.
            for (int k = 1; k < 7; k++)
            {
                const float y = a.y + (b.y - a.y) * (0.24f + 0.68f * float(k) / 7.0f);
                d->AddLine(ImVec2(a.x + 12 * s, y), ImVec2(b.x - 12 * s, y - 5 * s), pal::Alpha(lit, 0.32f * alpha), 1.6f * s);
            }
            // Held: brighter, not thicker (a thicker line grew the square corners, top right and bottom left, more
            // than the chamfered ones: the right tip stood out when pressed).
            NeonPolyline(d, box, 6, true, pal::Mix(lit, pal::NEON_CORE, 0.35f * f.glow), 2.2f * s, alpha, true);
            // Its sign at the top: chevrons up for the gas, down for the brake.
            const float cx = (a.x + b.x) * 0.5f, w = (b.x - a.x) * 0.24f, y0 = a.y + (b.y - a.y) * 0.12f;
            for (int k = 0; k < 2; k++)
            {
                const float y = y0 + float(k) * w * 0.62f;
                const ImVec2 up[3] = { ImVec2(cx - w, y + w * 0.5f), ImVec2(cx, y - w * 0.1f), ImVec2(cx + w, y + w * 0.5f) };
                const ImVec2 dn[3] = { ImVec2(cx - w, y - w * 0.1f), ImVec2(cx, y + w * 0.5f), ImVec2(cx + w, y - w * 0.1f) };
                NeonPolyline(d, gas ? up : dn, 3, false, c.held ? pal::Mix(lit, pal::NEON_CORE, 0.5f) : lit, 2.4f * s, alpha * (k == (gas ? 0 : 1) ? 1.0f : 0.55f), true);
            }
            if (f.ripple < 1.0f)
            {
                const float t = f.ripple, e = 1.0f - (1.0f - t) * (1.0f - t), g = 10 * s * e;
                ImVec2 out[6];
                OffsetOutline(box, 6, g, out);
                NeonPolyline(d, out, 6, true, lit, 2.0f * s, alpha * (1.0f - t) * 0.8f);
            }
        }

        void DrawButton(ImDrawList* d, const Control& c, float alpha)
        {
            const ImVec2 o = Centre(c);
            const float r = Radius(c), s = S();
            const Fx& f = FxOf(c);
            const float g = f.glow;
            // A clear face with a soft inner shadow, a lit ring with ticks, the icon; held: lit through, and a pulse of
            // light round it while the finger stays.
            d->AddCircleFilled(o, r, pal::Alpha(pal::HALO, (0.15f - 0.05f * g) * alpha), 48);
            d->AddCircle(o, r - 4.0f * s, pal::Alpha(pal::HALO, 0.30f * alpha), 48, 6.0f * s);
            if (g > 0.01f)
            {
                const float beat = 0.75f + 0.25f * std::sin(float(ImGui::GetTime()) * 9.0f);
                d->AddCircleFilled(o, r, pal::Alpha(pal::NEON, 0.24f * g * alpha), 48);
                for (int k = 1; k <= 3; k++)
                    d->AddCircleFilled(o, r * (1.0f + 0.14f * float(k)), pal::Alpha(pal::NEON, (0.09f / float(k)) * g * beat * alpha), 48);
            }
            NeonCircle(d, o, r, pal::NEON, (2.2f + 1.2f * g) * s, alpha, true);
            d->AddCircle(o, r * 0.84f, pal::Alpha(pal::NEON, (0.28f + 0.3f * g) * alpha), 48, 1.0f * s);
            for (int k = 0; k < 4; k++)
            {
                const float a = IM_PI * 0.25f + float(k) * IM_PI * 0.5f;
                const ImVec2 dir(std::cos(a), std::sin(a));
                d->AddLine(ImVec2(o.x + dir.x * (r + 3 * s), o.y + dir.y * (r + 3 * s)), ImVec2(o.x + dir.x * (r + 8 * s), o.y + dir.y * (r + 8 * s)),
                    pal::Alpha(pal::HALO, 0.5f * alpha), 3.5f * s);
                d->AddLine(ImVec2(o.x + dir.x * (r + 3 * s), o.y + dir.y * (r + 3 * s)), ImVec2(o.x + dir.x * (r + 8 * s), o.y + dir.y * (r + 8 * s)),
                    pal::Alpha(pal::NEON, 0.7f * alpha), 1.5f * s);
            }
            Icon(d, c, o, r, g > 0.5f ? pal::NEON_CORE : pal::NEON, alpha);
            Ripple(d, o, r, f, pal::NEON, alpha);
            // The gear held on: an arc fills round it from the top up to the editor (kGearHoldMs), so a long press
            // shows where it goes; let go before, it is a tap (our menu).
            if (IsGear(c) && c.held && c.tapOnly)
            {
                const float t = std::clamp((float(SDL_GetTicks() - c.downAt) - 200.0f) / float(kGearHoldMs - 200), 0.0f, 1.0f);
                if (t > 0.0f)
                    NeonArc(d, o, r + 11.0f * s, -IM_PI * 0.5f, -IM_PI * 0.5f + t * 2.0f * IM_PI, pal::NEON, 3.0f * s, alpha, true);
            }
        }

        void DrawControl(ImDrawList* d, const Control& c, float alpha)
        {
            switch (c.kind)
            {
            case Kind::Steer:
                if (P().steer == Steer::Wheel)
                    DrawWheel(d, c, alpha);
                else if (P().steer == Steer::Buttons)
                    DrawArrows(d, c, alpha);
                else if (P().steer == Steer::Slider)
                    DrawSlider(d, c, alpha, c.held);
                else
                {
                    // Tilt: a gauge of the angle where the wheel would be.
                    const ImVec2 o(c.x * W(), c.y * H());
                    const float r = Radius(c) * 0.62f, s = S();
                    NeonArc(d, o, r, -IM_PI * 0.5f - 1.2f, -IM_PI * 0.5f + 1.2f, pal::NEON, 2.0f * s, alpha * 0.6f, true);
                    for (int k = -3; k <= 3; k++)
                    {
                        const float a = -IM_PI * 0.5f + float(k) * 0.4f;
                        d->AddLine(ImVec2(o.x + std::cos(a) * (r - 8 * s), o.y + std::sin(a) * (r - 8 * s)), ImVec2(o.x + std::cos(a) * r, o.y + std::sin(a) * r),
                            pal::Alpha(pal::NEON, (k == 0 ? 0.9f : 0.45f) * alpha), 1.5f * s);
                    }
                    const float a = -IM_PI * 0.5f + s_steerOut * 1.2f;
                    NeonLine(d, o, ImVec2(o.x + std::cos(a) * r * 0.95f, o.y + std::sin(a) * r * 0.95f), std::fabs(s_steerOut) > 0.85f ? pal::WARM : pal::NEON,
                        3.0f * s, alpha, true);
                    NeonCircle(d, o, 5 * s, pal::NEON, 2.0f * s, alpha, true);
                    Caption(d, ImVec2(o.x, o.y + 12 * s), L("INCLINAR", "TILT"), pal::TEXT_DIM, alpha);
                }
                break;
            case Kind::Gas:
            case Kind::Brake: DrawPedal(d, c, alpha); break;
            case Kind::Counter: break;  // (the counter draws itself: theme::DrawPerfHud; the editor frames it)
            default: DrawButton(d, c, alpha); break;
            }
        }

        // A dashed rectangle (the editor's idle and hidden marks).
        void Dashed(ImDrawList* d, ImVec2 a, ImVec2 b, ImU32 col, float thick)
        {
            const float s = S(), on = 7 * s, period = 12 * s;
            for (float x = a.x; x < b.x; x += period)
            {
                d->AddLine(ImVec2(x, a.y), ImVec2(std::min(x + on, b.x), a.y), col, thick);
                d->AddLine(ImVec2(x, b.y), ImVec2(std::min(x + on, b.x), b.y), col, thick);
            }
            for (float y = a.y; y < b.y; y += period)
            {
                d->AddLine(ImVec2(a.x, y), ImVec2(a.x, std::min(y + on, b.y)), col, thick);
                d->AddLine(ImVec2(b.x, y), ImVec2(b.x, std::min(y + on, b.y)), col, thick);
            }
        }

        // What the gestures did (a ring for a tap, chevrons for a step, a double chevron for a tab), the camera's
        // drag, and in the menus a hint along the bottom for a few seconds after they come up.
        void DrawGestures(ImDrawList* d)  // s_mutex held
        {
            const float s = S();
            const uint64_t now = NowMs();
            std::erase_if(s_marks, [&](const Mark& m) { return now - m.at > 420; });
            for (const Mark& m : s_marks)
            {
                const float t = float(now - m.at) / 420.0f, a = (1.0f - t) * P().opacity;
                const ImVec2 o(m.x, m.y);
                if (m.dir < 0)
                {
                    NeonCircle(d, o, (14.0f + 34.0f * t) * s, pal::NEON, 2.4f * s, a, true);
                    d->AddCircleFilled(o, 9.0f * s * (1.0f - t), pal::Alpha(pal::NEON_CORE, 0.6f * a), 24);
                    continue;
                }
                // Chevrons pointing the step's way (two for a tab).
                static const float kDx[6] = { 0, 0, -1, 1, -1, 1 }, kDy[6] = { -1, 1, 0, 0, 0, 0 };
                const float dx = kDx[m.dir], dy = kDy[m.dir], h = 16.0f * s, push = 26.0f * s * t;
                const int n = m.dir >= 4 ? 2 : 1;
                for (int k = 0; k < n; k++)
                {
                    const ImVec2 c(o.x + dx * (push + float(k) * 14.0f * s), o.y + dy * (push + float(k) * 14.0f * s));
                    const ImVec2 p[3] = { ImVec2(c.x - dx * h * 0.6f - dy * h, c.y - dy * h * 0.6f - dx * h), ImVec2(c.x, c.y),
                        ImVec2(c.x - dx * h * 0.6f + dy * h, c.y - dy * h * 0.6f + dx * h) };
                    NeonPolyline(d, p, 3, false, pal::NEON, 3.0f * s, a, true);
                }
            }
            // (The camera's drag draws nothing: the owner's call, 2026-11-25.)
            const int layer = ActiveLayer();
            if (layer != s_lastLayer)
            {
                // The hint the first few times the menus come up in a session (the movies, the first pauses), not
                // at every pause.
                static int hints = 0;
                s_lastLayer = layer;
                s_layerSince = layer == kMenu && hints++ < 3 ? now : 0;
                s_moreOpen = false;
            }
            if (s_hintAgain)
            {
                s_hintAgain = false;
                s_layerSince = now + 1500;  // after the screen the tap leads to has come up
            }
            if (layer == kMenu && !PadStyle() && now >= s_layerSince && now - s_layerSince < 6000)
            {
                const float age = float(now - s_layerSince) / 1000.0f;
                const float a = std::clamp(std::min(age * 3.0f, (6.0f - age) * 1.5f), 0.0f, 1.0f);
                const char* t = L("TOCÁ: ELEGIR   ·   DESLIZÁ: MOVER   ·   DOS DEDOS: PESTAÑA", "TAP: CHOOSE   ·   SLIDE: MOVE   ·   TWO FINGERS: TAB");
                const ImVec2 te = HudExtent(15, t, 0.14f);
                const ImVec2 p(std::round((W() - te.x) * 0.5f), std::round(H() - te.y - 16.0f * s));
                const ImVec2 a0(p.x - 18.0f * s, p.y - 8.0f * s), a1(p.x + te.x + 18.0f * s, p.y + te.y + 8.0f * s);
                d->AddRectFilled(a0, a1, pal::Alpha(pal::VOID_, 0.72f * a));
                NeonLine(d, ImVec2(a0.x, a0.y), ImVec2(a1.x, a0.y), pal::NEON, 1.6f * s, a, true);
                Hud(d, p, 15, pal::Alpha(pal::TEXT, a), t, 0.0f, 0.14f);
            }
        }

        // The long press's ring round the finger, and the line once they hide (the first time ever, where to turn it off).
        void DrawHideCues(ImDrawList* d)
        {
            const float s = S();
            const uint64_t now = NowMs();
            if (s_lp.finger && !s_lp.done && now - s_lp.t0 > kHideRingMs)
            {
                const float p = std::clamp(float(now - s_lp.t0 - kHideRingMs) / float(kHideHoldMs - kHideRingMs), 0.0f, 1.0f);
                const float r = 0.065f * H();
                NeonCircle(d, ImVec2(s_lp.x0, s_lp.y0), r, pal::NEON, 1.0f * s, 0.25f, true);
                NeonArc(d, ImVec2(s_lp.x0, s_lp.y0), r, -IM_PI * 0.5f, -IM_PI * 0.5f + p * 2.0f * IM_PI, pal::NEON, 3.0f * s, 0.6f + 0.4f * p, true);
            }
            if (!s_userHidden || now >= s_hideNoteUntil)
                return;
            const float left = float(s_hideNoteUntil - now) / 1000.0f, a = std::clamp(left / 0.5f, 0.0f, 1.0f);
            const char* one = L("CONTROLES OCULTOS: MANTENÉ APRETADO UN LUGAR VACÍO PARA MOSTRARLOS", "CONTROLS HIDDEN: HOLD AN EMPTY SPOT TO SHOW THEM AGAIN");
            const char* two = s_hideNoteFirst ? L("SE APAGA EN AJUSTES > TÁCTIL", "TURN IT OFF IN SETTINGS > TOUCH") : nullptr;
            const ImVec2 e1 = HudExtent(15, one, 0.12f), e2 = two ? HudExtent(13, two, 0.12f) : ImVec2(0, 0);
            const float w = std::max(e1.x, e2.x), h = e1.y + (two ? e2.y + 6 * s : 0.0f);
            const ImVec2 a0(std::round((W() - w) * 0.5f) - 18 * s, 0.05f * H()), a1(a0.x + w + 36 * s, a0.y + h + 16 * s);
            d->AddRectFilled(a0, a1, pal::Alpha(pal::VOID_, 0.78f * a));
            NeonLine(d, ImVec2(a0.x, a1.y), ImVec2(a1.x, a1.y), pal::NEON, 1.6f * s, a, true);
            Hud(d, ImVec2(std::round((W() - e1.x) * 0.5f), a0.y + 8 * s), 15, pal::Alpha(pal::TEXT, a), one, 0.0f, 0.12f);
            if (two)
                Hud(d, ImVec2(std::round((W() - e2.x) * 0.5f), a0.y + 14 * s + e1.y), 13, pal::Alpha(pal::NEON, a), two, 0.0f, 0.12f);
        }

        // The editor's Picture panel: the player's pictures, a page of them; one tapped goes on the button picked (or,
        // with Delete on, is deleted); ADD copies one in.
        void DrawPicPanel()
        {
            const ImGuiIO& io = ImGui::GetIO();
            const float s = S();
            Control* sel = s_selected >= 0 && s_selected < int(s_controls.size()) ? &s_controls[s_selected] : nullptr;
            if (!sel || sel->kind != Kind::Button)
            {
                s_picOpen = false;
                return;
            }
            if (const std::string added = pics::PollAdded(); !added.empty())
            {
                s_images[sel->id] = added;  // (the picture just added goes on the button)
                s_picDelete = false;
            }
            const std::vector<std::string> all = pics::List();
            constexpr int kPerPage = 6;
            const int pages = std::max(1, (int(all.size()) + kPerPage - 1) / kPerPage);
            s_picPage = std::clamp(s_picPage, 0, pages - 1);
            ImGui::SetNextWindowPos(ImVec2(0, 0));
            ImGui::SetNextWindowSize(io.DisplaySize);
            ImGui::SetNextWindowFocus();
            ImGui::PushStyleColor(ImGuiCol_WindowBg, IM_COL32(0, 0, 0, 0));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
            ImGui::Begin("##port_pics", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
            ImDrawList* d = ImGui::GetWindowDrawList();
            d->AddRectFilled(ImVec2(0, 0), io.DisplaySize, pal::Alpha(pal::VOID_, 0.80f));
            const float pw = std::min(760 * s, io.DisplaySize.x - 30 * s), ph = std::min(470 * s, io.DisplaySize.y - 20 * s);
            const ImVec2 pa((io.DisplaySize.x - pw) * 0.5f, (io.DisplaySize.y - ph) * 0.5f), pb(pa.x + pw, pa.y + ph);
            Plate(d, pa, pb, 18 * s, true, 0.97f);
            char title[128];
            snprintf(title, sizeof(title), "%s  ·  %s", s_picDelete ? L("BORRAR IMÁGENES", "DELETE PICTURES") : L("IMAGEN DEL BOTÓN", "THE BUTTON'S PICTURE"), Label(*sel));
            Hud(d, ImVec2(pa.x + 24 * s, pa.y + 18 * s), 20, s_picDelete ? pal::WARM : kText, title, 0.5f, 0.1f);
            NeonLine(d, ImVec2(pa.x + 24 * s, pa.y + 54 * s), ImVec2(pa.x + 200 * s, pa.y + 54 * s), s_picDelete ? pal::WARM : pal::NEON, 1.6f * s);
            // The page's pictures: three by two.
            const float gap = 12 * s, top = pa.y + 66 * s, bottomBar = 52 * s + 18 * s;
            const float cell = std::min((pw - 48 * s - 2 * gap) / 3.0f, (pb.y - bottomBar - top - gap - 10 * s) / 2.0f);
            const float gx = pa.x + (pw - (3 * cell + 2 * gap)) * 0.5f;
            const auto mine = s_images.find(sel->id);
            if (all.empty())
            {
                ImGui::SetCursorScreenPos(ImVec2(pa.x + 24 * s, top + 10 * s));
                ImGui::PushTextWrapPos(pb.x - 24 * s);
                ImGui::PushFont(nullptr, TextSize(16));
                ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(kTextDim));
                ImGui::TextUnformatted(L("Todavía no hay imágenes. AGREGAR copia una tuya (PNG, JPG o WebP) para ponerla en los botones. Lo "
                                         "que agregues es tu responsabilidad.",
                    "No pictures yet. ADD copies one of yours (PNG, JPG or WebP) to put on the buttons. What you add is your own "
                    "responsibility."));
                ImGui::PopStyleColor();
                ImGui::PopFont();
                ImGui::PopTextWrapPos();
            }
            for (int k = 0; k < kPerPage; k++)
            {
                const int i = s_picPage * kPerPage + k;
                if (i >= int(all.size()))
                    break;
                const ImVec2 c0(gx + float(k % 3) * (cell + gap), top + float(k / 3) * (cell + gap)), c1(c0.x + cell, c0.y + cell);
                ImGui::SetCursorScreenPos(c0);
                char id[24];
                snprintf(id, sizeof(id), "##pic%d", i);
                const bool on = mine != s_images.end() && mine->second == all[i];
                if (Button(id, ImVec2(cell, cell), on && !s_picDelete))
                {
                    if (s_picDelete)
                    {
                        pics::Remove(all[i]);
                        std::erase_if(s_images, [&](const auto& kv) { return kv.second == all[i]; });
                    }
                    else
                        s_images[sel->id] = all[i];
                }
                ImTextureRef tex;
                ImVec2 size;
                const float m = 10 * s;
                if (pics::Texture(all[i], tex, size) && size.x >= 1 && size.y >= 1)
                {
                    // (whole, centred in its cell)
                    const float f = std::min((cell - 2 * m) / size.x, (cell - 2 * m - 16 * s) / size.y);
                    const ImVec2 mid((c0.x + c1.x) * 0.5f, (c0.y + c1.y) * 0.5f - 8 * s), half(size.x * f * 0.5f, size.y * f * 0.5f);
                    d->AddImage(tex, ImVec2(mid.x - half.x, mid.y - half.y), ImVec2(mid.x + half.x, mid.y + half.y));
                }
                Caption(d, ImVec2((c0.x + c1.x) * 0.5f, c1.y - 20 * s), all[i].c_str(), s_picDelete ? pal::WARM_SOFT : on ? pal::NEON : pal::TEXT_DIM, 1.0f);
                if (s_picDelete)
                    NeonLine(d, ImVec2(c0.x + m, c0.y + m), ImVec2(c1.x - m, c1.y - m), pal::WARM, 2.0f * s, 0.6f, true);
            }
            // ADD, DELETE, the pages, DONE.
            const float bw = (pw - 48 * s - 4 * 10 * s) / 5.0f, bh = 52 * s, by = pb.y - bh - 18 * s;
            float x = pa.x + 24 * s;
            ImGui::SetCursorScreenPos(ImVec2(x, by));
            if (Button(pics::Adding() ? L("ELIGIENDO...##picadd", "PICKING...##picadd") : L("AGREGAR##picadd", "ADD##picadd"), ImVec2(bw, bh), false,
                    s_active && !pics::Adding()))
                pics::RequestAdd();
            x += bw + 10 * s;
            ImGui::SetCursorScreenPos(ImVec2(x, by));
            if (Button(s_picDelete ? L("NO BORRAR##picdel", "STOP DELETING##picdel") : L("BORRAR##picdel", "DELETE##picdel"), ImVec2(bw, bh), s_picDelete, !all.empty()))
                s_picDelete = !s_picDelete;
            x += bw + 10 * s;
            ImGui::SetCursorScreenPos(ImVec2(x, by));
            if (Button(L("<##picprev", "<##picprev"), ImVec2(bw, bh), false, s_picPage > 0))
                s_picPage--;
            x += bw + 10 * s;
            ImGui::SetCursorScreenPos(ImVec2(x, by));
            char next[32];
            snprintf(next, sizeof(next), "%d / %d  >##picnext", s_picPage + 1, pages);
            if (Button(next, ImVec2(bw, bh), false, s_picPage + 1 < pages))
                s_picPage++;
            x += bw + 10 * s;
            ImGui::SetCursorScreenPos(ImVec2(x, by));
            if (Button(L("LISTO##picdone", "DONE##picdone"), ImVec2(bw, bh), true))
                s_picOpen = false;
            ImGui::End();
            ImGui::PopStyleVar();
            ImGui::PopStyleColor();
        }

        bool EditChanged()
        {
            if (P().profile != s_editProfile || s_hudSaved != s_hudEditSaved || s_images != s_editImages)
                return true;
            std::lock_guard lock(s_mutex);
            if (s_controls.size() != s_editSaved.size())
                return true;
            for (size_t i = 0; i < s_controls.size(); i++)
            {
                const Control &a = s_controls[i], &b = s_editSaved[i];
                if (a.x != b.x || a.y != b.y || a.size != b.size || a.alpha != b.alpha || a.visible != b.visible)
                    return true;
            }
            return false;
        }

        // "Save the changes?" over the editor: SAVE / DISCARD / KEEP EDITING.
        void DrawEditAsk()
        {
            const ImGuiIO& io = ImGui::GetIO();
            const float s = S();
            ImGui::SetNextWindowPos(ImVec2(0, 0));
            ImGui::SetNextWindowSize(io.DisplaySize);
            ImGui::SetNextWindowFocus();
            ImGui::PushStyleColor(ImGuiCol_WindowBg, IM_COL32(0, 0, 0, 0));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
            ImGui::Begin("##port_edit_ask", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
            ImDrawList* d = ImGui::GetWindowDrawList();
            d->AddRectFilled(ImVec2(0, 0), io.DisplaySize, pal::Alpha(pal::VOID_, 0.72f));
            const float pw = std::min(620 * s, io.DisplaySize.x - 40 * s), ph = 236 * s;
            const ImVec2 pa((io.DisplaySize.x - pw) * 0.5f, (io.DisplaySize.y - ph) * 0.5f), pb(pa.x + pw, pa.y + ph);
            Plate(d, pa, pb, 18 * s, true, 0.97f);
            Hud(d, ImVec2(pa.x + 28 * s, pa.y + 22 * s), 22, kText, L("¿GUARDAR CAMBIOS?", "SAVE CHANGES?"), 0.6f, 0.1f);
            NeonLine(d, ImVec2(pa.x + 28 * s, pa.y + 62 * s), ImVec2(pa.x + 200 * s, pa.y + 62 * s), pal::NEON, 1.6f * s);
            ImGui::SetCursorScreenPos(ImVec2(pa.x + 28 * s, pa.y + 78 * s));
            ImGui::PushTextWrapPos(pb.x - 28 * s);
            ImGui::PushFont(nullptr, TextSize(16));
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(kText));
            ImGui::TextUnformatted(L("Los controles cambiaron. Guardar deja este diseño; Descartar vuelve al de antes.",
                "The controls changed. Save keeps this layout; Discard goes back to the one before."));
            ImGui::PopStyleColor();
            ImGui::PopFont();
            ImGui::PopTextWrapPos();
            const float bw = (pw - 56 * s - 2 * 12 * s) / 3.0f, bh = 52 * s, by = pb.y - bh - 22 * s;
            ImGui::SetCursorScreenPos(ImVec2(pa.x + 28 * s, by));
            const bool save = Button(L("GUARDAR##esave", "SAVE##esave"), ImVec2(bw, bh), true);
            ImGui::SetCursorScreenPos(ImVec2(pa.x + 28 * s + bw + 12 * s, by));
            const bool discard = Button(L("DESCARTAR##ediscard", "DISCARD##ediscard"), ImVec2(bw, bh), false);
            ImGui::SetCursorScreenPos(ImVec2(pa.x + 28 * s + 2 * (bw + 12 * s), by));
            const bool keep = Button(L("SEGUIR EDITANDO##ekeep", "KEEP EDITING##ekeep"), ImVec2(bw, bh), false);
            ImGui::End();
            ImGui::PopStyleVar();
            ImGui::PopStyleColor();
            if (save)
                EndEdit();
            else if (discard)
                CancelEdit();
            else if (keep)
                s_editAsk = false;
        }

        void DrawEditor()
        {
            ImDrawList* d = ImGui::GetBackgroundDrawList();
            const float s = S(), t = Time();
            StepFx();
            if (s_editLayer == kGameHud)
                DrawHudLayer(d);
            else
            {
            d->AddRectFilled(ImVec2(0, 0), ImVec2(W(), H()), pal::Alpha(pal::VOID_, 0.86f));
            // A grid to line things up: every 4th line brighter, the centre lit.
            for (int i = 0; i <= 32; i++)
            {
                const float x = W() * float(i) / 32.0f;
                d->AddLine(ImVec2(x, 0), ImVec2(x, H()), pal::Alpha(pal::NEON, i == 16 ? 0.22f : i % 4 == 0 ? 0.09f : 0.035f), 1.0f);
            }
            for (int j = 0; j <= 18; j++)
            {
                const float y = H() * float(j) / 18.0f;
                d->AddLine(ImVec2(0, y), ImVec2(W(), y), pal::Alpha(pal::NEON, j == 9 ? 0.22f : j % 3 == 0 ? 0.09f : 0.035f), 1.0f);
            }
            for (size_t i = 0; i < s_controls.size(); i++)
            {
                const Control& c = s_controls[i];
                if (!OnLayer(c))
                    continue;
                DrawControl(d, c, (c.visible ? 1.0f : 0.35f) * std::max(c.alpha, 0.35f));
                ImVec2 a, b;
                Rect(c, a, b);
                a = ImVec2(a.x - 8 * s, a.y - 8 * s);
                b = ImVec2(b.x + 8 * s, b.y + 8 * s);
                const bool sel = int(i) == s_selected;
                char tag[64];
                if (sel)
                {
                    const float len = 14 * s + 4 * s * std::sin(t * 5.0f);
                    Brackets(d, a, b, len, pal::Alpha(pal::HALO, 0.6f), 5.0f * s);
                    Brackets(d, a, b, len, pal::NEON, 2.2f * s);
                    d->AddRectFilled(a, b, pal::Alpha(pal::NEON, 0.06f));
                    if (c.kind == Kind::Counter)
                        snprintf(tag, sizeof(tag), "%s  %.0f%%", Label(c), c.size * 100.0f);
                    else
                        snprintf(tag, sizeof(tag), "%s  %.0f%%  %s %.0f%%", Label(c), c.size * 100.0f, L("OPAC.", "OPAC."), c.alpha * 100.0f);
                }
                else if (!c.visible)
                {
                    Dashed(d, a, b, pal::Alpha(pal::WARM, 0.85f), 1.3f * s);
                    NeonLine(d, a, b, pal::WARM, 2.0f * s, 0.8f, true);
                    snprintf(tag, sizeof(tag), "%s  ·  %s", Label(c), L("OCULTO", "HIDDEN"));
                }
                else
                {
                    Dashed(d, a, b, pal::Alpha(pal::NEON, 0.32f), 1.0f * s);
                    snprintf(tag, sizeof(tag), "%s", Label(c));
                }
                Caption(d, ImVec2((a.x + b.x) * 0.5f, b.y + 4 * s), tag, sel ? pal::NEON : !c.visible ? pal::WARM_SOFT : pal::TEXT_DIM, 1.0f);
            }
            }
            // The toolbar, at the top or the bottom (⇅), hidden while something is dragged: the title on a line of its
            // own (on a 20:9 screen it ran into the first button), the layers (the race's controls, the menus', the
            // game's HUD) with Profiles, Cancel and Save, then the picked control's or part's buttons or, with
            // Profiles, the profiles'.
            if (s_dragFinger || (s_hudFinger && s_hudSel >= 0))
            {
                s_barA = s_barB = ImVec2(-1, -1);
            }
            else
            {
            const float bw = std::min(W() - 24 * s, 860 * s);
            if (s_barAt.x >= 0)
            {
                // (Whole on the screen, also when a row more or less changes its height.)
                s_barAt.x = std::clamp(s_barAt.x, 0.0f, std::max(0.0f, W() - bw));
                s_barAt.y = std::clamp(s_barAt.y, 0.0f, std::max(0.0f, H() - std::max(s_barSize.y, 60 * s)));
                ImGui::SetNextWindowPos(s_barAt, ImGuiCond_Always);
            }
            else
                ImGui::SetNextWindowPos(ImVec2((W() - bw) * 0.5f, s_barBottom ? H() - 10 * s : 10 * s), ImGuiCond_Always,
                    ImVec2(0.0f, s_barBottom ? 1.0f : 0.0f));
            ImGui::SetNextWindowSize(ImVec2(bw, 0));
            ImGui::PushStyleColor(ImGuiCol_WindowBg, IM_COL32(0, 0, 0, 0));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6 * s, 6 * s));
            ImGui::Begin("##touch_editor", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_AlwaysAutoResize |
                ImGuiWindowFlags_NoSavedSettings);
            const ImVec2 wa = ImGui::GetWindowPos();
            Plate(ImGui::GetWindowDrawList(), wa, ImVec2(wa.x + ImGui::GetWindowSize().x, wa.y + ImGui::GetWindowSize().y), 12 * s, true, 0.93f);
            const float inner = bw - 2 * ImGui::GetStyle().WindowPadding.x;
            const ImVec2 bs((inner - 5 * 6 * s) / 6.0f, 40 * s);
            const bool hudLayer = s_editLayer == kGameHud;
            Control* sel = !hudLayer && s_selected >= 0 ? &s_controls[s_selected] : nullptr;
#if SB_GAME_CARBON
            const char* hudName = hudLayer && s_hudSel >= 0 ? hud::Name(s_hudSel, P().lang == Lang::Es) : nullptr;
#else
            const char* hudName = nullptr;
#endif
            char title[160];
            snprintf(title, sizeof(title), "%s  ·  %s", hudLayer ? L("HUD DEL JUEGO", "THE GAME'S HUD") : L("EDITOR", "EDITOR"),
                s_profilesRow ? L("perfiles", "profiles")
                : hudLayer   ? (hudName ? hudName : L("tocá un elemento y arrastralo; con dos dedos, su tamaño", "touch a part and drag it; two fingers size it"))
                : sel        ? Label(*sel)
                             : L("tocá un control y arrastralo; esta línea mueve la barra", "touch a control and drag it; this line moves the bar"));
            {
                // The title line is the toolbar's handle: dragged, the toolbar goes with the finger (ImGui sees the
                // finger as its mouse, also off the toolbar), so whatever it covered can be picked and moved.
                const ImVec2 at = ImGui::GetCursorScreenPos();
                const ImVec2 te = HudExtent(16, title, 0.08f);
                const float th = std::max(te.y + 6 * s, 30 * s);
                ImGui::InvisibleButton("##bargrip", ImVec2(inner, th));
                const bool grabbed = ImGui::IsItemActive();
                if (ImGui::IsItemActivated())
                    s_barGrab = wa;
                if (grabbed && ImGui::IsMouseDragging(ImGuiMouseButton_Left, theme::TouchSlop()))
                {
                    const ImVec2 dd = ImGui::GetMouseDragDelta(ImGuiMouseButton_Left, 0.0f);
                    s_barAt = ImVec2(s_barGrab.x + dd.x, s_barGrab.y + dd.y);
                }
                ImDrawList* dl = ImGui::GetWindowDrawList();
                Hud(dl, ImVec2(at.x + 8 * s, at.y + 2 * s), 16, kText, title, 0.4f, 0.08f);
                // The grip, at the line's end (where the title leaves room for it).
                const float gw = 26 * s, gx = at.x + inner - gw - 8 * s, gy = at.y + th * 0.5f;
                if (at.x + 8 * s + te.x + 12 * s < gx)
                    for (int k = -1; k <= 1; k++)
                        dl->AddLine(ImVec2(gx, gy + k * 5 * s), ImVec2(gx + gw, gy + k * 5 * s),
                            grabbed ? pal::NEON : pal::TEXT_DIM, 2.0f * s);
            }
            ImGui::BeginDisabled(s_editAsk);
            {
                static const char* const kLayerEs[3] = { "CARRERA", "MENÚS", "HUD JUEGO" };
                static const char* const kLayerEn[3] = { "RACE", "MENUS", "GAME HUD" };
                static const int kLayers[3] = { kRace, kMenu, kGameHud };
                for (int i = 0; i < 3; i++)
                {
                    char label[48];
                    snprintf(label, sizeof(label), "%s##layer%d", P().lang == Lang::Es ? kLayerEs[i] : kLayerEn[i], i);
                    if (Button(label, bs, s_editLayer == kLayers[i]) && s_editLayer != kLayers[i])
                    {
                        s_editLayer = kLayers[i];
                        s_selected = -1;
                        s_hudSel = -1;
                        s_profilesRow = false;
                    }
                    ImGui::SameLine();
                }
            }
            if (Button(s_profilesRow ? L("Controles", "Controls") : L("Perfiles", "Profiles"), bs))
                s_profilesRow = !s_profilesRow;
            ImGui::SameLine();
            const bool changed = EditChanged();
            if (Button(L("Cancelar##cancel", "Cancel##cancel"), bs))
            {
                // With changes it asks first, as Back does (save, discard or keep editing); without, it just closes.
                if (changed)
                    s_editAsk = true;
                else
                    CancelEdit();
            }
            ImGui::SameLine();
            if (Button(changed ? L("Guardar##done", "Save##done") : L("Listo##done", "Done##done"), bs, true))
                EndEdit();
            ImGui::EndDisabled();
            ImGui::BeginDisabled(s_editAsk);
            if (s_profilesRow)
            {
                if (s_profileList.empty())
                    RefreshProfiles();
                std::vector<const char*> names;
                for (const std::string& n : s_profileList)
                    names.push_back(n.c_str());
                int idx = s_profileIndex;
                if (Choice(L("Perfil", "Profile"), &idx, names.data(), int(names.size())))
                {
                    SaveProfile(P().profile);
                    s_profileIndex = idx;
                    LoadProfile(s_profileList[idx]);
                }
                if (Button(L("Nuevo", "New"), bs))
                {
                    char name[32];
                    snprintf(name, sizeof(name), "perfil%zu", s_profileList.size() + 1);
                    SaveProfile(P().profile);
                    P().profile = name;
                    SaveProfile(name);
                    RefreshProfiles();
                }
                ImGui::SameLine();
                if (Button(L("Borrar", "Delete"), bs, false, P().profile != "default"))
                {
                    DeleteProfile(P().profile);
                    LoadProfile("default");
                    RefreshProfiles();
                }
                ImGui::SameLine();
                if (Button(L("Restablecer", "Reset"), bs))
                    ResetLayout();
                ImGui::SameLine();
                if (Button(L("Exportar", "Export"), bs))
                    jni::ShareText(L("Controles táctiles (NFS Carbon port)", "Touch controls (NFS Carbon port)"), ExportText());
                ImGui::SameLine();
                if (Button(L("Importar", "Import"), bs))
                    jni::PickFile(jni::Pick::Layout);
            }
            else if (hudLayer)
            {
                const int p = s_hudSel;
                const bool picked = p >= 0 && p < kHudParts;
                HudPlace at = picked ? s_hud[p] : HudPlace{};
                ImGui::BeginDisabled(!picked || !HudSizable(p));
                if (Button(L("Tamaño -##hk-", "Size -##hk-"), bs) && picked)
                {
                    at.k = std::max(0.4f, std::round(at.k * 20.0f - 2.0f) / 20.0f);
                    HudSet(p, at);
                }
                ImGui::SameLine();
                if (Button(L("Tamaño +##hk+", "Size +##hk+"), bs) && picked)
                {
                    at.k = std::min(2.5f, std::round(at.k * 20.0f + 2.0f) / 20.0f);
                    HudSet(p, at);
                }
                ImGui::EndDisabled();
                ImGui::BeginDisabled(!picked);
                ImGui::SameLine();
                if (Button(picked && at.hidden ? L("Mostrar##hh", "Show##hh") : L("Ocultar##hh", "Hide##hh"), bs) && picked)
                {
                    at.hidden = !at.hidden;
                    HudSet(p, at);
                }
                ImGui::SameLine();
                if (Button(L("Restablecer##hr", "Reset##hr"), bs) && picked)
                    HudSet(p, DefaultHud(float(atof(s_hudAspect.c_str())))[p]);
                ImGui::EndDisabled();
                ImGui::SameLine();
                if (Button(L("Todo de fábrica##hra", "All default##hra"), bs))
                {
                    const HudPlaces def = DefaultHud(float(atof(s_hudAspect.c_str())));
                    for (int i = 0; i < kHudParts; i++)
                        HudSet(i, def[i]);
                }
                ImGui::SameLine();
                if (Button(s_barBottom ? L("Barra arriba", "Bar up") : L("Barra abajo", "Bar down"), bs))
                {
                    s_barBottom = !s_barBottom;
                    s_barAt = ImVec2(-1, -1);  // (dragged somewhere: back to the top or the bottom)
                }
            }
            else
            {
                ImGui::BeginDisabled(!sel);
                if (Button(L("Tamaño -", "Size -"), bs) && sel)
                    sel->size = std::max(0.4f, sel->size - 0.1f);
                ImGui::SameLine();
                if (Button(L("Tamaño +", "Size +"), bs) && sel)
                    sel->size = std::min(2.5f, sel->size + 0.1f);
                ImGui::SameLine();
                // (The FPS counter: moved and sized only; it shows or hides with its own option.)
                ImGui::BeginDisabled(sel && sel->kind == Kind::Counter);
                if (Button(L("Opac. -", "Opac. -"), bs) && sel)
                    sel->alpha = std::max(0.1f, sel->alpha - 0.1f);
                ImGui::SameLine();
                if (Button(L("Opac. +", "Opac. +"), bs) && sel)
                    sel->alpha = std::min(1.0f, sel->alpha + 0.1f);
                ImGui::SameLine();
                if (Button(sel && !sel->visible ? L("Mostrar", "Show") : L("Ocultar", "Hide"), bs) && sel)
                    sel->visible = !sel->visible;
                ImGui::EndDisabled();
                ImGui::EndDisabled();
                ImGui::SameLine();
                if (Button(s_barBottom ? L("Barra arriba", "Bar up") : L("Barra abajo", "Bar down"), bs))
                {
                    s_barBottom = !s_barBottom;
                    s_barAt = ImVec2(-1, -1);  // (dragged somewhere: back to the top or the bottom)
                }
            }
            // The picked button's picture (Touch > Button images).
            if (!hudLayer && !s_profilesRow && sel && sel->kind == Kind::Button)
            {
                const auto it = s_images.find(sel->id);
                char label[96];
                snprintf(label, sizeof(label), "%s: %s##pic", L("Imagen", "Picture"), it != s_images.end() ? it->second.c_str() : L("ninguna", "none"));
                if (Button(label, ImVec2(bs.x * 3 + 2 * 6 * s, bs.y)))
                {
                    s_picOpen = true;
                    s_picDelete = false;
                }
                ImGui::SameLine();
                if (Button(L("Sin imagen##picnone", "No picture##picnone"), bs, false, it != s_images.end()) && it != s_images.end())
                    s_images.erase(it);
            }
            ImGui::EndDisabled();
            s_barA = wa;
            s_barB = ImVec2(wa.x + ImGui::GetWindowSize().x, wa.y + ImGui::GetWindowSize().y);
            s_barSize = ImGui::GetWindowSize();
            ImGui::End();
            ImGui::PopStyleVar(2);
            ImGui::PopStyleColor();
            }
            if (s_editAsk)
                DrawEditAsk();
            else if (s_picOpen)
                DrawPicPanel();
            // A layout picked for import.
            std::string picked;
            if (jni::TakePickedText(jni::Pick::Layout, picked))
                ui::Toast(ImportText(picked) ? L("Controles importados", "Layout imported") : L("Ese archivo no es un perfil de controles", "That file isn't a controls layout"));
        }
    }

    void Init()
    {
        LoadProfile(P().profile);
        // The crew button shown by default since 2026-11-25 (the owner's call): in a layout saved before, where it was
        // hidden by default, it is shown once.
        if (!P().crewShownApplied)
        {
            P().crewShownApplied = true;
            bool changed = false;
            {
                std::lock_guard lock(s_mutex);
                for (Control& c : s_controls)
                    if (!std::strcmp(c.id, "crew") && !c.visible)
                    {
                        c.visible = changed = true;
                        if (std::fabs(c.x - 0.565f) < 0.002f && std::fabs(c.y - 0.24f) < 0.002f)
                        {
                            c.x = 0.27f;  // (still where it used to be by default: where it is by default now)
                            c.y = 0.08f;
                            c.size = 0.7f;
                        }
                    }
            }
            std::error_code ec;
            if (changed && std::filesystem::exists(DataDir() / ("touch_" + P().profile + ".txt"), ec))
                SaveProfile(P().profile);
            SavePrefs();
            fprintf(stderr, "[touch] the crew button shown (once)%s\n", changed ? "" : ": it was already");
        }
    }

    bool TiltAvailable()
    {
        if (!s_triedSensor)
        {
            s_triedSensor = true;
            if (SDL_InitSubSystem(SDL_INIT_SENSOR))
            {
                int n = 0;
                SDL_SensorID* ids = SDL_GetSensors(&n);
                for (int i = 0; ids && i < n && !s_accel; i++)
                    if (SDL_GetSensorTypeForID(ids[i]) == SDL_SENSOR_ACCEL)
                        s_accel = SDL_OpenSensor(ids[i]);
                SDL_free(ids);
            }
            fprintf(stderr, "[port] tilt: %s\n", s_accel ? "accelerometer open" : "no accelerometer");
        }
        return s_accel != nullptr;
    }

    float TiltAngle() { return s_tilt; }

    void CalibrateTilt()
    {
        P().tiltCenter = s_tilt;
        fprintf(stderr, "[port] tilt calibrated: centre %.1f degrees\n", s_tilt);
    }

    bool Visible() { return s_editing || Shown() || (GearAlone() && s_gearShown.load(std::memory_order_relaxed)); }

    void SetActive(bool on)
    {
        if (!on)
            ReleaseAll();
        s_active = on;
    }
    bool Editing() { return s_editing; }

    void BeginEdit()
    {
        s_userHidden = false;  // (the editor shows them all, and they stay shown after it)
        s_picOpen = false;
        s_editImages = s_images;
        ReleaseAll();
        {
            std::lock_guard lock(s_mutex);
            s_editSaved = s_controls;
        }
        s_editProfile = P().profile;
        s_editAsk = false;
        s_editing = true;
        s_selected = -1;
        s_profileList.clear();
        s_hudEditSaved = s_hudSaved;
        s_hudSel = -1;
        s_hudFinger = s_hudPinch = 0;
        // Racing (or driving in the city) the editor opens on the game's HUD when it was used last.
        if (s_editLayer == kGameHud && !Racing())
            s_editLayer = kRace;
    }

    void BeginEditHud()
    {
        BeginEdit();
        s_editLayer = kGameHud;  // (out of a race and the city it says where the HUD can be moved)
    }

    void CounterPlace(ImVec2& corner, float& scale)
    {
        std::lock_guard lock(s_mutex);
        for (const Control& c : s_controls)
            if (c.kind == Kind::Counter)
            {
                const ImVec2 o = Centre(c), sz = CounterSize(c);
                corner = ImVec2(o.x - sz.x * 0.5f, o.y - sz.y * 0.5f);
                scale = c.size;
                return;
            }
        const ImVec2 wp = ImGui::GetMainViewport()->WorkPos;
        corner = ImVec2(wp.x + 14.0f * S(), wp.y + 10.0f * S());
        scale = 1.0f;
    }

    void EndEdit()
    {
        SaveProfile(P().profile);
        SavePrefs();
        if (s_hudSaved != s_hudEditSaved)
            fprintf(stderr, "[touch] the game's HUD saved for %s in profile %s\n", s_hudAspect.c_str(), P().profile.c_str());
        s_hudSel = -1;
        s_hudFinger = s_hudPinch = 0;
        s_editing = false;
        s_editAsk = false;
        s_selected = -1;
        s_dragFinger = 0;
    }

    void CancelEdit()
    {
        const bool otherProfile = P().profile != s_editProfile;
        {
            std::lock_guard lock(s_mutex);
            s_controls = s_editSaved;
        }
        P().profile = s_editProfile;
        s_hudSaved = s_hudEditSaved;
        s_images = s_editImages;
        s_picOpen = false;
        ApplyHud();  // (the game draws its HUD where it was again)
        s_hudSel = -1;
        s_hudFinger = s_hudPinch = 0;
        if (otherProfile)
        {
            SaveProfile(s_editProfile);  // (switching profiles wrote this one as it was edited: as it was again)
            SavePrefs();
        }
        s_editing = false;
        s_editAsk = false;
        s_selected = -1;
        s_dragFinger = 0;
        ReleaseAll();
    }

    void EditorBack()
    {
        if (s_picOpen)
        {
            s_picOpen = false;  // (the Picture panel closes first)
            return;
        }
        if (s_editAsk)
            s_editAsk = false;
        else if (EditChanged())
            s_editAsk = true;
        else
            CancelEdit();
    }

    void ReleaseAll()
    {
        std::lock_guard lock(s_mutex);
        for (Control& c : s_controls)
        {
            c.held = false;
            c.finger = 0;
            c.value = 0;
        }
        s_leftFinger = s_rightFinger = 0;
        s_steerHeld = false;
        s_steerTarget = 0;
        s_g = {};
        s_lp = {};
        s_down.clear();  // (lifts under our menu aren't seen)
        s_pulses.clear();
        s_pulseBits = 0;
        s_pulseGas = s_pulseBrake = 0;
        s_camOut = 0;
        s_gasLever = 0;
        Recompute();
    }

    namespace
    {
        // The fingers on the controls and the free part of the screen (ProcessEvent, outside the editor).
        bool FingerEvent(const SDL_Event& e)
        {
            // Touch controls off: the gear alone takes a finger (GearAlone).
            const bool gearOnly = !P().touch;
            const float px = e.tfinger.x * W(), py = e.tfinger.y * H();
            const SDL_FingerID f = e.tfinger.fingerID;
            std::lock_guard lock(s_mutex);
            if (e.type == SDL_EVENT_FINGER_DOWN)
            {
                s_lastTouch = SDL_GetTicks() + 2;
                DropStale(f);
                // Buttons first (they sit on top), then pedals, then steering. A menu button still waiting for another
                // finger's lift goes to this one (left to the gestures, a tap on it was A).
                for (int pass = 0; pass < 3; pass++)
                    for (Control& c : s_controls)
                    {
                        const bool wanted = pass == 0 ? c.kind == Kind::Button : pass == 1 ? (c.kind == Kind::Gas || c.kind == Kind::Brake) : c.kind == Kind::Steer;
                        if (!wanted || !c.visible || !OnLayer(c) || (c.held && !c.tapOnly) || !Hit(c, px, py, 0.15f) || (gearOnly && !IsGear(c)))
                            continue;
                        if (c.kind == Kind::Steer && P().steer == Steer::Tilt)
                            continue;
                        Press(c, f, px, py);
                        if (c.kind == Kind::Steer)
                            SteerFrom(c, px, f);
                        Recompute();
                        return true;
                    }
                // The free part of the screen: gestures (menus in racing style: tap, slide, two fingers; racing:
                // the camera).
                if (!gearOnly && GesturesHere())
                {
                    GestureDown(f, px, py);
                    Recompute();
                    return true;
                }
                return false;
            }
            if (f == s_g.finger || f == s_g.second)
            {
                if (e.type == SDL_EVENT_FINGER_MOTION)
                    GestureMove(f, px, py);
                else
                    GestureUp(f, px, py);
                Recompute();
                return true;
            }
            // The controls a finger holds: the one it landed on and the one it slid onto (SlideOn).
            Control* first = nullptr;
            Control* slid = nullptr;
            for (Control& c : s_controls)
                if (c.held && c.finger == f)
                    (c.slid ? slid : first) = &c;
            if (!first && !slid)
                return false;
            if (e.type == SDL_EVENT_FINGER_MOTION)
            {
                if (first)
                    MoveOn(*first, f, px, py);
                if (slid)
                    MoveOn(*slid, f, px, py);
                if (first)
                    SlideOn(*first, slid, f, px, py);
            }
            else
            {
                if (e.type == SDL_EVENT_FINGER_CANCELED && first)
                    first->tapOnly = false;  // (the system took the touch)
                if (slid)
                    LetGo(*slid, f);
                if (first)
                    LetGo(*first, f);
            }
            Recompute();
            return true;
        }
    }

    bool ProcessEvent(const SDL_Event& e)
    {
        switch (e.type)
        {
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
            if (s_lastPad <= s_lastTouch && P().hideWithPad)
                fprintf(stderr, "[touch] hidden: a controller's button %d\n", int(e.gbutton.button));
            s_lastPad = SDL_GetTicks() + 1;
            return false;
        case SDL_EVENT_GAMEPAD_AXIS_MOTION:
        {
            // A stick or trigger counts once it has stayed past the threshold 150 ms (readings keep coming while it is
            // held): a lone reading out there (the Anbernic's own stick, -21453 once in a race with nobody on it, hid
            // the controls for the rest of the prologue) doesn't.
            const int axis = std::clamp(int(e.gaxis.axis), 0, 7);
            const uint64_t now = SDL_GetTicks();
            if (std::abs(int(e.gaxis.value)) <= 16000)
                s_axisSince[axis] = 0;
            else if (!s_axisSince[axis])
                s_axisSince[axis] = now;
            else if (now - s_axisSince[axis] >= 150 && s_lastPad <= s_lastTouch)
            {
                if (P().hideWithPad)
                    fprintf(stderr, "[touch] hidden: a controller's axis %d at %d for %llu ms\n", axis, int(e.gaxis.value),
                        (unsigned long long)(now - s_axisSince[axis]));
                s_lastPad = now + 1;
            }
            return false;
        }
        case SDL_EVENT_FINGER_DOWN:
        case SDL_EVENT_FINGER_MOTION:
        case SDL_EVENT_FINGER_UP:
        case SDL_EVENT_FINGER_CANCELED:
            break;
        default:
            return false;
        }
        if (!s_editing)
            LongPressEvent(e);
        if (s_editing)
            return EditorEvent(e);
        if (!s_active)
            return false;
        const bool taken = FingerEvent(e);
        // A clean tap on the gear: our menu, as Back opens it (port.cpp), the fingers' lock let go (opening it lets
        // every control go: MenuOpened, ReleaseAll).
        if (std::exchange(s_gearTap, false))
        {
            if (ui::HasModal() || ui::SettingsOpen())
                fprintf(stderr, "[touch] gear: our menu can't open now (%s)\n", ui::HasModal() ? "a window of the runtime's is up" : "it is open");
            else
            {
                fprintf(stderr, "[touch] gear: opens our menu\n");
                if (P().haptics)
                    jni::Vibrate(12);
                ui::OpenSettings();
            }
        }
        return taken;
    }

    void Update(double dt)
    {
        StepLongPress();
        // The game's HUD for this screen's shape: the first frame, a profile loaded, the screen resized (here, not in
        // Draw: with the touch controls off or hidden by a controller nothing is drawn, and the HUD still goes so).
        if (ImGui::GetCurrentContext() && AspectKey() != s_hudAspect)
            ApplyHud();
        // Development: <data>/memdump_now holding a tag saves the game's data
        // (0x82A00000-0x830D0000) as memdump_<tag>.bin (finding its flags).
        static double sinceCheck = 0;
        if ((sinceCheck += dt) > 1.0)
        {
            sinceCheck = 0;
            const std::string trigger = (DataDir() / "memdump_now").string();
            if (FILE* t = fopen(trigger.c_str(), "r"))
            {
                char tag[32] = {};
                if (fscanf(t, "%31s", tag) != 1)
                    strcpy(tag, "x");
                fclose(t);
                std::remove(trigger.c_str());
                if (g_memory.base)
                    if (FILE* o = fopen((DataDir() / (std::string("memdump_") + tag + ".bin")).string().c_str(), "wb"))
                    {
                        fwrite(g_memory.base + 0x82A00000u, 1, 0x830D0000u - 0x82A00000u, o);
                        fclose(o);
                        fprintf(stderr, "[port] memdump %s (racing %d)\n", tag, int(Racing()));
                    }
            }
        }
        // Tilt from the accelerometer: gravity's angle in the screen's plane.
        if (P().touch && P().steer == Steer::Tilt && TiltAvailable())
        {
            float g[3] = {};
            if (SDL_GetSensorData(s_accel, g, 3))
            {
                const SDL_DisplayID disp = SDL_GetPrimaryDisplay();
                const SDL_DisplayOrientation cur = SDL_GetCurrentDisplayOrientation(disp), nat = SDL_GetNaturalDisplayOrientation(disp);
                // Device axes to the screen's: a portrait-natural phone shown in
                // landscape is turned a quarter (which way: the orientation).
                float sx = g[0], sy = g[1];
                const bool turned = (nat == SDL_ORIENTATION_PORTRAIT || nat == SDL_ORIENTATION_PORTRAIT_FLIPPED) &&
                    (cur == SDL_ORIENTATION_LANDSCAPE || cur == SDL_ORIENTATION_LANDSCAPE_FLIPPED);
                if (turned)
                {
                    const float flip = cur == SDL_ORIENTATION_LANDSCAPE ? 1.0f : -1.0f;
                    sx = flip * g[1];
                    sy = -flip * g[0];
                }
                s_tilt = std::atan2(sx, std::fabs(sy) + 1e-3f) * 57.29578f;
            }
            float a = s_tilt - P().tiltCenter;
            const float dz = P().tiltDeadzone;
            a = std::fabs(a) <= dz ? 0.0f : a - (a > 0 ? dz : -dz);
            s_steerTarget = std::clamp(a / std::max(P().tiltRange - dz, 1.0f), -1.0f, 1.0f);
        }
        std::unique_lock lock(s_mutex);
        if (P().steer == Steer::Buttons)
        {
            const float dir = (s_rightFinger ? 1.0f : 0.0f) - (s_leftFinger ? 1.0f : 0.0f);
            const float speed = float(dt) * P().steerSpeed * (dir == 0.0f ? 2.0f : 1.0f);
            const float goal = dir;
            s_steerTarget = s_steerTarget < goal ? std::min(goal, s_steerTarget + speed) : std::max(goal, s_steerTarget - speed);
        }
        // Smoothing (P().steerSmooth: 0 raw .. 1 heavy).
        const float k = 4.0f + 36.0f * (1.0f - std::clamp(P().steerSmooth, 0.0f, 1.0f));
        s_steerOut += (s_steerTarget - s_steerOut) * (1.0f - std::exp(-float(dt) * k));
        if (std::fabs(s_steerOut) < 0.002f && s_steerTarget == 0.0f)
            s_steerOut = 0.0f;
        // The camera follows the finger (or a controller's right stick) quickly and comes back when it lets go.
        const bool racing = ActiveLayer() == kRace;
        const float padX = racing ? s_padCamX.load(std::memory_order_relaxed) : 0.0f;
        const float padY = racing ? s_padCamY.load(std::memory_order_relaxed) : 0.0f;
        const bool padHeld = padX != 0.0f || padY != 0.0f;
        const float camGoal = s_g.camera ? s_g.camX : padX, camGoalY = s_g.camera ? s_g.camY : padY;
        const float ease = 1.0f - std::exp(-float(dt) * (s_g.camera || padHeld ? 25.0f : 10.0f));
        s_camOut += (camGoal - s_camOut) * ease;
        s_camOutY += (camGoalY - s_camOutY) * ease;
        if (std::fabs(s_camOut) < 0.002f && camGoal == 0.0f)
            s_camOut = 0.0f;
        if (std::fabs(s_camOutY) < 0.002f && camGoalY == 0.0f)
            s_camOutY = 0.0f;
        // Full drag: nearly round to the car's front; down, the camera rises over the car (to ~40 degrees), up it
        // comes down a little (not into the road): the finger moves the look, as a stick does.
        // (The owner's call, 2026-11-25: the other way from before by default; Touch > Invert the camera: as before,
        // both ways.)
        const float sign = P().cameraInvert ? -1.0f : 1.0f;
        const float y = sign * s_camOutY;
        s_camYaw.store(racing ? sign * s_camOut * 2.8f : 0.0f, std::memory_order_relaxed);
        s_camPitch.store(racing ? (y > 0.0f ? y * kCameraRise : y * kCameraLower) : 0.0f, std::memory_order_relaxed);
        StepPulses();
        Recompute();
        // The game's speedbreaker switching (a tap, a controller's X, the meter running out, the race ending): logged.
        if (const bool on = GameSpeedbreaker(); on != s_speedWas)
        {
            s_speedWas = on;
            fprintf(stderr, "[touch] speedbreaker: the game's %s\n", on ? "on" : "off");
        }
        // The gear: in the layout or hidden in it (Visible: the frames it needs alone); held on, the controls' editor
        // (as our Monster Hunter ports' settings button), on the layer where it was held (the menus', or the race's or
        // the game's HUD as it was last).
        bool edit = false;
        for (Control& c : s_controls)
            if (IsGear(c))
            {
                s_gearShown.store(c.visible, std::memory_order_relaxed);
                if (c.held && c.tapOnly && NowMs() - c.downAt >= kGearHoldMs)
                {
                    c.held = c.tapOnly = false;
                    c.finger = 0;
                    edit = !ui::HasModal() && !ui::SettingsOpen();
                    fprintf(stderr, "[touch] gear: held %llu ms (%s): %s\n", (unsigned long long)(NowMs() - c.downAt),
                        ActiveLayer() == kRace ? "racing" : "the menus", edit ? "the controls' editor" : "nothing now");
                }
            }
        lock.unlock();
        if (edit)
        {
            if (P().haptics)
                jni::Vibrate(20);
            if (ActiveLayer() == kMenu)
                s_editLayer = kMenu;
            else if (s_editLayer == kMenu)
                s_editLayer = kRace;
            BeginEdit();
        }
    }

    void Draw()
    {
        pics::Sweep();  // (the pictures' textures not drawn for a while given back)
        if (s_editing)
        {
            SetNeonBoost(1.0f);
            DrawEditor();
            SetNeonBoost(0.0f);
            return;
        }
        ImDrawList* d = ImGui::GetBackgroundDrawList();
        if (!Shown())
        {
            // Hidden (a controller in use, Touch controls off): the gear alone, a little fainter (GearAlone).
            if (!GearAlone())
                return;
            std::lock_guard lock(s_mutex);
            StepFx();
            SetNeonBoost(1.0f);
            for (const Control& c : s_controls)
                if (IsGear(c) && c.visible)
                    DrawControl(d, c, P().opacity * c.alpha * 0.75f);
            SetNeonBoost(0.0f);
            return;
        }
        std::lock_guard lock(s_mutex);
        // A race started or ended: its controls, and the pause menu's mode off.
        if (const bool racing = Racing(); racing != s_wasRacing)
        {
            s_wasRacing = racing;
            s_pauseMenu = false;
            s_gasLever = 0;
            Recompute();
        }
        StepFx();
        SetNeonBoost(1.0f);
        for (const Control& c : s_controls)
            if (c.visible && OnLayer(c))
                DrawControl(d, c, P().opacity * c.alpha);
        DrawGestures(d);
        DrawHideCues(d);
        SetNeonBoost(0.0f);
    }

    float CameraYaw() { return s_camYaw.load(std::memory_order_relaxed); }
    float CameraPitch() { return s_camPitch.load(std::memory_order_relaxed); }
    void PadCamera(float rx, float ry)
    {
        // As a look stick: right the view turns right, up it looks up (the camera comes down), the drag's way (a
        // finger going right turns the view right; going down, the camera rises to look down on the car).
        // XInput's up is positive.
        s_padCamX.store(std::clamp(rx, -1.0f, 1.0f), std::memory_order_relaxed);
        s_padCamY.store(std::clamp(-ry, -1.0f, 1.0f), std::memory_order_relaxed);
    }

    bool HudPreviewRuns()
    {
        if (!s_editing || s_editLayer != kGameHud || !s_hudChangedMs)
            return false;
        const uint64_t now = SDL_GetTicks();
        if (now - s_hudChangedMs > 350)
            return false;  // (nothing moved just now: frozen)
        return now % 100 < 50;
    }

    // Racing and not paused (the game's own state and pause count): the renderer's 3D resolution applies.
    bool RacingUnpaused() { return Racing() && !GamePaused(); }

    bool RacingScene()
    {
        static const bool pauseFull = [] { const char* v = std::getenv("NFSC_PAUSE_FULL"); return v && v[0] == '1'; }();
        return Racing() && (!pauseFull || !GamePaused());
    }

    void Merge(uint16_t& buttons, float& lx, float&, float&, float& ry, float& lt, float& rt)
    {
        std::lock_guard lock(s_mutex);
        if (!P().touch || s_editing)
            return;
        buttons |= s_buttons & ~uint16_t(kRsUp | kRsDown);
        if (s_buttons & kRsUp)
            ry = 1.0f;
        else if (s_buttons & kRsDown)
            ry = -1.0f;
        if (s_steerHeld || std::fabs(s_steerOut) > 0.001f || (P().steer == Steer::Tilt && s_any))
            lx = s_steerOut;
        lt = std::max(lt, s_brake);
        rt = std::max(rt, s_gas);
        if (Lever() && ActiveLayer() == kRace)
            rt = std::max(rt, s_gasLever);  // (racing only: not in the pause menu)
    }

    // --- Profiles ---------------------------------------------------------
    std::vector<std::string> Profiles()
    {
        std::vector<std::string> out;
        std::error_code ec;
        for (const auto& entry : std::filesystem::directory_iterator(DataDir(), ec))
        {
            const std::string n = entry.path().filename().string();
            if (n.rfind("touch_", 0) == 0 && n.size() > 10 && n.substr(n.size() - 4) == ".txt")
                out.push_back(n.substr(6, n.size() - 10));
        }
        if (std::find(out.begin(), out.end(), "default") == out.end())
            out.insert(out.begin(), "default");
        std::sort(out.begin() + 1, out.end());
        return out;
    }

    std::string ExportText()
    {
        std::ostringstream o;
        o << "# nfsc touch layout v1: id x y size alpha visible\n";
        for (const Control& c : s_controls)
            o << c.id << ' ' << c.x << ' ' << c.y << ' ' << c.size << ' ' << c.alpha << ' ' << (c.visible ? 1 : 0) << '\n';
        // The player's pictures on the buttons (port_pics.h): "image <control> <picture>" (a build from before skips them).
        for (const auto& [id, name] : s_images)
            o << "image " << id << ' ' << name << '\n';
#if SB_GAME_CARBON
        // The game's HUD: a layout a screen shape, each part's offset (the front end's 640x480 units), size, hidden.
        if (!s_hudSaved.empty())
            o << "# the game's HUD: hud shape part dx dy size hidden\n";
        for (const auto& [shape, places] : s_hudSaved)
            for (int p = 0; p < kHudParts; p++)
            {
                char line[128];
                snprintf(line, sizeof(line), "hud %s %s %.1f %.1f %.2f %d\n", shape.c_str(), hud::Key(p), places[p].dx, places[p].dy,
                    places[p].k, places[p].hidden ? 1 : 0);
                o << line;
            }
#endif
        return o.str();
    }

    bool ImportText(const std::string& text)
    {
        if (text.rfind("# nfsc touch layout v1", 0) != 0)
            return false;
        std::istringstream in(text);
        std::string line;
        std::vector<Control> next = Defaults();
        std::map<std::string, std::string> imagesNext;
        std::map<std::string, HudPlaces> hudNext;
        int n = 0;
        while (std::getline(in, line))
        {
            std::istringstream l(line);
            if (line.rfind("image ", 0) == 0)
            {
                std::string tag, id, name;
                if (l >> tag >> id >> name)
                    for (const Control& c : next)
                        if (id == c.id && c.kind == Kind::Button)
                            imagesNext[id] = name;
                continue;
            }
#if SB_GAME_CARBON
            if (line.rfind("hud ", 0) == 0)
            {
                std::string tag, shape, key;
                HudPlace at;
                int hidden = 0;
                if (!(l >> tag >> shape >> key >> at.dx >> at.dy >> at.k >> hidden) || atof(shape.c_str()) < 0.5)
                    continue;
                at.dx = std::clamp(at.dx, -900.0f, 900.0f);
                at.dy = std::clamp(at.dy, -700.0f, 700.0f);
                at.k = std::clamp(at.k, 0.4f, 2.5f);
                at.hidden = hidden != 0;
                auto it = hudNext.find(shape);
                if (it == hudNext.end())
                    it = hudNext.emplace(shape, DefaultHud(float(atof(shape.c_str())))).first;
                for (int p = 0; p < kHudParts; p++)
                    if (key == hud::Key(p))
                        it->second[p] = at;
                continue;
            }
#endif
            std::string id;
            float x, y, size, alpha;
            int vis;
            if (!(l >> id >> x >> y >> size >> alpha >> vis))
                continue;
            for (Control& c : next)
                if (id == c.id)
                {
                    c.x = std::clamp(x, 0.0f, 1.0f);
                    c.y = std::clamp(y, 0.0f, 1.0f);
                    c.size = std::clamp(size, 0.3f, 3.0f);
                    c.alpha = std::clamp(alpha, 0.05f, 1.0f);
                    c.visible = vis != 0;
                    n++;
                }
        }
        if (n == 0)
            return false;
        {
            std::lock_guard lock(s_mutex);
            s_controls = std::move(next);
        }
        s_hudSaved = std::move(hudNext);
        s_images = std::move(imagesNext);
        s_hudAspect.clear();  // (Draw takes this shape's from it)
        return true;
    }

    bool LoadProfile(const std::string& name)
    {
        std::ifstream in(DataDir() / ("touch_" + name + ".txt"));
        P().profile = name;
        if (!in)
        {
            {
                std::lock_guard lock(s_mutex);
                s_controls = Defaults();
            }
            s_hudSaved.clear();
            s_images.clear();
            s_hudAspect.clear();
            return false;
        }
        std::stringstream ss;
        ss << in.rdbuf();
        const bool ok = ImportText(ss.str());
        fprintf(stderr, "[port] touch profile %s: %s\n", name.c_str(), ok ? "loaded" : "unreadable (defaults)");
        return ok;
    }

    bool SaveProfile(const std::string& name)
    {
        std::error_code ec;
        std::filesystem::create_directories(DataDir(), ec);
        std::ofstream out(DataDir() / ("touch_" + name + ".txt"), std::ios::trunc);
        out << ExportText();
        return bool(out);
    }

    bool DeleteProfile(const std::string& name)
    {
        std::error_code ec;
        return name != "default" && std::filesystem::remove(DataDir() / ("touch_" + name + ".txt"), ec);
    }

    void ResetLayout()
    {
        std::lock_guard lock(s_mutex);
        s_controls = Defaults();
        s_images.clear();
    }
}
#endif
