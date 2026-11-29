// SPDX-License-Identifier: GPL-3.0-or-later
// nfsc-android: the port's options (port_settings.h), as key=value lines.
#ifdef __ANDROID__
#include "port_settings.h"
#include "port_fps.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace port
{
    namespace
    {
        Prefs s_prefs = [] {
            Prefs p;
            for (int i = 0; i < kPadButtons; i++)
                p.padMap[i] = int8_t(i);
            return p;
        }();

        std::filesystem::path File() { return DataDir() / "nfsc-port.ini"; }
    }

    Prefs& P() { return s_prefs; }

    namespace
    {
        char s_gpu[256] = {};
        int s_lowEnd = -1;  // decided once (at the device's creation): the mode holds until the next start
        bool s_lowEndChosen = false;  // by the player or Auto, not only for safe mode
        bool s_loaded = false;
    }

    void NoteGpu(const char* name)
    {
        if (!s_loaded)
            LoadPrefs();  // (the device is made before port::Init)
        snprintf(s_gpu, sizeof(s_gpu), "%s", name ? name : "");
        const bool mali = std::strstr(s_gpu, "Mali") != nullptr;
        // (Toaster and Brick are the mode too, with more of its choices: the menu's LowEndLevel.)
        const int level = P().lowEnd;
        s_lowEndChosen = level == kLowEndOn || level == kLowEndToaster || level == kLowEndBrick || (level == kLowEndAuto && mali);
        s_lowEnd = s_lowEndChosen || SafeMode();
        fprintf(stderr, "[port] low-end mode %s (%s, %s)\n", s_lowEnd ? "on" : "off",
            !s_lowEndChosen && SafeMode() ? "safe mode" : level == kLowEndAuto ? "Auto" : level == kLowEndToaster ? "Toaster"
            : level == kLowEndBrick ? "Brick" : "chosen", s_gpu);
        // (Its one-time choices are saved: not for a start that is in the low-end mode only for safe mode.)
        if (s_lowEndChosen && !P().lowEndApplied)
        {
            // Once: the game's motion blur (its pass costs Mali ~10 ms a frame at speed); the player can turn it back on.
            P().gameMotionBlur = 0;
            P().lowEndApplied = true;
            SavePrefs();
        }
        if (s_lowEndChosen && !P().lowEndDetailApplied)
        {
            // Once (also on installs from before): the game's own detail where it draws the most for the least seen
            // (Moto g06, racing): the world's small far objects culled sooner, the cars' reflection cube two faces a
            // frame instead of six. The player can raise them again.
            P().gameWorldDetail = 1;
            P().gameCarReflections = 2;
            P().lowEndDetailApplied = true;
            SavePrefs();
            fprintf(stderr, "[port] low-end mode: the game's detail lowered (once): world %d, cars' reflections %d\n",
                P().gameWorldDetail, P().gameCarReflections);
        }
        if (s_lowEndChosen && !P().lowEndSmallMaliApplied && SmallMali())
        {
            // Once more on the smallest Malis (Moto g06, Mali-G52 MC2): the cars' reflection cube a face a frame
            // instead of two (its two faces were ~5 ms of the GPU's ~36 and ~365 draws a frame in the city,
            // MALI.md round 6). The player can raise it again.
            P().gameCarReflections = std::min(P().gameCarReflections, 1);
            P().lowEndSmallMaliApplied = true;
            SavePrefs();
            fprintf(stderr, "[port] low-end mode on a 1-2 core Mali: the cars' reflections %d (once)\n", P().gameCarReflections);
        }
        if (s_lowEndChosen && !P().lowEndSmallMali2Applied && SmallMali())
        {
            // Once more there (MALI.md round 8, Moto g06 on battery, A/B windows within one run): the road's
            // reflection off and the cars' cube a face every 2 frames. At the Auto 3D resolution (25 %) the road's
            // reflection is a 160x90 picture blurred twice: parked side by side it can't be told apart, and it cost
            // 0.7-1 ms of the GPU a frame in the city and ~3 ms racing (its pass, its two blurs, their clears) and
            // 40-200 draws; the cube's face, 0.8-1.4 ms and ~50 draws. The player can turn them back on.
            P().gameRoadReflection = false;
            P().gameCarReflections = std::min(P().gameCarReflections, 0);
            P().lowEndSmallMali2Applied = true;
            SavePrefs();
            fprintf(stderr, "[port] low-end mode on a 1-2 core Mali: the road's reflection off, the cars' reflections %d (once)\n",
                P().gameCarReflections);
        }
        // The cars' reflection cube is thinned in the game now (Settings > Graphics, game/carbon/graphics_options.cpp:
        // the faces left out are not drawn at all); the renderer's own throttle (it drew them and skipped their
        // copies) stays off unless env.txt asks for it.
        setenv("NFSMW_ENV_THROTTLE", "1", 0);
    }

    bool LowEndActive() { return s_lowEnd == 1; }

    Lang PhoneLang();

    Prefs DevicePrefs()
    {
        Prefs d;
        const Prefs& now = P();
        for (int i = 0; i < kPadButtons; i++)
            d.padMap[i] = int8_t(i);
        d.lang = PhoneLang();
        d.profile = now.profile;
        // (the one-time choices stay made: not again because of a reset)
        d.lowEndApplied = now.lowEndApplied, d.lowEndLinearApplied = now.lowEndLinearApplied;
        d.pedalButtonsApplied = now.pedalButtonsApplied, d.crewShownApplied = now.crewShownApplied;
        d.carReflectionsConsoleApplied = now.carReflectionsConsoleApplied, d.lowEndDetailApplied = now.lowEndDetailApplied;
        d.lowEndSmallMaliApplied = now.lowEndSmallMaliApplied, d.lowEndSmallMali2Applied = now.lowEndSmallMali2Applied;
        // The low-end mode's own choices on this phone (NoteGpu's, made once), as it came.
        if (LowEndChosen())
        {
            d.gameMotionBlur = 0;
            d.gameWorldDetail = 1;
            d.gameCarReflections = 2;
            if (SmallMali())
            {
                d.gameCarReflections = 0;
                d.gameRoadReflection = false;
            }
        }
        return d;
    }

    namespace
    {
        std::filesystem::path PresetFile() { return DataDir() / "colour-presets.ini"; }

        std::array<ColourPreset, kColourPresets> ReadPresets()
        {
            std::array<ColourPreset, kColourPresets> out{};
            std::ifstream in(PresetFile());
            std::string line;
            while (in && std::getline(in, line))
            {
                ColourPreset p;
                int n = 0;
                if (std::sscanf(line.c_str(), "preset%d=%f,%f,%f,%f,%f,%f,%f", &n, &p.hue, &p.temperature, &p.tint, &p.brightness, &p.contrast,
                        &p.saturation, &p.gamma) == 8 && n >= 1 && n <= kColourPresets)
                {
                    p.used = true;
                    out[n - 1] = p;
                }
            }
            return out;
        }
    }

    ColourPreset GetColourPreset(int n)
    {
        if (n < 1 || n > kColourPresets)
            return {};
        return ReadPresets()[n - 1];
    }

    bool StoreColourPreset(int n, const ColourPreset* p)
    {
        if (n < 1 || n > kColourPresets)
            return false;
        std::array<ColourPreset, kColourPresets> all = ReadPresets();
        all[n - 1] = p ? *p : ColourPreset{};
        all[n - 1].used = p != nullptr;
        std::ostringstream o;
        o << "# nfsc-android: the colour presets of Settings > Graphics > Colour (hue, temperature, tint, brightness, contrast, "
             "saturation, gamma)\n";
        for (int i = 0; i < kColourPresets; i++)
            if (all[i].used)
            {
                char b[192];
                snprintf(b, sizeof(b), "preset%d=%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f\n", i + 1, all[i].hue, all[i].temperature, all[i].tint,
                    all[i].brightness, all[i].contrast, all[i].saturation, all[i].gamma);
                o << b;
            }
        std::error_code ec;
        std::filesystem::create_directories(DataDir(), ec);
        const std::filesystem::path tmp = PresetFile().string() + ".tmp";
        {
            std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
            if (!(out << o.str()))
                return false;
        }
        std::filesystem::rename(tmp, PresetFile(), ec);
        fprintf(stderr, "[port] colour preset %d %s%s\n", n, p ? "saved" : "emptied", ec ? " (not written)" : "");
        return !ec;
    }

    // Two cores or fewer of the small Bifrost GPUs (the Moto g06's Mali-G52 MC2).
    bool SmallMali()
    {
        return (std::strstr(s_gpu, "G52") || std::strstr(s_gpu, "G51") || std::strstr(s_gpu, "G31")) &&
            (std::strstr(s_gpu, "MC1") || std::strstr(s_gpu, "MC2"));
    }

    bool LowEndChosen() { return s_lowEnd == 1 && s_lowEndChosen; }

    bool SafeMode() { return std::getenv("NFSC_SAFE_MODE") != nullptr; }

    // Auto's 3D resolution: 100 % unless the low-end mode is on; then by the GPU, measured racing (MALI.md, round 2).
    int SceneScaleAuto()
    {
        // (Smooth Motion keeps 100 %: tried 80 % for 120 FPS on the Galaxy S25 Ultra, G120.md; the owner found the
        // softer picture worse than 60, and in the city two pictures a step didn't fit even then. The player can
        // lower the 3D resolution by hand.)
        if (!LowEndActive() || !std::strstr(s_gpu, "Mali"))
            return 100;  // (safe mode turns the low-end mode on anywhere: only Mali was measured)
        // Two cores or fewer of the small Bifrost GPUs (Moto g06: Mali-G52 MC2): 25 %. At 50 % its game menus (the
        // garage) ran at 19 fps and races at 16; at 25 % the menus 31-39 (round 4).
        if ((std::strstr(s_gpu, "G52") || std::strstr(s_gpu, "G51") || std::strstr(s_gpu, "G31")) &&
            (std::strstr(s_gpu, "MC1") || std::strstr(s_gpu, "MC2")))
            return 25;
        if (std::strstr(s_gpu, "G52") || std::strstr(s_gpu, "G51") || std::strstr(s_gpu, "G31") || std::strstr(s_gpu, "G71") ||
            std::strstr(s_gpu, "G72") || std::strstr(s_gpu, "T8"))
            return 50;
        return 75;
    }

    int SceneScalePercent()
    {
        const int v = P().sceneScale;
        return v <= 0 ? SceneScaleAuto() : std::clamp(v, 25, 100);
    }
    const char* GpuName() { return s_gpu; }

    std::filesystem::path DataDir()
    {
        const char* x = std::getenv("XDG_DATA_HOME");
        return std::filesystem::path(x ? x : ".") / "speedbreaker-carbon";
    }

    std::filesystem::path GameDir()
    {
        const char* g = std::getenv("NFSMW_GAME_DIR");
        return g ? std::filesystem::path(g) : DataDir() / "game";
    }

    // Our screens' language until the player picks one: the phone's (Spanish for any Spanish, else English), as the
    // app's own Java pages (Look.L) speak.
    Lang PhoneLang()
    {
        int count = 0;
        SDL_Locale** locales = SDL_GetPreferredLocales(&count);
        const bool es = locales && count > 0 && locales[0] && locales[0]->language && !std::strcmp(locales[0]->language, "es");
        SDL_free(locales);
        return es ? Lang::Es : Lang::En;
    }

    // NFSC_FPS=<target> (env.txt, measurements only): that Target FPS for this start, the saved choice untouched (written
    // back as it was).
    const int s_fpsEnv = [] { const char* v = std::getenv("NFSC_FPS"); return v ? std::atoi(v) : -2; }();
    int s_fpsFile = 60;

    // NFSC_FRAMEGEN=0|1 (env.txt, measurements only): redrawn or generated in-between pictures for this start.
    const int s_frameGenEnv = [] { const char* v = std::getenv("NFSC_FRAMEGEN"); return v && (v[0] == '0' || v[0] == '1') ? v[0] - '0' : -1; }();

    bool FrameGenAutoWanted()
    {
        // Auto: generated. Galaxy S25 Ultra with Game Booster's battery saver (GPU at 222-389 MHz), 120 Hz, the same
        // runs turn by turn: a race 100-103 pictures shown a second against 76-90 redrawn, the city 104-116 against
        // 93-99 (FRAMEGEN.md).
        return true;
    }

    // NFSC_FRAMEGEN_ALT=<s> (env.txt, measurements only): generated and redrawn in turns of that many seconds, generated
    // first (the presenter's [framegen] window lines compare them in the same run).
    const int s_frameGenAlt = [] { const char* v = std::getenv("NFSC_FRAMEGEN_ALT"); return v ? std::max(0, std::atoi(v)) : 0; }();

    bool FrameGenWanted()
    {
        if (s_frameGenAlt > 0)
        {
            static const auto start = std::chrono::steady_clock::now();
            const auto s = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - start).count();
            return (s / s_frameGenAlt) % 2 == 0;
        }
        if (s_frameGenEnv >= 0)
            return s_frameGenEnv == 1;
        const int v = P().frameGen;
        return v == 1 || (v == 0 && FrameGenAutoWanted());
    }

    // NFSC_FRAMEGEN30=0|1|alt:<s> (env.txt, measurements only): frame generation at 30 for this start, or in turns.
    bool FrameGen30Wanted()
    {
        static double alt = 0.0;
        static const int env = [] {
            const char* v = std::getenv("NFSC_FRAMEGEN30");
            if (!v)
                return -1;
            if (std::strncmp(v, "alt:", 4) == 0)
            {
                alt = std::max(2.0, std::atof(v + 4));
                return 1;
            }
            return v[0] == '1' ? 1 : 0;
        }();
        if (alt > 0.0)
        {
            static const auto start = std::chrono::steady_clock::now();
            const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            static int last = -1;
            const int now = int64_t(s / alt) % 2 == 0 ? 1 : 0;
            if (now != last)
            {
                last = now;
                fprintf(stderr, "[framegen] at 30: %s (NFSC_FRAMEGEN30 alt)\n", now ? "on" : "off");
            }
            return now == 1;
        }
        if (env >= 0)
            return env == 1;
        // 90/120 chosen and the system keeping the display at 60 (port_fps.cpp HeldAt60): as at 60, nothing made (with
        // Steady frame rate the game's even 30 would get one between each two from the 30/60 row, not shown at 90/120).
        if (P().fps > 60 && fps::HeldAt60())
            return false;
        return P().frameGen30;
    }

    // NFSC_FRAMEGEN60=0|1|alt:<s> (env.txt, measurements only): frame generation at Target FPS 60 for this start, or
    // in turns (on first). Else the same choice as at 30 (Prefs::frameGen30: one "Frame generation" row), at Target
    // FPS 60 or Auto.
    bool FrameGen60Wanted()
    {
        static double alt = 0.0;
        static const int env = [] {
            const char* v = std::getenv("NFSC_FRAMEGEN60");
            if (!v)
                return -1;
            if (std::strncmp(v, "alt:", 4) == 0)
            {
                alt = std::max(2.0, std::atof(v + 4));
                return 1;
            }
            return v[0] == '1' ? 1 : 0;
        }();
        if (alt > 0.0)
        {
            static const auto start = std::chrono::steady_clock::now();
            const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            static int last = -1;
            const int now = int64_t(s / alt) % 2 == 0 ? 1 : 0;
            if (now != last)
            {
                last = now;
                fprintf(stderr, "[framegen] at 60: %s (NFSC_FRAMEGEN60 alt)\n", now ? "on" : "off");
            }
            return now == 1;
        }
        if (env >= 0)
            return env == 1;
        const int fps = P().fps;
        return (fps == 60 || fps < 0) && P().frameGen30;
    }

    bool SteadyWanted()
    {
        static const int env = [] { const char* v = std::getenv("NFSC_STEADY"); return v && (v[0] == '0' || v[0] == '1') ? v[0] - '0' : -1; }();
        if (env >= 0)
            return env == 1;
        if (s_loaded)
            return P().steady;
        // (Before the settings are loaded: game/carbon/hfr.cpp's Init at launch, as PeekTargetFps.)
        std::ifstream in(File());
        std::string line;
        while (in && std::getline(in, line))
            if (line.rfind("steady=", 0) == 0)
                return std::atoi(line.c_str() + 7) != 0;
        return Prefs{}.steady;
    }

    int PeekTargetFps()
    {
        if (s_fpsEnv != -2)
            return s_fpsEnv;
        if (s_loaded)
            return P().fps;
        std::ifstream in(File());
        std::string line;
        while (in && std::getline(in, line))
            if (line.rfind("fps=", 0) == 0)
                return std::atoi(line.c_str() + 4);
        return Prefs{}.fps;
    }

    namespace
    {
        std::string PrefsText();  // (SavePrefs' file, below)
        std::vector<std::pair<std::string, std::string>> s_loggedPrefs;  // key, value as the log last said them

        // The options as the log tells them: all of them once (after the start read the file), then each change,
        // before -> after, whenever they are saved (our menu's Save, the editor, a change applied once). A bug that
        // starts "after I changed something" finds what and when. A touch profile's own name stays out of it.
        void NotePrefs(const char* why)
        {
            std::vector<std::pair<std::string, std::string>> now;
            std::istringstream in(PrefsText());
            for (std::string line; std::getline(in, line);)
                if (const size_t eq = line.find('='); !line.empty() && line[0] != '#' && eq != std::string::npos)
                {
                    std::string k = line.substr(0, eq), v = line.substr(eq + 1);
                    if (k == "profile" && v != "default" && !v.empty())
                        v = "(a profile of the player's)";
                    now.push_back({ std::move(k), std::move(v) });
                }
            std::string text;
            auto flush = [&](const char* head) {
                if (!text.empty())
                    fprintf(stderr, "[port] %s: %s\n", head, text.c_str());
                text.clear();
            };
            if (s_loggedPrefs.empty())
            {
                for (const auto& [k, v] : now)
                {
                    text += (text.empty() ? "" : " ") + k + "=" + v;
                    if (text.size() > 700)
                        flush("options");
                }
                flush("options");
            }
            else
            {
                for (const auto& [k, v] : now)
                {
                    auto it = std::find_if(s_loggedPrefs.begin(), s_loggedPrefs.end(), [&](const auto& e) { return e.first == k; });
                    const std::string before = it == s_loggedPrefs.end() ? std::string("(none)") : it->second;
                    if (before != v)
                        text += (text.empty() ? "" : ", ") + k + " " + before + " -> " + v;
                }
                for (const auto& [k, v] : s_loggedPrefs)
                    if (std::none_of(now.begin(), now.end(), [&](const auto& e) { return e.first == k; }))
                        text += (text.empty() ? "" : ", ") + k + " " + v + " -> (none)";
                if (!text.empty())
                    text += std::string(" (") + why + ")";
                flush("options changed");
            }
            s_loggedPrefs = std::move(now);
        }
    }

    void LoadPrefs()
    {
        s_loaded = true;
        s_prefs.lang = PhoneLang();
        std::ifstream in(File());
        if (!in)
        {
            fprintf(stderr, "[port] no %s yet: defaults (language %s, the phone's)\n", File().string().c_str(),
                s_prefs.lang == Lang::Es ? "es" : "en");
            s_prefs.pedalButtonsApplied = true;
            NotePrefs("defaults");
            return;
        }
        Prefs& p = s_prefs;
        std::string line;
        int n = 0;
        while (std::getline(in, line))
        {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            const size_t eq = line.find('=');
            if (line.empty() || line[0] == '#' || eq == std::string::npos)
                continue;
            const std::string k = line.substr(0, eq), v = line.substr(eq + 1);
            const float f = float(std::atof(v.c_str()));
            const int i = std::atoi(v.c_str());
            n++;
            if (k == "lang") p.lang = v == "en" ? Lang::En : Lang::Es;
            else if (k == "fps") p.fps = i;
            else if (k == "fps_counter") p.fpsCounter = i != 0;
            else if (k == "low_end") p.lowEnd = i;
            else if (k == "low_end_applied") p.lowEndApplied = i != 0;
            else if (k == "low_end_linear_applied") p.lowEndLinearApplied = i != 0;
            else if (k == "scene_scale") p.sceneScale = i;
            else if (k == "frame_gen") p.frameGen = i;
            else if (k == "frame_gen30") p.frameGen30 = i != 0;
            else if (k == "steady") p.steady = i != 0;
            else if (k == "sustained") p.sustained = i != 0;
            else if (k == "keep_on") p.keepOn = i != 0;
            else if (k == "touch") p.touch = i != 0;
            else if (k == "steer") p.steer = v == "buttons" ? Steer::Buttons : v == "slider" ? Steer::Slider : v == "tilt" ? Steer::Tilt : Steer::Wheel;
            else if (k == "tilt_range") p.tiltRange = f;
            else if (k == "tilt_deadzone") p.tiltDeadzone = f;
            else if (k == "tilt_center") p.tiltCenter = f;
            else if (k == "steer_smooth") p.steerSmooth = f;
            else if (k == "steer_speed") p.steerSpeed = f;
            else if (k == "opacity") p.opacity = f;
            else if (k == "haptics") p.haptics = i != 0;
            else if (k == "phone_rumble") p.phoneRumble = std::clamp(i, 0, 100);
            else if (k == "long_press_hide") p.longPressHide = i != 0;
            else if (k == "hide_hint_seen") p.hideHintSeen = i != 0;
            else if (k == "face_buttons") p.faceButtons = std::clamp(i, 0, 1);
            else if (k == "hide_with_pad") p.hideWithPad = i != 0;
            else if (k == "analog_pedals") p.analogPedals = i != 0;
            else if (k == "pedal_buttons_applied") p.pedalButtonsApplied = i != 0;
            else if (k == "pad_style") p.padStyle = i != 0;
            else if (k == "drag_camera") p.dragCamera = i != 0;
            else if (k == "camera_speed") p.cameraSpeed = f;
            else if (k == "camera_invert") p.cameraInvert = i != 0;
            else if (k == "crew_shown_applied") p.crewShownApplied = i != 0;
            else if (k == "profile") p.profile = v.empty() ? "default" : v;
            else if (k == "log_cap_mb") p.logCapMb = i;
            else if (k == "logs_kept") p.logsKept = i;
            else if (k == "check_updates") p.checkUpdates = i != 0;
            else if (k == "rec_audio") p.recAudio = i != 0;
            else if (k == "ui_scale") p.uiScale = uint32_t(i);
            else if (k == "gpu_driver") p.gpuDriver = v;
            else if (k == "look_preset") p.lookPreset = i;
            else if (k == "contrast") p.contrast = f;
            else if (k == "saturation") p.saturation = f;
            else if (k == "gamma") p.gamma = f;
            else if (k == "temperature") p.temperature = f;
            else if (k == "hue") p.hue = f;
            else if (k == "tint") p.tint = f;
            else if (k == "sharp_pixels") p.sharpPixels = i != 0;
            else if (k == "ps1") p.ps1 = i != 0;
            else if (k == "ps1_lines") p.ps1Lines = i;
            else if (k == "ps1_bits") p.ps1Bits = i;
            else if (k == "ps1_dither") p.ps1Dither = f;
            else if (k == "ps1_scan") p.ps1Scan = f;
            else if (k == "ps1_wobble") p.ps1Wobble = i != 0;
            else if (k == "ps1_affine") p.ps1Affine = i != 0;
            else if (k == "fov") p.fov = std::clamp(i, 75, 130);
            // (game_shadows, game_bloom, game_particles, from before 2026-11-27: rows that only saved a choice; their values
            // meant other things and are ignored)
            else if (k == "game_reflections") p.gameReflections = i;
            else if (k == "game_motion_blur") p.gameMotionBlur = i;
            else if (k == "game_shadows_on") p.gameShadows = i != 0;
            else if (k == "game_bloom_on") p.gameBloom = i != 0;
            else if (k == "game_particles_on") p.gameParticles = i != 0;
            else if (k == "game_world_detail") p.gameWorldDetail = i;
            else if (k == "game_car_reflections") p.gameCarReflections = i;
            else if (k == "game_car_reflections_console") p.gameCarReflectionsConsole = i != 0;
            else if (k == "car_reflections_console_applied") p.carReflectionsConsoleApplied = i != 0;
            else if (k == "game_road_reflection") p.gameRoadReflection = i != 0;
            // (game_mirror, from before 2026-11-25: the rear-view mirror is always off now; the key is ignored and no
            // longer written)
            else if (k == "low_end_detail_applied") p.lowEndDetailApplied = i != 0;
            else if (k == "low_end_small_mali_applied") p.lowEndSmallMaliApplied = i != 0;
            else if (k == "low_end_small_mali2_applied") p.lowEndSmallMali2Applied = i != 0;
            else if (k.rfind("pad_", 0) == 0)
            {
                const int target = std::atoi(k.c_str() + 4);
                if (target >= 0 && target < kPadButtons && i >= 0 && i < kPadButtons)
                    p.padMap[target] = int8_t(i);
            }
            else
                n--;
        }
        fprintf(stderr, "[port] %s: %d values\n", File().string().c_str(), n);
        s_fpsFile = p.fps;
        NotePrefs("read again from the file");
        if (s_fpsEnv != -2)
        {
            p.fps = s_fpsEnv;
            fprintf(stderr, "[port] NFSC_FPS: target FPS %d for this start (the saved one, %d, kept)\n", s_fpsEnv, s_fpsFile);
        }
        if (!p.pedalButtonsApplied)
        {
            // Once, on installs from before: the pedals were by depth (analog_pedals=1 by default); now buttons.
            p.analogPedals = false;
            p.pedalButtonsApplied = true;
            SavePrefs();
            fprintf(stderr, "[port] the gas and the brake are buttons now (once)\n");
        }
        if (!p.carReflectionsConsoleApplied)
        {
            // Once, on installs from before: Original car reflections as on the console (three faces a picture).
            p.gameCarReflectionsConsole = true;
            p.carReflectionsConsoleApplied = true;
            SavePrefs();
            fprintf(stderr, "[port] the cars' reflections as on the console: on (once)\n");
        }
    }

    namespace
    {
        std::string PrefsText()
        {
        const Prefs& p = s_prefs;
        std::ostringstream o;
        static const char* steer[] = { "wheel", "buttons", "slider", "tilt" };
        o << "# nfsc-android: the port's options (the runtime's are in settings.toml)\n"
          << "lang=" << (p.lang == Lang::En ? "en" : "es") << "\nfps=" << (s_fpsEnv != -2 && p.fps == s_fpsEnv ? s_fpsFile : p.fps) << "\nfps_counter=" << p.fpsCounter << "\nsustained=" << p.sustained << "\nkeep_on=" << p.keepOn
          << "\nlow_end=" << p.lowEnd << "\nlow_end_applied=" << p.lowEndApplied << "\nlow_end_linear_applied=" << p.lowEndLinearApplied << "\nscene_scale=" << p.sceneScale << "\nframe_gen=" << p.frameGen
          << "\nframe_gen30=" << p.frameGen30 << "\nsteady=" << p.steady
          << "\ntouch=" << p.touch << "\nsteer=" << steer[int(p.steer)] << "\ntilt_range=" << p.tiltRange
          << "\ntilt_deadzone=" << p.tiltDeadzone << "\ntilt_center=" << p.tiltCenter << "\nsteer_smooth=" << p.steerSmooth
          << "\nsteer_speed=" << p.steerSpeed << "\nopacity=" << p.opacity << "\nhaptics=" << p.haptics
          << "\nphone_rumble=" << p.phoneRumble << "\nlong_press_hide=" << p.longPressHide << "\nhide_hint_seen=" << p.hideHintSeen
          << "\nface_buttons=" << p.faceButtons
          << "\nhide_with_pad=" << p.hideWithPad << "\nanalog_pedals=" << p.analogPedals << "\npedal_buttons_applied=" << p.pedalButtonsApplied << "\npad_style=" << p.padStyle
          << "\ndrag_camera=" << p.dragCamera << "\ncamera_speed=" << p.cameraSpeed << "\ncamera_invert=" << p.cameraInvert << "\ncrew_shown_applied=" << p.crewShownApplied << "\nprofile=" << p.profile
          << "\nlog_cap_mb=" << p.logCapMb << "\nlogs_kept=" << p.logsKept << "\ncheck_updates=" << p.checkUpdates << "\nrec_audio=" << p.recAudio << "\nui_scale=" << p.uiScale << "\ngpu_driver=" << p.gpuDriver
          << "\nlook_preset=" << p.lookPreset << "\ncontrast=" << p.contrast << "\nsaturation=" << p.saturation << "\ngamma=" << p.gamma
          << "\ntemperature=" << p.temperature << "\nhue=" << p.hue << "\ntint=" << p.tint << "\nsharp_pixels=" << p.sharpPixels << "\nps1=" << p.ps1 << "\nps1_lines=" << p.ps1Lines
          << "\nps1_bits=" << p.ps1Bits << "\nps1_dither=" << p.ps1Dither << "\nps1_scan=" << p.ps1Scan << "\nps1_wobble=" << p.ps1Wobble
          << "\nps1_affine=" << p.ps1Affine << "\nfov=" << p.fov << "\ngame_reflections=" << p.gameReflections
          << "\ngame_motion_blur=" << p.gameMotionBlur << "\ngame_shadows_on=" << p.gameShadows << "\ngame_bloom_on=" << p.gameBloom
          << "\ngame_particles_on=" << p.gameParticles
          << "\ngame_world_detail=" << p.gameWorldDetail << "\ngame_car_reflections=" << p.gameCarReflections
          << "\ngame_car_reflections_console=" << p.gameCarReflectionsConsole << "\ncar_reflections_console_applied=" << p.carReflectionsConsoleApplied
          << "\ngame_road_reflection=" << p.gameRoadReflection
          << "\nlow_end_detail_applied=" << p.lowEndDetailApplied << "\nlow_end_small_mali_applied=" << p.lowEndSmallMaliApplied
          << "\nlow_end_small_mali2_applied=" << p.lowEndSmallMali2Applied << "\n";
        for (int t = 0; t < kPadButtons; t++)
            if (p.padMap[t] != t)
                o << "pad_" << t << "=" << int(p.padMap[t]) << "\n";
        return o.str();
        }
    }

    bool SavePrefs()
    {
        const std::string text = PrefsText();
        std::error_code ec;
        std::filesystem::create_directories(DataDir(), ec);
        const std::filesystem::path tmp = File().string() + ".tmp";
        {
            std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
            if (!(out << text))
                return false;
        }
        std::filesystem::rename(tmp, File(), ec);
        if (ec)
            fprintf(stderr, "[port] saving %s: %s\n", File().string().c_str(), ec.message().c_str());
        else
            NotePrefs("saved");
        return !ec;
    }
}
#endif
