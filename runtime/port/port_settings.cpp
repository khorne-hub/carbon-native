// SPDX-License-Identifier: GPL-3.0-or-later
// nfsc-android: the port's options (port_settings.h), as key=value lines.
#ifdef __ANDROID__
#include "port_settings.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>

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
        bool s_loaded = false;
    }

    void NoteGpu(const char* name)
    {
        if (!s_loaded)
            LoadPrefs();  // (the device is made before port::Init)
        snprintf(s_gpu, sizeof(s_gpu), "%s", name ? name : "");
        ApplyDiagnostics();
        const bool mali = std::strstr(s_gpu, "Mali") != nullptr;
        s_lowEnd = P().lowEnd == 1 || (P().lowEnd == 0 && mali) || std::getenv("NFSC_SAFE_MODE") != nullptr;
        fprintf(stderr, "[port] low-end mode %s (%s, %s)\n", s_lowEnd ? "on" : "off", P().lowEnd == 0 ? "Auto" : "chosen", s_gpu);
        if (s_lowEnd && !P().lowEndApplied)
        {
            // Once: the game's motion blur (its pass costs Mali ~10 ms a frame at speed); the player can turn it back on.
            P().gameMotionBlur = 0;
            P().lowEndApplied = true;
            SavePrefs();
        }
        if (s_lowEnd && !P().lowEndDetailApplied)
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
        // The cars' reflection cube is thinned in the game now (Settings > Graphics, game/carbon/graphics_options.cpp:
        // the faces left out are not drawn at all); the renderer's own throttle (it drew them and skipped their
        // copies) stays off unless env.txt asks for it.
        setenv("NFSMW_ENV_THROTTLE", "1", 0);
    }

    bool LowEndActive() { return s_lowEnd == 1; }

    std::filesystem::path LostShadersFile() { return DataDir() / "lost_shaders.txt"; }

    void ApplyDiagnostics()
    {
        static bool applied = false;
        if (applied)
            return;
        applied = true;
        const Prefs& p = P();
        std::string ps;
        auto add = [&](const char* list) {
            if (!ps.empty())
                ps += ',';
            ps += list;
        };
        if (const char* v = std::getenv("NFSMW_SKIP_PS"); v && *v)
            add(v);
        // (Hashes from the race and menu frames' profiles, MALI.md.)
        if (p.diagNoPost)
            add("40aabd2c2cd47faa,d434a5333859e425,cacf5e555122683b,9e654f11dd7768ec");
        if (p.diagNoGrade)
            add("e1db6ca59e1163be");
        if (p.diagNoShadow)
            add("b0537700dc8d4ac6");
        int lost = 0;
        if (p.diagSkipLost)
        {
            std::ifstream in(LostShadersFile());
            std::string line;
            while (std::getline(in, line))
                if (line.rfind("ps_", 0) == 0 && line.size() >= 19)
                {
                    add(line.substr(3, 16).c_str());
                    lost++;
                }
        }
        if (!ps.empty())
            setenv("NFSMW_SKIP_PS", ps.c_str(), 1);
        if (p.diagNoReflect)
            setenv("NFSMW_SKIP_PITCH", "280", 1);
        if (p.diagRobust)
            setenv("NFSMW_ROBUST", "1", 1);
        if (p.diagNoOcclusion)
            setenv("NFSMW_OCCLUSION", "0", 1);
        if (p.diagNoPost || p.diagNoGrade || p.diagNoReflect || p.diagNoShadow || p.diagSkipLost || p.diagRobust || p.diagNoOcclusion)
            fprintf(stderr, "[port] diagnostics: no post %d, no grade %d, no reflections %d, no shadows %d, last lost device's shaders %d (%d), "
                "robust buffer access %d, no occlusion queries %d; NFSMW_SKIP_PS=%s\n", p.diagNoPost, p.diagNoGrade, p.diagNoReflect,
                p.diagNoShadow, p.diagSkipLost, lost, p.diagRobust, p.diagNoOcclusion, ps.c_str());
    }

    // Auto's 3D resolution: 100 % unless the low-end mode is on; then by the GPU, measured racing (MALI.md, round 2).
    int SceneScaleAuto()
    {
        if (!LowEndActive() || !std::strstr(s_gpu, "Mali"))
            return 100;  // (safe mode turns the low-end mode on anywhere: only Mali was measured)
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

    void LoadPrefs()
    {
        s_loaded = true;
        std::ifstream in(File());
        if (!in)
        {
            fprintf(stderr, "[port] no %s yet: defaults\n", File().string().c_str());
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
            else if (k == "compat_renderer") p.compatRenderer = i != 0;
            else if (k == "scene_scale") p.sceneScale = i;
            else if (k == "diag_no_post") p.diagNoPost = i != 0;
            else if (k == "diag_no_grade") p.diagNoGrade = i != 0;
            else if (k == "diag_no_reflect") p.diagNoReflect = i != 0;
            else if (k == "diag_no_shadow") p.diagNoShadow = i != 0;
            else if (k == "diag_skip_lost") p.diagSkipLost = i != 0;
            else if (k == "diag_robust") p.diagRobust = i != 0;
            else if (k == "diag_no_occlusion") p.diagNoOcclusion = i != 0;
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
            else if (k == "hide_with_pad") p.hideWithPad = i != 0;
            else if (k == "analog_pedals") p.analogPedals = i != 0;
            else if (k == "pad_style") p.padStyle = i != 0;
            else if (k == "drag_camera") p.dragCamera = i != 0;
            else if (k == "camera_speed") p.cameraSpeed = f;
            else if (k == "profile") p.profile = v.empty() ? "default" : v;
            else if (k == "log_cap_mb") p.logCapMb = i;
            else if (k == "logs_kept") p.logsKept = i;
            else if (k == "ui_scale") p.uiScale = uint32_t(i);
            else if (k == "look_preset") p.lookPreset = i;
            else if (k == "contrast") p.contrast = f;
            else if (k == "saturation") p.saturation = f;
            else if (k == "gamma") p.gamma = f;
            else if (k == "temperature") p.temperature = f;
            else if (k == "sharp_pixels") p.sharpPixels = i != 0;
            else if (k == "ps1") p.ps1 = i != 0;
            else if (k == "ps1_lines") p.ps1Lines = i;
            else if (k == "ps1_bits") p.ps1Bits = i;
            else if (k == "ps1_dither") p.ps1Dither = f;
            else if (k == "ps1_scan") p.ps1Scan = f;
            else if (k == "ps1_wobble") p.ps1Wobble = i != 0;
            else if (k == "ps1_affine") p.ps1Affine = i != 0;
            else if (k == "game_shadows") p.gameShadows = i;
            else if (k == "game_reflections") p.gameReflections = i;
            else if (k == "game_motion_blur") p.gameMotionBlur = i;
            else if (k == "game_bloom") p.gameBloom = i;
            else if (k == "game_particles") p.gameParticles = i;
            else if (k == "game_world_detail") p.gameWorldDetail = i;
            else if (k == "game_car_reflections") p.gameCarReflections = i;
            else if (k == "game_road_reflection") p.gameRoadReflection = i != 0;
            else if (k == "game_mirror") p.gameMirror = i != 0;
            else if (k == "low_end_detail_applied") p.lowEndDetailApplied = i != 0;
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
    }

    bool SavePrefs()
    {
        const Prefs& p = s_prefs;
        std::ostringstream o;
        static const char* steer[] = { "wheel", "buttons", "slider", "tilt" };
        o << "# nfsc-android: the port's options (the runtime's are in settings.toml)\n"
          << "lang=" << (p.lang == Lang::En ? "en" : "es") << "\nfps=" << p.fps << "\nfps_counter=" << p.fpsCounter << "\nsustained=" << p.sustained << "\nkeep_on=" << p.keepOn
          << "\nlow_end=" << p.lowEnd << "\nlow_end_applied=" << p.lowEndApplied << "\nlow_end_linear_applied=" << p.lowEndLinearApplied << "\ncompat_renderer=" << p.compatRenderer << "\nscene_scale=" << p.sceneScale
          << "\ndiag_no_post=" << p.diagNoPost << "\ndiag_no_grade=" << p.diagNoGrade << "\ndiag_no_reflect=" << p.diagNoReflect
          << "\ndiag_no_shadow=" << p.diagNoShadow << "\ndiag_skip_lost=" << p.diagSkipLost << "\ndiag_robust=" << p.diagRobust
          << "\ndiag_no_occlusion=" << p.diagNoOcclusion
          << "\ntouch=" << p.touch << "\nsteer=" << steer[int(p.steer)] << "\ntilt_range=" << p.tiltRange
          << "\ntilt_deadzone=" << p.tiltDeadzone << "\ntilt_center=" << p.tiltCenter << "\nsteer_smooth=" << p.steerSmooth
          << "\nsteer_speed=" << p.steerSpeed << "\nopacity=" << p.opacity << "\nhaptics=" << p.haptics
          << "\nhide_with_pad=" << p.hideWithPad << "\nanalog_pedals=" << p.analogPedals << "\npad_style=" << p.padStyle
          << "\ndrag_camera=" << p.dragCamera << "\ncamera_speed=" << p.cameraSpeed << "\nprofile=" << p.profile
          << "\nlog_cap_mb=" << p.logCapMb << "\nlogs_kept=" << p.logsKept << "\nui_scale=" << p.uiScale
          << "\nlook_preset=" << p.lookPreset << "\ncontrast=" << p.contrast << "\nsaturation=" << p.saturation << "\ngamma=" << p.gamma
          << "\ntemperature=" << p.temperature << "\nsharp_pixels=" << p.sharpPixels << "\nps1=" << p.ps1 << "\nps1_lines=" << p.ps1Lines
          << "\nps1_bits=" << p.ps1Bits << "\nps1_dither=" << p.ps1Dither << "\nps1_scan=" << p.ps1Scan << "\nps1_wobble=" << p.ps1Wobble
          << "\nps1_affine=" << p.ps1Affine << "\ngame_shadows=" << p.gameShadows << "\ngame_reflections=" << p.gameReflections
          << "\ngame_motion_blur=" << p.gameMotionBlur << "\ngame_bloom=" << p.gameBloom << "\ngame_particles=" << p.gameParticles
          << "\ngame_world_detail=" << p.gameWorldDetail << "\ngame_car_reflections=" << p.gameCarReflections
          << "\ngame_road_reflection=" << p.gameRoadReflection << "\ngame_mirror=" << p.gameMirror
          << "\nlow_end_detail_applied=" << p.lowEndDetailApplied << "\n";
        for (int t = 0; t < kPadButtons; t++)
            if (p.padMap[t] != t)
                o << "pad_" << t << "=" << int(p.padMap[t]) << "\n";
        std::error_code ec;
        std::filesystem::create_directories(DataDir(), ec);
        const std::filesystem::path tmp = File().string() + ".tmp";
        {
            std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
            if (!(out << o.str()))
                return false;
        }
        std::filesystem::rename(tmp, File(), ec);
        if (ec)
            fprintf(stderr, "[port] saving %s: %s\n", File().string().c_str(), ec.message().c_str());
        return !ec;
    }
}
#endif
