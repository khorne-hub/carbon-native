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
        // Low-end mode: 0 Auto (on with a Mali GPU), 1 on, 2 off, 3 Toaster, 4 Brick (LowEndActive: at the next start).
        // Toaster and Brick also set the frame rate, the 3D resolution and the effects when chosen (the menu's
        // LowEndLevel); Brick's smaller textures follow the level at once (BrickTextures).
        int lowEnd = 0;
        bool lowEndApplied = false; // its one-time choices (the game's motion blur off) made
        bool lowEndLinearApplied = false; // its later one-time choice (bilinear scaling to the screen) made
        // The 3D resolution while racing: the scene up to the colour grade drawn at this % of the internal resolution
        // (the grade, the HUD and the menus stay at 100 %, sharp). 0: Auto (low-end mode: the GPU's, SceneScaleAuto).
        int sceneScale = 0;
        // In-between pictures at Target FPS 90/120: 0 Auto (FrameGenWanted), 1 generated from the game's two around
        // them (video/frame_gen.h: a few compute passes), 2 redrawn by the game (Smooth Motion: nearly a frame each).
        int frameGen = 0;
        // Frame generation at 30 (the MH ports' "Frame generation"): with the game at 30 on a 60 Hz screen, a picture
        // made between each two of the game's (video/frame_gen.h), 60 shown. Off by default.
        bool frameGen30 = false;
        // Steady frame rate (the MH ports' "Steady frame rate"): when the phone can't hold the target, an even half
        // instead of swinging between the two. 60: the game at 60 or an even 30 (Frame Rate Auto's rule, video/
        // frame_rate_policy.h); 90/120 with generated in-between pictures: the game at 60, or at an even 30 with three
        // made pictures between each two (120 shown); 90/120 redrawn: an even 60 while two pictures a step don't fit
        // (game/carbon/hfr.cpp, from the next start). Off by default.
        bool steady = false;
        // Touch controls.
        bool touch = true;
        Steer steer = Steer::Buttons;  // arrows, as mobile racing games
        float tiltRange = 30.0f;    // degrees of tilt for full lock
        float tiltDeadzone = 2.0f;  // degrees
        float tiltCenter = 0.0f;    // the calibrated rest angle (degrees)
        float steerSmooth = 0.35f;  // 0: raw, 1: very smooth
        float steerSpeed = 3.0f;    // Buttons mode: full lock in 1/n s
        float opacity = 0.75f;
        bool haptics = true;
        // The game's rumble on the phone's vibrator too, with or without a controller (port_haptics.h): its strength,
        // %; 0 off.
        int phoneRumble = 75;
        // A long press on an empty part of the screen hides every touch control; another shows them again (as our
        // MH ports' LongPressHide); and the first time ever a line says how (hideHintSeen).
        bool longPressHide = true;
        bool hideHintSeen = false;
        bool hideWithPad = true;    // hide the touch controls while a controller is used
        // The gas as a lever (Touch > Gas as a lever): it stays where the finger left it. Off (the default): the gas
        // and the brake are buttons, pressed full, let go nothing. The brake is a button either way.
        bool analogPedals = false;
        bool pedalButtonsApplied = false;  // installs from before (pedals by depth) moved to buttons once
        bool padStyle = false;      // controller-style controls: a D-pad and A/B/X/Y in the menus (else gestures)
        bool dragCamera = true;     // racing: a drag on the free part of the screen turns the camera
        float cameraSpeed = 1.0f;   // how far a drag turns it
        bool cameraInvert = false;  // the drag turns the camera the other way (the old way, before the owner's call of 2026-11-25)
        bool crewShownApplied = false;  // the crew button shown once in a layout saved before it was by default
        std::string profile = "default";
        // Controller mapping: for each target button (SDL_GamepadButton), the
        // physical one that presses it.
        std::array<int8_t, kPadButtons> padMap{};
        // The face buttons (Controller > Face buttons): 0 by position (the bottom one is the game's A, as on a 360's pad),
        // 1 by label (a controller with A on the right, a Nintendo-style one: the button marked A is the game's A).
        int faceButtons = 0;
        // Graphics: the picture's look in the presenter's last pass (port_look.h).
        int lookPreset = 0;         // 0 original, 1 vivid, 2 cinema, 3 neon night, 4 warm, 5 black and white, 6 custom
        float contrast = 1.0f;      // 0.5..1.5
        float saturation = 1.0f;    // 0..2
        float gamma = 1.0f;         // 0.6..1.6 (above 1: lighter mid-tones)
        float temperature = 0.0f;   // -1 cool .. +1 warm
        float hue = 0.0f;           // degrees round the colour wheel, -180..180
        float tint = 0.0f;          // -1 green .. +1 magenta
        bool sharpPixels = false;   // Filter: each of the picture's pixels a crisp square
        bool ps1 = false;           // the PS1 mode
        int ps1Lines = 240;         // its grid's rows
        int ps1Bits = 5;            // bits a channel: 5 (15-bit colour), 4, 3
        float ps1Dither = 1.0f;     // the ordered dither's strength
        float ps1Scan = 0.3f;       // scanlines
        bool ps1Wobble = false;     // vertices snapped to the grid (the renderer's part: with the game)
        bool ps1Affine = false;     // textures without perspective correction (with the game)
        // The driving cameras' field of view (bumper, hood, chase near and far), a % of the game's: 75..130 in steps
        // of 5, over the field the screen's shape already gives (game/carbon/field_of_view.cpp, at once). 100: the
        // game's own. The movies, the race's start and end, the garage, the menus and the HUD keep theirs.
        int fov = 100;
        // The game's own options: indexes into the menu's lists. Connected with the game's code
        // (game/carbon/graphics_options.cpp, applied at once): the motion blur, the world's detail (the smallest
        // object the main view still draws), the cars' reflection cube (faces drawn a frame), the road's
        // reflection, the shadows (the cars' and the world's models'), the bloom, the particles. The rear-view mirror
        // is always off (graphics_options.cpp; the owner's call of 2026-11-25): no setting.
        int gameReflections = 2, gameMotionBlur = 1;
        // (game_shadows_on= etc.: the old game_shadows/game_bloom/game_particles of the rows that only saved a choice
        // are ignored, their values meant something else.)
        bool gameShadows = true, gameBloom = true, gameParticles = true;
        int gameWorldDetail = 3;      // 0 very low, 1 low, 2 medium, 3 the game's (kWorldDetailPixels)
        int gameCarReflections = 3;   // -1 off (no cube; nfsc-cubo), 0 a face every 2 frames, 1 a face a frame, 2 two faces a frame, 3 all six (the game's)
        // Original reflections as on the console (nfsc-gpu4, the owner's call of 2026-11-25: on by default): at 45+
        // real pictures a second, three of the six faces each picture, so each face is drawn 30 times a second, as
        // the 360 drew it (the game runs at 30 there). Only with Original; Medium/Low/Minimal are their own.
        bool gameCarReflectionsConsole = true;
        bool carReflectionsConsoleApplied = false;  // installs from before: turned on once
        bool gameRoadReflection = true;
        bool lowEndDetailApplied = false; // the low-end mode's one-time choice of these (LowEndDetailDefaults)
        bool lowEndSmallMaliApplied = false;  // the same, once more on 1-2 core Malis (the cars' cube at a face a frame)
        bool lowEndSmallMali2Applied = false;  // and again (the road's reflection off, the cube a face every 2 frames)
        // System.
        int logCapMb = 8;           // the log is cut at this size
        int logsKept = 10;          // older sessions' logs deleted
        bool checkUpdates = true;   // the app asks GitHub for a newer release, at most once a day (Notices.java reads it)
        bool recAudio = false;      // Sound > Sound in screen recordings: without the low-latency output (port.cpp). At the next start.
        uint32_t uiScale = 100;     // %, our screens
        // Graphics > GPU driver: a driver of the player's own, its folder under files/gpu_drivers (video/gpu_driver.h);
        // empty: the system's. From the next start.
        std::string gpuDriver;

        bool operator==(const Prefs&) const = default;  // (the menu's changes waiting for SAVE)
    };

    Prefs& P();
    // Low-end mode (Prefs::lowEnd): the GPU's name, told by the video device's creation, before anything reads
    // the settings it changes (video/presenter.cpp). Active: Internal Resolution Auto at 1x (no native rows),
    // anti-aliasing off and anisotropic filtering 2x by default, the game's motion blur off once.
    void NoteGpu(const char* name);
    // The world's detail: the main view's smallest object, in pixels (eView::PixelMinSize; the game's is 12).
    constexpr int kWorldDetailPixels[4] = { 64, 40, 24, 0 };
    bool LowEndActive();
    // The low-end mode's levels (Prefs::lowEnd).
    constexpr int kLowEndAuto = 0, kLowEndOn = 1, kLowEndOff = 2, kLowEndToaster = 3, kLowEndBrick = 4;
    // Brick chosen (Prefs::lowEnd, live: the menu's draft too): the 3D world's textures from their mip 2, a sixteenth of
    // their size, sampled nearest (gpu/renderer.cpp).
    inline bool BrickTextures();
    // What the options are as this phone comes (Prefs{} and the low-end mode's one-time choices made here): the menu's
    // Reset puts a page's or a section's back to these.
    Prefs DevicePrefs();
    // The three colour presets a player saves (Graphics > Colour), in colour-presets.ini beside nfsc-port.ini, written at
    // once (not with the menu's SAVE). Brightness is the runtime's (settings Brightness).
    struct ColourPreset
    {
        bool used = false;
        float hue = 0, temperature = 0, tint = 0, brightness = 0, contrast = 1, saturation = 1, gamma = 1;  // (brightness: -5..5)
        bool operator==(const ColourPreset&) const = default;
    };
    constexpr int kColourPresets = 3;
    ColourPreset GetColourPreset(int n);                   // 1..3
    bool StoreColourPreset(int n, const ColourPreset* p);  // nullptr: empty it
    // A Mali-G52/G51/G31 of one or two cores (the Moto g06's G52 MC2): the low-end mode's smallest GPUs.
    bool SmallMali();
    // The low-end mode on by the player's choice or Auto (not only for a safe-mode start): its one-time choices,
    // saved in the settings, are made only then.
    bool LowEndChosen();
    // Safe mode: the last start ended before the game got going (NfscActivity sets NFSC_SAFE_MODE). This start
    // runs at 60 FPS at most, in the low-end mode and on the renderer's compatible path; nothing of it is saved.
    bool SafeMode();
    // The 3D resolution in effect (Prefs::sceneScale, Auto resolved), 50..100 %, and what Auto picks on this GPU.
    int SceneScalePercent();
    int SceneScaleAuto();
    const char* GpuName();
    void LoadPrefs();
    // The frame-rate target in nfsc-port.ini (Prefs::fps), read without loading the rest: Smooth Motion is decided
    // at launch (game/carbon/hfr.cpp hfr::Init), before port::Init loads the settings.
    int PeekTargetFps();
    // Any thread: generated in-between pictures (Prefs::frameGen, Auto: generated); NFSC_FRAMEGEN=0|1 (env.txt,
    // measurements) decides for a start, the saved choice untouched.
    bool FrameGenWanted();
    bool FrameGenAutoWanted();
    // Any thread: frame generation at 30 (Prefs::frameGen30); NFSC_FRAMEGEN30=0|1|alt:<s> (env.txt, measurements)
    // decides for a start (alt: on and off in turns of s seconds), the saved choice untouched.
    bool FrameGen30Wanted();
    // Any thread: frame generation at Target FPS 60 or Auto (the same row as at 30, Prefs::frameGen30: with the game
    // between 30 and 60 on a 60 Hz display, a picture made where the game's next one isn't ready, at most one between
    // two of the game's); NFSC_FRAMEGEN60=0|1|alt:<s> (env.txt, measurements) decides for a start.
    bool FrameGen60Wanted();
    // Any thread: Prefs::steady; NFSC_STEADY=0|1 (env.txt, measurements) decides for a start.
    bool SteadyWanted();
    bool SavePrefs();
    std::filesystem::path DataDir();   // XDG_DATA_HOME/speedbreaker-carbon
    std::filesystem::path GameDir();   // NFSMW_GAME_DIR

    // Our text, in the language chosen: L("Spanish", "English").
    inline const char* L(const char* es, const char* en) { return P().lang == Lang::Es ? es : en; }
    inline bool BrickTextures() { return P().lowEnd == kLowEndBrick; }
}
