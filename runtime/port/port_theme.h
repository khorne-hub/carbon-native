// SPDX-License-Identifier: GPL-3.0-or-later
// nfsc-android: our neon look (original: no game or publisher art, logos or
// typefaces). Deep carbon black, thin neon-turquoise lines with a glow and a
// hot core, HUD rules with ticks, corner brackets, chamfered plates, slanted
// buttons, condensed tracked lettering (the runtime's Roboto drawn narrower),
// subtle motion on focus and press. One warm accent for danger. The colours
// are port_palette.h's. Sizes are in points of a 720-high screen times S().
#pragma once
#include "port_palette.h"

#include <imgui.h>

namespace port::theme
{
    // The palette under the names the screens used before port_palette.h.
    constexpr ImU32 kBg = pal::VOID_;
    constexpr ImU32 kPlate = pal::PANEL;
    constexpr ImU32 kPlateHi = pal::PANEL_HI;
    constexpr ImU32 kSteel = pal::LINE;
    constexpr ImU32 kSteelHi = pal::LINE_HI;
    constexpr ImU32 kNeon = pal::NEON;
    constexpr ImU32 kNeonSoft = pal::Alpha(pal::NEON, 0.27f);
    constexpr ImU32 kHot = pal::WARM;
    constexpr ImU32 kAmber = pal::AMBER;
    constexpr ImU32 kText = pal::TEXT;
    constexpr ImU32 kTextDim = pal::TEXT_DIM;
    constexpr ImU32 kGood = pal::NEON;

    ImU32 Alpha(ImU32 c, float a);
    // Points of a 720-high screen to pixels of this one (and the player's UI scale).
    float S();
    float TextSize(float pts);  // a font size in pixels
    float Time();               // seconds, for the motion
    // A value per id that eases toward `target` (0..1 usually) at `speed`
    // per second; Kick sets it at once (a flash that then fades).
    float Anim(ImGuiID id, float target, float speed = 14.0f);
    void Kick(ImGuiID id, float value = 1.0f);
    // The current item is inside BeginDisabled().
    bool Disabled();

    // Drawing.
    void Background(ImDrawList* d, ImVec2 a, ImVec2 b);  // carbon, a horizon's glow, a track grid, a slow scan line
    void Plate(ImDrawList* d, ImVec2 a, ImVec2 b, float cut, bool lit, float alpha = 1.0f);
    void Slant(ImDrawList* d, ImVec2 a, ImVec2 b, float slant, ImU32 fill, ImU32 edge, float thick = 1.5f);
    void Glow(ImDrawList* d, ImVec2 a, ImVec2 b, ImU32 col, float spread);
    // A neon tube along a path: a dark halo (when `halo`: over the game's
    // picture, so it reads on light scenes too), two glows, the line, a hot core.
    // The touch controls' stronger neon (0: the menus' own): a finer line, a wider and brighter glow.
    void SetNeonBoost(float boost);
    void NeonPolyline(ImDrawList* d, const ImVec2* p, int n, bool closed, ImU32 col, float thick, float alpha = 1.0f, bool halo = false);
    void NeonLine(ImDrawList* d, ImVec2 a, ImVec2 b, ImU32 col, float thick, float alpha = 1.0f, bool halo = false);
    void NeonCircle(ImDrawList* d, ImVec2 c, float r, ImU32 col, float thick, float alpha = 1.0f, bool halo = false);
    void NeonArc(ImDrawList* d, ImVec2 c, float r, float a0, float a1, ImU32 col, float thick, float alpha = 1.0f, bool halo = false);
    // HUD corner brackets round a..b, each arm `len` long.
    void Brackets(ImDrawList* d, ImVec2 a, ImVec2 b, float len, ImU32 col, float thick);
    void Text(ImDrawList* d, ImVec2 pos, float pts, ImU32 col, const char* text, const char* end = nullptr);
    ImVec2 TextExtent(float pts, const char* text, const char* end = nullptr);
    void TextCentered(ImDrawList* d, ImVec2 a, ImVec2 b, float pts, ImU32 col, const char* text);
    // HUD lettering: condensed and tracked; `glow` > 0 adds a neon halo. A
    // label's "##id" part is left out.
    void Hud(ImDrawList* d, ImVec2 pos, float pts, ImU32 col, const char* text, float glow = 0.0f, float track = 0.07f);
    ImVec2 HudExtent(float pts, const char* text, float track = 0.07f);
    void HudCentered(ImDrawList* d, ImVec2 a, ImVec2 b, float pts, ImU32 col, const char* text, float glow = 0.0f, float track = 0.07f);
    void Chevrons(ImDrawList* d, ImVec2 at, float h, int n, ImU32 col);  // >>> marks
    // A small outlined tag ("CON EL JUEGO"), its width.
    float Badge(ImDrawList* d, ImVec2 pos, const char* text, ImU32 col);

    // Widgets (ImGui items: touch, mouse and controller navigation). Rows
    // take the content width.
    void Header(const char* title, const char* subtitle);
    void Section(const char* text);
    void Note(const char* text, ImU32 col = kTextDim);
    bool Button(const char* label, ImVec2 size, bool primary = false, bool enabled = true, float pts = 17.0f);
    // A tab's icon: drawn round c, radius r, in col.
    using TabIcon = void (*)(ImDrawList* d, ImVec2 c, float r, ImU32 col);
    bool Tab(const char* label, bool active, ImVec2 size, TabIcon icon = nullptr);
    // "Label ........ < value >": a tap on the value steps forward, the arrows (or
    // left/right on a controller) step either way. True when it changed.
    bool Choice(const char* label, int* index, const char* const* items, int count, const char* help = nullptr);
    bool Toggle(const char* label, bool* value, const char* help = nullptr);
    bool Slider(const char* label, float* value, float min, float max, float step, const char* format, const char* help = nullptr);
    bool ActionRow(const char* label, const char* action, const char* help = nullptr, bool danger = false);
    // A Choice for an option the game's own code has to honour (phase 2):
    // chosen and saved now, marked "needs the game" until it is connected.
    bool PendingChoice(const char* label, int* index, const char* const* items, int count, const char* help = nullptr);
    // The row under the finger or the controller's cursor this frame (its help line).
    const char* FocusedHelp();
    void ResetFocusHelp();
    // A controller drives the UI now (show its button hints).
    bool PadNav();
    // Touch: points per dp (Android's density on this screen's UI), for distances a finger moves.
    float Dp();
    // A finger's slop (8 dp, in points): within it a press is still a tap; past it, a scroll or a slide.
    float TouchSlop();
    // In a child window that scrolls, before its items: a finger's drag up or down moves it, a flick glides on, a
    // finger landing while it glides stops it (and that touch presses nothing). Off: it stays (a question over it).
    void DragScroll(bool enabled);
    // The glide stops (another tab, the menu reopened).
    void StopGlide();
    // A controller hint: a button's glyph in a ring, then its action. Its width.
    float PadHint(ImDrawList* d, ImVec2 pos, const char* glyph, const char* action);

    // The runtime's own windows (notices, the installer...): our colours.
    void ApplyImGuiColors(ImGuiStyle& style);
    // ui.cpp's toast and performance overlay, drawn our way.
    void DrawToast(const char* text);
    void DrawPerfHud(const float* frameMs, int count, float averageMs, float worstMs, float cpuMs, float gpuMs, float draws);
    // Its plate at size 1, in points (the controls' editor moves and sizes it: touch::CounterPlace).
    constexpr float kPerfHudW = 236.0f, kPerfHudH = 112.0f;
}
