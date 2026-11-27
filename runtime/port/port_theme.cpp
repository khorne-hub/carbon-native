// SPDX-License-Identifier: GPL-3.0-or-later
// nfsc-android: our neon look (port_theme.h).
#ifdef __ANDROID__
#include "port_theme.h"
#include "port_jni.h"
#include "port_settings.h"
#include "port_adpf.h"
#include "port_touch.h"

#include <SDL3/SDL.h>
#include <imgui_internal.h>
#include <ui/ui.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <thread>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>

namespace port::theme
{
    using namespace port::pal;

    namespace
    {
        const char* s_help = nullptr;
        constexpr float kRowH = 52.0f;
        constexpr float kSqueeze = 0.84f;  // HUD lettering: Roboto drawn this narrow
        std::unordered_map<ImGuiID, float> s_anim;
        double s_lastPad = -1.0, s_lastPointer = 0.0;

        bool NavLeft() { return ImGui::IsKeyPressed(ImGuiKey_GamepadDpadLeft) || ImGui::IsKeyPressed(ImGuiKey_LeftArrow) || ImGui::IsKeyPressed(ImGuiKey_GamepadLStickLeft); }

        // --- A finger in our menus (SDL makes the first finger the mouse) ---------------------------------
        // Android's own rules for lists and buttons: only a clean tap acts - the finger let go within the touch slop
        // (8 dp) of where it landed, nothing scrolled under it, no other finger came down, and the list wasn't
        // gliding as it landed (that touch only stops it). Past the slop the gesture is decided once: clearly
        // sideways (16 dp within ~30 degrees) is a slider's when it set off on its bar; up or down past the slop
        // (30 degrees or steeper) moves the list. Before (2026-11-25), a
        // diagonal stroke over a slider's bar moved it, a tap on a gliding list didn't stop it and pressed the row
        // that slid under the finger, and the slop was 10 pixels (5.7 dp on these phones).
        struct Press
        {
            bool on = false;         // a press of the pointer this frame (down, or let go this frame)
            bool fresh = false;      // it began this frame
            bool touch = false;      // a finger's (not a mouse's)
            double at = -1.0;        // when it landed (ImGui's time)
            ImVec2 from{};           // where it landed
            float far = 0.0f;        // the farthest it got from there (points)
            int axis = 0;            // 0 not yet, 1 sideways, 2 up or down
            bool caught = false;     // it landed on a gliding list: it only stops it
            bool scrolled = false;   // a list moved under it
            int fingers = 1;         // the most fingers on the screen during it
        };
        Press s_press;
        int s_pressFrame = -1;
        bool s_catchNext = false;    // a finger landed on a gliding list before ImGui got its press (ui.cpp holds it a moment)
        float s_glide = 0.0f;        // the list's glide, points per second down the list (0: still)

        float Slop() { return std::max(8.0f * Dp(), 6.0f * S()); }

        Press& Track()
        {
            const int frame = ImGui::GetFrameCount();
            if (frame == s_pressFrame)
                return s_press;
            s_pressFrame = frame;
            const ImGuiIO& io = ImGui::GetIO();
            s_press.fresh = false;
            if ((io.MouseDown[0] || io.MouseReleased[0]) && io.MouseClickedTime[0] != s_press.at)
            {
                s_press = {};
                s_press.on = s_press.fresh = true;
                s_press.at = io.MouseClickedTime[0];
                s_press.touch = io.MouseSource == ImGuiMouseSource_TouchScreen;
                s_press.from = io.MouseClickedPos[0];
                s_press.caught = s_catchNext || s_glide != 0.0f;
                s_catchNext = false;
            }
            else if (!io.MouseDown[0] && !io.MouseReleased[0])
                s_press.on = false;
            if (s_press.on)
            {
                const float dx = io.MousePos.x - s_press.from.x, dy = io.MousePos.y - s_press.from.y;
                s_press.far = std::max(s_press.far, std::sqrt(dx * dx + dy * dy));
                // Up or down as soon as the finger is past the slop that way at 30 degrees or steeper; sideways only
                // once it has gone twice that far within ~30 degrees (a thumb's stroke often sets off sideways and
                // curves up: the list wins it, the slider under it stays).
                const float ax = std::fabs(dx), ay = std::fabs(dy);
                if (!s_press.axis && ay > Slop() && ay * 1.7f >= ax)
                    s_press.axis = 2;
                else if (!s_press.axis && ax > 2.0f * Slop() && ax > 1.7f * ay)
                    s_press.axis = 1;
                else if (!s_press.axis && s_press.far > 3.0f * Slop())
                    s_press.axis = ax > 1.7f * ay ? 1 : 2;
                if (s_press.touch)
                    s_press.fingers = std::max({ s_press.fingers, ui::FingersDown(), ui::FingersThisTouch() });
            }
            if (!io.MouseDown[0] && ui::FingersDown() == 0)
                s_catchNext = false;  // (a press dropped for a second finger never came)
            return s_press;
        }

        // The press is still a tap: no slide, no scroll, no other finger, not the touch that stopped a glide.
        bool Clean()
        {
            const Press& p = Track();
            return p.far <= Slop() && !p.axis && !p.caught && !p.scrolled && p.fingers <= 1;
        }

        bool Finger();
        // An item held down by a mouse that can still be a click, or by a controller (its press flash, its light). A
        // finger's holds nothing lit (Finger).
        bool Held(bool active) { return active && (!Track().on || (Clean() && !Track().touch)); }
        // Focused, and lit for it: by a controller or the keys, not by a finger (ImGui focuses what a finger presses,
        // so the row a slide set off on lit up as the list scrolled).
        // (Finger first, every time: it also hides ImGui's nav cursor, and must run each frame a row is drawn - with no
        // row focused, after a slide had scrolled the list, it wasn't, and the cursor's frame round the list stayed.)
        bool Lit(bool focused) { return !Finger() && focused; }
        // Lit: focused as above, held as above, or under a mouse (a finger has no hover: the row it scrolled by and let
        // go over isn't lit).
        bool Hot(bool hovered, bool focused, bool active)
        {
            return Lit(focused) || Held(active) || (hovered && ImGui::GetIO().MouseSource != ImGuiMouseSource_TouchScreen);
        }
        // A finger's clean tap on a control acted: the control and its row light up and fade (the only light a finger
        // gives), as a controller's press flashes.
        void Flash(ImGuiID id, bool acted)
        {
            if (acted && Finger())
            {
                Kick(id);
                Kick(id + 1);
            }
        }

        // The touch log: what a press did to a control, and why.
        void LogPress(const char* what, const char* label)
        {
            const Press& p = Track();
            fprintf(stderr, "[menu] %s: %.*s (moved %.1f dp, %.0f ms%s%s%s%s)\n", what, int(strcspn(label, "#")), label, p.far / Dp(),
                (ImGui::GetTime() - p.at) * 1000.0, p.caught ? ", it stopped a glide" : "", p.scrolled ? ", the list scrolled" : "",
                p.axis == 1 ? ", sideways" : p.axis == 2 ? ", up or down" : "", p.fingers > 1 ? ", another finger" : "");
        }

        // An item's press: on letting go, a clean tap only (a pad's A or a key always).
        bool Tapped(bool pressed, const char* label)
        {
            if (!pressed || !ImGui::GetIO().MouseReleased[0])
                return pressed;
            const bool tap = Clean();
            LogPress(tap ? "tap" : "not a tap", label);
            return tap;
        }

        // The part of a row a finger acts on: its control (the switch, the value between its arrows, the slider's bar,
        // the action's button), as tall as the row and at least 48 dp wide, from where it begins to the row's right
        // end. The name and the rest of the row only pick the row (its light and its help line) and change nothing:
        // the owner's call, 2026-11-25 (a finger scrolling by the names changed options).
        bool InArea(ImVec2 p, ImVec2 ca, ImVec2 cb)
        {
            ca.x = std::min(ca.x, cb.x - 48.0f * Dp());
            return p.x >= ca.x && p.x <= cb.x && p.y >= ca.y && p.y <= cb.y;
        }
        // The press landed on the control (a pad's or a key's: yes).
        bool PressOnControl(ImVec2 ca, ImVec2 cb) { return !Track().on || InArea(ImGui::GetIO().MouseClickedPos[0], ca, cb); }
        // A row's press: a clean tap that landed and let go on its control (a pad's A or a key: always).
        bool TappedOn(bool pressed, const char* label, ImVec2 ca, ImVec2 cb)
        {
            const ImGuiIO& io = ImGui::GetIO();
            if (!pressed || !io.MouseReleased[0])
                return pressed;
            if (!Clean())
            {
                LogPress("not a tap", label);
                return false;
            }
            if (!InArea(io.MouseClickedPos[0], ca, cb) || !InArea(io.MousePos, ca, cb))
            {
                LogPress("a tap on its name, not its control (only its help)", label);
                return false;
            }
            LogPress("tap", label);
            return true;
        }

        // A focus the pointer gave a row it then scrolled or slid off (ImGui focuses what is pressed) goes: no row stays
        // lit, no help line, for a touch that only moved the list.
        void DropScrolledFocus()
        {
            const Press& p = Track();
            if (p.on && p.touch && ImGui::GetIO().MouseReleased[0] && !Clean())
                ImGui::GetCurrentContext()->NavId = 0;
        }

        bool NavRight() { return ImGui::IsKeyPressed(ImGuiKey_GamepadDpadRight) || ImGui::IsKeyPressed(ImGuiKey_RightArrow) || ImGui::IsKeyPressed(ImGuiKey_GamepadLStickRight); }

        void NoteHelp(const char* help)
        {
            // (A finger's: the row it tapped, its name or its control, once it has let go; not one a slide set off on.)
            const bool picked = ImGui::IsItemFocused() && (!Finger() || !Track().on);
            if (help && (picked || Hot(ImGui::IsItemHovered(), false, ImGui::IsItemActive())))
                s_help = help;
        }

        float AlphaOf(ImU32 c) { return float((c >> IM_COL32_A_SHIFT) & 0xFF) / 255.0f; }

        const char* LabelEnd(const char* text)
        {
            const char* e = strstr(text, "##");
            return e ? e : text + strlen(text);
        }

