// SPDX-License-Identifier: GPL-3.0-or-later
// nfsc-android: the port's layer, glued to the runtime (port.h).
#ifdef __ANDROID__
#include "port.h"
#include "port_fps.h"
#include "port_haptics.h"
#include "port_jni.h"
#include "port_menu.h"
#include "port_padmap.h"
#include "port_mods.h"
#include "port_settings.h"
#include "port_touch.h"

#include <apu/audio.h>
#include <cpu/guest_time.h>
#include <report/report.h>
#include <ui/ui.h>
#include <video/gpu_driver.h>
#include <video/presenter.h>
#include <video/vblank_lock.h>

#include <SDL3/SDL.h>
#include <imgui.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <string>
#include <string_view>

// The version of the APK's side this code goes with: the APK checks it when the code is imported
// (NfscActivity.PORT_ABI). Raise both together when the JNI between them changes.
extern "C" __attribute__((used, visibility("default"))) const char nfsc_port_abi[] = "NFSC_PORT_ABI=3";

#ifndef SB_PORT_VERSION
#define SB_PORT_VERSION "0.0.0"  // (runtime/CMakeLists.txt sets it from android/version.properties)
#endif
// The app's version this code was built for, as "NFSC_PORT_VERSION=<x.y.z>": the app may read it from the file.
extern "C" __attribute__((used, visibility("default"))) const char nfsc_port_version[] = "NFSC_PORT_VERSION=" SB_PORT_VERSION;
#ifndef SB_PORT_BUILD
#define SB_PORT_BUILD "0"  // (runtime/CMakeLists.txt sets it from android/version.properties' versionCode)
#endif
// And its versionCode, as "NFSC_PORT_BUILD=<n>": two APKs with one versionName (the alpha and the final 1.0.0) tell
// their code apart by it (NfscActivity.libVersionCheck).
extern "C" __attribute__((used, visibility("default"))) const char nfsc_port_build[] = "NFSC_PORT_BUILD=" SB_PORT_BUILD;

namespace port
{
    namespace
    {
        bool s_menuInModal = false;  // our menu opened from the missing-game screen
        bool s_frozen = false;       // the game frozen under one of our screens (FreezeUnderOurScreens)
        std::atomic<int64_t> s_ownResumeNs{ 0 };  // OwnScreenResumeNs
        std::chrono::steady_clock::time_point s_last = std::chrono::steady_clock::now();
    }

    void MenuInModal(bool on) { s_menuInModal = on; }
    bool MenuInModal() { return s_menuInModal; }

    const char* Version() { return SB_PORT_VERSION; }

    void Init()
    {
        // The version, and the app's (NfscActivity sets NFSC_APP_VERSION from the APK's versionName): the two come from
        // android/version.properties, so they differ only when this code was built for another version of the app.
        const char* app = std::getenv("NFSC_APP_VERSION");
        fprintf(stderr, "[port] NFS Carbon for Android %s (app %s%s)\n", SB_PORT_VERSION, app && *app ? app : "?",
            app && *app && std::string_view(app) != SB_PORT_VERSION ? ": this game's code was built for another version" : "");
        LoadPrefs();
        // Sound in screen recordings (Settings > Sound, off by default; at the start, before the sound opens): SDL's
        // AAudio stream without its low-latency mode. Low latency plays through the phone's MMAP path where it has
        // one, which goes round the mixer a screen recorder listens to (Android's playback capture): the recordings had
        // no sound. As the MH ports' [Audio] ScreenRecording.
        if (P().recAudio)
        {
            SDL_SetHint(SDL_HINT_ANDROID_LOW_LATENCY_AUDIO, "0");
            fprintf(stderr, "[port] sound in screen recordings: the sound without the low-latency mode\n");
        }
        // Safe mode (the app saw the last start end before the game got going: NfscActivity): 60 FPS at most, the
        // low-end mode, no Smooth Motion, the renderer's compatible path (port_fps.cpp, hfr.cpp read it too). Quiet:
        // only this start, nothing of it saved.
        if (SafeMode())
            fprintf(stderr, "[port] safe mode: the last start ended early; 60 FPS at most, the low-end mode, no Smooth Motion\n");
        touch::Init();
        padmap::Init();
        mods::Init();  // (before the game starts: its files over the disc)
        fps::Apply();
        fprintf(stderr, "[port] ready: language %s, touch %s, frame rate %d\n", P().lang == Lang::Es ? "es" : "en",
            P().touch ? "on" : "off", P().fps);
    }

