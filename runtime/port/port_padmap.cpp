// SPDX-License-Identifier: GPL-3.0-or-later
// nfsc-android: mapping any controller (port_padmap.h). After MHGU's runtime/padmap.c, with the 360 pad's buttons.
//
// SDL's names are by position ("a" the bottom face button), as the 360 pad's: the game's A is the bottom one. It starts
// with the player moving every stick and trigger once and letting go: a trigger rests at one end of its axis but a
// controller reports that only from its first movement, and what rests where has to be known to tell a press.
#ifdef __ANDROID__
#include "port_padmap.h"
#include "port_settings.h"

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>

namespace port::padmap
{
    namespace
    {
        constexpr uint64_t kWatchMs = 1500;  // the menu hasn't looked for this long: its page was left
        constexpr uint64_t kListMs = 500;
        constexpr int kPress = 14000;        // of 32768: an axis this far from rest
        constexpr int kReleased = 6000;
        constexpr int kMaxAxes = 32, kMaxHats = 8, kMaxButtons = 64;
        constexpr int kTriggerRest = 20000;  // an axis resting beyond this runs from one end to the other, as a trigger's

        struct StepDef { const char* field; const char* es; const char* en; };
        // The game's own default controls (Options > Controls, configuration 1) beside each.
        constexpr StepDef kSteps[] = {
            { "a", "A (abajo: freno de mano, aceptar)", "A (bottom: handbrake, accept)" },
            { "b", "B (derecha: nitro, volver)", "B (right: nitro, back)" },
            { "x", "X (izquierda: speedbreaker)", "X (left: speedbreaker)" },
            { "y", "Y (arriba: equipo)", "Y (top: crew)" },
            { "leftshoulder", "LB (mirar atrás)", "LB (look back)" },
            { "rightshoulder", "RB (cambiar la cámara)", "RB (change view)" },
            { "lefttrigger", "LT (freno, marcha atrás)", "LT (brake, reverse)" },
            { "righttrigger", "RT (acelerador)", "RT (gas)" },
            { "start", "START (pausa)", "START (pause)" },
            { "back", "BACK (reiniciar el auto)", "BACK (reset the car)" },
            { "dpup", "Cruceta arriba (entrar al evento)", "D-pad up (engage the event)" },
            { "dpdown", "Cruceta abajo", "D-pad down" },
            { "dpleft", "Cruceta izquierda (mapa)", "D-pad left (map)" },
            { "dpright", "Cruceta derecha", "D-pad right" },
            { "-lefty", "Stick izquierdo arriba", "Left stick up" },
            { "+lefty", "Stick izquierdo abajo", "Left stick down" },
            { "-leftx", "Stick izquierdo a la izquierda (doblar)", "Left stick left (steer)" },
            { "+leftx", "Stick izquierdo a la derecha (doblar)", "Left stick right (steer)" },
            { "leftstick", "Clic del stick izquierdo", "Left stick click" },
            { "-righty", "Stick derecho arriba (cambio +)", "Right stick up (shift up)" },
            { "+righty", "Stick derecho abajo (cambio -)", "Right stick down (shift down)" },
            { "-rightx", "Stick derecho a la izquierda (cámara)", "Right stick left (camera)" },
            { "+rightx", "Stick derecho a la derecha (cámara)", "Right stick right (camera)" },
            { "rightstick", "Clic del stick derecho", "Right stick click" },
        };
        constexpr int kStepCount = int(sizeof(kSteps) / sizeof(kSteps[0]));

        struct State
        {
            uint64_t watched = 0;  // Watch's last call
            std::vector<SDL_JoystickID> ids;
            std::vector<Pad> list;
            uint64_t nextList = 0;
            bool active = false;   // a controller is being mapped
            SDL_Joystick* joy = nullptr;
            int step = kRest;
            bool held = false;     // the last press has yet to be let go
            int naxes = 0, nhats = 0, nbuttons = 0;
            int16_t axisRest[kMaxAxes] = {};
            uint8_t hatRest[kMaxHats] = {};
            std::string input[kStepCount];
            bool imguiPadsOff = false;  // our menu's controller navigation left off while mapping
        } s;
        std::map<std::string, std::string> s_saved;   // GUID -> the player's mapping
        std::map<std::string, std::string> s_before;  // GUID -> SDL's own mapping before the player's (this session)