        // The focus pulse: steady with a finger, breathing with a controller.
        float Pulse() { return PadNav() ? 0.78f + 0.22f * std::sin(Time() * 4.2f) : 1.0f; }

        void HudRun(ImDrawList* d, ImFont* f, float size, ImVec2 pos, ImU32 col, const char* text, const char* end, float track)
        {
            float x = pos.x;
            for (const char* p = text; p < end;)
            {
                unsigned int c = 0;
                const int len = ImTextCharFromUtf8(&c, p, end);
                if (len <= 0)
                    break;
                const float adv = f->CalcTextSizeA(size, FLT_MAX, 0.0f, p, p + len).x;
                if (c != ' ')
                {
                    const int v0 = d->VtxBuffer.Size;
                    d->AddText(f, size, ImVec2(x, pos.y), col, p, p + len);
                    for (int i = v0; i < d->VtxBuffer.Size; i++)
                        d->VtxBuffer[i].pos.x = x + (d->VtxBuffer[i].pos.x - x) * kSqueeze;
                }
                x += adv * kSqueeze + size * track;
                p += len;
            }
        }

        // A chamfered box (top-left and bottom-right corners cut).
        void Chamfer(ImVec2 a, ImVec2 b, float cut, ImVec2 out[6])
        {
            out[0] = ImVec2(a.x + cut, a.y);
            out[1] = ImVec2(b.x, a.y);
            out[2] = ImVec2(b.x, b.y - cut);
            out[3] = ImVec2(b.x - cut, b.y);
            out[4] = ImVec2(a.x, b.y);
            out[5] = ImVec2(a.x, a.y + cut);
        }

        // A row's plate: lit from the left while focused, a flash while pressed.
        void RowPlate(ImDrawList* d, ImVec2 a, ImVec2 b, float focus, float press)
        {
            const float s = S();
            d->AddRectFilled(a, b, Alpha(PANEL, 0.5f));
            if (focus > 0.01f)
            {
                const float k = focus * Pulse();
                d->AddRectFilledMultiColor(a, b, Alpha(NEON, 0.15f * focus), Alpha(NEON, 0.015f * focus), Alpha(NEON, 0.015f * focus),
                    Alpha(NEON, 0.15f * focus));
                const float cy = (a.y + b.y) * 0.5f, hh = (b.y - a.y) * 0.5f * focus;
                d->AddRectFilled(ImVec2(a.x, cy - hh), ImVec2(a.x + 3.5f * s, cy + hh), Alpha(NEON, k));
                Glow(d, ImVec2(a.x, cy - hh), ImVec2(a.x + 3.5f * s, cy + hh), Alpha(NEON, k), 8 * s);
                Brackets(d, ImVec2(a.x + 1, a.y + 1), ImVec2(b.x - 1, b.y - 1), 10 * s * focus, Alpha(NEON, 0.85f * k), 1.5f * s);
            }
            if (press > 0.01f)
                d->AddRectFilled(a, b, Alpha(NEON, 0.16f * press));
            d->AddLine(ImVec2(a.x, b.y - 1), ImVec2(b.x, b.y - 1), focus > 0.5f ? Alpha(NEON, 0.45f) : Alpha(LINE, 0.75f), 1.0f);
        }

        void RowLabel(ImDrawList* d, ImVec2 a, float h, const char* label, bool off)
        {
            const float s = S();
            Text(d, ImVec2(a.x + 20 * s, a.y + (h - TextExtent(18, label).y) * 0.5f), 18, off ? TEXT_OFF : TEXT, label);
        }

        bool ChoiceImpl(const char* label, int* index, const char* const* items, int count, const char* help, bool pending)
        {
            const float s = S();
            const float w = ImGui::GetContentRegionAvail().x, h = kRowH * s;
            ImGui::PushID(label);
            const ImVec2 a = ImGui::GetCursorScreenPos();
            const ImVec2 b(a.x + w, a.y + h);
            // The value between arrows, right-aligned: the control.
            const float boxW = std::min(300 * s, w * 0.46f), arrowW = 40 * s;
            const ImVec2 va(b.x - boxW - 10 * s, a.y + 8 * s), vb(b.x - 10 * s, b.y - 8 * s);
            const ImVec2 ca(va.x - 6 * s, a.y), cb = b;
            const bool clicked = TappedOn(ImGui::InvisibleButton("##c", ImVec2(w, h)), label, ca, cb);
            const ImGuiID id = ImGui::GetItemID();
            Flash(id, clicked);
            const bool onCtl = Held(ImGui::IsItemActive()) && PressOnControl(ca, cb);
            const bool focused = ImGui::IsItemFocused(), hot = Lit(focused) || onCtl || Hot(ImGui::IsItemHovered(), false, false);
            const bool off = Disabled();
            NoteHelp(help);
            ImGui::PopID();
            ImDrawList* d = ImGui::GetWindowDrawList();
            const float focus = Anim(id, hot && !off ? 1.0f : 0.0f), press = Anim(id + 1, onCtl ? 1.0f : 0.0f, 20.0f);
            RowPlate(d, a, b, focus, 0.0f);
            RowLabel(d, a, h, label, off);
            if (pending)
                Badge(d, ImVec2(a.x + 32 * s + TextExtent(18, label).x, a.y + (h - 20 * s) * 0.5f), L("CON EL JUEGO", "NEEDS THE GAME"),
                    off ? TEXT_OFF : AMBER);
            int changed = 0;
            if (clicked)
            {
                // (A finger: its arrow; a pad's A or a key: the next one.)
                const float mx = ImGui::GetIO().MousePos.x;
                changed = ImGui::GetIO().MouseReleased[0] && mx < va.x + arrowW ? -1 : 1;
                if (ImGui::GetIO().MouseReleased[0] && count > 0 && *index >= 0 && *index < count)
                    fprintf(stderr, "[menu]   %.*s: %s -> %s\n", int(strcspn(label, "#")), label, items[*index], items[(*index + changed + count) % count]);
            }
            if (focused && NavLeft())
                changed = -1;
            if (focused && NavRight())
                changed = 1;
            if (changed && count > 0)
            {
                *index = (*index + changed + count) % count;
                Kick(id + (changed < 0 ? 2 : 3));
            }
            const float flashL = Anim(id + 2, 0.0f, 9.0f), flashR = Anim(id + 3, 0.0f, 9.0f);
            ImVec2 box[6];
            Chamfer(va, vb, 7 * s, box);
            d->AddConvexPolyFilled(box, 6, WELL);
            if (flashL + flashR > 0.01f)
                d->AddConvexPolyFilled(box, 6, Alpha(NEON, 0.22f * std::max(flashL, flashR)));
            if (press > 0.01f)
                d->AddConvexPolyFilled(box, 6, Alpha(NEON, 0.16f * press));
            // (The control is what a finger acts on: its edge in neon even unlit.)
            if (focus > 0.05f)
                NeonPolyline(d, box, 6, true, NEON, 1.3f * s, std::max(focus * Pulse(), 0.5f));
            else
                d->AddPolyline(box, 6, off ? Alpha(LINE, 0.5f) : Alpha(NEON, 0.5f), ImDrawFlags_Closed, 1.1f * s);
            const ImU32 arrow = off ? TEXT_OFF : Mix(TEXT_DIM, NEON, std::max(focus, 0.55f));
            const float cy = (va.y + vb.y) * 0.5f, ah = 7.5f * s;
            const float lx = va.x + 24 * s - 4 * s * flashL, rx = vb.x - 24 * s + 4 * s * flashR;
            const ImVec2 left[3] = { ImVec2(lx + 4 * s, cy - ah), ImVec2(lx - 4 * s, cy), ImVec2(lx + 4 * s, cy + ah) };
            const ImVec2 right[3] = { ImVec2(rx - 4 * s, cy - ah), ImVec2(rx + 4 * s, cy), ImVec2(rx - 4 * s, cy + ah) };
            d->AddPolyline(left, 3, arrow, 0, 2.2f * s);
            d->AddPolyline(right, 3, arrow, 0, 2.2f * s);
            if (count > 0 && *index >= 0 && *index < count)
                HudCentered(d, ImVec2(va.x + arrowW, va.y - 1 * s), ImVec2(vb.x - arrowW, vb.y - 3 * s), 17, off ? TEXT_OFF : TEXT, items[*index], 0.0f, 0.04f);
            // Position pips under the value.
            if (count > 1 && count <= 12)
            {
                const float pw = 9 * s, gap = 3 * s, total = float(count) * pw + float(count - 1) * gap;
                float x = (va.x + vb.x - total) * 0.5f;
                for (int i = 0; i < count; i++, x += pw + gap)
                    d->AddRectFilled(ImVec2(x, vb.y - 5 * s), ImVec2(x + pw, vb.y - 3 * s),
                        i == *index ? (off ? TEXT_OFF : NEON) : Alpha(LINE, 0.9f));
            }
            return changed != 0;
        }
    }

    ImU32 Alpha(ImU32 c, float a) { return pal::Alpha(c, a); }

    float S()
    {
        const ImVec2 size = ImGui::GetIO().DisplaySize;
        const float h = std::min(size.y, size.x * 0.75f);
        return std::max(h / 720.0f, 0.5f) * float(P().uiScale) / 100.0f;
    }

    float TextSize(float pts) { return std::round(pts * S()); }

    float Time() { return float(ImGui::GetTime()); }

    float Anim(ImGuiID id, float target, float speed)
    {
        auto it = s_anim.find(id);
        if (it == s_anim.end())
            it = s_anim.emplace(id, target).first;  // a new item starts where it should be
        const float dt = std::min(ImGui::GetIO().DeltaTime, 0.1f);
        it->second += (target - it->second) * (1.0f - std::exp(-speed * dt));
        if (std::fabs(target - it->second) < 0.002f)
            it->second = target;
        return it->second;
    }

    void Kick(ImGuiID id, float value) { s_anim[id] = value; }

    bool Disabled() { return (ImGui::GetCurrentContext()->CurrentItemFlags & ImGuiItemFlags_Disabled) != 0; }

