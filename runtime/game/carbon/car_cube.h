// SpeedBreaker runtime. GPL-3.0-or-later (see COPYING).
//
// nfsc-cubo: the cars' reflection cube Off (Settings > Graphics > The game's detail, Prefs::gameCarReflections -1),
// game/carbon/graphics_options.cpp.
#pragma once

namespace game::car_cube
{
    // True while the cars' reflections are Off: the renderer leaves out every draw into the cube's faces (their
    // 280-pitch target), so the few frames the game still builds them (when Off starts, or when the game turns the
    // cube on) only clear and resolve them: the cars' paint reads a cube of one plain colour, never somewhere else's.
    bool Blank();
}
