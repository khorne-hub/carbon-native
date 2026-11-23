// SPDX-License-Identifier: GPL-3.0-or-later
// nfsc-android: our racing look (original: no game or publisher art, logos or
// typefaces). Carbon-black plates with chamfered corners and a brushed-steel
// rim, slanted tabs and buttons, a neon-cyan accent with a hot-red second one,
// sliders as a rev counter's lit segments (cyan to amber to red), switches as
// lit pills. Sizes are in points of a 720-high screen times S().
#pragma once
#include <imgui.h>

namespace port::theme
{
    // Palette.
    constexpr ImU32 kBg = IM_COL32(8, 10, 13, 255);
    constexpr ImU32 kPlate = IM_COL32(17, 20, 25, 236);
    constexpr ImU32 kPlateHi = IM_COL32(29, 34, 42, 245);
    constexpr ImU32 kSteel = IM_COL32(96, 106, 118, 255);
    constexpr ImU32 kSteelHi = IM_COL32(190, 200, 212, 255);
    constexpr ImU32 kNeon = IM_COL32(0, 229, 255, 255);
    constexpr ImU32 kNeonSoft = IM_COL32(0, 229, 255, 70);
    constexpr ImU32 kHot = IM_COL32(255, 46, 84, 255);
    constexpr ImU32 kAmber = IM_COL32(255, 178, 36, 255);
    constexpr ImU32 kText = IM_COL32(234, 240, 247, 255);
    constexpr ImU32 kTextDim = IM_COL32(138, 149, 162, 255);
    constexpr ImU32 kGood = IM_COL32(60, 230, 140, 255);

    ImU32 Alpha(ImU32 c, float a);
    // Points of a 720-high screen to pixels of this one (and the player's UI scale).
    float S();
    float TextSize(float pts);  // a font size in pixels

    // Drawing.
    void Background(ImDrawList* d, ImVec2 a, ImVec2 b);  // carbon weave, vignette and speed lines
    void Plate(ImDrawList* d, ImVec2 a, ImVec2 b, float cut, bool lit, float alpha = 1.0f);
    void Slant(ImDrawList* d, ImVec2 a, ImVec2 b, float slant, ImU32 fill, ImU32 edge, float thick = 1.5f);
    void Glow(ImDrawList* d, ImVec2 a, ImVec2 b, ImU32 col, float spread);
    void Text(ImDrawList* d, ImVec2 pos, float pts, ImU32 col, const char* text, const char* end = nullptr);
    ImVec2 TextExtent(float pts, const char* text, const char* end = nullptr);
    void TextCentered(ImDrawList* d, ImVec2 a, ImVec2 b, float pts, ImU32 col, const char* text);
    void Chevrons(ImDrawList* d, ImVec2 at, float h, int n, ImU32 col);  // >>> marks

    // Widgets (ImGui items: touch, mouse and controller navigation). Rows
    // take the content width.
    void Header(const char* title, const char* subtitle);
    void Section(const char* text);
    void Note(const char* text, ImU32 col = kTextDim);
    bool Button(const char* label, ImVec2 size, bool primary = false, bool enabled = true);
    bool Tab(const char* label, bool active, ImVec2 size);
    // "Label ........ < value >": a tap on the value steps forward, the arrows (or
    // left/right on a controller) step either way. True when it changed.
    bool Choice(const char* label, int* index, const char* const* items, int count, const char* help = nullptr);
    bool Toggle(const char* label, bool* value, const char* help = nullptr);
    bool Slider(const char* label, float* value, float min, float max, float step, const char* format, const char* help = nullptr);
    bool ActionRow(const char* label, const char* action, const char* help = nullptr, bool danger = false);
    // The row under the finger or the controller's cursor this frame (its help line).
    const char* FocusedHelp();
    void ResetFocusHelp();
}
