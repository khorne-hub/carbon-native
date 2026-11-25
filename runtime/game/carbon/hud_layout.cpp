// SpeedBreaker runtime. GPL-3.0-or-later (see COPYING). See game/hud_layout.h.
//
// nfsc-android: Carbon's HUD, part by part where the player puts it.
//
// The front end (FEng, Most Wanted's engine: dbalatoni13/nfsmw's FEng/ and
// Frontend/FEngRender.cpp, CC0, for the layouts) draws a package's objects
// through cFEngRender, its renderer, at 0x82C64B74:
//   - PrepForPackage (r4 the package): the package drawn next, kept at
//     0x82C64B78; done inside sub_822FCBE8, a package callback called
//     through the vtable at 0x82081488 (sub_82307808, the function alone,
//     is never called).
//   - RenderObject, sub_82307378 (r4 an object): an image, string... drawn,
//     or its cached polygons again (FERenderObject at object + 0x58, rebuilt
//     when the object's FF_Dirty flag, 0x02000000 of +0x1C, is set).
//   - MakeRenderMatrix, sub_82305AB8 (r4 the object's data, r5 the matrix it
//     builds, r7 its group's render context): an object's matrix from its
//     position, pivot, rotation and size (FEObjData: +0x10 pivot, +0x1C
//     position, +0x28 rotation, +0x38 size), times its group's (the
//     renderer's contexts, 80 bytes from +16: a group's children are drawn
//     through the matrix built here for the group, GenerateRenderContext).
// So a part (a top-level object of the HUD package: a group or a single
// object) moves with everything in it when its own matrix does: after
// MakeRenderMatrix builds it, the part's offset and size are applied on top
// (row vectors: M' = M x scale about the anchor x translate). Its pieces'
// cached polygons are rebuilt (FF_Dirty for a few frames) when a place
// changes. A hidden part's objects aren't drawn.
//
// The objects: FEObject (+0x10 name hash, +0x18 type, 5 a group with its
// children's list at +0x5C, +0x1C flags, +0x20 render context, +0x2C data),
// lists of vptr, count, head, tail; nodes vptr, next, prev (FEMinList /
// FEMinNode on the 360). A package (FENode: +0xC its name) keeps its objects
// at +0x50. A cached render (112 bytes): +0x18 its polygons (a bTList: next,
// prev), +0x30 the matrix it was drawn with; a polygon's four vertices, 16
// bytes apart from +0x10, already in FE px.
#include <stdafx.h>
#include <game/hud_layout.h>
#include <game/ultrawide.h>
#include <kernel/function.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <format>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

extern "C" PPC_FUNC(__imp__sub_822FCBE8);
extern "C" PPC_FUNC(__imp__sub_82307378);
extern "C" PPC_FUNC(__imp__sub_82305AB8);

namespace
{
    using game::hud::kPartCount;

    uint32_t U32(uint32_t a) { return ByteSwap(*static_cast<const uint32_t*>(g_memory.Translate(a))); }
    uint16_t U16(uint32_t a) { return ByteSwap(*static_cast<const uint16_t*>(g_memory.Translate(a))); }
    void W32(uint32_t a, uint32_t v) { *static_cast<uint32_t*>(g_memory.Translate(a)) = ByteSwap(v); }
    float F32(uint32_t a)
    {
        uint32_t b = U32(a);
        float f;
        memcpy(&f, &b, 4);
        return f;
    }
    void WF32(uint32_t a, float f)
    {
        uint32_t b;
        memcpy(&b, &f, 4);
        W32(a, b);
    }
    bool Ptr(uint32_t a) { return a >= 0x40000000u && a < 0xA0000000u; }
    std::string Str(uint32_t a)
    {
        std::string s;
        if (!Ptr(a))
            return s;
        for (int i = 0; i < 64; i++)
        {
            const char c = *static_cast<const char*>(g_memory.Translate(a + i));
            if (!c)
                break;
            s += (c >= 32 && c < 127) ? c : '?';
        }
        return s;
    }
    uint32_t HashUpper(const char* s)  // FEHashUpper
    {
        uint32_t h = 0xFFFFFFFFu;
        for (; *s; s++)
        {
            char c = *s;
            if (c >= 'a' && c <= 'z')
                c -= 32;
            h += h << 5;
            h += uint8_t(c);
        }
        return h;
    }

