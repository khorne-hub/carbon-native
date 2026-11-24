// SPDX-License-Identifier: GPL-3.0-or-later
// nfsc-android: what the menu and the missing-game screen share.
#pragma once

namespace port::menu
{
    // Settings > System > Verify: the runtime's installer hashes the game's
    // folder against the disc's manifest on a thread; the result is a toast.
    void StartVerify();
    // A verify or an import under way: its line for the screen ("" none).
    const char* WorkLine();
    float WorkFraction();  // 0..1, < 0: none
    // Development (NFSC_UI_START, the missing-game screen): the menu at a tab
    // (0 graphics .. 6 credits), scrolled to `scroll` points, or its preview
    // with a scene (1 night, 2 day).
    void OpenAt(int tab, float scroll, bool preview, int scene);
}

namespace port
{
    // Our menu opened over the missing-game screen (a modal: the runtime's
    // settings window can't open there), port.cpp.
    void MenuInModal(bool on);
    bool MenuInModal();
}