        std::filesystem::path File() { return DataDir() / "gamepad_mappings.txt"; }

        std::string Guid(SDL_GUID g)
        {
            char t[33];
            SDL_GUIDToString(g, t, sizeof(t));
            return t;
        }

        void WriteFile()
        {
            std::error_code ec;
            std::filesystem::create_directories(DataDir(), ec);
            const std::filesystem::path tmp = File().string() + ".tmp";
            {
                std::ofstream o(tmp, std::ios::trunc);
                for (const auto& [guid, line] : s_saved)
                    o << line << "\n";
                if (!o)
                {
                    fprintf(stderr, "[padmap] can't write %s\n", File().string().c_str());
                    return;
                }
            }
            std::filesystem::rename(tmp, File(), ec);
        }

        // A mapping now in effect: the game's pad and our menu open it again as a pad (a joystick SDL didn't know
        // becomes one: the same event as a controller plugged in).
        void Announce(SDL_JoystickID id)
        {
            SDL_Event e{};
            e.type = SDL_EVENT_GAMEPAD_ADDED;
            e.gdevice.which = id;
            SDL_PushEvent(&e);
        }

        void Snapshot()
        {
            for (int i = 0; i < s.naxes; i++)
                s.axisRest[i] = SDL_GetJoystickAxis(s.joy, i);
            for (int i = 0; i < s.nhats; i++)
                s.hatRest[i] = SDL_GetJoystickHat(s.joy, i);
        }

        bool AllReleased()
        {
            for (int i = 0; i < s.nbuttons; i++)
                if (SDL_GetJoystickButton(s.joy, i))
                    return false;
            for (int i = 0; i < s.nhats; i++)
                if (SDL_GetJoystickHat(s.joy, i) != s.hatRest[i])
                    return false;
            for (int i = 0; i < s.naxes; i++)
                if (std::abs(SDL_GetJoystickAxis(s.joy, i) - s.axisRest[i]) > kReleased)
                    return false;
            return true;
        }

        bool IsTrigger(int step) { return !strcmp(kSteps[step].field, "lefttrigger") || !strcmp(kSteps[step].field, "righttrigger"); }

        // What is pressed now, in a mapping's terms: b3, h0.1, +a2... (the axis farthest from rest, if nothing else).
        bool ReadInput(int step, std::string& out)
        {
            char t[16];
            for (int i = 0; i < s.nbuttons; i++)
                if (SDL_GetJoystickButton(s.joy, i))
                {
                    snprintf(t, sizeof(t), "b%d", i);
                    out = t;
                    return true;
                }
            static const uint8_t dirs[4] = { SDL_HAT_UP, SDL_HAT_RIGHT, SDL_HAT_DOWN, SDL_HAT_LEFT };
            for (int i = 0; i < s.nhats; i++)
            {
                const uint8_t v = SDL_GetJoystickHat(s.joy, i) & ~s.hatRest[i];
                for (uint8_t d : dirs)
                    if (v & d)
                    {
                        snprintf(t, sizeof(t), "h%d.%d", i, int(d));
                        out = t;
                        return true;
                    }
            }
            int best = -1, far = kPress;
            for (int i = 0; i < s.naxes; i++)
                if (const int d = std::abs(SDL_GetJoystickAxis(s.joy, i) - s.axisRest[i]); d > far)
                {
                    far = d;
                    best = i;
                }
            if (best < 0)
                return false;
            const int rest = s.axisRest[best], now = SDL_GetJoystickAxis(s.joy, best);
            if (IsTrigger(step) && rest < -kTriggerRest)
                snprintf(t, sizeof(t), "a%d", best);
            else if (IsTrigger(step) && rest > kTriggerRest)
                snprintf(t, sizeof(t), "a%d~", best);
            else
                snprintf(t, sizeof(t), "%ca%d", now > rest ? '+' : '-', best);
            out = t;
            return true;
        }

        bool Used(const std::string& in, int upto)  // (a press already taken: a noisy axis, a double press)
        {
            for (int i = 0; i < upto; i++)
                if (s.input[i] == in)
                    return true;
            return false;
        }

