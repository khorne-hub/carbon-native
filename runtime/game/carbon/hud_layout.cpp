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
// FEMinNode on the 360). A package (FENode: +0xC its name, "HUD_SingleRace.fng";
// +0x38 its path) keeps its objects' list at +0x44 (MW's GameCube layout has
// it at +0x50: the 360's lists start with their vptr). A cached render (112 bytes): +0x18 its polygons (a bTList: next,
// prev), +0x30 the matrix it was drawn with; a polygon's four vertices, 16
// bytes apart from +0x10, already in FE px.
#include <stdafx.h>
#include <game/hud_layout.h>
#include <game/ultrawide.h>
#include <cpu/guest_time.h>
#include <kernel/function.h>
#ifdef __ANDROID__
#include <port/port_settings.h>
#endif

#include <algorithm>
#include <bit>
#include <filesystem>
#include <fstream>
#include <sstream>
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
extern "C" PPC_FUNC(__imp__sub_82514AA0);
extern "C" PPC_FUNC(__imp__sub_82514A30);
extern "C" PPC_FUNC(__imp__sub_82514978);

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
    // A guest pointer worth following (the whole 4 GB are mapped: game/kernel's heaps reach 0xBFFFFFFF).
    bool Ptr(uint32_t a) { return a >= 0x00100000u && a < 0xFFFF0000u; }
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
    constexpr uint32_t kPackageObjects = 0x44;     // a package's top-level objects (FEMinList: vptr, count, head, tail)
    // Development: NFSC_HUD_MAPDIAG=1 logs the minimap's view as it is set; NFSC_HUD_MMAP, a mask: what of it takes the
    // part's place (1 its matrix, 2 its rect; 3 both, the default).
    bool MapDiag() { static const bool on = [] { const char* v = std::getenv("NFSC_HUD_MAPDIAG"); return v && v[0] == '1'; }(); return on; }
    int MapMask()
    {
        static const int m = [] { const char* v = std::getenv("NFSC_HUD_MMAP"); return v ? atoi(v) : 3; }();
        return m;
    }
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
        { "busted", "PERSECUCIÓN", "PURSUIT" },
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
        auto hash = [](uint32_t h, int part) { s_hashParts.push_back({ h, part }); };
        using namespace game::hud;
        // HUD_SingleRace.fng (the race's and the city's HUD) as the game builds it: five objects at the top, the
        // parts inside them (names from Most Wanted's HUD where the hash is the same, else by where it draws).
        //   FB3B0BD0 the centre: AB9C1D4D its messages (the countdown, 321_GO_GROUP, among them)
        //   1603009E the left: the minimap (its disc, rings and halves) and, at its top, the pursuit's icons
        //   00A1A862 the minimap's icons (68 of them, put on the map by the game's code)
        //   5D0101F1 the right: 5C7A5C8A's groups (laps and time, the racers, the gauges...), the second meter
        add("RaceInformationGroup", kLaps);   // B1C5ED0D
        add("LeaderBoardGroup", kLeader);     // 5ED609A1
        hash(0xAB8A0643u, kTach);             // the gauges: tachometer, speed, gear (SpeedometerGroup 941FFF09 in it)
        hash(0x3A163857u, kNitro);            // the nitrous meter
        hash(0xE44B5D54u, kNitro);            // the Speedbreaker meter
        hash(0xAB9C1D4Du, kMessage);          // the centre's messages and the countdown
        hash(0xC46A80A9u, kHeat);             // the heat meter: the two arcs round the minimap, the flame and its level
        hash(0x3345911Du, kBusted);           // the pursuit's icons, top left
        hash(0x3B1B624Au, kBusted);
        hash(0x2B63BED6u, kBusted);
        hash(0x9F569138u, kBusted);
        hash(0x6CD0C4B8u, kMinimap);          // the minimap: its dark disc (03A00D82) and the player's arrow
        hash(0x40CDC515u, kMinimap);          // its ring (160 x 160)
        hash(0xF2A54430u, kMinimap);          // its inner disc (134 x 134)
        hash(0x00A1A862u, kMinimap);          // its icons (68, put on the map by the game's code)
        hash(0x0F365871u, kMinimap);          // its roads (in the centre group; the route over them: 0x572181E6)
        // (Its roads: 0x572181E6, drawn by the game's code: RenderObject below.)
        // Every race mode draws this same package (the game's only HUD packages are HUD_SingleRace.fng and the split
        // screen's HUD_Player1/2.fng); a mode shows its own groups of it. Seen in each on the Galaxy (NFSC_HUD_DUMP):
        // circuit, sprint and checkpoint use the parts above; drift its score in the messages (7DDA59D4) and the
        // racers; the canyon duel two groups of the right column besides, named here:
        hash(0xABA3B16Fu, kLaps);             // the canyon's points bar, under its points and over COMPLETE (laps' column)
        hash(0x2CBBF14Au, kPosition);         // the canyon's gap to the rival (the dashed steps and the feet), under it
    }

    // Development: hud_parts.txt beside nfsc-port.ini, lines "<hash in hex, or an object's name> <part key>"
    // (a key not a part's: left out), looked at again every few seconds: taken before the table.
    std::vector<HashPart> s_fileParts;
    bool ReadPartsFile()
    {
#ifdef __ANDROID__
        static std::filesystem::file_time_type seen{};
        static bool had = false;
        std::error_code ec;
        const auto path = port::DataDir() / "hud_parts.txt";
        const auto t = std::filesystem::last_write_time(path, ec);
        if (ec)
        {
            const bool changed = had;
            had = false;
            s_fileParts.clear();
            return changed;
        }
        if (had && t == seen)
            return false;
        had = true;
        seen = t;
        s_fileParts.clear();
        std::ifstream in(path);
        std::string line;
        while (std::getline(in, line))
        {
            std::istringstream l(line);
            std::string what, key;
            if (!(l >> what >> key) || what[0] == '#')
                continue;
            uint32_t hash = 0;
            const bool hex = what.size() == 8 && what.find_first_not_of("0123456789abcdefABCDEF") == std::string::npos;
            hash = hex ? uint32_t(std::stoul(what, nullptr, 16)) : HashUpper(what.c_str());
            int part = -2;
            for (int p = 0; p < kPartCount; p++)
                if (key == kParts[p].key)
                    part = p;
            if (key == "none")
                part = -1;
            if (part != -2)
                s_fileParts.push_back({ hash, part });
        }
        fprintf(stderr, "[hud] hud_parts.txt: %zu objects\n", s_fileParts.size());
        return true;
#else
        return false;
#endif
    }

    int PartOfHash(uint32_t hash)
    {
        Table();
        for (const HashPart& h : s_fileParts)
            if (h.hash == hash)
                return h.part;
        for (const HashPart& h : s_hashParts)
            if (h.hash == hash)
                return h.part;
        return -1;
    }

    // The game's HUD packages: HUD_SingleRace.fng (every race mode, the city) and HUD_Player1/2.fng (split screen), in
    // any case.
    bool IsHudPackage(const std::string& name)
    {
        return name.size() > 4 && (name[0] | 0x20) == 'h' && (name[1] | 0x20) == 'u' && (name[2] | 0x20) == 'd' && name[3] == '_';
    }

    // The parts found in a package's tree down to depth 3, a bit each (the HUD's parts are its groups at depths 1 to 3:
    // a package without its name still is the HUD when three of them are in it; no menu has one).
    uint32_t PartsInTree(uint32_t list, int depth, int& budget)
    {
        uint32_t mask = 0;
        uint32_t n = U32(list + 4), o = U32(list + 8);
        for (uint32_t i = 0; i < n && i < 512 && Ptr(o) && budget > 0; i++, budget--, o = U32(o + 4))
        {
            const int part = PartOfHash(U32(o + 0x10));
            if (part >= 0)
                mask |= 1u << part;
            else if (U32(o + 0x18) == 5 && depth < 3)
                mask |= PartsInTree(o + 0x5C, depth + 1, budget);
        }
        return mask;
    }

    // --- Off the console's frame (the menus on a wider screen) ------------------
    // The front end is Hor+ (game/carbon/ultrawide.cpp): a screen wider than 16:9 shows more of the 640 x 480
    // front end at its sides, and with it what the game keeps just out of the console's frame. The profile picker
    // (ALIAS, MC_List.fng: the storage list) has a column of seven bars with the game's unlocalized placeholder text
    // ("UNLOCALIZED...", strings 9B483B04-09 and 044F9B51 at x 855-945 of the front end) just past the right edge of
    // the console's frame (x 783.8), and a 20:9 screen showed them. In the packages below, a leaf object of the menu
    // whose polygons, as its cached render last built them, have their centre outside the console's 16:9 frame is not
    // drawn: those strings and the bars under them (from x ~776, their centre past the edge), which a 16:9 screen
    // shows a sliver of at most; the list, its title and its prompts are well inside. Only there: in the other menus
    // much of what lies past the frame is meant to be seen on a wide screen (the world map's territories, labels).
    // NFSC_FE_OFFFRAME (env.txt): 0 as before; "all" every menu package, by the stricter rule (wholly outside the
    // frame; measurements only: the world map loses a label that shows); "pkg:<a.fng>,<b.fng>" those packages
    // (tests). NFSC_FE_OFFFRAME_LOG=1: each object out of the frame, once (package, hash, box), left out or not.
    constexpr const char* kOffFramePackages[] = { "MC_List.fng" };
    struct OffFrameMode
    {
        bool all = false, none = false;
        std::vector<std::string> packages;
    };
    const OffFrameMode& OffFrame()
    {
        static const OffFrameMode m = [] {
            OffFrameMode r;
            const char* v = std::getenv("NFSC_FE_OFFFRAME");
            const std::string e = v ? v : "";
            if (e == "0")
                r.none = true;
            else if (e == "all")
                r.all = true;
            else if (e.rfind("pkg:", 0) == 0)
            {
                std::stringstream ss(e.substr(4));
                for (std::string item; std::getline(ss, item, ',');)
                    if (!item.empty())
                        r.packages.push_back(item);
            }
            else
                for (const char* name : kOffFramePackages)
                    r.packages.push_back(name);
            std::string list;
            for (const std::string& name : r.packages)
                list += " " + name;
            fprintf(stderr, "[fe] off the console's frame: %s\n", r.none ? "drawn (NFSC_FE_OFFFRAME=0)" : r.all ? "not drawn, every menu"
                : ("not drawn in" + list).c_str());
            return r;
        }();
        return m;
    }
    bool OffFrameLog() { static const bool on = [] { const char* v = std::getenv("NFSC_FE_OFFFRAME_LOG"); return v && v[0] == '1'; }(); return on; }
    std::string s_pkgName;           // the package drawn now (a menu's: PrepForPackage)
    bool s_pkgOffFrame = false;      // its objects out of the frame are left out
    bool s_pkgByCentre = false;      // and those whose centre is (OffFramePackages: not "all")

    // Whether a menu's leaf object lies wholly outside the console's frame (byCentre: or its centre does), by its
    // cached polygons (not rebuilt this frame: its flags have no FF_Dirty, and it isn't hidden by the game); x0..y1 its
    // box (FE px) when it does.
    bool OutOfFrame(uint32_t object, bool byCentre, float& x0, float& x1, float& y0, float& y1)
    {
        if (U32(object + 0x18) == 5)  // a group: its children are drawn through its render context
            return false;
        if (U32(object + 0x1C) & (kDirty | 0xC))
            return false;
        const uint32_t cached = U32(object + 0x58);
        const float gx = game::FrontEndGameScaleX(), gy = game::FrontEndGameScaleY();
        if (!Ptr(cached) || !(gx > 0.05f) || !(gy > 0.05f))
            return false;
        const float left = 320.0f - 320.0f / gx, right = 320.0f + 320.0f / gx;
        const float top = 240.0f - 240.0f / gy, bottom = 240.0f + 240.0f / gy;
        x0 = y0 = 1e30f;
        x1 = y1 = -1e30f;
        int shown = 0;
        const uint32_t head = cached + 0x18;
        uint32_t n = U32(head);
        for (int i = 0; i < 128 && Ptr(n) && n != head; i++, n = U32(n))
        {
            bool clear = true;
            for (int v = 0; v < 4; v++)
                clear = clear && (U32(n + 0x90 + v * 4) & 0xFF) == 0;
            if (clear)
                continue;
            for (int v = 0; v < 4; v++)
            {
                const float x = F32(n + 0x10 + v * 16), y = F32(n + 0x14 + v * 16);
                if (!std::isfinite(x) || !std::isfinite(y))
                    return false;
                x0 = std::min(x0, x);
                x1 = std::max(x1, x);
                y0 = std::min(y0, y);
                y1 = std::max(y1, y);
            }
            shown++;
        }
        if (!shown || (Ptr(n) && n != head))  // nothing drawn, or more polygons than looked at
            return false;
        if (x0 >= right || x1 <= left || y0 >= bottom || y1 <= top)
            return true;
        const float cx = (x0 + x1) * 0.5f, cy = (y0 + y1) * 0.5f;
        return byCentre && (cx >= right || cx <= left || cy >= bottom || cy <= top);
    }

    // --- The game's render thread ------------------------------------------
    struct ObjInfo
    {
        int part;     // -1: not one of ours (still drawn as the game does)
        int tops[4];  // NFSC_HUD_DUMP: it and its ancestors down to depth 3, as indices in s_tops (-1 none)
        bool box = true;  // its polygons make its part's box (not the minimap's icons: they come and go at its edge)
        // The minimap's icons (RACE_ICONS_GROUP_FADER's children and theirs): the group's data, and the data of the
        // icon it belongs to (the group's child it is or is under), where the game puts it (IconParked).
        uint32_t iconGroup = 0, iconRoot = 0;
        bool mirror = false;  // MIRROR_FADER or under it: the rear-view mirror's frame (RenderObject)
        uint32_t hash = 0;    // the object's name hash when mapped (another object at its address since: not this)
    };
    struct Top
    {
        uint32_t object, hash;
        int part;   // the part it is the root of (-1 none)
        int depth;
    };
    std::vector<Top> s_tops;
    uint32_t s_pkg = 0;             // the package drawn now (PrepForPackage)
    bool s_inHud = false;           // it is the HUD
    uint32_t s_hudPkg = 0;          // the HUD package last seen
    uint32_t s_hudCount = 0;        // its top-level count when mapped
    uint32_t s_hudHead = 0;         // and its first top-level object (the HUD made again at the same address: another)
    uint64_t s_frame = 0;           // HUD frames
    uint64_t s_unmappedMapMs = 0;   // the last time an object of the HUD not mapped (or not the one mapped there) mapped it again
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
    uint32_t s_rendersSince = 0;  // the HUD's objects drawn since its boxes were last published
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
    // Every part drawn in the last HUD frame, the same way (video/frame_gen.h: never warped), and when.
    ClipBox s_frameBoxes[kPartCount];
    int s_frameBoxCount = 0;
    uint64_t s_frameBoxesMs = 0;

    // NFSC_HUD_DUMP=1 (env.txt, set after the library loads: read on first use): the packages, their objects and boxes.
    bool Dump() { static const bool on = [] { const char* v = std::getenv("NFSC_HUD_DUMP"); return v && v[0] == '1'; }(); return on; }
    // NFSC_HUD_ICONDIAG=1: every few seconds, the minimap's objects drawn in one frame (where the game put each and
    // where it was drawn) and its icons kept parked (IconParked).
    bool IconDiag() { static const bool on = [] { const char* v = std::getenv("NFSC_HUD_ICONDIAG"); return v && v[0] == '1'; }(); return on; }
    std::vector<std::string> s_iconDiag;  // the frame's lines
    bool IconDiagFrame() { return IconDiag() && s_frame % 150 == 0; }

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
            const int part = PartOfHash(hash);
            fprintf(stderr, "[hud] %*s%08X '%s' type %u flags %08X rc %u pos %.1f %.1f size %.2f %.2f%s%s\n", depth * 2, "", hash,
                Str(U32(o + 0x14)).c_str(), type, flags, U16(o + 0x20), px, py, sx, sy,
                type == 5 ? std::format(" children {}", U32(o + 0x5C + 4)).c_str() : "",
                part >= 0 ? std::format(" -> {}", kParts[part].key).c_str() : "");
            if (type == 5 && depth < (Dump() ? 4 : 0))
                DumpObjects(o + 0x5C, depth + 1, budget);
            o = U32(o + 4);
        }
    }

    // A part is the object (a group, at any depth: Carbon's HUD has a few groups at the top holding the rest)
    // whose name is in the table, and everything under it; the nearest such object up the tree decides.
    // The minimap's icons and its roads: not its box (the icons come and go at its edge, the roads reach past its disc).
    bool NotBox(uint32_t hash) { return hash == 0x00A1A862u || hash == 0x0F365871u; }
    constexpr uint32_t kMinimapIcons = 0x00A1A862u;  // RACE_ICONS_GROUP_FADER: the minimap's icons
    constexpr uint32_t kMirrorFader = 0x7FAC287Bu;   // MIRROR_FADER: the rear-view mirror's frame, top centre
    constexpr uint32_t kRightColumn = 0x5C7A5C8Au;   // the right's groups: laps and time, the racers, the gauges, the modes' own
    void MapTree(uint32_t list, int part, const int (&chain)[4], int depth, bool box = true, uint32_t iconGroup = 0,
        uint32_t iconRoot = 0, bool mirror = false, uint32_t parent = 0)
    {
        uint32_t n = U32(list + 4), o = U32(list + 8);
        for (uint32_t i = 0; i < n && i < 512 && Ptr(o) && s_byObject.size() < kMaxObjects; i++)
        {
            const uint32_t hash = U32(o + 0x10);
            // (The icon group's children are its icons; what is under one belongs to it.)
            const uint32_t icon = iconGroup && !iconRoot ? U32(o + 0x2C) : iconRoot;
            int p = part, root = -1;
            if (p < 0)
            {
                root = PartOfHash(hash);
                // A group of the right column the table doesn't name (a mode's own: one not seen on a phone yet) is the
                // rest's, OTHER: kept out of the made pictures' warp and placed like the others, not left behind.
                if (root < 0 && parent == kRightColumn && hash != 0xFFFFFFFFu)
                    root = game::hud::kOther;
            }
            if (root >= 0)
            {
                p = root;
                const uint32_t data = U32(o + 0x2C);
                if (Ptr(data))
                    s_topByData[data] = p;
            }
            int c[4] = { chain[0], chain[1], chain[2], chain[3] };
            if (depth <= 3)
            {
                c[depth] = int(s_tops.size());
                s_tops.push_back({ o, hash, root, depth });
            }
            const bool b = box && !(root >= 0 && NotBox(hash));
            const bool m = mirror || hash == kMirrorFader;
            s_byObject[o] = { p, { c[0], c[1], c[2], c[3] }, b, Ptr(icon) ? iconGroup : 0u, Ptr(icon) ? icon : 0u, m, hash };
            if (U32(o + 0x18) == 5 && depth < 8)
            {
                if (hash == kMinimapIcons && Ptr(U32(o + 0x2C)))
                    MapTree(o + 0x5C, p, c, depth + 1, b, U32(o + 0x2C), 0, m, hash);
                else
                    MapTree(o + 0x5C, p, c, depth + 1, b, iconGroup, icon, m, hash);
            }
            o = U32(o + 4);
        }
    }

    // The HUD package as mapped isn't the one drawn now: another package, its count changed, or the same package
    // made again at the same address (its first top-level object is another one then). The game makes the HUD again
    // after its pause, for a restart and for each race, often where the last one was: kept as it was mapped, its
    // objects weren't found (drawn as the game draws them: the mirror's empty frame came back, the player's places
    // didn't apply), and with none of them counted as drawn the HUD's frame never went on to map it again.
    bool MapStale(uint32_t pkg)
    {
        return pkg != s_hudPkg || U32(pkg + kPackageObjects + 4) != s_hudCount || U32(pkg + kPackageObjects + 8) != s_hudHead;
    }

    // The HUD package's objects, mapped to their parts (again when it changes as above, when an object of it drawn
    // isn't mapped (MapAgain) or every few seconds: objects come and go with the race's mode).
    void Map(uint32_t pkg, bool force = false)
    {
        const uint32_t count = U32(pkg + kPackageObjects + 4), head = U32(pkg + kPackageObjects + 8);
        if (!force && !MapStale(pkg) && s_frame % 240 != 0)
            return;
        const bool fresh = pkg != s_hudPkg, again = !fresh && head != s_hudHead;
        s_hudPkg = pkg;
        s_hudCount = count;
        s_hudHead = head;
        s_byObject.clear();
        s_topByData.clear();
        s_tops.clear();
        MapTree(pkg + kPackageObjects, -1, { -1, -1, -1, -1 }, 0);
        s_topDrawn.assign(s_tops.size(), Box{});
        if (again)
        {
            s_dirtyFrames = 3;
            static int logged = 0;
            if (logged++ < 16)
                fprintf(stderr, "[hud] package %08X '%s' made again at the same address: mapped again (%u top-level objects, %zu in all)\n", pkg,
                    Str(U32(pkg + 0xC)).c_str(), count, s_byObject.size());
        }
        if (fresh)
        {
            s_dirtyFrames = 3;
            static int logged = 0;
            if (logged++ < 8)
            {
                fprintf(stderr, "[hud] package %08X '%s': %u top-level objects, %zu in all\n", pkg, Str(U32(pkg + 0xC)).c_str(), count,
                    s_byObject.size());
                int budget = Dump() ? 600 : 80;
                DumpObjects(pkg + kPackageObjects, 0, budget);
            }
        }
    }

    // An object drawn in the HUD that isn't mapped, or another object at a mapped one's address: the package's objects
    // changed without its count or first object changing. Mapped again at once (before it is drawn: the mirror's frame
    // isn't seen), at most every 250 ms (an object outside the package's tree would ask each time).
    bool MapAgain(uint32_t object, uint32_t hash)
    {
        const uint64_t now = NowMs();
        if (!Ptr(s_pkg) || now - s_unmappedMapMs < 250)
            return false;
        s_unmappedMapMs = now;
        Map(s_pkg, true);
        static int logged = 0;
        if (logged++ < 24)
        {
            const auto it = s_byObject.find(object);
            const bool found = it != s_byObject.end() && it->second.hash == hash;
            fprintf(stderr, "[hud] object %08X (%08X, type %u) of the HUD not mapped: mapped again (%zu objects)%s\n", object, hash,
                U32(object + 0x18), s_byObject.size(), !found ? ", still not in its tree" : it->second.mirror ? ", the mirror's frame" : "");
        }
        return true;
    }

    // The HUD's frame begins (its package is drawn next): last frame's boxes published, this frame's places taken.
    void HudFrame(uint32_t pkg)
    {
        // The package's callback comes more than once a frame (its draws between two of them, or none): a frame's
        // boxes are published when some of its objects were drawn since the last time and a few ms have gone by.
        static uint64_t lastUs = 0;
        static uint32_t calls = 0;
        calls++;
        const uint64_t us = uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
        // (A new HUD package always goes on to be mapped: the game makes the HUD again after its pause, at another
        // address, and its objects aren't counted as drawn until they are mapped. Measured on the Galaxy: after a
        // pause the parts were never seen again, so the player's places and the in-between pictures stopped. The same
        // when it is made again at the same address: MapStale.)
        if (s_frame > 0 && !MapStale(pkg) && (s_rendersSince == 0 || us - lastUs < 4000))
            return;
        lastUs = us;
        s_rendersSince = 0;
        if (IconDiagFrame() && !s_iconDiag.empty())
        {
            fprintf(stderr, "[hud] minimap objects, frame %llu (%zu):\n", (unsigned long long)s_frame, s_iconDiag.size());
            for (const std::string& l : s_iconDiag)
                fprintf(stderr, "[hud]   %s\n", l.c_str());
        }
        s_iconDiag.clear();
        s_frame++;
        if (Dump() && s_frame % 600 == 0)
            fprintf(stderr, "[hud] the package's callback: %u calls in %llu frames\n", calls, (unsigned long long)s_frame);
        if (s_frame % 150 == 1 && ReadPartsFile())
            s_hudPkg = 0;  // (mapped again below)
        if (Dump() && s_frame % 150 == 0)
        {
            std::string line = std::format("[hud] boxes, frame {}:", s_frame);
            for (size_t i = 0; i < s_tops.size() && i < s_topDrawn.size(); i++)
                if (!s_topDrawn[i].Empty() && U32(s_tops[i].object + 0x18) == 5 && s_tops[i].hash != 0xFFFFFFFFu)
                    line += std::format(" {}{:08X}{}[{:.0f} {:.0f} {:.0f} {:.0f}]", std::string(size_t(s_tops[i].depth), '.'), s_tops[i].hash,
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
        int moved = 0, boxes = 0;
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
                // (OTHER, the groups not named: kept out of the warp unless they cover half the front end's width or
                // height: one that big would hold the world still under it.)
                const bool keep = p != game::hud::kOther || (b.x1 - b.x0 <= 320.0f && b.y1 - b.y0 <= 240.0f);
                if (fx > 0.0f && boxes < kPartCount && keep)
                    s_frameBoxes[boxes++] = { (b.x0 / 320.0f - 1.0f) * fx, (b.x1 / 320.0f - 1.0f) * fx, (1.0f - b.y1 / s_halfY) * fy,
                        (1.0f - b.y0 / s_halfY) * fy };
            }
            st.now = !s_drawn[p].Empty();  // (in this frame: the editor's "not up now")
            s_drawn[p] = {};
            // The anchor: the part's box centre where the game puts it.
            if (st.seen)
                game::hud::Anchor(st, s_anchorX[p], s_anchorY[p]);
            else
                s_anchorX[p] = 320.0f, s_anchorY[p] = s_halfY;
        }
        s_movedCount.store(moved, std::memory_order_release);
        s_frameBoxCount = boxes;
        s_frameBoxesMs = now;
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
    void AddPolygons(uint32_t object, int part, const int* tops, bool box)
    {
        const uint32_t cached = U32(object + 0x58);
        if (!Ptr(cached))
            return;
        const uint32_t head = cached + 0x18;
        uint32_t n = U32(head);
        for (int i = 0; i < 128 && Ptr(n) && n != head; i++, n = U32(n))
        {
            // Not a polygon that shows: clear (its four colours' alpha, the low byte, 0) or parked off the screen
            // (the minimap's spare icons wait below it): the part's box is what the player sees.
            bool clear = true;
            float cx = 0, cy = 0;
            for (int v = 0; v < 4; v++)
            {
                clear = clear && (U32(n + 0x90 + v * 4) & 0xFF) == 0;
                cx += F32(n + 0x10 + v * 16) * 0.25f;
                cy += F32(n + 0x14 + v * 16) * 0.25f;
            }
            if (clear || !std::isfinite(cx) || !std::isfinite(cy) || cx < -220.0f || cx > 860.0f || cy < -40.0f || cy > 520.0f)
                continue;
            for (int v = 0; v < 4; v++)
            {
                const float x = F32(n + 0x10 + v * 16), y = F32(n + 0x14 + v * 16);
                if (std::isfinite(x) && std::isfinite(y) && std::fabs(x) < 4000.0f && std::fabs(y) < 4000.0f)
                {
                    if (part >= 0 && box)
                        s_drawn[part].Add(x, y);
                    for (int k = 0; k < 4; k++)
                        if (tops[k] >= 0 && size_t(tops[k]) < s_topDrawn.size())
                            s_topDrawn[tops[k]].Add(x, y);
                }
            }
        }
    }

    // A minimap icon the game parked: the game hides the icons it isn't using (the spare ones, the hiding spots'
    // outside a cooldown...) by putting them below its 640 x 480 front end, out of the frame, some of them still
    // pulsing; the minimap's own icons stay round its disc, well inside the frame. Moved or sized with the minimap they
    // would come into the screen (a pulsing hiding-spot ring in the middle of it): while the player has the minimap
    // elsewhere, they are left out, as the game's frame leaves them out. Where the game put it: its icon's position
    // (the icon group's child it is or is under; set by the game's code), in FE px of the game's own place.
    bool IconParked(const ObjInfo& info, float* gx = nullptr, float* gy = nullptr)
    {
        if (!info.iconRoot)
            return false;
        float x = 320.0f + F32(info.iconRoot + 0x1C), y = s_halfY + F32(info.iconRoot + 0x20);
        if (info.iconGroup)
            x += F32(info.iconGroup + 0x1C), y += F32(info.iconGroup + 0x20);
        if (gx)
            *gx = x, *gy = y;
        if (!std::isfinite(x) || !std::isfinite(y))
            return true;
        // (Below or above the frame; past its sides by more than a screen as wide as 20:9 shows.)
        return y > 2.0f * s_halfY || y < 0.0f || x < -320.0f || x > 960.0f;
    }

    // NFSC_HUD_ICONDIAG: an object of the minimap as drawn (or kept parked).
    void IconDiagLine(uint32_t object, const ObjInfo& info, bool parked)
    {
        if (!IconDiagFrame() || s_iconDiag.size() >= 120)
            return;
        float gx = 0, gy = 0;
        IconParked(info, &gx, &gy);
        const uint32_t data = U32(object + 0x2C);
        std::string line = std::format("{:08X} type {} flags {:08X}", U32(object + 0x10), U32(object + 0x18), U32(object + 0x1C));
        if (Ptr(data))
            line += std::format(" pos {:.1f} {:.1f} size {:.2f} {:.2f} alpha {}", F32(data + 0x1C), F32(data + 0x20), F32(data + 0x38),
                F32(data + 0x3C), U32(data + 0xC));
        if (info.iconRoot)
            line += std::format(" icon at {:.1f} {:.1f}{}", gx, gy, parked ? " PARKED (not drawn)" : "");
        const uint32_t cached = U32(object + 0x58);
        if (!parked && Ptr(cached))
        {
            Box b;
            const uint32_t head = cached + 0x18;
            uint32_t n = U32(head);
            for (int i = 0; i < 128 && Ptr(n) && n != head; i++, n = U32(n))
                for (int v = 0; v < 4; v++)
                {
                    const float x = F32(n + 0x10 + v * 16), y = F32(n + 0x14 + v * 16);
                    if (std::isfinite(x) && std::isfinite(y))
                        b.Add(x, y);
                }
            if (!b.Empty())
                line += std::format(" drawn [{:.0f} {:.0f} {:.0f} {:.0f}]", b.x0, b.y0, b.x1, b.y1);
        }
        s_iconDiag.push_back(std::move(line));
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

namespace
{
    // A part's place on a matrix that maps to FE px (row vectors, the translation in row 3): sized about the part's
    // anchor and moved, as MakeRenderMatrix's parts are.
    void PlaceMatrix(uint32_t m, int part)
    {
        const game::hud::Place& at = s_live[part];
        const float k = at.k, ax = s_anchorX[part], ay = s_anchorY[part];
        for (int r = 0; r < 3; r++)
        {
            WF32(m + r * 16 + 0, F32(m + r * 16 + 0) * k);
            WF32(m + r * 16 + 4, F32(m + r * 16 + 4) * k);
        }
        WF32(m + 48, (F32(m + 48) - ax) * k + ax + at.dx);
        WF32(m + 52, (F32(m + 52) - ay) * k + ay + at.dy);
    }
    // A point in FE px so.
    void PlacePoint(uint32_t v, int part)
    {
        const game::hud::Place& at = s_live[part];
        const float k = at.k, ax = s_anchorX[part], ay = s_anchorY[part];
        WF32(v + 0, (F32(v + 0) - ax) * k + ax + at.dx);
        WF32(v + 4, (F32(v + 4) - ay) * k + ay + at.dy);
    }

    // The minimap's roads (0x572181E6's RenderObject, sub_8235C178): placed while they are set up (-1 none).
    int s_mapPart = -1;
    uint32_t s_mapPlaced = 0;  // the matrix already placed (the view's draw and its second one share it)
    void LogMap(const char* what, uint32_t a, int n)
    {
        static uint32_t calls = 0;
        if (!MapDiag() || calls++ % 400 >= 6 || !Ptr(a))
            return;
        std::string line = std::format("[hud] minimap {} (part {}, anchor {:.1f} {:.1f}):", what, s_mapPart,
            s_mapPart >= 0 ? s_anchorX[s_mapPart] : 0.0f, s_mapPart >= 0 ? s_anchorY[s_mapPart] : 0.0f);
        for (int i = 0; i < n; i++)
            line += std::format(" {:.3f}", F32(a + i * 4));
        fprintf(stderr, "%s\n", line.c_str());
    }
}

// The front end's package callback that does PrepForPackage's work (the package drawn next to 0x82C64B78; called
// through a vtable at 0x82081488; sub_82307808, PrepForPackage itself, is never called): r4 the package.
PPC_FUNC(sub_822FCBE8)
{
    const uint32_t pkg = ctx.r4.u32;
    __imp__sub_822FCBE8(ctx, base);
    // (Packages come and go at the same addresses: one where another was, the HUD's too, is another package when its
    // name differs. Seen in the owner's logs: the pause menu where a race's HUD had been was taken for the HUD; a HUD
    // where a menu had been, with that menu's top-level count, wouldn't be, and its mirror's frame would be drawn.)
    const std::string name = Ptr(pkg) ? Str(U32(pkg + 0xC)) : std::string();
    if (pkg != s_pkg || name != s_pkgName)
    {
        s_pkg = pkg;
        s_pkgName = name;
        {
            const OffFrameMode& m = OffFrame();
            const bool listed = std::find(m.packages.begin(), m.packages.end(), s_pkgName) != m.packages.end();
            s_pkgOffFrame = !m.none && (m.all || listed);
            s_pkgByCentre = s_pkgOffFrame && !m.all;
        }
        // Each package's verdict, with its top-level count and name then (one not the HUD is looked at again when its
        // count changes: a package's objects can come after its first frame; any, when its name does).
        struct Verdict
        {
            bool is;
            uint32_t count;
            std::string name;
        };
        static std::unordered_map<uint32_t, Verdict> hud;
        auto it = hud.find(pkg);
        if (it == hud.end() || it->second.name != name ||
            (!it->second.is && Ptr(pkg) && U32(pkg + kPackageObjects + 4) != it->second.count))
        {
            bool is = IsHudPackage(name), byParts = false;
            if (!is && Ptr(pkg))
            {
                // (By its name, the HUD in every race mode and the city; without one, the package with three of its
                // parts down its tree. Its parts are groups at depths 1 to 3, none at the top: the two at the top this
                // asked for before never met.)
                int budget = 1024;
                const uint32_t parts = PartsInTree(pkg + kPackageObjects, 0, budget);
                is = byParts = std::popcount(parts) >= 3;
            }
            const bool again = it != hud.end();  // (looked at again: logged only if it is the HUD now)
            if (hud.size() > 512)
                hud.clear();
            hud[pkg] = { is, Ptr(pkg) ? U32(pkg + kPackageObjects + 4) : 0u, name };
            it = hud.find(pkg);
            static int logged = 0;
            if ((!again || is) && logged++ < 64)
            {
                std::string raw;
                for (int i = 0; Dump() && i < 32 && Ptr(pkg); i++)
                {
                    const uint32_t w = U32(pkg + i * 4);
                    raw += std::format(" {:X}={:08X}", i * 4, w);
                    if (Ptr(w) && Str(w).size() > 3)
                        raw += "'" + Str(w) + "'";
                }
                fprintf(stderr, "[hud] front-end package %08X '%s'%s%s\n", pkg, name.c_str(), byParts ? ": the HUD (by its parts)" : is ? ": the HUD" : "",
                    raw.c_str());
                if (Dump() && Ptr(pkg))
                {
                    int budget = 30;
                    DumpObjects(pkg + kPackageObjects, 0, budget);
                }
            }
        }
        s_inHud = it->second.is;
    }
    if (s_inHud)
        HudFrame(pkg);
}

// cFEngRender::RenderObject: r4 the object.
PPC_FUNC(sub_82307378)
{
    const uint32_t object = ctx.r4.u32;
    if (!s_inHud)
    {
        // A menu's object wholly outside the console's frame (OutOfFrame): not drawn where that is on.
        float x0, x1, y0, y1;
        if ((s_pkgOffFrame || OffFrameLog()) && OutOfFrame(object, s_pkgByCentre, x0, x1, y0, y1))
        {
            if (OffFrameLog())
            {
                static std::unordered_set<uint64_t> logged;
                const uint32_t hash = U32(object + 0x10);
                const uint64_t key = (uint64_t(HashUpper(s_pkgName.c_str())) << 32) | hash;
                if (logged.size() < 2048 && logged.insert(key).second)
                    fprintf(stderr, "[fe] out of the frame: '%s' %08X type %u x %.1f..%.1f y %.1f..%.1f (frame x %.1f..%.1f y %.1f..%.1f)%s\n",
                        s_pkgName.c_str(), hash, U32(object + 0x18), x0, x1, y0, y1,
                        320.0f - 320.0f / game::FrontEndGameScaleX(), 320.0f + 320.0f / game::FrontEndGameScaleX(),
                        240.0f - 240.0f / game::FrontEndGameScaleY(), 240.0f + 240.0f / game::FrontEndGameScaleY(),
                        s_pkgOffFrame ? ": not drawn" : "");
            }
            if (s_pkgOffFrame)
                return;
        }
        __imp__sub_82307378(ctx, base);
        return;
    }
    const uint32_t hash = U32(object + 0x10);
    auto it = s_byObject.find(object);
    if ((it == s_byObject.end() || it->second.hash != hash) && MapAgain(object, hash))
        it = s_byObject.find(object);
    const ObjInfo* info = it != s_byObject.end() && it->second.hash == hash ? &it->second : nullptr;
    if (!info)
    {
        __imp__sub_82307378(ctx, base);
        return;
    }
    // The rear-view mirror's frame: MIRROR_FADER (7FAC287B), a group at the top of the HUD with the frame's sprite,
    // top centre, over where the mirror's picture goes. The mirror is off in this port (graphics_options.cpp), and
    // the frame doesn't follow that (nor the cameras' MIRROR attribute, nor MIRROR_FADER's fade-out script): it was
    // left empty in races and in the city after a BUSTED. Not drawn, in every camera and mode.
    if (info->mirror && !game::hud::MirrorFromGame())
        return;
    // The minimap's roads (0x572181E6, in the centre group): the minimap's.
    const int part = hash == 0x572181E6u ? int(game::hud::kMinimap) : info->part;
    if (part < 0 && !Dump())
    {
        __imp__sub_82307378(ctx, base);
        return;
    }
    if (part >= 0 && s_live[part].hidden)
        return;
    // The minimap's icons the game parked off its frame: not brought into the screen with the minimap.
    if (info->iconRoot && part >= 0 && !s_live[part].Identity() && IconParked(*info))
    {
        IconDiagLine(object, *info, true);
        return;
    }
    const uint32_t flags = U32(object + 0x1C);
    const bool dirty = s_dirtyFrames > 0 && !(flags & kDirty);
    if (dirty)
        W32(object + 0x1C, flags | kDirty);
    s_curPart = part;
    s_rendersSince++;
    // The minimap's roads aren't front-end polygons: RenderObject's special object 0x572181E6 has the minimap's
    // renderer (sub_8235C178, *0x82C64BFC) set its view: the roads' model through a matrix to FE px (the map's
    // zoom, its turn with the car, its centre: +180/+184 off the screen's centre) and a rect (sub_82514AA0) they
    // are clipped to; the view draws them later. The part's place goes on both while it does (hooks below).
    const bool coded = hash == 0x572181E6u;
    const bool placeMap = coded && part >= 0 && (s_live[part].dx != 0.0f || s_live[part].dy != 0.0f || s_live[part].k != 1.0f);
    if (placeMap)
    {
        s_mapPart = part;
        s_mapPlaced = 0;
    }
    __imp__sub_82307378(ctx, base);
    s_mapPart = -1;
    s_curPart = -1;
    if (dirty)
        W32(object + 0x1C, U32(object + 0x1C) & ~kDirty);
    // (Hidden by the game: flags 8 or 4, nothing drawn; the code-drawn ones have no polygons of ours.)
    if (!(flags & 0xC) && !coded)
        AddPolygons(object, part, info->tops, info->box);
    if (part == game::hud::kMinimap)
        IconDiagLine(object, *info, false);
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

// The minimap's view (the renderer's +344; sub_8235C178 sets it): its clip rect (r4 its top left, r5 its bottom
// right, FE px), then its model and matrix (sub_82514A30: r5 the matrix, copied), and a second draw with the same
// matrix (sub_82514978). Placed only while the HUD's minimap sets them.
PPC_FUNC(sub_82514AA0)
{
    if (s_mapPart >= 0 && Ptr(ctx.r4.u32) && Ptr(ctx.r5.u32))
    {
        LogMap("rect", ctx.r4.u32, 2);
        LogMap("rect end", ctx.r5.u32, 2);
        if (MapMask() & 2)
        {
            PlacePoint(ctx.r4.u32, s_mapPart);
            PlacePoint(ctx.r5.u32, s_mapPart);
        }
    }
    __imp__sub_82514AA0(ctx, base);
}

PPC_FUNC(sub_82514A30)
{
    if (s_mapPart >= 0 && Ptr(ctx.r5.u32))
    {
        LogMap("matrix", ctx.r5.u32, 16);
        if ((MapMask() & 1) && ctx.r5.u32 != s_mapPlaced)
        {
            PlaceMatrix(ctx.r5.u32, s_mapPart);
            s_mapPlaced = ctx.r5.u32;
        }
    }
    __imp__sub_82514A30(ctx, base);
}

PPC_FUNC(sub_82514978)
{
    if (s_mapPart >= 0 && Ptr(ctx.r5.u32) && (MapMask() & 1) && ctx.r5.u32 != s_mapPlaced)
    {
        PlaceMatrix(ctx.r5.u32, s_mapPart);
        s_mapPlaced = ctx.r5.u32;
    }
    __imp__sub_82514978(ctx, base);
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
        // (Frozen under our screens, the game's last frame is what is up.)
        const bool up = Shown() || guesttime::Suspended();
        std::lock_guard lock(s_mutex);
        for (int p = 0; p < kPartCount; p++)
        {
            out[p] = s_state[p];
            out[p].now = out[p].now && up;
        }
    }

    bool Shown()
    {
        const uint64_t t = s_hudShownMs.load(std::memory_order_relaxed);
        return t && NowMs() - t < 500;
    }

    int DrawnBoxes(ClipRect* out, int max, uint64_t* ageMs)
    {
        std::lock_guard lock(s_mutex);
        const uint64_t now = NowMs();
        if (ageMs)
            *ageMs = s_frameBoxesMs ? now - s_frameBoxesMs : UINT64_MAX;
        if (!s_frameBoxesMs || now - s_frameBoxesMs >= 500)
            return 0;
        int n = 0;
        for (int i = 0; i < s_frameBoxCount && n < max; i++)
        {
            const ClipBox& b = s_frameBoxes[i];
            out[n++] = { std::min(b.x0, b.x1), std::max(b.x0, b.x1), std::min(b.y0, b.y1), std::max(b.y0, b.y1) };
        }
        return n;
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
