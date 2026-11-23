// SPDX-License-Identifier: GPL-3.0-or-later
// nfsc-android: the "game missing" screen (port.h RunMissingGame) and the work
// behind it: importing the disc with the system's file picker (an ISO/XISO
// read in place through its descriptor, or a folder the app copies) and
// checking it with the runtime's installer (install/: the disc's manifest, 78
// files by SHA-256, default.xex first: the USA Collector's Edition,
// 922c7a1a...bec1815). Also Settings > System > Verify.
#ifdef __ANDROID__
#include "port.h"
#include "port_jni.h"
#include "port_menu.h"
#include "port_settings.h"
#include "port_theme.h"
#include "port_touch.h"

#include <install/disc_source.h>
#include <install/installer.h>
#include <install/manifest.h>
#include <ui/ui.h>

#include <imgui.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <format>
#include <mutex>
#include <thread>

namespace port
{
    namespace
    {
        using namespace port::theme;

        struct Work
        {
            std::atomic<bool> running{ false }, cancel{ false };
            std::atomic<float> fraction{ -1.0f };
            std::mutex mutex;
            std::string line;     // under way
            std::string result;   // the last result, for the screen
            bool ok = false;
            std::atomic<bool> installed{ false };  // the game is in GameDir() and checked
        } s_work;
        std::thread s_thread;
        bool s_preview = false;

        void SetLine(std::string text)
        {
            std::lock_guard lock(s_work.mutex);
            s_work.line = std::move(text);
        }

        void Finish(const install::Result& r, const char* what, bool installs)
        {
            std::lock_guard lock(s_work.mutex);
            s_work.ok = r.Ok();
            s_work.line.clear();
            if (r.Ok())
            {
                s_work.result = std::format("{}: {}", what, L("listo, los 78 archivos coinciden con el disco conocido", "done, all 78 files match the known disc"));
                if (installs)
                    s_work.installed = true;
            }
            else
                s_work.result = std::format("{}: {} ({}){}", what, r.message, install::ErrorName(r.error),
                    r.foundHash.empty() ? std::string() : std::string(" SHA-256 ") + r.foundHash);
            fprintf(stderr, "[port] %s\n", s_work.result.c_str());
            s_work.fraction = -1.0f;
            s_work.running = false;
        }

        install::ProgressCallback Progress()
        {
            return [](const install::Progress& p) {
                if (p.bytesTotal)
                    s_work.fraction = float(double(p.bytesDone) / double(p.bytesTotal));
                SetLine(std::format("{} {}/{} · {} / {} · {}",
                    p.phase == install::Progress::Phase::Copying ? L("Copiando", "Copying") : p.phase == install::Progress::Phase::Verifying ? L("Verificando", "Verifying")
                        : p.phase == install::Progress::Phase::Finalizing ? L("Terminando", "Finishing") : L("Revisando", "Checking"),
                    p.filesDone, p.filesTotal, install::FormatSize(p.bytesDone), install::FormatSize(p.bytesTotal), std::string(p.currentFile)));
            };
        }

        void Start(std::function<void()> job)
        {
            if (s_work.running.exchange(true))
                return;
            if (s_thread.joinable())
                s_thread.join();
            s_work.cancel = false;
            s_work.fraction = 0.0f;
            s_thread = std::thread(std::move(job));
        }

        // An ISO/XISO picked with SAF: read in place through its descriptor.
        void ImportIso(int fd, std::string name)
        {
            Start([fd, name] {
                const std::string path = "/proc/self/fd/" + std::to_string(fd);
                SetLine(std::format("{} {}", L("Abriendo", "Opening"), name));
                std::unique_ptr<install::DiscSource> source;
                install::Result r = install::OpenDiscSource(path, source);
                if (r.Ok())
                    r = install::CheckGameVersion(*source);
                if (r.Ok())
                    r = install::CheckSource(*source);
                if (r.Ok())
                    r = install::Install(*source, GameDir(), Progress(), &s_work.cancel);
                close(fd);
                Finish(r, L("Importar imagen", "Import image"), true);
            });
        }

