// SPDX-License-Identifier: GPL-3.0-or-later
// nfsc-android: our settings menu (port.h DrawMenu), in place of the runtime's
// window on Android. Tabs down the left as slanted plates, the rows of the
// picked tab in a list a finger drags, the focused row's help along the bottom,
// Close at the top right. The runtime's own options are set through
// user/settings.h (saved to settings.toml when the menu closes); ours go to
// nfsc-port.ini.
#ifdef __ANDROID__
#include "port.h"
#include "port_driver.h"
#include "port_fps.h"
#include "port_haptics.h"
#include "port_jni.h"
#include "port_look.h"
#include "port_menu.h"
#include "port_padmap.h"
#include "port_pics.h"
#include "port_mods.h"
#include "port_settings.h"
#include "port_theme.h"
#include "port_touch.h"

#include <hid/key_map.h>
#include <report/report.h>
#include <ui/ui.h>
#include <user/key_names.h>
#include <user/settings.h>

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_internal.h>  // IM_PI

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <string>
#include <vector>

// The public repository (its releases are the official downloads; android/.../Notices.java REPO) and the community's Discord.
#define NFSC_REPO "khorne-hub/carbon-native"
#define NFSC_DISCORD "https://discord.gg/sk5xEjEMwF"

namespace port
{
    namespace
    {
        using namespace port::theme;
        using settings::Id;

        // (kMods last in the enum, so menu::OpenAt's numbers stay; shown before SYSTEM, as in the MH ports: kTabOrder.)
        enum TabId { kGraphics, kPerformance, kTouch, kController, kSound, kSystem, kAbout, kMods, kTabs };
        constexpr int kTabOrder[kTabs] = { kGraphics, kPerformance, kTouch, kController, kSound, kMods, kSystem, kAbout };
        int s_tab = kGraphics;
        bool s_licenses = false;
        std::string s_licenseText;
        // A page of the Controller tab in place of its rows (Back or VOLVER goes back to them): the controllers to map,
        // one being mapped step by step, the keyboard's keys.
        enum class Sub { None, PadList, PadMap, Keys };
        Sub s_sub = Sub::None;
        std::string s_padNote;   // what the last mapping did (a note over the list)
        int s_capture = -1;      // the Keys page waits for a key for this control (hid::keymap::Control), -1 none
        int s_captureSlot = 0;   // its first key (0) or its second (1)
        float s_scrollY = 0;
        bool s_resetScroll = false;
        float s_pendingScroll = -1.0f;  // menu::OpenAt's

        // Changes wait for SAVE: the menu applies them at once (to see them: opacity, 3D resolution, brightness),
        // but writes nothing; CLOSE (or Back) with changes asks; Discard puts back what was saved.
        enum class After { Close, ImportPage, Editor, HudEditor, Restart };
        struct Saved
        {
            bool valid = false;
            Prefs prefs;
            std::array<double, settings::kCount> stored{};
        };
        Saved s_saved;
        Prefs s_prevPrefs;
        std::array<double, settings::kCount> s_prevStored{};
        bool s_tabDirty[kTabs] = {};
        bool s_ask = false;
        After s_askThen = After::Close;
        // The question over the menu (s_ask): the unsaved changes; System > The app's Restart and Exit; and, after
        // SAVE, a change that applies at the next start (Restart now / Later), as the MH ports' "Save and restart".
        enum class Ask { Changes, Restart, Exit, RestartNow };
        Ask s_askKind = Ask::Changes;
        bool s_askProceed = false;   // RestartNow came from closing: Later goes on with s_askThen
        std::string s_restartAsked;  // the changes RestartNow last asked about (not again for the same ones)

        // What applies at the next start, as this run started (the menu's first opening: nothing else changes these).
        struct Boot
        {
            bool valid = false;
            int lowEnd = 0, logCapMb = 0, logsKept = 0;
            bool recAudio = false;
            // The runtime's options as stored then: one that waited for a start already (stored and running
            // differing from the first) isn't a change of this run's.
            std::array<double, settings::kCount> stored{};
        };
        Boot s_boot;

        void TakeBoot()
        {
            if (s_boot.valid)
                return;
            s_boot = { true, P().lowEnd, P().logCapMb, P().logsKept, P().recAudio };
            for (size_t i = 0; i < settings::kCount; i++)
                s_boot.stored[i] = settings::GetStoredValue(Id(i));
        }

        // A runtime option changed in this run that takes effect at the next start.
        bool RestartWaits(Id id)
        {
            return s_boot.valid && settings::RestartPending(id) && settings::GetStoredValue(id) != s_boot.stored[size_t(id)];
        }

        const char* Es(const char* en);  // (the runtime's labels in Spanish, below)

        // Redrawn in-between pictures at 90/120 waiting for Smooth Motion, which starts with the game: until the next
        // start they are generated ones (nfsc-ritmo, video/presenter.cpp). Generated ones need no restart.
        bool RedrawnWaits()
        {
            return P().fps > 60 && !FrameGenWanted() && RestartWaits(Id::SmoothMotion);
        }

        // The low-end mode on or off at the next start differing from now (the menu's note says the same).
        bool LowEndWaits()
        {
            const int lv = P().lowEnd;
            const bool next = lv == kLowEndOn || lv == kLowEndToaster || lv == kLowEndBrick ||
                (lv == kLowEndAuto && std::strstr(GpuName(), "Mali") != nullptr);
            return s_boot.valid && next != LowEndActive();
        }

        // The options changed (saved or not) that take effect only at the next start, by their names in the menu.
        std::vector<std::string> RestartChanges()
        {
            std::vector<std::string> out;
            if (!s_boot.valid)
                return out;
            if (LowEndWaits())
                out.push_back(L("Modo gama baja", "Low-end mode"));
            // (Target FPS above 60 or back: Smooth Motion is set up at the start, game/carbon/hfr.cpp)
            if (RedrawnWaits())
                out.push_back(L("Cuadros intermedios recalculados", "Redrawn in-between pictures"));
            for (size_t i = 0; i < settings::kCount; i++)
            {
                const settings::Option& o = settings::Info(Id(i));
                if (!o.hidden && !o.forced && Id(i) != Id::SmoothMotion && RestartWaits(Id(i)))  // (Smooth Motion: RedrawnWaits)
                    out.push_back(Es(o.label));
            }
            if (P().logCapMb != s_boot.logCapMb)
                out.push_back(L("Tope del registro", "Log size cap"));
            if (P().logsKept != s_boot.logsKept)
                out.push_back(L("Registros guardados", "Logs kept"));
            if (P().recAudio != s_boot.recAudio)
                out.push_back(L("Sonido en grabaciones de pantalla", "Sound in screen recordings"));
            return out;
        }

        std::string Joined(const std::vector<std::string>& v)
        {
            std::string s;
            for (const std::string& x : v)
                s += (s.empty() ? "" : ", ") + x;
            return s;
        }

        // A row's mark, right after it (the last item is its row): AL REINICIAR, lit while its change waits for a start.
        void RestartMark(const char* label, bool pending)
        {
            const float s = S();
            const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
            const float w = TextExtent(18, label, std::strstr(label, "##")).x;
            Badge(ImGui::GetWindowDrawList(), ImVec2(a.x + 32 * s + w, a.y + (b.y - a.y - 20 * s) * 0.5f), L("AL REINICIAR", "AT RESTART"),
                pending ? kAmber : Alpha(kTextDim, 0.75f));
        }

        // The app closes and opens again / closes (the log written out first).
        void RestartNow()
        {
            fprintf(stderr, "[port] the app restarts (System > The app)\n");
            report::FlushLog();
            jni::RestartGame();
        }

        void ExitNow()
        {
            fprintf(stderr, "[port] the app closes (System > The app)\n");
            report::FlushLog();
            jni::ExitApp();
        }

        std::array<double, settings::kCount> StoredValues()
        {
            std::array<double, settings::kCount> v{};
            for (size_t i = 0; i < settings::kCount; i++)
                if (!settings::Info(settings::Id(i)).hidden)
                    v[i] = settings::GetStoredValue(settings::Id(i));
            return v;
        }

        void TakeSnapshot()
        {
            s_saved.valid = true;
            s_saved.prefs = P();
            s_saved.stored = StoredValues();
            s_prevPrefs = s_saved.prefs;
            s_prevStored = s_saved.stored;
            for (bool& t : s_tabDirty)
                t = false;
        }

        bool Pending() { return s_saved.valid && (!(P() == s_saved.prefs) || StoredValues() != s_saved.stored || mods::Pending()); }

        // True when what was saved has a change that applies at the next start not asked about yet: the question
        // (Restart now / Later) is up then.
        bool SaveChanges()
        {
            SavePrefs();
            mods::Save();
            if (settings::Dirty() && !settings::Save())
                ui::Toast(settings::LastError());
            TakeSnapshot();
            const std::string restart = Joined(RestartChanges());
            if (!restart.empty() && restart != s_restartAsked)
            {
                s_restartAsked = restart;
                s_ask = true;
                s_askKind = Ask::RestartNow;
                s_askProceed = false;
                fprintf(stderr, "[port] saved; at the next start: %s\n", restart.c_str());
                return true;
            }
            s_restartAsked = restart;
            ui::Toast(L("Cambios guardados", "Changes saved"), 2.0);
            return false;
        }

        void DiscardChanges()
        {
            if (!s_saved.valid)
                return;
            const std::array<double, settings::kCount> now = StoredValues();
            for (size_t i = 0; i < settings::kCount; i++)
                if (!settings::Info(settings::Id(i)).hidden && now[i] != s_saved.stored[i])
                    settings::Set(settings::Id(i), s_saved.stored[i]);
            P() = s_saved.prefs;
            fps::Apply();
            mods::Discard();
            TakeSnapshot();
        }

        void CloseNow()
        {
            s_saved.valid = false;
            s_ask = false;
            if (MenuInModal())
                MenuInModal(false);
            else
                ui::CloseSettings();
        }

        void Proceed(After then)
        {
            switch (then)
            {
            case After::Close: CloseNow(); break;
            case After::ImportPage:
                CloseNow();
                jni::OpenImportPage();
                break;
            case After::Editor:
                CloseNow();
                touch::BeginEdit();
                break;
            case After::HudEditor:
                CloseNow();
                touch::BeginEditHud();
                break;
            case After::Restart:  // (Graphics > GPU driver: the driver chosen opens at a start)
                CloseNow();
                menu::RestartGame();
                break;
            }
        }

        // Close, the import page or the editor: at once without changes, else the question first.
        void Leave(After then)
        {
            if (Pending())
            {
                s_ask = true;
                s_askKind = Ask::Changes;
                s_askThen = then;
            }
            else
                Proceed(then);
        }

        // The question's way out (CANCEL, LATER, KEEP EDITING, Back): RestartNow after a close goes on with it.
        void AskCancel()
        {
            s_ask = false;
            if (s_askKind == Ask::RestartNow && s_askProceed)
                Proceed(s_askThen);
            s_askProceed = false;
        }

        const char* TabName(int t)
        {
            switch (t)
            {
            case kGraphics: return L("GRÁFICOS", "GRAPHICS");
            case kPerformance: return L("RENDIMIENTO", "PERFORMANCE");
            case kTouch: return L("TÁCTIL", "TOUCH");
            case kController: return L("MANDO", "CONTROLLER");
            case kSound: return L("SONIDO", "SOUND");
            case kSystem: return L("SISTEMA", "SYSTEM");
            case kMods: return L("MODS Y TRUCOS", "MODS & CHEATS");
            default: return L("CRÉDITOS", "CREDITS");
            }
        }

        // Each tab's line icon, in a circle of radius r round c.
        void IconGraphics(ImDrawList* d, ImVec2 c, float r, ImU32 col)
        {
            const float s = S();
            const ImVec2 box[4] = { ImVec2(c.x - r, c.y - r * 0.75f), ImVec2(c.x + r, c.y - r * 0.75f), ImVec2(c.x + r, c.y + r * 0.45f),
                ImVec2(c.x - r, c.y + r * 0.45f) };
            NeonPolyline(d, box, 4, true, col, 1.5f * s, 1.0f);
            NeonLine(d, ImVec2(c.x, c.y + r * 0.45f), ImVec2(c.x, c.y + r * 0.85f), col, 1.5f * s);
            NeonLine(d, ImVec2(c.x - r * 0.5f, c.y + r * 0.9f), ImVec2(c.x + r * 0.5f, c.y + r * 0.9f), col, 1.5f * s);
        }
        void IconPerformance(ImDrawList* d, ImVec2 c, float r, ImU32 col)
        {
            const float s = S();
            NeonArc(d, ImVec2(c.x, c.y + r * 0.3f), r, IM_PI * 1.0f, IM_PI * 2.0f, col, 1.5f * s);
            NeonLine(d, ImVec2(c.x, c.y + r * 0.3f), ImVec2(c.x + r * 0.6f, c.y - r * 0.4f), col, 1.8f * s);
            d->AddCircleFilled(ImVec2(c.x, c.y + r * 0.3f), 2.2f * s, col);
        }
        void IconTouch(ImDrawList* d, ImVec2 c, float r, ImU32 col)
        {
            const float s = S();
            d->AddCircleFilled(c, r * 0.28f, col);
            NeonArc(d, c, r * 0.62f, -IM_PI * 0.85f, -IM_PI * 0.15f, col, 1.5f * s);
            NeonArc(d, c, r * 0.98f, -IM_PI * 0.8f, -IM_PI * 0.2f, col, 1.5f * s, 0.6f);
            NeonArc(d, c, r * 0.62f, IM_PI * 0.15f, IM_PI * 0.85f, col, 1.5f * s);
        }
        void IconController(ImDrawList* d, ImVec2 c, float r, ImU32 col)
        {
            const float s = S();
            d->PathRect(ImVec2(c.x - r * 1.1f, c.y - r * 0.55f), ImVec2(c.x + r * 1.1f, c.y + r * 0.6f), r * 0.5f);
            std::vector<ImVec2> p(d->_Path.begin(), d->_Path.end());
            d->PathClear();
            NeonPolyline(d, p.data(), int(p.size()), true, col, 1.5f * s);
            NeonLine(d, ImVec2(c.x - r * 0.72f, c.y), ImVec2(c.x - r * 0.28f, c.y), col, 1.4f * s);
            NeonLine(d, ImVec2(c.x - r * 0.5f, c.y - r * 0.22f), ImVec2(c.x - r * 0.5f, c.y + r * 0.22f), col, 1.4f * s);
            d->AddCircleFilled(ImVec2(c.x + r * 0.42f, c.y - r * 0.12f), 1.8f * s, col);
            d->AddCircleFilled(ImVec2(c.x + r * 0.7f, c.y + r * 0.14f), 1.8f * s, col);
        }
        void IconSound(ImDrawList* d, ImVec2 c, float r, ImU32 col)
        {
            const float s = S();
            const ImVec2 cone[6] = { ImVec2(c.x - r, c.y - r * 0.3f), ImVec2(c.x - r * 0.55f, c.y - r * 0.3f), ImVec2(c.x - r * 0.05f, c.y - r * 0.75f),
                ImVec2(c.x - r * 0.05f, c.y + r * 0.75f), ImVec2(c.x - r * 0.55f, c.y + r * 0.3f), ImVec2(c.x - r, c.y + r * 0.3f) };
            NeonPolyline(d, cone, 6, true, col, 1.5f * s);
            NeonArc(d, ImVec2(c.x - r * 0.05f, c.y), r * 0.5f, -IM_PI * 0.3f, IM_PI * 0.3f, col, 1.5f * s);
            NeonArc(d, ImVec2(c.x - r * 0.05f, c.y), r * 0.95f, -IM_PI * 0.3f, IM_PI * 0.3f, col, 1.5f * s, 0.6f);
        }
        void IconSystem(ImDrawList* d, ImVec2 c, float r, ImU32 col)
        {
            const float s = S();
            ImVec2 p[16];
            for (int k = 0; k < 16; k++)
            {
                const float a = float(k) * IM_PI / 8.0f + IM_PI / 16.0f, rr = (k / 1) % 2 ? r * 0.72f : r;
                p[k] = ImVec2(c.x + std::cos(a) * rr, c.y + std::sin(a) * rr);
            }
            NeonPolyline(d, p, 16, true, col, 1.4f * s);
            NeonCircle(d, c, r * 0.32f, col, 1.4f * s);
        }
        void IconCredits(ImDrawList* d, ImVec2 c, float r, ImU32 col)
        {
            const float s = S();
            NeonCircle(d, c, r * 0.95f, col, 1.4f * s);
            d->AddCircleFilled(ImVec2(c.x, c.y - r * 0.45f), 1.8f * s, col);
            NeonLine(d, ImVec2(c.x, c.y - r * 0.12f), ImVec2(c.x, c.y + r * 0.55f), col, 1.8f * s);
        }
        // A wrench across the circle: its open jaw at the top right, the handle down to the left with its hole.
        void IconMods(ImDrawList* d, ImVec2 c, float r, ImU32 col)
        {
            const float s = S();
            const ImVec2 h(c.x + r * 0.36f, c.y - r * 0.36f);
            const float jaw = -IM_PI * 0.25f, open = 0.62f, hr = r * 0.5f;
            NeonArc(d, h, hr, jaw + open, jaw + 2.0f * IM_PI - open, col, 1.5f * s);
            for (float a : { jaw + open, jaw - open })
            {
                const ImVec2 e(h.x + std::cos(a) * hr, h.y + std::sin(a) * hr);
                NeonLine(d, e, ImVec2(e.x + (h.x - e.x) * 0.45f, e.y + (h.y - e.y) * 0.45f), col, 1.5f * s);
            }
            const float dx = r * 0.1f;  // the handle: two rails to its end
            const ImVec2 a0(h.x - hr * 0.62f, h.y + hr * 0.62f), a1(c.x - r * 0.78f, c.y + r * 0.78f);
            NeonLine(d, ImVec2(a0.x - dx, a0.y - dx), ImVec2(a1.x - dx, a1.y - dx), col, 1.4f * s);
            NeonLine(d, ImVec2(a0.x + dx, a0.y + dx), ImVec2(a1.x + dx, a1.y + dx), col, 1.4f * s);
            NeonLine(d, ImVec2(a1.x - dx, a1.y - dx), ImVec2(a1.x + dx, a1.y + dx), col, 1.4f * s);
            d->AddCircleFilled(ImVec2(c.x - r * 0.6f, c.y + r * 0.6f), 1.6f * s, col);
        }
        theme::TabIcon IconOfTab(int t)
        {
            switch (t)
            {
            case kGraphics: return IconGraphics;
            case kPerformance: return IconPerformance;
            case kTouch: return IconTouch;
            case kController: return IconController;
            case kSound: return IconSound;
            case kSystem: return IconSystem;
            case kMods: return IconMods;
            default: return IconCredits;
            }
        }

