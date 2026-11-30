// SpeedBreaker runtime. GPL-3.0-or-later (see COPYING). See video/frame_gen.h.
//
// nfsc-android: the made picture between two of the game's (the project's own
// design, as the MH ports' frame generation). The game gives no motion
// vectors, so they come from the two pictures alone:
//
//  1. luma pyramid: each picture's luma at 1/4, 1/8, 1/16 and 1/32 of its size
//     (box averages, one pass), kept for the next pair; 1/4's green is the
//     HUD's mask (a texel touching one of this picture's HUD boxes);
//  2. a full search at 1/32, one vector per 64x64 pixels: every whole motion
//     of up to 6 texels each way (192 pixels a game frame), the motion split
//     between the two pictures (A at c - floor(v / 2), B at c + v - floor(v /
//     2)), a 4x4 window;
//  3. at 1/16, 1/8 and 1/4 each level takes the four vectors of the coarser one
//     round the block, their mix and no motion, the best a 3x3 step further,
//     and at 1/4 below a texel by a parabola through its neighbours' costs; a
//     small cost for leaving the coarser level's mix keeps flat parts (sky,
//     road) moving with what is round them;
//  4. a 3x3 median of the field;
//  5. the picture: each pixel takes A at x - t v and B at x + (1 - t) v, their
//     average where they agree; where they don't, the pairs along the four
//     block vectors round it and along no motion are tried and the best taken,
//     and if none agrees (something uncovered or covered) a median with A and
//     B's blend at x. Pixels the same in A and B
//     and pixels inside a HUD box take B's own, unwarped, and no sample lands
//     in a HUD box; where the match is poor (a cut, smoke, a flash) B's own.
//     The same pass copies B into the history (the next pair's A).
// Ten compute dispatches: the last at the picture's size (five reads, two
// writes a pixel), the rest at a quarter of it and less.
//
// Tests (env.txt):
//   NFSC_FRAMEGEN_EVAL=<n>    n quality samples: the picture between two game
//                             pictures two apart, against the real one between
//                             them (PSNR in the log; with NFSC_FRAMEGEN_DIR the
//                             four as PPM: a, truth, b, made). One every
//                             NFSC_FRAMEGEN_EVAL_EVERY (20) game pictures; the
//                             game's own picture is shown then.
//   NFSC_FRAMEGEN_SHOTS=<n>   n made pictures as shown, with the two they come
//                             from (PPM in NFSC_FRAMEGEN_DIR), one every
//                             NFSC_FRAMEGEN_SHOTS_EVERY (60) made pictures.
//   NFSC_FRAMEGEN_CONF=lo,hi  the poor-match cost range (0.10,0.25).
#include <stdafx.h>
#include "frame_gen.h"

#include <gpu/push_fallback.h>
#include <gpu/render_pass_fallback.h>
#include <gpu/renderer.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <string>
#include <thread>
#include <vector>

namespace video::framegen
{
    namespace
    {
        // ============================================================ shaders
        const char* kLevels = R"(#version 460
layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 0) uniform sampler2D src;
layout(set = 0, binding = 1, rgba8) uniform writeonly image2D l1;
layout(set = 0, binding = 2, rgba8) uniform writeonly image2D l2;
layout(set = 0, binding = 3, rgba8) uniform writeonly image2D l3;
layout(set = 0, binding = 4, rgba8) uniform writeonly image2D l4;
// inv: 1 / the picture's size; s1: 1/4's size; n: the HUD's boxes, each x0 | y0 << 16, x1 | y1 << 16 (pixels)
layout(push_constant) uniform P { vec2 inv; ivec2 s1; uint n; uint p0; uint p1; uint p2; uvec2 hud[12]; } pc;
shared float s[64];
void main()
{
    ivec2 p = ivec2(gl_GlobalInvocationID.xy), l = ivec2(gl_LocalInvocationID.xy);
    int i = l.y * 8 + l.x;
    vec2 o = vec2(p) * 4.0;
    vec4 t = texture(src, (o + vec2(1.0, 1.0)) * pc.inv) + texture(src, (o + vec2(3.0, 1.0)) * pc.inv)
           + texture(src, (o + vec2(1.0, 3.0)) * pc.inv) + texture(src, (o + vec2(3.0, 3.0)) * pc.inv);
    float v = dot(t.rgb * 0.25, vec3(0.299, 0.587, 0.114));
    vec4 px = vec4(o, o + 4.0);
    float hm = 0.0;
    for (uint k = 0u; k < pc.n; k++)
    {
        uvec2 b = pc.hud[k];
        vec4 r = vec4(float(b.x & 0xFFFFu), float(b.x >> 16), float(b.y & 0xFFFFu), float(b.y >> 16));
        if (px.x < r.z && px.z > r.x && px.y < r.w && px.w > r.y)
            hm = 1.0;
    }
    ivec2 s1 = pc.s1, s2 = (s1 + 1) / 2, s3 = (s2 + 1) / 2, s4 = (s3 + 1) / 2;
    if (p.x < s1.x && p.y < s1.y)
        imageStore(l1, p, vec4(v, hm, 0.0, 1.0));
    s[i] = v;
    barrier();
    if ((l.x & 1) == 0 && (l.y & 1) == 0)
    {
        float m = (s[i] + s[i + 1] + s[i + 8] + s[i + 9]) * 0.25;
        ivec2 q = p / 2;
        if (q.x < s2.x && q.y < s2.y)
            imageStore(l2, q, vec4(m, 0.0, 0.0, 1.0));
        s[i] = m;
    }
    barrier();
    if ((l.x & 3) == 0 && (l.y & 3) == 0)
    {
        float m = (s[i] + s[i + 2] + s[i + 16] + s[i + 18]) * 0.25;
        ivec2 q = p / 4;
        if (q.x < s3.x && q.y < s3.y)
            imageStore(l3, q, vec4(m, 0.0, 0.0, 1.0));
        s[i] = m;
    }
    barrier();
    if (i == 0)
    {
        float m = (s[0] + s[4] + s[32] + s[36]) * 0.25;
        ivec2 q = p / 8;
        if (q.x < s4.x && q.y < s4.y)
            imageStore(l4, q, vec4(m, 0.0, 0.0, 1.0));
    }
}
)";

        // The mean absolute difference of the 4x4 texels round the block's centre c (a texel corner) between A and B
        // for the whole motion v (texels of the level), split between the two: A at c - floor(v / 2), B at
        // c + v - floor(v / 2), so v takes every whole texel. Each gather takes the 2x2 texels round a corner.