    bool ProcessEvent(const SDL_Event& e)
    {
        credits::Tap(e);  // (a tap closes the credits card; the event goes on where it went)
        // The app's lifecycle (the runtime suspends the game itself: video/presenter.cpp).
        if (e.type == SDL_EVENT_WILL_ENTER_BACKGROUND)
            Pause();
        else if (e.type == SDL_EVENT_DID_ENTER_FOREGROUND)
            Resume();
        // A key for Controller > Keys (the menu waits for one): ours, before anything sees it.
        if (menu::TakeKey(e))
            return true;
        // Android's Back: the editor closes, our menu closes, else it opens.
        if (e.type == SDL_EVENT_KEY_DOWN && (e.key.key == SDLK_AC_BACK || e.key.scancode == SDL_SCANCODE_AC_BACK) && !e.key.repeat)
        {
            fprintf(stderr, "[port] Back (%s)\n", touch::Editing() ? "the editor" : ui::SettingsOpen() || s_menuInModal ? "closes our menu" : "opens our menu");
            if (touch::Editing())
            {
                touch::EditorBack();
                return true;
            }
            if (s_menuInModal)
            {
                menu::Back();
                return true;
            }
            if (ui::HasModal())
                return true;
            if (ui::SettingsOpen())
                menu::Back();
            else
                ui::OpenSettings();
            return true;
        }
        if (e.type == SDL_EVENT_KEY_UP && (e.key.key == SDLK_AC_BACK || e.key.scancode == SDL_SCANCODE_AC_BACK))
            return true;
        // Fingers on the controls aren't the UI's (outside a menu).
        if (ui::SettingsOpen() || s_menuInModal)
            return false;
        return touch::ProcessEvent(e);
    }

    // (Frozen: frames until our screen closes and Update lets the game go, which then presents again.)
    bool WantsFrame() { return touch::Visible() || s_frozen || credits::Showing(); }
    int64_t OwnScreenResumeNs() { return s_ownResumeNs.load(std::memory_order_acquire); }

    void DrawOverlay()
    {
        credits::Draw();  // (the foreground draw list: over the controls and our menu, whatever is drawn after it)
        if (ui::SettingsOpen() && !touch::Editing())
            return;
        touch::Draw();
    }

    // Our screens over the game (the settings, the controls' editor) freeze it whole: every guest clock stops at
    // once (its logic, timers, vblank: no world steps, a race's clock stands still), the audio output pauses, and
    // the game reads no input; the presenter keeps drawing its last picture under our screen at the display's rate.
    // Closing the screen lets it go on where it stood. As the app's background suspension does
    // (video::SuspendGame), without holding the GPU. If the app goes to the background meanwhile, coming back resumes
    // the clocks: they are stopped again here.
    // The editor's game-HUD layer lets it run a moment after a part moved (touch::HudPreviewRuns), its sound still
    // paused and nothing logged: the game draws its HUD where the part now goes.
    // The vblank's lock as our screens open and close: how long from a vblank to its picture on screen, and the
    // refresh new frames wait for. In a log of the car "shaking" (TEMBLOR.md) that latency rose with each visit to
    // our menu (15 -> 24 -> 40-49 ms) and came back only with a suspension; noted at each opening and closing.
    static std::string VblankNote()
    {
        const video::VblankLock::Status s = video::GuestVblank().GetStatus();
        if (!s.locked)
            return "the vblank free-running";
        if (s.display.multiple < 2)
            return std::format("vblank to screen {:.1f} ms (median)", s.latencyNs / 1e6);
        return std::format("vblank to screen {:.1f} ms (median), new frames on the refresh {} after their vblank's, "
            "{} moves of that refresh so far", s.latencyNs / 1e6, s.display.multiple + s.extra, s.extraChanges);
    }
    // 5 s after our screen closed: the same, with the game's frames on screen again (at the closing there are none yet).
    static std::chrono::steady_clock::time_point s_vblankNoteAt{};

    void FreezeUnderOurScreens()
    {
        const bool screen = !s_menuInModal && (ui::SettingsOpen() || touch::Editing());
        const bool preview = screen && touch::HudPreviewRuns();
        const bool over = screen && !preview;
        static bool previewing = false;
        if (over && (!s_frozen || !guesttime::Suspended()))
        {
            if (guesttime::Suspend())
            {
                apu::SuspendOutput();
                if (!s_frozen)
                    fprintf(stderr, "[port] the game frozen under our %s (%s)\n", touch::Editing() ? "controls' editor" : "settings",
                        VblankNote().c_str());
                s_frozen = true;
                previewing = false;
            }
        }
        else if (preview && s_frozen && !previewing)
        {
            previewing = true;
            s_ownResumeNs.store(guesttime::RawNs(), std::memory_order_release);
            guesttime::Resume();  // (the sound stays paused: apu::ResumeOutput only when the screen closes)
        }
        else if (!screen && s_frozen)
        {
            s_frozen = false;
            previewing = false;
            if (guesttime::Suspended())
            {
                s_ownResumeNs.store(guesttime::RawNs(), std::memory_order_release);
                guesttime::Resume();
            }
            apu::ResumeOutput();
            fprintf(stderr, "[port] the game goes on (%s)\n", VblankNote().c_str());
            s_vblankNoteAt = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        }
    }

