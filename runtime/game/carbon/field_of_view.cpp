// SpeedBreaker runtime. GPL-3.0-or-later (see COPYING). See field_of_view.h.
//
// nfsc-android: the driving cameras' field of view, a % of the game's (port::Prefs::fov, 100 = the game's own).
// Read from Carbon's code (USA Collector's default.xex):
//
//   - Every frame sub_8250ABC0 walks the engine's views (eView, 28 of 0x70 bytes at 0x82FD7090) and sets each
//     one up from its camera (+0x40): sub_822CEA60 takes the camera's FOV, a 16-bit angle at camera +228, and
//     builds the two projections at the view's +64 and +128 from x = 1 / tan(half the horizontal field) and
//     y = 1 / tan(half the vertical), which game/carbon/ultrawide.cpp already sees at 0x822CED84 (f5, f11). The
//     frustum planes the culling tests (eView::GetVisibleState) and the view's H the objects' size on screen is
//     measured with (eView::GetPixelSize, the scenery's models, PixelMinSize) are derived from those matrices
//     right after, in the same function: they follow what is changed here.
//   - What moves a view's camera is a camera mover (the base constructor sub_821AC478: +12 its type, +16 the
//     view's id, +24 the view, +28 the camera). The one in charge is the first of the view's list at +0x44
//     (CameraMover::Enable, sub_821AC6C0, links its node at mover +4 at the head; the one enabled last leads).
//     Type 1 is the driving camera (sub_821B96F8; its update sub_821BB940 writes the camera's FOV from the
//     camera's own attributes): bumper, hood, chase near and far, and the look back. The movies (ICE), the
//     race's start and end, the garage and the menus have other types: they keep the game's field.
//
// What changes: while a player's view is led by a driving camera, its vertical half angle is multiplied by the
// %, and both scales are divided by the same number (tan of the new half angle / tan of the old), so the
// picture keeps the game's proportions; ultrawide.cpp then widens it for the screen as before (Hor+ on a 19.5:9
// phone): the % is over the field the wide screen already gives. The views changed are the ones the game's own
// widescreen code changes with the main view (0x822CEBBC: ids 1, 2, 4, 5 and 21: the players' views, their
// road reflections, drawn from their own cameras and matched to the main view on screen, and 21): their pictures
// have to stay on top of each other. The mirror (3, always off in this port), the shadow maps (16-19), the cars'
// reflection cube (22-27) and every other view keep theirs; the HUD isn't a view.
// Into a driving camera from another one (a race's start, the end of a movie) the change eases in over 0.6 s;
// out of it, at once (the game cuts there).
//
// Measuring (env.txt): NFSC_FOV=<%> for this start (the saved one untouched); NFSC_FOV=alt:<%> the game's in
// even 120-frame windows ([perf]'s) and <%> in odd ones; NFSC_FOV=cycle:<%>,<%>,... each in turn (NFSC_FOV_FRAMES
// a window); NFSC_FOV_LOG=1 the views' cameras and movers logged.
#include <stdafx.h>
#include <kernel/function.h>
#include "field_of_view.h"