#define FG_SAD                                                                                            \
    "float sad4(vec2 c, vec2 v)\n"                                                                        \
    "{\n"                                                                                                 \
    "    vec2 h = floor(v * 0.5), ca = c - h, cb = c + v - h;\n"                                          \
    "    float s = 0.0;\n"                                                                                \
    "    for (int j = 0; j < 2; j++)\n"                                                                   \
    "        for (int i = 0; i < 2; i++)\n"                                                               \
    "        {\n"                                                                                         \
    "            vec2 o = vec2(float(i * 2 - 1), float(j * 2 - 1));\n"                                    \
    "            vec4 d = abs(textureGather(la, (ca + o) * pc.a.xy) - textureGather(lb, (cb + o) * pc.a.xy));\n" \
    "            s += d.x + d.y + d.z + d.w;\n"                                                           \
    "        }\n"                                                                                         \
    "    return s * 0.0625;\n"                                                                            \
    "}\n"

        // The top of the pyramid (1/32): one vector per 2x2 texels, every whole motion of up to R texels each way,
        // a hair's preference for less motion. Out: the motion from A to B in pixels, its cost.
        const char* kSearch = "#version 460\nlayout(local_size_x = 8, local_size_y = 8) in;\n"
            "layout(set = 0, binding = 0) uniform sampler2D la;\n"
            "layout(set = 0, binding = 1) uniform sampler2D lb;\n"
            "layout(set = 0, binding = 2, rgba16f) uniform writeonly image2D vo;\n"
            "layout(push_constant) uniform P { vec4 a; vec4 b; } pc;  // a: 1 / the level's size, the field's size; b.x: pixels a texel, b.y: R\n"
            FG_SAD
            "void main()\n"
            "{\n"
            "    ivec2 p = ivec2(gl_GlobalInvocationID.xy);\n"
            "    if (p.x >= int(pc.a.z) || p.y >= int(pc.a.w))\n"
            "        return;\n"
            "    vec2 c = vec2(p) * 2.0 + 1.0;\n"
            "    int r = int(pc.b.y);\n"
            "    float best = 1e9;\n"
            "    vec2 bv = vec2(0.0);\n"
            "    for (int y = -r; y <= r; y++)\n"
            "        for (int x = -r; x <= r; x++)\n"
            "        {\n"
            "            vec2 v = vec2(float(x), float(y));\n"
            "            float s = sad4(c, v) + 0.0005 * (abs(v.x) + abs(v.y));\n"
            "            if (s < best)\n"
            "            {\n"
            "                best = s;\n"
            "                bv = v;\n"
            "            }\n"
            "        }\n"
            "    imageStore(vo, p, vec4(bv * pc.b.x, best, 0.0));\n"
            "}\n";

        // A finer level: one vector per bs x bs texels; candidates the parent level's four vectors round the block,
        // their bilinear mix and no motion, the best taken a 3x3 step further (and, at the last level, below a texel
        // by a parabola through its neighbours' costs); a small cost for leaving the parents' mix.
        const char* kRefine = "#version 460\nlayout(local_size_x = 8, local_size_y = 8) in;\n"
            "layout(set = 0, binding = 0) uniform sampler2D la;\n"
            "layout(set = 0, binding = 1) uniform sampler2D lb;\n"
            "layout(set = 0, binding = 2) uniform sampler2D vp;\n"
            "layout(set = 0, binding = 3, rgba16f) uniform writeonly image2D vo;\n"
            "layout(push_constant) uniform P { vec4 a; vec4 b; vec4 c; } pc;\n"
            "// a: 1 / the level's size, the field's size; b: pixels a texel, texels a block, the parent field's size;\n"
            "// c.x: pixels a parent block, c.y: the cost of leaving the parents' mix (a texel), c.z: 1 at the last level\n"
            FG_SAD
            "vec2 pm;\n"
            "float cost(vec2 c, vec2 v) { return sad4(c, v) + pc.c.y * length(v - pm); }\n"
            "void main()\n"
            "{\n"
            "    ivec2 p = ivec2(gl_GlobalInvocationID.xy);\n"
            "    if (p.x >= int(pc.a.z) || p.y >= int(pc.a.w))\n"
            "        return;\n"
            "    vec2 c = vec2(p) * pc.b.y + pc.b.y * 0.5;\n"
            "    vec2 q = c * pc.b.x / pc.c.x - 0.5;\n"
            "    ivec2 q0 = ivec2(floor(q)), hi = ivec2(pc.b.zw) - 1;\n"
            "    vec2 f = q - vec2(q0);\n"
            "    vec2 p00 = texelFetch(vp, clamp(q0, ivec2(0), hi), 0).xy / pc.b.x;\n"
            "    vec2 p10 = texelFetch(vp, clamp(q0 + ivec2(1, 0), ivec2(0), hi), 0).xy / pc.b.x;\n"
            "    vec2 p01 = texelFetch(vp, clamp(q0 + ivec2(0, 1), ivec2(0), hi), 0).xy / pc.b.x;\n"
            "    vec2 p11 = texelFetch(vp, clamp(q0 + ivec2(1, 1), ivec2(0), hi), 0).xy / pc.b.x;\n"
            "    pm = mix(mix(p00, p10, f.x), mix(p01, p11, f.x), f.y);\n"
            "    vec2 cand[6];\n"
            "    cand[0] = floor(pm + 0.5); cand[1] = floor(p00 + 0.5); cand[2] = floor(p10 + 0.5);\n"
            "    cand[3] = floor(p01 + 0.5); cand[4] = floor(p11 + 0.5); cand[5] = vec2(0.0);\n"
            "    float best = 1e9;\n"
            "    vec2 bv = vec2(0.0);\n"
            "    for (int i = 0; i < 6; i++)\n"
            "    {\n"
            "        float s = cost(c, cand[i]);\n"
            "        if (s < best)\n"
            "        {\n"
            "            best = s;\n"
            "            bv = cand[i];\n"
            "        }\n"
            "    }\n"
            "    float s3[9];\n"
            "    int bi = 4;\n"
            "    for (int y = -1; y <= 1; y++)\n"
            "        for (int x = -1; x <= 1; x++)\n"
            "        {\n"
            "            int k = (y + 1) * 3 + x + 1;\n"
            "            s3[k] = k == 4 ? best : cost(c, bv + vec2(float(x), float(y)));\n"
            "            if (s3[k] < s3[bi])\n"
            "                bi = k;\n"
            "        }\n"
            "    vec2 sub = vec2(0.0);\n"
            "    if (bi == 4 && pc.c.z > 0.5)\n"
            "    {\n"
            "        float dx = s3[3] - 2.0 * s3[4] + s3[5], dy = s3[1] - 2.0 * s3[4] + s3[7];\n"
            "        if (dx > 1e-5)\n"
            "            sub.x = clamp(0.5 * (s3[3] - s3[5]) / dx, -0.5, 0.5);\n"
            "        if (dy > 1e-5)\n"
            "            sub.y = clamp(0.5 * (s3[1] - s3[7]) / dy, -0.5, 0.5);\n"
            "    }\n"
            "    bv += vec2(float(bi % 3 - 1), float(bi / 3 - 1));\n"
            "    imageStore(vo, p, vec4((bv + sub) * pc.b.x, s3[bi], 0.0));\n"
            "}\n";

        // The last field's 3x3 median, each component on its own, and in w its confidence (nfsc-fg60): a vector of
        // more than a few pixels that few of its 5x5 neighbours in the field move with (a cluster of stray vectors:
        // an animated light strip matched to the road somewhere else, a palm's trunk across a flat sky), or one far
        // from the picture's own motion (more than a.z-a.w pixels from the median of a 5x3 grid of the field: a sign
        // torn into pieces by vectors of 150-200 pixels where everything round it moved 16; a camera turn moves
        // everything alike and stays trusted), is trusted less; the made picture is A and B's blend there
        // (kCompose). a.w 0: all trusted.
        const char* kClean = R"(#version 460
layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 0) uniform sampler2D vi;
layout(set = 0, binding = 1, rgba16f) uniform writeonly image2D vo;
layout(push_constant) uniform P { vec4 a; } pc;  // a.xy: the field's size; a.zw: the motion (pixels) trusted less from, not at all from
#define S(i, j) { vec4 lo = min(v[i], v[j]); v[j] = max(v[i], v[j]); v[i] = lo; }
void main()
{
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    if (p.x >= int(pc.a.x) || p.y >= int(pc.a.y))
        return;
    ivec2 hi = ivec2(pc.a.xy) - 1;
    vec4 v[9];
    for (int y = -1; y <= 1; y++)
        for (int x = -1; x <= 1; x++)
            v[(y + 1) * 3 + x + 1] = texelFetch(vi, clamp(p + ivec2(x, y), ivec2(0), hi), 0);
    S(1, 2) S(4, 5) S(7, 8) S(0, 1) S(3, 4) S(6, 7) S(1, 2) S(4, 5) S(7, 8) S(0, 3) S(5, 8) S(4, 7) S(3, 6)
    S(1, 4) S(2, 5) S(4, 7) S(4, 2) S(6, 4) S(4, 2)
    vec4 m = v[4];
    float c = 1.0;
    if (pc.a.w > 0.0)
    {
        float mag = length(m.xy), tol = 4.0 + 0.25 * mag, n = 0.0;
        for (int y = -2; y <= 2; y++)
            for (int x = -2; x <= 2; x++)
                n += distance(texelFetch(vi, clamp(p + ivec2(x, y), ivec2(0), hi), 0).xy, m.xy) < tol ? 1.0 : 0.0;
        c = 1.0 - smoothstep(6.0, 12.0, mag) * (1.0 - smoothstep(0.24, 0.44, n / 25.0));
        vec2 g[15];
        for (int j = 0; j < 3; j++)
            for (int i = 0; i < 5; i++)
                g[j * 5 + i] = texelFetch(vi, ivec2((i + 1) * (hi.x + 1) / 6, (j + 1) * (hi.y + 1) / 4), 0).xy;
        vec2 med = vec2(0.0);
        for (int k = 0; k < 15; k++)
        {
            int lx = 0, ly = 0, ex = 0, ey = 0;
            for (int q = 0; q < 15; q++)
            {
                lx += g[q].x < g[k].x ? 1 : 0;
                ex += g[q].x == g[k].x ? 1 : 0;
                ly += g[q].y < g[k].y ? 1 : 0;
                ey += g[q].y == g[k].y ? 1 : 0;
            }
            if (lx <= 7 && lx + ex > 7)
                med.x = g[k].x;
            if (ly <= 7 && ly + ey > 7)
                med.y = g[k].y;
        }
        c *= 1.0 - smoothstep(pc.a.z, pc.a.w, distance(m.xy, med));
    }
    imageStore(vo, p, vec4(m.xyz, c));
}
)";

        // The made picture, and B into the history. Each pixel takes the pair along the field's vector there (A at
        // x - t v, B at x + (1 - t) v); where that pair disagrees (an edge between two motions, where the mix of the
        // vectors round it fits neither; a flat sky with a stray vector) the pairs along the four block vectors round
        // the pixel and along no motion are tried too, and the one that agrees best is taken (measured: a palm's
        // trunk across the sky next to the mirror's frame left a dark blob with the frame's ghost in it).
        const char* kCompose = R"(#version 460
layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 0) uniform sampler2D pa;
layout(set = 0, binding = 1) uniform sampler2D pb;
layout(set = 0, binding = 2) uniform sampler2D vf;
layout(set = 0, binding = 3, rgba8) uniform writeonly image2D gen;
layout(set = 0, binding = 4, rgba8) uniform writeonly image2D hist;
layout(set = 0, binding = 5) uniform sampler2D hm;  // B's 1/4 level: its green, the HUD's mask
layout(push_constant) uniform P { vec4 a; vec4 b; vec4 c; vec4 d; } u;
// a: size, 1 / size; b: t, 1 = make the picture (0: B into the history only), the same-pixel threshold, 1 = B not
// into the history (a second picture of the pair: it is there);
// c: 1 / the field's size in pixels, the poor-match cost range; d.x: what a candidate pays a pixel of its vector's
// distance from the field's own there (nfsc-fg60: a stray vector two blocks away that happens to match road with road
// hid a light strip just coming into view)
bool in_hud(vec2 x) { return texelFetch(hm, ivec2(x * 0.25), 0).g > 0.5; }
float maxc(vec4 d) { return max(max(d.r, d.g), d.b); }
vec4 med3(vec4 a, vec4 b, vec4 c) { return max(min(a, b), min(max(a, b), c)); }
bool inside(vec2 x) { return all(greaterThanEqual(x, vec2(0.0))) && all(lessThan(x, u.a.xy)) && !in_hud(x); }
// The pair along v and how much it disagrees (0.5 with one side off the picture or in the HUD, 2 with both).
float pair(vec2 x, vec2 v, float t, out vec4 a, out vec4 b, out bool oa, out bool ob)
{
    vec2 xa = x - t * v, xb = x + (1.0 - t) * v;
    oa = inside(xa);
    ob = inside(xb);
    a = texture(pa, xa * u.a.zw);
    b = texture(pb, xb * u.a.zw);
    return oa && ob ? maxc(abs(a - b)) : oa || ob ? 0.5 : 2.0;
}
void main()
{
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    if (p.x >= int(u.a.x) || p.y >= int(u.a.y))
        return;
    vec4 c1 = texelFetch(pb, p, 0);
    if (u.b.w < 0.5)
        imageStore(hist, p, vec4(c1.rgb, 1.0));
    if (u.b.y < 0.5)
        return;
    vec4 c0 = texelFetch(pa, p, 0);
    vec2 x = vec2(p) + 0.5;
    vec4 o = c1;
    if (maxc(abs(c1 - c0)) > u.b.z && !in_hud(x))
    {
        vec4 m = texture(vf, x * u.c.xy);
        float t = u.b.x;
        vec4 a, b;
        bool oa, ob;
        float e = pair(x, m.xy, t, a, b, oa, ob);
        if (e > 0.04)
        {
            ivec2 hi = textureSize(vf, 0) - 1, q0 = ivec2(floor(x * u.c.xy * vec2(textureSize(vf, 0)) - 0.5));
            for (int k = 0; k < 5; k++)
            {
                vec2 v = k < 4 ? texelFetch(vf, clamp(q0 + ivec2(k & 1, k >> 1), ivec2(0), hi), 0).xy : vec2(0.0);
                vec4 ak, bk;
                bool oak, obk;
                float ek = pair(x, v, t, ak, bk, oak, obk) + (k < 4 ? 0.005 : 0.02) + u.d.x * distance(v, m.xy);
                if (ek < e)
                {
                    e = ek;
                    a = ak, b = bk, oa = oak, ob = obk;
                }
            }
        }
        vec4 g = c1;
        if (oa && ob)
            g = mix(mix(a, b, t), med3(a, b, mix(c0, c1, t)), smoothstep(0.04, 0.12, e));
        else if (oa)
            g = a;
        else if (ob)
            g = b;
        // A field vector trusted less (kClean's w, bilinear: soft edges): A and B's blend, a brief double image,
        // instead of broken pieces.
        g = mix(mix(c0, c1, t), g, m.w);
        o = mix(g, c1, smoothstep(u.c.z, u.c.w, m.z));
    }
    imageStore(gen, p, vec4(o.rgb, 1.0));
}
)";

        // ============================================================ Vulkan objects
        struct Pass
        {
            VkDescriptorSetLayout set = VK_NULL_HANDLE;
            VkPipelineLayout layout = VK_NULL_HANDLE;
            VkPipeline pipe = VK_NULL_HANDLE;
        };
        struct Img
        {
            VkImage image = VK_NULL_HANDLE;
            VkDeviceMemory memory = VK_NULL_HANDLE;
            VkImageView view = VK_NULL_HANDLE;
            bool fresh = false;  // not yet in VK_IMAGE_LAYOUT_GENERAL
        };
        constexpr uint32_t kSlots = 4;

        struct State
        {
            int tried = 0;  // 1 ready, -1 failed (never again this session)
            VkDevice device = VK_NULL_HANDLE;
            Pass levels, search, refine, clean, compose;
            VkSampler nearest = VK_NULL_HANDLE, linear = VK_NULL_HANDLE;
            uint32_t w = 0, h = 0, lw[5] = {}, lh[5] = {}, fw[5] = {}, fh[5] = {};
            Img hist[3], lv[3][5], fd[5], vm, gen[3];  // gen[1], gen[2]: more pictures of a pair (made when first asked for)
            int ring = 0;  // the newest history slot
            int have = 0;  // pictures in a row the history holds
            std::vector<VkImageView> views[kSlots];  // the game's pictures' views, per frame slot
            // GPU time
            VkQueryPool queries = VK_NULL_HANDLE;
            float tsPeriod = 1.0f;
            bool timed[kSlots] = {};
            int timedMore[kSlots] = {};  // more pictures of the pair timed in that slot
            Stats stats;
            // tests
            int evalLeft = 0, evalEvery = 20, shotsLeft = 0, shotsEvery = 60;
            uint64_t pictures = 0, evalAt = 0, madeCount = 0;
            int sampleNo = 0;
            std::string dir;
            VkBuffer readback = VK_NULL_HANDLE;
            VkDeviceMemory readbackMemory = VK_NULL_HANDLE;
            void* readbackMapped = nullptr;
            int pendingSlot = -1;  // the slot whose commands copy a sample (-1: none)
            int pendingKind = 0;   // 1 a quality sample (a, truth, b, made), 2 a shot (a, made, b)
            float pendingT = 0.5f;
            float conf[2] = { 0.10f, 0.25f };
            // NFSC_FRAMEGEN_SAFE (nfsc-fg60): the field's confidence and the candidates' distance cost; 0 off, 1 on,
            // 2 in turns of safeAlt seconds (on first); safeNow: this pair's.
            int safeMode = 1;
            double safeAlt = 20.0;
            bool safeNow = true;
            double gpuEma = 0.0;  // RecentGpuMs
        };
        State s;
        Gpu s_gpu;

        bool MakePass(const char* glsl, const char* name, const VkDescriptorType* types, uint32_t n, uint32_t push, Pass& out)
        {
            std::string log;
            std::vector<uint32_t> spirv = gpu::renderer::CompileShader(glsl, 2, log);
            if (spirv.empty())
            {
                fprintf(stderr, "[framegen] %s: its shader failed to compile:\n%s\n", name, log.c_str());
                return false;
            }
            VkShaderModuleCreateInfo smci{ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
            smci.codeSize = spirv.size() * 4;
            smci.pCode = spirv.data();
            VkShaderModule module = VK_NULL_HANDLE;
            if (vkCreateShaderModule(s.device, &smci, nullptr, &module) != VK_SUCCESS)
                return false;
            VkDescriptorSetLayoutBinding b[8];
            for (uint32_t i = 0; i < n; i++)
                b[i] = { i, types[i], 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr };
            VkDescriptorSetLayoutCreateInfo dslci{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
            dslci.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
            dslci.bindingCount = n;
            dslci.pBindings = b;
            pushfb::CreateDescriptorSetLayout(s.device, &dslci, nullptr, &out.set);
            VkPushConstantRange range{ VK_SHADER_STAGE_COMPUTE_BIT, 0, push };
            VkPipelineLayoutCreateInfo plci{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
            plci.setLayoutCount = 1;
            plci.pSetLayouts = &out.set;
            plci.pushConstantRangeCount = 1;
            plci.pPushConstantRanges = &range;
            pushfb::CreatePipelineLayout(s.device, &plci, nullptr, &out.layout);
            VkComputePipelineCreateInfo cpci{ VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
            cpci.stage = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, module, "main", nullptr };
            cpci.layout = out.layout;
            const VkResult r = vkCreateComputePipelines(s.device, VK_NULL_HANDLE, 1, &cpci, nullptr, &out.pipe);
            vkDestroyShaderModule(s.device, module, nullptr);
            return r == VK_SUCCESS;
        }

        bool Setup()
        {
            if (s.tried)
                return s.tried > 0;
            s.tried = -1;
            constexpr VkDescriptorType T = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, O = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
            static const VkDescriptorType levelsT[] = { T, O, O, O, O }, searchT[] = { T, T, O }, refineT[] = { T, T, T, O },
                                          cleanT[] = { T, O }, composeT[] = { T, T, T, O, O, T };
            if (!MakePass(kLevels, "the luma levels", levelsT, 5, 128, s.levels) || !MakePass(kSearch, "the search", searchT, 3, 32, s.search) ||
                !MakePass(kRefine, "the refinement", refineT, 4, 48, s.refine) || !MakePass(kClean, "the median", cleanT, 2, 16, s.clean) ||
                !MakePass(kCompose, "the made picture", composeT, 6, 64, s.compose))
            {
                fprintf(stderr, "[framegen] its shaders could not be made: no pictures made this session\n");
                return false;
            }
            VkSamplerCreateInfo sci{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
            sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            sci.magFilter = sci.minFilter = VK_FILTER_NEAREST;
            vkCreateSampler(s.device, &sci, nullptr, &s.nearest);
            sci.magFilter = sci.minFilter = VK_FILTER_LINEAR;
            vkCreateSampler(s.device, &sci, nullptr, &s.linear);
            // GPU time: five timestamps a frame slot (the start, the pair's picture, its more pictures, after the luma levels and
            // after the field), where the queue has them.
            uint32_t families = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(s_gpu.physical, &families, nullptr);
            std::vector<VkQueueFamilyProperties> props(families);
            vkGetPhysicalDeviceQueueFamilyProperties(s_gpu.physical, &families, props.data());
            VkPhysicalDeviceProperties dp;
            vkGetPhysicalDeviceProperties(s_gpu.physical, &dp);
            s.tsPeriod = dp.limits.timestampPeriod;
            if (s_gpu.queueFamily < families && props[s_gpu.queueFamily].timestampValidBits > 0 && s.tsPeriod > 0.0f)
            {
                VkQueryPoolCreateInfo qi{ VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
                qi.queryType = VK_QUERY_TYPE_TIMESTAMP;
                qi.queryCount = kSlots * 5;
                if (vkCreateQueryPool(s.device, &qi, nullptr, &s.queries) != VK_SUCCESS)
                    s.queries = VK_NULL_HANDLE;
            }
            // Tests.
            auto env = [](const char* k, int d) { const char* v = std::getenv(k); return v ? std::atoi(v) : d; };
            s.evalLeft = std::max(0, env("NFSC_FRAMEGEN_EVAL", 0));
            s.evalEvery = std::max(3, env("NFSC_FRAMEGEN_EVAL_EVERY", 20));
            s.shotsLeft = std::max(0, env("NFSC_FRAMEGEN_SHOTS", 0));
            s.shotsEvery = std::max(1, env("NFSC_FRAMEGEN_SHOTS_EVERY", 60));
            if (const char* d = std::getenv("NFSC_FRAMEGEN_DIR"))
            {
                s.dir = d;
                std::error_code ec;
                std::filesystem::create_directories(s.dir, ec);
            }
            if (const char* c = std::getenv("NFSC_FRAMEGEN_CONF"))
            {
                float lo = 0, hi = 0;
                if (sscanf(c, "%f,%f", &lo, &hi) == 2 && hi > lo)
                    s.conf[0] = lo, s.conf[1] = hi;
            }
            if (const char* v = std::getenv("NFSC_FRAMEGEN_SAFE"))
            {
                if (std::strncmp(v, "alt", 3) == 0)
                {
                    s.safeMode = 2;
                    if (v[3] == ':')
                        s.safeAlt = std::max(2.0, std::atof(v + 4));
                }
                else
                    s.safeMode = v[0] == '0' ? 0 : 1;
            }
            s.tried = 1;
            fprintf(stderr, "[framegen] ready (GPU time %s)%s\n", s.queries ? "measured" : "not measurable on this queue",
                s.evalLeft || s.shotsLeft ? std::format("; tests: {} quality samples every {} pictures, {} shots every {} made pictures, to {}",
                    s.evalLeft, s.evalEvery, s.shotsLeft, s.shotsEvery, s.dir.empty() ? "(no folder: the log only)" : s.dir).c_str() : "");
            return true;
        }

        bool MakeImg(Img& im, VkFormat format, uint32_t w, uint32_t h, VkImageUsageFlags extra = 0)
        {
            im = {};
            VkImageCreateInfo ii{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
            ii.imageType = VK_IMAGE_TYPE_2D;
            ii.format = format;
            ii.extent = { w, h, 1 };
            ii.mipLevels = 1;
            ii.arrayLayers = 1;
            ii.samples = VK_SAMPLE_COUNT_1_BIT;
            ii.tiling = VK_IMAGE_TILING_OPTIMAL;
            ii.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | extra;
            if (rpfb::CreateImage(s.device, &ii, nullptr, &im.image) != VK_SUCCESS)
                return false;
            VkMemoryRequirements req;
            vkGetImageMemoryRequirements(s.device, im.image, &req);
            VkMemoryAllocateInfo ai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
            ai.allocationSize = req.size;
            ai.memoryTypeIndex = s_gpu.memoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
            if (ai.memoryTypeIndex == UINT32_MAX || vkAllocateMemory(s.device, &ai, nullptr, &im.memory) != VK_SUCCESS)
            {
                rpfb::DestroyImage(s.device, im.image, nullptr);
                im = {};
                return false;
            }
            vkBindImageMemory(s.device, im.image, im.memory, 0);
            VkImageViewCreateInfo vci{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
            vci.image = im.image;
            vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
            vci.format = format;
            vci.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
            rpfb::CreateImageView(s.device, &vci, nullptr, &im.view);
            im.fresh = true;
            return true;
        }

        void FreeImg(Img& im)
        {
            if (im.view)
                rpfb::DestroyImageView(s.device, im.view, nullptr);
            if (im.image)
                rpfb::DestroyImage(s.device, im.image, nullptr);
            if (im.memory)
                vkFreeMemory(s.device, im.memory, nullptr);
            im = {};
        }

        void FreeImages()
        {
            for (int i = 0; i < 3; i++)
            {
                FreeImg(s.hist[i]);
                for (int k = 1; k <= 4; k++)
                    FreeImg(s.lv[i][k]);
            }
            for (int k = 1; k <= 4; k++)
                FreeImg(s.fd[k]);
            FreeImg(s.vm);
            for (Img& g : s.gen)
                FreeImg(g);
            if (s.readback)
            {
                vkDestroyBuffer(s.device, s.readback, nullptr);
                vkFreeMemory(s.device, s.readbackMemory, nullptr);
                s.readback = VK_NULL_HANDLE;
                s.readbackMemory = VK_NULL_HANDLE;
                s.readbackMapped = nullptr;
            }
            s.w = s.h = 0;
            s.have = 0;
            s.pendingSlot = -1;
        }

        // The images for a w x h picture (made again, the history started over, when the size changes; the caller's
        // frames in flight are done with the old ones: Record's caller waits for them first, see Paired).
        bool ImagesFor(uint32_t w, uint32_t h)
        {
            if (s.w == w && s.h == h && s.gen[0].image)
                return true;
            FreeImages();
            s.lw[1] = (w + 3) / 4, s.lh[1] = (h + 3) / 4;
            for (int k = 2; k <= 4; k++)
                s.lw[k] = (s.lw[k - 1] + 1) / 2, s.lh[k] = (s.lh[k - 1] + 1) / 2;
            s.fw[1] = (s.lw[1] + 3) / 4, s.fh[1] = (s.lh[1] + 3) / 4;  // (4x4 texels a vector at 1/4, 2x2 at the others)
            for (int k = 2; k <= 4; k++)
                s.fw[k] = (s.lw[k] + 1) / 2, s.fh[k] = (s.lh[k] + 1) / 2;
            bool ok = true;
            for (int i = 0; i < 3 && ok; i++)
            {
                ok = MakeImg(s.hist[i], VK_FORMAT_R8G8B8A8_UNORM, w, h, VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
                for (int k = 1; k <= 4 && ok; k++)
                    ok = MakeImg(s.lv[i][k], VK_FORMAT_R8G8B8A8_UNORM, s.lw[k], s.lh[k]);
            }
            for (int k = 1; k <= 4 && ok; k++)
                ok = MakeImg(s.fd[k], VK_FORMAT_R16G16B16A16_SFLOAT, s.fw[k], s.fh[k]);
            ok = ok && MakeImg(s.vm, VK_FORMAT_R16G16B16A16_SFLOAT, s.fw[1], s.fh[1]) &&
                MakeImg(s.gen[0], VK_FORMAT_R8G8B8A8_UNORM, w, h, VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
            if (!ok)
            {
                fprintf(stderr, "[framegen] its images (%ux%u) could not be made\n", w, h);
                FreeImages();
                return false;
            }
            s.w = w, s.h = h;
            fprintf(stderr, "[framegen] pictures %ux%u, vectors %ux%u (searched at %ux%u)\n", w, h, s.fw[1], s.fh[1], s.fw[4], s.fh[4]);
            return true;
        }

        // Ours not yet in GENERAL: there before their first use (contents undefined; every one is written first).
        void ToGeneral(VkCommandBuffer cmd)
        {
            std::vector<VkImageMemoryBarrier> b;
            auto add = [&](Img& im) {
                if (!im.fresh)
                    return;
                im.fresh = false;
                VkImageMemoryBarrier ib{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
                ib.srcAccessMask = 0;
                ib.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
                ib.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
                ib.newLayout = VK_IMAGE_LAYOUT_GENERAL;
                ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                ib.image = im.image;
                ib.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
                b.push_back(ib);
            };
            for (int i = 0; i < 3; i++)
            {
                add(s.hist[i]);
                for (int k = 1; k <= 4; k++)
                    add(s.lv[i][k]);
            }
            for (int k = 1; k <= 4; k++)
                add(s.fd[k]);
            add(s.vm);
            for (Img& g : s.gen)
                add(g);
            if (!b.empty())
                vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr,
                    uint32_t(b.size()), b.data());
        }

        // ============================================================ recording
        struct Bind
        {
            VkDescriptorType type;
            VkImageView view;
            bool linear;
        };
        Bind Tex(VkImageView v, bool linear) { return { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, v, linear }; }
        Bind Store(VkImageView v) { return { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, v, false }; }

        void Dispatch(VkCommandBuffer cmd, const Pass& p, const Bind* b, uint32_t n, const void* push, uint32_t pushSize, uint32_t gx,
            uint32_t gy)
        {
            VkDescriptorImageInfo ii[8];
            VkWriteDescriptorSet w[8];
            for (uint32_t i = 0; i < n; i++)
            {
                ii[i] = { b[i].type == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE ? VK_NULL_HANDLE : (b[i].linear ? s.linear : s.nearest), b[i].view,
                    VK_IMAGE_LAYOUT_GENERAL };
                w[i] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, i, 0, 1, b[i].type, &ii[i], nullptr, nullptr };
            }
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.pipe);
            s_gpu.push(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.layout, 0, n, w);
            vkCmdPushConstants(cmd, p.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, pushSize, push);
            vkCmdDispatch(cmd, (gx + 7) / 8, (gy + 7) / 8, 1);
            // What reads these writes next (a dispatch, the presenter's draw of the picture, a sample's copy) waits for
            // them only (a full barrier each time costs a tiler its caches).
            VkMemoryBarrier mb{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
            mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
            mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0,
                nullptr, 0, nullptr);
        }

        void RecordLevels(VkCommandBuffer cmd, VkImageView src, uint32_t w, uint32_t h, int slot, const Hud& hud)
        {
            struct
            {
                float inv[2];
                int32_t s1[2];
                uint32_t n, pad[3];
                uint32_t hud[12][2];
            } pc{};
            static_assert(sizeof(pc) == 128);
            pc.inv[0] = 1.0f / float(w), pc.inv[1] = 1.0f / float(h);
            pc.s1[0] = int32_t(s.lw[1]), pc.s1[1] = int32_t(s.lh[1]);
            for (int i = 0; i < hud.count && i < 12; i++)
            {
                auto px = [](float v, uint32_t size) { return uint32_t(std::clamp(v, 0.0f, float(size))); };
                const uint32_t x0 = px(std::floor(hud.box[i][0]), w), y0 = px(std::floor(hud.box[i][1]), h);
                const uint32_t x1 = px(std::ceil(hud.box[i][2]), w), y1 = px(std::ceil(hud.box[i][3]), h);
                if (x1 <= x0 || y1 <= y0)
                    continue;
                pc.hud[pc.n][0] = x0 | (y0 << 16);
                pc.hud[pc.n][1] = x1 | (y1 << 16);
                pc.n++;
            }
            const Bind b[] = { Tex(src, true), Store(s.lv[slot][1].view), Store(s.lv[slot][2].view), Store(s.lv[slot][3].view), Store(s.lv[slot][4].view) };
            Dispatch(cmd, s.levels, b, 5, &pc, sizeof(pc), s.lw[1], s.lh[1]);
        }

        // passes 2 to 4: the field between the history slots a (earlier) and b (later)
        void RecordField(VkCommandBuffer cmd, int a, int b)
        {
            const float ps[8] = { 1.0f / float(s.lw[4]), 1.0f / float(s.lh[4]), float(s.fw[4]), float(s.fh[4]), 32.0f, 6.0f, 0, 0 };
            const Bind bs[] = { Tex(s.lv[a][4].view, false), Tex(s.lv[b][4].view, false), Store(s.fd[4].view) };
            Dispatch(cmd, s.search, bs, 3, ps, sizeof(ps), s.fw[4], s.fh[4]);
            for (int k = 3; k >= 1; k--)
            {
                const float texel = float(4 << (k - 1)), block = k == 1 ? 4.0f : 2.0f, parent = k == 3 ? 64.0f : k == 2 ? 32.0f : 16.0f;
                const float pr[12] = { 1.0f / float(s.lw[k]), 1.0f / float(s.lh[k]), float(s.fw[k]), float(s.fh[k]), texel, block,
                    float(s.fw[k + 1]), float(s.fh[k + 1]), parent, 0.002f, k == 1 ? 1.0f : 0.0f, 0 };
                const Bind br[] = { Tex(s.lv[a][k].view, false), Tex(s.lv[b][k].view, false), Tex(s.fd[k + 1].view, false), Store(s.fd[k].view) };
                Dispatch(cmd, s.refine, br, 4, pr, sizeof(pr), s.fw[k], s.fh[k]);
            }
            // (A motion trusted less from 64 pixels off the picture's own between the two pictures, and not at all from
            // 128, at 720 lines.)
            const float lines = float(s.h) / 720.0f;
            const float pm[4] = { float(s.fw[1]), float(s.fh[1]), s.safeNow ? 64.0f * lines : 0.0f, s.safeNow ? 128.0f * lines : 0.0f };
            const Bind bm[] = { Tex(s.fd[1].view, false), Store(s.vm.view) };
            Dispatch(cmd, s.clean, bm, 2, pm, sizeof(pm), s.fw[1], s.fh[1]);
        }

        // pass 5 (and the history): make 0 B into the history only, 1 the made picture too, into gen[k]; `again`: a
        // second picture of the pair (B is in the history already)
        void RecordCompose(VkCommandBuffer cmd, VkImageView pb, int a, int b, float t, bool make, int k = 0, bool again = false)
        {
            const float pc[16] = { float(s.w), float(s.h), 1.0f / float(s.w), 1.0f / float(s.h), t, make ? 1.0f : 0.0f, 1.5f / 255.0f,
                again ? 1.0f : 0.0f, 1.0f / (16.0f * float(s.fw[1])), 1.0f / (16.0f * float(s.fh[1])), s.conf[0], s.conf[1],
                s.safeNow ? 0.001f * 720.0f / float(s.h) : 0.0f, 0, 0, 0 };
            const Bind bc[] = { Tex(s.hist[a].view, true), Tex(pb, true), Tex(s.vm.view, true), Store(s.gen[k].view), Store(s.hist[b].view),
                Tex(s.lv[b][1].view, false) };
            Dispatch(cmd, s.compose, bc, 6, pc, sizeof(pc), s.w, s.h);
        }

        // ============================================================ tests: samples read back
        bool EnsureReadback()
        {
            if (s.readback)
                return true;
            VkBufferCreateInfo bi{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
            bi.size = VkDeviceSize(s.w) * s.h * 4 * 4;
            bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
            if (vkCreateBuffer(s.device, &bi, nullptr, &s.readback) != VK_SUCCESS)
                return false;
            VkMemoryRequirements req;
            vkGetBufferMemoryRequirements(s.device, s.readback, &req);
            VkMemoryAllocateInfo ai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
            ai.allocationSize = req.size;
            ai.memoryTypeIndex = s_gpu.memoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
            if (ai.memoryTypeIndex == UINT32_MAX || vkAllocateMemory(s.device, &ai, nullptr, &s.readbackMemory) != VK_SUCCESS)
            {
                vkDestroyBuffer(s.device, s.readback, nullptr);
                s.readback = VK_NULL_HANDLE;
                return false;
            }
            vkBindBufferMemory(s.device, s.readback, s.readbackMemory, 0);
            vkMapMemory(s.device, s.readbackMemory, 0, VK_WHOLE_SIZE, 0, &s.readbackMapped);
            return true;
        }

        void CopySample(VkCommandBuffer cmd, uint32_t slot, const VkImage* images, int count, int kind, float t)
        {
            if (!EnsureReadback())
                return;
            const VkDeviceSize px = VkDeviceSize(s.w) * s.h;
            for (int k = 0; k < count; k++)
            {
                VkBufferImageCopy rg{};
                rg.bufferOffset = k * px * 4;
                rg.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
                rg.imageExtent = { s.w, s.h, 1 };
                vkCmdCopyImageToBuffer(cmd, images[k], VK_IMAGE_LAYOUT_GENERAL, s.readback, 1, &rg);
            }
            VkMemoryBarrier mb{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
            mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
            s.pendingSlot = int(slot);
            s.pendingKind = kind;
            s.pendingT = t;
        }

        double Psnr(const uint8_t* a, const uint8_t* b, size_t px)
        {
            double se = 0;
            for (size_t i = 0; i < px; i++)
                for (int c = 0; c < 3; c++)
                {
                    const double d = double(a[i * 4 + c]) - double(b[i * 4 + c]);
                    se += d * d;
                }
            const double mse = se / double(px * 3);
            return mse > 0 ? 10.0 * std::log10(255.0 * 255.0 / mse) : 99.0;
        }

        void SaveSample()
        {
            const size_t px = size_t(s.w) * s.h;
            std::vector<uint8_t> copy(static_cast<const uint8_t*>(s.readbackMapped), static_cast<const uint8_t*>(s.readbackMapped) + px * 4 * 4);
            const int kind = s.pendingKind, no = s.sampleNo++;
            const uint32_t w = s.w, h = s.h;
            const float t = s.pendingT;
            const std::string dir = s.dir;
            std::thread([copy = std::move(copy), kind, no, w, h, t, dir, px] {
                const uint8_t* im[4] = { copy.data(), copy.data() + px * 4, copy.data() + px * 8, copy.data() + px * 12 };
                if (kind == 1)
                {
                    // a, truth, b, made: the made picture, A and B's blend and B again against the truth.
                    std::vector<uint8_t> blend(px * 4);
                    for (size_t i = 0; i < px * 4; i++)
                        blend[i] = uint8_t((int(im[0][i]) + int(im[2][i]) + 1) / 2);
                    fprintf(stderr, "[framegen] quality sample %d (%ux%u): made %.2f dB, blend %.2f dB, repeat %.2f dB (against the real "
                        "picture between)\n", no, w, h, Psnr(im[3], im[1], px), Psnr(blend.data(), im[1], px), Psnr(im[2], im[1], px));
                }
                if (dir.empty())
                    return;
                static const char* evalTags[4] = { "a", "truth", "b", "made" };
                static const char* shotTags[3] = { "a", "made", "b" };
                for (int k = 0; k < (kind == 1 ? 4 : 3); k++)
                {
                    const std::string path = std::format("{}/fg_{}_{:03d}_{}.ppm", dir, kind == 1 ? "eval" : "shot", no, kind == 1 ? evalTags[k] : shotTags[k]);
                    if (FILE* f = fopen(path.c_str(), "wb"))
                    {
                        fprintf(f, "P6\n%u %u\n255\n", w, h);
                        std::vector<uint8_t> rgb(px * 3);
                        for (size_t i = 0; i < px; i++)
                            for (int c = 0; c < 3; c++)
                                rgb[i * 3 + c] = im[k][i * 4 + c];
                        fwrite(rgb.data(), 1, rgb.size(), f);
                        fclose(f);
                    }
                }
                if (kind == 2)
                    fprintf(stderr, "[framegen] shot %d: a made picture at t %.3f with the two it comes from, to %s\n", no, double(t), dir.c_str());
            }).detach();
        }
    }

    bool EvalDue()
    {
        return s.tried > 0 && s.evalLeft > 0 && s.have >= 2 && s.pendingSlot < 0 && s.pictures >= s.evalAt;
    }

    bool Record(const Gpu& gpu, VkCommandBuffer cmd, uint32_t slot, VkImage real, uint32_t w, uint32_t h, bool make, float t,
        const Hud& hud, Out& out, uint32_t components, const float* moreT, int more)
    {
        out = {};
        if (slot >= kSlots || !real || w < 64 || h < 64)
            return false;
        if (!s.tried)
        {
            s_gpu = gpu;
            s.device = gpu.device;
        }
        if (!Setup() || !ImagesFor(w, h))
            return false;
        s.pictures++;
        // the game's picture: a view of it for this frame slot (gone once the slot's commands are done)
        VkImageViewCreateInfo vci{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
        vci.image = real;
        vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vci.format = VK_FORMAT_R8G8B8A8_UNORM;
        vci.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        VkImageViewUsageCreateInfo viewUsage{ VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO };
        if (components)
        {
            // (A renderer image of guest words, R32_UINT made mutable: its bytes as RGBA8 with the front buffer's swizzle.)
            vci.components = { VkComponentSwizzle(components & 0xFF), VkComponentSwizzle((components >> 8) & 0xFF),
                VkComponentSwizzle((components >> 16) & 0xFF), VkComponentSwizzle((components >> 24) & 0xFF) };
            viewUsage.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
            vci.pNext = &viewUsage;
        }
        VkImageView pb = VK_NULL_HANDLE;
        if (rpfb::CreateImageView(s.device, &vci, nullptr, &pb) != VK_SUCCESS)
            return false;
        s.views[slot].push_back(pb);
        ToGeneral(cmd);
        {
            // The game's picture written by earlier work in queue order (the renderer's submission).
            VkMemoryBarrier mb{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
            mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
            mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
        }
        if (s.safeMode == 2)
        {
            static const auto start = std::chrono::steady_clock::now();
            const double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            const bool now = int64_t(sec / s.safeAlt) % 2 == 0;
            if (now != s.safeNow)
                fprintf(stderr, "[framegen] the field's confidence: %s (NFSC_FRAMEGEN_SAFE alt)\n", now ? "on" : "off");
            s.safeNow = now;
        }
        else
            s.safeNow = s.safeMode == 1;
        const int b = (s.ring + 1) % 3;
        const bool eval = EvalDue();
        const int gap = eval ? 2 : 1;
        make = (make || eval) && s.have >= gap;
        // More pictures of the pair (shown before the pair's own: fill), each its own image.
        more = make && !eval && moreT ? std::clamp(more, 0, 2) : 0;
        for (int j = 0; j < more; j++)
            if (!s.gen[1 + j].image && !MakeImg(s.gen[1 + j], VK_FORMAT_R8G8B8A8_UNORM, w, h, VK_IMAGE_USAGE_TRANSFER_SRC_BIT))
                more = j;
        if (more)
            ToGeneral(cmd);
        if (make && s.queries)
        {
            vkCmdResetQueryPool(cmd, s.queries, slot * 5, 5);
            vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, s.queries, slot * 5);
        }
        RecordLevels(cmd, pb, w, h, b, hud);
        if (make && s.queries)
            vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, s.queries, slot * 5 + 3);
        const int a = (b + 3 - gap) % 3;
        if (make)
            RecordField(cmd, a, b);
        if (make && s.queries)
            vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, s.queries, slot * 5 + 4);
        RecordCompose(cmd, pb, a, b, eval ? 0.5f : std::clamp(t, 0.05f, 0.95f), make);
        if (make && s.queries)
            vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, s.queries, slot * 5 + 1);
        for (int j = 0; j < more; j++)
            RecordCompose(cmd, pb, a, b, std::clamp(moreT[j], 0.05f, 0.95f), true, 1 + j, true);
        if (make && s.queries)
        {
            vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, s.queries, slot * 5 + 2);
            s.timed[slot] = true;
            s.timedMore[slot] = more;
        }
        s.ring = b;
        s.have = std::min(s.have + 1, 3);
        if (eval)
        {
            // the made picture is between the history's two older slots; the truth the one in the middle
            const VkImage images[4] = { s.hist[a].image, s.hist[(b + 2) % 3].image, s.hist[b].image, s.gen[0].image };
            CopySample(cmd, slot, images, 4, 1, 0.5f);
            s.evalLeft--;
            s.evalAt = s.pictures + uint64_t(s.evalEvery);
            if (!s.evalLeft)
                fprintf(stderr, "[framegen] quality samples done\n");
            return true;  // (nothing extra shown: the game's own picture)
        }
        s.stats.kept++;
        out.kept = s.hist[b].image;
        if (!make)
            return true;
        s.stats.made++;
        s.madeCount++;
        out.made = s.gen[0].image;
        for (int j = 0; j < more; j++)
            out.more[j] = s.gen[1 + j].image;
        out.moreCount = more;
        s.stats.more += uint64_t(more);
        if (s.shotsLeft > 0 && s.pendingSlot < 0 && s.madeCount % uint64_t(s.shotsEvery) == 0)
        {
            const VkImage images[3] = { s.hist[a].image, s.gen[0].image, s.hist[b].image };
            CopySample(cmd, slot, images, 3, 2, t);
            s.shotsLeft--;
        }
        return true;
    }

    bool Paired(uint32_t w, uint32_t h)
    {
        return s.tried > 0 && s.have >= 1 && s.w == w && s.h == h;
    }

    bool SizeChanges(uint32_t w, uint32_t h)
    {
        return s.tried > 0 && s.gen[0].image && (s.w != w || s.h != h);
    }

    void Restart()
    {
        s.have = 0;
    }

    void SlotDone(uint32_t slot)
    {
        if (slot >= kSlots || s.tried <= 0)
            return;
        for (VkImageView v : s.views[slot])
            rpfb::DestroyImageView(s.device, v, nullptr);
        s.views[slot].clear();
        if (s.timed[slot])
        {
            s.timed[slot] = false;
            uint64_t ts[5];
            if (vkGetQueryPoolResults(s.device, s.queries, slot * 5, 5, sizeof(ts), ts, sizeof(uint64_t), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS &&
                ts[1] >= ts[0] && ts[2] >= ts[1])
            {
                const bool passes = ts[3] >= ts[0] && ts[4] >= ts[3] && ts[1] >= ts[4];
                const double ms = double(ts[1] - ts[0]) * double(s.tsPeriod) / 1e6, moreMs = double(ts[2] - ts[1]) * double(s.tsPeriod) / 1e6;
                if (ms < 100.0)
                {
                    s.gpuEma = s.gpuEma > 0.0 ? 0.9 * s.gpuEma + 0.1 * ms : ms;
                    s.stats.gpuMs += ms;
                    s.stats.gpuMaxMs = std::max(s.stats.gpuMaxMs, ms);
                    s.stats.gpuN++;
                    const double p = double(s.tsPeriod) / 1e6;
                    s.stats.levelsMs += passes ? double(ts[3] - ts[0]) * p : 0.0;
                    s.stats.fieldMs += passes ? double(ts[4] - ts[3]) * p : 0.0;
                    s.stats.composeMs += passes ? double(ts[1] - ts[4]) * p : ms;
                }
                if (s.timedMore[slot] && moreMs < 100.0)
                {
                    s.stats.moreMs += moreMs;
                    s.stats.moreN += uint32_t(s.timedMore[slot]);
                }
            }
        }
        if (s.pendingSlot == int(slot))
        {
            s.pendingSlot = -1;
            if (s.readbackMapped)
                SaveSample();
        }
    }

    bool Owns(VkImage image)
    {
        if (!image || s.tried <= 0)
            return false;
        for (const Img& g : s.gen)
            if (g.image && image == g.image)
                return true;
        for (const Img& im : s.hist)
            if (image == im.image)
                return true;
        return false;
    }

    void Shutdown(VkDevice device)
    {
        if (s.tried <= 0 || device != s.device)
            return;
        for (auto& v : s.views)
        {
            for (VkImageView view : v)
                rpfb::DestroyImageView(s.device, view, nullptr);
            v.clear();
        }
        FreeImages();
        for (Pass* p : { &s.levels, &s.search, &s.refine, &s.clean, &s.compose })
        {
            if (p->pipe)
                vkDestroyPipeline(s.device, p->pipe, nullptr);
            if (p->layout)
                vkDestroyPipelineLayout(s.device, p->layout, nullptr);
            if (p->set)
                vkDestroyDescriptorSetLayout(s.device, p->set, nullptr);
            *p = {};
        }
        if (s.nearest)
            vkDestroySampler(s.device, s.nearest, nullptr);
        if (s.linear)
            vkDestroySampler(s.device, s.linear, nullptr);
        if (s.queries)
            vkDestroyQueryPool(s.device, s.queries, nullptr);
        s = State{};
    }

    double RecentGpuMs()
    {
        return s.tried > 0 ? s.gpuEma : 0.0;
    }

    Stats TakeStats()
    {
        const Stats out = s.stats;
        s.stats = {};
        return out;
    }
}
