// SPDX-License-Identifier: GPL-3.0-or-later
// nfsc-android: the Android port's own layer over SpeedBreaker's runtime: our
// settings menu and touch controls in a racing look of our own (port_theme.h),
// the touch layout editor, the "game missing" / import screen, the frame-rate
// target and the app's side (JNI: SAF import, log sharing, haptics, the
// display's refresh rate). Drawn with the runtime's Dear ImGui (ui/ui.cpp calls
// in here on Android only); nothing here changes another platform's build.
#pragma once
#include <SDL3/SDL_events.h>
#include <SDL3/SDL_gamepad.h>

#include <filesystem>
#include <functional>
#include <optional>
#include <string>

namespace port
{
    // main.cpp, after the runtime's settings load.
    void Init();
    // The app's version (android/version.properties), "1.0.0".
    const char* Version();
    // ui::ProcessEvent, first: true when the event was ours (a finger on a
    // touch control, the editor, Android's Back) and the UI must not see it.
    bool ProcessEvent(const SDL_Event& e);
    // ui::BeginFrame: whether anything of ours is on screen this frame (the
    // touch controls, the editor), so the UI builds a frame for it.
    bool WantsFrame();
    // Steady ns of the last time our screens let the frozen game go on (FreezeUnderOurScreens; 0: never): a resume of
    // the guest clocks after which the world is where it was (game/carbon/hfr.cpp: no cut for it).
    int64_t OwnScreenResumeNs();
    // ui::BeginFrame, inside the ImGui frame, before the runtime's panels: the
    // touch controls (or their editor).
    void DrawOverlay();
    // ui::BeginFrame, instead of the runtime's settings window (ui::DrawSettings).
    void DrawMenu();
    // ui::OpenSettings: the menu opened (back to its first tab).
    void MenuOpened();
    // main.cpp, instead of the runtime's installer: the "game missing" screen
    // with the import (SAF: a folder, or an ISO/XISO), the settings and the
    // touch editor. The installed folder, or nothing when the player quit.
    std::optional<std::filesystem::path> RunMissingGame(const std::function<bool()>& runFrame);
    // Every frame (main thread, the presenter): the virtual pad's state from
    // the touch controls and the tilt sensor.
    void Update();
    // The app went to the background / came back (SDL's lifecycle events).
    void Pause();
    void Resume();
    // The FPS the player chose (0: no cap), for the presenter's pacing and the
    // display's refresh rate request; port_fps.cpp.
    int TargetFps();

    // hid/input.cpp: the physical button of `pad` the player mapped to `target`
    // (Settings > Controller > Mapping); the identity by default. With Face
    // buttons by label, a face button is the one marked with its letter (a
    // Nintendo-style pad's A on the right is the game's A).
    int PadSource(SDL_Gamepad* pad, int target);

    // kernel/xam.cpp (any thread): an imported save went in (Settings > System > Import save, or one staged by adb):
    // its profiles ("ALIAS_GG, ALIAS_AAA"), the copy of the saves there were before (save_backups/<backup>; empty:
    // none), the files that failed. The player is told over the game.
    void SavesImported(const std::string& profiles, const std::string& backup, unsigned failed);

    // The credits card (port_credits.cpp, as the MH ports'): the version, the author and the official download, for 8 s.
    namespace credits
    {
        // main.cpp at every start once the game runs (not over the game-missing screen or a startup error), and Settings
        // > Credits > Show the credits: up from the next frame drawn.
        void Show();
        bool Showing();  // up or about to be (port::WantsFrame)
        // port::ProcessEvent, first, every event: a finger or a click put down closes it (it takes none: the event goes on).
        void Tap(const SDL_Event& e);
        // port::DrawOverlay, each frame: over everything (ImGui's foreground draw list).
        void Draw();
    }
}
