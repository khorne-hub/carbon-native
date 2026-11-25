// SpeedBreaker runtime. GPL-3.0-or-later (see COPYING).
//
// nfsc-android: the world's scenery (the static city in the scenery sections: buildings, walls, bridges, props)
// as the main view culls it and picks its models. Read from Carbon's code (USA Collector's default.xex):
//
//   - The frame's scenery cull (sub_8250B3A0): every active view gets a cull info of 80 bytes (sub_82587718:
//     +0 the view, +4 its flags, +12/+16 its draw list's next and end entry, +32 the camera's position, +48 its
//     direction, +64 the view's H, +68 its preculler bit), and sub_825871C8 culls each one's visible sections
//     (sub_82587130 -> sub_82586CF8, a section's tree, its nodes' boxes by eView::GetVisibleState sub_822CE540).
//   - Each instance of a section (96 bytes at section+32: +0/+16 its box, +12 its flags, +32 its position, +44 its
//     rotation, +84 its info's number) is DrawAScenery (sub_825867D8, as Most Wanted's decomp has it): its info
//     (72 bytes at section+24: +40 the whole model, +48 the next one down, +52 a third, +56 the radius) gives
//     the size it covers on screen, sub_82586158: H x (radius + 6) / (distance - radius - 6) game pixels (its
//     only caller; the distance to *r6). Not drawn at 1 pixel or less; on a player's view (flags without
//     0x3040, the global at 0x82C6535C under 3: a race, free roam) not below 18 pixels (an instance flagged
//     0x02000000 counts 10 more), and its model: the whole one, or from 25 m on, when the whole one has 40+
//     triangles and the size over its solid's +156 (at least 6) is under 8.7, the one at +48 (none there: not
//     drawn). The reflections (the cars' cube, the road's) take +48/+52 from 32 pixels (flags 0x3000).
//     (PixelMinSize, the world detail's option, isn't in it: that culls other things the view draws.)
//   - Each entry of a view's list (12 bytes: the model | its visibility, the matrix, the instance) is drawn by
//     sub_825878C8 through the model draw (sub_824FC120 -> sub_825099C0): one draw per mesh of the model's
//     solid (model +12 -> solid; solid +0 -> its header, +16 the meshes).
//
// What this changes on the players' views, the culling and everything else as the game has it:
//   - The model: the size the next one down is chosen by, divided by a factor (the low-end mode: 100 / the 3D
//     resolution %, up to 2.5, as the cops' models; else 1): at 25 % an object covers a quarter of the pixels
//     a side the game sized it for. Only where the next one down exists: an instance that has none keeps the
//     game's size (else the division would cull it sooner).
//   - In a heavy view (the main view's scenery list of the last frame past 800 models: an open view over the
//     city) the factor is 4 while it lasts (see NoteSceneryList).
//   - NFSC_SCN_MIN=<px> / "set scnmin N" (measuring): the smallest size drawn raised from 18.
//   - NFSC_SCN_LOD=<factor> / "set scnlod N" (tenths): the factor.
//   - NFSC_SCN_STATS=1: every 5 s, the main view's scenery: instances tested, drawn by model (and their meshes,
//     the draws), sizes; and every model draw of the main view by who drew it (draws by kind).
#include <stdafx.h>
#include <kernel/function.h>
#include "scenery_detail.h"

#ifdef __ANDROID__
#include <port/port_settings.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#endif

extern "C" PPC_FUNC(__imp__sub_825867D8);
extern "C" PPC_FUNC(__imp__sub_82586158);
extern "C" PPC_FUNC(__imp__sub_825878C8);
extern "C" PPC_FUNC(__imp__sub_824FC120);
extern "C" PPC_FUNC(__imp__sub_8215C358);
extern "C" PPC_FUNC(__imp__sub_825B0A68);
extern "C" PPC_FUNC(__imp__sub_825C4368);
extern "C" PPC_FUNC(__imp__sub_8259EF48);
extern "C" PPC_FUNC(__imp__sub_82585BA0);
extern "C" PPC_FUNC(__imp__sub_8250EEB8);

#ifdef __ANDROID__
namespace
{
    constexpr uint32_t kViews = 0x82FD7090, kViewSize = 0x70;
    constexpr uint32_t kPlayer1 = kViews + 1 * kViewSize, kPlayer2 = kViews + 2 * kViewSize;
    constexpr uint32_t kSceneryMode = 0x82C6535C;  // DrawAScenery: 3+ picks its models another way
    constexpr int32_t kGameMin = 18;

