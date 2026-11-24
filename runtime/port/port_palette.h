// SPDX-License-Identifier: GPL-3.0-or-later
// nfsc-android: every colour of the port's screens, in one place. Neon
// turquoise on deep carbon black: thin lit lines with a glow, a near-white
// core where the light is hottest, dim teal-grey for what is idle, and one
// warm accent (orange-red) for danger, errors and the brake, so it never
// reads as "selected". Ours, not the game's: no art, logo or font of it.
//
// Contrast (WCAG, over PANEL): TEXT 17:1, TEXT_DIM 8.2:1, NEON 13:1, WARM
// 6.9:1, AMBER 12:1; INK (dark text) on NEON 13:1. TEXT_OFF (3.9:1) is only
// for what does nothing now.
//
// The Java side (android/app/.../Look.java) has the same values; the app's
// icon (res/drawable/ic_launcher_*.xml) too.
#pragma once
#include <imgui.h>

namespace port::pal
{
    // ---- carbon: the backdrops and plates
    constexpr ImU32 VOID_ = IM_COL32(4, 8, 10, 255);        // the page behind everything
    constexpr ImU32 CARBON = IM_COL32(9, 15, 18, 255);      // the backdrop's lighter top
    constexpr ImU32 PANEL = IM_COL32(10, 18, 22, 236);      // a plate, a row
    constexpr ImU32 PANEL_HI = IM_COL32(16, 36, 42, 245);   // a focused / hovered row
    constexpr ImU32 WELL = IM_COL32(3, 7, 9, 200);          // a value's box, a switch's slot
    constexpr ImU32 LINE = IM_COL32(40, 78, 80, 255);       // idle outlines, rules between rows
    constexpr ImU32 LINE_HI = IM_COL32(70, 132, 132, 255);  // an idle outline that must read (buttons)

    // ---- the neon
    constexpr ImU32 NEON = IM_COL32(36, 242, 222, 255);     // the light: lines, focus, values, titles' glow
    constexpr ImU32 NEON_CORE = IM_COL32(214, 255, 251, 255);  // the tube's hot core (thin line inside NEON)
    constexpr ImU32 NEON_DEEP = IM_COL32(0, 150, 140, 255); // fills under the light, a pressed face
    constexpr ImU32 NEON_DARK = IM_COL32(0, 64, 62, 255);   // a lit fill's dark end (gradients)

    // ---- letters
    constexpr ImU32 TEXT = IM_COL32(226, 248, 245, 255);
    constexpr ImU32 TEXT_DIM = IM_COL32(140, 178, 174, 255);  // a second line, a value, help
    constexpr ImU32 TEXT_OFF = IM_COL32(92, 118, 116, 255);   // does nothing now (disabled)
    constexpr ImU32 INK = IM_COL32(3, 22, 22, 255);           // dark letters on a NEON face

    // ---- what says something
    constexpr ImU32 WARM = IM_COL32(255, 112, 64, 255);      // danger, an error, the brake, a hidden control
    constexpr ImU32 WARM_SOFT = IM_COL32(255, 150, 112, 255);// an error's text
    constexpr ImU32 AMBER = IM_COL32(255, 196, 72, 255);     // a caution: "needs the game", a slow frame
    constexpr ImU32 HALO = IM_COL32(0, 0, 0, 255);           // the thin dark halo behind lines over the game

    // c with its alpha times a (0..1).
    constexpr ImU32 Alpha(ImU32 c, float a)
    {
        const float v = float((c >> IM_COL32_A_SHIFT) & 0xFF) * (a < 0 ? 0 : a > 1 ? 1 : a);
        return (c & ~IM_COL32_A_MASK) | (ImU32(v + 0.5f) << IM_COL32_A_SHIFT);
    }
    // a..b by t (0..1), alpha too.
    inline ImU32 Mix(ImU32 a, ImU32 b, float t)
    {
        t = t < 0 ? 0 : t > 1 ? 1 : t;
        auto ch = [&](int shift) {
            const float x = float((a >> shift) & 0xFF), y = float((b >> shift) & 0xFF);
            return ImU32(x + (y - x) * t + 0.5f) << shift;
        };
        return ch(IM_COL32_R_SHIFT) | ch(IM_COL32_G_SHIFT) | ch(IM_COL32_B_SHIFT) | ch(IM_COL32_A_SHIFT);
    }
}