    constexpr uint32_t kDirty = 0x02000000u;      // FF_Dirty
    constexpr uint32_t kScreenHalfY = 0x82B74494;  // the renderer's screen centre y (240.0); x is 320
    constexpr int kMaxObjects = 4096;

    // A part: the top-level objects of the HUD package it is made of, by name hash.
    struct PartDef
    {
        const char* key;
        const char* es;
        const char* en;
    };
    const PartDef kParts[kPartCount] = {
        { "tach", "TACÓMETRO", "TACHOMETER" },
        { "nitro", "NITRO Y SPEEDBREAKER", "NITROUS AND SPEEDBREAKER" },
        { "minimap", "MINIMAPA", "MINIMAP" },
        { "position", "POSICIÓN", "POSITION" },
        { "laps", "VUELTAS Y TIEMPO", "LAPS AND TIME" },
        { "leader", "CORREDORES", "RACERS" },
        { "heat", "NIVEL DE BÚSQUEDA", "HEAT LEVEL" },
        { "busted", "ARRESTO / ESCAPE", "BUSTED / EVADE" },
        { "message", "MENSAJES", "MESSAGES" },
        { "milestone", "OBJETIVOS", "MILESTONES" },
        { "crew", "COMPAÑERO", "WINGMAN" },
        { "other", "OTROS", "OTHER" },
    };
    // Top-level objects of the HUD package (FEHashUpper of their names, or
    // the hash itself where the name isn't known) -> part.
    struct HashPart
    {
        uint32_t hash;
        int part;
    };
    std::vector<HashPart> s_hashParts;  // filled once (Table)

    void Table()
    {
        static bool done = false;
        if (done)
            return;
        done = true;
        auto add = [](const char* name, int part) { s_hashParts.push_back({ HashUpper(name), part }); };
        using namespace game::hud;
        add("GaugeCluster", kTach);
        add("SpeedometerGroup", kTach);
        add("Speedbreaker_Meter_Group", kNitro);
        add("RaceInformationGroup", kLaps);
        add("POSITION_GROUP", kPosition);
        add("LeaderBoardGroup", kLeader);
        add("321_GO_GROUP", kMessage);
        add("MILESTONE_INFO_GROUP", kMilestone);
        add("INFRACTIONS_HEADER_GROUP", kMilestone);
    }

    int PartOfHash(uint32_t hash)
    {
        Table();
        for (const HashPart& h : s_hashParts)
            if (h.hash == hash)
                return h.part;
        return -1;
    }

    bool IsHudPackage(const std::string& name)
    {
        return name.rfind("HUD_", 0) == 0 || name.rfind("Hud_", 0) == 0;
    }

    // --- The game's render thread ------------------------------------------
    struct ObjInfo
    {
        int part;  // -1: not one of ours (still drawn as the game does)
        int top;   // its top-level object's index in s_tops
    };
    struct Top
    {
        uint32_t object, hash;
        int part;
    };
    std::vector<Top> s_tops;
    uint32_t s_pkg = 0;             // the package drawn now (PrepForPackage)
    bool s_inHud = false;           // it is the HUD
    uint32_t s_hudPkg = 0;          // the HUD package last seen
    uint32_t s_hudCount = 0;        // its top-level count when mapped
    uint64_t s_frame = 0;           // HUD frames
    std::unordered_map<uint32_t, ObjInfo> s_byObject;  // object -> part
    std::unordered_map<uint32_t, int> s_topByData;     // a part's top-level object's data -> part
    game::hud::Place s_live[kPartCount];               // the places this frame uses
    float s_anchorX[kPartCount], s_anchorY[kPartCount];  // FE px, this frame's
    int s_dirtyFrames = 0;
    // This frame's boxes, as drawn (after the places), FE px.
    struct Box
    {
        float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f;
        bool Empty() const { return x1 < x0; }
        void Add(float x, float y)
        {
            x0 = std::min(x0, x);
            x1 = std::max(x1, x);
            y0 = std::min(y0, y);
            y1 = std::max(y1, y);
        }
    };
    Box s_drawn[kPartCount];
    std::vector<Box> s_topDrawn;  // NFSC_HUD_DUMP: each top-level object's, logged every few seconds
    int s_curPart = -1;  // RenderObject's part (its object's polygons after it)
    float s_halfY = 240.0f;