    bool Guest(uint32_t a) { return a >= 0x40000000u && a < 0xC0000000u; }

    const bool s_stats = [] { const char* v = std::getenv("NFSC_SCN_STATS"); return v && v[0] == '1'; }();
    const float s_envLod = [] { const char* v = std::getenv("NFSC_SCN_LOD"); return v ? float(std::atof(v)) : 0.0f; }();
    const int s_envMin = [] { const char* v = std::getenv("NFSC_SCN_MIN"); return v ? std::atoi(v) : 0; }();
    std::atomic<float> s_pokeLod{ 0.0f };
    std::atomic<int> s_pokeMin{ 0 };

    // Heavy views (an open one over the city: some 1,000+ scenery models on the main view, 3,600 draws a frame on
    // the Moto g06): while the main view's scenery list of the last frame held more than HeavyThreshold() models
    // (until it is back under three quarters of it), the low-end mode's factor is raised to kHeavyLod.
    // NFSC_SCN_HEAVY=<models> / "set scnheavy N" (-1: never).
    constexpr float kHeavyLod = 4.0f;
    const int s_envHeavy = [] { const char* v = std::getenv("NFSC_SCN_HEAVY"); return v ? std::atoi(v) : 0; }();
    std::atomic<int> s_pokeHeavy{ 0 };
    std::atomic<bool> s_heavy{ false };
    int HeavyThreshold()
    {
        const int p = s_pokeHeavy.load(std::memory_order_relaxed);
        const int v = p ? p : s_envHeavy ? s_envHeavy : 800;
        return v < 0 ? 0 : v;
    }

    float LodFactor()
    {
        if (const float p = s_pokeLod.load(std::memory_order_relaxed); p > 0.0f)
            return p;
        if (s_envLod > 0.0f)
            return s_envLod;
        if (!port::LowEndActive())
            return 1.0f;
        const float f = std::clamp(100.0f / float(std::max(port::SceneScalePercent(), 1)), 1.0f, 2.5f);
        return f > 1.0f && s_heavy.load(std::memory_order_relaxed) ? std::max(f, kHeavyLod) : f;
    }

    // The main view's scenery list as drawn (sub_825878C8: r3 the cull lists, r4 the view): its models, for s_heavy.
    void NoteSceneryList(uint8_t* base, uint32_t lists, uint32_t view)
    {
        const int32_t n = int32_t(PPC_LOAD_U32(lists + 960));
        if (n <= 0 || n > 12)
            return;
        for (int32_t i = 0; i < n; i++)
        {
            const uint32_t e = lists + uint32_t(i) * 80;
            if (PPC_LOAD_U32(e) != view)
                continue;
            const uint32_t begin = PPC_LOAD_U32(e + 8), end = PPC_LOAD_U32(e + 12);
            const int models = end > begin ? int((end - begin) / 12) : 0;
            const int t = HeavyThreshold();
            const bool was = s_heavy.load(std::memory_order_relaxed);
            const bool now = t > 0 && (was ? models > t * 3 / 4 : models > t);
            if (now != was)
            {
                s_heavy.store(now, std::memory_order_relaxed);
                fprintf(stderr, "[scenery] heavy view %s: %d scenery models on the main view (threshold %d)\n", now ? "on" : "off", models, t);
            }
            return;
        }
    }

    int MinPixels()
    {
        if (const int p = s_pokeMin.load(std::memory_order_relaxed); p > 0)
            return p;
        return s_envMin > 0 ? s_envMin : kGameMin;
    }

    // While DrawAScenery runs for a player's view: what sub_82586158's size becomes.
    struct SceneryCall
    {
        bool on = false;
        float lod = 1.0f;
        int32_t min = kGameMin;
        int32_t px = 0;  // the game's size, for the statistics
    };
    thread_local SceneryCall t_call;

    // Statistics (NFSC_SCN_STATS), the main view (PLAYER1) only.
    enum Kind { kCars, kScenery, k8215C358, k825B0A68, k825C4368, k8259EF48, k82585BA0, k8250EEB8, kKinds };
    const char* const kKindNames[kKinds] = { "cars", "scenery", "8215C358", "825B0A68", "825C4368", "8259EF48", "82585BA0", "8250EEB8" };
    thread_local int t_kind = kCars;  // the model draw's caller (the cars draw is the only one left unwrapped)
    struct Stats
    {
        uint64_t frames = 0, tested = 0, drawn[4] = {}, meshes[4] = {}, polys[4] = {}, sizes[6] = {}, lodShifted = 0;
        uint64_t models[kKinds] = {}, draws[kKinds] = {}, kindPolys[kKinds] = {};
    } s_st;