        // Spanish for the runtime's option labels and enum entries we show.
        const char* Es(const char* en)
        {
            static const std::map<std::string, const char*> es = {
                { "Internal Resolution", "Resolución interna" }, { "Upscaling", "Escalado" }, { "Scaling", "Escalado" },
                { "Sharpening", "Nitidez" }, { "Anti-Aliasing", "Antialiasing" }, { "Anisotropic Filtering", "Filtrado anisotrópico" },
                { "Anisotropy", "Filtrado anisotrópico" }, { "Mipmaps", "Mipmaps" }, { "Shadow Resolution", "Resolución de sombras" },
                { "Aspect Ratio", "Relación de aspecto" }, { "Brightness", "Brillo" }, { "Display Gamma", "Gamma de la 360" },
                { "Cooler Colors", "Colores más fríos" }, { "Xbox 360 Display Gamma", "Gamma de la Xbox 360" }, { "Bilinear", "Lineal" }, { "Upscaling", "Escalado" }, { "V-Sync", "Sincronía vertical (V-Sync)" }, { "VSync", "Sincronía vertical (V-Sync)" },
                { "Performance Overlay", "Contador de rendimiento" }, { "Async Shaders", "Shaders asíncronos" },
                { "Asynchronous Shaders", "Shaders asíncronos" }, { "Master Volume", "Volumen general" }, { "Volume", "Volumen general" },
                { "Mute", "Silencio" }, { "Mute in Background", "Silenciar en segundo plano" }, { "Stick Deadzone", "Zona muerta del stick" },
                { "Trigger Deadzone", "Zona muerta de gatillos" }, { "Vibration", "Vibración" }, { "Auto", "Auto" }, { "Off", "No" },
                { "On", "Sí" }, { "Bicubic", "Bicúbico" }, { "Linear", "Lineal" }, { "Widescreen", "16:9 con bandas" }, { "Game", "El del juego" },
                { "Full", "Completa" }, { "Fill Screen", "Llenar la pantalla" },
            };
            if (P().lang != Lang::Es)
                return en;
            auto it = es.find(en);
            return it != es.end() ? it->second : en;
        }

        const char* EsHelp(Id id)
        {
            switch (id)
            {
            case Id::InternalResolution: return "A qué resolución dibuja el juego (múltiplos de 720p). Auto la elige según la pantalla y la GPU.";
            case Id::Scaling: return "Cómo se agranda la imagen hasta la pantalla: bicúbico, lineal o FSR 1 (más nítido).";
            case Id::Sharpening: return "Cuánto afila FSR la imagen agrandada.";
            case Id::AntiAliasing: return "Suaviza los bordes dentados.";
            case Id::AspectRatio: return "Llenar la pantalla (más campo de visión, el HUD en 16:9) o 16:9 con bandas.";
            case Id::Anisotropy: return "Nitidez de las texturas del piso a lo lejos. Auto: 4x en la GPU de un teléfono.";
            case Id::Mipmaps: return "Las versiones chicas de las texturas: menos parpadeo a lo lejos.";
            case Id::ShadowResolution: return "Resolución del mapa de sombras del sol (1x = 1600x1600).";
            case Id::Brightness: return "El brillo de la imagen del juego.";
            case Id::DisplayGamma: return "La curva de gamma de la pantalla de la 360, como en la consola.";
            case Id::CoolerColors: return "Balance de color más frío, con menos amarillo.";
            case Id::VSync: return "Espera el refresco de la pantalla: sin cortes en la imagen. Apagado: menos latencia, puede cortar.";
            case Id::PerformanceOverlay: return "Muestra FPS y tiempos de cuadro arriba de la imagen.";
            case Id::AsyncShaders: return "Compila los shaders sin frenar el juego (puede faltar un efecto un instante).";
            case Id::MasterVolume: return "El volumen de todo el juego.";
            case Id::Mute: return "Sin sonido.";
            case Id::MuteInBackground: return "Sin sonido mientras la app no está al frente.";
            case Id::StickDeadzone: return "Cuánto hay que mover el stick antes de que cuente.";
            case Id::TriggerDeadzone: return "Cuánto hay que apretar el gatillo antes de que cuente.";
            case Id::Vibration: return "La vibración del mando.";
            default: return nullptr;
            }
        }

        // English for the runtime's descriptions that speak of other platforms (Steam Deck, iPad, a wheel).
        const char* EnHelp(Id id)
        {
            switch (id)
            {
            case Id::InternalResolution: return "The resolution the game draws at (multiples of 720p). Auto picks it by the screen and the GPU.";
            case Id::Anisotropy: return "Keeps roads and walls sharp at a distance. Auto: 4x on a phone's GPU.";
            case Id::AspectRatio: return "Fill the screen (a wider view, the HUD at 16:9) or 16:9 with bars.";
            case Id::Vibration: return "The controller's rumble.";
            case Id::AntiAliasing: return "Smooths jagged edges.";
            default: return nullptr;
            }
        }

        std::string HelpFor(Id id)
        {
            const settings::Option& o = settings::Info(id);
            const char* own = P().lang == Lang::Es ? EsHelp(id) : EnHelp(id);
            std::string h = own ? own : o.description ? o.description : "";
            if (o.apply == settings::Apply::Restart)
                h += L(" (se aplica al reiniciar)", " (applies at the next start)");
            if (settings::EnvOverride(id))
                h += L(" [fijado por una variable de entorno]", " [set by an environment variable]");
            return h;
        }

        // A runtime option as a row of ours.
        void SbRow(Id id)
        {
            const settings::Option& o = settings::Info(id);
            if (o.forced)
                return;
            static std::map<int, std::string> help;
            help[int(id)] = HelpFor(id);
            const char* label = Es(o.label);
            ImGui::PushID(int(id));
            switch (o.type)
            {
            case settings::Type::Bool:
            {
                bool v = settings::GetBool(id);
                if (Toggle(label, &v, help[int(id)].c_str()))
                    settings::Set(id, v ? 1.0 : 0.0);
                break;
            }
            case settings::Type::Enum:
            {
                std::vector<const char*> items;
                int cur = 0;
                const int value = settings::GetInt(id);
                for (size_t i = 0; i < o.entries.size(); i++)
                {
                    items.push_back(Es(o.entries[i].label));
                    if (o.entries[i].value == value)
                        cur = int(i);
                }
                if (Choice(label, &cur, items.data(), int(items.size()), help[int(id)].c_str()))
                    settings::Set(id, double(o.entries[cur].value));
                break;
            }
            case settings::Type::Int:
            case settings::Type::Float:
            {
                float v = float(settings::GetValue(id));
                const bool percent = o.unit && strcmp(o.unit, "%") == 0;
                // (a fraction shown as a percentage: the dead zones, 0-0.9; an Int in % already is one: the volume, 0-100)
                const bool fraction = percent && o.type == settings::Type::Float;
                const char* fmt = percent ? "%.0f%%" : o.type == settings::Type::Int ? "%.0f" : "%.2f";
                float shown = fraction ? v * 100.0f : v;
                const float mn = float(fraction ? o.min * 100 : o.min), mx = float(fraction ? o.max * 100 : o.max);
                const float st = float(fraction ? o.step * 100 : o.step);
                if (Slider(label, &shown, mn, mx, st > 0 ? st : (mx - mn) / 20.0f, fmt, help[int(id)].c_str()))
                    settings::Set(id, fraction ? shown / 100.0 : shown);
                break;
            }
            default:
                break;
            }
            if (o.apply == settings::Apply::Restart)
                RestartMark(label, RestartWaits(id));
            ImGui::PopID();
        }

        // The look's presets: contrast, saturation, gamma, temperature.
        struct LookPreset { float c, s, g, t; };
        constexpr LookPreset kPresets[] = { { 1.0f, 1.0f, 1.0f, 0.0f }, { 1.10f, 1.30f, 1.0f, 0.0f }, { 1.15f, 0.88f, 0.95f, 0.15f },
            { 1.10f, 1.15f, 1.05f, -0.35f }, { 1.05f, 1.08f, 1.0f, 0.40f }, { 1.12f, 0.0f, 1.0f, 0.0f } };
        bool s_lookPreview = false;  // the picture alone, the preview bar over it
        int s_previewScene = 1;      // 1 night, 2 day (no game: the test picture)

        void PresetNames(const char* const*& names, int& count)
        {
            static const char* es[] = { "Original", "Vivo", "Cine", "Noche neón", "Cálido", "Blanco y negro", "Personalizado" };
            static const char* en[] = { "Original", "Vivid", "Cinema", "Neon night", "Warm", "Black and white", "Custom" };
            names = P().lang == Lang::Es ? es : en;
            count = 7;
        }

        void ApplyPreset(int k)
        {
            P().lookPreset = k;
            if (k >= 0 && k < 6)
            {
                P().contrast = kPresets[k].c;
                P().saturation = kPresets[k].s;
                P().gamma = kPresets[k].g;
                P().temperature = kPresets[k].t;
                P().hue = 0.0f;
                P().tint = 0.0f;
            }
        }

        // ---- Reset (as the MH ports' "Reset this page" / "Reset this section"): a section's options (one block of a
        // tab) or the page's (the whole tab) back as this phone comes (DevicePrefs, the runtime's defaults), in the
        // draft: nothing is written until SAVE. A question first.
        struct ResetAsk
        {
            bool on = false;
            int tab = 0, block = -1;  // block -1: the page
            std::string what;         // the section's name
        } s_reset;

        void ResetIds(std::initializer_list<Id> ids)
        {
            for (Id id : ids)
                if (!settings::Info(id).forced)
                    settings::Reset(id);
        }

        void ResetBlock(int tab, int block)
        {
            const Prefs f = DevicePrefs();
            Prefs& d = P();
            const bool all = block < 0;
            auto in = [&](int b) { return all || block == b; };
            switch (tab)
            {
            case kGraphics:
                if (in(0))
                {
                    ResetIds({ Id::InternalResolution, Id::Scaling, Id::Sharpening, Id::AntiAliasing, Id::AspectRatio });
                    d.sceneScale = f.sceneScale, d.sharpPixels = f.sharpPixels, d.fov = f.fov;
                }
                if (in(1))
                {
                    ResetIds({ Id::VSync });
                    d.fps = f.fps, d.frameGen = f.frameGen;
                }
                if (in(2))
                    ResetIds({ Id::Anisotropy, Id::Mipmaps, Id::ShadowResolution });
                if (in(3))
                {
                    ResetIds({ Id::Brightness, Id::DisplayGamma });
                    d.lookPreset = f.lookPreset, d.contrast = f.contrast, d.saturation = f.saturation, d.gamma = f.gamma;
                    d.temperature = f.temperature, d.hue = f.hue, d.tint = f.tint;
                }
                if (in(4))
                {
                    d.ps1 = f.ps1, d.ps1Lines = f.ps1Lines, d.ps1Bits = f.ps1Bits, d.ps1Dither = f.ps1Dither, d.ps1Scan = f.ps1Scan;
                    d.ps1Wobble = f.ps1Wobble, d.ps1Affine = f.ps1Affine;
                }
                if (in(5))
                {
                    d.gameWorldDetail = f.gameWorldDetail, d.gameCarReflections = f.gameCarReflections;
                    d.gameCarReflectionsConsole = f.gameCarReflectionsConsole, d.gameRoadReflection = f.gameRoadReflection;
                    d.gameMotionBlur = f.gameMotionBlur, d.gameShadows = f.gameShadows, d.gameBloom = f.gameBloom;
                    d.gameParticles = f.gameParticles;
                }
                if (in(6))
                    d.gpuDriver = f.gpuDriver;  // (from the next start, as its row)
                break;
            case kPerformance:
                ResetIds({ Id::PerformanceOverlay, Id::AsyncShaders });
                d.sustained = f.sustained, d.keepOn = f.keepOn, d.lowEnd = f.lowEnd;
                break;
            case kTouch:
                if (in(0))
                {
                    d.touch = f.touch, d.padStyle = f.padStyle, d.dragCamera = f.dragCamera, d.cameraSpeed = f.cameraSpeed;
                    d.cameraInvert = f.cameraInvert, d.steer = f.steer, d.steerSmooth = f.steerSmooth, d.steerSpeed = f.steerSpeed;
                    d.analogPedals = f.analogPedals, d.opacity = f.opacity, d.haptics = f.haptics, d.hideWithPad = f.hideWithPad;
                }
                if (in(1))
                    d.tiltRange = f.tiltRange, d.tiltDeadzone = f.tiltDeadzone, d.tiltCenter = f.tiltCenter;
                if (in(2))
                    d.phoneRumble = f.phoneRumble;
                if (in(3))
                    d.longPressHide = f.longPressHide;
                break;
            case kController:
                ResetIds({ Id::StickDeadzone, Id::TriggerDeadzone, Id::Vibration });
                d.padMap = f.padMap, d.faceButtons = f.faceButtons;
                break;
            case kSound:
                ResetIds({ Id::MasterVolume, Id::Mute, Id::MuteInBackground });
                break;
            case kSystem:
                d.lang = f.lang, d.uiScale = f.uiScale, d.checkUpdates = f.checkUpdates, d.logCapMb = f.logCapMb, d.logsKept = f.logsKept;
                break;
            default:
                break;
            }
            fps::Apply();
            fprintf(stderr, "[port] settings: tab %d %s%d reset (not saved yet)\n", tab, all ? "page" : "section ", all ? 0 : block);
        }

        // At the end of a section (block: its number in the tab, in ResetBlock) or of the page (-1).
        void ResetRow(int block, const char* what = nullptr)
        {
            ImGui::PushID(1000 + block);
            const bool page = block < 0;
            if (ActionRow(page ? L("Restablecer esta página", "Reset this page") : L("Restablecer esta sección", "Reset this section"),
                    L("Restablecer", "Reset"),
                    page ? L("Devuelve las opciones de esta página a como vienen en este teléfono. Nada cambia hasta que guardes.",
                             "Puts this page's options back as they come on this phone. Nothing changes until you save.")
                         : L("Devuelve las opciones de esta sección a como vienen en este teléfono. Nada cambia hasta que guardes.",
                             "Puts this section's options back as they come on this phone. Nothing changes until you save.")))
            {
                s_reset.on = true;
                s_reset.tab = s_tab;
                s_reset.block = block;
                s_reset.what = what ? what : "";
            }
            ImGui::PopID();
        }

        // ---- The three colour presets (port_settings.h ColourPreset): a preset's own page, as the MH ports' (Use, Save
        // the current colour here, Clear: the last two ask with a second tap).
        int s_colourSlot = 0;       // 1..3: its page shown in place of the tab's rows
        float s_colourSlotScroll = 0.0f;  // the tab's place to come back to (points)
        std::string s_colourArm;    // the action a first tap armed
        std::string s_colourSaid;   // what the last action did

        ColourPreset CurrentColour()
        {
            const Prefs& p = P();
            ColourPreset c;
            c.used = true;
            c.hue = p.hue, c.temperature = p.temperature, c.tint = p.tint, c.contrast = p.contrast, c.saturation = p.saturation;
            c.gamma = p.gamma;
            c.brightness = float(settings::GetStoredValue(Id::Brightness));
            return c;
        }

        bool SameColour(const ColourPreset& a, const ColourPreset& b)
        {
            auto eq = [](float x, float y) { return std::fabs(x - y) < 0.0005f; };
            return eq(a.hue, b.hue) && eq(a.temperature, b.temperature) && eq(a.tint, b.tint) && eq(a.brightness, b.brightness) &&
                eq(a.contrast, b.contrast) && eq(a.saturation, b.saturation) && eq(a.gamma, b.gamma);
        }

        // What a preset holds, in words: the controls away from the game's ("Tono +20°, Contraste +10"), or that it's empty.
        std::string ColourWhat(const ColourPreset& c)
        {
            if (!c.used)
                return L("Vacío.", "Empty.");
            struct Part { float v; const char* es; const char* en; const char* unit; };
            const Part parts[] = { { c.hue, "Tono", "Hue", "°" }, { c.temperature * 100.0f, "Temperatura", "Temperature", "" },
                { c.tint * 100.0f, "Tinte", "Tint", "" }, { c.brightness, "Brillo", "Brightness", "" },
                { (c.contrast - 1.0f) * 100.0f, "Contraste", "Contrast", "" }, { (c.saturation - 1.0f) * 100.0f, "Saturación", "Saturation", "" },
                { (c.gamma - 1.0f) * 100.0f, "Gamma", "Gamma", "" } };
            std::string t;
            for (const Part& p : parts)
            {
                const int v = int(std::lround(p.v));
                if (v == 0)
                    continue;
                char one[64];
                snprintf(one, sizeof(one), "%s%s %+d%s", t.empty() ? "" : ", ", L(p.es, p.en), v, p.unit);
                t += one;
            }
            return t.empty() ? std::string(L("Los colores del propio juego.", "The game's own colours.")) : t + ".";
        }

        void ColourPresetLinks()
        {
            for (int n = 1; n <= kColourPresets; n++)
            {
                const ColourPreset c = GetColourPreset(n);
                char label[64];
                snprintf(label, sizeof(label), L("Preajuste %d (%s)", "Preset %d (%s)"), n, c.used ? L("guardado", "saved") : L("vacío", "empty"));
                static std::string help[kColourPresets];
                help[n - 1] = ColourWhat(c) + " " + L("Guarda los controles de color (tono, temperatura, tinte, brillo, contraste, saturación y gamma) "
                                                      "para volver a ellos con Usar. Se guarda al momento, aparte del botón Guardar.",
                                                      "Keeps the colour controls (hue, temperature, tint, brightness, contrast, saturation and gamma) "
                                                      "to come back to them with Use. Saved at once, apart from the Save button.");
                ImGui::PushID(2000 + n);
                if (ActionRow(label, L("Abrir", "Open"), help[n - 1].c_str()))
                {
                    s_colourSlotScroll = ImGui::GetScrollY() / S();
                    s_colourSlot = n;
                    s_colourArm.clear();
                    s_colourSaid.clear();
                    s_resetScroll = true;
                    theme::StopGlide();
                }
                ImGui::PopID();
            }
        }

