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
#include "port_look.h"
#include "port_menu.h"
#include "port_settings.h"
#include "port_theme.h"
#include "port_touch.h"

#include <install/disc_source.h>
#include <install/installer.h>
#include <install/manifest.h>
#include <ui/ui.h>
#include <user/settings.h>

#include <SDL3/SDL.h>
#include <imgui.h>
#include <unistd.h>

#include <atomic>
#include <functional>
#include <chrono>
#include <cmath>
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
        int s_testScene = 1;  // the controls test's backdrop: 0 none, 1 night, 2 day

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

        // The launcher's import (InstallFromLauncher): each progress line to the Java page as well.
        std::function<void(float, const std::string&)> s_progressSink;

        install::ProgressCallback Progress()
        {
            return [](const install::Progress& p) {
                // The time left, from this phase's pace so far (each phase starts its own clock).
                static install::Progress::Phase phase{};
                static std::chrono::steady_clock::time_point since;
                static uint64_t fromBytes = 0;
                const auto now = std::chrono::steady_clock::now();
                if (p.phase != phase || p.bytesDone < fromBytes)
                {
                    phase = p.phase;
                    since = now;
                    fromBytes = p.bytesDone;
                }
                if (p.bytesTotal)
                    s_work.fraction = float(double(p.bytesDone) / double(p.bytesTotal));
                const double secs = std::chrono::duration<double>(now - since).count();
                std::string eta;
                if (secs > 2.0 && p.bytesDone > fromBytes && p.bytesTotal > p.bytesDone)
                {
                    const double left = double(p.bytesTotal - p.bytesDone) / (double(p.bytesDone - fromBytes) / secs);
                    eta = left < 60 ? std::format(" · {} {:.0f} s", L("faltan", "left"), left)
                                    : std::format(" · {} {:.0f} min", L("faltan", "left"), std::ceil(left / 60.0));
                }
                std::string line = std::format("{} {}/{} · {} / {}{} · {}",
                    p.phase == install::Progress::Phase::Copying ? L("Copiando", "Copying") : p.phase == install::Progress::Phase::Verifying ? L("Verificando", "Verifying")
                        : p.phase == install::Progress::Phase::Finalizing ? L("Terminando", "Finishing") : L("Revisando", "Checking"),
                    p.filesDone, p.filesTotal, install::FormatSize(p.bytesDone), install::FormatSize(p.bytesTotal), eta, std::string(p.currentFile));
                // In the log at each tenth of each phase (a report shows how far it got).
                static int logged = -1;
                const int tenth = int(p.phase) * 100 + (p.bytesTotal ? int(10.0 * double(p.bytesDone) / double(p.bytesTotal)) : 0);
                if (tenth != logged)
                {
                    logged = tenth;
                    fprintf(stderr, "[port] %s\n", line.c_str());
                }
                if (s_progressSink)
                    s_progressSink(s_work.fraction.load(), line);
                SetLine(std::move(line));
            };
        }

        void ShareLatestLog()
        {
            fflush(stderr);
            std::filesystem::path best;
            std::filesystem::file_time_type when{};
            std::error_code ec;
            for (const auto& e : std::filesystem::directory_iterator(DataDir() / "logs", ec))
                if (e.path().extension() == ".log" && (best.empty() || e.last_write_time(ec) > when))
                {
                    best = e.path();
                    when = e.last_write_time(ec);
                }
            if (!best.empty())
                jni::ShareFile(best.string(), "text/plain");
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
                const off_t bytes = lseek(fd, 0, SEEK_END);
                lseek(fd, 0, SEEK_SET);
                fprintf(stderr, "[port] import image %s: fd %d, %lld bytes\n", name.c_str(), fd, (long long)bytes);
                SetLine(std::format("{} {} ({})", L("Abriendo", "Opening"), name, install::FormatSize(uint64_t(bytes > 0 ? bytes : 0))));
                std::unique_ptr<install::DiscSource> source;
                // Through the picker's descriptor itself: reopening /proc/self/fd/N is refused on newer Android
                // (a Galaxy on Android 17: "permission denied").
                install::OpenOptions options;
                options.fd = fd;
                install::Result r = install::OpenDiscSource(name, source, options);
                fprintf(stderr, "[port] import image: opened: %s\n", r.Ok() ? "ok" : r.message.c_str());
                if (r.Ok())
                {
                    SetLine(L("Revisando default.xex (la edición del juego)", "Checking default.xex (the game's edition)"));
                    r = install::CheckGameVersion(*source);
                    fprintf(stderr, "[port] import image: default.xex: %s\n", r.Ok() ? "the Collector's Edition (USA)" : r.message.c_str());
                }
                if (r.Ok())
                {
                    SetLine(L("Revisando la lista de archivos", "Checking the list of files"));
                    r = install::CheckSource(*source);
                    fprintf(stderr, "[port] import image: files: %s\n", r.Ok() ? "all 78" : r.message.c_str());
                }
                if (r.Ok())
                    r = install::Install(*source, GameDir(), Progress(), &s_work.cancel);
                close(fd);
                // The installer names the file by its path, here the descriptor's ("97 is not..."): the picked name.
                for (const std::string& p : { path, std::to_string(fd) })
                    if (const size_t at = r.message.find(p); at != std::string::npos && (p == path || at == 0))
                        r.message.replace(at, p.size(), name);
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

        // A HUD gauge: a label, then a bar from the middle (signed) or the left.
        void Gauge(ImDrawList* d, ImVec2 a, float w, const char* label, float v, bool signed_, ImU32 col)
        {
            const float s = S(), h = 14 * s;
            Hud(d, a, 13, kTextDim, label, 0.0f, 0.12f);
            char num[16];
            snprintf(num, sizeof(num), signed_ ? "%+.2f" : "%.2f", v);
            const ImVec2 ne = HudExtent(15, num, 0.04f);
            Hud(d, ImVec2(a.x + w - ne.x, a.y - 2 * s), 15, col, num, 0.0f, 0.04f);
            const ImVec2 ba(a.x, a.y + 20 * s), bb(a.x + w, a.y + 20 * s + h);
            d->AddRectFilled(ba, bb, pal::WELL);
            const int seg = 24;
            const float sw = w / float(seg);
            for (int i = 0; i < seg; i++)
            {
                const float c0 = float(i) / float(seg), c1 = float(i + 1) / float(seg);
                bool lit;
                if (signed_)
                {
                    const float m0 = c0 * 2 - 1, m1 = c1 * 2 - 1;
                    lit = v > 0 ? (m0 >= 0 && m0 < v) : v < 0 ? (m1 <= 0 && m1 > v) : false;
                }
                else
                    lit = c0 < v;
                Slant(d, ImVec2(ba.x + float(i) * sw, ba.y + 2 * s), ImVec2(ba.x + float(i + 1) * sw - 2 * s, bb.y - 2 * s), 3 * s,
                    lit ? col : pal::Alpha(pal::LINE, 0.6f), 0);
            }
            if (signed_)
                d->AddLine(ImVec2((ba.x + bb.x) * 0.5f, ba.y - 3 * s), ImVec2((ba.x + bb.x) * 0.5f, bb.y + 3 * s), pal::NEON, 1.5f * s);
        }

        void DrawPreview(bool& back)
        {
            // The controls live, with what the game would get.
            const float s = S();
            uint16_t buttons = 0;
            float lx = 0, ly = 0, rx = 0, ry = 0, lt = 0, rt = 0;
            touch::Merge(buttons, lx, ly, rx, ry, lt, rt);
            const ImVec2 size(520 * s, 178 * s);
            ImGui::SetNextWindowPos(ImVec2(ImGui::GetIO().DisplaySize.x * 0.46f, ImGui::GetIO().DisplaySize.y * 0.40f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
            ImGui::SetNextWindowSize(size);
            ImGui::PushStyleColor(ImGuiCol_WindowBg, IM_COL32(0, 0, 0, 0));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
            ImGui::Begin("##preview", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings);
            const ImVec2 a = ImGui::GetWindowPos();
            ImDrawList* d = ImGui::GetWindowDrawList();
            Plate(d, a, ImVec2(a.x + size.x, a.y + size.y), 12 * s, true, 0.86f);
            Hud(d, ImVec2(a.x + 18 * s, a.y + 10 * s), 16, kText, L("PRUEBA DE CONTROLES", "CONTROLS TEST"), 0.5f, 0.1f);
            Hud(d, ImVec2(a.x + 18 * s, a.y + 30 * s), 12, kTextDim, L("LO QUE RECIBE EL JUEGO", "WHAT THE GAME GETS"), 0.0f, 0.12f);
            const float gw = size.x - 36 * s;
            Gauge(d, ImVec2(a.x + 18 * s, a.y + 52 * s), gw, L("DIRECCIÓN", "STEERING"), lx, true, pal::NEON);
            Gauge(d, ImVec2(a.x + 18 * s, a.y + 92 * s), gw * 0.48f, L("ACELERADOR", "GAS"), rt, false, pal::NEON);
            Gauge(d, ImVec2(a.x + 18 * s + gw * 0.52f, a.y + 92 * s), gw * 0.48f, L("FRENO", "BRAKE"), lt, false, pal::WARM);
            // The buttons, lit while pressed.
            static const struct { uint16_t bit; const char* name; } kBits[] = { { 0x1000, "A" }, { 0x2000, "B" }, { 0x4000, "X" }, { 0x8000, "Y" },
                { 0x0100, "LB" }, { 0x0200, "RB" }, { 0x0020, "BACK" }, { 0x0010, "START" } };
            float x = a.x + 18 * s;
            const float y = a.y + 138 * s;
            for (const auto& k : kBits)
            {
                const bool on = (buttons & k.bit) != 0;
                const float w = std::max(30 * s, HudExtent(13, k.name, 0.1f).x + 16 * s);
                Slant(d, ImVec2(x, y), ImVec2(x + w, y + 22 * s), 5 * s, on ? pal::NEON : pal::WELL, on ? pal::NEON : pal::LINE, 1.0f * s);
                if (on)
                    Glow(d, ImVec2(x, y), ImVec2(x + w, y + 22 * s), pal::NEON, 8 * s);
                HudCentered(d, ImVec2(x, y), ImVec2(x + w, y + 22 * s), 13, on ? pal::INK : kTextDim, k.name, 0.0f, 0.1f);
                x += w + 5 * s;
            }
            ImGui::SetCursorScreenPos(ImVec2(a.x + size.x - 136 * s, a.y + 10 * s));
            if (Button(L("VOLVER##pv", "BACK##pv"), ImVec2(120 * s, 34 * s), true))
                back = true;
            char scene[64];
            snprintf(scene, sizeof(scene), "%s · %s##tsc", L("FONDO", "BACKDROP"),
                s_testScene == 1 ? L("NOCHE", "NIGHT") : s_testScene == 2 ? L("DÍA", "DAY") : L("NEGRO", "BLACK"));
            ImGui::SetCursorScreenPos(ImVec2(a.x + size.x - 136 * s - 128 * s, a.y + 10 * s));
            if (Button(scene, ImVec2(122 * s, 34 * s)))
                s_testScene = (s_testScene + 1) % 3;
            look::SetPreviewScene(s_testScene);
            ImGui::End();
            ImGui::PopStyleVar();
            ImGui::PopStyleColor();
        }

        // A status line with its light.
        void StatusLine(ImU32 col, const char* text)
        {
            const float s = S();
            ImDrawList* d = ImGui::GetWindowDrawList();
            const ImVec2 a = ImGui::GetCursorScreenPos();
            const ImVec2 c(a.x + 7 * s, a.y + 10 * s);
            d->AddCircleFilled(c, 9 * s, pal::Alpha(col, 0.12f));
            d->AddCircleFilled(c, 5 * s, col);
            Glow(d, ImVec2(c.x - 4 * s, c.y - 4 * s), ImVec2(c.x + 4 * s, c.y + 4 * s), col, 7 * s);
            ImGui::SetCursorScreenPos(ImVec2(a.x + 22 * s, a.y));
            Note(text, col == pal::WARM ? pal::WARM_SOFT : kText);
            ImGui::SetCursorScreenPos(ImVec2(a.x, ImGui::GetCursorScreenPos().y + 2 * s));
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
            StatusLine(pal::NEON, L("Código del juego (libspeedbreaker.so): listo", "The game's code (libspeedbreaker.so): ready"));
            StatusLine(ok ? pal::NEON : pal::WARM, ok ? L("Archivos del disco: verificados", "The disc's files: verified")
                                                      : L("Archivos del disco: faltan o no se verificaron", "The disc's files: missing or not verified"));
            Note(folder.c_str());
            if (s_work.running)
            {
                Note(line.c_str(), kNeon);
                const float f = s_work.fraction.load();
                const ImVec2 pa = ImGui::GetCursorScreenPos();
                const float w = ImGui::GetContentRegionAvail().x;
                const int seg = 30;
                int tip = -1;
                for (int i = 0; i < seg; i++)
                {
                    const bool lit = (float(i) + 0.5f) / seg <= f;
                    if (lit)
                        tip = i;
                    Slant(ImGui::GetWindowDrawList(), ImVec2(pa.x + w * float(i) / seg, pa.y), ImVec2(pa.x + w * float(i + 1) / seg - 3 * s, pa.y + 16 * s), 3 * s,
                        lit ? pal::Mix(pal::NEON_DEEP, pal::NEON, float(i) / seg) : pal::Alpha(pal::LINE, 0.6f), 0);
                }
                if (tip >= 0)
                    Glow(ImGui::GetWindowDrawList(), ImVec2(pa.x + w * float(tip) / seg, pa.y), ImVec2(pa.x + w * float(tip + 1) / seg - 3 * s, pa.y + 16 * s), pal::NEON, 8 * s);
                ImGui::Dummy(ImVec2(w, 22 * s));
            }
            else if (!result.empty())
                Note(result.c_str(), ok ? pal::NEON : pal::WARM_SOFT);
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
            if (Button(L("SALIR", "QUIT"), ImVec2(bs.x * 0.5f - 3 * s, bs.y)))
                quit = true;
            ImGui::SameLine(0, 6 * s);
            // The log, from here too (an import that fails can be reported at once; the app's Java side adds its own).
            if (Button(L("COMPARTIR REGISTRO", "SHARE THE LOG"), ImVec2(bs.x * 0.5f - 3 * s, bs.y), !result.empty() && !ok))
                ShareLatestLog();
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

    void DrawModal(bool& quit);

    std::optional<std::filesystem::path> RunMissingGame(const std::function<bool()>& runFrame)
    {
        fprintf(stderr, "[port] the game isn't installed: the missing-game screen\n");
        bool quit = false;
        touch::SetActive(false);
        // Development: NFSC_UI_START opens a screen at once (the phones'
        // captures): menu:<tab>[:<scroll>], preview:<scene>, controls:<scene>, editor.
        if (const char* start = std::getenv("NFSC_UI_START"))
        {
            const std::string v = start;
            const int a = std::atoi(v.c_str() + v.find(':') + 1);
            const size_t second = v.find(':', v.find(':') + 1);
            const float scroll = second == std::string::npos ? 0.0f : float(std::atof(v.c_str() + second + 1));
            fprintf(stderr, "[port] NFSC_UI_START=%s\n", start);
            if (v.rfind("menu", 0) == 0 || v.rfind("preview", 0) == 0)
            {
                MenuOpened();
                MenuInModal(true);
                menu::OpenAt(v.rfind("menu", 0) == 0 ? a : 0, scroll, v.rfind("preview", 0) == 0, a);
            }
            else if (v.rfind("controls", 0) == 0)
            {
                s_preview = true;
                s_testScene = std::clamp(a, 0, 2);
            }
            else if (v == "editor")
                touch::BeginEdit();
            else if (v == "toast")
                ui::Toast(L("Verificando los archivos del juego… 12 / 78 · default.xex OK", "Verifying the game's files… 12 / 78 · default.xex OK"), 60.0);
            else if (v == "notice")  // SDL's message box, as the runtime's errors show it (NfscActivity draws it)
                SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, L("No se pudo iniciar el renderer", "The renderer couldn't start"),
                    L("Ejemplo de aviso: así se ven los errores del runtime (Vulkan, archivos, memoria). Tocá Aceptar para seguir.",
                      "A sample notice: the runtime's errors (Vulkan, files, memory) look like this. Tap OK to go on."), nullptr);
        }
        ui::SetModal([&quit] {
            look::SetPreviewScene(0);  // the menu's preview or the controls test set it again below
            DrawModal(quit);
            look::UpdatePreview();
        });
        while (!quit && !s_work.installed && runFrame())
        {
        }
        look::SetPreviewScene(0);
        look::UpdatePreview();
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

    void DrawModal(bool& quit)
    {
        {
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
                // The in-game counter too, as it looks over the game (it counts our frames here).
                if (settings::GetBool(settings::Id::PerformanceOverlay))
                {
                    ui::NoteGameFrame();
                    ui::DrawPerfOverlay();
                }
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
        }
    }

    // The launcher's one-screen import (NfscActivity, before the runtime starts): an image read through its
    // descriptor (fd >= 0) copied into the game folder and verified, or (fd < 0) the game folder verified (an
    // extracted disc the launcher copied). Each step's line goes to `sink`; "" when it worked, else the error.
    std::string InstallFromLauncher(int fd, const std::string& name, const std::function<void(float, const std::string&)>& sink)
    {
        s_progressSink = sink;
        install::Result r;
        std::unique_ptr<install::DiscSource> source;
        if (fd >= 0)
        {
            const std::string path = "/proc/self/fd/" + std::to_string(fd);
            sink(0.0f, std::format("{} {}", L("Abriendo", "Opening"), name));
            install::OpenOptions options;
            options.fd = fd;
            r = install::OpenDiscSource(name, source, options);
            if (r.Ok())
            {
                sink(0.0f, L("Revisando default.xex (la edición del juego)", "Checking default.xex (the game's edition)"));
                r = install::CheckGameVersion(*source);
            }
            if (r.Ok())
            {
                sink(0.0f, L("Revisando la lista de archivos", "Checking the list of files"));
                r = install::CheckSource(*source);
            }
            if (r.Ok())
                r = install::Install(*source, GameDir(), Progress(), nullptr);
            for (const std::string& p : { path, std::to_string(fd) })
                if (const size_t at = r.message.find(p); at != std::string::npos && (p == path || at == 0))
                    r.message.replace(at, p.size(), name);
        }
        else
        {
            sink(0.0f, L("Abriendo la carpeta del juego", "Opening the game folder"));
            r = install::OpenDiscSource(GameDir(), source);
            if (r.Ok())
                r = install::CheckGameVersion(*source);
            if (r.Ok())
                r = install::Verify(*source, Progress(), nullptr);
        }
        s_progressSink = nullptr;
        if (r.Ok())
            return {};
        return std::format("{} ({})", r.message, install::ErrorName(r.error));
    }
}
#endif