        void ImGuiPads(bool off)
        {
            if (off == s.imguiPadsOff || !ImGui::GetCurrentContext() || !ImGui::GetIO().BackendPlatformUserData)
                return;
            s.imguiPadsOff = off;
            if (off)
                ImGui_ImplSDL3_SetGamepadMode(ImGui_ImplSDL3_GamepadMode_Manual, nullptr, 0);
            else
                ImGui_ImplSDL3_SetGamepadMode(ImGui_ImplSDL3_GamepadMode_AutoFirst);
        }

        void Stop(const char* why)
        {
            if (s.joy)
            {
                fprintf(stderr, "[padmap] stopped: %s\n", why);
                SDL_CloseJoystick(s.joy);
            }
            s.joy = nullptr;
            s.active = false;
            s.held = false;
            ImGuiPads(false);
        }

        void Apply()
        {
            const std::string guid = Guid(SDL_GetJoystickGUID(s.joy));
            std::string name = SDL_GetJoystickName(s.joy) ? SDL_GetJoystickName(s.joy) : "Controller";
            for (char& c : name)
                if (c == ',' || c == '\r' || c == '\n')
                    c = ' ';
            std::string line = guid + "," + name + ",";
            for (int i = 0; i < kStepCount; i++)
                if (!s.input[i].empty())
                    line += std::string(kSteps[i].field) + ":" + s.input[i] + ",";
            line += std::string("platform:") + SDL_GetPlatform() + ",";
            if (!s_before.count(guid))
            {
                char* was = SDL_GetGamepadMappingForGUID(SDL_GetJoystickGUID(s.joy));
                s_before[guid] = was ? was : "";
                SDL_free(was);
            }
            const int r = SDL_AddGamepadMapping(line.c_str());
            fprintf(stderr, "[padmap] %s: %s (%s)\n", name.c_str(), line.c_str(), r < 0 ? SDL_GetError() : "in use");
            if (r < 0)
                return;
            s_saved[guid] = line;
            WriteFile();
            Announce(SDL_GetJoystickID(s.joy));
        }

        void RefreshList()
        {
            int n = 0;
            SDL_JoystickID* ids = SDL_GetJoysticks(&n);
            s.ids.clear();
            s.list.clear();
            for (int i = 0; ids && i < n && int(s.ids.size()) < 8; i++)
            {
                const char* name = SDL_GetJoystickNameForID(ids[i]);
                // (not controllers, though Android lists them; tests, NFSC_PADMAP_VIRTUAL=1: the runtime's virtual pad,
                // NFSMW_VIRTUAL_PAD, listed too)
                static const bool virtualToo = [] { const char* v = std::getenv("NFSC_PADMAP_VIRTUAL"); return v && v[0] == '1'; }();
                static const char* const kNotPads[] = { "qwerty", "virtual", "gpio", "keypad", "consumer control" };
                bool skip = false;
                for (const char* k : kNotPads)
                    skip |= name && SDL_strcasestr(name, k) != nullptr && !(virtualToo && !strcmp(k, "virtual") && SDL_strcasestr(name, "SpeedBreaker"));
                if (skip)
                    continue;
                s.ids.push_back(ids[i]);
                Pad p;
                p.name = name ? name : "?";
                p.custom = s_saved.count(Guid(SDL_GetJoystickGUIDForID(ids[i]))) != 0;
                p.inUse = SDL_IsGamepad(ids[i]);
                s.list.push_back(p);
            }
            SDL_free(ids);
        }
    }

    void Init()
    {
        std::ifstream in(File());
        std::string l;
        int n = 0;
        while (std::getline(in, l))
        {
            if (!l.empty() && l.back() == '\r')
                l.pop_back();
            const size_t comma = l.find(',');
            if (comma == std::string::npos || comma != 32)
                continue;
            const std::string guid = l.substr(0, comma);
            if (!s_before.count(guid))
            {
                char* was = SDL_GetGamepadMappingForGUID(SDL_StringToGUID(guid.c_str()));
                s_before[guid] = was ? was : "";
                SDL_free(was);
            }
            if (SDL_AddGamepadMapping(l.c_str()) < 0)
                continue;
            s_saved[guid] = l;
            n++;
        }
        if (n)
        {
            fprintf(stderr, "[padmap] %d mapped controller(s)\n", n);
            // A controller already connected (the game's pad opens before this): read with its mapping from now.
            int count = 0;
            SDL_JoystickID* ids = SDL_GetJoysticks(&count);
            for (int i = 0; ids && i < count; i++)
                if (s_saved.count(Guid(SDL_GetJoystickGUIDForID(ids[i]))))
                    Announce(ids[i]);
            SDL_free(ids);
        }
    }

