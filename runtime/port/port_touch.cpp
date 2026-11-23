// SPDX-License-Identifier: GPL-3.0-or-later
// nfsc-android: the touch controls for racing and their editor (port_touch.h).
#ifdef __ANDROID__
#include "port_touch.h"
#include "port_jni.h"
#include "port_settings.h"
#include "port_theme.h"

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_internal.h>  // IM_PI
#include <ui/ui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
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
        };
        enum class Kind : uint8_t { Steer, Gas, Brake, Button };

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
                { "steer", Kind::Steer, "VOLANTE", "STEER", 0.16f, 0.70f, 1.0f, 0 },
                { "brake", Kind::Brake, "FRENO", "BRAKE", 0.745f, 0.74f, 1.0f, 0 },
                { "gas", Kind::Gas, "ACELERADOR", "GAS", 0.885f, 0.70f, 1.0f, 0 },
                { "nitro", Kind::Button, "NITRO", "NITRO", 0.885f, 0.33f, 1.0f, kA },
                { "speedbreaker", Kind::Button, "SPEED", "SPEED", 0.745f, 0.40f, 0.9f, kB },
                { "handbrake", Kind::Button, "F. MANO", "E-BRAKE", 0.615f, 0.80f, 0.9f, kX },
                { "lookback", Kind::Button, "ATRÁS", "LOOK", 0.055f, 0.34f, 0.75f, kY },
                { "camera", Kind::Button, "CÁMARA", "CAMERA", 0.945f, 0.10f, 0.7f, kBack },
                { "pause", Kind::Button, "PAUSA", "PAUSE", 0.50f, 0.08f, 0.7f, kStart },
                { "shiftup", Kind::Button, "CAMBIO +", "SHIFT +", 0.615f, 0.58f, 0.75f, kRB, false, false },
                { "shiftdown", Kind::Button, "CAMBIO -", "SHIFT -", 0.505f, 0.66f, 0.75f, kLB, false, false },
                { "combo", Kind::Button, "GAS+NITRO", "GAS+NITRO", 0.80f, 0.17f, 0.8f, kA, true, false },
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
        // The editor.
        bool s_editing = false;
        int s_selected = -1;
        SDL_FingerID s_dragFinger = 0;
        float s_dragDX = 0, s_dragDY = 0;
        ImVec2 s_barA, s_barB;       // the toolbar's rectangle (last frame)
        bool s_barBottom = false, s_profilesRow = false;
        std::vector<std::string> s_profileList;
        int s_profileIndex = 0;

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
                    if (c.gasToo)
                        gas = 1.0f;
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
        void DrawWheel(ImDrawList* d, const Control& c, float alpha, bool held)
        {
            const ImVec2 o(c.x * W(), c.y * H());
            const float r = Radius(c), s = S();
            const float angle = s_steerOut * 1.75f;  // about 100 degrees at full lock
            d->AddCircleFilled(o, r, Alpha(IM_COL32(10, 12, 16, 255), 0.55f * alpha), 64);
            d->AddCircle(o, r, Alpha(kSteelHi, 0.85f * alpha), 64, 5.0f * s);
            d->AddCircle(o, r - 7 * s, Alpha(kSteel, 0.8f * alpha), 64, 2.0f * s);
            // The lit arc: how far it is turned.
            if (std::fabs(s_steerOut) > 0.01f)
            {
                const float top = -IM_PI * 0.5f;
                d->PathArcTo(o, r + 6 * s, top, top + angle, 32);
                d->PathStroke(Alpha(std::fabs(s_steerOut) > 0.85f ? kHot : kNeon, alpha), 0, 6.0f * s);
            }
            // Three spokes and the top marker, turned.
            for (int k = 0; k < 3; k++)
            {
                const float a = angle + IM_PI * 0.5f + float(k) * IM_PI * 2.0f / 3.0f;
                const ImVec2 dir(std::cos(a), std::sin(a));
                d->AddLine(ImVec2(o.x + dir.x * r * 0.25f, o.y + dir.y * r * 0.25f), ImVec2(o.x + dir.x * (r - 8 * s), o.y + dir.y * (r - 8 * s)),
                    Alpha(kSteelHi, 0.75f * alpha), 6.0f * s);
            }
            const float ma = angle - IM_PI * 0.5f;
            d->AddCircleFilled(ImVec2(o.x + std::cos(ma) * (r - 3 * s), o.y + std::sin(ma) * (r - 3 * s)), 6 * s, Alpha(kHot, alpha));
            d->AddCircleFilled(o, r * 0.25f, Alpha(held ? kNeon : kPlateHi, alpha), 32);
            d->AddCircle(o, r * 0.25f, Alpha(kNeon, alpha), 32, 2.0f * s);
            if (held)
                Glow(d, ImVec2(o.x - r, o.y - r), ImVec2(o.x + r, o.y + r), kNeon, 10 * s);
        }

        void DrawArrows(ImDrawList* d, const Control& c, float alpha)
        {
            ImVec2 a, b;
            Rect(c, a, b);
            const float s = S(), mid = (a.x + b.x) * 0.5f, gap = 8 * s;
            for (int side = 0; side < 2; side++)
            {
                const bool held = side == 0 ? s_leftFinger != 0 : s_rightFinger != 0;
                const ImVec2 pa(side == 0 ? a.x : mid + gap, a.y), pb(side == 0 ? mid - gap : b.x, b.y);
                Plate(d, pa, pb, 12 * s, held, alpha);
                const float cx = (pa.x + pb.x) * 0.5f, cy = (pa.y + pb.y) * 0.5f, h = (pb.y - pa.y) * 0.28f, dir = side == 0 ? -1.0f : 1.0f;
                d->AddTriangleFilled(ImVec2(cx + dir * h, cy), ImVec2(cx - dir * h * 0.6f, cy - h), ImVec2(cx - dir * h * 0.6f, cy + h),
                    Alpha(held ? kNeon : kSteelHi, alpha));
            }
        }

        void DrawSlider(ImDrawList* d, const Control& c, float alpha, bool held)
        {
            ImVec2 a, b;
            Rect(c, a, b);
            const float s = S();
            Plate(d, a, b, 10 * s, held, alpha);
            const float cy = (a.y + b.y) * 0.5f, mid = (a.x + b.x) * 0.5f, half = (b.x - a.x) * 0.5f - 14 * s;
            d->AddLine(ImVec2(mid, a.y + 8 * s), ImVec2(mid, b.y - 8 * s), Alpha(kSteel, alpha), 2.0f * s);
            const float kx = mid + s_steerOut * half;
            d->AddRectFilled(ImVec2(std::min(mid, kx), cy - 5 * s), ImVec2(std::max(mid, kx), cy + 5 * s), Alpha(kNeon, 0.7f * alpha));
            Slant(d, ImVec2(kx - 14 * s, a.y + 6 * s), ImVec2(kx + 14 * s, b.y - 6 * s), 6 * s, Alpha(held ? kNeon : kSteelHi, alpha), 0);
        }

        void DrawPedal(ImDrawList* d, const Control& c, float alpha)
        {
            ImVec2 a, b;
            Rect(c, a, b);
            const float s = S();
            const bool gas = c.kind == Kind::Gas;
            const ImU32 lit = gas ? kNeon : kHot;
            Plate(d, a, b, 14 * s, c.held, alpha);
            // Grip ridges, then the depth as a fill from the bottom.
            for (int k = 1; k < 7; k++)
            {
                const float y = a.y + (b.y - a.y) * float(k) / 7.0f;
                d->AddLine(ImVec2(a.x + 10 * s, y), ImVec2(b.x - 10 * s, y - 6 * s), Alpha(kSteel, 0.45f * alpha), 3.0f * s);
            }
            if (c.held)
            {
                const float top = b.y - (b.y - a.y) * c.value;
                d->AddRectFilledMultiColor(ImVec2(a.x + 4 * s, top), ImVec2(b.x - 4 * s, b.y - 4 * s), Alpha(lit, 0.15f * alpha),
                    Alpha(lit, 0.15f * alpha), Alpha(lit, 0.55f * alpha), Alpha(lit, 0.55f * alpha));
                d->AddLine(ImVec2(a.x + 4 * s, top), ImVec2(b.x - 4 * s, top), Alpha(lit, alpha), 3.0f * s);
            }
            const char* t = Label(c);
            const ImVec2 te = TextExtent(13, t);
            Text(d, ImVec2((a.x + b.x - te.x) * 0.5f, b.y + 4 * s), 13, Alpha(c.held ? lit : kTextDim, alpha), t);
            Chevrons(d, ImVec2((a.x + b.x) * 0.5f - 9 * s, a.y + 12 * s), 16 * s, 1, Alpha(lit, alpha));
        }

        void DrawButton(ImDrawList* d, const Control& c, float alpha)
        {
            const ImVec2 o(c.x * W(), c.y * H());
            const float r = Radius(c), s = S();
            const ImU32 ring = c.id[0] == 'n' || c.gasToo ? kHot : kNeon;
            // An octagon with a steel rim; lit while held.
            ImVec2 p[8];
            for (int k = 0; k < 8; k++)
            {
                const float a = IM_PI / 8.0f + float(k) * IM_PI / 4.0f;
                p[k] = ImVec2(o.x + std::cos(a) * r, o.y + std::sin(a) * r);
            }
            d->AddConvexPolyFilled(p, 8, Alpha(c.held ? Alpha(ring, 0.45f) : IM_COL32(12, 14, 18, 170), alpha));
            d->AddPolyline(p, 8, Alpha(c.held ? ring : kSteelHi, alpha), ImDrawFlags_Closed, (c.held ? 3.0f : 2.0f) * s);
            if (c.held)
                Glow(d, ImVec2(o.x - r, o.y - r), ImVec2(o.x + r, o.y + r), ring, 9 * s);
            if (strcmp(c.id, "pause") == 0)
            {
                const float h = r * 0.42f, w = r * 0.16f;
                d->AddRectFilled(ImVec2(o.x - w * 2.2f, o.y - h), ImVec2(o.x - w * 0.6f, o.y + h), Alpha(kText, alpha));
                d->AddRectFilled(ImVec2(o.x + w * 0.6f, o.y - h), ImVec2(o.x + w * 2.2f, o.y + h), Alpha(kText, alpha));
                return;
            }
            const float pts = std::clamp(r / s * 0.30f, 10.0f, 20.0f);
            TextCentered(d, ImVec2(o.x - r, o.y - r), ImVec2(o.x + r, o.y + r), pts, Alpha(kText, alpha), Label(c));
        }

        void DrawControl(ImDrawList* d, const Control& c, float alpha)
        {
            switch (c.kind)
            {
            case Kind::Steer:
                if (P().steer == Steer::Wheel)
                    DrawWheel(d, c, alpha, c.held);
                else if (P().steer == Steer::Buttons)
                    DrawArrows(d, c, alpha);
                else if (P().steer == Steer::Slider)
                    DrawSlider(d, c, alpha, c.held);
                else
                {
                    // Tilt: a small gauge of the angle where the wheel would be.
                    const ImVec2 o(c.x * W(), c.y * H());
                    const float r = Radius(c) * 0.6f, s = S();
                    d->AddCircle(o, r, Alpha(kSteel, alpha), 48, 2.0f * s);
                    const float a = -IM_PI * 0.5f + s_steerOut * 1.2f;
                    d->AddLine(o, ImVec2(o.x + std::cos(a) * r, o.y + std::sin(a) * r), Alpha(kNeon, alpha), 4.0f * s);
                    TextCentered(d, ImVec2(o.x - r, o.y + r * 0.3f), ImVec2(o.x + r, o.y + r * 0.9f), 12, Alpha(kTextDim, alpha), L("INCLINAR", "TILT"));
                }
                break;
            case Kind::Gas:
            case Kind::Brake: DrawPedal(d, c, alpha); break;
            default: DrawButton(d, c, alpha); break;
            }
        }

        void DrawEditor()
        {
            ImDrawList* d = ImGui::GetBackgroundDrawList();
            const float s = S();
            d->AddRectFilled(ImVec2(0, 0), ImVec2(W(), H()), IM_COL32(4, 6, 9, 200));
            // A grid to line things up.
            for (float x = 0; x < W(); x += W() / 16.0f)
                d->AddLine(ImVec2(x, 0), ImVec2(x, H()), IM_COL32(0, 229, 255, 14));
            for (float y = 0; y < H(); y += H() / 9.0f)
                d->AddLine(ImVec2(0, y), ImVec2(W(), y), IM_COL32(0, 229, 255, 14));
            for (size_t i = 0; i < s_controls.size(); i++)
            {
                const Control& c = s_controls[i];
                DrawControl(d, c, (c.visible ? 1.0f : 0.3f) * std::max(c.alpha, 0.35f));
                ImVec2 a, b;
                Rect(c, a, b);
                const bool sel = int(i) == s_selected;
                d->AddRect(ImVec2(a.x - 4 * s, a.y - 4 * s), ImVec2(b.x + 4 * s, b.y + 4 * s), sel ? kNeon : Alpha(kSteel, 0.5f), 0, 0, sel ? 2.5f : 1.0f);
                if (!c.visible)
                    d->AddLine(a, b, Alpha(kHot, 0.8f), 2.0f * s);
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
            Text(ImGui::GetWindowDrawList(), ImVec2(ImGui::GetCursorScreenPos().x + 6 * s, ImGui::GetCursorScreenPos().y + 10 * s), 16, kText, title);
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + inner - 3 * bs.x - 12 * s);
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
                    if (!wanted || !c.visible || c.held || !Hit(c, px, py, 0.15f))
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
        for (const Control& c : s_controls)
            if (c.visible)
                DrawControl(d, c, P().opacity * c.alpha);
    }

    void Merge(uint16_t& buttons, float& lx, float&, float&, float&, float& lt, float& rt)
    {
        std::lock_guard lock(s_mutex);
        if (!P().touch || s_editing)
            return;
        buttons |= s_buttons;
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
