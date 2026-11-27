// SPDX-License-Identifier: GPL-3.0-or-later
// nfsc-android: Settings > Mods and cheats (as the Monster Hunter ports' tab), in the app's files folder
// (Android/data/com.nfsc.native/files) the player can reach over USB:
//   mods/<name>/...       file mods: their files replace the game's when the game reads them (vfs.h's disc
//                         overlay), as laid out on the disc ("GLOBAL/GLOBALB.LZC", "CARS/<car>/TEXTURES.BIN",
//                         "LANGUAGES/ENGLISH_GLOBAL.BIN"...); one in the game's archive (NFS/ZZDATA*.BIN) leaves
//                         the archive's index (NFS/ZDIR.BIN, served without it) and the game opens it as a loose
//                         file, as it does with any file the index lacks. On and off and their order (lower wins
//                         where two change the same file) in mods/load_order.txt, read when the game starts.
//   patches/*.patch.toml  Xenia's patch files for this game (title 454107EC): their switches; what they write
//                         into the game's data from its next frame; writes into its code do nothing here (the
//                         port runs the code translated ahead of time) and say so.
//   textures/<pack>/...   texture packs: <hash>.dds or .png in place of the game's texture of that hash
//                         (port_textures.h); textures/dump/ the game's textures as they're drawn, when asked.
// And the game's own cheats (the Xbox 360's codes at the title screen: infinite nitrous, speedbreaker, crew
// charge, the vinyls, the cash...) switched on from the menu, by the game's own cheat table. Single player only.
#pragma once
#include <cstdint>
#include <filesystem>
#include <string>

namespace port::mods
{
    // The app's files folder (XDG_DATA_HOME's parent): mods/, patches/, textures/ are in it.
    std::filesystem::path FilesDir();
    // port::Init: the mods on for this start (load_order.txt) set over the disc, the patch files read.
    void Init();
    // main.cpp, the game's image just copied into guest memory: the patch files' switches applied.
    void ImageLoaded();
    // Each frame (port::Update, the main thread): the cheats kept on in the game, an import's result taken.
    void Update();

    // The menu's tab (port_menu.cpp): its rows; whether something in it waits for SAVE; SAVE; Discard; the
    // menu opened (what it shows taken again from the folders).
    void TabRows();
    bool Pending();
    void Save();
    void Discard();
    void MenuOpened();

    // The game's frame (game/carbon/cheats.cpp, the game's own thread): the game's cheats saved on (a bit per id of
    // its table), the career cash to add (asked since it last looked; Castrol cash's event), and whether the table is
    // there (the menu says).
    uint32_t CheatsWanted();
    int TakeCashAwards();
    void NoteCheatTable(bool ready);
}