    bool PadNav()
    {
        const double now = ImGui::GetTime();
        static int lastFrame = -1;
        if (ImGui::GetFrameCount() != lastFrame)
        {
            lastFrame = ImGui::GetFrameCount();
            for (int k = ImGuiKey_GamepadStart; k <= ImGuiKey_GamepadRStickDown; k++)
                if (ImGui::IsKeyDown(ImGuiKey(k)))
                {
                    s_lastPad = now;
                    break;
                }
            const ImGuiIO& io = ImGui::GetIO();
            if (io.MouseDown[0] || io.MouseDelta.x != 0.0f || io.MouseDelta.y != 0.0f)
                s_lastPointer = now;
        }
        return s_lastPad > s_lastPointer;
    }

    namespace
    {
        // A finger drives the menu: its last press was a touch, and no controller has been used since. Then nothing
        // lights as a finger lands, holds or slides (the owner's call, 2026-11-27: a slide to scroll lit the rows' and
        // the controls' edges in turquoise, as if it were touching options); only a clean tap that acts (Flash).
        bool Finger()
        {
            // (A key that moves the focus since the finger's press - a handheld's D-pad can come as the arrow keys,
            // not as a pad's: PadNav - is the focus's light again.)
            static double keyAt = -1.0;
            static int keyFrame = -1;
            if (keyFrame != ImGui::GetFrameCount())
            {
                keyFrame = ImGui::GetFrameCount();
                for (const ImGuiKey k : { ImGuiKey_UpArrow, ImGuiKey_DownArrow, ImGuiKey_LeftArrow, ImGuiKey_RightArrow, ImGuiKey_Enter,
                         ImGuiKey_KeypadEnter, ImGuiKey_Space, ImGuiKey_Tab })
                    if (ImGui::IsKeyDown(k))
                        keyAt = ImGui::GetTime();
            }
            const Press& p = Track();
            const bool finger = p.touch && !PadNav() && keyAt < p.at;
            if (finger)
            {
                // ImGui's own nav cursor (ui.cpp keeps it always on for controllers): a turquoise frame round the
                // item a finger pressed, and round the whole list once a slide had scrolled it (its focus dropped:
                // DropScrolledFocus). Hidden while a finger drives; back two frames after the last call (our menu
                // closed, a controller used).
                ImGuiContext& g = *GImGui;
                g.NavCursorVisible = false;
                g.NavCursorHideFrames = 2;
            }
            return finger;
        }
    }

    void Background(ImDrawList* d, ImVec2 a, ImVec2 b)
    {
        const float s = S(), w = b.x - a.x, h = b.y - a.y, t = Time();
        d->AddRectFilledMultiColor(a, b, CARBON, CARBON, VOID_, VOID_);
        // Carbon weave: two sets of fine diagonals.
        const float step = 7 * s;
        for (float x = a.x - h; x < b.x; x += step)
        {
            d->AddLine(ImVec2(x, b.y), ImVec2(x + h, a.y), IM_COL32(255, 255, 255, 5), 1.0f);
            d->AddLine(ImVec2(x, a.y), ImVec2(x + h, b.y), IM_COL32(0, 0, 0, 36), 1.0f);
        }
        // A horizon of turquoise haze, and a track's grid below it coming
        // slowly toward the viewer.
        const float hy = a.y + h * 0.66f;
        d->AddRectFilledMultiColor(ImVec2(a.x, hy - h * 0.16f), ImVec2(b.x, hy), Alpha(NEON, 0.0f), Alpha(NEON, 0.0f), Alpha(NEON, 0.075f),
            Alpha(NEON, 0.075f));
        d->AddRectFilledMultiColor(ImVec2(a.x, hy), ImVec2(b.x, hy + h * 0.08f), Alpha(NEON, 0.06f), Alpha(NEON, 0.06f), Alpha(NEON, 0.0f),
            Alpha(NEON, 0.0f));
        const ImVec2 vp(a.x + w * 0.5f, hy);
        for (int i = -14; i <= 14; i++)
            d->AddLine(vp, ImVec2(vp.x + float(i) * w * 0.14f, b.y), Alpha(NEON, 0.045f), 1.0f);
        const float phase = std::fmod(t * 0.22f, 1.0f);
        for (int k = 0; k < 11; k++)
        {
            const float z = (float(k) + phase) / 11.0f;
            const float y = hy + (b.y - hy) * z * z;
            d->AddLine(ImVec2(a.x, y), ImVec2(b.x, y), Alpha(NEON, 0.015f + 0.075f * z), 1.0f);
        }
        d->AddLine(ImVec2(a.x, hy), ImVec2(b.x, hy), Alpha(NEON, 0.28f), 1.0f);
        // Streaks from the right.
        for (int i = 0; i < 8; i++)
        {
            const float y = a.y + h * (0.09f + 0.065f * float(i));
            const float len = w * (0.10f + 0.045f * float((i * 7) % 5));
            d->AddRectFilledMultiColor(ImVec2(b.x - len, y), ImVec2(b.x, y + 1.5f * s), Alpha(NEON, 0.0f), Alpha(NEON, 0.06f + 0.02f * float(i % 3)),
                Alpha(NEON, 0.06f + 0.02f * float(i % 3)), Alpha(NEON, 0.0f));
        }
        // A slow scan line, every 8 s.
        const float sy = a.y + h * std::fmod(t / 8.0f, 1.0f);
        d->AddRectFilledMultiColor(ImVec2(a.x, sy - 36 * s), ImVec2(b.x, sy), Alpha(NEON, 0.0f), Alpha(NEON, 0.0f), Alpha(NEON, 0.035f),
            Alpha(NEON, 0.035f));
        // The sides darker.
        d->AddRectFilledMultiColor(a, ImVec2(a.x + w * 0.22f, b.y), IM_COL32(0, 0, 0, 120), IM_COL32(0, 0, 0, 0), IM_COL32(0, 0, 0, 0),
            IM_COL32(0, 0, 0, 120));
        d->AddRectFilledMultiColor(ImVec2(b.x - w * 0.22f, a.y), b, IM_COL32(0, 0, 0, 0), IM_COL32(0, 0, 0, 120), IM_COL32(0, 0, 0, 120),
            IM_COL32(0, 0, 0, 0));
    }

    void Plate(ImDrawList* d, ImVec2 a, ImVec2 b, float cut, bool lit, float alpha)
    {
        const float s = S();
        ImVec2 p[6];
        Chamfer(a, b, cut, p);
        d->AddConvexPolyFilled(p, 6, Alpha(PANEL, alpha));
        // A turquoise sheen from the top.
        d->AddRectFilledMultiColor(ImVec2(a.x + cut, a.y + 1), ImVec2(b.x - 1, a.y + std::min(70 * s, (b.y - a.y) * 0.35f)),
            Alpha(NEON, 0.055f * alpha), Alpha(NEON, 0.055f * alpha), Alpha(NEON, 0.0f), Alpha(NEON, 0.0f));
        d->AddPolyline(p, 6, lit ? Alpha(NEON, 0.75f * alpha) : Alpha(LINE, alpha), ImDrawFlags_Closed, (lit ? 1.4f : 1.0f) * s);
        if (lit)
            d->AddPolyline(p, 6, Alpha(NEON, 0.09f * alpha), ImDrawFlags_Closed, 7.0f * s);
        // The chamfers lit, brackets on the square corners.
        NeonLine(d, p[5], p[0], NEON, 2.0f * s, 0.9f * alpha);
        NeonLine(d, p[2], p[3], NEON, 2.0f * s, 0.9f * alpha);
        const float len = std::min(24 * s, (b.x - a.x) * 0.2f);
        const ImVec2 tr[3] = { ImVec2(b.x - len, a.y), ImVec2(b.x, a.y), ImVec2(b.x, a.y + len) };
        const ImVec2 bl[3] = { ImVec2(a.x, b.y - len), ImVec2(a.x, b.y), ImVec2(a.x + len, b.y) };
        d->AddPolyline(tr, 3, Alpha(NEON, 0.85f * alpha), 0, 2.0f * s);
        d->AddPolyline(bl, 3, Alpha(NEON, 0.85f * alpha), 0, 2.0f * s);
    }

    void Slant(ImDrawList* d, ImVec2 a, ImVec2 b, float slant, ImU32 fill, ImU32 edge, float thick)
    {
        const ImVec2 pts[4] = { ImVec2(a.x + slant, a.y), ImVec2(b.x, a.y), ImVec2(b.x - slant, b.y), ImVec2(a.x, b.y) };
        if (fill & IM_COL32_A_MASK)
            d->AddConvexPolyFilled(pts, 4, fill);
        if (edge)
            d->AddPolyline(pts, 4, edge, ImDrawFlags_Closed, thick);
    }

    void Glow(ImDrawList* d, ImVec2 a, ImVec2 b, ImU32 col, float spread)
    {
        for (int i = 1; i <= 3; i++)
        {
            const float g = spread * float(i) / 3.0f;
            d->AddRect(ImVec2(a.x - g, a.y - g), ImVec2(b.x + g, b.y + g), Alpha(col, 0.11f / float(i)), g, 0, 2.0f * g / 3.0f);
        }
    }

    namespace
    {
        float s_neonBoost = 0.0f;  // SetNeonBoost

        // A neon tube's layers: a dark halo (over the game), soft glows, the line, a white-hot core. Boosted (the
        // touch controls): a finer line with a wider, brighter glow of two more layers.
        template <typename Stroke>
        void NeonLayers(Stroke&& stroke, ImU32 col, float thick, float alpha, bool halo)
        {
            if (alpha <= 0.003f)
                return;
            const float s = S(), b = s_neonBoost;
            const bool core = thick >= 1.8f;
            if (b > 0.0f)
                thick *= 0.8f;
            if (halo)
                stroke(Alpha(HALO, 0.62f * alpha), thick + 4.0f * s);
            if (b > 0.0f)
            {
                stroke(Alpha(col, 0.05f * b * alpha), thick + 26.0f * s);
                stroke(Alpha(col, 0.09f * b * alpha), thick + 16.0f * s);
            }
            stroke(Alpha(col, (0.07f + 0.07f * b) * alpha), thick + 9.0f * s);
            stroke(Alpha(col, (0.17f + 0.15f * b) * alpha), thick + 4.0f * s);
            stroke(Alpha(col, alpha), thick);
            if (core)
                stroke(Alpha(Mix(col, IM_COL32(255, 255, 255, 255), 0.72f + 0.16f * b), (0.8f + 0.15f * b) * alpha), thick * (0.38f + 0.04f * b));
        }
    }

