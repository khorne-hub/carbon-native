// SPDX-License-Identifier: GPL-3.0-or-later
// nfsc-android: the touch controls for racing and their editor (port_touch.h).
#ifdef __ANDROID__
#include <stdafx.h>
#include "port_touch.h"
#include "port_jni.h"
#include "port_settings.h"
#include "port_theme.h"

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_internal.h>  // IM_PI
#include <ui/ui.h>
#include <kernel/memory.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <mutex>
#include <sstream>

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
        enum class Kind : uint8_t { Steer, Gas, Brake, Button };
        // Which screen a control belongs to: the race's, the menus' (the game's front end, or its pause menu
        // during a race), or both.
        enum Layer : uint8_t { kRace = 0, kMenu = 1, kBoth = 2 };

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
            // Live.
            SDL_FingerID finger = 0;
            bool held = false;
            float value = 0;     // pedals: depth; steer: -1..1
            float startX = 0;    // the wheel: where the thumb landed
        };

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
                { "steer", Kind::Steer, "VOLANTE", "STEER", 0.16f, 0.70f, 1.0f, 0 },
                { "brake", Kind::Brake, "FRENO", "BRAKE", 0.745f, 0.74f, 1.0f, 0 },
                { "gas", Kind::Gas, "ACELERADOR", "GAS", 0.885f, 0.70f, 1.0f, 0 },
                { "nitro", Kind::Button, "NITRO", "NITRO", 0.885f, 0.33f, 1.0f, kB },
                { "speedbreaker", Kind::Button, "SPEED", "SPEED", 0.745f, 0.40f, 0.9f, kX },
                { "handbrake", Kind::Button, "F. MANO", "E-BRAKE", 0.615f, 0.80f, 0.9f, kA },
                { "lookback", Kind::Button, "ATRÁS", "LOOK", 0.055f, 0.34f, 0.75f, kLB },
                { "camera", Kind::Button, "CÁMARA", "CAMERA", 0.945f, 0.10f, 0.7f, kRB },
                { "pause", Kind::Button, "PAUSA", "PAUSE", 0.50f, 0.08f, 0.7f, kStart, false, true, 1.0f, kBoth },
                { "crew", Kind::Button, "EQUIPO", "CREW", 0.615f, 0.22f, 0.8f, kY },
                { "engage", Kind::Button, "EVENTO", "EVENT", 0.385f, 0.08f, 0.7f, kUp },
                { "map", Kind::Button, "MAPA", "MAP", 0.055f, 0.10f, 0.7f, kLeft },
                { "reset", Kind::Button, "REINICIAR", "RESET", 0.615f, 0.08f, 0.7f, kBack, false, false },
                { "shiftup", Kind::Button, "CAMBIO +", "SHIFT +", 0.615f, 0.58f, 0.75f, kRsUp, false, false },
                { "shiftdown", Kind::Button, "CAMBIO -", "SHIFT -", 0.505f, 0.66f, 0.75f, kRsDown, false, false },
                { "combo", Kind::Button, "GAS+NITRO", "GAS+NITRO", 0.80f, 0.17f, 0.8f, kB, true, false },
                // The menus (the game's own buttons there: the D-pad to move, A accept, B back, X / Y / LB / RB /
                // LT / RT what each screen's legend says).
                { "up", Kind::Button, "ARRIBA", "UP", 0.13f, 0.46f, 0.85f, kUp, false, true, 1.0f, kMenu },
                { "down", Kind::Button, "ABAJO", "DOWN", 0.13f, 0.80f, 0.85f, kDown, false, true, 1.0f, kMenu },
                { "left", Kind::Button, "IZQUIERDA", "LEFT", 0.055f, 0.63f, 0.85f, kLeft, false, true, 1.0f, kMenu },
                { "right", Kind::Button, "DERECHA", "RIGHT", 0.205f, 0.63f, 0.85f, kRight, false, true, 1.0f, kMenu },
                { "a", Kind::Button, "A", "A", 0.865f, 0.80f, 0.85f, kA, false, true, 1.0f, kMenu },
                { "b", Kind::Button, "B", "B", 0.945f, 0.63f, 0.85f, kB, false, true, 1.0f, kMenu },
                { "x", Kind::Button, "X", "X", 0.785f, 0.63f, 0.85f, kX, false, true, 1.0f, kMenu },
                { "y", Kind::Button, "Y", "Y", 0.865f, 0.46f, 0.85f, kY, false, true, 1.0f, kMenu },
                { "lt", Kind::Button, "LT", "LT", 0.055f, 0.10f, 0.7f, 0, false, true, 1.0f, kMenu },
                { "lb", Kind::Button, "LB", "LB", 0.165f, 0.10f, 0.7f, kLB, false, true, 1.0f, kMenu },
                { "rb", Kind::Button, "RB", "RB", 0.835f, 0.10f, 0.7f, kRB, false, true, 1.0f, kMenu },
                { "rt", Kind::Button, "RT", "RT", 0.945f, 0.10f, 0.7f, 0, false, true, 1.0f, kMenu },
                // Back to the race's controls (when the pause menu was closed with its own Resume).
                { "torace", Kind::Button, "A LA CARRERA", "TO THE RACE", 0.62f, 0.08f, 0.7f, 0, false, true, 1.0f, kMenu },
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
        ImVec2 s_barA, s_barB;       // the toolbar's rectangle (last frame)
        bool s_barBottom = false, s_profilesRow = false;
        std::vector<std::string> s_profileList;
        int s_profileIndex = 0;

        // The game's flow state (NFS: Carbon's GameFlowManager, 0x82C7B04C +32): 6 while racing (or driving in the
        // career's world), anything else in the front end and the loading screens.
        constexpr uint32_t kGameFlowState = 0x82C7B06C;
        bool s_pauseMenu = false;     // PAUSA pressed during a race: the menus' controls until the race's come back
        bool s_wasRacing = false;
        int s_editLayer = kRace;      // the layer the editor shows
        bool s_editing = false;

        bool Racing()
        {
            if (!g_memory.base)
                return false;
            uint32_t v;
            memcpy(&v, g_memory.base + kGameFlowState, 4);
            return __builtin_bswap32(v) == 6;
        }
        int ActiveLayer() { return s_editing ? s_editLayer : (Racing() && !s_pauseMenu) ? kRace : kMenu; }
        bool OnLayer(const Control& c)
        {
            const int l = ActiveLayer();
            if (c.layer != kBoth && c.layer != l)
                return false;
            if (!std::strcmp(c.id, "torace"))
                return s_editing || Racing();
            return true;
        }

        float W() { return ImGui::GetIO().DisplaySize.x; }
        float H() { return ImGui::GetIO().DisplaySize.y; }
        float Unit() { return std::min(H(), W() * 0.6f); }  // the controls' size unit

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
            const float cx = c.x * W(), cy = c.y * H(), r = Radius(c);
            if (c.kind == Kind::Gas || c.kind == Kind::Brake)
            {
                a = ImVec2(cx - r * 0.42f, cy - r);
                b = ImVec2(cx + r * 0.42f, cy + r);
            }
            else if (c.kind == Kind::Steer && P().steer == Steer::Slider)
            {
                a = ImVec2(cx - r * 1.5f, cy - r * 0.45f);
                b = ImVec2(cx + r * 1.5f, cy + r * 0.45f);
            }
            else if (c.kind == Kind::Steer && P().steer == Steer::Buttons)
            {
                a = ImVec2(cx - r * 1.35f, cy - r * 0.55f);
                b = ImVec2(cx + r * 1.35f, cy + r * 0.55f);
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

        float PedalDepth(const Control& c, float py)
        {
            if (!P().analogPedals)
                return 1.0f;
            ImVec2 a, b;
            Rect(c, a, b);
            // The lower 15% is already a fifth; the top is full.
            const float t = std::clamp((b.y - py) / (b.y - a.y), 0.0f, 1.0f);
            return std::clamp(0.2f + t * 0.95f, 0.0f, 1.0f);
        }

        void Recompute()  // s_mutex held
        {
            uint16_t buttons = 0;
            float gas = 0, brake = 0;
            bool any = false;
            for (const Control& c : s_controls)
            {
                if (!c.held)
                    continue;
                any = true;
                if (c.kind == Kind::Gas)
                    gas = std::max(gas, c.value);
                else if (c.kind == Kind::Brake)
                    brake = std::max(brake, c.value);
                else if (c.kind == Kind::Button)
                {
                    buttons |= c.bits;
                    if (c.gasToo || !std::strcmp(c.id, "rt"))
                        gas = 1.0f;
                    if (!std::strcmp(c.id, "lt"))
                        brake = 1.0f;
                }
            }
            s_buttons = buttons;
            s_gas = gas;
            s_brake = brake;
            s_any = any || s_steerHeld || P().steer == Steer::Tilt;
        }

        void Press(Control& c, SDL_FingerID f, float px, float py)
        {
            c.finger = f;
            c.held = true;
            if (c.kind == Kind::Gas || c.kind == Kind::Brake)
                c.value = PedalDepth(c, py);
            else if (c.kind == Kind::Steer)
            {
                c.startX = px;
                s_steerHeld = true;
            }
            if (c.kind == Kind::Button && P().haptics)
                jni::Vibrate(12);
            if (!std::strcmp(c.id, "torace"))
                s_pauseMenu = false;
            else if (!std::strcmp(c.id, "pause") && Racing())
                s_pauseMenu = !s_pauseMenu;  // Start pauses; again (the pause menu's own resume) gives the race back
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

        // --- The editor ---------------------------------------------------
        bool EditorEvent(const SDL_Event& e)
        {
            const float px = e.tfinger.x * W(), py = e.tfinger.y * H();
            const bool inBar = px >= s_barA.x && px <= s_barB.x && py >= s_barA.y && py <= s_barB.y;
            if (e.type == SDL_EVENT_FINGER_DOWN)
            {
                if (inBar)
                    return false;  // the toolbar is ImGui's
                for (int i = int(s_controls.size()) - 1; i >= 0; i--)
                    if (Hit(s_controls[i], px, py, 0.1f))
                    {
                        s_selected = i;
                        s_dragFinger = e.tfinger.fingerID;
                        s_dragDX = s_controls[i].x * W() - px;
                        s_dragDY = s_controls[i].y * H() - py;
                        return true;
                    }
                s_selected = -1;
                return true;
            }
            if (e.type == SDL_EVENT_FINGER_MOTION && s_dragFinger == e.tfinger.fingerID && s_selected >= 0)
            {
                Control& c = s_controls[s_selected];
                c.x = std::clamp((px + s_dragDX) / W(), 0.02f, 0.98f);
                c.y = std::clamp((py + s_dragDY) / H(), 0.03f, 0.97f);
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
            for (size_t i = 0; i < s_controls.size(); i++)
            {
                Fx& f = s_fx[i];
                const bool held = s_controls[i].held;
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

        // A button's icon (by its id), in a circle of radius r.
        void Icon(ImDrawList* d, const Control& c, ImVec2 o, float r, ImU32 col, float alpha)
        {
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
                NeonPolyline(d, box, 6, true, pal::NEON, (held ? 3.2f : 2.2f) * s, alpha, true);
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
            NeonPolyline(d, box, 6, true, pal::NEON, (held ? 2.8f : 2.2f) * s, alpha, true);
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
            // The depth, from the bottom up, and its edge.
            if (c.held)
            {
                const float top = b.y - (b.y - a.y) * c.value;
                d->PushClipRect(ImVec2(a.x, top), b, true);
                d->AddConvexPolyFilled(box, 6, pal::Alpha(lit, 0.10f * alpha));
                d->AddRectFilledMultiColor(ImVec2(a.x, top), b, pal::Alpha(lit, 0.08f * alpha), pal::Alpha(lit, 0.08f * alpha), pal::Alpha(lit, 0.40f * alpha),
                    pal::Alpha(lit, 0.40f * alpha));
                d->PopClipRect();
                NeonLine(d, ImVec2(a.x + 5 * s, top), ImVec2(b.x - 5 * s, top), lit, 2.4f * s, alpha, true);
            }
            // Grip ridges.
            for (int k = 1; k < 7; k++)
            {
                const float y = a.y + (b.y - a.y) * (0.24f + 0.68f * float(k) / 7.0f);
                d->AddLine(ImVec2(a.x + 12 * s, y), ImVec2(b.x - 12 * s, y - 5 * s), pal::Alpha(lit, 0.32f * alpha), 1.6f * s);
            }
            NeonPolyline(d, box, 6, true, lit, (2.2f + 0.8f * f.glow) * s, alpha, true);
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
                ImVec2 out[6] = { ImVec2(box[0].x, box[0].y - g), ImVec2(box[1].x + g, box[1].y - g), ImVec2(box[2].x + g, box[2].y), ImVec2(box[3].x, box[3].y + g),
                    ImVec2(box[4].x - g, box[4].y + g), ImVec2(box[5].x - g, box[5].y) };
                NeonPolyline(d, out, 6, true, lit, 2.0f * s, alpha * (1.0f - t) * 0.8f);
            }
        }

        void DrawButton(ImDrawList* d, const Control& c, float alpha)
        {
            const ImVec2 o(c.x * W(), c.y * H());
            const float r = Radius(c), s = S();
            const Fx& f = FxOf(c);
            const float g = f.glow;
            // A clear face, a lit ring with ticks, the icon; held: lit through.
            d->AddCircleFilled(o, r, pal::Alpha(pal::HALO, (0.15f - 0.05f * g) * alpha), 48);
            if (g > 0.01f)
            {
                d->AddCircleFilled(o, r, pal::Alpha(pal::NEON, 0.24f * g * alpha), 48);
                d->AddCircleFilled(o, r * 1.18f, pal::Alpha(pal::NEON, 0.06f * g * alpha), 48);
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

        void DrawEditor()
        {
            ImDrawList* d = ImGui::GetBackgroundDrawList();
            const float s = S(), t = Time();
            StepFx();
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
            // The toolbar: two rows, at the top or the bottom (⇅), hidden while a
            // control is dragged; the second row is the selected control's
            // buttons or, with Profiles, the profiles'.
            if (s_dragFinger)
            {
                s_barA = s_barB = ImVec2(-1, -1);
            }
            else
            {
            const float bw = std::min(W() - 24 * s, 760 * s);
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
            const ImVec2 bs((inner - 4 * 6 * s) / 5.0f, 40 * s);
            Control* sel = s_selected >= 0 ? &s_controls[s_selected] : nullptr;
            char title[96];
            snprintf(title, sizeof(title), "%s  ·  %s", L("EDITOR", "EDITOR"),
                s_profilesRow ? L("perfiles", "profiles") : sel ? Label(*sel) : L("tocá un control y arrastralo", "touch a control and drag it"));
            Hud(ImGui::GetWindowDrawList(), ImVec2(ImGui::GetCursorScreenPos().x + 8 * s, ImGui::GetCursorScreenPos().y + 10 * s), 16, kText, title, 0.4f, 0.08f);
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + inner - 4 * bs.x - 18 * s);
            if (Button(s_editLayer == kRace ? L("Ver: menús", "Show: menus") : L("Ver: carrera", "Show: race"), bs))
            {
                s_editLayer = s_editLayer == kRace ? kMenu : kRace;
                s_selected = -1;
            }
            ImGui::SameLine();
            if (Button(s_barBottom ? L("Barra arriba", "Bar up") : L("Barra abajo", "Bar down"), bs))
                s_barBottom = !s_barBottom;
            ImGui::SameLine();
            if (Button(s_profilesRow ? L("Controles", "Controls") : L("Perfiles", "Profiles"), bs))
                s_profilesRow = !s_profilesRow;
            ImGui::SameLine();
            if (Button(L("Listo##done", "Done##done"), bs, true))
                EndEdit();
            if (!s_profilesRow)
            {
                ImGui::BeginDisabled(!sel);
                if (Button(L("Tamaño -", "Size -"), bs) && sel)
                    sel->size = std::max(0.4f, sel->size - 0.1f);
                ImGui::SameLine();
                if (Button(L("Tamaño +", "Size +"), bs) && sel)
                    sel->size = std::min(2.5f, sel->size + 0.1f);
                ImGui::SameLine();
                if (Button(L("Opac. -", "Opac. -"), bs) && sel)
                    sel->alpha = std::max(0.1f, sel->alpha - 0.1f);
                ImGui::SameLine();
                if (Button(L("Opac. +", "Opac. +"), bs) && sel)
                    sel->alpha = std::min(1.0f, sel->alpha + 0.1f);
                ImGui::SameLine();
                if (Button(sel && !sel->visible ? L("Mostrar", "Show") : L("Ocultar", "Hide"), bs) && sel)
                    sel->visible = !sel->visible;
                ImGui::EndDisabled();
            }
            else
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
            s_barA = wa;
            s_barB = ImVec2(wa.x + ImGui::GetWindowSize().x, wa.y + ImGui::GetWindowSize().y);
            ImGui::End();
            ImGui::PopStyleVar(2);
            ImGui::PopStyleColor();
            }
            // A layout picked for import.
            std::string picked;
            if (jni::TakePickedText(jni::Pick::Layout, picked))
                ui::Toast(ImportText(picked) ? L("Controles importados", "Layout imported") : L("Ese archivo no es un perfil de controles", "That file isn't a controls layout"));
        }
    }

    void Init()
    {
        LoadProfile(P().profile);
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

    bool Visible() { return s_editing || Shown(); }

    void SetActive(bool on)
    {
        if (!on)
            ReleaseAll();
        s_active = on;
    }
    bool Editing() { return s_editing; }

    void BeginEdit()
    {
        ReleaseAll();
        s_editing = true;
        s_selected = -1;
        s_profileList.clear();
    }

    void EndEdit()
    {
        SaveProfile(P().profile);
        SavePrefs();
        s_editing = false;
        s_selected = -1;
        s_dragFinger = 0;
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
        Recompute();
    }

    bool ProcessEvent(const SDL_Event& e)
    {
        switch (e.type)
        {
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
            s_lastPad = SDL_GetTicks() + 1;
            return false;
        case SDL_EVENT_GAMEPAD_AXIS_MOTION:
            if (std::abs(int(e.gaxis.value)) > 16000)
                s_lastPad = SDL_GetTicks() + 1;
            return false;
        case SDL_EVENT_FINGER_DOWN:
        case SDL_EVENT_FINGER_MOTION:
        case SDL_EVENT_FINGER_UP:
        case SDL_EVENT_FINGER_CANCELED:
            break;
        default:
            return false;
        }
        if (s_editing)
            return EditorEvent(e);
        if (!P().touch || !s_active)
            return false;
        const float px = e.tfinger.x * W(), py = e.tfinger.y * H();
        const SDL_FingerID f = e.tfinger.fingerID;
        std::lock_guard lock(s_mutex);
        if (e.type == SDL_EVENT_FINGER_DOWN)
        {
            s_lastTouch = SDL_GetTicks() + 2;
            // Buttons first (they sit on top), then pedals, then steering.
            for (int pass = 0; pass < 3; pass++)
                for (Control& c : s_controls)
                {
                    const bool wanted = pass == 0 ? c.kind == Kind::Button : pass == 1 ? (c.kind == Kind::Gas || c.kind == Kind::Brake) : c.kind == Kind::Steer;
                    if (!wanted || !c.visible || !OnLayer(c) || c.held || !Hit(c, px, py, 0.15f))
                        continue;
                    if (c.kind == Kind::Steer && P().steer == Steer::Tilt)
                        continue;
                    Press(c, f, px, py);
                    if (c.kind == Kind::Steer)
                        SteerFrom(c, px, f);
                    Recompute();
                    return true;
                }
            return false;
        }
        for (Control& c : s_controls)
        {
            if (!c.held || c.finger != f)
                continue;
            if (e.type == SDL_EVENT_FINGER_MOTION)
            {
                if (c.kind == Kind::Gas || c.kind == Kind::Brake)
                    c.value = PedalDepth(c, py);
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
            else
            {
                c.held = false;
                c.finger = 0;
                c.value = 0;
                if (c.kind == Kind::Steer)
                {
                    s_steerHeld = false;
                    s_steerTarget = 0;
                    if (s_leftFinger == f) s_leftFinger = 0;
                    if (s_rightFinger == f) s_rightFinger = 0;
                }
            }
            Recompute();
            return true;
        }
        return false;
    }

    void Update(double dt)
    {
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
        std::lock_guard lock(s_mutex);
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
        Recompute();
    }

    void Draw()
    {
        if (s_editing)
        {
            DrawEditor();
            return;
        }
        if (!Shown())
            return;
        ImDrawList* d = ImGui::GetBackgroundDrawList();
        std::lock_guard lock(s_mutex);
        // A race started or ended: its controls, and the pause menu's mode off.
        if (const bool racing = Racing(); racing != s_wasRacing)
        {
            s_wasRacing = racing;
            s_pauseMenu = false;
        }
        StepFx();
        for (const Control& c : s_controls)
            if (c.visible && OnLayer(c))
                DrawControl(d, c, P().opacity * c.alpha);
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
        return o.str();
    }

    bool ImportText(const std::string& text)
    {
        if (text.rfind("# nfsc touch layout v1", 0) != 0)
            return false;
        std::istringstream in(text);
        std::string line;
        std::vector<Control> next = Defaults();
        int n = 0;
        while (std::getline(in, line))
        {
            std::istringstream l(line);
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
        std::lock_guard lock(s_mutex);
        s_controls = std::move(next);
        return true;
    }

    bool LoadProfile(const std::string& name)
    {
        std::ifstream in(DataDir() / ("touch_" + name + ".txt"));
        P().profile = name;
        if (!in)
        {
            std::lock_guard lock(s_mutex);
            s_controls = Defaults();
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
    }
}
#endif
