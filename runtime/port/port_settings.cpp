// SPDX-License-Identifier: GPL-3.0-or-later
// nfsc-android: the port's options (port_settings.h), as key=value lines.
#ifdef __ANDROID__
#include "port_settings.h"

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
            else if (k == "profile") p.profile = v.empty() ? "default" : v;
            else if (k == "log_cap_mb") p.logCapMb = i;
            else if (k == "logs_kept") p.logsKept = i;
            else if (k == "ui_scale") p.uiScale = uint32_t(i);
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
          << "\ntouch=" << p.touch << "\nsteer=" << steer[int(p.steer)] << "\ntilt_range=" << p.tiltRange
          << "\ntilt_deadzone=" << p.tiltDeadzone << "\ntilt_center=" << p.tiltCenter << "\nsteer_smooth=" << p.steerSmooth
          << "\nsteer_speed=" << p.steerSpeed << "\nopacity=" << p.opacity << "\nhaptics=" << p.haptics
          << "\nhide_with_pad=" << p.hideWithPad << "\nanalog_pedals=" << p.analogPedals << "\nprofile=" << p.profile
          << "\nlog_cap_mb=" << p.logCapMb << "\nlogs_kept=" << p.logsKept << "\nui_scale=" << p.uiScale << "\n";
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
