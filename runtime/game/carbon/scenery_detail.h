// SpeedBreaker runtime. GPL-3.0-or-later (see COPYING).
//
// nfsc-android: the world's scenery (the static city: buildings, walls, props in the scenery sections) as the
// main view culls it and picks its models, game/carbon/scenery_detail.cpp.
#pragma once

namespace game::scenery
{
    // poke.txt (NFSC_POKE=1, graphics_options.cpp): "set scnlod N" (tenths, 0: the default), "set scnmin N"
    // (pixels, 0: the default). True if the key is one of these.
    bool Poke(const char* key, int value);
}
