// SPDX-License-Identifier: GPL-3.0-or-later
// nfsc-android: our racing look (port_theme.h).
#ifdef __ANDROID__
#include "port_theme.h"
#include "port_settings.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace port::theme
{
    namespace
    {
        const char* s_help = nullptr;
        constexpr float kRowH = 52.0f;

        bool NavLeft() { return ImGui::IsKeyPressed(ImGuiKey_GamepadDpadLeft) || ImGui::IsKeyPressed(ImGuiKey_LeftArrow) || ImGui::IsKeyPressed(ImGuiKey_GamepadLStickLeft); }
        bool NavRight() { return ImGui::IsKeyPressed(ImGuiKey_GamepadDpadRight) || ImGui::IsKeyPressed(ImGuiKey_RightArrow) || ImGui::IsKeyPressed(ImGuiKey_GamepadLStickRight); }

        void NoteHelp(const char* help)
        {
            if (help && (ImGui::IsItemHovered() || ImGui::IsItemFocused() || ImGui::IsItemActive()))
                s_help = help;
        }

        // The row's plate: lit while focused or held.
        void RowPlate(ImDrawList* d, ImVec2 a, ImVec2 b, bool hot)
        {
            const float s = S();
            d->AddRectFilled(a, b, hot ? kPlateHi : kPlate);
            if (hot)
            {
                d->AddRectFilled(a, ImVec2(a.x + 5 * s, b.y), kNeon);
                Glow(d, a, ImVec2(a.x + 5 * s, b.y), kNeon, 10 * s);
                d->AddLine(ImVec2(a.x, b.y - 1), ImVec2(b.x, b.y - 1), Alpha(kNeon, 0.55f), 1.5f);
            }
            else
                d->AddLine(ImVec2(a.x, b.y - 1), ImVec2(b.x, b.y - 1), Alpha(kSteel, 0.35f), 1.0f);
        }
    }

    ImU32 Alpha(ImU32 c, float a)
    {
        const uint32_t alpha = uint32_t(std::clamp(float((c >> IM_COL32_A_SHIFT) & 0xFF) * a, 0.0f, 255.0f));
        return (c & ~IM_COL32_A_MASK) | (alpha << IM_COL32_A_SHIFT);
    }

    float S()
    {
        const ImVec2 size = ImGui::GetIO().DisplaySize;
        const float h = std::min(size.y, size.x * 0.75f);
        return std::max(h / 720.0f, 0.5f) * float(P().uiScale) / 100.0f;
    }

    float TextSize(float pts) { return std::round(pts * S()); }

    void Background(ImDrawList* d, ImVec2 a, ImVec2 b)
    {
        const float s = S();
        d->AddRectFilled(a, b, kBg);
        // Carbon weave: two sets of fine diagonals.
        const float step = 7 * s;
        for (float x = a.x - (b.y - a.y); x < b.x; x += step)
        {
            d->AddLine(ImVec2(x, b.y), ImVec2(x + (b.y - a.y), a.y), IM_COL32(255, 255, 255, 6), 1.0f);
            d->AddLine(ImVec2(x, a.y), ImVec2(x + (b.y - a.y), b.y), IM_COL32(0, 0, 0, 40), 1.0f);
        }
        // Speed lines from the right, and a cyan haze low on the left.
        for (int i = 0; i < 9; i++)
        {
            const float y = a.y + (b.y - a.y) * (0.12f + 0.09f * float(i));
            const float len = (b.x - a.x) * (0.18f + 0.05f * float((i * 7) % 5));
            d->AddLine(ImVec2(b.x - len, y), ImVec2(b.x, y), IM_COL32(0, 229, 255, 10 + (i % 3) * 6), 2.0f * s);
        }
        d->AddRectFilledMultiColor(ImVec2(a.x, b.y - (b.y - a.y) * 0.35f), b, IM_COL32(0, 229, 255, 0), IM_COL32(0, 229, 255, 0),
            IM_COL32(255, 46, 84, 18), IM_COL32(0, 229, 255, 22));
    }

    void Plate(ImDrawList* d, ImVec2 a, ImVec2 b, float cut, bool lit, float alpha)
    {
        const ImVec2 pts[6] = { ImVec2(a.x + cut, a.y), ImVec2(b.x, a.y), ImVec2(b.x, b.y - cut), ImVec2(b.x - cut, b.y),
            ImVec2(a.x, b.y), ImVec2(a.x, a.y + cut) };
        d->AddConvexPolyFilled(pts, 6, Alpha(kPlate, alpha));
        // Brushed steel: a lighter band along the top.
        d->AddRectFilledMultiColor(ImVec2(a.x + cut, a.y), ImVec2(b.x, a.y + (b.y - a.y) * 0.18f), Alpha(IM_COL32(255, 255, 255, 14), alpha),
            Alpha(IM_COL32(255, 255, 255, 14), alpha), IM_COL32(255, 255, 255, 0), IM_COL32(255, 255, 255, 0));
        d->AddPolyline(pts, 6, Alpha(lit ? kNeon : kSteel, alpha * (lit ? 0.9f : 0.7f)), ImDrawFlags_Closed, lit ? 2.0f : 1.2f);
        if (lit)
            d->AddPolyline(pts, 6, Alpha(kNeon, alpha * 0.18f), ImDrawFlags_Closed, 6.0f);
    }

    void Slant(ImDrawList* d, ImVec2 a, ImVec2 b, float slant, ImU32 fill, ImU32 edge, float thick)
    {
        const ImVec2 pts[4] = { ImVec2(a.x + slant, a.y), ImVec2(b.x, a.y), ImVec2(b.x - slant, b.y), ImVec2(a.x, b.y) };
        d->AddConvexPolyFilled(pts, 4, fill);
        if (edge)
            d->AddPolyline(pts, 4, edge, ImDrawFlags_Closed, thick);
    }

    void Glow(ImDrawList* d, ImVec2 a, ImVec2 b, ImU32 col, float spread)
    {
        for (int i = 1; i <= 3; i++)
        {
            const float g = spread * float(i) / 3.0f;
            d->AddRect(ImVec2(a.x - g, a.y - g), ImVec2(b.x + g, b.y + g), Alpha(col, 0.10f / float(i)), g, 0, 2.0f * g / 3.0f);
        }
    }

    void Text(ImDrawList* d, ImVec2 pos, float pts, ImU32 col, const char* text, const char* end)
    {
        d->AddText(ImGui::GetFont(), TextSize(pts), pos, col, text, end);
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

    void Chevrons(ImDrawList* d, ImVec2 at, float h, int n, ImU32 col)
    {
        const float w = h * 0.45f;
        for (int i = 0; i < n; i++)
        {
            const float x = at.x + float(i) * w * 0.9f;
            const ImVec2 p[3] = { ImVec2(x, at.y), ImVec2(x + w * 0.6f, at.y + h * 0.5f), ImVec2(x, at.y + h) };
            d->AddPolyline(p, 3, Alpha(col, 0.35f + 0.65f * float(i + 1) / float(n)), 0, h * 0.16f);
        }
    }

    void Header(const char* title, const char* subtitle)
    {
        const float s = S();
        ImDrawList* d = ImGui::GetWindowDrawList();
        const ImVec2 a = ImGui::GetCursorScreenPos();
        const float w = ImGui::GetContentRegionAvail().x, h = 64 * s;
        // A slanted title plate with a red tip, then the rev-counter strip.
        Slant(d, a, ImVec2(a.x + w * 0.62f, a.y + h), 22 * s, kPlateHi, 0);
        Slant(d, ImVec2(a.x + w * 0.62f - 22 * s, a.y), ImVec2(a.x + w * 0.62f + 30 * s, a.y + h), 22 * s, kHot, 0);
        d->AddLine(ImVec2(a.x, a.y + h), ImVec2(a.x + w, a.y + h), kNeon, 2.0f * s);
        Chevrons(d, ImVec2(a.x + 14 * s, a.y + 17 * s), 30 * s, 3, kNeon);
        Text(d, ImVec2(a.x + 64 * s, a.y + 8 * s), 30, kText, title);
        if (subtitle)
            Text(d, ImVec2(a.x + 66 * s, a.y + 40 * s), 15, kTextDim, subtitle);
        // Rev segments on the right.
        const int seg = 14;
        const float sx = a.x + w * 0.66f + 24 * s, sw = (a.x + w - sx) / float(seg);
        for (int i = 0; i < seg; i++)
        {
            const ImU32 c = i < 9 ? kNeon : i < 12 ? kAmber : kHot;
            const float hh = h * (0.25f + 0.5f * float(i) / float(seg - 1));
            Slant(d, ImVec2(sx + float(i) * sw, a.y + h - 8 * s - hh), ImVec2(sx + float(i + 1) * sw - 3 * s, a.y + h - 8 * s), 4 * s, Alpha(c, 0.85f), 0);
        }
        ImGui::Dummy(ImVec2(w, h + 10 * s));
    }

    void Section(const char* text)
    {
        const float s = S();
        ImDrawList* d = ImGui::GetWindowDrawList();
        ImGui::Dummy(ImVec2(1, 6 * s));
        const ImVec2 a = ImGui::GetCursorScreenPos();
        const float w = ImGui::GetContentRegionAvail().x;
        Slant(d, a, ImVec2(a.x + 8 * s, a.y + 22 * s), 3 * s, kHot, 0);
        Text(d, ImVec2(a.x + 16 * s, a.y + 1 * s), 17, kNeon, text);
        const float tx = a.x + 24 * s + TextExtent(17, text).x;
        d->AddLine(ImVec2(tx, a.y + 12 * s), ImVec2(a.x + w, a.y + 12 * s), Alpha(kSteel, 0.5f), 1.0f);
        ImGui::Dummy(ImVec2(w, 26 * s));
    }

    void Note(const char* text, ImU32 col)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(col));
        ImGui::PushFont(nullptr, TextSize(15));
        ImGui::TextWrapped("%s", text);
        ImGui::PopFont();
        ImGui::PopStyleColor();
    }

    bool Button(const char* label, ImVec2 size, bool primary, bool enabled)
    {
        const float s = S();
        ImGui::PushID(label);
        ImGui::BeginDisabled(!enabled);
        const bool pressed = ImGui::InvisibleButton("##b", size);
        const bool hot = ImGui::IsItemHovered() || ImGui::IsItemFocused() || ImGui::IsItemActive();
        ImGui::EndDisabled();
        ImGui::PopID();
        const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
        ImDrawList* d = ImGui::GetWindowDrawList();
        const float slant = std::min(14 * s, size.y * 0.3f);
        const ImU32 fill = !enabled ? IM_COL32(30, 33, 38, 200) : primary ? (hot ? IM_COL32(0, 200, 225, 255) : IM_COL32(0, 150, 175, 255))
                                                                           : (hot ? kPlateHi : kPlate);
        if (hot && enabled)
            Glow(d, a, b, primary ? kNeon : kNeonSoft, 8 * s);
        Slant(d, a, b, slant, fill, enabled ? (hot || primary ? kNeon : kSteel) : Alpha(kSteel, 0.4f), hot ? 2.0f : 1.2f);
        if (ImGui::IsItemActive())
            Slant(d, a, b, slant, IM_COL32(255, 255, 255, 30), 0);
        const char* end = strstr(label, "##");
        char buf[160];
        snprintf(buf, sizeof(buf), "%.*s", end ? int(end - label) : int(strlen(label)), label);
        TextCentered(d, a, b, 18, !enabled ? kTextDim : primary ? IM_COL32(4, 12, 16, 255) : kText, buf);
        return pressed && enabled;
    }

    bool Tab(const char* label, bool active, ImVec2 size)
    {
        const float s = S();
        ImGui::PushID(label);
        const bool pressed = ImGui::InvisibleButton("##t", size);
        const bool hot = ImGui::IsItemHovered() || ImGui::IsItemFocused();
        ImGui::PopID();
        const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
        ImDrawList* d = ImGui::GetWindowDrawList();
        const float slant = 10 * s;
        Slant(d, a, b, slant, active ? IM_COL32(0, 229, 255, 40) : hot ? kPlateHi : kPlate, active ? kNeon : Alpha(kSteel, 0.6f), active ? 2.0f : 1.0f);
        if (active)
        {
            d->AddRectFilled(ImVec2(b.x - 6 * s, a.y + 4 * s), ImVec2(b.x - 2 * s, b.y - 4 * s), kHot);
            Glow(d, a, b, kNeon, 6 * s);
        }
        const ImVec2 t = TextExtent(17, label);
        Text(d, ImVec2(a.x + slant + 12 * s, std::round((a.y + b.y - t.y) * 0.5f)), 17, active ? kText : kTextDim, label);
        return pressed;
    }

    bool Choice(const char* label, int* index, const char* const* items, int count, const char* help)
    {
        const float s = S();
        const float w = ImGui::GetContentRegionAvail().x, h = kRowH * s;
        ImGui::PushID(label);
        const ImVec2 a = ImGui::GetCursorScreenPos();
        const bool clicked = ImGui::InvisibleButton("##c", ImVec2(w, h));
        const bool focused = ImGui::IsItemFocused(), hot = focused || ImGui::IsItemHovered() || ImGui::IsItemActive();
        NoteHelp(help);
        ImGui::PopID();
        const ImVec2 b(a.x + w, a.y + h);
        ImDrawList* d = ImGui::GetWindowDrawList();
        RowPlate(d, a, b, hot);
        Text(d, ImVec2(a.x + 18 * s, a.y + (h - TextExtent(18, label).y) * 0.5f), 18, kText, label);
        // The value between arrows, right-aligned.
        const float boxW = std::min(300 * s, w * 0.46f), arrowW = 40 * s;
        const ImVec2 va(b.x - boxW - 8 * s, a.y + 8 * s), vb(b.x - 8 * s, b.y - 8 * s);
        int changed = 0;
        if (clicked)
        {
            const float mx = ImGui::GetIO().MousePos.x;
            changed = mx >= va.x && mx < va.x + arrowW ? -1 : 1;
        }
        if (focused && NavLeft())
            changed = -1;
        if (focused && NavRight())
            changed = 1;
        if (changed && count > 0)
            *index = (*index + changed + count) % count;
        Slant(d, va, vb, 8 * s, IM_COL32(0, 0, 0, 90), hot ? kNeon : Alpha(kSteel, 0.6f), 1.2f);
        const ImU32 arrow = hot ? kNeon : kTextDim;
        const float cy = (va.y + vb.y) * 0.5f, ah = 8 * s;
        d->AddTriangleFilled(ImVec2(va.x + 14 * s, cy), ImVec2(va.x + 26 * s, cy - ah), ImVec2(va.x + 26 * s, cy + ah), arrow);
        d->AddTriangleFilled(ImVec2(vb.x - 14 * s, cy), ImVec2(vb.x - 26 * s, cy - ah), ImVec2(vb.x - 26 * s, cy + ah), arrow);
        if (count > 0 && *index >= 0 && *index < count)
            TextCentered(d, ImVec2(va.x + arrowW, va.y), ImVec2(vb.x - arrowW, vb.y), 18, kText, items[*index]);
        // Position pips under the value.
        if (count > 1 && count <= 12)
        {
            const float pw = 10 * s, gap = 4 * s, total = float(count) * pw + float(count - 1) * gap;
            float x = (va.x + vb.x - total) * 0.5f;
            for (int i = 0; i < count; i++, x += pw + gap)
                d->AddRectFilled(ImVec2(x, vb.y - 4 * s), ImVec2(x + pw, vb.y - 2 * s), i == *index ? kNeon : Alpha(kSteel, 0.5f));
        }
        return changed != 0;
    }

    bool Toggle(const char* label, bool* value, const char* help)
    {
        const float s = S();
        const float w = ImGui::GetContentRegionAvail().x, h = kRowH * s;
        ImGui::PushID(label);
        const ImVec2 a = ImGui::GetCursorScreenPos();
        bool changed = ImGui::InvisibleButton("##s", ImVec2(w, h));
        const bool focused = ImGui::IsItemFocused(), hot = focused || ImGui::IsItemHovered() || ImGui::IsItemActive();
        NoteHelp(help);
        ImGui::PopID();
        if (focused && ((NavLeft() && *value) || (NavRight() && !*value)))
            changed = true;
        if (changed)
            *value = !*value;
        const ImVec2 b(a.x + w, a.y + h);
        ImDrawList* d = ImGui::GetWindowDrawList();
        RowPlate(d, a, b, hot);
        Text(d, ImVec2(a.x + 18 * s, a.y + (h - TextExtent(18, label).y) * 0.5f), 18, kText, label);
        // The pill: lit cyan with "ON", dark with "OFF".
        const float pw = 92 * s, ph = 30 * s;
        const ImVec2 pa(b.x - pw - 16 * s, a.y + (h - ph) * 0.5f), pb(b.x - 16 * s, a.y + (h + ph) * 0.5f);
        d->AddRectFilled(pa, pb, *value ? IM_COL32(0, 229, 255, 60) : IM_COL32(0, 0, 0, 120), ph * 0.5f);
        d->AddRect(pa, pb, *value ? kNeon : kSteel, ph * 0.5f, 0, 1.5f);
        const float kx = *value ? pb.x - ph * 0.5f : pa.x + ph * 0.5f;
        d->AddCircleFilled(ImVec2(kx, (pa.y + pb.y) * 0.5f), ph * 0.38f, *value ? kNeon : kSteelHi);
        if (*value)
            d->AddCircle(ImVec2(kx, (pa.y + pb.y) * 0.5f), ph * 0.55f, kNeonSoft, 0, 3.0f);
        const char* t = *value ? L("SÍ", "ON") : L("NO", "OFF");
        const ImVec2 te = TextExtent(14, t);
        Text(d, ImVec2(*value ? pa.x + 12 * s : pb.x - 12 * s - te.x, (pa.y + pb.y - te.y) * 0.5f), 14, *value ? kText : kTextDim, t);
        return changed;
    }

    bool Slider(const char* label, float* value, float min, float max, float step, const char* format, const char* help)
    {
        const float s = S();
        const float w = ImGui::GetContentRegionAvail().x, h = kRowH * s;
        ImGui::PushID(label);
        const ImVec2 a = ImGui::GetCursorScreenPos();
        ImGui::InvisibleButton("##v", ImVec2(w, h));
        const bool focused = ImGui::IsItemFocused(), active = ImGui::IsItemActive(), hot = focused || active || ImGui::IsItemHovered();
        NoteHelp(help);
        ImGui::PopID();
        const ImVec2 b(a.x + w, a.y + h);
        const float barW = std::min(300 * s, w * 0.46f);
        const ImVec2 ba(b.x - barW - 8 * s, a.y + 14 * s), bb(b.x - 8 * s, b.y - 14 * s);
        const float old = *value;
        if (active && ImGui::GetIO().MousePos.x >= ba.x - 20 * s)
        {
            float t = std::clamp((ImGui::GetIO().MousePos.x - ba.x) / (bb.x - ba.x), 0.0f, 1.0f);
            float v = min + t * (max - min);
            if (step > 0)
                v = min + std::round((v - min) / step) * step;
            *value = std::clamp(v, min, max);
        }
        if (focused && NavLeft())
            *value = std::max(min, *value - step);
        if (focused && NavRight())
            *value = std::min(max, *value + step);
        ImDrawList* d = ImGui::GetWindowDrawList();
        RowPlate(d, a, b, hot);
        Text(d, ImVec2(a.x + 18 * s, a.y + (h - TextExtent(18, label).y) * 0.5f), 18, kText, label);
        char buf[48];
        snprintf(buf, sizeof(buf), format, *value);
        const ImVec2 te = TextExtent(17, buf);
        Text(d, ImVec2(ba.x - te.x - 14 * s, a.y + (h - te.y) * 0.5f), 17, hot ? kNeon : kTextDim, buf);
        // The rev counter: lit segments up to the value.
        const int seg = 20;
        const float t = max > min ? (*value - min) / (max - min) : 0.0f;
        const float sw = (bb.x - ba.x) / float(seg);
        for (int i = 0; i < seg; i++)
        {
            const bool lit = (float(i) + 0.5f) / float(seg) <= t || (i == 0 && t > 0.0f);
            const ImU32 c = i < 13 ? kNeon : i < 17 ? kAmber : kHot;
            Slant(d, ImVec2(ba.x + float(i) * sw, ba.y), ImVec2(ba.x + float(i + 1) * sw - 2 * s, bb.y), 3 * s,
                lit ? c : IM_COL32(255, 255, 255, 18), 0);
        }
        return *value != old;
    }

    bool ActionRow(const char* label, const char* action, const char* help, bool danger)
    {
        const float s = S();
        const float w = ImGui::GetContentRegionAvail().x, h = kRowH * s;
        ImGui::PushID(label);
        const ImVec2 a = ImGui::GetCursorScreenPos();
        const bool pressed = ImGui::InvisibleButton("##a", ImVec2(w, h));
        const bool hot = ImGui::IsItemFocused() || ImGui::IsItemHovered() || ImGui::IsItemActive();
        NoteHelp(help);
        ImGui::PopID();
        const ImVec2 b(a.x + w, a.y + h);
        ImDrawList* d = ImGui::GetWindowDrawList();
        RowPlate(d, a, b, hot);
        Text(d, ImVec2(a.x + 18 * s, a.y + (h - TextExtent(18, label).y) * 0.5f), 18, kText, label);
        const ImVec2 te = TextExtent(16, action);
        const ImVec2 pa(b.x - te.x - 58 * s, a.y + 9 * s), pb(b.x - 8 * s, b.y - 9 * s);
        Slant(d, pa, pb, 8 * s, hot ? (danger ? Alpha(kHot, 0.35f) : IM_COL32(0, 229, 255, 45)) : IM_COL32(0, 0, 0, 90),
            danger ? kHot : hot ? kNeon : Alpha(kSteel, 0.6f), 1.2f);
        Text(d, ImVec2(pa.x + 16 * s, (pa.y + pb.y - te.y) * 0.5f), 16, danger ? kHot : kText, action);
        Chevrons(d, ImVec2(pb.x - 30 * s, (pa.y + pb.y) * 0.5f - 7 * s), 14 * s, 2, danger ? kHot : kNeon);
        return pressed;
    }

    const char* FocusedHelp() { return s_help; }
    void ResetFocusHelp() { s_help = nullptr; }
}
#endif
