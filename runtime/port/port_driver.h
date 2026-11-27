// SPDX-License-Identifier: GPL-3.0-or-later
// nfsc-android: Settings > Graphics > GPU driver, as the MH ports have it (video/gpu_driver.h): the driver for the next
// start (the system's or one installed), the one running now, a driver that did not work, Restart when the choice
// isn't the one running, Import a driver (a .zip, NfscActivity's picker and DriverImport.java) and Remove.
#pragma once

namespace port::menu
{
    // The rows, in our menu's look. True when the player asked to restart the game (the driver chosen opens at a
    // start): the menu asks to save first if something waits, then RestartGame.
    bool DriverRows();
    // The app again (NfscActivity.restartGame): not a start that went wrong.
    void RestartGame();
}
