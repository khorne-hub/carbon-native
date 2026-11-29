// SPDX-License-Identifier: GPL-3.0-or-later
// nfsc-android: the app's side, through JNI (NfscActivity.java): haptics,
// sharing, the system's file picker (SAF) and the display's refresh rate.
// Results of a pick come back from the UI thread (nativePicked) and are taken
// here once, on the main thread.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace port::jni
{
    // Iso: any file, open (its descriptor): the game's image on the missing-game screen, a picture for the touch
    // buttons in the game (port_pics.cpp: never both, the missing-game screen has no game).
    // Driver: a GPU driver's .zip, unpacked by the app into files/gpu_drivers (DriverImport.java): `path` its folder,
    // `name` its name, `error` "<code>:<detail>" when it wasn't installed (both empty: nothing picked).
    // Mod: a folder copied into files/mods/<its name>/; ModZip: a .zip unpacked into files/mods/<its name>/;
    // Patches: a file copied into files/patches/; Textures: a folder copied into files/textures/<its name>/
    // (Picked::path: where it went; Settings > Mods and cheats, port_mods.cpp).
    enum class Pick : int { Iso = 1, Folder = 2, Layout = 3, Driver = 4, Mod = 5, ModZip = 6, Patches = 7, Textures = 8 };

    void Vibrate(int ms);
    void ShareText(const std::string& subject, const std::string& text);
    void ShareFile(const std::string& path, const std::string& mime);
    void PickFile(Pick kind);
    // A page in the browser (the releases, the Discord).
    void OpenUrl(const std::string& url);
    // The app again, on its import page (to bring a new libspeedbreaker.so or the game's files): it restarts.
    void OpenImportPage();
    // The game closed and opened again (the app restarts straight into it): the mods saved load.
    void RestartGame();
    // Iso: fd >= 0 open on the picked image (path "/proc/self/fd/N"); Folder:
    // `path` is the folder it was copied to (the app copies a SAF tree into the
    // game folder), `error` empty when the copy finished. Layout: `text`.
    struct Picked
    {
        int fd = -1;
        std::string name, path, text, error;
    };
    bool TakePicked(Pick kind, Picked& out);
    bool TakePickedText(Pick kind, std::string& text);
    // A folder copy under way (Pick::Folder).
    struct Copy
    {
        bool running = false;
        uint64_t done = 0, total = 0;
        std::string file;
    };
    Copy FolderCopy();
    void CancelFolderCopy();
    // The display's refresh rate for this window (0: the system's choice).
    void SetRefreshRate(float hz);
    // The display's rate now (Display.getRefreshRate; 0 without the activity).
    float CurrentRefreshRate();
    // The battery's temperature in degrees C (Android's battery broadcast), or a negative value when unknown.
    float BatteryTemperature();
    // The battery as Android's sticky broadcast tells it (the activity's registerReceiver(null, ...), as
    // batteryTemperature does; no Java of ours): level 0-100 (-1: unknown), plugged (0: on battery, 1 AC, 2 USB,
    // 4 wireless, 8 dock), status (2 charging, 3 discharging, 4 not charging, 5 full), temperature in C.
    struct Battery
    {
        int level = -1, plugged = -1, status = -1;
        float tempC = -1.0f;
    };
    Battery BatteryState();
    // Android's record of how the app's last processes ended (ActivityManager.getHistoricalProcessExitReasons,
    // Android 11 and later; "" before): "2026-11-28 21:19:06 the user (status 0, ...); ..." newest first, at most
    // `max`. Reasons and numbers only: no description text (it can name other apps).
    std::string ExitHistory(int max);
    // How long before a refresh a frame must be queued to be shown on it
    // (Display.getPresentationDeadlineNanos; 0 without the activity).
    int64_t PresentationDeadlineNs();
    // The display's modes, "60, 90, 120" (for the menu's note).
    std::string RefreshRates();
    // Android's sustained performance mode (Window.setSustainedPerformanceMode).
    void SetSustained(bool on);
    // Keep the screen on while the game runs.
    void KeepScreenOn(bool on);
    // A real keyboard with letters is connected (Android's InputDevice, asked at most every 2 s): Controller > Keys.
    bool KeyboardConnected();
    // A picture's file (PNG, JPG, WebP, BMP, GIF...) decoded by Android's BitmapFactory, no side over maxSide: RGBA,
    // not premultiplied. False: not a picture Android reads.
    struct Image
    {
        int width = 0, height = 0;
        std::vector<uint8_t> rgba;
    };
    bool DecodeImage(const std::vector<uint8_t>& bytes, int maxSide, Image& out);

    // Settings > System > Your save and The app (the app's own screens, over the game: it pauses under them).
    enum class SaveScreen : int { Import = 0, Export = 1, Folder = 2 };
    void ShowSaves(SaveScreen which);
    // Where the save is kept, for the row: the chosen folder as the player knows it, or empty (the game's own).
    std::string SaveFolderShown();
    // A shortcut on the home screen with a picture of the player's (ShortcutActivity).
    void ShowShortcut();
    // The app closes (System > Exit game; not a start that went wrong: the next one isn't in safe mode). The restart is
    // RestartGame.
    void ExitApp();
}