    void SetNeonBoost(float boost) { s_neonBoost = boost; }

    void NeonPolyline(ImDrawList* d, const ImVec2* p, int n, bool closed, ImU32 col, float thick, float alpha, bool halo)
    {
        const ImDrawFlags f = closed ? ImDrawFlags_Closed : ImDrawFlags_None;
        NeonLayers([&](ImU32 k, float t) { d->AddPolyline(p, n, k, f, t); }, col, thick, alpha, halo);
    }

    void NeonLine(ImDrawList* d, ImVec2 a, ImVec2 b, ImU32 col, float thick, float alpha, bool halo)
    {
        const ImVec2 p[2] = { a, b };
        NeonPolyline(d, p, 2, false, col, thick, alpha, halo);
    }

    void NeonCircle(ImDrawList* d, ImVec2 c, float r, ImU32 col, float thick, float alpha, bool halo)
    {
        NeonLayers([&](ImU32 k, float t) { d->AddCircle(c, r, k, 0, t); }, col, thick, alpha, halo);
    }

    void NeonArc(ImDrawList* d, ImVec2 c, float r, float a0, float a1, ImU32 col, float thick, float alpha, bool halo)
    {
        if (a0 == a1)
            return;
        const int seg = std::max(6, int(std::fabs(a1 - a0) * 12.0f));
        NeonLayers([&](ImU32 k, float t) {
            d->PathArcTo(c, r, a0, a1, seg);
            d->PathStroke(k, ImDrawFlags_None, t);
        }, col, thick, alpha, halo);
    }

    void Brackets(ImDrawList* d, ImVec2 a, ImVec2 b, float len, ImU32 col, float thick)
    {
        if (len < 0.5f)
            return;
        const ImVec2 c[4][3] = {
            { ImVec2(a.x, a.y + len), ImVec2(a.x, a.y), ImVec2(a.x + len, a.y) },
            { ImVec2(b.x - len, a.y), ImVec2(b.x, a.y), ImVec2(b.x, a.y + len) },
            { ImVec2(b.x, b.y - len), ImVec2(b.x, b.y), ImVec2(b.x - len, b.y) },
            { ImVec2(a.x + len, b.y), ImVec2(a.x, b.y), ImVec2(a.x, b.y - len) },
        };
        for (const auto& k : c)
            d->AddPolyline(k, 3, col, 0, thick);
    }

    void Text(ImDrawList* d, ImVec2 pos, float pts, ImU32 col, const char* text, const char* end)
    {
        d->AddText(ImGui::GetFont(), TextSize(pts), ImVec2(std::round(pos.x), std::round(pos.y)), col, text, end);
    }

    ImVec2 TextExtent(float pts, const char* text, const char* end)
    {
        return ImGui::GetFont()->CalcTextSizeA(TextSize(pts), FLT_MAX, 0.0f, text, end);
    }

    void TextCentered(ImDrawList* d, ImVec2 a, ImVec2 b, float pts, ImU32 col, const char* text)
    {
        const ImVec2 t = TextExtent(pts, text);
        Text(d, ImVec2(std::round((a.x + b.x - t.x) * 0.5f), std::round((a.y + b.y - t.y) * 0.5f)), pts, col, text);
    }

    ImVec2 HudExtent(float pts, const char* text, float track)
    {
        ImFont* f = ImGui::GetFont();
        const float size = TextSize(pts);
        const char* end = LabelEnd(text);
        float x = 0.0f;
        int n = 0;
        for (const char* p = text; p < end;)
        {
            unsigned int c = 0;
            const int len = ImTextCharFromUtf8(&c, p, end);
            if (len <= 0)
                break;
            x += f->CalcTextSizeA(size, FLT_MAX, 0.0f, p, p + len).x * kSqueeze + size * track;
            p += len;
            n++;
        }
        if (n)
            x -= size * track;
        return ImVec2(x, size);
    }

    void Hud(ImDrawList* d, ImVec2 pos, float pts, ImU32 col, const char* text, float glow, float track)
    {
        ImFont* f = ImGui::GetFont();
        const float size = TextSize(pts), s = S();
        const char* end = LabelEnd(text);
        pos = ImVec2(std::round(pos.x), std::round(pos.y));
        if (glow > 0.0f)
        {
            const float k = glow * AlphaOf(col);
            for (int i = 0; i < 8; i++)
            {
                const float an = float(i) * IM_PI / 4.0f;
                HudRun(d, f, size, ImVec2(pos.x + std::cos(an) * 1.7f * s, pos.y + std::sin(an) * 1.7f * s), Alpha(NEON, 0.12f * k), text, end, track);
            }
            for (int i = 0; i < 4; i++)
            {
                const float an = IM_PI / 4.0f + float(i) * IM_PI / 2.0f;
                HudRun(d, f, size, ImVec2(pos.x + std::cos(an) * 3.6f * s, pos.y + std::sin(an) * 3.6f * s), Alpha(NEON, 0.06f * k), text, end, track);
            }
        }
        HudRun(d, f, size, pos, col, text, end, track);
    }

    void HudCentered(ImDrawList* d, ImVec2 a, ImVec2 b, float pts, ImU32 col, const char* text, float glow, float track)
    {
        const ImVec2 t = HudExtent(pts, text, track);
        Hud(d, ImVec2((a.x + b.x - t.x) * 0.5f, (a.y + b.y - t.y) * 0.5f), pts, col, text, glow, track);
    }

    void Chevrons(ImDrawList* d, ImVec2 at, float h, int n, ImU32 col)
    {
        const float w = h * 0.45f;
        for (int i = 0; i < n; i++)
        {
            const float x = at.x + float(i) * w * 0.9f;
            const ImVec2 p[3] = { ImVec2(x, at.y), ImVec2(x + w * 0.6f, at.y + h * 0.5f), ImVec2(x, at.y + h) };
            d->AddPolyline(p, 3, Alpha(col, 0.35f + 0.65f * float(i + 1) / float(n)), 0, h * 0.15f);
        }
    }

    float Badge(ImDrawList* d, ImVec2 pos, const char* text, ImU32 col)
    {
        const float s = S();
        const ImVec2 te = HudExtent(12, text, 0.1f);
        const float w = te.x + 16 * s, h = 20 * s;
        Slant(d, pos, ImVec2(pos.x + w, pos.y + h), 5 * s, Alpha(col, 0.12f), Alpha(col, 0.9f), 1.2f * s);
        Hud(d, ImVec2(pos.x + 8 * s, pos.y + (h - te.y) * 0.5f), 12, col, text, 0.0f, 0.1f);
        return w;
    }

    void Header(const char* title, const char* subtitle)
    {
        const float s = S(), t = Time();
        ImDrawList* d = ImGui::GetWindowDrawList();
        const ImVec2 a = ImGui::GetCursorScreenPos();
        const float w = ImGui::GetContentRegionAvail().x, h = 64 * s;
        // >>> then the title, lit, and the subtitle under it.
        for (int i = 0; i < 3; i++)
        {
            const float x = a.x + 6 * s + float(i) * 12 * s, y = a.y + 14 * s, ch = 30 * s;
            const ImVec2 p[3] = { ImVec2(x, y), ImVec2(x + ch * 0.32f, y + ch * 0.5f), ImVec2(x, y + ch) };
            NeonPolyline(d, p, 3, false, NEON, 2.6f * s, 0.35f + 0.65f * float(i + 1) / 3.0f);
        }
        Hud(d, ImVec2(a.x + 58 * s, a.y + 4 * s), 33, TEXT, title, 1.0f, 0.06f);
        const float titleW = HudExtent(33, title, 0.06f).x;
        if (subtitle)
            Hud(d, ImVec2(a.x + 60 * s, a.y + 42 * s), 14, TEXT_DIM, subtitle, 0.0f, 0.12f);
        // The rule: dim across, lit under the title, ticks toward the right, a diamond.
        const float ry = a.y + h;
        d->AddLine(ImVec2(a.x, ry), ImVec2(a.x + w, ry), LINE, 1.0f * s);
        const float litEnd = std::min(a.x + w * 0.62f, a.x + 80 * s + std::max(titleW, 200 * s));
        NeonLine(d, ImVec2(a.x, ry), ImVec2(litEnd, ry), NEON, 2.0f * s);
        const ImVec2 dm(litEnd + 7 * s, ry);
        const ImVec2 diamond[4] = { ImVec2(dm.x - 5 * s, dm.y), ImVec2(dm.x, dm.y - 5 * s), ImVec2(dm.x + 5 * s, dm.y), ImVec2(dm.x, dm.y + 5 * s) };
        d->AddConvexPolyFilled(diamond, 4, NEON);
        for (float x = litEnd + 22 * s; x < a.x + w; x += 9 * s)
        {
            const bool big = int((x - litEnd) / (9 * s)) % 5 == 0;
            d->AddLine(ImVec2(x, ry - (big ? 7 : 4) * s), ImVec2(x, ry), Alpha(NEON, big ? 0.55f : 0.25f), 1.0f * s);
        }
        // Rev segments on the right, breathing a little.
        const int seg = 16;
        const float sx = a.x + std::max(w * 0.66f, litEnd - a.x + 30 * s), sw = (a.x + w - sx) / float(seg);
        const float level = 0.66f + 0.06f * std::sin(t * 1.3f) + 0.03f * std::sin(t * 4.1f);
        if (sw > 4 * s)
            for (int i = 0; i < seg; i++)
            {
                const float f = float(i) / float(seg - 1);
                const bool lit = f <= level;
                const ImU32 c = i < 12 ? NEON : i < 14 ? AMBER : WARM;
                const float hh = h * (0.18f + 0.42f * f);
                const ImVec2 sa(sx + float(i) * sw, ry - 10 * s - hh), sb(sx + float(i + 1) * sw - 3 * s, ry - 10 * s);
                Slant(d, sa, sb, 4 * s, lit ? Alpha(c, 0.35f + 0.6f * f) : Alpha(LINE, 0.35f), lit ? Alpha(c, 0.9f) : 0, 1.0f * s);
            }
        ImGui::Dummy(ImVec2(w, h + 10 * s));
    }

