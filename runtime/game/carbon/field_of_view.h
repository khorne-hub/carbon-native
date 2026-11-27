// SpeedBreaker runtime. GPL-3.0-or-later (see COPYING).
//
// nfsc-android: the driving cameras' field of view (Settings > Graphics > Field of view, port::Prefs::fov),
// game/carbon/field_of_view.cpp.
#pragma once
#include <cstdint>

namespace game::fov
{
    // In a view's setup (sub_822CEA60 at 0x822CED84: game/carbon/ultrawide.cpp UltrawideProjection), before the
    // screen's own widening: x = 1 / tan(half the horizontal field) (f5) and y = 1 / tan(half the vertical) (f11,
    // still positive) of the view at `view`, its id `id`. Both are divided by the same number, so the picture keeps
    // its shape. Only the players' views while a driving camera is theirs; elsewhere (and off Android) untouched.
    void Apply(uint32_t view, uint32_t id, double& x, double& y);
}
