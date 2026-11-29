// SPDX-License-Identifier: GPL-3.0-or-later
// nfsc-android: the credits card (port.h port::credits), as the MH ports' (their settings_panel.cpp draw_credits): at
// every start, once the game runs (main.cpp: not over the game-missing screen or a startup error), for 8 s over
// whatever is on screen (in 0.4 s, out 0.9 s), and again from Settings > Credits > Show the credits (over our menu).
// It says which copy is the official one, so a copy passed around elsewhere still says so. It takes no input: a finger
// or a click put down once it is in (0.4 s: a finger already down as it came up puts none) closes it in 0.25 s, and
// still goes where it went (the title's START, the alias menu, the touch controls, our menu).
#include "port.h"
#include "port_settings.h"
#include "port_theme.h"

#include <SDL3/SDL_timer.h>
#include <imgui.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <string>

namespace port::credits
{
    namespace
    {
        using namespace port::theme;

        constexpr double kShown = 8.0, kIn = 0.4, kFade = 0.9, kArm = 0.4, kOut = 0.25;
        std::atomic<bool> s_pending{ false };  // Show(): up from the next frame drawn
        std::atomic<bool> s_tap{ false };      // a finger or a click put down since the last frame drawn
        double s_at = -1.0;                    // when it came up (s); < 0: not up
        double s_until = kShown;               // how long it stays this time (less once a tap closed it)
        bool s_closed = false;                 // a tap closed it

        double Now() { return double(SDL_GetTicksNS()) / 1e9; }
    }

    void Show() { s_pending.store(true, std::memory_order_release); }

    bool Showing() { return s_pending.load(std::memory_order_acquire) || s_at >= 0.0; }

    void Tap(const SDL_Event& e)
    {
        if (e.type == SDL_EVENT_FINGER_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_DOWN)
            s_tap.store(true, std::memory_order_release);
    }

    void Draw()
    {
        const double now = Now();
        if (s_pending.exchange(false, std::memory_order_acq_rel))
        {
            s_at = now, s_until = kShown, s_closed = false;
            s_tap.store(false, std::memory_order_release);  // (the tap on Show the credits is not one on it)
            fprintf(stderr, "[port] the credits card is up (%.0f s; a tap closes it)\n", kShown);
        }
        const bool tap = s_tap.exchange(false, std::memory_order_acq_rel);
        if (s_at < 0.0)
            return;
        const double t = now - s_at;
        if (tap && !s_closed && t >= kArm && t < s_until - kOut)
        {
            s_until = t + kOut, s_closed = true;
            fprintf(stderr, "[port] the credits card was closed by a tap after %.1f s\n", t);
        }
        if (t > s_until)
        {
            s_at = -1.0;
            return;
        }
        const float a = float(std::clamp(std::min(t / kIn, (s_until - t) / (s_closed ? kOut : kFade)), 0.0, 1.0));

        const bool es = P().lang == Lang::Es;
        const char* title = "NFS Carbon for Android";
        const std::string lines[] = {
            std::string(es ? "Versión " : "Version ") + Version() + "  \xC2\xB7  " + (es ? "por" : "by") + " khorne-hub",
            es ? "Libre y de código abierto (GPL-3.0)" : "Free and open source (GPL-3.0)",
            std::string(es ? "Descarga oficial:" : "Official download:") + " github.com/khorne-hub/carbon-native",
            es ? "Basado en SpeedBreaker: Carbon, de project(u)" : "Based on SpeedBreaker: Carbon, by project(u)",
        };
        const char* warns[] = {
            es ? "Solo los enlaces que da khorne-hub son oficiales." : "Only the links khorne-hub gives are official.",
            es ? "¿Lo conseguiste en otro lado, lo pagaste o tiene anuncios? No es el oficial."
               : "Got it elsewhere, paid for it or it has ads? It is not the official one.",
        };
        // Sizes in points (port_theme.h), all scaled by k so the card is never wider than 90 % of the screen.
        const ImGuiViewport* vp = ImGui::GetMainViewport();
        const float s = S();
        float k = 1.0f, w = 0.0f;
        for (int pass = 0; pass < 2; pass++)
        {
            w = HudExtent(28 * k, title, 0.05f).x;
            for (const std::string& l : lines)
                w = std::max(w, TextExtent(17 * k, l.c_str()).x);
            for (const char* l : warns)
                w = std::max(w, TextExtent(13.5f * k, l).x);
            const float room = vp->Size.x * 0.9f - 2 * 30 * s * k;
            if (w <= room || w <= 0.0f)
                break;
            k *= room / w;
        }
        const float pad = 30 * s * k, gap = 7 * s * k;
        const float th = TextSize(28 * k), lh = TextSize(17 * k), sh = TextSize(13.5f * k);
        const float h = th + gap * 3 + 4 * (lh + gap) + gap + 2 * (sh + gap * 0.5f);
        const ImVec2 c(vp->Pos.x + vp->Size.x * 0.5f, vp->Pos.y + vp->Size.y * 0.5f);
        const ImVec2 p0(std::floor(c.x - w * 0.5f - pad), std::floor(c.y - h * 0.5f - pad));
        const ImVec2 p1(std::floor(c.x + w * 0.5f + pad), std::floor(c.y + h * 0.5f + pad));
        ImDrawList* d = ImGui::GetForegroundDrawList();  // (over everything: the game, the controls, our menu)
        d->AddRectFilled(ImVec2(p0.x + 4 * s, p0.y + 4 * s), ImVec2(p1.x + 4 * s, p1.y + 4 * s), Alpha(kBg, 0.55f * a));
        Plate(d, p0, p1, 14 * s * k, true, 0.97f * a);
        Brackets(d, ImVec2(p0.x + 7 * s * k, p0.y + 7 * s * k), ImVec2(p1.x - 7 * s * k, p1.y - 7 * s * k), 16 * s * k,
            Alpha(kNeon, 0.8f * a), std::max(1.0f, 1.6f * s * k));
        float y = p0.y + pad;
        const ImVec2 ts = HudExtent(28 * k, title, 0.05f);
        Hud(d, ImVec2(c.x - ts.x * 0.5f, y), 28 * k, Alpha(kText, a), title, 0.7f * a, 0.05f);
        y += th + gap * 1.5f;
        {  // (a neon rule under the title, as the menu's)
            const float half = std::min(w * 0.5f, 160 * s * k);
            NeonLine(d, ImVec2(c.x - half, y), ImVec2(c.x + half, y), kNeon, std::max(1.0f, 1.2f * s * k), a);
        }
        y += gap * 1.5f;
        for (int i = 0; i < 4; i++)
        {
            const ImVec2 ls = TextExtent(17 * k, lines[i].c_str());
            Text(d, ImVec2(c.x - ls.x * 0.5f, y), 17 * k, Alpha(i == 2 ? kNeon : kText, a), lines[i].c_str());
            y += lh + gap;
        }
        y += gap;
        for (const char* l : warns)
        {
            const ImVec2 ws = TextExtent(13.5f * k, l);
            Text(d, ImVec2(c.x - ws.x * 0.5f, y), 13.5f * k, Alpha(kTextDim, a), l);
            y += sh + gap * 0.5f;
        }
    }
}