    void Poll()
    {
        const uint64_t now = SDL_GetTicks();
        const bool watched = s.watched && now - s.watched < kWatchMs;
        if (watched && now >= s.nextList)
        {
            RefreshList();
            s.nextList = now + kListMs;
        }
        if (s.joy && (!watched || !SDL_JoystickConnected(s.joy)))
            Stop(!watched ? "the menu's page was left" : "the controller is gone");
        if (!s.joy || s.step < 0 || s.step >= kStepCount)
            return;
        if (s.held)
        {
            if (AllReleased())
                s.held = false;
            return;
        }
        std::string in;
        if (ReadInput(s.step, in))
        {
            if (!Used(in, s.step))
            {
                fprintf(stderr, "[padmap] %s: %s\n", kSteps[s.step].field, in.c_str());
                s.input[s.step++] = in;
            }
            s.held = true;
        }
    }

    bool Active() { return s.active; }
    void Watch() { s.watched = SDL_GetTicks(); }

    std::vector<Pad> List()
    {
        Watch();
        if (s.list.empty() && SDL_GetTicks() >= s.nextList)
        {
            RefreshList();
            s.nextList = SDL_GetTicks() + kListMs;
        }
        return s.list;
    }

    void Begin(int index)
    {
        Stop("another one");
        Watch();
        if (index < 0 || index >= int(s.ids.size()))
            return;
        SDL_Joystick* j = SDL_OpenJoystick(s.ids[index]);
        if (!j)
        {
            fprintf(stderr, "[padmap] %s can't be opened: %s\n", s.list[index].name.c_str(), SDL_GetError());
            return;
        }
        s.joy = j;
        s.active = true;
        s.step = kRest;
        s.held = false;
        s.naxes = std::clamp(SDL_GetNumJoystickAxes(j), 0, kMaxAxes);
        s.nhats = std::clamp(SDL_GetNumJoystickHats(j), 0, kMaxHats);
        s.nbuttons = std::clamp(SDL_GetNumJoystickButtons(j), 0, kMaxButtons);
        for (std::string& i : s.input)
            i.clear();
        ImGuiPads(true);
        fprintf(stderr, "[padmap] mapping %s: %d axes, %d hats, %d buttons\n", s.list[index].name.c_str(), s.naxes, s.nhats, s.nbuttons);
    }

    int Step() { return s.step; }
    int Steps() { return kStepCount; }
    const char* StepTitle(int step) { return step >= 0 && step < kStepCount ? L(kSteps[step].es, kSteps[step].en) : ""; }

    void Continue()
    {
        if (s.joy && s.step == kRest)
        {
            Snapshot();
            s.step = 0;
            s.held = false;
        }
    }

    void Skip()
    {
        if (s.joy && s.step >= 0 && s.step < kStepCount)
        {
            s.input[s.step++].clear();
            s.held = false;
        }
    }

    void Back()
    {
        if (s.joy && s.step > 0)
        {
            s.input[--s.step].clear();
            s.held = true;
        }
    }

    void Save()
    {
        if (!s.joy)
            return;
        Apply();
        Stop("saved");
        s.nextList = 0;
    }

    void Cancel() { Stop("cancelled"); }

    bool Forget(int index)
    {
        if (index < 0 || index >= int(s.ids.size()))
            return false;
        const std::string guid = Guid(SDL_GetJoystickGUIDForID(s.ids[index]));
        s_saved.erase(guid);
        WriteFile();
        s.nextList = 0;
        auto it = s_before.find(guid);
        const bool now = it != s_before.end() && !it->second.empty() && SDL_AddGamepadMapping(it->second.c_str()) >= 0;
        fprintf(stderr, "[padmap] %s forgotten: %s\n", guid.c_str(), now ? "SDL's own mapping again" : "as SDL reads it from the next start");
        if (now)
            Announce(s.ids[index]);
        return now;
    }
}
#endif
