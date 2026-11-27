// SPDX-License-Identifier: GPL-3.0-or-later
// nfsc-mods: the game's own cheats, switched from Settings > Mods and cheats (port/port_mods.cpp), on the game's own
// thread at the end of each frame (sub_82452D78, the main loop's frame: hfr_carbon.h).
//
// NFS: Carbon's cheat table (the 360's codes at the title screen): the manager at 0x82B887E4 (vtable 0x820703B4,
// built by sub_82224A80) keeps 17 entries of 52 bytes at 0x82B96210, in .data: the code's eight buttons, +36 its id,
// +40 its group, +44 its message's text key, +48 on, +50 offered on this console. IsCheatOn(id) (sub_82225170) reads
// +48. Entering a code (sub_82224D98) sets +48, keeps the unlocks in the profile (bits at +560) and has the front end
// apply what the cheat gives (sub_8266AF48: the cash, the vinyls).
//   - Infinite nitrous (10, sub_824C2068), speedbreaker (11, DoGameBreaker sub_8252CB90 / sub_8252C800), crew charge
//     (9, sub_8214C040...), the Mazda dealership (12, sub_823E0258 / sub_823E2EA0): +48 while the switch is on, every
//     frame (a profile's load sets the table again from its bits: sub_82224B20); 0 once when it goes off, only if we
//     had set it.
//   - The vinyls (0 Autozone, 1 Castrol Syntec, 4 Cooper Tire, 13 the logo vinyls, 14 the special logo vinyls, 16
//     Pharrell): as sub_8266AF48 unlocks them, their names' hashes (EA's, h * 33 + c from 0xFFFFFFFF) added to the
//     unlock list at *(0x82C64314) (sub_821E62C0: hash, 1 appended at +16, its count at +20, when not there), every
//     frame while on (+48 too). Not written into the profile's bits: off, they're gone at the next start, unless the
//     game saved them itself.
//   - Castrol cash (2): what sub_8266AF48 does for it, the event 6008 with 10000 to the object at *(0x82B887A8)
//     (its vtable's +32): $10,000 more in the career, at each press of the menu's button.
// Nothing runs without a cheat on or an award asked. Not with the European (PAL) disc (other addresses).
#include <stdafx.h>
#include <kernel/function.h>

#ifdef __ANDROID__
#include <port/port_mods.h>
#include <region/region.h>

#include <cstdio>

extern "C" PPC_FUNC(__imp__sub_82452D78);

namespace
{
    constexpr uint32_t kManager = 0x82B887E4, kTable = 0x82B96210, kCount = 17, kEntry = 52;
    constexpr uint32_t kUnlocks = 0x82C64314;  // the unlock list's pointer (sub_8266AF48)
    constexpr uint32_t kCashSink = 0x82B887A8;  // the object Castrol cash's event goes to (0x82B88788 + 32)

    // The vinyls each unlock cheat unlocks (sub_8266AF48's strings, 0x820B84B0..).
    struct Unlock
    {
        int id;
        const char* names[8];
    };
    const Unlock kUnlockNames[] = {
        { 0, { "AFTERMARKET_AUTOZONE" } },
        { 1, { "AFTERMARKET_CASTROL" } },
        { 4, { "AFTERMARKET_COOPER" } },
        { 13, { "SE_ATOM", "SE_LIGHT", "SE_ROAD", "SE_SHAPE", "SE_TABLE" } },
        { 14, { "SE_CB", "SE_SEAT", "SE_PET", "SE_PET2", "SE_PET3", "SE_PET4", "SE_PET5", "SE_BALL" } },
        { 16, { "PHARRELL" } },
    };

    uint32_t s_written = 0;  // the ids whose +48 we set

    uint32_t Hash(const char* s)
    {
        uint32_t h = 0xFFFFFFFFu;
        for (; *s; s++)
            h = h * 33u + uint8_t(*s);
        return h;
    }

    bool TableHere(uint8_t* base)
    {
        return !region::IsPalEs() && PPC_LOAD_U32(kManager + 28) == kTable && PPC_LOAD_U32(kManager + 32) == kCount &&
            PPC_LOAD_U32(kManager) == 0x820703B4;
    }

