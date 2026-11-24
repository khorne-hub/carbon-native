// SpeedBreaker runtime. GPL-3.0-or-later (see COPYING).
//
// nfsc-android: NFSMW_HFR_PROBE=1 (DIAGNOSTIC, off otherwise): where Carbon
// keeps a car's matrix as drawn (hfr_carbon.h kLayout.carMatrix). RenderFlares
// (sub_825AA5E0) asks each car's render connection (r29) for it through its
// vtable's slot 6 (0x825AA690: bctrl, into r1+112) and then calls
// sub_825A3718 with that matrix in r6 and the connection still in r29: here
// the 64 bytes are looked for in the connection and in its CarRenderInfo
// (+64), and the slot's function is logged (its body tells which object the
// matrix comes from).
#include <stdafx.h>
#include <kernel/function.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <array>
#include <set>
#include <unordered_map>

#include "hfr_carbon.h"

extern "C" PPC_FUNC(__imp__sub_825A3718);
#if !SB_CARBON_HFR_HOOKS
extern "C" PPC_FUNC(__imp__sub_82452BA0);
#endif

namespace
{
    const bool s_on = [] { const char* v = std::getenv("NFSMW_HFR_PROBE"); return v && v[0] == '1'; }();
    std::mutex s_mutex;
    std::set<uint32_t> s_seen;
    int s_lines = 0;
    // The cars' matrices (+480) as the render entry found them, to tell whether
    // the render itself writes them (then the blend must happen inside it).
    std::unordered_map<uint32_t, std::array<uint8_t, 64>> s_atEntry;
    int s_compared = 0, s_changedInRender = 0, s_sameInRender = 0, s_changedBetween = 0, s_sameBetween = 0;

    // Carbon's list of car render connections (RenderFlares walks it: +4 the
    // first pointer, +12 the count).
    constexpr uint32_t kCarList = 0x83015BDC;

    void Find(uint8_t* base, const char* what, uint32_t object, uint32_t bytes, uint32_t matrix)
    {
        if (!object || object < 0x40000000u)
            return;
        for (uint32_t off = 0; off + 64 <= bytes; off += 4)
            if (memcmp(base + object + off, base + matrix, 64) == 0)
                fprintf(stderr, "[hfr] probe: the car's matrix as drawn is at %s %08X %+d\n", what, object, int(off));
    }
}

PPC_FUNC(sub_825A3718)
{
    if (s_on)
    {
        std::lock_guard lock(s_mutex);
        const uint32_t conn = ctx.r29.u32, info = ctx.r3.u32, matrix = ctx.r6.u32;
        if (s_lines < 40 && conn && s_seen.insert(conn).second)
        {
            s_lines++;
            const uint32_t vt = PPC_LOAD_U32(conn), slot6 = vt ? PPC_LOAD_U32(vt + 24) : 0;
            const float* m = reinterpret_cast<const float*>(base + matrix);
            uint32_t pos[3];
            for (int i = 0; i < 3; i++)
                pos[i] = PPC_LOAD_U32(matrix + 48 + 4 * i);
            float p[3];
            memcpy(p, pos, sizeof p);
            (void)m;
            fprintf(stderr, "[hfr] probe: render connection %08X (vtable %08X, slot 6 %08X), CarRenderInfo %08X (conn+64 %08X), matrix at %08X, position %.2f %.2f %.2f\n",
                conn, vt, slot6, info, PPC_LOAD_U32(conn + 64), matrix, p[0], p[1], p[2]);
            Find(base, "connection", conn, 0x800, matrix);
            fprintf(stderr, "[hfr] probe: connection +272 points to %08X (+480 is %08X)\n", PPC_LOAD_U32(conn + 272), conn + 480);
            hfr::carbon::ProbeRingWrite(base, conn, conn + 480);
            Find(base, "CarRenderInfo", info, 0x1000, matrix);
            // The connection's pointers (first 0x100 bytes): any object holding it.
            for (uint32_t off = 0; off < 0x100; off += 4)
            {
                const uint32_t q = PPC_LOAD_U32(conn + off);
                if (q >= 0x40000000u && q < 0xA0000000u && q != info)
                    for (uint32_t k = 0; k + 64 <= 0x600; k += 4)
                        if (memcmp(base + q + k, base + matrix, 64) == 0)
                            fprintf(stderr, "[hfr] probe: ... and at connection+%d -> %08X %+d\n", int(off), q, int(k));
            }
        }
    }
    if (s_on)
    {
        std::lock_guard lock(s_mutex);
        const uint32_t conn = ctx.r29.u32;
        if (auto it = s_atEntry.find(conn); it != s_atEntry.end() && true)
        {
            s_compared++;
            (memcmp(it->second.data(), base + conn + 480, 64) == 0 ? s_sameInRender : s_changedInRender)++;
            if (s_compared % 3000 == 0)
                fprintf(stderr, "[hfr] probe: a car's +480 between the render entry and RenderFlares: changed %d, same %d; between two render entries: changed %d, same %d\n", s_changedInRender,
                    s_sameInRender, s_changedBetween, s_sameBetween);
        }
    }
    __imp__sub_825A3718(ctx, base);
}

#if !SB_CARBON_HFR_HOOKS
PPC_FUNC(sub_82452BA0)
{
    if (s_on)
    {
        std::lock_guard lock(s_mutex);
        auto last = std::move(s_atEntry);
        s_atEntry.clear();
        const uint32_t first = PPC_LOAD_U32(kCarList + 4), count = PPC_LOAD_U32(kCarList + 12);
        for (uint32_t i = 0; first && i < count && i < 64; i++)
            if (const uint32_t conn = PPC_LOAD_U32(first + 4 * i))
            {
                memcpy(s_atEntry[conn].data(), base + conn + 480, 64);
                if (auto it = last.find(conn); it != last.end())
                    (memcmp(it->second.data(), base + conn + 480, 64) == 0 ? s_sameBetween : s_changedBetween)++;
            }
    }
    __imp__sub_82452BA0(ctx, base);
}
#endif
