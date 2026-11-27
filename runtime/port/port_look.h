// SPDX-License-Identifier: GPL-3.0-or-later
// nfsc-android: the picture's look, in the presenter's last pass (the one that
// scales the game's picture to the screen): colour (contrast, saturation,
// gamma, temperature, presets), sharp pixels, and the PS1 mode (the picture on
// a low-resolution grid of square cells, each one colour, cut to 15 bits a
// pixel with an ordered 4x4 dither, optional scanlines: as the MH ports'
// PS1 filter). Off (all neutral), the presenter draws exactly as before.
//
// The presenter (video/presenter.cpp, Android) takes Current() each frame and,
// when it is active, its own variant of the scale shader: the scale shader with
// its main renamed scaleMain and its `uv` input renamed, then Glsl().
//
// Also the test picture (a night street and a sunny canyon road, drawn here,
// nothing of the game's) that the preview and the controls test show when the
// game isn't installed.
#pragma once
#include <cstdint>
#include <vector>

namespace port::look
{
    struct Params
    {
        bool active = false;  // anything below is not neutral
        bool ps1 = false;
        bool sharp = false;   // sharp pixels (Filter)
        // The shader's push constants (look0..look3, 64 bytes), filled by Pack.
        float contrast = 1, saturation = 1, gamma = 1, temperature = 0;
        float hue = 0, tint = 0;  // radians round the wheel; -1 green .. +1 magenta (look3.z, look3.w)
        float ps1Lines = 240, ps1Levels = 31, ps1Dither = 1, ps1Scan = 0.3f;
    };
    Params Current();
    // The 16 floats of look0..look3 for a picture drawn dw x dh from a w x h
    // source, with or without the tone table, on frame `frame`.
    void Pack(const Params& p, float out[16], uint32_t w, uint32_t h, int32_t dw, int32_t dh, bool tone, uint64_t frame);
    // The code after the renamed scale shader (LOOK_SCALE defined: the scale
    // shader's P has its `size`; not defined: RCAS's, colour only).
    const char* Glsl();

    // The preview: the test picture shown behind the menu / the controls
    // test while the game isn't installed. Scene 0 none, 1 night, 2 day.
    void SetPreviewScene(int scene);
    int PreviewScene();
    // Each frame (main thread, the missing-game screen): hands the presenter
    // the picture when the scene changed, or takes it away.
    void UpdatePreview();
    // A test picture, BGRA (0xAARRGGBB), w x h.
    std::vector<uint32_t> TestScene(int scene, uint32_t w, uint32_t h);
}

namespace video
{
    // presenter.cpp (Android): show these pixels as the game's picture (the
    // preview), or stop showing the last ones.
    void SubmitPortPicture(std::vector<uint32_t> bgra, uint32_t width, uint32_t height);
    void ClearPortPicture();
}