    // --- Shared with the port and the renderer -------------------------------
    std::mutex s_mutex;
    game::hud::Place s_places[kPartCount];      // the port's
    game::hud::PartState s_state[kPartCount];   // the last frame's
    uint64_t s_lastShownMs[kPartCount] = {};
    std::atomic<uint64_t> s_hudShownMs{ 0 };
    // The renderer's: the parts moved off their place, their boxes as drawn, frame clip space.
    struct ClipBox
    {
        float x0, x1, y0, y1;
    };
    ClipBox s_moved[kPartCount];
    std::atomic<int> s_movedCount{ 0 };

    // NFSC_HUD_DUMP=1 (env.txt, set after the library loads: read on first use): the packages, their objects and boxes.
    bool Dump() { static const bool on = [] { const char* v = std::getenv("NFSC_HUD_DUMP"); return v && v[0] == '1'; }(); return on; }

    uint64_t NowMs()
    {
        return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
    }

    void DumpObjects(uint32_t list, int depth, int& budget)
    {
        uint32_t n = U32(list + 4), o = U32(list + 8);
        for (uint32_t i = 0; i < n && i < 256 && Ptr(o) && budget > 0; i++, budget--)
        {
            const uint32_t hash = U32(o + 0x10), type = U32(o + 0x18), flags = U32(o + 0x1C), data = U32(o + 0x2C);
            float px = 0, py = 0, sx = 0, sy = 0;
            if (Ptr(data))
                px = F32(data + 0x1C), py = F32(data + 0x20), sx = F32(data + 0x38), sy = F32(data + 0x3C);
            const int part = depth == 0 ? PartOfHash(hash) : -1;
            fprintf(stderr, "[hud] %*s%08X '%s' type %u flags %08X rc %u pos %.1f %.1f size %.2f %.2f%s%s\n", depth * 2, "", hash,
                Str(U32(o + 0x14)).c_str(), type, flags, U16(o + 0x20), px, py, sx, sy,
                type == 5 ? std::format(" children {}", U32(o + 0x5C + 4)).c_str() : "",
                part >= 0 ? std::format(" -> {}", kParts[part].key).c_str() : "");
            if (type == 5 && depth < (Dump() ? 3 : 0))
                DumpObjects(o + 0x5C, depth + 1, budget);
            o = U32(o + 4);
        }
    }

    void MapTree(uint32_t list, int part, int top, int depth)
    {
        uint32_t n = U32(list + 4), o = U32(list + 8);
        for (uint32_t i = 0; i < n && i < 512 && Ptr(o) && s_byObject.size() < kMaxObjects; i++)
        {
            int p = part, t = top;
            if (depth == 0)
            {
                const uint32_t hash = U32(o + 0x10);
                p = PartOfHash(hash);
                t = int(s_tops.size());
                s_tops.push_back({ o, hash, p });
                const uint32_t data = U32(o + 0x2C);
                if (p >= 0 && Ptr(data))
                    s_topByData[data] = p;
            }
            s_byObject[o] = { p, t };
            if (U32(o + 0x18) == 5 && depth < 8)
                MapTree(o + 0x5C, p, t, depth + 1);
            o = U32(o + 4);
        }
    }