    // sub_821E62C0's work (a leaf): `hash` appended to the unlock list, unless it's there.
    void AddUnlock(uint8_t* base, uint32_t hash)
    {
        const uint32_t list = PPC_LOAD_U32(kUnlocks);
        if (!list || list >= 0xF0000000u)
            return;
        const uint32_t entries = PPC_LOAD_U32(list + 16);
        const int32_t count = int32_t(PPC_LOAD_U32(list + 20));
        if (!entries || count < 0 || count > 4096)
            return;
        for (int32_t i = 0; i < count; i++)
            if (PPC_LOAD_U32(entries + uint32_t(i) * 8) == hash)
                return;
        PPC_STORE_U32(entries + uint32_t(count) * 8, hash);
        PPC_STORE_U8(entries + uint32_t(count) * 8 + 4, 1);
        PPC_STORE_U32(list + 20, uint32_t(count + 1));
        fprintf(stderr, "[cheats] unlocked %08X (now %d in the list)\n", hash, count + 1);
    }

    void Frame(PPCContext& ctx, uint8_t* base)
    {
        const uint32_t want = port::mods::CheatsWanted();
        const int awards = port::mods::TakeCashAwards();
        if (!want && !s_written && !awards)
            return;
        const bool here = TableHere(base);
        port::mods::NoteCheatTable(here);
        if (!here)
            return;
        for (uint32_t id = 0; id < kCount; id++)
        {
            const uint32_t on = kTable + id * kEntry + 48;
            const bool wanted = (want >> id) & 1;
            if (wanted)
            {
                if (PPC_LOAD_U8(on) == 0)
                    PPC_STORE_U8(on, 1);
                if (!(s_written >> id & 1))
                {
                    s_written |= 1u << id;
                    fprintf(stderr, "[cheats] the game's cheat %u on\n", id);
                }
                for (const Unlock& u : kUnlockNames)
                    if (u.id == int(id))
                        for (const char* n : u.names)
                            if (n)
                                AddUnlock(base, Hash(n));
            }
            else if (s_written >> id & 1)
            {
                PPC_STORE_U8(on, 0);
                s_written &= ~(1u << id);
                fprintf(stderr, "[cheats] the game's cheat %u off\n", id);
            }
        }
        for (int i = 0; i < awards; i++)
        {
            // Castrol cash's event, as sub_8266AF48 sends it: (6008, 10000, -1, -1, -1) to the sink's vtable +32.
            const uint32_t sink = PPC_LOAD_U32(kCashSink);
            if (!sink)
            {
                fprintf(stderr, "[cheats] Castrol cash: no career to give it to now\n");
                break;
            }
            const uint32_t vtable = PPC_LOAD_U32(sink);
            const uint32_t fn = vtable >= PPC_IMAGE_BASE && vtable < PPC_IMAGE_BASE + PPC_IMAGE_SIZE ? PPC_LOAD_U32(vtable + 32) : 0;
            PPCFunc* call = fn >= PPC_CODE_BASE && fn < PPC_CODE_BASE + PPC_CODE_SIZE ? g_memory.FindFunction(fn) : nullptr;
            if (!call)
            {
                fprintf(stderr, "[cheats] Castrol cash: the event's function %08X isn't the game's\n", fn);
                break;
            }
            const PPCContext saved = ctx;
            ctx.r3.u64 = sink;
            ctx.r4.s64 = 6008;
            ctx.r5.s64 = 10000;
            ctx.r6.s64 = -1;
            ctx.r7.s64 = -1;
            ctx.r8.s64 = -1;
            call(ctx, base);
            ctx = saved;
            fprintf(stderr, "[cheats] Castrol cash: +10000 (event 6008 to %08X, %08X)\n", sink, fn);
        }
    }
}

// The frame, then the cheats (between two frames: nothing of the game's is half done).
PPC_FUNC(sub_82452D78)
{
    __imp__sub_82452D78(ctx, base);
    Frame(ctx, base);
}
#endif