    void Section(const char* text)
    {
        const float s = S();
        ImDrawList* d = ImGui::GetWindowDrawList();
        ImGui::Dummy(ImVec2(1, 8 * s));
        const ImVec2 a = ImGui::GetCursorScreenPos();
        const float w = ImGui::GetContentRegionAvail().x;
        Slant(d, ImVec2(a.x + 2 * s, a.y + 3 * s), ImVec2(a.x + 9 * s, a.y + 19 * s), 2.5f * s, NEON, 0);
        Glow(d, ImVec2(a.x + 2 * s, a.y + 3 * s), ImVec2(a.x + 9 * s, a.y + 19 * s), NEON, 6 * s);
        Hud(d, ImVec2(a.x + 18 * s, a.y + 1 * s), 15, NEON, text, 0.35f, 0.13f);
        const float tx = a.x + 30 * s + HudExtent(15, text, 0.13f).x, y = a.y + 11 * s;
        if (tx < a.x + w - 40 * s)
        {
            for (float x = tx; x < a.x + w - 36 * s; x += 6 * s)
                d->AddLine(ImVec2(x, y), ImVec2(std::min(x + 3 * s, a.x + w - 36 * s), y), Alpha(LINE, 0.95f), 1.0f * s);
            NeonLine(d, ImVec2(a.x + w - 30 * s, y), ImVec2(a.x + w, y), NEON, 1.5f * s, 0.8f);
            d->AddLine(ImVec2(a.x + w - 1, y - 5 * s), ImVec2(a.x + w - 1, y + 5 * s), Alpha(NEON, 0.8f), 1.5f * s);
        }
        ImGui::Dummy(ImVec2(w, 28 * s));
    }