        // A preset's page.
        void ColourPresetPage()
        {
            const int n = s_colourSlot;
            const ColourPreset kept = GetColourPreset(n), now = CurrentColour();
            const bool same = kept.used && SameColour(kept, now);
            char title[48];
            snprintf(title, sizeof(title), L("PREAJUSTE DE COLOR %d", "COLOUR PRESET %d"), n);
            Section(title);
            Note(ColourWhat(kept).c_str(), kText);
            ImGui::BeginDisabled(!kept.used || same);
            if (ActionRow(L("Usar este color", "Use this colour"), L("Usar", "Use"),
                    L("Pone este preajuste en los controles de la sección Color: la imagen cambia en el momento, y Guardar lo conserva.",
                      "Puts this preset on the Colour section's controls: the picture changes at once, and Save keeps it.")))
            {
                Prefs& d = P();
                d.hue = kept.hue, d.temperature = kept.temperature, d.tint = kept.tint, d.contrast = kept.contrast;
                d.saturation = kept.saturation, d.gamma = kept.gamma;
                d.lookPreset = 6;  // (Custom)
                settings::Set(Id::Brightness, double(kept.brightness));
                s_colourArm.clear();
                s_colourSaid.clear();
                s_colourSlot = 0;  // (back to the tab, at the presets: the controls show the values)
                s_pendingScroll = s_colourSlotScroll;
            }
            ImGui::EndDisabled();
            // (an action that replaces or empties the preset: a first tap arms it, its button says to tap again)
            ImGui::BeginDisabled(same);
            const bool armSave = s_colourArm == "save";
            if (ActionRow(L("Guardar el color actual aquí", "Save the current colour here"),
                    armSave ? L("Tocá otra vez", "Tap again") : L("Guardar", "Save"),
                    L("Guarda en este preajuste los controles de color como están ahora, en el momento: no hace falta el Guardar del menú.",
                      "Keeps the colour controls as they are now in this preset, at once: the menu's Save is not needed for it.")))
            {
                if (kept.used && !armSave)
                    s_colourArm = "save";
                else
                {
                    s_colourArm.clear();
                    s_colourSaid = StoreColourPreset(n, &now) ? L("Guardado.", "Saved.") : L("No se pudo guardar.", "It couldn't be saved.");
                }
            }
            ImGui::EndDisabled();
            ImGui::BeginDisabled(!kept.used);
            const bool armClear = s_colourArm == "clear";
            if (ActionRow(L("Vaciar", "Clear"), armClear ? L("Tocá otra vez", "Tap again") : L("Vaciar", "Clear"),
                    L("Vacía este preajuste. El color con el que jugás queda como está.", "Empties this preset. The colour you play with stays as it is."),
                    true))
            {
                if (!armClear)
                    s_colourArm = "clear";
                else
                {
                    s_colourArm.clear();
                    s_colourSaid = StoreColourPreset(n, nullptr) ? L("Vaciado.", "Emptied.") : L("No se pudo guardar.", "It couldn't be saved.");
                }
            }
            ImGui::EndDisabled();
            if (!s_colourSaid.empty())
                Note(s_colourSaid.c_str(), kText);
            if (ActionRow(L("Volver", "Back"), L("Volver", "Back")))
            {
                s_colourArm.clear();
                s_colourSlot = 0;
                s_pendingScroll = s_colourSlotScroll;
            }
        }

        // A slider over a percentage of a factor (100% = 1).
        bool PercentSlider(const char* label, float* factor, float lo, float hi, const char* help)
        {
            float pct = *factor * 100.0f;
            if (!Slider(label, &pct, lo * 100.0f, hi * 100.0f, 5.0f, "%.0f%%", help))
                return false;
            *factor = pct / 100.0f;
            return true;
        }

        void PreviewRow()
        {
            if (ActionRow(L("Vista previa", "Preview"), L("Ver", "View"),
                    L("La imagen sola, con una barra para cambiar el color y el modo PS1 y ver el efecto. Sin el juego: una escena de muestra (noche o día).",
                      "The picture alone, with a bar to change the colour and the PS1 mode and see them. Without the game: a sample scene (night or day).")))
            {
                s_lookPreview = true;
                ResetFocusHelp();
            }
        }

        // The editor straight on its layer of the game's HUD (the owner asked where the HUD is customized: it was the
        // third layer of Edit controls). In Touch beside Edit controls, and in Graphics with the picture's shape.
        void HudEditorRow()
        {
            if (ActionRow(L("Personalizar el HUD del juego", "Customize the game's HUD"), L("Abrir", "Open"),
                    L("Mover, agrandar u ocultar el minimapa, el tacómetro y las demás partes del HUD, para cada forma de pantalla. "
                      "Se ve en una carrera o en la ciudad.",
                      "Move, resize or hide the minimap, the tachometer and the HUD's other parts, for each screen shape. It shows "
                      "in a race or in the city.")))
                Leave(After::HudEditor);
        }

        void TabGraphics()
        {
            Section(L("IMAGEN", "PICTURE"));
            SbRow(Id::InternalResolution);
            {
                // The 3D resolution while racing (port_settings.h: Prefs::sceneScale; the renderer reads it at each swap).
                static const int values[] = { 0, 100, 75, 66, 50, 33, 25 };
                static const char* es[] = { "Auto", "100 %", "75 %", "66 %", "50 %", "33 %", "25 %" };
                int cur = 0;
                for (int i = 0; i < 7; i++)
                    if (values[i] == P().sceneScale)
                        cur = i;
                if (Choice(L("Resolución 3D en carrera", "3D resolution racing"), &cur, es, 7,
                        L("La escena 3D de las carreras a menos resolución que la interna, agrandada con filtro bilineal; el HUD, los textos y "
                          "los menús quedan nítidos. Menos es más rápido (50 %: un cuarto de los píxeles). Auto: 100 % salvo en gama baja, "
                          "donde usa la que mantiene la carrera jugable en este teléfono.",
                          "The races' 3D scene at a lower resolution than the internal one, enlarged with a bilinear filter; the HUD, text and "
                          "menus stay sharp. Lower is faster (50 %: a quarter of the pixels). Auto: 100 % except in low-end mode, where it "
                          "uses the one that keeps a race playable on this phone.")))
                    P().sceneScale = values[cur];
                const int pct = SceneScalePercent();
                char now[128];
                snprintf(now, sizeof(now), "%s: %d %% (%dx%d)", L("Ahora", "Now"), pct, 1280 * pct / 100, 720 * pct / 100);
                Note(now);
            }
            {
                // The filter: the runtime's upscaling, and our sharp pixels.
                static const char* es[] = { "Bicúbico", "Lineal", "Píxeles nítidos", "FSR 1" };
                static const char* en[] = { "Bicubic", "Linear", "Sharp pixels", "FSR 1" };
                const int mode = settings::GetInt(Id::Scaling);
                int cur = P().sharpPixels ? 2 : mode == int(settings::ScalingMode::Linear) ? 1 : mode == int(settings::ScalingMode::Fsr1) ? 3 : 0;
                if (Choice(L("Filtro de escalado", "Scaling filter"), &cur, P().lang == Lang::Es ? es : en, 4,
                        L("Cómo se agranda la imagen hasta la pantalla. Bicúbico: nítido y suave. Lineal: más blando. Píxeles nítidos: cada píxel un "
                          "cuadrado nítido (lindo con resolución baja). FSR 1: bordes nítidos cuando la pantalla es mucho más grande que la resolución "
                          "interna (un poco más de GPU).",
                          "How the picture is enlarged to the screen. Bicubic: sharp and smooth. Linear: softer. Sharp pixels: each pixel a crisp "
                          "square (nice at a low resolution). FSR 1: sharp edges when the screen is much larger than the internal resolution (a little "
                          "more GPU).")))
                {
                    P().sharpPixels = cur == 2;
                    settings::Set(Id::Scaling, double(cur == 3 ? int(settings::ScalingMode::Fsr1) : cur == 0 ? int(settings::ScalingMode::Bicubic)
                                                                                                           : int(settings::ScalingMode::Linear)));
                }
            }
            SbRow(Id::Sharpening);
            SbRow(Id::AntiAliasing);
            SbRow(Id::AspectRatio);
            {
                // The driving cameras' field of view (Prefs::fov; game/carbon/field_of_view.cpp reads it every frame).
                float fov = float(std::clamp(P().fov, 75, 130));
                if (Slider(L("Campo de visión", "Field of view"), &fov, 75.0f, 130.0f, 5.0f, "%.0f%%",
                        L("Cuánto se ve alrededor del auto con las cámaras de manejo (paragolpes, capó, persecución cerca y lejos). "
                          "100 %: el del juego. Con más se ve más a los costados y se siente más rápido, pero el juego dibuja más "
                          "cosas por cuadro: puede costar un poco de rendimiento. Las películas, el garaje, los menús y el HUD no "
                          "cambian. Se suma a Llenar la pantalla. Se aplica al instante.",
                          "How much you see around the car with the driving cameras (bumper, hood, chase near and far). 100 %: "
                          "the game's. More shows more at the sides and feels faster, but the game draws more a frame: it may cost "
                          "a little performance. Movies, the garage, the menus and the HUD don't change. It adds to Fill "
                          "Screen. Applies at once.")))
                    P().fov = int(std::lround(fov));
            }
            HudEditorRow();
            ResetRow(0);

            Section(L("PRESENTACIÓN", "PRESENTATION"));
            {
                // Above 60 only with Smooth Motion (in-between pictures): without it the game still draws 60.
                // 90 and 120 where the display has them (144 isn't offered: Smooth Motion doesn't pace it evenly).
                const bool high = fps::HighRateReady();
                int values[6], count = 0;
                const char* names[6];
                auto add = [&](int v, const char* es, const char* en) {
                    values[count] = v;
                    names[count++] = P().lang == Lang::Es ? es : en;
                };
                add(-1, "Auto (30 si calienta)", "Auto (30 when hot)");
                add(30, "30", "30");
                add(60, "60", "60");
                if (high && fps::DisplayHas(90))
                    add(90, "90", "90");
                if (high && fps::DisplayHas(120))
                    add(120, "120", "120");
                add(0, "Sin tope", "No cap");
                bool offered = false;
                for (int i = 0; i < count; i++)
                    offered |= values[i] == P().fps;
                if (!offered && P().fps > 60)
                {
                    P().fps = 60;
                    fps::Apply();
                }
                int cur = 2;
                for (int i = 0; i < count; i++)
                    if (values[i] == P().fps)
                        cur = i;
                static std::string help;
                help = std::string(L("Cuántos cuadros por segundo muestra el juego. Auto: se adapta al calor (60, o 30 si el teléfono se "
                                     "calienta). 90/120: el juego sigue en 60 pasos por segundo (misma física y tiempos) y entre cada dos "
                                     "cuadros suyos va uno intermedio (los recalculados, desde el próximo arranque). Nunca baja solo a 60: se "
                                     "hacen todos los intermedios que entran, cuadro a cuadro, sin frenar al juego. Si el teléfono no da para "
                                     "todos (por ejemplo, caliente), se ven menos. Si se calienta, bajá los FPS o los gráficos. Sin tope: sin "
                                     "sincronía vertical. Pantalla: ",
                                     "How many pictures a second the game shows. Auto: adapts to the heat (60, or 30 when the phone gets "
                                     "hot). 90/120: the game still runs 60 steps a second (the same physics and timing) and an in-between "
                                     "picture goes between each two of its own (redrawn ones from the next start). It never drops to 60 by "
                                     "itself: every in-between picture that fits is made, picture by picture, without slowing the game. When "
                                     "the phone can't fit them all (a hot phone, say), you see fewer. If it gets hot, lower the FPS or the "
                                     "graphics. No cap: no V-Sync. Display: ")) +
                    jni::RefreshRates() + " Hz.";
                if (Choice(L("FPS objetivo", "Target FPS"), &cur, names, count, help.c_str()))
                {
                    P().fps = values[cur];
                    fps::Apply();
                }
                // 90/120: how the in-between pictures are made (video/frame_gen.h or Smooth Motion). Live.
                if (P().fps > 60)
                {
                    const char* kinds[2] = { L("Generados (más rápido)", "Generated (faster)"), L("Recalculados (más nítido)", "Redrawn (sharper)") };
                    int k = P().frameGen == 1 || (P().frameGen == 0 && FrameGenAutoWanted()) ? 0 : 1;
                    if (Choice(L("Cuadros intermedios", "In-between pictures"), &k, kinds, 2,
                            L("Cómo se hace el cuadro que va entre cada dos del juego a 90/120. Generados: el juego dibuja solo sus "
                              "cuadros y cada intermedio se arma de los dos que lo rodean, siguiendo el movimiento, sin dibujar la "
                              "escena otra vez: cuesta poco. Se arman todos los que entran en la GPU, cuadro a cuadro, y nunca a costa "
                              "de cuadros del juego (si no entra ninguno, se ven los del juego). "
                              "En objetos finos que pasan muy rápido (postes, palmeras) y en los brillos de la ciudad puede verse un "
                              "defecto breve, y suma 8 ms de retraso. El HUD, los controles táctiles y los menús no se deforman; "
                              "solo se generan con el HUD del juego a la vista (en menús, películas, pausa y la cámara de espera se "
                              "recalculan). Solo a 120 Hz (a 90 se recalculan). Recalculados: el juego vuelve a dibujar la escena "
                              "entera a mitad de camino: más nítido, pero cuesta casi un cuadro más cada uno (también se hacen los que "
                              "entran, sin frenar al juego); empiezan con el juego "
                              "(si el juego arrancó a 60, desde el próximo arranque; hasta entonces, generados).",
                                "How the picture between each two of the game's is made at 90/120. Generated: the game draws only its "
                                "own pictures and each in-between one is built from the two around it, following the motion, without "
                                "drawing the scene again: cheap. As many as fit on the GPU are made, picture by picture, never at the cost of "
                                "the game's own (when none fits, you see the game's). Thin things passing "
                                "very fast (poles, palms) and the city's glows may show a brief flaw, and it adds 8 ms of delay. The "
                                "HUD, the touch controls and the menus are never warped; they are made only with the game's HUD up "
                                "(in menus, movies, the pause and the idle camera they are redrawn). 120 Hz only (at 90 they are "
                                "redrawn). Redrawn: the game draws the whole scene again halfway: sharper, but each costs nearly one "
                                "more frame (these too are made as they fit, without slowing the game); they start with the game (if it "
                                "started at 60, from the next start; generated ones until "
                                "then).")))
                        P().frameGen = k == 0 ? 1 : 2;
                    if (k == 1)  // (redrawn: Smooth Motion, from the next start when the game started without it)
                        RestartMark(L("Cuadros intermedios", "In-between pictures"), RedrawnWaits());
                }
                // Steady frame rate (the MH ports'). Live (at 90/120 redrawn: from the next start).
                if (P().fps == 60 || P().fps > 60)
                    if (Toggle(L("Ritmo parejo", "Steady frame rate"), &P().steady,
                            L("Cuando el teléfono no llega al FPS objetivo, el juego va a una mitad pareja en vez de ir y venir entre "
                              "las dos: 30 parejos en vez de 40 a 55 con objetivo 60. Con 120 y cuadros intermedios generados, el juego "
                              "baja a 30 parejos y se arman tres cuadros entre cada dos: se siguen viendo 120, parejos, pero tres de "
                              "cada cuatro son generados. Con 120 recalculados (desde el próximo arranque): 60 parejos mientras no "
                              "entren dos cuadros por paso. Cada tanto prueba el ritmo entero y lo mantiene si el teléfono llega. Más "
                              "suave a la vista, menos cuadros del juego. Apagado de fábrica.",
                                "When the phone can't hold the target FPS, the game runs at an even half instead of swinging between "
                                "the two: an even 30 rather than 40 to 55 on a 60 target. At 120 with generated in-between pictures, the "
                                "game drops to an even 30 and three pictures are made between each two: still 120 shown, evenly, but "
                                "three in four of them are made. At 120 redrawn (from the next start): an even 60 while two pictures a "
                                "step don't fit. Now and then it tries the full rate again and keeps it when the phone holds it. Smoother "
                                "to the eye, fewer of the game's frames. Off by default.")))
                        fps::Apply();
                // 60 (or Auto at 60): a picture made only where the game's own one doesn't come in time, at most one
                // between two of the game's (video/presenter.cpp FrameGen60Now; the same choice as at 30). Live.
                if (P().fps == 60 || P().fps < 0)
                    Toggle(L("Generación de cuadros", "Frame generation"), &P().frameGen30,
                        L("Para ver 60 parejos cuando el juego no llega a 60 (va entre 30 y 60): donde el cuadro del juego no "
                          "llega a tiempo para el refresco de la pantalla se arma uno siguiendo el movimiento, como mucho uno "
                          "entre cada dos del juego. Nunca reemplaza un cuadro del juego: el juego dibuja los mismos que sin ella. "
                          "Mientras arma cuadros suma un refresco de retraso (16 ms); en lo que pasa muy rápido se ve un breve "
                          "doble contorno en vez de objetos rotos; cada cuadro armado cuesta algo de GPU: se arman los que entran, "
                          "sin frenar al juego. Con Ritmo parejo y el "
                          "juego en 30 parejos (o Auto cuando baja a 30), arma uno entre cada dos: 30 se ven como 60. Solo en "
                          "pantallas de 60 Hz y con el HUD de la carrera a la vista (no en menús, películas ni la pausa). El HUD, "
                          "los controles y los menús nunca se deforman. Apagada de fábrica.",
                            "For an even 60 when the game can't hold 60 (it runs between 30 and 60): where the game's picture "
                            "isn't ready for the screen's refresh, one is made following the motion, at most one between two of "
                            "the game's. It never replaces a picture of the game's: the game draws the same ones as without it. "
                            "While it makes pictures it adds a refresh of delay (16 ms); very fast movement shows a brief double "
                            "outline instead of broken objects; each made picture costs some GPU work: as many are made as fit, "
                            "without slowing the game. With Steady frame rate and "
                            "the game at an even 30 (or Auto when it drops to 30), one is made between each two: 30 looks like 60. "
                            "60 Hz screens only, with the race HUD up (not in menus, movies or the pause). The HUD, the controls "
                            "and the menus are never warped. Off by default."));
                // 30: a picture made between each two of the game's, 60 shown (the MH ports' "Frame generation";
                // video/frame_gen.h). Live.
                if (P().fps == 30)
                    Toggle(L("Generación de cuadros", "Frame generation"), &P().frameGen30,
                        L("Duplica los cuadros que ves cuando el juego va a 30: entre cada dos del juego se arma uno siguiendo el "
                          "movimiento, así 30 se ven como 60. Solo con el juego a 30 en una pantalla de 60 Hz (FPS objetivo 30, o "
                          "Auto cuando baja a 30) y con el HUD de la carrera a la vista (no en los menús, películas ni la pausa). "
                          "Suma un poco de retraso (un refresco de la pantalla), en lo que pasa muy rápido pueden verse defectos "
                          "breves en los bordes, y cuesta trabajo de GPU: se arman los que entran, cuadro a cuadro, sin bajar al "
                          "juego de sus 30. El HUD, los controles y los menús "
                          "nunca se deforman. Apagada de fábrica.",
                            "Doubles the frames you see when the game runs at 30: a picture is made between each two of the game's, "
                            "following the motion, so 30 looks like 60. Only with the game at 30 on a 60 Hz screen (Target FPS 30, or "
                            "Auto when it drops to 30) and with the race HUD up (not in menus, movies or the pause). It adds a little "
                            "delay (one refresh of the screen), very fast movement can show brief flaws at the edges, and it costs GPU "
                            "work: as many are made as fit, picture by picture, without taking the game under its 30. The HUD, the "
                            "controls and the menus are never warped. Off by default."));
            }
            SbRow(Id::VSync);
            ResetRow(1);

            Section(L("TEXTURAS Y SOMBRAS", "TEXTURES AND SHADOWS"));
            SbRow(Id::Anisotropy);
            SbRow(Id::Mipmaps);
            SbRow(Id::ShadowResolution);
            ResetRow(2);

            Section(L("COLOR", "COLOUR"));
            {
                const char* const* names;
                int count;
                PresetNames(names, count);
                int k = std::clamp(P().lookPreset, 0, 6);
                if (Choice(L("Estilo de color", "Colour style"), &k, names, count,
                        L("Ajustes de color listos: Vivo (más saturado), Cine (contraste, algo cálido), Noche neón (frío, vivo), Cálido, Blanco y negro. "
                          "Personalizado: lo que dejes en los controles de abajo.",
                          "Ready colour settings: Vivid (more saturated), Cinema (contrast, a little warm), Neon night (cool, vivid), Warm, Black and "
                          "white. Custom: what you set below.")))
                    ApplyPreset(k);
            }
            SbRow(Id::Brightness);
            bool custom = false;
            custom |= PercentSlider(L("Contraste", "Contrast"), &P().contrast, 0.5f, 1.5f,
                L("Más contraste: negros más hondos y blancos más fuertes.", "More contrast: deeper blacks, stronger whites."));
            custom |= PercentSlider(L("Saturación", "Saturation"), &P().saturation, 0.0f, 2.0f,
                L("0%: blanco y negro. 100%: los colores del juego.", "0%: black and white. 100%: the game's colours."));
            custom |= Slider(L("Gamma", "Gamma"), &P().gamma, 0.6f, 1.6f, 0.05f, "%.2f",
                L("Más de 1: medios tonos más claros (se ve más en lo oscuro). Menos de 1: más oscuros.",
                  "Above 1: lighter mid-tones (more shows in the dark). Below 1: darker."));
            {
                float t = P().temperature * 100.0f;
                if (Slider(L("Temperatura", "Temperature"), &t, -100.0f, 100.0f, 5.0f, "%+.0f",
                        L("Negativa: más fría (azul). Positiva: más cálida (naranja).", "Negative: cooler (blue). Positive: warmer (orange).")))
                {
                    P().temperature = t / 100.0f;
                    custom = true;
                }
                float hue = P().hue;
                if (Slider(L("Tono", "Hue"), &hue, -180.0f, 180.0f, 5.0f, "%+.0f°",
                        L("Gira todos los colores de la imagen del juego por la rueda de colores, en grados. 0: los colores del propio juego.",
                          "Turns every colour of the game's picture round the colour wheel, in degrees. 0: the game's own colours.")))
                {
                    P().hue = hue;
                    custom = true;
                }
                float tint = P().tint * 100.0f;
                if (Slider(L("Tinte", "Tint"), &tint, -100.0f, 100.0f, 5.0f, "%+.0f",
                        L("Magenta (+) o verde (-), para corregir una pantalla que tira hacia uno de los dos.",
                          "Magenta (+) or green (-), to correct a screen that leans to one of them.")))
                {
                    P().tint = tint / 100.0f;
                    custom = true;
                }
            }
            if (custom)
                P().lookPreset = 6;
            SbRow(Id::DisplayGamma);
            PreviewRow();
            ColourPresetLinks();
            ResetRow(3);

            Section(L("MODO PS1", "PS1 MODE"));
            Toggle(L("Modo PS1", "PS1 mode"), &P().ps1,
                L("Como en la PS1: la imagen en una grilla de baja resolución (cada celda un color, bordes nítidos), colores de 15 bits con "
                  "tramado ordenado y líneas de barrido opcionales. Se dibuja en el último pase: casi no cuesta.",
                  "As on the PS1: the picture on a low-resolution grid (each cell one colour, crisp edges), 15-bit colour with an ordered dither "
                  "and optional scanlines. Drawn in the last pass: it costs almost nothing."));
            ImGui::BeginDisabled(!P().ps1);
            {
                static const int lines[] = { 480, 360, 240, 200, 160 };
                static const char* names[] = { "480", "360", "240 (PS1)", "200", "160" };
                int cur = 2;
                for (int i = 0; i < 5; i++)
                    if (lines[i] == P().ps1Lines)
                        cur = i;
                if (Choice(L("Resolución (líneas)", "Resolution (lines)"), &cur, names, 5,
                        L("Cuántas filas de celdas tiene la imagen. La PS1 dibujaba casi siempre 240.", "How many rows of cells the picture has. The PS1 mostly drew 240.")))
                    P().ps1Lines = lines[cur];
                static const char* depth[] = { "15 bits (PS1)", "12 bits", "9 bits" };
                int bits = std::clamp(5 - P().ps1Bits, 0, 2);
                if (Choice(L("Profundidad de color", "Colour depth"), &bits, depth, 3,
                        L("Cuántos tonos por canal: 15 bits son 32 (como la PS1); menos, más bandas.", "Shades a channel: 15 bits is 32 (as the PS1); fewer, more bands.")))
                    P().ps1Bits = 5 - bits;
            }
            {
                float d = P().ps1Dither * 100.0f;
                if (Slider(L("Tramado", "Dither"), &d, 0.0f, 100.0f, 10.0f, "%.0f%%",
                        L("El patrón de puntos 4x4 que disimula las bandas de color (la PS1 lo usaba en todo).",
                          "The 4x4 dot pattern that hides the colour bands (the PS1 used it everywhere).")))
                    P().ps1Dither = d / 100.0f;
                float sl = P().ps1Scan * 100.0f;
                if (Slider(L("Líneas de barrido", "Scanlines"), &sl, 0.0f, 100.0f, 10.0f, "%.0f%%",
                        L("Oscurece suavemente entre filas, como un televisor de tubo.", "Darkens gently between rows, as a tube TV.")))
                    P().ps1Scan = sl / 100.0f;
            }
            {
                static const char* noYes[] = { "No", "Sí" };
                static const char* noYesEn[] = { "No", "Yes" };
                int wob = P().ps1Wobble ? 1 : 0;
                if (Choice(L("Temblor de vértices", "Vertex wobble"), &wob, P().lang == Lang::Es ? noYes : noYesEn, 2,
                        L("Los vértices del mundo y los autos pegados a una grilla de 320x240, como en la PS1: los polígonos tiemblan al moverse. "
                          "El HUD y los menús no.",
                          "The world's and the cars' vertices snapped to a 320x240 grid, as on the PS1: polygons wobble as they move. Not the HUD "
                          "or the menus.")))
                    P().ps1Wobble = wob != 0;
            }
            ImGui::EndDisabled();
            PreviewRow();
            ResetRow(4);

            Section(L("DETALLE DEL JUEGO", "THE GAME'S DETAIL"));
            {
                static const char* onOff[] = { "No", "Sí" };
                static const char* onOffEn[] = { "Off", "On" };
                const bool es = P().lang == Lang::Es;
                P().gameMotionBlur = std::clamp(P().gameMotionBlur, 0, 1);
                static const char* world[] = { "Muy bajo", "Bajo", "Medio", "Original" };
                static const char* worldEn[] = { "Very low", "Low", "Medium", "Original" };
                // (The cars' reflections: Off is -1, the list's first; Prefs::gameCarReflections.)
                static const char* carRefl[] = { "Apagados", "Mínimos", "Bajos", "Medios", "Originales" };
                static const char* carReflEn[] = { "Off", "Minimal", "Low", "Medium", "Original" };
                P().gameWorldDetail = std::clamp(P().gameWorldDetail, 0, 3);
                P().gameCarReflections = std::clamp(P().gameCarReflections, -1, 3);
                Choice(L("Detalle del mundo", "World detail"), &P().gameWorldDetail, es ? world : worldEn, 4,
                    L("Lo chico o lejano de la ciudad (postes, carteles, autos a lo lejos) deja de dibujarse antes: el juego dibuja "
                      "menos objetos por cuadro. Original: como en la consola. Bajo es casi igual a la vista y alivia mucho a "
                      "los teléfonos débiles. Se aplica al instante.",
                      "Small or far things in the city (posts, signs, far cars) stop being drawn sooner: the game draws fewer "
                      "objects a frame. Original: as on the console. Low looks almost the same and helps weak phones a lot. "
                      "Applies at once."));
                int carReflIndex = P().gameCarReflections + 1;
                if (Choice(L("Reflejos de los autos", "Car reflections"), &carReflIndex, es ? carRefl : carReflEn, 5,
                        L("Cuántas caras del cubo de reflejos de los autos dibuja el juego por cuadro: Originales las 6 (o 3, "
                          "como la consola: ver abajo), Medios 2, Bajos 1, Mínimos 1 cada 2 cuadros. Las demás guardan su última "
                          "imagen: los reflejos se actualizan más despacio, casi no se nota. Apagados: el cubo deja de dibujarse y "
                          "queda de un color fijo, para teléfonos muy chicos; la pintura pierde el reflejo que se mueve. Se "
                          "aplica al instante.",
                          "How many faces of the cars' reflection cube the game draws a frame: Original all 6 (or 3, as on the "
                          "console: see below), Medium 2, Low 1, Minimal 1 every 2 frames. The others keep their last picture: "
                          "reflections update more slowly, hardly noticeable. Off: the cube is no longer drawn and stays one "
                          "plain colour, for very small phones; the paint loses its moving reflection. Applies at once.")))
                    P().gameCarReflections = carReflIndex - 1;
                {
                    int console = P().gameCarReflectionsConsole ? 1 : 0;
                    ImGui::BeginDisabled(P().gameCarReflections != 3);
                    if (Choice(L("Reflejos como la consola", "Reflections as on the console"), &console, es ? onOff : onOffEn, 2,
                            L("Con Reflejos Originales: el juego dibuja 3 de las 6 caras del cubo en cada cuadro, así cada cara se "
                              "renueva 30 veces por segundo, como en la Xbox 360 (allá el juego va a 30). La misma imagen; la GPU "
                              "trabaja menos (en el Galaxy a 120 FPS: ~6 FPS más). Actúa mientras el juego dibuje más de ~30 cuadros "
                              "por segundo. No: las 6 caras en cada "
                              "cuadro. Se aplica al instante.",
                              "With Original reflections: the game draws 3 of the cube's 6 faces each frame, so each face is renewed "
                              "30 times a second, as on the Xbox 360 (the game runs at 30 there). The same picture; the GPU works "
                              "less (on the Galaxy at 120 FPS: ~6 FPS more). It acts while the game draws more than ~30 frames a "
                              "second. Off: all 6 faces every frame. "
                              "Applies at once.")))
                        P().gameCarReflectionsConsole = console != 0;
                    ImGui::EndDisabled();
                }
                int road = P().gameRoadReflection ? 1 : 0;
                if (Choice(L("Reflejo del piso", "Road reflection"), &road, es ? onOff : onOffEn, 2,
                        L("El reflejo de la ciudad y las luces en el asfalto mojado. Se aplica al instante.",
                          "The city's and the lights' reflection on the wet asphalt. Applies at once.")))
                    P().gameRoadReflection = road != 0;
                // (No rear-view mirror setting: it's always off in this port; the look-back button shows what's behind.)
                Choice(L("Desenfoque de movimiento", "Motion blur"), &P().gameMotionBlur, es ? onOff : onOffEn, 2,
                    L("El desenfoque del propio juego a alta velocidad. Se aplica al instante.",
                      "The game's own blur at speed. Applies at once."));
                // Shadows, bloom and particles (game/carbon/graphics_options.cpp), at once.
                auto onOffRow = [&](const char* label, bool* v, const char* help) {
                    int k = *v ? 1 : 0;
                    if (Choice(label, &k, es ? onOff : onOffEn, 2, help))
                        *v = k != 0;
                };
                onOffRow(L("Sombras", "Shadows"), &P().gameShadows,
                    L("La sombra debajo de cada auto y las de los objetos de la ciudad. Apagadas: el juego no las dibuja, un poco más "
                      "rápido, pero los autos se ven como flotando. Se aplica al instante.",
                      "The shadow under each car and those of the city's objects. Off: the game doesn't draw them, a little faster, "
                      "but the cars look as if floating. Applies at once."));
                onOffRow(L("Resplandor (bloom)", "Bloom"), &P().gameBloom,
                    L("El brillo que se derrama alrededor de las luces y el cielo. Apagado: la imagen más limpia y la GPU se ahorra sus "
                      "pasadas (más en los teléfonos débiles). Se aplica al instante.",
                      "The glow that spills round lights and the sky. Off: a cleaner picture, and the GPU saves its passes (more so on "
                      "weak phones). Applies at once."));
                onOffRow(L("Partículas", "Particles"), &P().gameParticles,
                    L("Los efectos de partículas del juego: humo de las ruedas, chispas, polvo, agua. Apagadas: más rápido donde hay "
                      "muchas, en un teléfono débil. Se aplica al instante.",
                      "The game's particle effects: tyre smoke, sparks, dust, water. Off: faster where there are many of them, on a "
                      "weak phone. Applies at once."));
            }
            ResetRow(5);

            // The GPU driver, last (as the MH ports' Graphics > Advanced): port_driver.cpp.
            if (menu::DriverRows())
                Leave(After::Restart);
            ResetRow(6);
            ResetRow(-1);
        }