    // The HUD package's objects, mapped to their parts (again when its count changes or every few seconds:
    // objects come and go with the race's mode).
    void Map(uint32_t pkg)
    {
        const uint32_t count = U32(pkg + 0x50 + 4);
        if (pkg == s_hudPkg && count == s_hudCount && s_frame % 240 != 0)
            return;
        const bool fresh = pkg != s_hudPkg;
        s_hudPkg = pkg;
        s_hudCount = count;
        s_byObject.clear();
        s_topByData.clear();
        s_tops.clear();
        MapTree(pkg + 0x50, -1, -1, 0);
        s_topDrawn.assign(s_tops.size(), Box{});
        if (fresh)
        {
            s_dirtyFrames = 3;
            static int logged = 0;
            if (logged++ < 8)
            {
                fprintf(stderr, "[hud] package %08X '%s': %u top-level objects, %zu in all\n", pkg, Str(U32(pkg + 0xC)).c_str(), count,
                    s_byObject.size());
                int budget = Dump() ? 600 : 80;
                DumpObjects(pkg + 0x50, 0, budget);
            }
        }
    }

    // The HUD's frame begins (its package is drawn next): last frame's boxes published, this frame's places taken.
    void HudFrame(uint32_t pkg)
    {
        s_frame++;
        if (Dump() && s_frame % 150 == 0)
        {
            std::string line = std::format("[hud] boxes, frame {}:", s_frame);
            for (size_t i = 0; i < s_tops.size() && i < s_topDrawn.size(); i++)
                if (!s_topDrawn[i].Empty())
                    line += std::format(" {:08X}{}[{:.0f} {:.0f} {:.0f} {:.0f}]", s_tops[i].hash,
                        s_tops[i].part >= 0 ? std::string("=") + kParts[s_tops[i].part].key : std::string(), s_topDrawn[i].x0,
                        s_topDrawn[i].y0, s_topDrawn[i].x1, s_topDrawn[i].y1);
            fprintf(stderr, "%s\n", line.c_str());
        }
        for (Box& b : s_topDrawn)
            b = {};
        Map(pkg);
        s_halfY = F32(kScreenHalfY);
        if (!(s_halfY > 100.0f && s_halfY < 400.0f))
            s_halfY = 240.0f;
        const uint64_t now = NowMs();
        std::lock_guard lock(s_mutex);
        int moved = 0;
        const float fx = game::FrontEndScaleX(), fy = game::FrontEndScaleY();
        for (int p = 0; p < kPartCount; p++)
        {
            const game::hud::Place& at = s_live[p];
            game::hud::PartState& st = s_state[p];
            if (!s_drawn[p].Empty())
            {
                // Back to the game's own place: the inverse of the place it was drawn with.
                const Box& b = s_drawn[p];
                const float k = at.k > 0.01f ? at.k : 1.0f, ax = s_anchorX[p], ay = s_anchorY[p];
                st.x0 = (b.x0 - at.dx - ax) / k + ax;
                st.x1 = (b.x1 - at.dx - ax) / k + ax;
                st.y0 = (b.y0 - at.dy - ay) / k + ay;
                st.y1 = (b.y1 - at.dy - ay) / k + ay;
                st.seen = true;
                s_lastShownMs[p] = now;
                if (!at.Identity() && fx > 0.0f && fy > 0.0f && moved < kPartCount)
                    s_moved[moved++] = { (b.x0 / 320.0f - 1.0f) * fx, (b.x1 / 320.0f - 1.0f) * fx, (1.0f - b.y1 / s_halfY) * fy,
                        (1.0f - b.y0 / s_halfY) * fy };
            }
            st.now = s_lastShownMs[p] && now - s_lastShownMs[p] < 500;
            s_drawn[p] = {};
            // The anchor: the part's box centre where the game puts it.
            if (st.seen)
                game::hud::Anchor(st, s_anchorX[p], s_anchorY[p]);
            else
                s_anchorX[p] = 320.0f, s_anchorY[p] = s_halfY;
        }
        s_movedCount.store(moved, std::memory_order_release);
        bool changed = false;
        for (int p = 0; p < kPartCount; p++)
            if (!(s_live[p] == s_places[p]))
            {
                s_live[p] = s_places[p];
                changed = true;
            }
        if (changed)
            s_dirtyFrames = 3;
        else if (s_dirtyFrames > 0)
            s_dirtyFrames--;
        s_hudShownMs.store(now, std::memory_order_relaxed);
    }

