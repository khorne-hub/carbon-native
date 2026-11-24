// SPDX-License-Identifier: GPL-3.0-or-later
// nfsc-android: our settings menu (port.h DrawMenu), in place of the runtime's
// window on Android. Tabs down the left as slanted plates, the rows of the
// picked tab in a list a finger drags, the focused row's help along the bottom,
// Close at the top right. The runtime's own options are set through
// user/settings.h (saved to settings.toml when the menu closes); ours go to
// nfsc-port.ini.
#ifdef __ANDROID__
#include "port.h"
#include "port_fps.h"
#include "port_jni.h"
#include "port_menu.h"
#include "port_settings.h"
#include "port_theme.h"
#include "port_touch.h"

#include <report/report.h>
#include <ui/ui.h>
#include <user/settings.h>

#include <SDL3/SDL.h>
#include <imgui.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace port
{
    namespace
    {
        using namespace port::theme;
        using settings::Id;

        enum TabId { kGraphics, kPerformance, kTouch, kController, kSound, kSystem, kAbout, kTabs };
        int s_tab = kGraphics;
        bool s_licenses = false;
        std::string s_licenseText;
        float s_scrollY = 0;
        bool s_dragging = false;
        bool s_resetScroll = false;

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
            default: return L("CRÉDITOS", "CREDITS");
            }
        }

        // Spanish for the runtime's option labels and enum entries we show.
        const char* Es(const char* en)
        {
            static const std::map<std::string, const char*> es = {
                { "Internal Resolution", "Resolución interna" }, { "Upscaling", "Escalado" }, { "Scaling", "Escalado" },
                { "Sharpening", "Nitidez (FSR)" }, { "Anti-Aliasing", "Antialiasing" }, { "Anisotropic Filtering", "Filtrado anisotrópico" },
                { "Anisotropy", "Filtrado anisotrópico" }, { "Mipmaps", "Mipmaps" }, { "Shadow Resolution", "Resolución de sombras" },
                { "Aspect Ratio", "Relación de aspecto" }, { "Brightness", "Brillo" }, { "Display Gamma", "Gamma de la 360" },
                { "Cooler Colors", "Colores más fríos" }, { "V-Sync", "Sincronía vertical (V-Sync)" }, { "VSync", "Sincronía vertical (V-Sync)" },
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
            case Id::Anisotropy: return "Nitidez de las texturas del piso a lo lejos. Auto: 4x en GPU integradas.";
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

        std::string HelpFor(Id id)
        {
            const settings::Option& o = settings::Info(id);
            const char* es = P().lang == Lang::Es ? EsHelp(id) : nullptr;
            std::string h = es ? es : o.description ? o.description : "";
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
                const char* fmt = percent ? "%.0f%%" : o.type == settings::Type::Int ? "%.0f" : "%.2f";
                float shown = percent ? v * 100.0f : v;
                const float mn = float(percent ? o.min * 100 : o.min), mx = float(percent ? o.max * 100 : o.max);
                const float st = float(percent ? o.step * 100 : o.step);
                if (Slider(label, &shown, mn, mx, st > 0 ? st : (mx - mn) / 20.0f, fmt, help[int(id)].c_str()))
                    settings::Set(id, percent ? shown / 100.0 : shown);
                break;
            }
            default:
                break;
            }
            ImGui::PopID();
        }

        void Phase2Row(const char* es, const char* en)
        {
            ImGui::BeginDisabled();
            ActionRow(L(es, en), L("con el juego", "needs the game"),
                L("El runtime todavía no lo expone: se agrega cuando esté el juego (fase 2).", "The runtime doesn't expose it yet: added once the game is here (phase 2)."));
            ImGui::EndDisabled();
        }

        void TabGraphics()
        {
            Section(L("IMAGEN", "PICTURE"));
            SbRow(Id::InternalResolution);
            SbRow(Id::Scaling);
            SbRow(Id::Sharpening);
            SbRow(Id::AntiAliasing);
            SbRow(Id::AspectRatio);
            Section(L("TEXTURAS Y SOMBRAS", "TEXTURES AND SHADOWS"));
            SbRow(Id::Anisotropy);
            SbRow(Id::Mipmaps);
            SbRow(Id::ShadowResolution);
            Phase2Row("Calidad de reflejos", "Reflection quality");
            Phase2Row("Desenfoque de movimiento", "Motion blur");
            Section(L("COLOR", "COLOUR"));
            SbRow(Id::Brightness);
            SbRow(Id::DisplayGamma);
            SbRow(Id::CoolerColors);
        }

        void TabPerformance()
        {
            Section(L("CUADROS POR SEGUNDO", "FRAME RATE"));
            static const int values[] = { -1, 30, 60, 90, 120, 144, 0 };
            static const char* names[] = { "Auto (30 si calienta)", "30", "60", "90", "120", "144", "Sin tope" };
            static const char* namesEn[] = { "Auto (30 when hot)", "30", "60", "90", "120", "144", "No cap" };
            int cur = 2;
            for (int i = 0; i < 7; i++)
                if (values[i] == P().fps)
                    cur = i;
            static std::string help;
            help = std::string(L("El juego corre su mundo a 60 pasos por segundo. Por encima de 60 se pide esa frecuencia a la pantalla y "
                                 "se dibujan cuadros intermedios (movimiento suave: 120 en una pantalla de 120 Hz; se aplica al reiniciar; "
                                 "conectado con el juego en la fase 2). Pantalla: ",
                                 "The game runs its world at 60 steps a second. Above 60 the display is asked for that rate and pictures in "
                                 "between are drawn (smooth motion: 120 on a 120 Hz screen; applies at the next start; connected with the "
                                 "game in phase 2). Display: ")) + jni::RefreshRates() + " Hz.";
            if (Choice(L("FPS objetivo", "Target FPS"), &cur, P().lang == Lang::Es ? names : namesEn, 7, help.c_str()))
            {
                P().fps = values[cur];
                fps::Apply();
            }
            SbRow(Id::VSync);
            SbRow(Id::PerformanceOverlay);
            Section(L("TELÉFONO", "PHONE"));
            if (Toggle(L("Rendimiento sostenido", "Sustained performance"), &P().sustained,
                    L("Frecuencias estables que el teléfono puede mantener sin calentarse (algo menos de pico).",
                      "Steady clocks the phone can hold without overheating (a little less peak).")))
                fps::Apply();
            if (Toggle(L("Pantalla siempre encendida", "Keep the screen on"), &P().keepOn,
                    L("La pantalla no se apaga mientras la app está al frente.", "The screen doesn't turn off while the app is in front.")))
                fps::Apply();
            Section(L("MOTOR", "ENGINE"));
            SbRow(Id::AsyncShaders);
            Note(L("Mali sin texturas BC: se decodifican a RGBA8 al cargarlas (más memoria). Los Adreno las usan directo.",
                   "Mali without BC textures: decoded to RGBA8 as they load (more memory). Adreno uses them as they are."));
        }

        void TabTouch()
        {
            Section(L("CONTROLES EN PANTALLA", "ON-SCREEN CONTROLS"));
            Toggle(L("Controles táctiles", "Touch controls"), &P().touch, L("Volante, pedales y botones sobre el juego.", "Wheel, pedals and buttons over the game."));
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
            Toggle(L("Pedales analógicos", "Analog pedals"), &P().analogPedals,
                L("Cuanto más arriba en el pedal, más fuerte. Apagado: a fondo siempre.", "The higher on the pedal, the harder. Off: always full."));
            Slider(L("Opacidad", "Opacity"), &P().opacity, 0.1f, 1.0f, 0.05f, "%.2f", nullptr);
            Toggle(L("Vibrar al tocar", "Vibrate on touch"), &P().haptics, nullptr);
            Toggle(L("Ocultar con mando", "Hide with a controller"), &P().hideWithPad,
                L("Se esconden mientras usás un mando; vuelven al tocar la pantalla.", "Hidden while a controller is used; back on a touch."));
            if (ActionRow(L("Editar controles", "Edit controls"), L("Abrir editor", "Open editor"),
                    L("Mover, agrandar, cambiar la opacidad, ocultar, perfiles, exportar e importar.", "Move, resize, fade, hide, profiles, export and import.")))
            {
                if (MenuInModal())
                    MenuInModal(false);
                else
                    ui::CloseSettings();
                touch::BeginEdit();
            }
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
        }

        void TabController()
        {
            Section(L("STICKS Y GATILLOS", "STICKS AND TRIGGERS"));
            SbRow(Id::StickDeadzone);
            SbRow(Id::TriggerDeadzone);
            SbRow(Id::Vibration);
            Section(L("MAPEO (QUÉ BOTÓN FÍSICO HACE CADA UNO)", "MAPPING (WHICH PHYSICAL BUTTON DOES EACH)"));
            static const char* names[kPadButtons] = { "A", "B", "X", "Y", "Back", "Guide", "Start", "LS", "RS", "LB", "RB",
                "D-pad ↑", "D-pad ↓", "D-pad ←", "D-pad →" };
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
        }

        void TabSound()
        {
            Section(L("AUDIO", "AUDIO"));
            SbRow(Id::MasterVolume);
            SbRow(Id::Mute);
            SbRow(Id::MuteInBackground);
            Phase2Row("Música / efectos / voces", "Music / effects / speech");
            Note(L("El volumen de música y efectos por separado está en las opciones de audio del propio juego.",
                   "Music and effects volumes are in the game's own audio options."));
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
            static std::string dir;
            dir = GameDir().string();
            ActionRow(L("Carpeta del juego", "Game folder"), L("Ver", "Show"), dir.c_str());
            if (ActionRow(L("Verificar archivos del juego", "Verify the game's files"), L("Verificar", "Verify"),
                    L("Compara los 78 archivos con el disco conocido (SHA-256).", "Checks the 78 files against the known disc (SHA-256).")))
                menu::StartVerify();
            Section(L("REGISTRO", "LOG"));
            if (ActionRow(L("Compartir registro", "Share the log"), L("Compartir", "Share"),
                    L("El registro de esta sesión, para un reporte de error.", "This session's log, for a bug report.")))
            {
                report::FlushLog();
                const std::string log = LatestLog();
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
            static const int kept[] = { 3, 5, 10, 20 };
            static const char* keptNames[] = { "3", "5", "10", "20" };
            int k = 2;
            for (int i = 0; i < 4; i++)
                if (kept[i] == P().logsKept)
                    k = i;
            if (Choice(L("Registros guardados", "Logs kept"), &k, keptNames, 4, nullptr))
                P().logsKept = kept[k];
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
                for (int i = 0; i < kPadButtons; i++)
                    P().padMap[i] = int8_t(i);
                fps::Apply();
            }
        }

        void TabAbout()
        {
            Section(L("NFS CARBON PARA ANDROID", "NFS CARBON FOR ANDROID"));
            Note(L("Port nativo para Android sobre SpeedBreaker: Carbon (recompilación estática del juego de Xbox 360). "
                   "Se necesita tu propio disco: la app no trae nada del juego.",
                   "A native Android port on SpeedBreaker: Carbon (a static recompilation of the Xbox 360 game). "
                   "Your own disc is needed: the app carries nothing of the game."), kText);
            Section(L("CRÉDITOS", "CREDITS"));
            Note("SpeedBreaker: Carbon / SpeedBreaker — The SpeedBreaker Project (GPL-3.0-or-later)\n"
                 "UnleashedRecomp, XenonRecomp, XenosRecomp — hedge-dev\n"
                 "Xenia — the Xenia project (BSD-3)\n"
                 "FFmpeg (XMA) — LGPL-2.1, SDL3 — zlib, Dear ImGui — MIT, glslang — BSD/Apache\n"
                 "Android port — khorne-hub; tabarong (oliveaglien), Klark231", kText);
            if (ActionRow(L("Licencias (GPL-3.0 y terceros)", "Licences (GPL-3.0 and third parties)"), L("Leer", "Read")))
            {
                s_licenses = true;
                s_licenseText.clear();
                for (const char* name : { "COPYING", "THIRD_PARTY_NOTICES.md" })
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
            Note(L("Este programa es software libre: GPL-3.0-or-later. El código fuente acompaña a cada versión publicada.",
                   "This program is free software: GPL-3.0-or-later. The source comes with every published version."));
        }
    }

    void MenuOpened()
    {
        s_licenses = false;
        touch::ReleaseAll();
        ResetFocusHelp();
    }

    void DrawMenu()
    {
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
        ImGui::PushItemWidth(wb.x - wa.x - 180 * s);
        ImGui::BeginChild("##hdr", ImVec2(wb.x - wa.x - 170 * s, 78 * s), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoBackground);
        Header(L("AJUSTES", "SETTINGS"), L("NFS Carbon · port Android", "NFS Carbon · Android port"));
        ImGui::EndChild();
        ImGui::PopItemWidth();
        ImGui::EndGroup();
        ImGui::SetCursorScreenPos(ImVec2(wb.x - 156 * s, wa.y + 10 * s));
        if (Button(L("CERRAR##close", "CLOSE##close"), ImVec2(156 * s, 50 * s), true) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight) ||
            ImGui::IsKeyPressed(ImGuiKey_Escape))
        {
            if (s_licenses)
                s_licenses = false;
            else
            {
                SavePrefs();
                if (MenuInModal())
                    MenuInModal(false);
                else
                    ui::CloseSettings();
            }
        }

        // Tabs.
        const float top = wa.y + 88 * s, tabW = std::clamp((wb.x - wa.x) * 0.22f, 150 * s, 250 * s), tabH = 50 * s;
        for (int t = 0; t < kTabs; t++)
        {
            ImGui::SetCursorScreenPos(ImVec2(wa.x, top + float(t) * (tabH + 8 * s)));
            if (theme::Tab(TabName(t), s_tab == t, ImVec2(tabW, tabH)) && s_tab != t)
            {
                s_tab = t;
                s_licenses = false;
                s_resetScroll = true;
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
        // Drag to scroll (a finger's mouse): past a few points of travel.
        if (ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 12 * s))
        {
            ImGui::SetScrollY(ImGui::GetScrollY() - io.MouseDelta.y);
            s_dragging = true;
        }
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
            s_dragging = false;
        if (s_resetScroll)
        {
            ImGui::SetScrollY(0.0f);
            s_resetScroll = false;
        }
        if (s_licenses)
        {
            ImGui::PushFont(nullptr, TextSize(14));
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(kText));
            ImGui::TextWrapped("%s", s_licenseText.c_str());
            ImGui::PopStyleColor();
            ImGui::PopFont();
        }
        else
            switch (s_tab)
            {
            case kGraphics: TabGraphics(); break;
            case kPerformance: TabPerformance(); break;
            case kTouch: TabTouch(); break;
            case kController: TabController(); break;
            case kSound: TabSound(); break;
            case kSystem: TabSystem(); break;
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
            ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(ca.x + cs.x - 4 * s, y), ImVec2(ca.x + cs.x, y + h), Alpha(kNeon, 0.7f));
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();

        // The focused row's help.
        const ImVec2 ha(la.x - 8 * s, wb.y - helpH), hb(wb.x, wb.y);
        Slant(d, ha, hb, 14 * s, IM_COL32(0, 0, 0, 150), Alpha(kSteel, 0.6f), 1.0f);
        const char* help = FocusedHelp();
        if (help && *help)
        {
            ImGui::SetCursorScreenPos(ImVec2(ha.x + 24 * s, ha.y + 6 * s));
            ImGui::PushTextWrapPos(hb.x - 20 * s);
            ImGui::PushFont(nullptr, TextSize(15));
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(kTextDim));
            ImGui::TextUnformatted(help);
            ImGui::PopStyleColor();
            ImGui::PopFont();
            ImGui::PopTextWrapPos();
        }
        ImGui::End();
        ImGui::PopStyleVar(2);
        ImGui::PopStyleColor();
    }
}
#endif
