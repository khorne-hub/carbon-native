// SPDX-License-Identifier: GPL-3.0-or-later
// nfsc-android: the player's own pictures for the touch buttons (Touch > Button images; the editor's Picture), as our
// Monster Hunter ports' (MHGU PicturesActivity.java, runtime/touch.cpp's pictures). A picture the player picks with the
// system's picker is decoded by Android (PNG, JPG, WebP, BMP, GIF), made at most kSide pixels a side and kept as our
// own raw file in button_images/ beside nfsc-port.ini, so drawing it never decodes again. What the player adds is their
// own responsibility. Main thread (the UI's).
#pragma once
#include <imgui.h>

#include <string>
#include <vector>

namespace port::pics
{
    constexpr int kSide = 256;
    // The pictures there, by name (sorted).
    std::vector<std::string> List();
    // The system's picker for a picture to copy in. Not over the missing-game screen (its own pick of the game's
    // image would take it).
    void RequestAdd();
    bool Adding();  // a pick asked for and not back yet
    // Each frame where pictures are offered (the menu, the editor): a picked file copied in. Its name, "" none; a toast
    // says how it went.
    std::string PollAdded();
    bool Remove(const std::string& name);
    // A picture as a texture for this frame (loaded once, kept while drawn): false when there's none of that name, or
    // no room for one more texture (the button's own icon then).
    bool Texture(const std::string& name, ImTextureRef& tex, ImVec2& size);
    // Once a frame (port::touch::Draw): the textures not drawn for a while given back.
    void Sweep();
}
