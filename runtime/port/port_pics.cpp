// SPDX-License-Identifier: GPL-3.0-or-later
// nfsc-android: the player's pictures for the touch buttons (port_pics.h).
//
// Each picture takes one of the UI's textures (a Vulkan descriptor of its pool: ui.cpp's DescriptorPoolSize, 16 with
// the font atlas's), so at most kMaxTextures are alive at once, the ones not drawn for a while given back; a picture
// with no room left is drawn as the button's own icon. The file: "NFSCPIC1", the width and the height (32-bit, little
// end), then RGBA rows.
#ifdef __ANDROID__
#include "port_pics.h"
#include "port_jni.h"
#include "port_settings.h"

#include <SDL3/SDL.h>
#include <imgui_internal.h>  // ImGui::RegisterUserTexture
#include <ui/ui.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <fcntl.h>
#include <map>
#include <unistd.h>

namespace port::pics
{
    namespace
    {
        constexpr int kMaxTextures = 10;
        constexpr int kMaxPictures = 60;
        constexpr uint64_t kIdleMs = 8000;  // not drawn this long: its texture given back
        constexpr char kMagic[8] = { 'N', 'F', 'S', 'C', 'P', 'I', 'C', '1' };

        struct Live
        {
            ImTextureData* tex = nullptr;
            uint64_t usedMs = 0;
        };
        std::map<std::string, Live> s_live;
        std::vector<ImTextureData*> s_dying;    // asked to go, until the renderer let them go
        std::map<std::string, uint64_t> s_bad;  // a file that wouldn't load: not tried again before then
        bool s_adding = false;

        std::filesystem::path Dir() { return DataDir() / "button_images"; }
        std::filesystem::path FileOf(const std::string& name) { return Dir() / (name + ".pic"); }

        void Let(ImTextureData* t)
        {
            t->WantDestroyNextFrame = true;  // (the renderer destroys it once no frame in flight uses it)
            s_dying.push_back(t);
        }

        bool Load(const std::string& name, std::vector<uint8_t>& rgba, int& w, int& h)
        {
            std::ifstream in(FileOf(name), std::ios::binary);
            char magic[8];
            uint32_t dims[2];
            if (!in.read(magic, 8) || memcmp(magic, kMagic, 8) || !in.read(reinterpret_cast<char*>(dims), 8))
                return false;
            if (dims[0] == 0 || dims[1] == 0 || dims[0] > uint32_t(kSide) || dims[1] > uint32_t(kSide))
                return false;
            w = int(dims[0]);
            h = int(dims[1]);
            rgba.resize(size_t(w) * size_t(h) * 4);
            return bool(in.read(reinterpret_cast<char*>(rgba.data()), std::streamsize(rgba.size())));
        }

        // The picked file's name as ours: letters, digits, - and _, at most 32; a new one if taken.
        std::string NameFor(std::string from)
        {
            if (const size_t slash = from.find_last_of("/\\"); slash != std::string::npos)
                from = from.substr(slash + 1);
            if (const size_t dot = from.rfind('.'); dot != std::string::npos && dot > 0)
                from = from.substr(0, dot);
            std::string n;
            for (char c : from)
                if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_')
                    n += c;
                else if ((c == ' ' || c == '.') && !n.empty() && n.back() != '_')
                    n += '_';
            if (n.size() > 32)
                n.resize(32);
            if (n.empty())
                n = "imagen";
            std::error_code ec;
            std::string out = n;
            for (int k = 2; std::filesystem::exists(FileOf(out), ec) && k < 1000; k++)
                out = n + "_" + std::to_string(k);
            return out;
        }
    }

    std::vector<std::string> List()
    {
        std::vector<std::string> out;
        std::error_code ec;
        for (const auto& e : std::filesystem::directory_iterator(Dir(), ec))
            if (e.path().extension() == ".pic")
                out.push_back(e.path().stem().string());
        std::sort(out.begin(), out.end());
        return out;
    }

    void RequestAdd()
    {
        if (int(List().size()) >= kMaxPictures)
        {
            ui::Toast(L("Ya hay 60 imágenes: borrá alguna en el editor (Imagen > Borrar)", "There are 60 pictures already: delete one in the editor (Picture > Delete)"));
            return;
        }
        jni::Picked stale;
        jni::TakePicked(jni::Pick::Iso, stale);  // (an old answer isn't this one's)
        if (stale.fd >= 0)
            close(stale.fd);
        s_adding = true;
        jni::PickFile(jni::Pick::Iso);
        fprintf(stderr, "[pics] the system's picker for a picture\n");
    }

    bool Adding() { return s_adding; }

    std::string Import(int fd, const std::string& from);

    std::string PollAdded()
    {
        jni::Picked p;
        if (!s_adding || !jni::TakePicked(jni::Pick::Iso, p))
            return "";
        s_adding = false;
        if (p.fd < 0)
        {
            if (!p.error.empty())
                ui::Toast(p.error);
            return "";  // (cancelled)
        }
        return Import(p.fd, p.name);
    }