        // The preview: the picture alone, a bar along the bottom.
        void DrawPreviewBar()
        {
            const ImGuiIO& io = ImGui::GetIO();
            const float s = S();
            const bool test = MenuInModal();  // no game: the test picture
            look::SetPreviewScene(test ? s_previewScene : 0);
            const ImGuiViewport* vp = ImGui::GetMainViewport();
            const float h = 76 * s;
            const ImVec2 a(vp->WorkPos.x + 16 * s, vp->WorkPos.y + vp->WorkSize.y - h - 10 * s), b(vp->WorkPos.x + vp->WorkSize.x - 16 * s, a.y + h);
            ImGui::SetNextWindowPos(ImVec2(0, 0));
            ImGui::SetNextWindowSize(io.DisplaySize);
            ImGui::PushStyleColor(ImGuiCol_WindowBg, IM_COL32(0, 0, 0, 0));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
            ImGui::Begin("##port_preview", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                ImGuiWindowFlags_NoBringToFrontOnFocus);
            ImDrawList* d = ImGui::GetWindowDrawList();
            Plate(d, a, b, 12 * s, true, 0.9f);
            Hud(d, ImVec2(a.x + 20 * s, a.y + 12 * s), 16, kText, L("VISTA PREVIA", "PREVIEW"), 0.6f, 0.1f);
            Hud(d, ImVec2(a.x + 20 * s, a.y + 34 * s), 12, kTextDim, test ? L("ESCENA DE MUESTRA · SIN EL JUEGO", "SAMPLE SCENE · NO GAME") : L("EL JUEGO, EN PAUSA", "THE GAME, PAUSED"),
                0.0f, 0.12f);
            const char* const* names;
            int count;
            PresetNames(names, count);
            char scene[64], color[64], ps1[64], filter[64];
            snprintf(scene, sizeof(scene), "%s · %s##sc", L("ESCENA", "SCENE"), s_previewScene == 2 ? L("DÍA", "DAY") : L("NOCHE", "NIGHT"));
            snprintf(color, sizeof(color), "%s##co", names[std::clamp(P().lookPreset, 0, 6)]);
            snprintf(ps1, sizeof(ps1), "PS1 · %s##ps", P().ps1 ? L("SÍ", "ON") : L("NO", "OFF"));
            snprintf(filter, sizeof(filter), "%s##fi", P().sharpPixels ? L("PÍXELES NÍTIDOS", "SHARP PIXELS") : L("FILTRO SUAVE", "SMOOTH FILTER"));
            const float bw = std::min(168 * s, (b.x - a.x - 220 * s) / 5.0f - 8 * s), bh = 44 * s, y = a.y + (h - bh) * 0.5f;
            float x = b.x - 5 * (bw + 8 * s) - 6 * s;
            ImGui::SetCursorScreenPos(ImVec2(x, y));
            if (test && Button(scene, ImVec2(bw, bh), false, true, 14))
                s_previewScene = s_previewScene == 1 ? 2 : 1;
            x += bw + 8 * s;
            ImGui::SetCursorScreenPos(ImVec2(x, y));
            if (Button(color, ImVec2(bw, bh), false, true, 14))
                ApplyPreset((std::clamp(P().lookPreset, 0, 5) + 1) % 6);
            x += bw + 8 * s;
            ImGui::SetCursorScreenPos(ImVec2(x, y));
            if (Button(ps1, ImVec2(bw, bh), false, true, 14))
                P().ps1 = !P().ps1;
            x += bw + 8 * s;
            ImGui::SetCursorScreenPos(ImVec2(x, y));
            if (Button(filter, ImVec2(bw, bh), false, true, 14))
                P().sharpPixels = !P().sharpPixels;
            x += bw + 8 * s;
            ImGui::SetCursorScreenPos(ImVec2(x, y));
            if (Button(L("VOLVER##pvb", "BACK##pvb"), ImVec2(bw, bh), true, true, 14) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight) ||
                ImGui::IsKeyPressed(ImGuiKey_Escape))
            {
                s_lookPreview = false;
                look::SetPreviewScene(0);
            }
            ImGui::End();
            ImGui::PopStyleVar();
            ImGui::PopStyleColor();
        }

