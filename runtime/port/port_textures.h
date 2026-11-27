// SPDX-License-Identifier: GPL-3.0-or-later
// nfsc-android: texture packs and the game's textures dumped (Settings > Mods and cheats > Texture packs), for the
// renderer (gpu/renderer.cpp), which knows nothing of files or pictures.
//   A texture's name: a 64-bit hash of its base level's blocks as the game keeps them (untiled, its own byte order),
//   with its format and size: the same texture has the same name in every session and on every phone, wherever the
//   game puts it in memory. Written as 16 hex digits.
//   Packs: files/textures/<pack>/**/<name>[_anything].dds|.png (DDS: DXT1/DXT3/DXT5, or 32/24-bit RGB(A) by its masks;
//   PNG: 8 or 16 bits, grey, RGB, palette, with or without alpha, not interlaced), any size: a larger one is sampled
//   in the game's place (HD), its levels made here.
//   Dumping: files/textures/dump/<name>.dds, each texture once, as drawn: DXT kept as it is, 32-bit as RGBA with the
//   masks that show its true colours.
// Only the formats most of the game's pictures use: DXT1, DXT3, DXT5 and 8:8:8:8 (Xenos 18, 19, 20 and 6), 2D, one
// layer, read by the CPU (not a picture the GPU drew).
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace port::textures
{
    // A pack's texture could be drawn or dumping is on: the renderer names each texture it loads (else it doesn't).
    bool Active();
    bool Dumping();
    bool Supported(uint32_t format);
    // The name of a base level whose blocks (bw x bh, rows one after another, the guest's byte order) are `blocks`.
    uint64_t Name(const uint8_t* blocks, size_t bytes, uint32_t format, uint32_t width, uint32_t height);
    // A picture in the channels of the texture's image (R8G8B8A8, R in the low byte): level 0 first.
    struct Picture
    {
        uint32_t width = 0, height = 0;
        std::vector<std::vector<uint32_t>> levels;
        size_t Bytes() const;
    };
    // The pack's picture of `name`, or null (none, or unreadable: the log says why). `swizzle`: the fetch constant's
    // (the image's channel each sampled one comes from): the file's true colours go where the shader reads them.
    // `half`: at half its width and height (the game's own top level left out too: low-end mode).
    std::shared_ptr<const Picture> Find(uint64_t name, uint32_t width, uint32_t height, uint32_t swizzle, bool half);
    // Dumping: written once, on a thread of its own. `endian`: the fetch constant's (Xenos Endian).
    void Dump(uint64_t name, std::vector<uint8_t>&& blocks, uint32_t format, uint32_t endian, uint32_t width, uint32_t height,
        uint32_t swizzle);
    // The renderer: a texture drawn from a pack (counted for the menu).
    void Replaced(uint64_t name);

    // The menu (port_mods.cpp): the switches (read at the start, saved there), the packs found again.
    struct Options
    {
        bool packs = true;   // the packs' textures drawn
        bool dump = false;   // the game's textures dumped as they're drawn
        bool half = false;   // the packs' pictures at half their size (a quarter of the memory)
        bool operator==(const Options&) const = default;
    };
    Options& Opt();
    void Rescan();
    struct Counts
    {
        int packs = 0, files = 0, replaced = 0, dumped = 0;
        std::string names;  // the packs' folders, "a, b"
    };
    Counts Stats();
    std::string Name16(uint64_t name);
}