    // A part's polygons as drawn: its object's cached render.
    void AddPolygons(uint32_t object, int part, int top)
    {
        const uint32_t cached = U32(object + 0x58);
        if (!Ptr(cached))
            return;
        const uint32_t head = cached + 0x18;
        uint32_t n = U32(head);
        for (int i = 0; i < 128 && Ptr(n) && n != head; i++, n = U32(n))
            for (int v = 0; v < 4; v++)
            {
                const float x = F32(n + 0x10 + v * 16), y = F32(n + 0x14 + v * 16);
                if (std::isfinite(x) && std::isfinite(y) && std::fabs(x) < 4000.0f && std::fabs(y) < 4000.0f)
                {
                    if (part >= 0)
                        s_drawn[part].Add(x, y);
                    if (top >= 0 && size_t(top) < s_topDrawn.size())
                        s_topDrawn[top].Add(x, y);
                }
            }
    }

    void DumpRender(uint32_t object, int part)
    {
        static int left = 60;
        if (!Dump() || left <= 0)
            return;
        left--;
        const uint32_t cached = U32(object + 0x58);
        std::string line = std::format("[hud] draw {:08X} type {} part {}", U32(object + 0x10), U32(object + 0x18), part);
        if (Ptr(cached))
        {
            line += std::format(" cached flags {:08X} polys {} m", U32(cached + 0xC), U32(cached + 0x20));
            for (int i = 0; i < 16; i++)
                line += std::format(" {:.2f}", F32(cached + 0x30 + i * 4));
            const uint32_t n = U32(cached + 0x18);
            if (Ptr(n) && n != cached + 0x18)
            {
                line += " poly";
                for (int i = 0; i < 40; i++)
                    line += std::format(" {:.2f}", F32(n + i * 4));
            }
        }
        fprintf(stderr, "%s\n", line.c_str());
    }
}

// The front end's package callback that does PrepForPackage's work (the package drawn next to 0x82C64B78; called
// through a vtable at 0x82081488; sub_82307808, PrepForPackage itself, is never called): r4 the package.
PPC_FUNC(sub_822FCBE8)
{
    const uint32_t pkg = ctx.r4.u32;
    __imp__sub_822FCBE8(ctx, base);
    if (pkg != s_pkg)
    {
        s_pkg = pkg;
        static std::unordered_map<uint32_t, bool> hud;
        auto it = hud.find(pkg);
        if (it == hud.end())
        {
            const std::string name = Ptr(pkg) ? Str(U32(pkg + 0xC)) : std::string();
            const bool is = IsHudPackage(name);
            if (hud.size() > 512)
                hud.clear();
            it = hud.emplace(pkg, is).first;
            static int logged = 0;
            if (logged++ < 64)
            {
                std::string raw;
                for (int i = 0; Dump() && i < 32 && Ptr(pkg); i++)
                {
                    const uint32_t w = U32(pkg + i * 4);
                    raw += std::format(" {:X}={:08X}", i * 4, w);
                    if (Ptr(w) && Str(w).size() > 3)
                        raw += "'" + Str(w) + "'";
                }
                fprintf(stderr, "[hud] front-end package %08X '%s'%s%s\n", pkg, name.c_str(), is ? ": the HUD" : "", raw.c_str());
                if (Dump() && Ptr(pkg))
                {
                    int budget = 30;
                    DumpObjects(pkg + 0x50, 0, budget);
                }
            }
        }
        s_inHud = it->second;
    }
    if (s_inHud)
        HudFrame(pkg);
}

