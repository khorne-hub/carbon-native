// SPDX-License-Identifier: GPL-3.0-or-later
// nfsc-android: Settings > Graphics > GPU driver (port_driver.h).
#ifdef __ANDROID__
#include "port_driver.h"
#include "port_jni.h"
#include "port_settings.h"
#include "port_theme.h"

#include <video/gpu_driver.h>

#include <SDL3/SDL_system.h>
#include <imgui.h>
#include <jni.h>

#include <chrono>
#include <cstdio>
#include <string>
#include <vector>

namespace port::menu
{
    namespace
    {
        using namespace port::theme;

        std::vector<video::driver::Installed> s_list;
        int s_drawnAt = -100;  // the ImGui frame the rows were last drawn on (not the last one: read the list again)
        std::string s_note;    // what the last import or removal came to
        bool s_noteBad = false, s_failureTold = false, s_picking = false;
        std::string s_armed;   // Remove's first tap: the folder it will remove at a second one, until s_armedUntil
        std::chrono::steady_clock::time_point s_armedUntil{};

        // Why an import did not install anything (DriverImport.java's codes).
        std::string ImportError(const std::string& code, const std::string& detail)
        {
            std::string why = code == "no_library" ? L("El .zip no trae ninguna librería de driver (.so).", "The .zip has no driver library (.so) in it.")
                : code == "not_arm64" ? L("Su librería no es para este teléfono (ARM de 64 bits).", "Its library is not for this phone (64-bit ARM).")
                : code == "too_large" ? L("El .zip es demasiado grande para un driver.", "The .zip is too large for a driver.")
                                      : L("No se pudo leer el archivo como el .zip de un driver.", "The file could not be read as a driver's .zip.");
            if (code == "unreadable" && !detail.empty())
                why += " (" + detail + ")";
            return std::string(L("No se instaló: ", "Not installed: ")) + why;
        }

        // An import that came back from the picker (NfscActivity -> DriverImport.java -> nativePicked): the driver
        // installed is chosen, for SAVE.
        void TakeImport()
        {
            jni::Picked p;
            if (!jni::TakePicked(jni::Pick::Driver, p))
                return;
            s_picking = false;
            s_list = video::driver::List();
            if (p.error.empty() && p.path.empty())
                return;  // (nothing chosen)
            s_noteBad = !p.error.empty();
            if (s_noteBad)
            {
                const size_t colon = p.error.find(':');
                s_note = ImportError(p.error.substr(0, colon), colon == std::string::npos ? "" : p.error.substr(colon + 1));
                fprintf(stderr, "[gpu driver] import failed: %s\n", p.error.c_str());
                return;
            }
            char text[320];
            snprintf(text, sizeof(text), L("Instalado: %s. Quedó elegido: guardá y reiniciá el juego.", "Installed: %s. It is chosen: save, then restart the game."),
                p.name.c_str());
            s_note = text;
            P().gpuDriver = p.path;
            fprintf(stderr, "[gpu driver] %s installed in files/gpu_drivers/%s\n", p.name.c_str(), p.path.c_str());
        }
    }