#ifdef __ANDROID__
#include <gpu/command_processor.h>
#include <port/port_settings.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace
{
    constexpr uint32_t kViews = 0x82FD7090, kViewBytes = 0x70;
    constexpr uint32_t kViewName = 0x04, kViewCamera = 0x40, kViewMovers = 0x44;
    constexpr uint32_t kMoverNode = 4, kMoverType = 12;
    constexpr uint32_t kCameraFov = 228;
    constexpr uint32_t kDrivingCamera = 1;
    // Half the vertical field at most 75 degrees (150 in all): the tangent stays well clear of its pole.
    constexpr double kMaxHalf = 75.0 * 3.14159265358979323846 / 180.0;
    constexpr float kEaseSeconds = 0.6f;

    uint32_t Load32(uint32_t a)
    {
        return ByteSwap(*static_cast<const uint32_t*>(g_memory.Translate(a)));
    }

    uint16_t Load16(uint32_t a)
    {
        return ByteSwap(*static_cast<const uint16_t*>(g_memory.Translate(a)));
    }

    uint32_t View(uint32_t id)
    {
        return kViews + id * kViewBytes;
    }

    std::string ViewName(uint32_t view)
    {
        std::string name;
        const uint32_t at = Load32(view + kViewName);
        if (at >= 0x82000000 && at < 0x84000000)
            for (uint32_t i = 0; i < 32; i++)
            {
                const uint8_t c = *static_cast<const uint8_t*>(g_memory.Translate(at + i));
                if (c < 32 || c > 126)
                    break;
                name += char(c);
            }
        return name;
    }

    // The mover in charge of a view (0: none): the head of its list.
    uint32_t LeadingMover(uint32_t view)
    {
        const uint32_t head = view + kViewMovers;
        const uint32_t node = Load32(head);
        return node && node != head ? node - kMoverNode : 0;
    }

    // NFSC_FOV (measuring): "<%>" for this start; "alt:<%>" the game's in even windows of NFSC_FOV_FRAMES frames
    // (default 120, [perf]'s) and <%> in odd ones; "cycle:<%>,<%>,..." each in turn, a window each. Empty: the setting.
    const std::vector<int> s_env = [] {
        std::vector<int> out;
        const char* v = std::getenv("NFSC_FOV");
        if (!v || !*v)
            return out;
        const bool alt = std::strncmp(v, "alt:", 4) == 0, cycle = std::strncmp(v, "cycle:", 6) == 0;
        if (alt)
            out.push_back(100);
        for (const char* p = v + (alt ? 4 : cycle ? 6 : 0); *p;)
        {
            out.push_back(std::clamp(std::atoi(p), 50, 200));
            const char* comma = std::strchr(p, ',');
            if (!comma)
                break;
            p = comma + 1;
        }
        std::string text;
        for (int pct : out)
            text += (text.empty() ? "" : ", ") + std::to_string(pct) + " %";
        fprintf(stderr, "[fov] NFSC_FOV: %s%s for this start (the saved one untouched)\n", text.c_str(), out.size() > 1 ? " in turn" : "");
        return out;
    }();
    const uint64_t s_envFrames = [] { const char* v = std::getenv("NFSC_FOV_FRAMES"); return v ? std::max<uint64_t>(1, std::strtoull(v, nullptr, 10)) : uint64_t(120); }();
    const bool s_log = [] { const char* v = std::getenv("NFSC_FOV_LOG"); return v && v[0] == '1'; }();

    int Percent()
    {
        if (s_env.size() == 1)
            return s_env[0];
        if (!s_env.empty())
        {
            const uint64_t frame = gpu::FrameCount();
            const int pct = s_env[size_t(frame / s_envFrames % s_env.size())];
            static int last = 0, lines = 0;
            if (pct != last && lines < 4000)
            {
                last = pct;
                lines++;
                fprintf(stderr, "[fov] window: %d %% from frame %llu\n", pct, (unsigned long long)frame);
            }
            return pct;
        }
        return std::clamp(port::P().fov, 50, 200);
    }

    struct Player
    {
        uint32_t mover = 0, type = 0;
        bool driving = false;
        std::chrono::steady_clock::time_point since{};
    };
    Player s_players[3];  // by the player's view id (1, 2)
    int s_logged = 0;
    uint32_t s_moverChanges = 0;  // NFSC_FOV_LOG: the views are logged again after each change of a player's mover

    // The factor for a player's views now: 1 unless a driving camera leads it.
    float Factor(uint32_t playerView)
    {
        Player& p = s_players[playerView];
        const uint32_t view = View(playerView);
        const uint32_t mover = LeadingMover(view);
        const uint32_t type = mover ? Load32(mover + kMoverType) : 0;
        const auto now = std::chrono::steady_clock::now();
        if (mover != p.mover || type != p.type)
        {
            const bool driving = type == kDrivingCamera;
            if (driving && !p.driving)
                p.since = now;
            if ((s_log || Percent() != 100) && s_logged < 60)
            {
                s_logged++;
                fprintf(stderr, "[fov] view %u (%s): camera mover %08X, type %u: %s%s\n", playerView, ViewName(view).c_str(), mover, type,
                    driving ? "a driving camera" : "not a driving camera, the game's field", s_logged == 60 ? " (no more of these lines)" : "");
            }
            p.mover = mover;
            p.type = type;
            p.driving = driving;
            s_moverChanges++;
        }
        if (!p.driving)
            return 1.0f;
        const int pct = Percent();
        if (pct == 100)
            return 1.0f;
        const float k = float(pct) / 100.0f;
        const float t = std::chrono::duration<float>(now - p.since).count() / kEaseSeconds;
        if (t >= 1.0f)
            return k;
        const float e = t <= 0.0f ? 0.0f : t * t * (3.0f - 2.0f * t);
        return 1.0f + (k - 1.0f) * e;
    }

    void LogView(uint32_t view, uint32_t id, double x, double y, float k)
    {
        static uint32_t logged[32] = {};
        static int lines = 0;
        if (!s_log || lines >= 400 || id >= 32 || logged[id] == s_moverChanges + 1)
            return;
        logged[id] = s_moverChanges + 1;
        lines++;
        const uint32_t camera = Load32(view + kViewCamera);
        const double toDeg = 360.0 / 3.14159265358979323846;
        fprintf(stderr, "[fov] view %u (%s): camera %08X, its FOV %u (%.1f deg), the game's field %.1f x %.1f deg, x %.3f\n", id,
            ViewName(view).c_str(), camera, camera ? Load16(camera + kCameraFov) : 0u, camera ? Load16(camera + kCameraFov) * 360.0 / 65536.0 : 0.0,
            std::atan(1.0 / x) * toDeg, std::atan(1.0 / y) * toDeg, double(k));
    }
}

namespace game::fov
{
    void Apply(uint32_t view, uint32_t id, double& x, double& y)
    {
        uint32_t player;
        switch (id)
        {
        case 1: case 4: case 21: player = 1; break;
        case 2: case 5: player = 2; break;
        default: LogView(view, id, x, y, 1.0f); return;
        }
        const float k = Factor(player);
        LogView(view, id, x, y, k);
        if (k == 1.0f || !(x > 0.0) || !(y > 0.0) || !std::isfinite(x) || !std::isfinite(y))
            return;
        const double tanHalf = 1.0 / y;
        const double half = std::atan(tanHalf);
        const double r = std::tan(std::min(half * double(k), kMaxHalf)) / tanHalf;
        x = double(float(x / r));
        y = double(float(y / r));
        static int lastPct = 0;
        const int pct = int(std::lround(k * 100.0f));
        if (id == 1 && pct == Percent() && pct != lastPct)
        {
            lastPct = pct;
            const double toDeg = 360.0 / 3.14159265358979323846;
            fprintf(stderr, "[fov] the driving camera at %d %% of the game's field: %.1f x %.1f deg (the game's %.1f x %.1f, before the screen's widening)\n",
                pct, std::atan(1.0 / x) * toDeg, std::atan(1.0 / y) * toDeg, std::atan(1.0 / (x * r)) * toDeg, half * toDeg);
        }
    }
}
#else
namespace game::fov
{
    void Apply(uint32_t, uint32_t, double&, double&) {}
}
#endif