        // The low-end mode's levels, as the MH ports' low_end: Toaster and Brick set their choices in the draft at once (each
        // still changeable afterwards; SAVE keeps them); back from them, what they lowered comes back where it still has
        // the value they set: to the low-end mode's own choices (On, or Auto on a Mali) or to the game's (Off, Auto
        // elsewhere). The low-end mode itself (internal resolution 1x, no anti-aliasing by default, bilinear scaling)
        // starts with the next start, as before.
        constexpr int kToasterFps = 30, kToasterScale = 25;
        void LowEndLevel(int level)
        {
            Prefs& d = P();
            const int was = d.lowEnd;
            d.lowEnd = level;
            const bool toaster = level == kLowEndToaster || level == kLowEndBrick;
            const bool wasToaster = was == kLowEndToaster || was == kLowEndBrick;
            if (toaster)
            {
                // Toaster: the battery and the heat first. 30 FPS, the lowest 3D resolution, no effects, no reflections,
                // the least of the world's small far things, no anti-aliasing.
                d.fps = kToasterFps;
                d.sceneScale = kToasterScale;
                d.gameMotionBlur = 0;
                d.gameShadows = d.gameBloom = d.gameParticles = false;
                d.gameRoadReflection = false;
                d.gameCarReflections = -1;  // (Off: nfsc-cubo's)
                d.gameWorldDetail = std::min(d.gameWorldDetail, 1);
                settings::Set(Id::AntiAliasing, 0.0);
                // Brick: its textures follow the level (BrickTextures), with the picture's pixels sharp.
                if (level == kLowEndBrick)
                    d.sharpPixels = true;
                else if (was == kLowEndBrick)
                    d.sharpPixels = false;
            }
            else if (wasToaster)
            {
                const bool mali = std::strstr(GpuName(), "Mali") != nullptr;
                const bool low = level == kLowEndOn || (level == kLowEndAuto && mali);
                if (d.fps == kToasterFps)
                    d.fps = Prefs{}.fps;
                if (d.sceneScale == kToasterScale)
                    d.sceneScale = 0;
                d.gameShadows = d.gameBloom = d.gameParticles = true;
                if (was == kLowEndBrick)
                    d.sharpPixels = false;
                if (!d.gameRoadReflection)
                    d.gameRoadReflection = !(low && SmallMali());
                if (d.gameCarReflections < 0)
                    d.gameCarReflections = low ? (SmallMali() ? 0 : 2) : 3;
                if (d.gameWorldDetail <= 1)
                    d.gameWorldDetail = low ? 1 : 3;
                if (!low && d.gameMotionBlur == 0)
                    d.gameMotionBlur = 1;
                if (settings::GetInt(Id::AntiAliasing) == 0)
                    settings::Reset(Id::AntiAliasing);
            }
            fps::Apply();
        }

        const char* LowEndHelp(int level)
        {
            switch (level)
            {
            case kLowEndOn:
                return L("Sí: los cuadros antes que el aspecto, para un teléfono débil. Resolución interna 1x, sin antialiasing, "
                         "escalado lineal y menos detalle y reflejos del juego, y la resolución 3D que mantiene la carrera jugable "
                         "en este teléfono. Se aplica al reiniciar; después podés cambiar cada opción.",
                         "On: frames before looks, for a weak phone. Internal resolution 1x, no anti-aliasing, linear scaling, less of "
                         "the game's detail and reflections, and the 3D resolution that keeps a race playable on this phone. Applies at "
                         "the next start; you can still change each option afterwards.");
            case kLowEndOff:
                return L("No: el juego como lo dejan las opciones, con la resolución y los cuadros que elegiste. Sí cambia aspecto por "
                         "cuadros en un teléfono débil; Tostadora, por batería y un teléfono fresco.",
                         "Off: the game as the options make it, at the resolution and frame rate you chose. On trades looks for frames "
                         "on a weak phone; Toaster trades them for battery and a cool phone.");
            case kLowEndToaster:
                return L("Tostadora: la batería y el calor del teléfono antes que todo. 30 FPS parejos (la mitad del trabajo que a 60), "
                         "la resolución 3D al mínimo (25 %), sin efectos (sombras, resplandor, partículas, desenfoque), sin reflejos (autos "
                         "y piso), el detalle lejano al mínimo y sin antialiasing. La imagen más simple, para carreras largas con una sola carga. "
                         "Las opciones cambian al elegirla; lo de gama baja (resolución interna 1x) al reiniciar. Después podés cambiar "
                         "cada una.",
                         "Toaster: the battery and the phone's heat before everything. A steady 30 FPS (half the work of 60), the lowest "
                         "3D resolution (25 %), no effects (shadows, bloom, particles, motion blur), no reflections (cars and road), the "
                         "least far detail, and no anti-aliasing. The plainest picture, for long sessions on one charge. The options change when you "
                         "pick it; the low-end part (internal resolution 1x) at the next start. You can still change each of them "
                         "afterwards.");
            case kLowEndBrick:
                return L("Ladrillo: debajo de Tostadora, para los teléfonos más débiles. Todo lo de Tostadora y además las texturas del "
                         "mundo a la dieciseisava parte de su tamaño, dibujadas como bloques grandes y nítidos, con los píxeles de la "
                         "imagen nítidos: menos para leer en cada cuadro. Se ve pixelado, un poco como la PS1, pero no se agrega nada por "
                         "el aspecto (eso es el modo PS1). Después podés cambiar cada ajuste de Tostadora.",
                         "Brick: below Toaster, for the weakest phones. Everything Toaster does, and the world's textures at a sixteenth "
                         "of their size, drawn as big sharp blocks, with the picture's pixels sharp: less to read each frame. It looks "
                         "blocky, a little like the PS1, but nothing is added for the look (that is the PS1 mode). You can still change "
                         "each of Toaster's settings afterwards.");
            default:
                return L("Auto: el modo gama baja se prende solo donde hace falta (los teléfonos con GPU Mali). Sí cambia aspecto por "
                         "cuadros; Tostadora, por batería y un teléfono fresco; Ladrillo, para los más débiles. Se aplica al reiniciar.",
                         "Auto: the low-end mode turns itself on where it is needed (phones with a Mali GPU). On trades looks for "
                         "frames; Toaster trades them for battery and a cool phone; Brick, for the weakest. Applies at the next start.");
            }
        }

        void TabPerformance()
        {
            Section(L("CONTADOR", "COUNTER"));
            SbRow(Id::PerformanceOverlay);
            Note(L("FPS objetivo y V-Sync están en Gráficos > Presentación.", "Target FPS and V-Sync are in Graphics > Presentation."));
            Section(L("TELÉFONO", "PHONE"));
            if (Toggle(L("Rendimiento sostenido", "Sustained performance"), &P().sustained,
                    L("Frecuencias estables que el teléfono puede mantener sin calentarse (algo menos de pico).",
                      "Steady clocks the phone can hold without overheating (a little less peak).")))
                fps::Apply();
            if (Toggle(L("Pantalla siempre encendida", "Keep the screen on"), &P().keepOn,
                    L("La pantalla no se apaga mientras la app está al frente.", "The screen doesn't turn off while the app is in front.")))
                fps::Apply();
            Section(L("GAMA BAJA", "LOW END"));
            {
                static const char* modes[] = { "Auto", "Sí", "No", "Tostadora", "Ladrillo" };
                static const char* modesEn[] = { "Auto", "On", "Off", "Toaster", "Brick" };
                int level = std::clamp(P().lowEnd, 0, 4);
                if (level != P().lowEnd)
                    P().lowEnd = level;
                if (Choice(L("Modo gama baja", "Low-end mode"), &level, P().lang == Lang::Es ? modes : modesEn, 5, LowEndHelp(P().lowEnd)))
                    LowEndLevel(level);
                RestartMark(L("Modo gama baja", "Low-end mode"), LowEndWaits());
                char now[160];
                const int lv = P().lowEnd;
                const bool next = lv == kLowEndOn || lv == kLowEndToaster || lv == kLowEndBrick ||
                    (lv == kLowEndAuto && std::strstr(GpuName(), "Mali") != nullptr);
                if (next != LowEndActive())
                    snprintf(now, sizeof(now), "%s: %s · %s: %s", L("Ahora", "Now"), LowEndActive() ? L("activo", "on") : L("apagado", "off"),
                        L("al reiniciar", "at the next start"), next ? L("activo", "on") : L("apagado", "off"));
                else
                    snprintf(now, sizeof(now), "%s: %s", L("Ahora", "Now"), LowEndActive() ? L("activo", "on") : L("apagado", "off"));
                Note(now);
            }
            Section(L("MOTOR", "ENGINE"));
            SbRow(Id::AsyncShaders);
            ResetRow(-1);
        }

        void TabTouch()
        {
            Section(L("CONTROLES EN PANTALLA", "ON-SCREEN CONTROLS"));
            Toggle(L("Controles táctiles", "Touch controls"), &P().touch,
                L("Dirección, pedales y botones sobre el juego. Apagados queda solo la tuerca, que abre este menú (mantenela apretada: el editor).",
                  "Steering, pedals and buttons over the game. Off, only the gear stays, which opens this menu (hold it: the editor)."));
            Toggle(L("Controles estilo mando", "Controller-style controls"), &P().padStyle,
                L("En los menús, cruceta y A/B/X/Y en pantalla. Apagado: tocá para elegir, deslizá para moverte, dos dedos para cambiar de pestaña.",
                  "In the menus, a D-pad and A/B/X/Y on screen. Off: tap to choose, slide to move, two fingers to change tabs."));
            Toggle(L("Cámara con el dedo", "Camera with a finger"), &P().dragCamera,
                L("En carrera, arrastrá en la parte libre de la pantalla para mirar alrededor; soltá y vuelve.",
                  "Racing, drag on the free part of the screen to look around; let go and it comes back."));
            if (P().dragCamera)
            {
                Slider(L("Sensibilidad de la cámara", "Camera sensitivity"), &P().cameraSpeed, 0.4f, 2.5f, 0.1f, "%.1f", nullptr);
                Toggle(L("Invertir la cámara", "Invert the camera"), &P().cameraInvert,
                    L("Apagado: la cámara gira hacia el lado contrario al dedo. Prendido: hacia el mismo lado que el dedo.",
                      "Off: the camera turns against the finger's way. On: the same way as the finger."));
            }
            static const char* steerEs[] = { "Volante", "Flechas", "Deslizador", "Inclinación" };
            static const char* steerEn[] = { "Wheel", "Arrows", "Slider", "Tilt" };
            int steer = int(P().steer);
            if (Choice(L("Dirección", "Steering"), &steer, P().lang == Lang::Es ? steerEs : steerEn, 4,
                    L("Volante: girá con el pulgar. Flechas: izquierda y derecha. Deslizador: arrastrá. Inclinación: girá el teléfono.",
                      "Wheel: turn it with a thumb. Arrows: left and right. Slider: drag. Tilt: turn the phone.")))
                P().steer = Steer(steer);
            Slider(L("Suavizado de dirección", "Steering smoothing"), &P().steerSmooth, 0.0f, 1.0f, 0.05f, "%.2f",
                L("Cuánto se suaviza el giro (0: directo).", "How much the steering is smoothed (0: raw)."));
            if (P().steer == Steer::Buttons)
                Slider(L("Velocidad de las flechas", "Arrow speed"), &P().steerSpeed, 1.0f, 10.0f, 0.5f, "%.1f",
                    L("Tope de giro en 1/n segundos.", "Full lock in 1/n seconds."));
            Toggle(L("Acelerador como palanca", "Gas as a lever"), &P().analogPedals,
                L("Apagado (de fábrica): acelerador y freno son botones. Encendido: el acelerador queda donde lo dejás; para "
                  "soltarlo deslizá hasta abajo o tocalo dos veces (frenar también). El freno sigue siendo botón.",
                  "Off (the default): the gas and the brake are buttons. On: the gas stays where you leave it; to let it go "
                  "slide to the bottom or tap it twice (braking too). The brake stays a button."));
            Slider(L("Opacidad", "Opacity"), &P().opacity, 0.1f, 1.0f, 0.05f, "%.2f", nullptr);
            Toggle(L("Vibrar al tocar", "Vibrate on touch"), &P().haptics, nullptr);
            Toggle(L("Ocultar con mando", "Hide with a controller"), &P().hideWithPad,
                L("Se esconden mientras usás un mando (queda la tuerca, más tenue); vuelven al tocar la pantalla.",
                  "Hidden while a controller is used (the gear stays, fainter); back on a touch."));
            if (ActionRow(L("Editar controles", "Edit controls"), L("Abrir editor", "Open editor"),
                    L("Mover, agrandar, cambiar la opacidad, ocultar, perfiles, exportar e importar.", "Move, resize, fade, hide, profiles, export and import.")))
                Leave(After::Editor);
            HudEditorRow();
            ResetRow(0);
            Section(L("INCLINACIÓN (GIROSCOPIO)", "TILT (MOTION)"));
            const bool tilt = touch::TiltAvailable();
            ImGui::BeginDisabled(!tilt);
            Slider(L("Ángulo para girar a fondo", "Angle for full lock"), &P().tiltRange, 10.0f, 60.0f, 1.0f, "%.0f°",
                L("Menos grados: más sensible.", "Fewer degrees: more sensitive."));
            Slider(L("Zona muerta", "Deadzone"), &P().tiltDeadzone, 0.0f, 10.0f, 0.5f, "%.1f°", nullptr);
            char now[64];
            snprintf(now, sizeof(now), "%s %.1f°", L("Calibrar", "Calibrate"), touch::TiltAngle() - P().tiltCenter);
            if (ActionRow(L("Calibrar el centro", "Calibrate the centre"), now,
                    L("Sostené el teléfono como para manejar derecho y tocá.", "Hold the phone as for driving straight and tap.")))
                touch::CalibrateTilt();
            ImGui::EndDisabled();
            if (!tilt)
                Note(L("Este aparato no tiene acelerómetro.", "This device has no accelerometer."));
            ResetRow(1);
            Section(L("VIBRACIÓN DEL JUEGO", "THE GAME'S RUMBLE"));
            {
                // (as our MH ports' Game rumble on the phone, with its strength)
                static const int values[] = { 0, 25, 50, 75, 100 };
                static const char* es[] = { "No", "25 %", "50 %", "75 %", "100 %" };
                static const char* en[] = { "Off", "25 %", "50 %", "75 %", "100 %" };
                int cur = 0;
                for (int i = 0; i < 5; i++)
                    if (values[i] <= P().phoneRumble)
                        cur = i;
                if (Choice(L("Vibración del juego en el teléfono", "Game rumble on the phone"), &cur, P().lang == Lang::Es ? es : en, 5,
                        L("Lo que el juego hace vibrar al mando (los choques, el nitro, los pianitos, el speedbreaker) vibra también en el "
                          "teléfono, con mando o sin él, con esta fuerza. Al cambiarla vibra un momento para que la sientas. El ahorro "
                          "de batería de Android la apaga.",
                          "What the game rumbles on a controller (crashes, nitro, rumble strips, the speedbreaker) rumbles on the phone "
                          "too, with a controller or without, this strongly. Changing it buzzes a moment so you feel it. Android's "
                          "battery saver turns it off.")))
                {
                    P().phoneRumble = values[cur];
                    haptics::Sample();
                }
            }
            ResetRow(2);
            Section(L("OCULTAR Y PERSONALIZAR", "HIDE AND CUSTOMIZE"));
            Toggle(L("Pulsación larga oculta los controles", "Long press hides the controls"), &P().longPressHide,
                L("Mantené apretado un lugar vacío de la pantalla y se esconden todos los controles (para mirar la carrera o sacar "
                  "una captura); otra pulsación larga los vuelve a mostrar. Ocultos, arrastrar sigue moviendo la cámara.",
                  "Hold an empty spot of the screen and every control hides (to watch the race or take a screenshot); another "
                  "long press shows them again. Hidden, a drag still turns the camera."));
            ImGui::BeginDisabled(MenuInModal());  // (the missing-game screen's own pick of the game's image would take it)
            {
                char count[48];
                snprintf(count, sizeof(count), "%s (%zu)", L("Agregar", "Add"), pics::List().size());
                if (ActionRow(L("Imágenes de los botones", "Button images"), pics::Adding() ? L("Eligiendo...", "Picking...") : count,
                        L("Copiá imágenes tuyas (PNG, JPG o WebP) para ponerlas en los botones táctiles; después elegí una en el editor "
                          "de controles con Imagen. Lo que agregues es tu responsabilidad.",
                          "Copy pictures of your own (PNG, JPG or WebP) to put on the touch buttons, then pick one in the controls' "
                          "editor with Picture. What you add is your own responsibility.")))
                    pics::RequestAdd();
            }
            ImGui::EndDisabled();
            ResetRow(3);
            ResetRow(-1);
        }

        // ---- Controller > Map a controller, Keys (pages in place of the tab's rows) ----------------------------------
        const char* KeyTitle(int control)
        {
            static const char* const es[hid::keymap::kControls] = { "Acelerador (RT)", "Freno y marcha atrás (LT)", "Doblar a la izquierda",
                "Doblar a la derecha", "Stick izquierdo arriba (menús)", "Stick izquierdo abajo (menús)", "A: freno de mano, aceptar",
                "B: nitro, volver", "X: speedbreaker", "Y: equipo", "LB: mirar atrás", "RB: cambiar la cámara", "Cruceta arriba: entrar al evento",
                "Cruceta abajo", "Cruceta izquierda: mapa", "Cruceta derecha", "START: pausa", "BACK: reiniciar el auto",
                "Cambio + (stick derecho arriba)", "Cambio - (stick derecho abajo)", "Cámara a la izquierda (stick derecho)",
                "Cámara a la derecha (stick derecho)", "Clic del stick izquierdo", "Clic del stick derecho" };
            static const char* const en[hid::keymap::kControls] = { "Gas (RT)", "Brake and reverse (LT)", "Steer left", "Steer right",
                "Left stick up (menus)", "Left stick down (menus)", "A: handbrake, accept", "B: nitro, back", "X: speedbreaker", "Y: crew",
                "LB: look back", "RB: change view", "D-pad up: engage the event", "D-pad down", "D-pad left: map", "D-pad right",
                "START: pause", "BACK: reset the car", "Shift up (right stick up)", "Shift down (right stick down)",
                "Camera left (right stick)", "Camera right (right stick)", "Left stick click", "Right stick click" };
            return control >= 0 && control < int(hid::keymap::kControls) ? L(es[control], en[control]) : "";
        }

        std::string KeyName(int code)
        {
            if (code <= 0)
                return L("ninguna", "none");
            const char* n = SDL_GetScancodeName(SDL_Scancode(code));
            return n && *n ? n : settings::keynames::Token(uint16_t(code)) ? settings::keynames::Token(uint16_t(code)) : "?";
        }

        // Another control a key is on (its title), or nullptr.
        const char* KeyUsedBy(int code, int skip)
        {
            for (int i = 0; i < int(hid::keymap::kControls); i++)
                if (i != skip && code > 0 &&
                    (settings::GetInt(hid::keymap::kEntries[i].id) == code || settings::GetInt(hid::keymap::kEntries[i].id2) == code))
                    return KeyTitle(i);
            return nullptr;
        }