    uint32_t MeshCount(uint8_t* base, uint32_t model)
    {
        if (!Guest(model))
            return 0;
        const uint32_t solid = PPC_LOAD_U32(model + 12);
        if (!Guest(solid))
            return 0;
        const uint32_t header = PPC_LOAD_U32(solid);
        if (!Guest(header))
            return 0;
        const uint32_t n = PPC_LOAD_U32(header + 16);
        return n < 4096 ? n : 0;
    }

    // The solid's triangles (eSolid NumPolys, the 16 bits at +20 DrawAScenery checks against 40).
    uint32_t PolyCount(uint8_t* base, uint32_t model)
    {
        if (!Guest(model))
            return 0;
        const uint32_t solid = PPC_LOAD_U32(model + 12);
        return Guest(solid) ? PPC_LOAD_U16(solid + 20) : 0;
    }

    void LogStats()
    {
        static auto last = std::chrono::steady_clock::now();
        const auto now = std::chrono::steady_clock::now();
        if (now - last < std::chrono::seconds(5))
            return;
        last = now;
        Stats& s = s_st;
        const double f = double(std::max<uint64_t>(s.frames, 1));
        fprintf(stderr, "[scenery] per frame (%llu frames): %.0f tested, drawn whole/next/third/other %.0f/%.0f/%.0f/%.0f "
            "(meshes %.0f/%.0f/%.0f/%.0f, triangles %.0f/%.0f/%.0f/%.0f), next one down by the factor %.0f; sizes 18-24/24-32/32-48/48-64/64-128/128+ "
            "%.0f/%.0f/%.0f/%.0f/%.0f/%.0f; factor %.2f, smallest %d\n",
            (unsigned long long)s.frames, s.tested / f, s.drawn[0] / f, s.drawn[1] / f, s.drawn[2] / f, s.drawn[3] / f,
            s.meshes[0] / f, s.meshes[1] / f, s.meshes[2] / f, s.meshes[3] / f,
            s.polys[0] / f, s.polys[1] / f, s.polys[2] / f, s.polys[3] / f, s.lodShifted / f,
            s.sizes[0] / f, s.sizes[1] / f, s.sizes[2] / f, s.sizes[3] / f, s.sizes[4] / f, s.sizes[5] / f,
            LodFactor(), MinPixels());
        char line[768];
        int at = 0;
        for (int k = 0; k < kKinds; k++)
            at += snprintf(line + at, sizeof(line) - at, " %s %.0f/%.0f/%.0f", kKindNames[k], s.models[k] / f, s.draws[k] / f,
                s.kindPolys[k] / f);
        fprintf(stderr, "[scenery] the main view's model draws per frame (models/draws/triangles):%s\n", line);
        s = Stats{};
    }
}

namespace game::scenery
{
    bool Poke(const char* key, int value)
    {
        if (!std::strcmp(key, "scnlod"))
            s_pokeLod.store(float(value) / 10.0f, std::memory_order_relaxed);
        else if (!std::strcmp(key, "scnmin"))
            s_pokeMin.store(value, std::memory_order_relaxed);
        else if (!std::strcmp(key, "scnheavy"))
            s_pokeHeavy.store(value, std::memory_order_relaxed);
        else
            return false;
        return true;
    }
}
#else
namespace game::scenery
{
    bool Poke(const char*, int) { return false; }
}
#endif