    void Update()
    {
        // NFSC_TEST_SHARE=<s> (testing, env.txt): <s> seconds in, the file Share the log hands the app
        // (logs/share.txt) is made, without the app's share sheet.
        static double testShareAt = [] {
            const char* v = std::getenv("NFSC_TEST_SHARE");
            return v ? std::atof(v) : -1.0;
        }();
        if (testShareAt >= 0.0 && report::SessionSeconds() >= testShareAt)
        {
            testShareAt = -1.0;
            report::FlushLog();
            report::ComposeShareFile();
        }
        menu::Watch();
        padmap::Poll();
        FreezeUnderOurScreens();
        if (s_vblankNoteAt != std::chrono::steady_clock::time_point{} && std::chrono::steady_clock::now() >= s_vblankNoteAt)
        {
            s_vblankNoteAt = {};
            if (!s_frozen)
                fprintf(stderr, "[port] 5 s after our screen closed: %s\n", VblankNote().c_str());
        }
        mods::Update();
        const auto now = std::chrono::steady_clock::now();
        const double dt = std::min(std::chrono::duration<double>(now - s_last).count(), 0.1);
        s_last = now;
        touch::Update(dt);
        video::driver::Frame();  // (a player's GPU driver is trusted once it has drawn a while)
        // A minute in, the start went well: the marker NfscActivity left at the start goes (a start that ends
        // before this leaves it, and the next one is in safe mode).
        static const auto started = now;
        static bool startOk = false;
        if (!startOk && now - started > std::chrono::seconds(60))
        {
            startOk = true;
            std::error_code ec;
            std::filesystem::remove(DataDir() / "launch_pending", ec);
        }
        // The panel's rate for what is shown (90/120: 60 Hz while nothing is in between, port_fps.cpp).
        fps::PanelTick();
        // The display's rate, once a second (ten times a second for 3 s after a rate was asked): the presenter's guest
        // vblank multiple and Smooth Motion follow it (SDL keeps the surface's first).
        static std::chrono::steady_clock::time_point lastRate{};
        if (now - lastRate >= (fps::PanelSwitching() ? std::chrono::milliseconds(100) : std::chrono::milliseconds(1000)))
        {
            lastRate = now;
            if (const float hz = jni::CurrentRefreshRate(); hz > 0.0f)
            {
                video::SetDisplayRate(hz, jni::PresentationDeadlineNs());
                fps::NoteDisplayRate(hz);  // (90/120 chosen, the display kept at 60 by the system: as at 60)
            }
        }
    }

    void Pause()
    {
        touch::ReleaseAll();
        haptics::Stop();
        if (!ui::SettingsOpen() && !s_menuInModal)
            SavePrefs();  // (the settings' changes wait for SAVE)
        // Leaving the app isn't a start that went wrong: the next one is not in safe mode.
        std::error_code ec;
        std::filesystem::remove(DataDir() / "launch_pending", ec);
    }

    void Resume() { fps::Apply(); }

    int PadSource(SDL_Gamepad* pad, int target)
    {
        const int src = target >= 0 && target < kPadButtons ? P().padMap[target] : target;
        // Face buttons by label: the button marked with the letter of the 360 pad's button at that place (a
        // Nintendo-style pad's A is on the right). A pad marked otherwise (a PlayStation one's symbols) by position.
        if (P().faceButtons == 1 && pad && src >= SDL_GAMEPAD_BUTTON_SOUTH && src <= SDL_GAMEPAD_BUTTON_NORTH)
        {
            static const SDL_GamepadButtonLabel kLetter[4] = { SDL_GAMEPAD_BUTTON_LABEL_A, SDL_GAMEPAD_BUTTON_LABEL_B,
                SDL_GAMEPAD_BUTTON_LABEL_X, SDL_GAMEPAD_BUTTON_LABEL_Y };
            for (int b = SDL_GAMEPAD_BUTTON_SOUTH; b <= SDL_GAMEPAD_BUTTON_NORTH; b++)
                if (SDL_GetGamepadButtonLabel(pad, SDL_GamepadButton(b)) == kLetter[src])
                    return b;
        }
        return src;
    }

    void SavesImported(const std::string& profiles, const std::string& backup, unsigned failed)
    {
        // (the game's names, ALIAS_GG: the profile is GG)
        std::string names;
        for (size_t at = 0; at < profiles.size();)
        {
            size_t end = profiles.find(", ", at);
            std::string one = profiles.substr(at, end == std::string::npos ? std::string::npos : end - at);
            if (one.rfind("ALIAS_", 0) == 0)
                one = one.substr(6);
            names += (names.empty() ? "" : ", ") + one;
            at = end == std::string::npos ? profiles.size() : end + 2;
        }
        if (failed)
            ui::Toast(std::string(L("No se pudo importar la partida (", "The save couldn't be imported (")) + names +
                L("). Tu partida quedó como estaba; probá otra vez desde Sistema > Importar partida.",
                  "). Your save is as it was; try again from System > Import save."), 12.0);
        else
            ui::Toast(std::string(L("Partida importada: ", "Save imported: ")) + names +
                (backup.empty() ? "." : L(". La que tenías quedó en una copia (save_backups).", ". The one you had is kept in a copy (save_backups).")), 10.0);
    }
}
#endif