        void PadListPage()
        {
            padmap::Watch();
            Section(L("MAPEAR UN MANDO", "MAP A CONTROLLER"));
            if (!s_padNote.empty())
                Note(s_padNote.c_str(), pal::NEON);
            const std::vector<padmap::Pad> pads = padmap::List();
            if (pads.empty())
                Note(L("No hay ningún mando conectado.", "No controller connected."));
            for (int i = 0; i < int(pads.size()); i++)
            {
                ImGui::PushID(i);
                const std::string action = pads[i].custom ? L("Mapeado · Mapear", "Mapped · Map") : L("Mapear", "Map");
                if (ActionRow(pads[i].name.c_str(), action.c_str(),
                        L("Apretá en él, uno por uno, cada botón del mando de la 360. Desde ahí se lee así (también los de su mismo modelo).",
                          "Press on it, one by one, each of the 360 pad's buttons. From then on it's read that way (others of its model too).")))
                {
                    s_padNote.clear();
                    padmap::Begin(i);
                    if (padmap::Active())
                    {
                        s_sub = Sub::PadMap;
                        s_resetScroll = true;
                    }
                }
                if (pads[i].custom)
                {
                    char label[160];
                    snprintf(label, sizeof(label), "%s %s", L("Olvidar el mapeo de", "Forget the map of"), pads[i].name.c_str());
                    if (ActionRow(label, L("Olvidar", "Forget"),
                            L("Vuelve a leerse como lo lee el sistema: enseguida si lo conocía, si no desde el próximo inicio.",
                              "It's read as the system reads it again: at once if it knew it, else from the next start.")))
                    {
                        const bool now = padmap::Forget(i);
                        s_padNote = pads[i].name + (now ? L(": se lee como antes otra vez.", ": read as before again.")
                                                        : L(": se lee como antes desde el próximo inicio.", ": read as before from the next start."));
                    }
                }
                ImGui::PopID();
            }
            Note(L("Para un mando que el juego no lee bien (botones cambiados, el stick que no responde). Los botones de un mando "
                   "que ya anda se cambian más arriba, en Mapeo.",
                   "For a controller the game doesn't read well (buttons swapped, a stick that doesn't answer). The buttons of a "
                   "controller that works are changed above, in Mapping."));
            if (ActionRow(L("Volver", "Back"), L("Volver", "Back")))
                s_sub = Sub::None;
        }

        void PadMapPage()
        {
            padmap::Watch();
            if (!padmap::Active())
            {
                s_sub = Sub::PadList;  // (saved, cancelled or unplugged)
                return;
            }
            const int step = padmap::Step(), steps = padmap::Steps();
            if (step == padmap::kRest)
            {
                Section(L("ANTES DE LOS BOTONES", "BEFORE THE BUTTONS"));
                Note(L("Mové los dos sticks y apretá los dos gatillos una vez; después soltá todo.",
                       "Move both sticks and press both triggers once; then let everything go."), pal::NEON);
                if (ActionRow(L("Listo", "Done"), L("Seguir", "Continue"),
                        L("En la pantalla o con otro mando: el que se mapea no maneja este menú mientras tanto.",
                          "On the screen or with another controller: the one being mapped doesn't drive this menu meanwhile.")))
                    padmap::Continue();
            }
            else if (step < steps)
            {
                Section(padmap::StepTitle(step));
                char how[160];
                snprintf(how, sizeof(how), L("%d de %d: apretalo en el mando, o Saltear si no lo tiene.", "%d of %d: press it on the controller, or Skip if it has none."),
                    step + 1, steps);
                Note(how, pal::NEON);
                if (ActionRow(L("Saltear", "Skip"), L("Saltear", "Skip"), L("Deja este afuera: los botones que tu mando no tiene.", "Leaves this one out: the buttons your controller hasn't got.")))
                    padmap::Skip();
                if (step > 0 && ActionRow(L("Anterior", "Previous"), L("Anterior", "Previous")))
                    padmap::Back();
            }
            else
            {
                Section(L("ESOS SON TODOS", "THAT'S ALL OF THEM"));
                if (ActionRow(L("Guardar el mapeo", "Save the map"), L("Guardar", "Save"),
                        L("Se guarda enseguida: el mando se lee así desde ahora.", "Saved at once: the controller is read so from now on.")))
                {
                    padmap::Save();
                    s_padNote = L("Guardado: el mando se lee con su mapeo nuevo.", "Saved: the controller is read with its new map.");
                    s_sub = Sub::PadList;
                }
                if (ActionRow(L("Anterior", "Previous"), L("Anterior", "Previous")))
                    padmap::Back();
            }
            if (ActionRow(L("Cancelar", "Cancel"), L("Cancelar", "Cancel"), L("Nada se guarda.", "Nothing is saved.")))
            {
                padmap::Cancel();
                s_sub = Sub::PadList;
            }
        }

        void KeysPage()
        {
            Section(L("TECLAS DEL TECLADO", "THE KEYBOARD'S KEYS"));
            if (!jni::KeyboardConnected())
                Note(L("No hay ningún teclado conectado: las teclas se pueden cambiar igual.", "No keyboard connected: the keys can be changed anyway."), pal::WARM);
            for (int i = 0; i < int(hid::keymap::kControls); i++)
            {
                const hid::keymap::Entry& e = hid::keymap::kEntries[i];
                const int k1 = settings::GetInt(e.id), k2 = settings::GetInt(e.id2);
                std::string keys = KeyName(k1);
                if (k2 > 0)
                    keys += " / " + KeyName(k2);
                // (kept: the help line reads it after the rows are drawn)
                static std::string helps[hid::keymap::kControls];
                std::string& help = helps[i];
                help = L("Tocá para elegir su tecla (o una segunda).", "Tap to choose its key (or a second one).");
                for (int code : { k1, k2 })
                    if (const char* other = KeyUsedBy(code, i))
                        help += std::string(" ") + L("Ojo: ", "Note: ") + KeyName(code) + L(" también es de ", " is also on ") + other + ".";
                ImGui::PushID(i);
                if (ActionRow(KeyTitle(i), keys.c_str(), help.c_str()))
                {
                    s_capture = i;
                    s_captureSlot = 0;
                }
                ImGui::PopID();
            }
            if (ActionRow(L("Restablecer las teclas", "Reset the keys"), L("Restablecer", "Reset"), L("Las de fábrica (W, S, A, D, las flechas...).", "The default ones (W, S, A, D, the arrows...)."), true))
                for (const hid::keymap::Entry& e : hid::keymap::kEntries)
                {
                    settings::Reset(e.id);
                    settings::Reset(e.id2);
                }
            Note(L("Las teclas cambian con GUARDAR, como todo el menú. Esc o Atrás cancela la espera de una tecla.",
                   "The keys change with SAVE, as the whole menu. Esc or Back cancels the wait for a key."));
            if (ActionRow(L("Volver", "Back"), L("Volver", "Back")))
                s_sub = Sub::None;
        }

        // The wait for a key, over the menu: the pressed key goes to the slot chosen (menu::TakeKey).
        void DrawKeyCapture()
        {
            const ImGuiIO& io = ImGui::GetIO();
            const float s = S();
            const hid::keymap::Entry& e = hid::keymap::kEntries[s_capture];
            ImGui::SetNextWindowPos(ImVec2(0, 0));
            ImGui::SetNextWindowSize(io.DisplaySize);
            ImGui::SetNextWindowFocus();
            ImGui::Begin("##port_key_capture", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
            ImDrawList* d = ImGui::GetWindowDrawList();
            d->AddRectFilled(ImVec2(0, 0), io.DisplaySize, Alpha(pal::VOID_, 0.72f));
            const float pw = std::min(680 * s, io.DisplaySize.x - 40 * s), ph = 270 * s;
            const ImVec2 pa((io.DisplaySize.x - pw) * 0.5f, (io.DisplaySize.y - ph) * 0.5f), pb(pa.x + pw, pa.y + ph);
            Plate(d, pa, pb, 18 * s, true, 0.97f);
            Hud(d, ImVec2(pa.x + 28 * s, pa.y + 22 * s), 22, kText, L("APRETÁ UNA TECLA", "PRESS A KEY"), 0.6f, 0.1f);
            NeonLine(d, ImVec2(pa.x + 28 * s, pa.y + 62 * s), ImVec2(pa.x + 200 * s, pa.y + 62 * s), pal::NEON, 1.6f * s);
            ImGui::SetCursorScreenPos(ImVec2(pa.x + 28 * s, pa.y + 76 * s));
            ImGui::PushTextWrapPos(pb.x - 28 * s);
            ImGui::PushFont(nullptr, TextSize(16));
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(kText));
            const std::string text = std::string(KeyTitle(s_capture)) + "\n" + L("Primera: ", "First: ") + KeyName(settings::GetInt(e.id)) + "    " +
                L("Segunda: ", "Second: ") + KeyName(settings::GetInt(e.id2)) + "\n" +
                L("La tecla que aprietes va a la elegida abajo. Esc o Atrás: cancelar.", "The key you press goes to the one chosen below. Esc or Back: cancel.");
            ImGui::TextUnformatted(text.c_str());
            ImGui::PopStyleColor();
            ImGui::PopFont();
            ImGui::PopTextWrapPos();
            const float bw = (pw - 56 * s - 3 * 12 * s) / 4.0f, bh = 50 * s, by = pb.y - bh - 22 * s;
            ImGui::SetCursorScreenPos(ImVec2(pa.x + 28 * s, by));
            if (Button(L("PRIMERA##kc1", "FIRST##kc1"), ImVec2(bw, bh), s_captureSlot == 0))
                s_captureSlot = 0;
            ImGui::SetCursorScreenPos(ImVec2(pa.x + 28 * s + (bw + 12 * s), by));
            if (Button(L("SEGUNDA##kc2", "SECOND##kc2"), ImVec2(bw, bh), s_captureSlot == 1))
                s_captureSlot = 1;
            ImGui::SetCursorScreenPos(ImVec2(pa.x + 28 * s + 2 * (bw + 12 * s), by));
            if (Button(L("NINGUNA##kcn", "NONE##kcn"), ImVec2(bw, bh), false))
            {
                settings::Set(s_captureSlot ? e.id2 : e.id, 0.0);
                s_capture = -1;
            }
            ImGui::SetCursorScreenPos(ImVec2(pa.x + 28 * s + 3 * (bw + 12 * s), by));
            if (Button(L("CANCELAR##kcc", "CANCEL##kcc"), ImVec2(bw, bh), false))
                s_capture = -1;
            ImGui::End();
        }

        void TabController()
        {
            if (s_sub == Sub::PadList)
                return PadListPage();
            if (s_sub == Sub::PadMap)
                return PadMapPage();
            if (s_sub == Sub::Keys)
                return KeysPage();
            Section(L("STICKS Y GATILLOS", "STICKS AND TRIGGERS"));
            SbRow(Id::StickDeadzone);
            SbRow(Id::TriggerDeadzone);
            SbRow(Id::Vibration);
            Section(L("MAPEO (QUÉ BOTÓN FÍSICO HACE CADA UNO)", "MAPPING (WHICH PHYSICAL BUTTON DOES EACH)"));
            // (words for the D-pad: the menu's font has no arrows)
            static const char* namesEs[kPadButtons] = { "A", "B", "X", "Y", "Back", "Guide", "Start", "LS", "RS", "LB", "RB",
                "Cruceta arriba", "Cruceta abajo", "Cruceta izq.", "Cruceta der." };
            static const char* namesEn[kPadButtons] = { "A", "B", "X", "Y", "Back", "Guide", "Start", "LS", "RS", "LB", "RB",
                "D-pad up", "D-pad down", "D-pad left", "D-pad right" };
            const char* const* names = P().lang == Lang::Es ? namesEs : namesEn;
            static const int shown[] = { 0, 1, 2, 3, 9, 10, 7, 8, 4, 6, 11, 12, 13, 14 };
            for (int t : shown)
            {
                char label[48];
                snprintf(label, sizeof(label), "%s %s", L("Botón", "Button"), names[t]);
                int src = P().padMap[t];
                if (Choice(label, &src, names, kPadButtons, L("El botón del mando que hace de este (para el juego).", "The controller button that acts as this one (for the game).")))
                    P().padMap[t] = int8_t(src);
            }
            if (ActionRow(L("Restablecer mapeo", "Reset mapping"), L("Restablecer", "Reset")))
                for (int i = 0; i < kPadButtons; i++)
                    P().padMap[i] = int8_t(i);
            Section(L("BOTONES FRONTALES", "FACE BUTTONS"));
            {
                static const char* es[] = { "Por posición", "Por etiqueta" };
                static const char* en[] = { "Position", "Label" };
                P().faceButtons = std::clamp(P().faceButtons, 0, 1);
                Choice(L("Botones frontales", "Face buttons"), &P().faceButtons, P().lang == Lang::Es ? es : en, 2,
                    L("Por posición: el botón de abajo es la A del juego, como en el mando de la 360. Por etiqueta: el botón que dice A "
                      "es la A (un mando estilo Nintendo tiene la A a la derecha), y lo mismo B, X e Y. Un mando con símbolos "
                      "(PlayStation) va siempre por posición.",
                      "Position: the bottom button is the game's A, as on the 360's pad. Label: the button marked A is the A (a "
                      "Nintendo-style controller has its A on the right), and so B, X and Y. A controller with symbols "
                      "(PlayStation) always goes by position."));
            }
            Section(L("MANDO DESCONOCIDO", "AN UNKNOWN CONTROLLER"));
            if (ActionRow(L("Mapear un mando", "Map a controller"), L("Abrir", "Open"),
                    L("Para un mando que el juego no lee bien: apretá cada botón una vez y desde ahí anda.",
                      "For a controller the game doesn't read well: press each button once and it works from then on.")))
            {
                s_padNote.clear();
                s_sub = Sub::PadList;
                s_resetScroll = true;
            }
            Section(L("TECLADO Y RATÓN", "KEYBOARD AND MOUSE"));
            if (jni::KeyboardConnected())
            {
                if (ActionRow(L("Teclas", "Keybinds"), L("Cambiar", "Change"),
                        L("Las teclas del teclado para cada botón del mando de la 360: acelerar, frenar, doblar, nitro, speedbreaker, la "
                          "cámara... Dos teclas por botón. Con el ratón se usan estos menús.",
                          "The keyboard's keys for each of the 360 pad's buttons: gas, brake, steering, nitro, speedbreaker, the "
                          "camera... Two keys a button. The mouse works these menus.")))
                {
                    s_sub = Sub::Keys;
                    s_resetScroll = true;
                }
            }
            else
                Note(L("Con un teclado conectado aparecen acá sus teclas (W/S acelerar y frenar, A/D doblar, las flechas...), para "
                       "cambiarlas.",
                       "With a keyboard connected its keys show here (W/S gas and brake, A/D steering, the arrows...), to change "
                       "them."));
            ResetRow(-1);
        }

        void TabSound()
        {
            Section(L("AUDIO", "AUDIO"));
            SbRow(Id::MasterVolume);
            SbRow(Id::Mute);
            SbRow(Id::MuteInBackground);
            Note(L("El volumen de música y efectos por separado está en las opciones de audio del propio juego.",
                   "Music and effects volumes are in the game's own audio options."));
            Toggle(L("Sonido en grabaciones de pantalla", "Sound in screen recordings"), &P().recAudio,
                L("La grabación de pantalla del teléfono graba también el sonido del juego. El sonido va por el camino de siempre del "
                  "teléfono en vez del más rápido, así que puede llegar un poco después. Se aplica al reiniciar.",
                  "The phone's screen recorder records the game's sound too. The sound goes through the phone's usual path instead "
                  "of its fastest one, so it may come a little later. Applies at the next start."));
            RestartMark(L("Sonido en grabaciones de pantalla", "Sound in screen recordings"), s_boot.valid && P().recAudio != s_boot.recAudio);
            ResetRow(-1);
        }

        std::string LatestLog()
        {
            std::filesystem::path best;
            std::filesystem::file_time_type when{};
            std::error_code ec;
            for (const auto& e : std::filesystem::directory_iterator(DataDir() / "logs", ec))
                if (e.path().extension() == ".log" && (best.empty() || e.last_write_time(ec) > when))
                {
                    best = e.path();
                    when = e.last_write_time(ec);
                }
            return best.string();
        }