    bool DriverRows()
    {
        const int frame = ImGui::GetFrameCount();
        if (frame - s_drawnAt > 1)
            s_list = video::driver::List();  // (the menu or the tab just opened)
        s_drawnAt = frame;
        TakeImport();
        const video::driver::Status st = video::driver::GetStatus();
        bool restart = false;

        Section(L("DRIVER DE LA GPU", "GPU DRIVER"));
        Note(L("Un driver que no es el del sistema puede cerrar el juego, dibujar mal o no arrancar. Es bajo tu responsabilidad; "
               "si no arranca, la app vuelve sola al del sistema.",
               "A driver that isn't the system's can close the game, draw wrong or not start. It's at your own risk; if it "
               "doesn't start, the app goes back to the system's by itself."),
            kAmber);
        if (!st.loader)
            Note(L("Esta versión de la app no trae el cargador de drivers: actualizá la app para usar un driver propio.",
                     "This version of the app has no driver loader: update the app to use a driver of your own."),
                kHot);

        // The choice: the system's, then each one installed (its folder in the options, from the next start).
        int selected = 0;
        std::vector<const char*> names = { L("Sistema", "System") };
        for (size_t i = 0; i < s_list.size(); i++)
        {
            names.push_back(s_list[i].name.c_str());
            if (s_list[i].folder == P().gpuDriver)
                selected = int(i) + 1;
        }
        ImGui::BeginDisabled(!st.loader && selected == 0);
        if (Choice(L("Driver", "Driver"), &selected, names.data(), int(names.size()),
                L("Bajo tu responsabilidad: un driver Vulkan propio para la GPU de este teléfono (Turnip para una Adreno, PanVK para "
                  "una Mali...), desde el próximo inicio. Sistema es el del teléfono. Un driver que falla al arrancar se deja solo, y "
                  "se usa el del sistema. Los reportes con un driver propio no se revisan: probá antes con Sistema.",
                  "At your own risk: a Vulkan driver of your own for this phone's GPU (Turnip for an Adreno, PanVK for a Mali...), "
                  "from the next start. System is the phone's own. A driver that fails at the start is given up by itself, and the "
                  "system's is used. Reports of a game with a driver of its own are not looked into: try it with System first.")))
        {
            P().gpuDriver = selected <= 0 || selected > int(s_list.size()) ? "" : s_list[selected - 1].folder;
            s_armed.clear();
        }
        ImGui::EndDisabled();
        if (selected > 0 && !s_list[selected - 1].about.empty())
            Note(s_list[selected - 1].about.c_str());

        // What runs now, as the driver calls itself.
        {
            std::string now = std::string(L("Funcionando ahora: ", "Running now: ")) +
                (st.running.empty() ? L("el del sistema", "the system's") : st.running);
            if (st.made)
                now += std::string(". ") + st.gpu + ", " + L("su driver: ", "its driver: ") + st.driver + ".";
            Note(now.c_str(), st.running.empty() ? kTextDim : kNeon);
        }
        if (!st.failed.empty())
        {
            // (told here: the next start doesn't say it again)
            char text[320];
            snprintf(text, sizeof(text), L("%s no funcionó: se usó el driver del sistema.", "%s did not work: the system's driver was used instead."),
                st.failed.c_str());
            Note(text, kHot);
            if (!s_failureTold)
            {
                video::driver::FailureSeen();
                s_failureTold = true;
            }
        }
        if (!s_note.empty())
            Note(s_note.c_str(), s_noteBad ? kHot : kNeon);
        else if (s_picking)
            Note(L("Elegí el .zip del driver en el selector de archivos.", "Pick the driver's .zip in the file picker."));

        // The driver chosen opens at a start.
        if (st.made && P().gpuDriver != st.runningFolder)
            restart = ActionRow(L("Reiniciar el juego", "Restart the game"), L("Reiniciar", "Restart"),
                L("El driver elegido se abre al iniciar el juego: esto cierra el juego y lo abre de nuevo (si hay cambios sin guardar, "
                  "pregunta antes). Lo que no guardaste dentro del juego se pierde.",
                  "The driver chosen opens when the game starts: this closes the game and opens it again (it asks first if "
                  "something isn't saved). What you didn't save in the game itself is lost."));

        ImGui::BeginDisabled(!st.loader);
        if (ActionRow(L("Importar un driver", "Import a driver"), L("Importar", "Import"),
                L("Agrega un driver desde un .zip con meta.json y su librería, el formato de los paquetes de drivers de los emuladores. "
                  "Se copia dentro de la app: después podés borrar el .zip.",
                  "Adds a driver from a .zip with meta.json and its library, the format of the emulators' driver packages. It is "
                  "copied into the app: the .zip can be deleted afterwards.")))
        {
            s_note.clear();
            s_picking = true;
            jni::PickFile(jni::Pick::Driver);
        }
        ImGui::EndDisabled();

        // Remove: the driver shown above, at a second tap.
        {
            const std::string folder = selected > 0 ? s_list[selected - 1].folder : "";
            const bool armed = !folder.empty() && s_armed == folder && std::chrono::steady_clock::now() < s_armedUntil;
            ImGui::BeginDisabled(folder.empty());
            if (ActionRow(L("Borrar el driver elegido", "Remove the driver chosen"), armed ? L("Confirmar", "Confirm") : L("Borrar", "Remove"),
                    L("Borra de la app el driver elegido arriba: tocá Borrar y después Confirmar. Se vuelve a elegir el del sistema.",
                      "Deletes the driver chosen above from the app: tap Remove, then Confirm. The system's is chosen again."),
                    true))
            {
                if (!armed)
                {
                    s_armed = folder;
                    s_armedUntil = std::chrono::steady_clock::now() + std::chrono::seconds(4);
                }
                else
                {
                    const std::string name = s_list[selected - 1].name;
                    s_armed.clear();
                    s_noteBad = !video::driver::Remove(folder);
                    char text[320];
                    snprintf(text, sizeof(text), s_noteBad ? L("No se pudo borrar %s.", "Could not remove %s.") : L("Borrado: %s.", "Removed: %s."),
                        name.c_str());
                    s_note = text;
                    if (P().gpuDriver == folder)
                        P().gpuDriver.clear();
                    s_list = video::driver::List();
                }
            }
            ImGui::EndDisabled();
        }
        return restart;
    }

    void RestartGame()
    {
        fprintf(stderr, "[port] restarting the game (Settings > Graphics > GPU driver)\n");
        JNIEnv* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
        jobject activity = static_cast<jobject>(SDL_GetAndroidActivity());
        if (!env || !activity)
            return;
        jclass cls = env->GetObjectClass(activity);
        if (jmethodID m = env->GetMethodID(cls, "restartGame", "()V"))
            env->CallVoidMethod(activity, m);
        if (env->ExceptionCheck())
            env->ExceptionClear();
        env->DeleteLocalRef(cls);
        env->DeleteLocalRef(activity);
    }
}
#endif