        void VerifyFolder(const char* what, bool installs)
        {
            Start([what, installs] {
                SetLine(L("Abriendo la carpeta del juego", "Opening the game folder"));
                std::unique_ptr<install::DiscSource> source;
                install::Result r = install::OpenDiscSource(GameDir(), source);
                if (r.Ok())
                    r = install::CheckGameVersion(*source);
                if (r.Ok())
                    r = install::Verify(*source, Progress(), &s_work.cancel);
                Finish(r, what, installs);
            });
        }

        void Poll()
        {
            jni::Picked p;
            if (jni::TakePicked(jni::Pick::Iso, p))
            {
                if (p.fd >= 0)
                    ImportIso(p.fd, p.name);
                else if (!p.error.empty())
                {
                    std::lock_guard lock(s_work.mutex);
                    s_work.result = p.error;
                    s_work.ok = false;
                }
            }
            if (jni::TakePicked(jni::Pick::Folder, p))
            {
                if (p.error.empty())
                    VerifyFolder(L("Importar carpeta", "Import folder"), true);
                else
                {
                    std::lock_guard lock(s_work.mutex);
                    s_work.result = p.error;
                    s_work.ok = false;
                }
            }
        }

        void DrawPreview(bool& back)
        {
            // The controls live, with what the game would get.
            const float s = S();
            uint16_t buttons = 0;
            float lx = 0, ly = 0, rx = 0, ry = 0, lt = 0, rt = 0;
            touch::Merge(buttons, lx, ly, rx, ry, lt, rt);
            ImGui::SetNextWindowPos(ImVec2(ImGui::GetIO().DisplaySize.x * 0.45f, ImGui::GetIO().DisplaySize.y * 0.36f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
            ImGui::PushStyleColor(ImGuiCol_WindowBg, IM_COL32(0, 0, 0, 0));
            ImGui::Begin("##preview", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings);
            const ImVec2 a = ImGui::GetWindowPos();
            Plate(ImGui::GetWindowDrawList(), a, ImVec2(a.x + ImGui::GetWindowSize().x, a.y + ImGui::GetWindowSize().y), 10 * s, true, 0.9f);
            char line[160];
            snprintf(line, sizeof(line), "%s %+.2f   %s %.2f   %s %.2f   %s %04X", L("dirección", "steer"), lx, L("gas", "gas"), rt,
                L("freno", "brake"), lt, L("botones", "buttons"), buttons);
            ImGui::Dummy(ImVec2(1, 4 * s));
            ImGui::Indent(14 * s);
            ImGui::PushFont(nullptr, TextSize(17));
            ImGui::TextUnformatted(line);
            ImGui::PopFont();
            if (Button(L("Volver##pv", "Back##pv"), ImVec2(200 * s, 44 * s), true))
                back = true;
            ImGui::Unindent(14 * s);
            ImGui::Dummy(ImVec2(1, 6 * s));
            ImGui::End();
            ImGui::PopStyleColor();
        }

        void DrawPage(bool& quit)
        {
            const ImGuiIO& io = ImGui::GetIO();
            const float s = S();
            ImGui::SetNextWindowPos(ImVec2(0, 0));
            ImGui::SetNextWindowSize(io.DisplaySize);
            ImGui::PushStyleColor(ImGuiCol_WindowBg, IM_COL32(0, 0, 0, 0));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
            ImGui::Begin("##missing", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
            ImDrawList* d = ImGui::GetWindowDrawList();
            Background(d, ImVec2(0, 0), io.DisplaySize);
            const ImGuiViewport* vp = ImGui::GetMainViewport();
            const ImVec2 wa(vp->WorkPos.x + 24 * s, vp->WorkPos.y + 16 * s), wb(vp->WorkPos.x + vp->WorkSize.x - 24 * s, vp->WorkPos.y + vp->WorkSize.y - 16 * s);
            ImGui::SetCursorScreenPos(wa);
            ImGui::BeginChild("##mhdr", ImVec2(wb.x - wa.x, 80 * s), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar);
            Header(L("FALTA EL JUEGO", "GAME MISSING"), L("NFS Carbon · port Android · importá tu propio disco", "NFS Carbon · Android port · import your own disc"));
            ImGui::EndChild();

            // Left: what is needed. Right: the actions.
            const float split = wa.x + (wb.x - wa.x) * 0.56f, top = wa.y + 96 * s;
            Plate(d, ImVec2(wa.x, top), ImVec2(split - 14 * s, wb.y), 18 * s, false, 0.92f);
            ImGui::SetCursorScreenPos(ImVec2(wa.x + 20 * s, top + 14 * s));
            ImGui::BeginChild("##need", ImVec2(split - wa.x - 54 * s, wb.y - top - 28 * s), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
            Section(L("QUÉ HACE FALTA", "WHAT IS NEEDED"));
            Note(L("Tu copia de Need for Speed: Carbon Collector's Edition de Xbox 360, región USA (NTSC-U). "
                   "Otras ediciones todavía no funcionan.",
                   "Your copy of Need for Speed: Carbon Collector's Edition for Xbox 360, USA region (NTSC-U). "
                   "Other editions don't work yet."), kText);
            Note(L("Como imagen .iso / XISO, o la carpeta con el disco extraído (78 archivos, unos 6 GB).",
                   "As an .iso / XISO image, or the folder with the extracted disc (78 files, about 6 GB)."), kText);
            Note(L("Se verifica el default.xex (SHA-256 922c7a1a…bec1815) y cada archivo contra el disco conocido.",
                   "default.xex is checked (SHA-256 922c7a1a…bec1815), and every file against the known disc."));
            Section(L("CÓDIGO DEL JUEGO", "GAME CODE"));
            Note(L("El código recompilado (libspeedbreaker.so) se arma en la PC desde tu default.xex y se copia al teléfono: "
                   "la app no trae nada del juego.",
                   "The recompiled code (libspeedbreaker.so) is built on a PC from your default.xex and copied to the phone: "
                   "the app carries nothing of the game."));
            Section(L("ESTADO", "STATUS"));
            std::string line, result;
            bool ok = false;
            {
                std::lock_guard lock(s_work.mutex);
                line = s_work.line;
                result = s_work.result;
                ok = s_work.ok;
            }
            static std::string folder;
            folder = std::format("{} {}", L("Carpeta:", "Folder:"), GameDir().string());
            Note(folder.c_str());
            if (s_work.running)
            {
                Note(line.c_str(), kNeon);
                const float f = s_work.fraction.load();
                const ImVec2 pa = ImGui::GetCursorScreenPos();
                const float w = ImGui::GetContentRegionAvail().x;
                const int seg = 30;
                for (int i = 0; i < seg; i++)
                    Slant(ImGui::GetWindowDrawList(), ImVec2(pa.x + w * float(i) / seg, pa.y), ImVec2(pa.x + w * float(i + 1) / seg - 3 * s, pa.y + 16 * s), 3 * s,
                        (float(i) + 0.5f) / seg <= f ? (i < 22 ? kNeon : i < 27 ? kAmber : kHot) : IM_COL32(255, 255, 255, 18), 0);
                ImGui::Dummy(ImVec2(w, 22 * s));
            }
            else if (!result.empty())
                Note(result.c_str(), ok ? kGood : kHot);
            ImGui::EndChild();

            ImGui::SetCursorScreenPos(ImVec2(split + 6 * s, top + 4 * s));
            ImGui::BeginGroup();
            const ImVec2 bs(wb.x - split - 6 * s, 54 * s);
            const bool busy = s_work.running;
            if (Button(L("IMPORTAR ISO / XISO", "IMPORT ISO / XISO"), bs, true, !busy))
                jni::PickFile(jni::Pick::Iso);
            ImGui::Dummy(ImVec2(1, 4 * s));
            if (Button(L("IMPORTAR CARPETA", "IMPORT FOLDER"), bs, false, !busy))
                jni::PickFile(jni::Pick::Folder);
            ImGui::Dummy(ImVec2(1, 4 * s));
            if (busy)
            {
                if (Button(L("CANCELAR", "CANCEL"), bs))
                {
                    s_work.cancel = true;
                    jni::CancelFolderCopy();
                }
            }
            else if (Button(L("VERIFICAR LA CARPETA", "VERIFY THE FOLDER"), bs))
                VerifyFolder(L("Verificar", "Verify"), true);
            ImGui::Dummy(ImVec2(1, 14 * s));
            if (Button(L("AJUSTES", "SETTINGS"), bs))
            {
                MenuOpened();
                MenuInModal(true);
            }
            ImGui::Dummy(ImVec2(1, 4 * s));
            if (Button(L("EDITAR CONTROLES TÁCTILES", "EDIT TOUCH CONTROLS"), bs))
                touch::BeginEdit();
            ImGui::Dummy(ImVec2(1, 4 * s));
            if (Button(L("PROBAR CONTROLES", "TRY THE CONTROLS"), bs))
                s_preview = true;
            ImGui::Dummy(ImVec2(1, 14 * s));
            if (Button(L("SALIR", "QUIT"), ImVec2(bs.x * 0.5f, bs.y)))
                quit = true;
            ImGui::EndGroup();
            ImGui::End();
            ImGui::PopStyleVar();
            ImGui::PopStyleColor();
        }

        std::atomic<bool> s_folderCopying{ false };
    }

    namespace menu
    {
        void StartVerify()
        {
            ui::Toast(L("Verificando los archivos del juego…", "Verifying the game's files…"));
            Start([] {
                std::unique_ptr<install::DiscSource> source;
                install::Result r = install::OpenDiscSource(GameDir(), source);
                if (r.Ok())
                    r = install::Verify(*source, Progress(), &s_work.cancel);
                Finish(r, L("Verificar", "Verify"), false);
                ui::Toast(s_work.result, 12.0);
            });
        }

        const char* WorkLine()
        {
            static std::string line;
            std::lock_guard lock(s_work.mutex);
            line = s_work.line;
            return line.c_str();
        }

        float WorkFraction() { return s_work.running ? s_work.fraction.load() : -1.0f; }
    }

    std::optional<std::filesystem::path> RunMissingGame(const std::function<bool()>& runFrame)
    {
        fprintf(stderr, "[port] the game isn't installed: the missing-game screen\n");
        bool quit = false;
        touch::SetActive(false);
        ui::SetModal([&quit] {
            Poll();
            const jni::Copy copy = jni::FolderCopy();
            if (copy.running)
            {
                s_folderCopying = true;
                s_work.fraction = copy.total ? float(double(copy.done) / double(copy.total)) : 0.0f;
                SetLine(std::format("{} {} / {} · {}", L("Copiando", "Copying"), install::FormatSize(copy.done), install::FormatSize(copy.total), copy.file));
                s_work.running = true;
            }
            else if (s_folderCopying)
            {
                s_folderCopying = false;
                s_work.running = false;
            }
            if (touch::Editing())
                return;  // the editor draws itself (port::DrawOverlay)
            if (MenuInModal())
            {
                DrawMenu();
                return;
            }
            if (s_preview)
            {
                bool back = false;
                touch::SetActive(true);
                DrawPreview(back);
                if (back)
                {
                    s_preview = false;
                    touch::SetActive(false);
                    touch::ReleaseAll();
                }
                return;
            }
            DrawPage(quit);
        });
        while (!quit && !s_work.installed && runFrame())
        {
        }
        ui::SetModal(nullptr);
        touch::SetActive(true);
        s_work.cancel = true;
        if (s_thread.joinable())
            s_thread.join();
        if (s_work.installed)
        {
            fprintf(stderr, "[port] the game is installed: %s\n", GameDir().string().c_str());
            return GameDir();
        }
        return std::nullopt;
    }
}
#endif