    std::string Import(int fd, const std::string& from)
    {
        std::vector<uint8_t> bytes;
        {
            uint8_t buf[1 << 16];
            for (ssize_t n; (n = read(fd, buf, sizeof(buf))) > 0 && bytes.size() < (32u << 20);)
                bytes.insert(bytes.end(), buf, buf + n);
            close(fd);
        }
        jni::Image img;
        if (bytes.size() >= (32u << 20) || !jni::DecodeImage(bytes, kSide, img) || img.width <= 0 || img.height <= 0)
        {
            fprintf(stderr, "[pics] %s (%zu bytes): not a picture Android reads\n", from.c_str(), bytes.size());
            ui::Toast(L("Ese archivo no es una imagen que se pueda usar (PNG, JPG o WebP)", "That file isn't a picture that can be used (PNG, JPG or WebP)"));
            return "";
        }
        const std::string name = NameFor(from);
        std::error_code ec;
        std::filesystem::create_directories(Dir(), ec);
        {
            std::ofstream out(FileOf(name), std::ios::binary | std::ios::trunc);
            const uint32_t dims[2] = { uint32_t(img.width), uint32_t(img.height) };
            out.write(kMagic, 8);
            out.write(reinterpret_cast<const char*>(dims), 8);
            out.write(reinterpret_cast<const char*>(img.rgba.data()), std::streamsize(img.rgba.size()));
            if (!out)
            {
                ui::Toast(L("No se pudo guardar la imagen", "The picture couldn't be saved"));
                return "";
            }
        }
        s_bad.erase(name);
        fprintf(stderr, "[pics] %s added as %s (%dx%d)\n", from.c_str(), name.c_str(), img.width, img.height);
        ui::Toast(L("Imagen agregada", "Picture added"), 2.0);
        return name;
    }

    bool Remove(const std::string& name)
    {
        if (auto it = s_live.find(name); it != s_live.end())
        {
            Let(it->second.tex);
            s_live.erase(it);
        }
        std::error_code ec;
        const bool ok = std::filesystem::remove(FileOf(name), ec);
        fprintf(stderr, "[pics] %s %s\n", name.c_str(), ok ? "deleted" : "not deleted");
        return ok;
    }

    bool Texture(const std::string& name, ImTextureRef& tex, ImVec2& size)
    {
        if (name.empty() || !ImGui::GetCurrentContext())
            return false;
        const uint64_t now = SDL_GetTicks();
        if (auto it = s_live.find(name); it != s_live.end())
        {
            it->second.usedMs = now;
            tex = it->second.tex->GetTexRef();
            size = ImVec2(float(it->second.tex->Width), float(it->second.tex->Height));
            return true;
        }
        if (auto bad = s_bad.find(name); bad != s_bad.end() && now < bad->second)
            return false;
        if (int(s_live.size() + s_dying.size()) >= kMaxTextures)
        {
            // Room: the one drawn longest ago, if not in the last moment (else the icon, not a texture a frame).
            auto oldest = s_live.end();
            for (auto it = s_live.begin(); it != s_live.end(); ++it)
                if (now - it->second.usedMs > 1500 && (oldest == s_live.end() || it->second.usedMs < oldest->second.usedMs))
                    oldest = it;
            if (oldest == s_live.end())
                return false;
            Let(oldest->second.tex);
            s_live.erase(oldest);
            if (int(s_live.size() + s_dying.size()) >= kMaxTextures)
                return false;
        }
        std::vector<uint8_t> rgba;
        int w = 0, h = 0;
        if (!Load(name, rgba, w, h))
        {
            s_bad[name] = now + 5000;
            fprintf(stderr, "[pics] %s can't be read\n", name.c_str());
            return false;
        }
        ImTextureData* t = IM_NEW(ImTextureData)();
        t->Create(ImTextureFormat_RGBA32, w, h);
        memcpy(t->GetPixels(), rgba.data(), rgba.size());
        ImGui::RegisterUserTexture(t);
        s_live[name] = { t, now };
        tex = t->GetTexRef();
        size = ImVec2(float(w), float(h));
        return true;
    }

    void Sweep()
    {
        if (!ImGui::GetCurrentContext())
            return;
        const uint64_t now = SDL_GetTicks();
        // Development: <data>/pic_import.txt holding a file's path copies it in, as a picture picked would be (the
        // system's picker is another app's screen).
        static uint64_t nextCheck = 0;
        if (now >= nextCheck)
        {
            nextCheck = now + 1000;
            const std::filesystem::path trigger = DataDir() / "pic_import.txt";
            std::string path;
            if (std::ifstream t(trigger); t && std::getline(t, path))
            {
                t.close();
                std::error_code ec;
                std::filesystem::remove(trigger, ec);
                while (!path.empty() && (path.back() == '\r' || path.back() == ' '))
                    path.pop_back();
                const int fd = open(path.c_str(), O_RDONLY);
                fprintf(stderr, "[pics] pic_import.txt: %s%s\n", path.c_str(), fd < 0 ? " (can't be opened)" : "");
                if (fd >= 0)
                    Import(fd, path);
            }
        }
        for (auto it = s_live.begin(); it != s_live.end();)
            if (now - it->second.usedMs > kIdleMs)
            {
                Let(it->second.tex);
                it = s_live.erase(it);
            }
            else
                ++it;
        std::erase_if(s_dying, [](ImTextureData* t) {
            if (t->Status != ImTextureStatus_Destroyed)
                return false;
            ImGui::UnregisterUserTexture(t);
            IM_DELETE(t);
            return true;
        });
    }
}
#endif