        void TabSystem()
        {
            Section(L("IDIOMA E INTERFAZ", "LANGUAGE AND INTERFACE"));
            static const char* langs[] = { "Español", "English" };
            int lang = int(P().lang);
            if (Choice(L("Idioma", "Language"), &lang, langs, 2, L("El idioma de nuestras pantallas (el del juego va en el juego).", "Our screens' language (the game's is in the game).")))
                P().lang = Lang(lang);
            float scale = float(P().uiScale);
            if (Slider(L("Tamaño de la interfaz", "Interface size"), &scale, 70.0f, 140.0f, 5.0f, "%.0f%%", nullptr))
                P().uiScale = uint32_t(scale);
            Section(L("JUEGO", "GAME"));
            if (ActionRow(L("Actualizar el código del juego", "Update the game's code"), L("Abrir", "Open"),
                    L("Vuelve a la pantalla de importar (el juego se cierra): ahí podés importar el juego de nuevo (IMPORTAR JUEGO o "
                      "IMPORTAR CARPETA) o tocar JUGAR para volver. Con una versión nueva de la app no hace falta: al abrirla, ve "
                      "que el código es de otra versión y lo arma de nuevo en el teléfono (o te muestra ACTUALIZAR EL CÓDIGO).",
                      "Back to the import page (the game closes): there you can import the game again (IMPORT GAME or IMPORT "
                      "FOLDER) or tap PLAY to come back. A new version of the app doesn't need it: when it opens, it sees the code "
                      "is from another version and builds it again on the phone (or shows UPDATE THE CODE).")))
                Leave(After::ImportPage);
            if (ActionRow(L("Verificar archivos del juego", "Verify the game's files"), L("Verificar", "Verify"),
                    L("Revisa que los archivos del juego estén completos y sin daños.", "Checks that the game's files are complete and undamaged.")))
                menu::StartVerify();
            // Your save (the MH ports' System > Your game rows): the app's own screens over the game, which pauses
            // under them (NfscActivity.showSaves: SaveActivity, SaveFolderActivity).
            Section(L("TU PARTIDA", "YOUR SAVE"));
            if (ActionRow(L("Importar partida", "Import save"), L("Importar", "Import"),
                    L("Trae tu partida de un .zip o una carpeta: una exportada acá, la de otro teléfono o la de Xenia (su carpeta "
                      "content, o la 454107EC). Los perfiles que trae reemplazan a los del mismo nombre; los demás quedan. La que "
                      "tenías queda guardada en una copia, y el juego se reinicia.",
                      "Brings your save from a .zip or a folder: one exported here, another phone's or Xenia's (its content "
                      "folder, or the 454107EC one). The profiles it brings replace the ones of the same name; the others stay. "
                      "The one you had is kept in a copy, and the game restarts.")))
                jni::ShowSaves(jni::SaveScreen::Import);
            if (ActionRow(L("Exportar partida", "Export save"), L("Exportar", "Export"),
                    L("Copia tu partida a un .zip o a una carpeta que elijas, para guardarla aparte, llevarla a otro teléfono o "
                      "usarla en Xenia. Se copia lo último que guardaste en el juego.",
                      "Copies your save to a .zip or a folder you choose, to keep it apart, take it to another phone or use it in "
                      "Xenia. It copies what you last saved in the game.")))
                jni::ShowSaves(jni::SaveScreen::Export);
            {
                static std::string shown;
                static double asked = -10.0;
                if (theme::Time() - asked > 2.0)  // (the app's answer, now and then: it may change on its screen)
                {
                    asked = theme::Time();
                    shown = jni::SaveFolderShown();
                }
                if (ActionRow(L("Carpeta de partidas", "Save folder"), shown.empty() ? L("La del juego", "The game's") : shown.c_str(),
                        L("Dónde se guarda tu partida. Elegí una carpeta que una app de sincronización comparta con tus otros "
                          "teléfonos para llevar tu carrera entre ellos. Tu partida se copia ahí antes, y el juego se reinicia para "
                          "usarla.",
                          "Where your save is kept. Choose a folder a sync app shares with your other phones to carry your career "
                          "between them. Your save is copied there first, and the game restarts to use it.")))
                    jni::ShowSaves(jni::SaveScreen::Folder);
            }
            Section(L("ACTUALIZACIONES", "UPDATES"));
            Toggle(L("Buscar actualizaciones", "Check for updates"), &P().checkUpdates,
                L("Una vez por día como mucho, la app le pregunta a GitHub si hay una versión nueva y te avisa al abrirla. No manda "
                  "ningún dato tuyo ni del teléfono, y nunca descarga ni instala nada sola.",
                  "At most once a day, the app asks GitHub whether a new version is out and tells you when it opens. It sends "
                  "nothing about you or the phone, and never downloads or installs anything by itself."));
            Section(L("REGISTRO", "LOG"));
            if (ActionRow(L("Compartir registro", "Share the log"), L("Compartir", "Share"),
                    L("El registro de esta sesión y de la anterior, con los reportes de cierres, para un reporte de error (en el Discord o "
                      "en GitHub: sin él no se puede revisar). No lleva nada del juego ni datos tuyos.",
                      "This session's log and the one before, with the crash reports, for a bug report (on the Discord or on GitHub: "
                      "without it, it can't be looked into). It carries nothing of the game and no data of yours.")))
            {
                report::FlushLog();
                // Our part (report::ComposeShareFile: this session's beginning, the earlier sessions a bug may be in),
                // then the app's; without a session log, the newest log as before.
                std::string log = report::ComposeShareFile().string();
                if (log.empty())
                    log = LatestLog();
                else
                    report::FlushLog();  // (its "[log] shared" line in the app's copy of this session's end)
                if (!log.empty())
                    jni::ShareFile(log, "text/plain");
            }
            static const int caps[] = { 2, 4, 8, 16, 32 };
            static const char* capNames[] = { "2 MB", "4 MB", "8 MB", "16 MB", "32 MB" };
            int cap = 2;
            for (int i = 0; i < 5; i++)
                if (caps[i] == P().logCapMb)
                    cap = i;
            if (Choice(L("Tope del registro", "Log size cap"), &cap, capNames, 5, L("Pasado el tope se corta (se aplica al reiniciar).", "Cut past the cap (applies at the next start).")))
                P().logCapMb = caps[cap];
            RestartMark(L("Tope del registro", "Log size cap"), s_boot.valid && P().logCapMb != s_boot.logCapMb);
            static const int kept[] = { 3, 5, 10, 20 };
            static const char* keptNames[] = { "3", "5", "10", "20" };
            int k = 2;
            for (int i = 0; i < 4; i++)
                if (kept[i] == P().logsKept)
                    k = i;
            if (Choice(L("Registros guardados", "Logs kept"), &k, keptNames, 4, L("Los de sesiones más viejas se borran (se aplica al reiniciar).",
                    "Older sessions' logs are deleted (applies at the next start).")))
                P().logsKept = kept[k];
            RestartMark(L("Registros guardados", "Logs kept"), s_boot.valid && P().logsKept != s_boot.logsKept);
            ResetRow(-1);
            Section(L("AVANZADO", "ADVANCED"));
            if (ActionRow(L("Borrar caché de shaders", "Clear the shader cache"), L("Borrar", "Clear"),
                    L("Se vuelven a compilar al jugar (tirones la primera vez).", "They compile again while playing (hitches the first time)."), true))
            {
                const char* cache = std::getenv("XDG_CACHE_HOME");
                std::error_code ec;
                const auto n = cache ? std::filesystem::remove_all(std::filesystem::path(cache) / "speedbreaker-carbon", ec) : 0;
                ui::Toast(std::string(L("Caché borrada: ", "Cache cleared: ")) + std::to_string(n) + L(" archivos", " files"));
            }
            if (ActionRow(L("Restablecer todos los ajustes", "Reset every setting"), L("Restablecer", "Reset"), nullptr, true))
            {
                settings::ResetAll();
                const Lang lang0 = P().lang;
                P() = Prefs();
                P().lang = lang0;
                P().pedalButtonsApplied = true;
                for (int i = 0; i < kPadButtons; i++)
                    P().padMap[i] = int8_t(i);
                fps::Apply();
            }
            // The app (the MH ports' System > The app): restart (what applies at the next start), exit, back.
            Section(L("LA APP", "THE APP"));
            if (ActionRow(L("Acceso directo en el inicio", "Home screen shortcut"), L("Crear", "Create"),
                    L("Pone un acceso directo al juego en la pantalla de inicio, con una imagen que elijas de tu teléfono y el nombre "
                      "que quieras. El ícono propio de la app queda como está.",
                      "Puts a shortcut to the game on your home screen, with a picture you choose from your phone and the name you "
                      "want. The app's own icon stays as it is.")))
                jni::ShowShortcut();
            const bool restartWaits = !RestartChanges().empty();
            if (ActionRow(L("Reiniciar", "Restart"), restartWaits ? L("Pendiente", "Pending") : L("Reiniciar", "Restart"),
                    L("Cierra el juego y lo vuelve a abrir, para los ajustes que se aplican al reiniciar. Guardá tu carrera en el juego antes.",
                      "Closes the game and opens it again, for the settings that apply at the next start. Save your career in the game first.")))
            {
                s_ask = true;
                s_askKind = Ask::Restart;
            }
            if (restartWaits)
                RestartMark(L("Reiniciar", "Restart"), true);
            if (ActionRow(L("Salir del juego", "Exit game"), L("Salir", "Exit"),
                    L("Cierra el juego y la app. Guardá tu carrera en el juego antes: lo que no guardaste ahí se pierde.",
                      "Closes the game and the app. Save your career in the game first: what you didn't save there is lost.")))
            {
                s_ask = true;
                s_askKind = Ask::Exit;
            }
            if (ActionRow(L("Volver al juego", "Back to the game"), L("Volver", "Back"), L("Cierra este menú.", "Closes this menu.")))
                Leave(After::Close);
        }