    void Note(const char* text, ImU32 col)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(col));
        ImGui::PushFont(nullptr, TextSize(15));
        ImGui::TextWrapped("%s", text);
        ImGui::PopFont();
        ImGui::PopStyleColor();
    }

    bool Button(const char* label, ImVec2 size, bool primary, bool enabled, float pts)
    {
        const float s = S();
        ImGui::PushID(label);
        ImGui::BeginDisabled(!enabled);
        const bool pressed = Tapped(ImGui::InvisibleButton("##b", size), label);
        const ImGuiID id = ImGui::GetItemID();
        Flash(id, pressed);
        const bool active = Held(ImGui::IsItemActive());
        const bool hot = Hot(ImGui::IsItemHovered(), ImGui::IsItemFocused(), ImGui::IsItemActive());
        ImGui::EndDisabled();
        ImGui::PopID();
        enabled = enabled && !Disabled();
        const ImVec2 a0 = ImGui::GetItemRectMin(), b0 = ImGui::GetItemRectMax();
        ImDrawList* d = ImGui::GetWindowDrawList();
        const float focus = Anim(id, hot && enabled ? 1.0f : 0.0f), press = Anim(id + 1, active && enabled ? 1.0f : 0.0f, 24.0f);
        const float sheen = Anim(id + 2, hot && enabled ? 1.0f : 0.0f, 4.5f);
        const float inset = 1.5f * s * press;
        const ImVec2 a(a0.x + inset, a0.y + inset), b(b0.x - inset, b0.y - inset);
        const float slant = std::min(14 * s, size.y * 0.3f);
        const ImVec2 shape[4] = { ImVec2(a.x + slant, a.y), ImVec2(b.x, a.y), ImVec2(b.x - slant, b.y), ImVec2(a.x, b.y) };
        const float k = focus * Pulse();
        if (!enabled)
        {
            d->AddConvexPolyFilled(shape, 4, Alpha(PANEL, 0.5f));
            for (int i = 0; i < 4; i++)  // a dashed edge: does nothing now
            {
                const ImVec2 p = shape[i], q = shape[(i + 1) % 4];
                const float len = std::sqrt((q.x - p.x) * (q.x - p.x) + (q.y - p.y) * (q.y - p.y));
                for (float u = 0; u < len; u += 9 * s)
                {
                    const float u1 = std::min(u + 5 * s, len);
                    d->AddLine(ImVec2(p.x + (q.x - p.x) * u / len, p.y + (q.y - p.y) * u / len),
                        ImVec2(p.x + (q.x - p.x) * u1 / len, p.y + (q.y - p.y) * u1 / len), Alpha(LINE, 0.8f), 1.0f * s);
                }
            }
        }
        else if (primary)
        {
            // A lit face: deep to bright turquoise, dark letters.
            const ImU32 l = Mix(NEON_DEEP, NEON, 0.15f + 0.35f * focus), r = Mix(NEON_DEEP, NEON, 0.65f + 0.35f * focus);
            d->AddConvexPolyFilled(shape, 4, l);
            d->PushClipRect(a, b, true);
            d->AddRectFilledMultiColor(ImVec2(a.x + (b.x - a.x) * 0.35f, a.y), b, Alpha(r, 0.0f), r, r, Alpha(r, 0.0f));
            d->PopClipRect();
            if (press > 0.01f)
                d->AddConvexPolyFilled(shape, 4, Alpha(IM_COL32(255, 255, 255, 255), 0.25f * press));
            NeonPolyline(d, shape, 4, true, NEON, 1.4f * s, 0.55f + 0.45f * k);
        }
        else
        {
            d->AddConvexPolyFilled(shape, 4, Alpha(PANEL, 0.88f));
            if (focus > 0.01f)
                d->AddConvexPolyFilled(shape, 4, Alpha(NEON, 0.09f * focus));
            if (press > 0.01f)
                d->AddConvexPolyFilled(shape, 4, Alpha(NEON, 0.28f * press));
            // A thin lit line along the top-left, always; the whole edge lit on focus.
            d->AddPolyline(shape, 4, Alpha(LINE_HI, 1.0f - focus), ImDrawFlags_Closed, 1.1f * s);
            d->AddLine(ImVec2(a.x + slant, a.y), ImVec2(a.x + slant + (b.x - a.x) * 0.28f, a.y), Alpha(NEON, 0.6f), 1.5f * s);
            if (focus > 0.01f)
                NeonPolyline(d, shape, 4, true, NEON, 1.6f * s, k);
        }
        // A sheen sweeping across once on focus.
        if (enabled && sheen > 0.02f && sheen < 0.98f)
        {
            const float bw = (b.x - a.x) * 0.16f, x = a.x + slant + (b.x - a.x - slant - bw) * sheen;
            const ImVec2 band[4] = { ImVec2(x, a.y), ImVec2(x + bw, a.y), ImVec2(x + bw - slant, b.y), ImVec2(x - slant, b.y) };
            d->AddConvexPolyFilled(band, 4, Alpha(IM_COL32(255, 255, 255, 255), 0.10f * (1.0f - std::fabs(sheen * 2.0f - 1.0f))));
        }
        const ImU32 ink = !enabled ? TEXT_OFF : primary ? INK : press > 0.5f ? NEON_CORE : TEXT;
        HudCentered(d, a, b, pts, ink, label, 0.0f, 0.09f);
        return pressed && enabled;
    }

    bool Tab(const char* label, bool active, ImVec2 size, TabIcon icon)
    {
        const float s = S();
        ImGui::PushID(label);
        const bool pressed = Tapped(ImGui::InvisibleButton("##t", size), label);
        const ImGuiID id = ImGui::GetItemID();
        if (pressed && Finger())
            Kick(id + 1);  // (its light: id + 1; id is its "on")
        const bool hot = Hot(ImGui::IsItemHovered(), ImGui::IsItemFocused(), ImGui::IsItemActive());
        ImGui::PopID();
        const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
        ImDrawList* d = ImGui::GetWindowDrawList();
        const float on = Anim(id, active ? 1.0f : 0.0f, 12.0f), focus = Anim(id + 1, hot ? 1.0f : 0.0f);
        const float slant = 10 * s;
        const ImVec2 shape[4] = { ImVec2(a.x + slant, a.y), ImVec2(b.x, a.y), ImVec2(b.x - slant, b.y), ImVec2(a.x, b.y) };
        d->AddConvexPolyFilled(shape, 4, Alpha(PANEL, 0.6f));
        if (on > 0.01f)
        {
            d->PushClipRect(a, b, true);
            d->AddRectFilledMultiColor(a, b, Alpha(NEON, 0.26f * on), Alpha(NEON, 0.03f * on), Alpha(NEON, 0.03f * on), Alpha(NEON, 0.26f * on));
            d->PopClipRect();
        }
        if (focus > 0.01f && on < 0.99f)
            d->AddConvexPolyFilled(shape, 4, Alpha(PANEL_HI, focus));
        d->AddPolyline(shape, 4, on > 0.5f ? Alpha(NEON, 0.7f) : Alpha(LINE, 0.9f), ImDrawFlags_Closed, 1.0f * s);
        if (focus > 0.01f)
            NeonPolyline(d, shape, 4, true, NEON, 1.4f * s, focus * Pulse());
        // The lit bar on the left edge, and a chevron on the active one.
        const float cy = (a.y + b.y) * 0.5f, hh = (b.y - a.y) * 0.34f * std::max(on, 0.15f);
        const ImVec2 bar0(a.x + slant * 0.5f + 6 * s, cy - hh), bar1(a.x + slant * 0.5f + 6 * s, cy + hh);
        NeonLine(d, bar0, bar1, on > 0.5f ? NEON : LINE_HI, 3.0f * s, 0.4f + 0.6f * on);
        const ImVec2 te = HudExtent(17, label, 0.1f);
        float tx = a.x + slant + 16 * s;
        if (icon)
        {
            icon(d, ImVec2(tx + 9 * s, cy), 9 * s, Mix(Alpha(TEXT_DIM, 0.8f), NEON, std::max(on, focus * 0.6f)));
            tx += 28 * s;
        }
        Hud(d, ImVec2(tx, std::round((a.y + b.y - te.y) * 0.5f)), 17, Mix(TEXT_DIM, TEXT, std::max(on, focus)), label, 0.6f * on, 0.1f);
        if (on > 0.01f)
        {
            const float x = b.x - slant - 16 * s + 6 * s * (1.0f - on);
            const ImVec2 p[3] = { ImVec2(x, cy - 7 * s), ImVec2(x + 6 * s, cy), ImVec2(x, cy + 7 * s) };
            NeonPolyline(d, p, 3, false, NEON, 2.0f * s, on);
        }
        return pressed;
    }

    bool Choice(const char* label, int* index, const char* const* items, int count, const char* help)
    {
        return ChoiceImpl(label, index, items, count, help, false);
    }

    bool PendingChoice(const char* label, int* index, const char* const* items, int count, const char* help)
    {
        return ChoiceImpl(label, index, items, count, help, true);
    }

    bool Toggle(const char* label, bool* value, const char* help)
    {
        const float s = S();
        const float w = ImGui::GetContentRegionAvail().x, h = kRowH * s;
        ImGui::PushID(label);
        const ImVec2 a = ImGui::GetCursorScreenPos();
        // The switch, at the right: the control.
        const float pw = 108 * s, ph = 30 * s;
        const ImVec2 pa(a.x + w - pw - 14 * s, a.y + (h - ph) * 0.5f), pb(a.x + w - 14 * s, a.y + (h + ph) * 0.5f);
        const ImVec2 ca(pa.x - 12 * s, a.y), cb(a.x + w, a.y + h);
        bool changed = TappedOn(ImGui::InvisibleButton("##s", ImVec2(w, h)), label, ca, cb);
        const ImGuiID id = ImGui::GetItemID();
        Flash(id, changed);
        const bool onCtl = Held(ImGui::IsItemActive()) && PressOnControl(ca, cb);
        const bool focused = ImGui::IsItemFocused(), hot = Lit(focused) || onCtl || Hot(ImGui::IsItemHovered(), false, false);
        const bool off = Disabled();
        NoteHelp(help);
        ImGui::PopID();
        if (focused && ((NavLeft() && *value) || (NavRight() && !*value)))
            changed = true;
        if (changed)
        {
            *value = !*value;
            if (ImGui::GetIO().MouseReleased[0])
                fprintf(stderr, "[menu]   %.*s: %s\n", int(strcspn(label, "#")), label, *value ? "on" : "off");
        }
        const ImVec2 b(a.x + w, a.y + h);
        ImDrawList* d = ImGui::GetWindowDrawList();
        const float focus = Anim(id, hot && !off ? 1.0f : 0.0f), press = Anim(id + 1, onCtl ? 1.0f : 0.0f, 20.0f);
        const float t = Anim(id + 2, *value ? 1.0f : 0.0f, 16.0f);
        RowPlate(d, a, b, focus, 0.0f);
        RowLabel(d, a, h, label, off);
        // The switch: a slot with a block that slides and lights.
        const ImU32 lit = off ? TEXT_OFF : NEON;
        Slant(d, pa, pb, 7 * s, WELL, off ? Alpha(LINE, 0.6f) : Mix(LINE, NEON, 0.5f + 0.5f * t), 1.2f * s);
        if (press > 0.01f && !off)
            Slant(d, pa, pb, 7 * s, Alpha(NEON, 0.2f * press), 0);
        if (t > 0.01f && !off)
            Slant(d, pa, pb, 7 * s, Alpha(NEON_DARK, 0.6f * t), 0);
        const float kw = (pw - 10 * s) * 0.46f, kx = pa.x + 5 * s + (pw - 10 * s - kw) * t;
        const ImVec2 ka(kx, pa.y + 4 * s), kb(kx + kw, pb.y - 4 * s);
        Slant(d, ka, kb, 5 * s, off ? Alpha(LINE, 0.8f) : Mix(LINE_HI, NEON, t), 0);
        if (t > 0.5f && !off)
            Glow(d, ka, kb, NEON, 7 * s * t);
        for (int i = 0; i < 3; i++)  // a grip on the block
        {
            const float gx = (ka.x + kb.x) * 0.5f + float(i - 1) * 5 * s;
            d->AddLine(ImVec2(gx + 2 * s, ka.y + 5 * s), ImVec2(gx - 2 * s, kb.y - 5 * s), Alpha(t > 0.5f ? INK : VOID_, 0.6f), 1.5f * s);
        }
        const char* on = L("SÍ", "ON");
        const char* no = L("NO", "OFF");
        HudCentered(d, ImVec2(pa.x + 6 * s, pa.y), ImVec2(pa.x + pw * 0.5f, pb.y), 14, Alpha(lit, t), on, 0.0f, 0.12f);
        HudCentered(d, ImVec2(pa.x + pw * 0.5f, pa.y), ImVec2(pb.x - 6 * s, pb.y), 14, Alpha(off ? TEXT_OFF : TEXT_DIM, 1.0f - t), no, 0.0f, 0.12f);
        return changed;
    }

    bool Slider(const char* label, float* value, float min, float max, float step, const char* format, const char* help)
    {
        const float s = S();
        const float w = ImGui::GetContentRegionAvail().x, h = kRowH * s;
        ImGui::PushID(label);
        const ImVec2 a = ImGui::GetCursorScreenPos();
        const ImVec2 b(a.x + w, a.y + h);
        const float barW = std::min(300 * s, w * 0.46f);
        const ImVec2 ba(b.x - barW - 10 * s, a.y + 13 * s), bb(b.x - 10 * s, b.y - 13 * s);
        const ImVec2 ca(ba.x - 20 * s, a.y), cb = b;  // the bar: the control
        const bool tapped = TappedOn(ImGui::InvisibleButton("##v", ImVec2(w, h)), label, ca, cb);
        const ImGuiID id = ImGui::GetItemID();
        const bool activated = ImGui::IsItemActivated();
        const bool focused = ImGui::IsItemFocused(), active = ImGui::IsItemActive();
        bool hot = Lit(focused) || (Held(active) && PressOnControl(ca, cb)) || Hot(ImGui::IsItemHovered(), false, false);
        const bool off = Disabled();
        NoteHelp(help);
        ImGui::PopID();
        const float old = *value;
        // The value follows the finger only for a stroke that set off on the bar and went clearly sideways (Track:
        // decided past the slop, within ~30 degrees), or for a clean tap on the bar; up, down or slanting, the list
        // moves and the value stays. Nothing changes before the gesture is decided.
        const ImGuiIO& io = ImGui::GetIO();
        const Press& p = Track();
        ImGuiStorage* st = ImGui::GetStateStorage();
        if (activated)
        {
            st->SetFloat(id + 7, *value);  // the value when the finger landed
            st->SetInt(id + 8, io.MouseClickedPos[0].x >= ba.x - 20 * s && io.MouseClickedPos[0].x <= bb.x + 10 * s);  // on the bar
        }
        const bool onBar = st->GetInt(id + 8, 0) != 0;
        const bool sliding = active && p.on && p.axis == 1 && onBar && !p.caught && p.fingers <= 1;
        if (sliding || (tapped && onBar && io.MouseReleased[0]))
        {
            float t = std::clamp((io.MousePos.x - ba.x) / (bb.x - ba.x), 0.0f, 1.0f);
            float v = min + t * (max - min);
            if (step > 0)
                v = min + std::round((v - min) / step) * step;
            *value = std::clamp(v, min, max);
        }
        if (*value != old && !sliding && io.MouseReleased[0])
            fprintf(stderr, "[menu]   %.*s: %g -> %g (a tap on its bar)\n", int(strcspn(label, "#")), label, old, *value);
        // (A finger lights it while it moves the value sideways on the bar, and as a tap on the bar sets it.)
        hot = hot || sliding;
        if (tapped && onBar && io.MouseReleased[0] && Finger())
            Kick(id);
        if (ImGui::IsItemDeactivated() && !tapped && *value != st->GetFloat(id + 7, *value))
            fprintf(stderr, "[menu]   %.*s: %g -> %g (slid)\n", int(strcspn(label, "#")), label, st->GetFloat(id + 7, *value), *value);
        if (focused && NavLeft())
            *value = std::max(min, *value - step);
        if (focused && NavRight())
            *value = std::min(max, *value + step);
        ImDrawList* d = ImGui::GetWindowDrawList();
        const float focus = Anim(id, hot && !off ? 1.0f : 0.0f);
        RowPlate(d, a, b, focus, 0.0f);
        RowLabel(d, a, h, label, off);
        char buf[48];
        snprintf(buf, sizeof(buf), format, *value);
        const ImVec2 te = HudExtent(17, buf, 0.05f);
        Hud(d, ImVec2(ba.x - te.x - 14 * s, a.y + (h - te.y) * 0.5f), 17, off ? TEXT_OFF : Mix(TEXT_DIM, NEON, focus), buf, 0.0f, 0.05f);
        // A wedge of lit segments up to the value; the tip burns brightest.
        const int seg = 22;
        const float t = max > min ? (*value - min) / (max - min) : 0.0f;
        const float shown = Anim(id + 1, t, 18.0f);
        const float sw = (bb.x - ba.x) / float(seg);
        int tip = -1;
        for (int i = 0; i < seg; i++)
            if ((float(i) + 0.5f) / float(seg) <= shown || (i == 0 && shown > 0.0f))
                tip = i;
        for (int i = 0; i < seg; i++)
        {
            const float f = float(i) / float(seg - 1);
            const float sh = (bb.y - ba.y) * (0.45f + 0.55f * f);
            const ImVec2 sa(ba.x + float(i) * sw, bb.y - sh), sb(ba.x + float(i + 1) * sw - 2 * s, bb.y);
            const bool lit = i <= tip;
            ImU32 c = off ? TEXT_OFF : lit ? Mix(NEON_DEEP, NEON, 0.45f + 0.55f * f) : Alpha(LINE, 0.55f);
            if (i == tip && !off)
                c = sliding ? NEON_CORE : NEON;
            Slant(d, sa, sb, 3 * s, c, 0);
        }
        if (tip >= 0 && !off)
        {
            const float f = float(tip) / float(seg - 1), sh = (bb.y - ba.y) * (0.45f + 0.55f * f);
            Glow(d, ImVec2(ba.x + float(tip) * sw, bb.y - sh), ImVec2(ba.x + float(tip + 1) * sw - 2 * s, bb.y), NEON, 8 * s);
        }
        d->AddLine(ImVec2(ba.x, bb.y + 3 * s), ImVec2(bb.x, bb.y + 3 * s), Alpha(LINE, 0.9f), 1.0f * s);
        return *value != old;
    }

    bool ActionRow(const char* label, const char* action, const char* help, bool danger)
    {
        const float s = S();
        const float w = ImGui::GetContentRegionAvail().x, h = kRowH * s;
        ImGui::PushID(label);
        const ImVec2 a = ImGui::GetCursorScreenPos();
        const ImVec2 b(a.x + w, a.y + h);
        const ImVec2 te = HudExtent(15, action, 0.09f);
        const ImVec2 pa(b.x - te.x - 64 * s, a.y + 10 * s), pb(b.x - 10 * s, b.y - 10 * s);  // its button: the control
        const ImVec2 ca(pa.x - 6 * s, a.y), cb = b;
        const bool pressed = TappedOn(ImGui::InvisibleButton("##a", ImVec2(w, h)), label, ca, cb);
        const ImGuiID id = ImGui::GetItemID();
        Flash(id, pressed);
        const bool onCtl = Held(ImGui::IsItemActive()) && PressOnControl(ca, cb);
        const bool hot = Lit(ImGui::IsItemFocused()) || onCtl || Hot(ImGui::IsItemHovered(), false, false);
        const bool off = Disabled();
        NoteHelp(help);
        ImGui::PopID();
        ImDrawList* d = ImGui::GetWindowDrawList();
        const float focus = Anim(id, hot && !off ? 1.0f : 0.0f), press = Anim(id + 1, onCtl ? 1.0f : 0.0f, 20.0f);
        RowPlate(d, a, b, focus, 0.0f);
        RowLabel(d, a, h, label, off);
        const ImU32 col = off ? TEXT_OFF : danger ? WARM : NEON;
        const float sl = 8 * s;
        const ImVec2 shape[4] = { ImVec2(pa.x + sl, pa.y), ImVec2(pb.x, pa.y), ImVec2(pb.x - sl, pb.y), ImVec2(pa.x, pb.y) };
        d->AddConvexPolyFilled(shape, 4, WELL);
        if (focus > 0.01f)
            d->AddConvexPolyFilled(shape, 4, Alpha(col, 0.14f * focus));
        if (press > 0.01f && !off)
            d->AddConvexPolyFilled(shape, 4, Alpha(col, 0.2f * press));
        if (focus > 0.05f && !off)
            NeonPolyline(d, shape, 4, true, col, 1.3f * s, focus * Pulse());
        else
            d->AddPolyline(shape, 4, Alpha(col, off ? 0.5f : 0.6f), ImDrawFlags_Closed, 1.0f * s);
        Hud(d, ImVec2(pa.x + 18 * s, (pa.y + pb.y - te.y) * 0.5f), 15, off ? TEXT_OFF : danger ? WARM_SOFT : TEXT, action, 0.0f, 0.09f);
        Chevrons(d, ImVec2(pb.x - 30 * s + 3 * s * focus, (pa.y + pb.y) * 0.5f - 7 * s), 14 * s, 2, col);
        return pressed;
    }

    float Dp()
    {
        // Android's density (SDL's content scale) in the UI's points: the UI is laid out at the window's size, which
        // can differ from the display's pixels.
        static float cached = 0.0f, forW = 0.0f;
        const ImVec2 ds = ImGui::GetIO().DisplaySize;
        if (cached > 0.0f && forW == ds.x)
            return cached;
        float dp = 0.0f, scale = 0.0f;
        int mw = 0, mh = 0;
        if (const SDL_DisplayID id = SDL_GetPrimaryDisplay())
        {
            scale = SDL_GetDisplayContentScale(id);
            if (const SDL_DisplayMode* m = SDL_GetDesktopDisplayMode(id))
            {
                mw = m->w;
                mh = m->h;
            }
            if (scale > 0.0f && mw > 0 && mh > 0)
                dp = scale * std::max(ds.x, ds.y) / float(std::max(mw, mh));
        }
        if (dp <= 0.0f)
            dp = 2.0f * S();  // (no density: as a 720-high phone of about 2)
        cached = dp;
        forW = ds.x;
        fprintf(stderr, "[menu] touch: 1 dp = %.2f points (content scale %.2f, display %dx%d, UI %.0fx%.0f)\n", dp, scale, mw, mh, ds.x, ds.y);
        return cached;
    }

    float TouchSlop() { return Slop(); }

    void StopGlide() { s_glide = 0.0f; }

    void DragScroll(bool enabled)
    {
        // The list under the finger, as an Android list: it follows a finger that went up or down past the slop
        // (from where it was then: no jump), a flick glides on and slows down, and a finger landing while it glides
        // stops it there - that touch presses nothing (Track: caught).
        static bool dragging = false, owned = false;
        static float anchorY = 0.0f, anchorScroll = 0.0f;
        static double lastMove = 0.0;
        struct Sample { double t; float y; };
        static Sample samples[16];
        static int nSamples = 0;
        Press& p = Track();
        const ImGuiIO& io = ImGui::GetIO();
        const double now = ImGui::GetTime();
        const float dt = std::min(io.DeltaTime, 0.1f), dp = Dp();
        if (!enabled)
            s_glide = 0.0f;  // (a question came up over the list)
        if (s_glide != 0.0f && (ui::FingersDown() > 0 || (p.on && p.fresh)))
        {
            fprintf(stderr, "[menu] list: a finger stopped its glide (%.0f dp/s)\n", std::fabs(s_glide) / dp);
            s_glide = 0.0f;
            if (p.on && p.fresh)
                p.caught = true;
            else
                s_catchNext = true;  // (its press comes later: ui.cpp holds it a moment)
        }
        if (p.fresh)
        {
            owned = enabled && ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
            if (!owned)
                p.caught = false;  // (a tab or a button outside the list: a tap there still acts)
        }
        if (enabled && owned && p.on && io.MouseDown[0] && p.axis == 2)
        {
            if (!dragging)
            {
                dragging = true;
                anchorY = io.MousePos.y;
                anchorScroll = ImGui::GetScrollY();
                nSamples = 0;
                lastMove = now;
            }
            if (nSamples && io.MousePos.y != samples[(nSamples - 1) % 16].y)
                lastMove = now;
            samples[nSamples++ % 16] = { now, io.MousePos.y };
            ImGui::SetScrollY(std::clamp(anchorScroll - (io.MousePos.y - anchorY), 0.0f, ImGui::GetScrollMaxY()));
            p.scrolled = true;
            s_glide = 0.0f;
            return;
        }
        if (dragging)
        {
            // Let go: the finger's speed over its last tenth of a second (none if it rested before lifting).
            dragging = false;
            if (io.MousePos.y != samples[(nSamples - 1) % 16].y)
                lastMove = now;
            samples[nSamples++ % 16] = { now, io.MousePos.y };
            float v = 0.0f;
            const int n = std::min(nSamples, 16);
            const Sample& last = samples[(nSamples - 1) % 16];
            for (int i = n - 1; i >= 1; i--)
            {
                const Sample& first = samples[(nSamples - 1 - i) % 16];
                if (last.t - first.t <= 0.1 && last.t > first.t)
                {
                    v = float((last.y - first.y) / (last.t - first.t));
                    break;
                }
            }
            if (now - lastMove > 0.06)
                v = 0.0f;
            v = std::clamp(v, -8000.0f * dp, 8000.0f * dp);
            s_glide = std::fabs(v) >= 120.0f * dp ? -v : 0.0f;
            fprintf(stderr, "[menu] list: scrolled %.0f dp, let go at %.0f dp/s%s\n", (anchorY - io.MousePos.y) / dp,
                std::fabs(v) / dp, s_glide != 0.0f ? ": it glides" : "");
        }
        if (s_glide != 0.0f)
        {
            const float y = ImGui::GetScrollY() + s_glide * dt, maxY = ImGui::GetScrollMaxY();
            ImGui::SetScrollY(std::clamp(y, 0.0f, maxY));
            s_glide *= std::exp(-3.5f * dt);
            if (std::fabs(s_glide) < 25.0f * dp || y <= 0.0f || y >= maxY)
                s_glide = 0.0f;
        }
        DropScrolledFocus();
    }

    const char* FocusedHelp() { return s_help; }
    void ResetFocusHelp() { s_help = nullptr; }

    float PadHint(ImDrawList* d, ImVec2 pos, const char* glyph, const char* action)
    {
        const float s = S(), r = 10 * s;
        const ImVec2 c(pos.x + r, pos.y + r);
        d->AddCircle(c, r, Alpha(NEON, 0.85f), 0, 1.4f * s);
        HudCentered(d, ImVec2(c.x - r, c.y - r), ImVec2(c.x + r, c.y + r), 12, NEON, glyph, 0.0f, 0.0f);
        const ImVec2 te = HudExtent(13, action, 0.1f);
        Hud(d, ImVec2(c.x + r + 6 * s, c.y - te.y * 0.5f), 13, TEXT_DIM, action, 0.0f, 0.1f);
        return 2 * r + 6 * s + te.x + 16 * s;
    }

    void ApplyImGuiColors(ImGuiStyle& style)
    {
        auto v = [](ImU32 c, float a = 1.0f) {
            ImVec4 f = ImGui::ColorConvertU32ToFloat4(c);
            f.w *= a;
            return f;
        };
        style.WindowRounding = 0.0f;
        style.ChildRounding = 0.0f;
        style.FrameRounding = 0.0f;
        style.PopupRounding = 0.0f;
        style.GrabRounding = 0.0f;
        style.TabRounding = 0.0f;
        style.ScrollbarRounding = 0.0f;
        ImVec4* c = style.Colors;
        c[ImGuiCol_Text] = v(TEXT);
        c[ImGuiCol_TextDisabled] = v(TEXT_DIM);
        c[ImGuiCol_WindowBg] = v(PANEL, 1.0f);
        c[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
        c[ImGuiCol_PopupBg] = v(PANEL);
        c[ImGuiCol_Border] = v(NEON, 0.45f);
        c[ImGuiCol_FrameBg] = v(WELL, 1.0f);
        c[ImGuiCol_FrameBgHovered] = v(PANEL_HI);
        c[ImGuiCol_FrameBgActive] = v(NEON_DARK);
        c[ImGuiCol_TitleBg] = v(PANEL);
        c[ImGuiCol_TitleBgActive] = v(PANEL_HI);
        c[ImGuiCol_TitleBgCollapsed] = v(PANEL);
        c[ImGuiCol_ScrollbarBg] = v(LINE, 0.25f);
        c[ImGuiCol_ScrollbarGrab] = v(NEON, 0.45f);
        c[ImGuiCol_ScrollbarGrabHovered] = v(NEON, 0.7f);
        c[ImGuiCol_ScrollbarGrabActive] = v(NEON);
        c[ImGuiCol_CheckMark] = v(NEON);
        c[ImGuiCol_SliderGrab] = v(NEON, 0.85f);
        c[ImGuiCol_SliderGrabActive] = v(NEON);
        c[ImGuiCol_Button] = v(PANEL_HI);
        c[ImGuiCol_ButtonHovered] = v(NEON, 0.28f);
        c[ImGuiCol_ButtonActive] = v(NEON, 0.5f);
        c[ImGuiCol_Header] = v(NEON, 0.2f);
        c[ImGuiCol_HeaderHovered] = v(NEON, 0.14f);
        c[ImGuiCol_HeaderActive] = v(NEON, 0.3f);
        c[ImGuiCol_Separator] = v(LINE);
        c[ImGuiCol_Tab] = ImVec4(0, 0, 0, 0);
        c[ImGuiCol_TabHovered] = v(NEON, 0.22f);
        c[ImGuiCol_TabSelected] = v(NEON, 0.18f);
        c[ImGuiCol_TabSelectedOverline] = v(NEON);
        c[ImGuiCol_PlotLines] = v(NEON);
        c[ImGuiCol_PlotHistogram] = v(NEON);
        c[ImGuiCol_NavCursor] = v(NEON);
        c[ImGuiCol_ModalWindowDimBg] = v(VOID_, 0.7f);
        c[ImGuiCol_TextSelectedBg] = v(NEON, 0.35f);
    }

    void DrawToast(const char* text)
    {
        static std::string last;
        static float since = 0.0f;
        if (last != text)
        {
            last = text;
            since = Time();
        }
        const float s = S(), t = std::clamp((Time() - since) / 0.2f, 0.0f, 1.0f), appear = 1.0f - (1.0f - t) * (1.0f - t);
        const ImGuiViewport* vp = ImGui::GetMainViewport();
        ImFont* f = ImGui::GetFont();
        const float size = TextSize(17);
        const float maxW = std::min(vp->WorkSize.x - 60 * s, 900 * s);
        const ImVec2 te = f->CalcTextSizeA(size, FLT_MAX, maxW - 64 * s, text);
        const float w = te.x + 64 * s, h = te.y + 24 * s;
        const ImVec2 a(vp->WorkPos.x + (vp->WorkSize.x - w) * 0.5f, vp->WorkPos.y + vp->WorkSize.y - 22 * s - h + (1.0f - appear) * 24 * s);
        ImDrawList* d = ImGui::GetForegroundDrawList();
        Plate(d, a, ImVec2(a.x + w, a.y + h), 10 * s, true, 0.97f * appear);
        const ImVec2 c(a.x + 22 * s, a.y + h * 0.5f);
        const ImVec2 diamond[4] = { ImVec2(c.x - 6 * s, c.y), ImVec2(c.x, c.y - 6 * s), ImVec2(c.x + 6 * s, c.y), ImVec2(c.x, c.y + 6 * s) };
        d->AddConvexPolyFilled(diamond, 4, Alpha(NEON, appear));
        Glow(d, ImVec2(c.x - 4 * s, c.y - 4 * s), ImVec2(c.x + 4 * s, c.y + 4 * s), NEON, 8 * s);
        d->AddText(f, size, ImVec2(a.x + 40 * s, a.y + 12 * s), Alpha(TEXT, appear), text, nullptr, maxW - 64 * s);
    }

    void DrawPerfHud(const float* frameMs, int count, float averageMs, float worstMs, float cpuMs, float gpuMs, float draws)
    {
        // Where the controls' editor put it and its size there (touch::CounterPlace; as it comes: the top left, 1).
        ImVec2 a;
        float k = 1.0f;
        touch::CounterPlace(a, k);
        k = std::clamp(k, 0.3f, 3.0f);
        const float s = S() * k;
        ImDrawList* d = ImGui::GetForegroundDrawList();
        const ImVec2 b(a.x + kPerfHudW * s, a.y + kPerfHudH * s);
        Plate(d, a, b, 9 * s, false, 0.82f);
        const float fps = averageMs > 0 ? 1000.0f / averageMs : 0.0f;
        const ImU32 col = fps >= 55.0f ? NEON : fps >= 28.0f ? AMBER : WARM;
        char buf[64];
        snprintf(buf, sizeof(buf), "%.0f", fps);
        Hud(d, ImVec2(a.x + 12 * s, a.y + 6 * s), 34 * k, col, buf, col == NEON ? 0.8f : 0.0f, 0.02f);
        const float nx = a.x + 18 * s + HudExtent(34 * k, buf, 0.02f).x;
        Hud(d, ImVec2(nx, a.y + 10 * s), 13 * k, col, "FPS", 0.0f, 0.15f);
        snprintf(buf, sizeof(buf), "%.1f ms", averageMs);
        Hud(d, ImVec2(nx, a.y + 26 * s), 13 * k, TEXT, buf, 0.0f, 0.06f);
        snprintf(buf, sizeof(buf), "%s %.1f", L("PEOR", "WORST"), worstMs);
        Hud(d, ImVec2(a.x + 150 * s, a.y + 10 * s), 12 * k, TEXT_DIM, buf, 0.0f, 0.08f);
        // The phone's heat, as our MH ports' counter shows it: the battery's temperature (read every 2 s by a thread
        // of its own while the counter is up: a JNI call and a binder transaction, 1-3 ms, that was made on the
        // presenter's thread, in the middle of a frame) and Android's thermal status in a word (port_adpf's, read by
        // its thread every 2 s; nothing when unknown). Amber from 42 C, light or the headroom at 0.85; warm from 45 C,
        // moderate or the headroom at 1 (the phone slows itself down).
        static std::atomic<float> s_tempC{ -1.0f };
        static std::atomic<int64_t> s_tempWanted{ 0 };  // the counter last drawn (steady ms)
        const int64_t nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
        s_tempWanted.store(nowMs, std::memory_order_relaxed);
        static const bool tempThread = [] {
            std::thread([] {
                for (;;)
                {
                    const int64_t t = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
                    if (t - s_tempWanted.load(std::memory_order_relaxed) < 3000)
                        s_tempC.store(jni::BatteryTemperature(), std::memory_order_relaxed);
                    std::this_thread::sleep_for(std::chrono::seconds(2));
                }
            }).detach();
            return true;
        }();
        (void)tempThread;
        const float tempC = s_tempC.load(std::memory_order_relaxed);
        {
            const int st = adpf::ThermalStatus();
            const float room = adpf::ThermalHeadroom();
            const bool hot = st >= 2 || room >= 1.0f || tempC >= 45.0f, warm = st == 1 || room >= 0.85f || tempC >= 42.0f;
            float x = a.x + 12 * s;
            const float y = a.y + 94 * s;
            if (tempC > 0.0f)
            {
                snprintf(buf, sizeof(buf), "%.1f\xC2\xB0" "C", tempC);
                Hud(d, ImVec2(x, y), 12 * k, hot ? WARM : warm ? AMBER : TEXT, buf, 0.0f, 0.06f);
                x += HudExtent(12 * k, buf, 0.06f).x + 12 * s;
            }
            if (st >= 0 && st <= 6)
            {
                static const char* const kStatusEs[7] = { "NORMAL", "LEVE", "MODERADO", "GRAVE", "CR\xC3\x8DTICO", "EMERGENCIA", "APAGANDO" };
                static const char* const kStatusEn[7] = { "NORMAL", "LIGHT", "MODERATE", "SEVERE", "CRITICAL", "EMERGENCY", "SHUTDOWN" };
                const char* label = L("T\xC3\x89RMICO", "THERMAL");
                Hud(d, ImVec2(x, y), 12 * k, TEXT_DIM, label, 0.0f, 0.08f);
                x += HudExtent(12 * k, label, 0.08f).x + 5 * s;
                Hud(d, ImVec2(x, y), 12 * k, st >= 2 ? WARM : st == 1 ? AMBER : TEXT_DIM, P().lang == Lang::Es ? kStatusEs[st] : kStatusEn[st],
                    st >= 1 ? 0.4f : 0.0f, 0.08f);
            }
        }
        snprintf(buf, sizeof(buf), "CPU %.1f  GPU %.1f", cpuMs, gpuMs);
        Hud(d, ImVec2(a.x + 12 * s, a.y + 78 * s), 12 * k, TEXT_DIM, buf, 0.0f, 0.06f);
        snprintf(buf, sizeof(buf), "%.0f %s", draws, L("DRAWS", "DRAWS"));
        Hud(d, ImVec2(a.x + 150 * s, a.y + 26 * s), 12 * k, TEXT_DIM, buf, 0.0f, 0.06f);
        // The last frames as bars, 16.7 ms marked.
        const ImVec2 ga(a.x + 12 * s, a.y + 46 * s), gb(b.x - 12 * s, a.y + 74 * s);
        d->AddRectFilled(ga, gb, Alpha(WELL, 0.8f));
        const float target = gb.y - (gb.y - ga.y) * (16.7f / 50.0f);
        for (float x = ga.x; x < gb.x; x += 6 * s)
            d->AddLine(ImVec2(x, target), ImVec2(std::min(x + 3 * s, gb.x), target), Alpha(NEON, 0.5f), 1.0f);
        const int n = std::min(count, 72);
        const float bw = (gb.x - ga.x) / 72.0f;
        for (int i = 0; i < n; i++)
        {
            const float ms = frameMs[count - n + i];
            const float hgt = (gb.y - ga.y) * std::clamp(ms / 50.0f, 0.03f, 1.0f);
            const float x = gb.x - float(n - i) * bw;
            d->AddRectFilled(ImVec2(x, gb.y - hgt), ImVec2(x + bw * 0.7f, gb.y), ms <= 18.0f ? Alpha(NEON, 0.85f) : ms <= 34.0f ? AMBER : WARM);
        }
    }
}
#endif
