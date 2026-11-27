// SPDX-License-Identifier: GPL-3.0-or-later
// nfsc-android: any controller, button by button (Controller > Map a controller), as our Monster Hunter ports' padmap.
// SDL reads a controller as a pad only if it knows its layout, and for some (old DirectInput ones, cheap Bluetooth ones,
// arcade sticks) it doesn't, or guesses wrong. Here the player presses, one by one, each of the 360 pad's buttons; that
// makes an ordinary SDL mapping, which SDL then applies to every controller of that kind, and from then on it is a
// controller like any other. Kept in gamepad_mappings.txt beside nfsc-port.ini. All on the main thread.
#pragma once
#include <string>
#include <vector>

namespace port::padmap
{
    void Init();    // port::Init: the mappings saved before
    void Poll();    // port::Update, every frame
    // A controller is being mapped (our menu's controller navigation leaves it alone meanwhile).
    bool Active();
    // The menu's page, each frame it shows: the list kept fresh; leaving the page by any way (Back, closing the menu)
    // ends a mapping under way.
    void Watch();
    struct Pad
    {
        std::string name;
        bool custom = false;  // mapped by the player
        bool inUse = false;   // the one the game reads
    };
    std::vector<Pad> List();
    void Begin(int index);
    constexpr int kRest = -1;  // Step(): first, everything moved once and let go; then 0 .. Steps() - 1; then Steps(): done
    int Step();
    int Steps();
    const char* StepTitle(int step);  // in the menu's language
    void Continue();  // rest: done
    void Skip();
    void Back();
    void Save();
    void Cancel();
    // Back to what SDL makes of it: at once if SDL knew it, else from the next start. True: at once.
    bool Forget(int index);
}