        void TabAbout()
        {
            Section(L("NFS CARBON PARA ANDROID", "NFS CARBON FOR ANDROID"));
            char version[96];
            snprintf(version, sizeof(version), "%s %s", L("Versión", "Version"), port::Version());
            Note(version, kText);
            Note(L("Tu propia copia de Need for Speed: Carbon, nativa en Android: el código del juego se recompila para tu teléfono a "
                   "partir de tu disco y corre sobre SpeedBreaker: Carbon. No es un emulador. La app no trae nada del juego.",
                   "Your own copy of Need for Speed: Carbon, native on Android: the game's code is recompiled for your phone from "
                   "your disc and runs on SpeedBreaker: Carbon. It isn't an emulator. The app carries nothing of the game."), kText);
            if (ActionRow(L("Descargas oficiales", "Official downloads"), "GitHub",
                    L("Abre la página del proyecto en el navegador: las versiones nuevas, sus notas y los reportes de errores. Las "
                      "versiones oficiales están solo ahí.",
                      "Opens the project's page in the browser: new versions, their notes and bug reports. The official versions "
                      "are only there.")))
                jni::OpenUrl("https://github.com/" NFSC_REPO "/releases/latest");
            if (ActionRow(L("Comunidad", "Community"), "Discord",
                    L("El Discord de la comunidad: ayuda, novedades y reportes de errores (con el registro: Sistema > Compartir registro).",
                      "The community's Discord: help, news and bug reports (with the log: System > Share the log).")))
                jni::OpenUrl(NFSC_DISCORD);
            Section(L("CRÉDITOS", "CREDITS"));
            Note(L("Port para Android: khorne-hub", "Android port: khorne-hub"), kText);
            Note(L("Aportaron al desarrollo:", "Contributed to development:"));
            Note("   tabarong\n   Klark231", kText);
            Note(L("Basado en SpeedBreaker: Carbon, de project(u), sobre el motor de SpeedBreaker (GPL-3.0-or-later): la "
                   "recompilación del juego, el runtime y el instalador del disco.",
                   "Based on SpeedBreaker: Carbon, by project(u), on SpeedBreaker's engine (GPL-3.0-or-later): the game's "
                   "recompilation, the runtime and the disc's installer."), kText);
            Note(L("Gracias también a hedge-dev, por XenonRecomp y Unleashed Recompiled, y al proyecto Xenia, por su "
                   "investigación de la consola.",
                   "Thanks also to hedge-dev, for XenonRecomp and Unleashed Recompiled, and to the Xenia project, for its research "
                   "into the console."));
            Note(L("Armar el código del juego en el teléfono fue idea de Klark231 (github.com/klark231/mh4u-builder). El armador "
                   "usa XenonRecomp (hedge-dev, MIT) y Zig (MIT; con LLVM, Apache-2.0 con excepciones de LLVM), que la app "
                   "descarga la primera vez.",
                   "Building the game's code on the phone was Klark231's idea (github.com/klark231/mh4u-builder). The builder "
                   "uses XenonRecomp (hedge-dev, MIT) and Zig (MIT; with LLVM, Apache-2.0 with LLVM exceptions), which the app "
                   "downloads the first time."));
            Note(L("Usa además FFmpeg (LGPL-2.1), SDL3 (zlib), Dear ImGui (MIT), glslang y SPIRV-Tools (BSD, Apache-2.0), "
                   "toml++, SIMDe y o1heap (MIT), libmspack (LGPL-2.1), FSR 1 (MIT), libadrenotools (BSD-2-Clause, para un "
                   "driver de la GPU propio) y Roboto (Apache-2.0).",
                   "It also uses FFmpeg (LGPL-2.1), SDL3 (zlib), Dear ImGui (MIT), glslang and SPIRV-Tools (BSD, Apache-2.0), "
                   "toml++, SIMDe and o1heap (MIT), libmspack (LGPL-2.1), FSR 1 (MIT), libadrenotools (BSD-2-Clause, for a "
                   "GPU driver of one's own) and Roboto (Apache-2.0)."));
            if (ActionRow(L("Licencias (GPL-3.0 y terceros)", "Licences (GPL-3.0 and third parties)"), L("Leer", "Read")))
            {
                s_licenses = true;
                s_licenseText.clear();
                for (const char* name : { "NOTICE", "ADDITIONAL-TERMS", "COPYING", "THIRD_PARTY_NOTICES.md" })
                {
                    size_t size = 0;
                    if (void* data = SDL_LoadFile(name, &size))  // (the APK's assets)
                    {
                        s_licenseText.append(static_cast<const char*>(data), size).append("\n\n");
                        SDL_free(data);
                    }
                }
                if (s_licenseText.empty())
                    s_licenseText = L("No se encontraron los textos en la app (assets).", "The texts weren't found in the app (assets).");
            }
            Note(L("Este programa es software libre: GPL-3.0-or-later. Su código fuente completo está con cada versión publicada, "
                   "en la página del proyecto.",
                   "This program is free software: GPL-3.0-or-later. Its complete source code is with every published version, "
                   "on the project's page."));
            Section(L("AVISO LEGAL", "LEGAL"));
            Note(L("Un proyecto no oficial, hecho por fans: no está afiliado ni respaldado por los dueños del juego. Se necesita tu "
                   "propio disco; la app no trae ni descarga nada del juego. Es gratis: si pagaste por ella, no es la oficial.",
                   "An unofficial, fan-made project: it isn't affiliated with or endorsed by the game's owners. Your own disc is "
                   "needed; the app neither carries nor downloads anything of the game. It's free: if you paid for it, it isn't "
                   "the official one."));
        }
    }

    namespace menu
    {
        void OpenAt(int tab, float scroll, bool preview, int scene)
        {
            s_tab = std::clamp(tab, 0, int(kTabs) - 1);
            s_pendingScroll = scroll;
            s_lookPreview = preview;
            s_previewScene = scene == 2 ? 2 : 1;
        }
    }

    void MenuOpened()
    {
        s_licenses = false;
        s_colourSlot = 0;
        s_reset.on = false;
        s_lookPreview = false;
        s_ask = false;
        s_sub = Sub::None;
        s_capture = -1;
        theme::StopGlide();
        touch::ReleaseAll();
        ResetFocusHelp();
        mods::MenuOpened();
        TakeSnapshot();
        TakeBoot();
    }

    namespace menu
    {
        void Back()
        {
            if (s_reset.on)
                s_reset.on = false;
            else if (s_ask)
                AskCancel();  // keep editing, cancel, later
            else if (s_colourSlot > 0)
            {
                s_colourArm.clear();
                s_colourSlot = 0;
                s_pendingScroll = s_colourSlotScroll;
            }
            else if (s_lookPreview)
            {
                s_lookPreview = false;
                look::SetPreviewScene(0);
            }
            else if (s_licenses)
                s_licenses = false;
            else if (s_capture >= 0)
                s_capture = -1;
            else if (s_sub == Sub::PadMap)
            {
                padmap::Cancel();
                s_sub = Sub::PadList;
            }
            else if (s_sub != Sub::None)
                s_sub = Sub::None;
            else
                Leave(After::Close);
        }

        void Watch()
        {
            // Closed another way (three fingers): what wasn't saved goes back.
            if (s_saved.valid && !ui::SettingsOpen() && !MenuInModal())
            {
                if (Pending())
                {
                    DiscardChanges();
                    fprintf(stderr, "[port] settings closed without saving: changes discarded\n");
                }
                s_saved.valid = false;
                s_ask = false;
                s_capture = -1;
            }
        }

        bool TakeKey(const SDL_Event& e)
        {
            static SDL_Scancode taken = SDL_SCANCODE_UNKNOWN;  // the key a wait took, until its release
            if (e.type == SDL_EVENT_KEY_UP && taken != SDL_SCANCODE_UNKNOWN && e.key.scancode == taken)
            {
                taken = SDL_SCANCODE_UNKNOWN;
                return true;
            }
            if (s_capture < 0 || e.type != SDL_EVENT_KEY_DOWN || !(ui::SettingsOpen() || MenuInModal()))
                return false;
            if (e.key.repeat)
                return true;
            taken = e.key.scancode;
            if (e.key.key == SDLK_AC_BACK || e.key.scancode == SDL_SCANCODE_AC_BACK || e.key.scancode == SDL_SCANCODE_ESCAPE)
            {
                s_capture = -1;  // (cancelled: Back doesn't close the menu too)
                return true;
            }
            const int code = int(e.key.scancode);
            if (code <= 0 || code > 0xFFFF || !settings::keynames::Known(uint16_t(code)))
            {
                ui::Toast(L("Esa tecla no se puede usar", "That key can't be used"), 3.0);
                return true;
            }
            const hid::keymap::Entry& entry = hid::keymap::kEntries[s_capture];
            settings::Set(s_captureSlot ? entry.id2 : entry.id, double(code));
            fprintf(stderr, "[port] keys: %s, key %d: %s\n", settings::Info(entry.id).label, s_captureSlot + 1, KeyName(code).c_str());
            if (const char* other = KeyUsedBy(code, s_capture))
                ui::Toast(KeyName(code) + L(" también es de ", " is also on ") + other, 4.0);
            s_capture = -1;
            return true;
        }
    }

    void DrawMenu()
    {
        if (s_lookPreview)
        {
            DrawPreviewBar();
            return;
        }
        const ImGuiIO& io = ImGui::GetIO();
        const float s = S();
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(io.DisplaySize);
        ImGui::PushStyleColor(ImGuiCol_WindowBg, IM_COL32(0, 0, 0, 0));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGui::Begin("##port_menu", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
            ImGuiWindowFlags_NoBringToFrontOnFocus);
        ImDrawList* d = ImGui::GetWindowDrawList();
        Background(d, ImVec2(0, 0), io.DisplaySize);
        const ImGuiViewport* vp = ImGui::GetMainViewport();
        const ImVec2 wa(vp->WorkPos.x + 18 * s, vp->WorkPos.y + 12 * s);
        const ImVec2 wb(vp->WorkPos.x + vp->WorkSize.x - 18 * s, vp->WorkPos.y + vp->WorkSize.y - 10 * s);

        // Header and Close.
        ImGui::SetCursorScreenPos(wa);
        ImGui::BeginGroup();
        // (Clear of SAVE and CLOSE: a child over them would take their touches.)
        ImGui::PushItemWidth(wb.x - wa.x - 330 * s);
        ImGui::BeginChild("##hdr", ImVec2(wb.x - wa.x - 320 * s, 78 * s), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoBackground);
        Header(L("AJUSTES", "SETTINGS"), L("NFS Carbon para Android", "NFS Carbon for Android"));
        ImGui::EndChild();
        ImGui::PopItemWidth();
        ImGui::EndGroup();
        // SAVE (lit while something waits to be saved) and CLOSE (asks first then).
        const bool pending = Pending();
        if (!pending)
            for (bool& t : s_tabDirty)
                t = false;
        const bool asking = s_ask || s_reset.on || s_capture >= 0;
        ImGui::BeginDisabled(asking);
        ImGui::SetCursorScreenPos(ImVec2(wb.x - 156 * s - 150 * s, wa.y + 10 * s));
        if (Button(pending ? L("GUARDAR##save", "SAVE##save") : L("GUARDADO##save", "SAVED##save"), ImVec2(142 * s, 50 * s), pending, pending))
            SaveChanges();
        ImGui::SetCursorScreenPos(ImVec2(wb.x - 156 * s, wa.y + 10 * s));
        if (Button(L("CERRAR##close", "CLOSE##close"), ImVec2(156 * s, 50 * s), !pending))
        {
            // (CLOSE closes the menu from a page of the Controller tab too; B / Esc go back a step)
            if (s_sub == Sub::PadMap)
                padmap::Cancel();
            s_sub = Sub::None;
            s_capture = -1;
            menu::Back();
        }
        else if (!asking && (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight) || ImGui::IsKeyPressed(ImGuiKey_Escape)))
            menu::Back();
        ImGui::EndDisabled();

        // Tabs.
        // (Eight tabs: lower ones where the column is short, a large interface size on a 720-high screen.)
        const float top = wa.y + 88 * s, tabW = std::clamp((wb.x - wa.x) * 0.22f, 150 * s, 250 * s),
                    tabH = std::max(34 * s, std::min(50 * s, (wb.y - top) / float(kTabs) - 8 * s));
        s_tabDirty[kMods] = mods::Pending();
        for (int slot = 0; slot < kTabs; slot++)
        {
            const int t = kTabOrder[slot];
            ImGui::SetCursorScreenPos(ImVec2(wa.x, top + float(slot) * (tabH + 8 * s)));
            ImGui::BeginDisabled(asking);
            if (theme::Tab(TabName(t), s_tab == t, ImVec2(tabW, tabH), IconOfTab(t)) && s_tab != t)
            {
                s_tab = t;
                s_licenses = false;
                s_sub = Sub::None;
                s_capture = -1;
                s_colourSlot = 0;
                s_resetScroll = true;
                theme::StopGlide();
            }
            ImGui::EndDisabled();
            if (s_tabDirty[t])
            {
                // A changed tab's dot: something there waits for SAVE.
                const ImVec2 c(wa.x + tabW - 16 * s, top + float(slot) * (tabH + 8 * s) + 12 * s);
                d->AddCircleFilled(c, 7 * s, Alpha(pal::NEON, 0.25f), 16);
                d->AddCircleFilled(c, 4 * s, pal::NEON_CORE, 16);
            }
        }

        // The rows, in a child a finger drags.
        const float helpH = 52 * s;
        const ImVec2 la(wa.x + tabW + 18 * s, top), lb(wb.x, wb.y - helpH - 8 * s);
        Plate(d, ImVec2(la.x - 8 * s, la.y - 8 * s), ImVec2(lb.x, lb.y + 8 * s), 18 * s, false, 0.9f);
        ImGui::SetCursorScreenPos(ImVec2(la.x + 6 * s, la.y));
        ResetFocusHelp();
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8 * s, 6 * s));
        ImGui::BeginChild("##rows", ImVec2(lb.x - la.x - 16 * s, lb.y - la.y), ImGuiChildFlags_None,
            ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar);
        // A finger moves the list as an Android list (theme::DragScroll: past the slop, up or down; a flick glides; a
        // touch on a gliding list only stops it); the rows take only a clean tap (theme: Tapped).
        ImGui::BeginDisabled(asking);
        theme::DragScroll(!asking);
        if (s_resetScroll)
        {
            ImGui::SetScrollY(0.0f);
            s_resetScroll = false;
        }
        if (s_pendingScroll >= 0.0f)
        {
            ImGui::SetScrollY(s_pendingScroll * s);
            s_pendingScroll = -1.0f;
        }
        if (s_licenses)
        {
            ImGui::PushFont(nullptr, TextSize(14));
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(kText));
            ImGui::TextWrapped("%s", s_licenseText.c_str());
            ImGui::PopStyleColor();
            ImGui::PopFont();
        }
        else if (s_colourSlot > 0 && s_tab == kGraphics)
            ColourPresetPage();
        else
            switch (s_tab)
            {
            case kGraphics: TabGraphics(); break;
            case kPerformance: TabPerformance(); break;
            case kTouch: TabTouch(); break;
            case kController: TabController(); break;
            case kSound: TabSound(); break;
            case kSystem: TabSystem(); break;
            case kMods: mods::TabRows(); break;
            default: TabAbout(); break;
            }
        ImGui::Dummy(ImVec2(1, 20 * s));
        // A thin scroll gauge on the right.
        const float maxY = ImGui::GetScrollMaxY();
        if (maxY > 0)
        {
            const ImVec2 ca = ImGui::GetWindowPos(), cs = ImGui::GetWindowSize();
            const float frac = cs.y / (cs.y + maxY), pos = ImGui::GetScrollY() / maxY;
            const float h = std::max(30 * s, cs.y * frac), y = ca.y + (cs.y - h) * pos;
            ImDrawList* cd = ImGui::GetWindowDrawList();
            cd->AddLine(ImVec2(ca.x + cs.x - 2 * s, ca.y), ImVec2(ca.x + cs.x - 2 * s, ca.y + cs.y), Alpha(pal::LINE, 0.8f), 1.0f * s);
            NeonLine(cd, ImVec2(ca.x + cs.x - 2 * s, y), ImVec2(ca.x + cs.x - 2 * s, y + h), pal::NEON, 3.0f * s, 0.85f);
        }
        ImGui::EndDisabled();
        ImGui::EndChild();
        ImGui::PopStyleVar();
        // A change this frame marks the tab it was made in.
        {
            const std::array<double, settings::kCount> stored = StoredValues();
            if (!(P() == s_prevPrefs) || stored != s_prevStored)
            {
                if (Pending() && !s_licenses)
                    s_tabDirty[s_tab] = true;
                s_prevPrefs = P();
                s_prevStored = stored;
            }
        }

        // The focused row's help, and a controller's hints.
        const ImVec2 ha(la.x - 8 * s, wb.y - helpH), hb(wb.x, wb.y);
        Slant(d, ha, hb, 14 * s, Alpha(pal::WELL, 0.9f), Alpha(pal::LINE, 1.0f), 1.0f * s);
        NeonLine(d, ImVec2(ha.x + 14 * s, ha.y), ImVec2(ha.x + 120 * s, ha.y), pal::NEON, 1.6f * s);
        {
            const ImVec2 c(ha.x + 30 * s, (ha.y + hb.y) * 0.5f);
            const ImVec2 dm[4] = { ImVec2(c.x - 6 * s, c.y), ImVec2(c.x, c.y - 6 * s), ImVec2(c.x + 6 * s, c.y), ImVec2(c.x, c.y + 6 * s) };
            d->AddPolyline(dm, 4, pal::NEON, ImDrawFlags_Closed, 1.5f * s);
            d->AddCircleFilled(c, 1.8f * s, pal::NEON);
        }
        float hintsW = 0.0f;
        if (PadNav())
        {
            const char* hints[3][2] = { { "A", L("ELEGIR", "SELECT") }, { "B", L("CERRAR", "CLOSE") }, { "<>", L("CAMBIAR", "CHANGE") } };
            float w = 0.0f;
            for (const auto& h : hints)
                w += 2 * 10 * s + 6 * s + HudExtent(13, h[1], 0.1f).x + 16 * s;
            float x = hb.x - w - 12 * s;
            for (const auto& h : hints)
                x += PadHint(d, ImVec2(x, (ha.y + hb.y) * 0.5f - 10 * s), h[0], h[1]);
            hintsW = w + 20 * s;
        }
        const char* help = FocusedHelp();
        if (!help || !*help)
            help = L("Tocá una opción (o elegila con el mando) para ver acá qué hace.", "Touch an option (or pick it with a controller) to see here what it does.");
        if (help && *help)
        {
            ImGui::SetCursorScreenPos(ImVec2(ha.x + 48 * s, ha.y + 6 * s));
            ImGui::PushTextWrapPos(hb.x - 20 * s - hintsW);
            ImGui::PushFont(nullptr, TextSize(15));
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(kTextDim));
            ImGui::TextUnformatted(help);
            ImGui::PopStyleColor();
            ImGui::PopFont();
            ImGui::PopTextWrapPos();
        }
        ImGui::End();
        // A picture picked for the touch buttons (Touch > Button images): copied in, a toast says.
        pics::PollAdded();
        if (s_capture >= 0 && !s_ask)
            DrawKeyCapture();
        if (s_ask)
        {
            // The question over the menu, dimmed: save the changes? (SAVE / DISCARD / KEEP EDITING); restart or exit the
            // game? (with the unsaved changes saved first, if wanted); a change saved that applies at the next start
            // (RESTART NOW / LATER).
            ImGui::SetNextWindowPos(ImVec2(0, 0));
            ImGui::SetNextWindowSize(io.DisplaySize);
            ImGui::SetNextWindowFocus();
            ImGui::Begin("##port_menu_ask", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
            d = ImGui::GetWindowDrawList();
            d->AddRectFilled(ImVec2(0, 0), io.DisplaySize, Alpha(pal::VOID_, 0.72f));
            const bool unsaved = Pending();
            const std::vector<std::string> later = RestartChanges();
            const char* careful = L(" Guardá tu carrera en el juego antes: lo que no guardaste ahí se pierde.",
                " Save your career in the game first: what you didn't save there is lost.");
            std::string title, text;
            switch (s_askKind)
            {
            case Ask::Changes:
                title = L("¿GUARDAR CAMBIOS?", "SAVE CHANGES?");
                text = L("Hay cambios sin guardar. Guardar los escribe; Descartar vuelve a como estaba.",
                    "There are unsaved changes. Save writes them; Discard puts things back as they were.");
                break;
            case Ask::Restart:
                title = L("¿REINICIAR EL JUEGO?", "RESTART THE GAME?");
                text = std::string(L("El juego se cierra y vuelve a abrir.", "The game closes and opens again.")) + careful;
                if (unsaved)
                    text += L(" Tus cambios de los ajustes se guardan antes.", " Your changes to the settings are saved first.");
                if (!later.empty())
                    text += std::string(L("\nSe aplica al reiniciar: ", "\nApplies at the restart: ")) + Joined(later) + ".";
                break;
            case Ask::Exit:
                title = L("¿SALIR DEL JUEGO?", "EXIT THE GAME?");
                text = std::string(L("El juego y la app se cierran.", "The game and the app close.")) + careful;
                if (unsaved)
                    text += L(" Hay cambios de los ajustes sin guardar.", " There are unsaved changes to the settings.");
                break;
            case Ask::RestartNow:
                title = L("SE APLICA AL REINICIAR", "APPLIES AT THE RESTART");
                text = std::string(later.size() > 1 ? L("Estos ajustes se aplican al reiniciar el juego: ", "These settings apply when the game restarts: ")
                                                     : L("Este ajuste se aplica al reiniciar el juego: ", "This setting applies when the game restarts: ")) +
                    Joined(later) + L(". ¿Reiniciar ahora?", ". Restart now?") + careful +
                    L(" Después: se aplica la próxima vez que abras el juego.", " Later: it applies the next time you open the game.");
                break;
            }
            // The buttons: {label, main}, then what each does.
            struct Choice2
            {
                const char* label;
                bool main;
                int what;  // 0 cancel, 1 save, 2 discard, 3 restart, 4 save and restart, 5 exit, 6 save and exit
            };
            std::vector<Choice2> buttons;
            switch (s_askKind)
            {
            case Ask::Changes:
                buttons = { { L("GUARDAR##asksave", "SAVE##asksave"), true, 1 }, { L("DESCARTAR##askdiscard", "DISCARD##askdiscard"), false, 2 },
                    { L("SEGUIR EDITANDO##askback", "KEEP EDITING##askback"), false, 0 } };
                break;
            case Ask::Restart:
                if (unsaved)
                    buttons = { { L("GUARDAR Y REINICIAR##askrs", "SAVE AND RESTART##askrs"), true, 4 } };
                else
                    buttons = { { L("REINICIAR##askr", "RESTART##askr"), true, 3 } };
                buttons.push_back({ L("CANCELAR##askc", "CANCEL##askc"), false, 0 });
                break;
            case Ask::Exit:
                if (unsaved)
                    buttons = { { L("GUARDAR Y SALIR##askes", "SAVE AND EXIT##askes"), true, 6 },
                        { L("SALIR SIN GUARDAR##aske", "EXIT WITHOUT SAVING##aske"), false, 5 } };
                else
                    buttons = { { L("SALIR##aske", "EXIT##aske"), true, 5 } };
                buttons.push_back({ L("CANCELAR##askc", "CANCEL##askc"), false, 0 });
                break;
            case Ask::RestartNow:
                buttons = { { L("REINICIAR AHORA##askrn", "RESTART NOW##askrn"), true, 3 }, { L("DESPUÉS##askl", "LATER##askl"), false, 0 } };
                break;
            }
            const float pw = std::min(buttons.size() > 2 ? 700 * s : 620 * s, io.DisplaySize.x - 40 * s);
            ImGui::PushFont(nullptr, TextSize(16));
            const float textH = ImGui::CalcTextSize(text.c_str(), nullptr, false, pw - 56 * s).y;
            ImGui::PopFont();
            const float bh = 52 * s, ph = std::max(236 * s, 78 * s + textH + 26 * s + bh + 22 * s);
            const ImVec2 pa((io.DisplaySize.x - pw) * 0.5f, (io.DisplaySize.y - ph) * 0.5f), pb(pa.x + pw, pa.y + ph);
            Plate(d, pa, pb, 18 * s, true, 0.97f);
            Hud(d, ImVec2(pa.x + 28 * s, pa.y + 22 * s), 22, s_askKind == Ask::RestartNow ? kAmber : kText, title.c_str(), 0.6f, 0.1f);
            NeonLine(d, ImVec2(pa.x + 28 * s, pa.y + 62 * s), ImVec2(pa.x + 200 * s, pa.y + 62 * s), pal::NEON, 1.6f * s);
            ImGui::SetCursorScreenPos(ImVec2(pa.x + 28 * s, pa.y + 78 * s));
            ImGui::PushTextWrapPos(pb.x - 28 * s);
            ImGui::PushFont(nullptr, TextSize(16));
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(kText));
            ImGui::TextUnformatted(text.c_str());
            ImGui::PopStyleColor();
            ImGui::PopFont();
            ImGui::PopTextWrapPos();
            const int n = int(buttons.size());
            const float bw = (pw - 56 * s - float(n - 1) * 12 * s) / float(n), by = pb.y - bh - 22 * s;
            int chosen = -1;
            for (int i = 0; i < n; i++)
            {
                ImGui::SetCursorScreenPos(ImVec2(pa.x + 28 * s + float(i) * (bw + 12 * s), by));
                if (Button(buttons[i].label, ImVec2(bw, bh), buttons[i].main, true, n > 2 ? 15.0f : 17.0f))
                    chosen = buttons[i].what;
            }
            if (chosen < 0 && (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight) || ImGui::IsKeyPressed(ImGuiKey_Escape)))
                chosen = 0;
            const Ask kind = s_askKind;
            switch (chosen)
            {
            case 0: AskCancel(); break;
            case 1:
                if (SaveChanges())
                    s_askProceed = true;  // (the question about the restart first; Later goes on)
                else
                    Proceed(s_askThen);
                break;
            case 2:
                DiscardChanges();
                Proceed(s_askThen);
                break;
            case 3:
                s_ask = false;
                RestartNow();
                break;
            case 4:
                SaveChanges();
                s_ask = false;
                RestartNow();
                break;
            case 5:
                if (unsaved)
                    DiscardChanges();
                s_ask = false;
                ExitNow();
                break;
            case 6:
                SaveChanges();
                s_ask = false;
                ExitNow();
                break;
            default: break;
            }
            if (chosen >= 0)
                fprintf(stderr, "[menu]   question %d: answer %d\n", int(kind), chosen);
            ImGui::End();
        }
        if (s_reset.on)
        {
            // Reset this section / this page? Over the menu, dimmed: RESET / CANCEL.
            ImGui::SetNextWindowPos(ImVec2(0, 0));
            ImGui::SetNextWindowSize(io.DisplaySize);
            ImGui::SetNextWindowFocus();
            ImGui::Begin("##port_menu_reset", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
            d = ImGui::GetWindowDrawList();
            d->AddRectFilled(ImVec2(0, 0), io.DisplaySize, Alpha(pal::VOID_, 0.72f));
            const float pw = std::min(620 * s, io.DisplaySize.x - 40 * s), ph = 236 * s;
            const ImVec2 pa((io.DisplaySize.x - pw) * 0.5f, (io.DisplaySize.y - ph) * 0.5f), pb(pa.x + pw, pa.y + ph);
            Plate(d, pa, pb, 18 * s, true, 0.97f);
            const bool page = s_reset.block < 0;
            Hud(d, ImVec2(pa.x + 28 * s, pa.y + 22 * s), 22, kText, page ? L("¿RESTABLECER ESTA PÁGINA?", "RESET THIS PAGE?")
                                                                          : L("¿RESTABLECER ESTA SECCIÓN?", "RESET THIS SECTION?"), 0.6f, 0.1f);
            NeonLine(d, ImVec2(pa.x + 28 * s, pa.y + 62 * s), ImVec2(pa.x + 200 * s, pa.y + 62 * s), pal::NEON, 1.6f * s);
            ImGui::SetCursorScreenPos(ImVec2(pa.x + 28 * s, pa.y + 78 * s));
            ImGui::PushTextWrapPos(pb.x - 28 * s);
            ImGui::PushFont(nullptr, TextSize(16));
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(kText));
            ImGui::TextUnformatted(page ? L("Las opciones de esta página vuelven a como vienen en este teléfono. Nada se escribe hasta que toques GUARDAR.",
                                            "This page's options go back as they come on this phone. Nothing is written until you tap SAVE.")
                                        : L("Las opciones de esta sección vuelven a como vienen en este teléfono. Nada se escribe hasta que toques GUARDAR.",
                                            "This section's options go back as they come on this phone. Nothing is written until you tap SAVE."));
            ImGui::PopStyleColor();
            ImGui::PopFont();
            ImGui::PopTextWrapPos();
            const float bw = (pw - 56 * s - 12 * s) / 2.0f, bh = 52 * s, by = pb.y - bh - 22 * s;
            ImGui::SetCursorScreenPos(ImVec2(pa.x + 28 * s, by));
            if (Button(L("RESTABLECER##resetyes", "RESET##resetyes"), ImVec2(bw, bh), true))
            {
                ResetBlock(s_reset.tab, s_reset.block);
                s_reset.on = false;
                ui::Toast(L("Restablecido: tocá GUARDAR para conservarlo", "Reset: tap SAVE to keep it"), 2.5);
            }
            ImGui::SetCursorScreenPos(ImVec2(pa.x + 28 * s + bw + 12 * s, by));
            if (Button(L("CANCELAR##resetno", "CANCEL##resetno"), ImVec2(bw, bh), false) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight) ||
                ImGui::IsKeyPressed(ImGuiKey_Escape))
                s_reset.on = false;
            ImGui::End();
        }
        ImGui::PopStyleVar(2);
        ImGui::PopStyleColor();
    }
}
#endif
