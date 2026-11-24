// SpeedBreaker runtime. GPL-3.0-or-later (see COPYING).
//
// nfsc-android: the game's own graphics options our settings offer (Settings >
// Graphics > The game's, port/port_settings.h game_*), where Carbon's code
// decides them. Only Android has those settings; elsewhere the game runs as is.
//
//   - Motion blur: the pass (sub_825070F0, entered from 0x824ED9AC and
//     0x8251F12C) draws only when sub_82506AA0 says so: that function weighs
//     the player's camera speed (its view's camera state, 480 bytes a player
//     at 0x82C72000 + 8656) against the thresholds at 0x82C65324/+28 and
//     returns a bool in r3 (its blur parameters into r5). Off: it says no,
//     and the pass returns at once (0x8250711C).
#include <stdafx.h>
#include <kernel/function.h>

#ifdef __ANDROID__
#include <port/port_settings.h>
#endif

extern "C" PPC_FUNC(__imp__sub_82506AA0);

PPC_FUNC(sub_82506AA0)
{
#ifdef __ANDROID__
    if (port::P().gameMotionBlur == 0)
    {
        ctx.r3.u64 = 0;
        return;
    }
#endif
    __imp__sub_82506AA0(ctx, base);
}
