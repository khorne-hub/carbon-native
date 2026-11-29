// SpeedBreaker runtime. GPL-3.0-or-later (see COPYING).
//
// nfsc-android: the game's own HUD, part by part where the player puts it
// (the touch editor's "game's HUD" layer, port/port_touch.cpp). Carbon's HUD
// is a front-end (FEng) package: each part (the tachometer, the minimap, the
// race's position and laps, the heat meter...) a top-level object of it, its
// pieces drawn through cFEngRender. game/carbon/hud_layout.cpp moves and
// scales each part where the engine builds its matrix, so the game draws it
// there itself: sharp at any resolution, in front of the 3D as before.
//
// Units: the front end's screen ("FE px"): 640 x 480 for the 4:3 frame the
// front end is authored for, its centre (320, 240); in a widescreen frame the
// game puts the HUD's sides past 0 and 640. The frame's clip space is
// x = (X / 320 - 1) * FrontEndScaleX(), y = (1 - Y / 240) * FrontEndScaleY()
// (game/ultrawide.h).
#pragma once
#include <cstdint>

namespace game::hud
{
    // The parts the editor offers, in its order.
    enum Part : int
    {
        kTach,        // tachometer, speed and gear
        kNitro,       // nitrous and Speedbreaker meters
        kMinimap,     // the minimap
        kPosition,    // the race's position (the canyon duel's gap to the rival)
        kLaps,        // laps and times
        kLeader,      // the racers' list
        kHeat,        // the pursuit's heat and the cops (open world)
        kBusted,      // busted / evade meter
        kMessage,     // the game's centred messages (KEEP MOVING!, the countdown, events)
        kMilestone,   // milestones, bounty, infractions
        kCrew,        // the wingman's meter
        kOther,       // the rest (a mode's own groups of the right column not named)
        kPartCount
    };
    const char* Key(int part);                // "tach", ... (the profile files)
    const char* Name(int part, bool spanish);  // what the editor shows

    // Where a part goes: its offset in FE px from the game's own place, its
    // size (1: the game's), and hidden.
    struct Place
    {
        float dx = 0.0f, dy = 0.0f, k = 1.0f;
        bool hidden = false;
        bool Identity() const { return dx == 0.0f && dy == 0.0f && k == 1.0f && !hidden; }
        bool operator==(const Place&) const = default;
    };
    // Any thread: the game draws its next frames so.
    void SetPlaces(const Place (&places)[kPartCount]);

    // A part as the game drew it last: its box in FE px where the game would
    // put it (before the player's offset and size), and whether it is on the
    // screen now (drawn in the last half second) or since the game started.
    struct PartState
    {
        bool seen = false, now = false;
        float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    };
    void Parts(PartState (&out)[kPartCount]);
    // The HUD package drawn in the last half second (a race, the open world).
    bool Shown();
    // The point a part's size scales about, from its box.
    inline void Anchor(const PartState& p, float& ax, float& ay)
    {
        ax = (p.x0 + p.x1) * 0.5f;
        ay = (p.y0 + p.y1) * 0.5f;
    }

    // gpu/renderer.cpp (Vert+): a front-end primitive within a part the
    // player moved, in the frame's clip space (x0 < x1, y0 < y1): it is the
    // HUD where the player put it, not one the game parked off the frame.
    bool InMovedPart(float x0, float x1, float y0, float y1);

    // video/frame_gen.h (generated in-between pictures: the HUD is never
    // warped): the parts drawn in the HUD's last frame as drawn (after the
    // player's places), in the frame's clip space (x0 < x1, y0 < y1; y up as
    // the front end draws it, either way up), and how long ago that frame
    // was. None when the HUD wasn't drawn in the last half second.
    struct ClipRect
    {
        float x0, x1, y0, y1;
    };
    int DrawnBoxes(ClipRect* out, int max, uint64_t* ageMs = nullptr);

    // The rear-view mirror as the game has it (game/carbon/graphics_options.cpp): on Android it is off in this
    // port, so false (the HUD leaves its frame out too) unless "set mirror 1" (poke.txt, measuring) gives it back.
    bool MirrorFromGame();
}