// DrawAScenery (r3 the section, r4 the instance's number, r5 the cull info, r6 the visibility).
PPC_FUNC(sub_825867D8)
{
#ifdef __ANDROID__
    const uint32_t section = ctx.r3.u32, index = ctx.r4.u32, info0 = ctx.r5.u32;
    const uint32_t view = PPC_LOAD_U32(info0);
    if (view != kPlayer1 && view != kPlayer2)
    {
        __imp__sub_825867D8(ctx, base);
        return;
    }
    const float lod = LodFactor();
    const int32_t min = MinPixels();
    const bool normal = (PPC_LOAD_U32(info0 + 4) & 0x3040u) == 0 && int32_t(PPC_LOAD_U32(kSceneryMode)) < 3;
    uint32_t info = 0;
    if (normal && (lod > 1.0f || min != kGameMin || s_stats))
    {
        const uint32_t inst = PPC_LOAD_U32(section + 32) + index * 96;
        info = PPC_LOAD_U32(section + 24) + uint32_t(int32_t(int16_t(PPC_LOAD_U16(inst + 84)))) * 72;
        t_call.on = true;
        t_call.lod = PPC_LOAD_U32(info + 48) ? lod : 1.0f;  // no next model: the game's size (else culled sooner)
        t_call.min = min;
        t_call.px = 0;
    }
    const uint32_t entry = s_stats ? PPC_LOAD_U32(info0 + 12) : 0;
    __imp__sub_825867D8(ctx, base);
    t_call.on = false;
    if (!s_stats || view != kPlayer1)
        return;
    s_st.tested++;
    if (!entry || PPC_LOAD_U32(info0 + 12) == entry || !info)
        return;
    const uint32_t model = PPC_LOAD_U32(entry) & ~3u;
    const int slot = model == PPC_LOAD_U32(info + 40) ? 0 : model == PPC_LOAD_U32(info + 48) ? 1 : model == PPC_LOAD_U32(info + 52) ? 2 : 3;
    s_st.drawn[slot]++;
    s_st.meshes[slot] += MeshCount(base, model);
    s_st.polys[slot] += PolyCount(base, model);
    const int32_t px = t_call.px;
    s_st.sizes[px < 24 ? 0 : px < 32 ? 1 : px < 48 ? 2 : px < 64 ? 3 : px < 128 ? 4 : 5]++;
#else
    __imp__sub_825867D8(ctx, base);
#endif
}

// The size an instance covers (r3 the cull info, r4 its position, f1 its radius + 6, r6 out: the distance; the
// size in r3). Only DrawAScenery calls it.
PPC_FUNC(sub_82586158)
{
    __imp__sub_82586158(ctx, base);
#ifdef __ANDROID__
    if (!t_call.on)
        return;
    const int32_t px = ctx.r3.s32;
    t_call.px = px;
    if (px < kGameMin)
        return;  // culled, or flagged (+10) as the game has it
    int32_t out = px;
    if (px < t_call.min)
        out = kGameMin - 1;
    else if (t_call.lod > 1.0f)
    {
        out = std::max(kGameMin, int32_t(float(px) / t_call.lod));
        if (s_stats && out != px)
            s_st.lodShifted++;  // (an upper bound: the model's choice may not change)
    }
    ctx.r3.s64 = out;
#endif
}

// The scenery list of a view drawn (r3 the cull lists, r4 the view).
PPC_FUNC(sub_825878C8)
{
#ifdef __ANDROID__
    if (ctx.r4.u32 == kPlayer1)
        NoteSceneryList(base, ctx.r3.u32, ctx.r4.u32);
    if (s_stats)
    {
        if (ctx.r4.u32 == kPlayer1)
        {
            s_st.frames++;
            LogStats();
        }
        const int was = t_kind;
        t_kind = kScenery;
        __imp__sub_825878C8(ctx, base);
        t_kind = was;
        return;
    }
#endif
    __imp__sub_825878C8(ctx, base);
}

// The model draw (r3 the view, r4 the model).
PPC_FUNC(sub_824FC120)
{
#ifdef __ANDROID__
    if (s_stats && ctx.r3.u32 == kPlayer1)
    {
        s_st.models[t_kind]++;
        s_st.draws[t_kind] += MeshCount(base, ctx.r4.u32);
        s_st.kindPolys[t_kind] += PolyCount(base, ctx.r4.u32);
    }
#endif
    __imp__sub_824FC120(ctx, base);
}

#ifdef __ANDROID__
#define SCN_KIND_WRAP(addr, kind)              \
    PPC_FUNC(sub_##addr)                       \
    {                                          \
        if (!s_stats)                          \
        {                                      \
            __imp__sub_##addr(ctx, base);      \
            return;                            \
        }                                      \
        const int was = t_kind;                \
        t_kind = kind;                         \
        __imp__sub_##addr(ctx, base);          \
        t_kind = was;                          \
    }
#else
#define SCN_KIND_WRAP(addr, kind) \
    PPC_FUNC(sub_##addr) { __imp__sub_##addr(ctx, base); }
#endif
SCN_KIND_WRAP(8215C358, k8215C358)
SCN_KIND_WRAP(825B0A68, k825B0A68)
SCN_KIND_WRAP(825C4368, k825C4368)
SCN_KIND_WRAP(8259EF48, k8259EF48)
SCN_KIND_WRAP(82585BA0, k82585BA0)
SCN_KIND_WRAP(8250EEB8, k8250EEB8)