// cFEngRender::RenderObject: r4 the object.
PPC_FUNC(sub_82307378)
{
    if (!s_inHud)
    {
        __imp__sub_82307378(ctx, base);
        return;
    }
    const uint32_t object = ctx.r4.u32;
    auto it = s_byObject.find(object);
    if (it == s_byObject.end())
    {
        __imp__sub_82307378(ctx, base);
        return;
    }
    const int part = it->second.part, top = it->second.top;
    if (part < 0 && !Dump())
    {
        __imp__sub_82307378(ctx, base);
        return;
    }
    if (part >= 0 && s_live[part].hidden)
        return;
    const uint32_t flags = U32(object + 0x1C);
    const bool dirty = s_dirtyFrames > 0 && !(flags & kDirty);
    if (dirty)
        W32(object + 0x1C, flags | kDirty);
    s_curPart = part;
    __imp__sub_82307378(ctx, base);
    s_curPart = -1;
    if (dirty)
        W32(object + 0x1C, U32(object + 0x1C) & ~kDirty);
    // (Hidden by the game: flags 8 or 4, nothing drawn.)
    if (!(flags & 0xC))
        AddPolygons(object, part, top);
    DumpRender(object, part);
}

// cFEngRender::MakeRenderMatrix: r4 the object's data, r5 the matrix.
PPC_FUNC(sub_82305AB8)
{
    const uint32_t data = ctx.r4.u32, matrix = ctx.r5.u32;
    __imp__sub_82305AB8(ctx, base);
    if (!s_inHud)
        return;
    auto it = s_topByData.find(data);
    if (it == s_topByData.end())
        return;
    const int part = it->second;
    const game::hud::Place& at = s_live[part];
    if (at.dx == 0.0f && at.dy == 0.0f && at.k == 1.0f)
        return;
    // Row vectors, the translation in row 3, centred on the screen (the renderer adds 320, 240 after): each
    // row's x and y times k, and the translation about the anchor, then the offset.
    const float k = at.k, ax = s_anchorX[part] - 320.0f, ay = s_anchorY[part] - s_halfY;
    for (int r = 0; r < 3; r++)
    {
        WF32(matrix + r * 16 + 0, F32(matrix + r * 16 + 0) * k);
        WF32(matrix + r * 16 + 4, F32(matrix + r * 16 + 4) * k);
    }
    WF32(matrix + 48, (F32(matrix + 48) - ax) * k + ax + at.dx);
    WF32(matrix + 52, (F32(matrix + 52) - ay) * k + ay + at.dy);
}

namespace game::hud
{
    const char* Key(int part) { return part >= 0 && part < kPartCount ? kParts[part].key : ""; }
    const char* Name(int part, bool spanish) { return part >= 0 && part < kPartCount ? (spanish ? kParts[part].es : kParts[part].en) : ""; }

    void SetPlaces(const Place (&places)[kPartCount])
    {
        std::lock_guard lock(s_mutex);
        for (int p = 0; p < kPartCount; p++)
        {
            Place v = places[p];
            v.k = std::clamp(v.k, 0.4f, 2.5f);
            s_places[p] = v;
        }
    }

    void Parts(PartState (&out)[kPartCount])
    {
        std::lock_guard lock(s_mutex);
        const uint64_t now = NowMs();
        for (int p = 0; p < kPartCount; p++)
        {
            out[p] = s_state[p];
            out[p].now = s_lastShownMs[p] && now - s_lastShownMs[p] < 500;
        }
    }

    bool Shown()
    {
        const uint64_t t = s_hudShownMs.load(std::memory_order_relaxed);
        return t && NowMs() - t < 500;
    }

    bool InMovedPart(float x0, float x1, float y0, float y1)
    {
        const int n = s_movedCount.load(std::memory_order_acquire);
        if (n == 0)
            return false;
        std::lock_guard lock(s_mutex);
        constexpr float m = 0.02f;
        for (int i = 0; i < n && i < kPartCount; i++)
        {
            const ClipBox& b = s_moved[i];
            // (Either way up: the front end's y scale may come negative, game/ultrawide.h.)
            if (x0 >= b.x0 - m && x1 <= b.x1 + m &&
                ((y0 >= b.y0 - m && y1 <= b.y1 + m) || (-y1 >= b.y0 - m && -y0 <= b.y1 + m)))
                return true;
        }
        return false;
    }
}
