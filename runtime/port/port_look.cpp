// SPDX-License-Identifier: GPL-3.0-or-later
// nfsc-android: the picture's look and the test picture (port_look.h).
#ifdef __ANDROID__
#include "port_look.h"
#include "port_settings.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace port::look
{
    namespace
    {
        int s_scene = 0, s_shown = 0;

        constexpr const char* kGlsl = R"(
// nfsc-android: the picture's look (runtime/port/port_look.h).
// look0: the PS1 grid's cells across and down (0: off), the dither's strength, levels a channel - 1
// look1: contrast, saturation, gamma, temperature (-1 cool .. +1 warm)
// look2: the tone table on, sharp pixels on, scanlines, the frame's parity
// look3: the window's pixels a source texel, across and down; the hue's turn (radians), the tint (-1 green .. +1 magenta)
layout(set = 0, binding = 1) uniform sampler2D toneTable;

vec3 lookTone(vec3 c)
{
    vec3 t = clamp(c, 0.0, 1.0) * (255.0 / 256.0) + (0.5 / 256.0);
    return vec3(textureLod(toneTable, vec2(t.r, 0.5), 0.0).r, textureLod(toneTable, vec2(t.g, 0.5), 0.0).g,
        textureLod(toneTable, vec2(t.b, 0.5), 0.0).b);
}

vec3 lookGrade(vec3 c)
{
    if (p.look3.z != 0.0)
    {
        // Round the grey axis (Rodrigues): every colour turned by the same angle on the wheel, the greys kept.
        const vec3 k = vec3(0.57735027);
        float ca = cos(p.look3.z), sa = sin(p.look3.z);
        c = max(c * ca + cross(k, c) * sa + k * dot(k, c) * (1.0 - ca), 0.0);
    }
    float t = p.look1.w, n = p.look3.w;
    c *= vec3(1.0 + 0.10 * t + 0.05 * n, 1.0 + 0.015 * t - 0.11 * n, 1.0 - 0.13 * t + 0.05 * n);
    float l = dot(c, vec3(0.299, 0.587, 0.114));
    c = mix(vec3(l), c, p.look1.y);
    c = clamp((c - 0.5) * p.look1.x + 0.5, 0.0, 1.0);
    return pow(c, vec3(1.0 / p.look1.z));
}

// The 4x4 Bayer matrix's entry (0..15) for a cell.
float lookBayer(vec2 cell)
{
    vec2 q = mod(floor(cell), 4.0);
    vec2 a = mod(q, 2.0), b = floor(q * 0.5);
    return 4.0 * (2.0 * a.x + 3.0 * a.y - 4.0 * a.x * a.y) + (2.0 * b.x + 3.0 * b.y - 4.0 * b.x * b.y);
}

// Each channel cut to look0.w + 1 levels with the cell's Bayer threshold (or
// rounded, with no dither), then the scanlines between the cells' rows (a
// quarter less on every other picture: the flicker).
vec3 lookPs1(vec3 c, vec2 cell)
{
    float th = mix(0.5, (lookBayer(cell) + 0.5) / 16.0, p.look0.z);
    vec3 q = clamp(floor(c * p.look0.w + th) / p.look0.w, 0.0, 1.0);
    float s = 0.5 + 0.5 * cos(6.2831853 * fract(cell.y));
    return q * (1.0 - 0.24 * p.look2.z * s * (1.0 - 0.25 * p.look2.w));
}

#ifdef LOOK_SCALE
// A coordinate in texels moved so that a bilinear sample gives the nearest
// texel, its edge blended over one window pixel (k: window pixels a texel).
float lookSharp(float x, float k)
{
    k = max(k, 1.0);
    float i = floor(x);
    float f = x - i - 0.5;
    float r = 0.5 - 0.5 / k;
    return i + 0.5 + (f - clamp(f, -r, r)) * k;
}
#endif

void main()
{
    uv = uvIn;
    vec2 cell = vec2(0.0);
#ifdef LOOK_SCALE
    if (p.look0.x > 0.0)
    {
        cell = uvIn * p.look0.xy;
        uv = (floor(cell) + 0.5) / p.look0.xy;
    }
    else if (p.look2.y > 0.5)
    {
        vec2 t = uvIn * p.size;
        uv = vec2(lookSharp(t.x, p.look3.x), lookSharp(t.y, p.look3.y)) / p.size;
    }
#endif
    scaleMain();
    vec3 c = color.rgb;
    if (p.look2.x > 0.5)
        c = lookTone(c);
    c = lookGrade(c);
#ifdef LOOK_SCALE
    if (p.look0.x > 0.0)
        c = lookPs1(c, cell);
#endif
    color = vec4(c, color.a);
}
)";

        // --- The test picture ----------------------------------------------
        struct Img
        {
            int w, h;
            std::vector<float> c;  // RGB, 0..1
            Img(int w_, int h_) : w(w_), h(h_), c(size_t(w_) * h_ * 3, 0.0f) {}
            float* At(int x, int y) { return &c[(size_t(y) * w + x) * 3]; }
            void Set(int x, int y, float r, float g, float b)
            {
                float* p = At(x, y);
                p[0] = r, p[1] = g, p[2] = b;
            }
            void Mix(int x, int y, float r, float g, float b, float a)
            {
                if (x < 0 || y < 0 || x >= w || y >= h || a <= 0.0f)
                    return;
                float* p = At(x, y);
                a = std::min(a, 1.0f);
                p[0] += (r - p[0]) * a, p[1] += (g - p[1]) * a, p[2] += (b - p[2]) * a;
            }
            void Add(int x, int y, float r, float g, float b, float a)
            {
                if (x < 0 || y < 0 || x >= w || y >= h || a <= 0.0f)
                    return;
                float* p = At(x, y);
                p[0] += r * a, p[1] += g * a, p[2] += b * a;
            }
            void Rect(float x0, float y0, float x1, float y1, float r, float g, float b, float a = 1.0f)
            {
                for (int y = std::max(0, int(y0)); y < std::min(h, int(std::ceil(y1))); y++)
                    for (int x = std::max(0, int(x0)); x < std::min(w, int(std::ceil(x1))); x++)
                        Mix(x, y, r, g, b, a);
            }
            // A soft light: added, falling off as a Gaussian of radius rad.
            void Glow(float cx, float cy, float rx, float ry, float r, float g, float b, float k)
            {
                for (int y = std::max(0, int(cy - 3 * ry)); y < std::min(h, int(cy + 3 * ry)); y++)
                    for (int x = std::max(0, int(cx - 3 * rx)); x < std::min(w, int(cx + 3 * rx)); x++)
                    {
                        const float dx = (float(x) - cx) / rx, dy = (float(y) - cy) / ry;
                        Add(x, y, r, g, b, k * std::exp(-(dx * dx + dy * dy)));
                    }
            }
            void Ellipse(float cx, float cy, float rx, float ry, float r, float g, float b, float a)
            {
                for (int y = std::max(0, int(cy - ry - 1)); y < std::min(h, int(cy + ry + 2)); y++)
                    for (int x = std::max(0, int(cx - rx - 1)); x < std::min(w, int(cx + rx + 2)); x++)
                    {
                        const float dx = (float(x) + 0.5f - cx) / rx, dy = (float(y) + 0.5f - cy) / ry;
                        const float d = std::sqrt(dx * dx + dy * dy);
                        Mix(x, y, r, g, b, a * std::clamp((1.0f - d) * std::min(rx, ry), 0.0f, 1.0f));
                    }
            }
        };

        float Hash(int x, int y)
        {
            uint32_t n = uint32_t(x) * 374761393u + uint32_t(y) * 668265263u;
            n = (n ^ (n >> 13)) * 1274126177u;
            return float((n ^ (n >> 16)) & 0xFFFF) / 65535.0f;
        }

        // A car seen from behind, centred at cx, its bottom at by, w wide.
        void Car(Img& im, float cx, float by, float w, bool day)
        {
            const float h = w * 0.42f;
            im.Ellipse(cx, by + w * 0.01f, w * 0.62f, w * 0.07f, 0.0f, 0.0f, 0.0f, day ? 0.45f : 0.6f);  // shadow
            im.Rect(cx - w * 0.47f, by - h * 0.32f, cx - w * 0.33f, by + w * 0.02f, 0.02f, 0.02f, 0.025f);  // tyres
            im.Rect(cx + w * 0.33f, by - h * 0.32f, cx + w * 0.47f, by + w * 0.02f, 0.02f, 0.02f, 0.025f);
            const float body0 = day ? 0.08f : 0.05f;
            for (int y = int(by - h * 0.62f); y < int(by - h * 0.08f); y++)
            {
                const float t = (float(y) - (by - h * 0.62f)) / (h * 0.54f);
                const float half = w * (0.48f + 0.02f * std::sin(t * 3.0f));
                const float lit = body0 + (day ? 0.25f : 0.10f) * std::exp(-t * 6.0f);
                for (int x = int(cx - half); x < int(cx + half); x++)
                    im.Mix(x, y, lit, lit * 1.02f, lit * 1.10f, 1.0f);
            }
            // The cabin: a trapezoid of dark glass.
            for (int y = int(by - h); y < int(by - h * 0.62f); y++)
            {
                const float t = (float(y) - (by - h)) / (h * 0.38f);
                const float half = w * (0.28f + 0.14f * t);
                for (int x = int(cx - half); x < int(cx + half); x++)
                {
                    const bool frame = std::fabs(float(x) - cx) > half - w * 0.03f || t < 0.08f;
                    const float g = frame ? body0 : (day ? 0.20f : 0.04f) + 0.10f * t;
                    im.Mix(x, y, g * 0.9f, g, g * 1.15f, 1.0f);
                }
            }
            // Tail lights, the plate.
            for (int side = -1; side <= 1; side += 2)
            {
                const float lx = cx + float(side) * w * 0.36f;
                im.Rect(lx - w * 0.10f, by - h * 0.52f, lx + w * 0.10f, by - h * 0.42f, 0.9f, 0.06f, 0.08f);
                im.Glow(lx, by - h * 0.47f, w * 0.12f, w * 0.05f, 1.0f, 0.12f, 0.10f, day ? 0.25f : 0.8f);
            }
            im.Rect(cx - w * 0.09f, by - h * 0.34f, cx + w * 0.09f, by - h * 0.20f, 0.85f, 0.86f, 0.80f);
            im.Rect(cx - w * 0.42f, by - h * 0.14f, cx + w * 0.42f, by - h * 0.08f, 0.02f, 0.02f, 0.03f);
        }

        // Ramps along the top-left: grey, red, green, blue (banding and the dither show there).
        void Ramps(Img& im)
        {
            const int x0 = 24, y0 = 22, len = 256, hh = 12;
            im.Rect(float(x0 - 4), float(y0 - 4), float(x0 + len + 4), float(y0 + 4 * (hh + 3) + 1), 0.0f, 0.0f, 0.0f, 0.55f);
            for (int k = 0; k < 4; k++)
                for (int x = 0; x < len; x++)
                {
                    const float v = float(x) / float(len - 1);
                    const float r = k == 0 || k == 1 ? v : 0.0f, g = k == 0 || k == 2 ? v : 0.0f, b = k == 0 || k == 3 ? v : 0.0f;
                    for (int y = 0; y < hh; y++)
                        im.Set(x0 + x, y0 + k * (hh + 3) + y, r, g, b);
                }
        }

        void Night(Img& im)
        {
            const int w = im.w, h = im.h;
            const float hy = h * 0.55f, vx = w * 0.5f;
            for (int y = 0; y < h; y++)
                for (int x = 0; x < w; x++)
                {
                    if (y < hy)
                    {
                        const float t = float(y) / hy;
                        im.Set(x, y, 0.02f + 0.13f * t * t, 0.03f + 0.05f * t * t, 0.09f + 0.16f * t * t);
                        if (Hash(x, y) > 0.9993f && t < 0.8f)
                            im.Set(x, y, 0.7f, 0.75f, 0.9f);
                    }
                    else
                        im.Set(x, y, 0.025f, 0.03f, 0.04f);
                }
            im.Glow(w * 0.80f, h * 0.15f, 60, 60, 0.35f, 0.40f, 0.55f, 0.18f);
            im.Ellipse(w * 0.80f, h * 0.15f, 22, 22, 0.88f, 0.92f, 0.98f, 1.0f);
            // The skyline: blocks with windows, a few neon signs.
            int seed = 7;
            for (float x = -20; x < w + 20;)
            {
                const float bw = 40 + 70 * Hash(seed, 1), bh = h * (0.12f + 0.30f * Hash(seed, 2) * (0.4f + 0.6f * std::fabs(x - vx) / vx));
                const float tone = 0.035f + 0.03f * Hash(seed, 3);
                im.Rect(x, hy - bh, x + bw, hy, tone, tone * 1.05f, tone * 1.45f);
                for (float wy = hy - bh + 8; wy < hy - 6; wy += 11)
                    for (float wx = x + 6; wx < x + bw - 8; wx += 9)
                    {
                        const float r = Hash(int(wx), int(wy));
                        if (r > 0.72f)
                        {
                            const bool cool = r > 0.93f;
                            im.Rect(wx, wy, wx + 4, wy + 5, cool ? 0.45f : 0.95f, cool ? 0.85f : 0.72f, cool ? 0.95f : 0.38f, 0.85f);
                        }
                    }
                x += bw + 4;
                seed++;
            }
            struct Sign { float x, y, w, h, r, g, b; };
            const Sign signs[] = { { 0.12f, 0.30f, 90, 22, 1.0f, 0.18f, 0.62f }, { 0.31f, 0.38f, 60, 16, 0.15f, 0.95f, 0.86f },
                { 0.66f, 0.33f, 110, 20, 1.0f, 0.55f, 0.12f }, { 0.88f, 0.41f, 70, 18, 0.25f, 0.60f, 1.0f } };
            for (const Sign& s : signs)
            {
                const float sx = s.x * w, sy = s.y * h;
                im.Glow(sx, sy, s.w, s.h * 2.2f, s.r, s.g, s.b, 0.35f);
                im.Rect(sx - s.w * 0.5f, sy - s.h * 0.5f, sx + s.w * 0.5f, sy + s.h * 0.5f, s.r * 0.6f + 0.4f, s.g * 0.6f + 0.4f, s.b * 0.6f + 0.4f);
                im.Rect(sx - s.w * 0.5f + 3, sy - s.h * 0.5f + 3, sx + s.w * 0.5f - 3, sy + s.h * 0.5f - 3, s.r * 0.35f, s.g * 0.35f, s.b * 0.35f);
            }
            // The road: asphalt, its lines, the signs' light on it.
            for (int y = int(hy); y < h; y++)
            {
                const float t = (float(y) - hy) / (float(h) - hy);
                const float half = 18 + t * w * 0.62f, z = 1.0f / std::max(t, 0.002f);
                for (int x = 0; x < w; x++)
                {
                    const float xr = (float(x) - vx) / half;
                    if (std::fabs(xr) > 1.08f)
                    {
                        im.Set(x, y, 0.02f, 0.025f, 0.03f);
                        continue;
                    }
                    const float n = 0.02f * Hash(x, y);
                    float r = 0.045f + n, g = 0.047f + n, b = 0.055f + n;
                    if (std::fabs(xr) > 1.0f)
                        r = g = b = 0.07f;
                    const float lw = 0.018f;
                    const bool dash = std::fmod(z * 0.9f, 1.0f) < 0.45f;
                    if ((std::fabs(std::fabs(xr) - 0.33f) < lw && dash) || std::fabs(std::fabs(xr) - 0.95f) < lw)
                        r = g = b = 0.78f;
                    im.Set(x, y, r, g, b);
                }
            }
            for (const Sign& s : signs)  // reflections: long smears on the wet road
                im.Glow(vx + (s.x * w - vx) * 0.6f, hy + (h - hy) * 0.35f, s.w * 0.35f, (h - hy) * 0.30f, s.r, s.g, s.b, 0.10f);
            // Street lamps.
            for (int k = 0; k < 6; k++)
                for (int side = -1; side <= 1; side += 2)
                {
                    const float t = 0.08f + 0.17f * float(k), y = hy + (h - hy) * t, half = 18 + t * w * 0.62f;
                    const float x = vx + float(side) * half * 1.25f, ph = 220 * t + 6;
                    im.Rect(x - 1.5f * t - 1, y - ph, x + 1.5f * t + 1, y, 0.06f, 0.06f, 0.07f);
                    im.Glow(x, y - ph, 10 + 40 * t, 8 + 30 * t, 1.0f, 0.72f, 0.38f, 0.55f);
                    im.Glow(x, y, 14 + 60 * t, 4 + 12 * t, 1.0f, 0.70f, 0.35f, 0.12f);
                }
            Car(im, vx, h * 0.93f, w * 0.30f, false);
            Ramps(im);
        }

        void Day(Img& im)
        {
            const int w = im.w, h = im.h;
            const float hy = h * 0.50f, vx = w * 0.5f;
            for (int y = 0; y < h; y++)
                for (int x = 0; x < w; x++)
                {
                    if (y < hy)
                    {
                        const float t = float(y) / hy;
                        im.Set(x, y, 0.34f + 0.52f * t, 0.56f + 0.36f * t, 0.86f + 0.10f * t);
                    }
                    else
                    {
                        const float n = 0.05f * Hash(x / 2, y / 2);
                        im.Set(x, y, 0.84f + n, 0.70f + n, 0.50f + n);
                    }
                }
            im.Glow(w * 0.22f, h * 0.15f, 200, 200, 1.0f, 0.95f, 0.80f, 0.35f);
            im.Ellipse(w * 0.22f, h * 0.15f, 30, 30, 1.0f, 1.0f, 0.97f, 1.0f);
            for (int k = 0; k < 5; k++)  // clouds
            {
                const float cx = w * (0.12f + 0.2f * float(k)), cy = h * (0.08f + 0.06f * float(k % 2));
                for (int j = 0; j < 4; j++)
                    im.Ellipse(cx + float(j) * 34 - 50, cy + (j % 2) * 8, 46, 20, 1.0f, 1.0f, 1.0f, 0.75f);
            }
            // Mesas: a far layer in the haze, a near one of red rock with strata.
            for (int x = 0; x < w; x++)
            {
                const float fx = float(x);
                const float far = hy - h * (0.10f + 0.05f * std::sin(fx * 0.006f) + 0.03f * std::sin(fx * 0.021f + 1.0f));
                const float near = hy - h * (0.04f + 0.10f * std::max(0.0f, std::sin(fx * 0.004f + 2.0f)) + 0.02f * std::sin(fx * 0.05f));
                for (int y = int(far); y < int(hy); y++)
                    im.Mix(x, y, 0.70f, 0.66f, 0.70f, 1.0f);
                for (int y = int(near); y < int(hy); y++)
                {
                    const float t = (float(y) - near) / std::max(1.0f, hy - near);
                    const float strata = 0.06f * std::sin(float(y) * 0.45f);
                    im.Mix(x, y, 0.76f - 0.2f * t + strata, 0.42f - 0.12f * t + strata * 0.6f, 0.24f - 0.08f * t, 1.0f);
                }
            }
            for (int y = int(hy); y < h; y++)
            {
                const float t = (float(y) - hy) / (float(h) - hy);
                const float half = 14 + t * w * 0.58f, z = 1.0f / std::max(t, 0.002f);
                for (int x = 0; x < w; x++)
                {
                    const float xr = (float(x) - vx) / half;
                    if (std::fabs(xr) > 1.0f)
                        continue;
                    const float n = 0.03f * Hash(x, y);
                    float r = 0.40f + n, g = 0.40f + n, b = 0.42f + n;
                    const float lw = 0.016f;
                    if (std::fabs(xr) < lw * 1.3f && std::fmod(z * 0.9f, 1.0f) < 0.5f)
                        r = 0.98f, g = 0.80f, b = 0.20f;
                    if (std::fabs(std::fabs(xr) - 0.94f) < lw)
                        r = g = b = 0.96f;
                    im.Set(x, y, r, g, b);
                }
            }
            Car(im, vx, h * 0.93f, w * 0.30f, true);
            Ramps(im);
        }
    }

    Params Current()
    {
        const Prefs& p = P();
        Params o;
        o.contrast = std::clamp(p.contrast, 0.5f, 1.5f);
        o.saturation = std::clamp(p.saturation, 0.0f, 2.0f);
        o.gamma = std::clamp(p.gamma, 0.6f, 1.6f);
        o.temperature = std::clamp(p.temperature, -1.0f, 1.0f);
        o.hue = std::clamp(p.hue, -180.0f, 180.0f) * 3.14159265f / 180.0f;
        o.tint = std::clamp(p.tint, -1.0f, 1.0f);
        o.ps1 = p.ps1;
        o.sharp = p.sharpPixels && !p.ps1;
        o.ps1Lines = float(std::clamp(p.ps1Lines, 120, 720));
        o.ps1Levels = float((1 << std::clamp(p.ps1Bits, 2, 8)) - 1);
        o.ps1Dither = std::clamp(p.ps1Dither, 0.0f, 1.0f);
        o.ps1Scan = std::clamp(p.ps1Scan, 0.0f, 1.0f);
        const bool neutral = std::fabs(o.contrast - 1.0f) < 0.005f && std::fabs(o.saturation - 1.0f) < 0.005f && std::fabs(o.gamma - 1.0f) < 0.005f &&
            std::fabs(o.temperature) < 0.005f && std::fabs(o.hue) < 0.001f && std::fabs(o.tint) < 0.005f;
        o.active = o.ps1 || o.sharp || !neutral;
        return o;
    }

    void Pack(const Params& p, float out[16], uint32_t w, uint32_t h, int32_t dw, int32_t dh, bool tone, uint64_t frame)
    {
        const float rows = p.ps1 ? std::min(p.ps1Lines, float(std::max(dh, 1))) : 0.0f;
        const float cols = p.ps1 ? std::round(rows * float(dw) / float(std::max(dh, 1))) : 0.0f;
        const float v[16] = { cols, rows, p.ps1Dither, p.ps1Levels, p.contrast, p.saturation, p.gamma, p.temperature, tone ? 1.0f : 0.0f,
            p.sharp ? 1.0f : 0.0f, p.ps1Scan, float(frame & 1), float(dw) / float(std::max(w, 1u)), float(dh) / float(std::max(h, 1u)), p.hue, p.tint };
        std::copy(v, v + 16, out);
    }

    const char* Glsl() { return kGlsl; }

    void SetPreviewScene(int scene) { s_scene = std::clamp(scene, 0, 2); }
    int PreviewScene() { return s_scene; }

    void UpdatePreview()
    {
        if (s_scene == s_shown)
            return;
        s_shown = s_scene;
        if (s_scene == 0)
            video::ClearPortPicture();
        else
            video::SubmitPortPicture(TestScene(s_scene, 1280, 720), 1280, 720);
    }

    std::vector<uint32_t> TestScene(int scene, uint32_t w, uint32_t h)
    {
        Img im{ int(w), int(h) };
        if (scene == 2)
            Day(im);
        else
            Night(im);
        std::vector<uint32_t> out(size_t(w) * h);
        for (size_t i = 0; i < out.size(); i++)
        {
            auto q = [&](int k) { return uint32_t(std::clamp(im.c[i * 3 + k], 0.0f, 1.0f) * 255.0f + 0.5f); };
            out[i] = 0xFF000000u | (q(0) << 16) | (q(1) << 8) | q(2);
        }
        return out;
    }
}
#endif
