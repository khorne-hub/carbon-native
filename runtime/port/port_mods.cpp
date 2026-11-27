// SPDX-License-Identifier: GPL-3.0-or-later
// nfsc-android: Settings > Mods and cheats (port_mods.h).
#ifdef __ANDROID__
#include <stdafx.h>
#include "port_mods.h"
#include "port_jni.h"
#include "port_settings.h"
#include "port_textures.h"
#include "port_theme.h"

#include <kernel/memory.h>
#include <kernel/vfs.h>
#include <region/region.h>
#include <ui/ui.h>
#include <user/paths.h>

#include <imgui.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

// toml++ (header-only, XenonRecomp's), as user/settings.cpp has it: Xenia's patch files.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunknown-warning-option"
#pragma clang diagnostic ignored "-Wdeprecated-literal-operator"
#if __has_include(<toml++/toml.hpp>)
#include <toml++/toml.hpp>
#else
#include "../../tools/XenonRecomp/thirdparty/tomlplusplus/include/toml++/toml.hpp"
#endif
#pragma clang diagnostic pop

namespace port::mods
{
    namespace
    {
        namespace fs = std::filesystem;
        using namespace port::theme;

        std::string Upper(std::string s)
        {
            for (char& c : s)
                c = c == '/' ? '\\' : char(std::toupper(uint8_t(c)));
            return s;
        }
        std::string Lower(std::string s)
        {
            for (char& c : s)
                c = char(std::tolower(uint8_t(c)));
            return s;
        }
        // The game archive's key for a disc path (NFS/ZDIR.BIN, game/language.h's ArchiveHash): EA's h * 33 + c from
        // 0xFFFFFFFF over the path in upper case, without its drive.
        uint32_t ArchiveHash(std::string_view key)
        {
            uint32_t h = 0xFFFFFFFFu;
            for (char c : key)
                h = h * 33u + uint8_t(std::toupper(uint8_t(c == '/' ? '\\' : c)));
            return h;
        }
        std::string Mb(uint64_t bytes)
        {
            char b[32];
            if (bytes < (1u << 20))
                snprintf(b, sizeof(b), "%llu KB", (unsigned long long)((bytes + 1023) >> 10));
            else
                snprintf(b, sizeof(b), "%.1f MB", double(bytes) / double(1 << 20));
            return b;
        }

        fs::path ModsDir() { return FilesDir() / "mods"; }
        fs::path PatchesDir() { return FilesDir() / "patches"; }
        fs::path OrderFile() { return ModsDir() / "load_order.txt"; }
        fs::path OptionsFile() { return DataDir() / "nfsc-mods.ini"; }

        // ---------------------------------------------------------------- mods
        struct ModRow
        {
            std::string name;
            bool on = false;
            bool operator==(const ModRow&) const = default;
        };
        struct ModInfo
        {
            std::vector<std::string> keys;  // its files as disc paths (upper case, backslashes)
            uint64_t bytes = 0;
            int archived = 0;               // of them in the game's archive (served loose: left out of its index)
            bool index = false;             // it brings its own NFS/ZDIR.BIN
        };

        // Where a mod's disc folders are: its folder, or the one folder it has (a .zip or a copy that brought the mod in a
        // folder of its own: "MyMod/GLOBAL/..."), up to four folders down, while it has none of the disc's own folders.
        fs::path ModRoot(const std::string& name)
        {
            static const char* const kDisc[] = { "GLOBAL", "CARS", "FRONTEND", "LANGUAGES", "TRACKS", "SOUND", "NFS", "MOVIES", "SUBTITLES",
                "CREDITS", "WORLD" };
            fs::path root = ModsDir() / name;
            std::error_code ec;
            for (int depth = 0; depth < 4; depth++)
            {
                int dirs = 0, files = 0;
                fs::path only;
                bool disc = false;
                for (auto& e : fs::directory_iterator(root, ec))
                {
                    if (e.is_directory(ec))
                    {
                        dirs++;
                        only = e.path();
                        const std::string up = Upper(e.path().filename().string());
                        for (const char* d : kDisc)
                            disc |= up == d;
                    }
                    else
                        files++;
                }
                if (disc || files || dirs != 1)
                    break;
                root = only;
            }
            return root;
        }

        // Its files, walked (a folder of the game's own folders: GLOBAL, CARS, LANGUAGES, NFS...).
        ModInfo ScanMod(const std::string& name)
        {
            ModInfo m;
            std::error_code ec, one;
            const fs::path root = ModRoot(name);
            for (auto it = fs::recursive_directory_iterator(root, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
            {
                if (!it->is_regular_file(one))
                    continue;
                std::string key = Upper(fs::relative(it->path(), root, one).generic_string());
                const auto bytes = it->file_size(one);
                m.bytes += one ? 0 : bytes;
                if (key == "NFS\\ZDIR.BIN")
                    m.index = true;
                m.keys.push_back(std::move(key));
            }
            std::sort(m.keys.begin(), m.keys.end());
            return m;
        }

        // The folders in mods/ (a folder is a mod), in the order load_order.txt keeps ("+name" on, "-name" off; one
        // it lacks goes at the end, off: found in the folder, added off, a note says so).
        std::vector<ModRow> ReadOrder(std::vector<std::string>* foundOff)
        {
            std::vector<std::string> folders;
            std::error_code ec;
            fs::create_directories(ModsDir(), ec);
            for (auto& e : fs::directory_iterator(ModsDir(), ec))
                if (e.is_directory(ec))
                    folders.push_back(e.path().filename().string());
            std::sort(folders.begin(), folders.end());
            std::vector<ModRow> out;
            std::ifstream in(OrderFile());
            std::string line;
            while (std::getline(in, line))
            {
                while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
                    line.pop_back();
                if (line.size() < 2 || (line[0] != '+' && line[0] != '-'))
                    continue;
                const std::string name = line.substr(1);
                if (std::find(folders.begin(), folders.end(), name) == folders.end())
                    continue;  // (removed from the folder)
                if (std::none_of(out.begin(), out.end(), [&](const ModRow& r) { return r.name == name; }))
                    out.push_back({ name, line[0] == '+' });
            }
            for (const std::string& f : folders)
                if (std::none_of(out.begin(), out.end(), [&](const ModRow& r) { return r.name == f; }))
                {
                    out.push_back({ f, false });
                    if (foundOff)
                        foundOff->push_back(f);
                }
            return out;
        }

        bool WriteOrder(const std::vector<ModRow>& rows)
        {
            std::error_code ec;
            fs::create_directories(ModsDir(), ec);
            const fs::path tmp = OrderFile().string() + ".new";
            {
                std::ofstream out(tmp, std::ios::trunc);
                if (!out)
                    return false;
                out << "# NFS Carbon for Android: the mods in mods/, in load order (lower wins where two change the same file).\n"
                       "# +name on, -name off. Read when the game starts.\n";
                for (const ModRow& r : rows)
                    out << (r.on ? '+' : '-') << r.name << '\n';
                if (!out)
                    return false;
            }
            fs::rename(tmp, OrderFile(), ec);
            return !ec;
        }

        // This start's overlay over the disc (vfs::SetDiscOverlay): set before the game runs, read only after.
        struct Overlay
        {
            std::unordered_map<std::string, fs::path> files, dirs;  // by disc key
            std::vector<ModRow> boot;  // the mods as they were when the game started
            int mods = 0;
            std::once_flag indexOnce;
            fs::path index;  // the archive's index without the mods' files (empty: the disc's own)
        };
        Overlay s_ov;

        fs::path DiscFile(std::string_view rel)
        {
            // GetGamePath()/rel, case-insensitively (as vfs::Resolve does).
            fs::path cur = GetGamePath();
            std::error_code ec;
            size_t start = 0;
            while (start <= rel.size())
            {
                size_t end = rel.find('\\', start);
                if (end == std::string_view::npos)
                    end = rel.size();
                const std::string part(rel.substr(start, end - start));
                start = end + 1;
                if (part.empty())
                    continue;
                fs::path found;
                if (fs::exists(cur / part, ec))
                    found = cur / part;
                else
                    for (auto& e : fs::directory_iterator(cur, ec))
                        if (Lower(e.path().filename().string()) == Lower(part))
                            found = e.path();
                if (found.empty())
                    return {};
                cur = found;
            }
            return cur;
        }

        // NFS/ZDIR.BIN without the entries of the mods' files (24 bytes each, its key first, little-endian, sorted: the
        // game's binary search still finds the rest); the game then opens those as loose files (the archive's lookup,
        // sub_8245E930, gives it the path back when the index lacks it), which the overlay serves.
        void MakeIndex()
        {
            const bool modIndex = s_ov.files.count("NFS\\ZDIR.BIN") != 0;
            const fs::path source = modIndex ? s_ov.files.at("NFS\\ZDIR.BIN") : DiscFile("NFS\\ZDIR.BIN");
            std::ifstream in(source, std::ios::binary);
            std::vector<uint8_t> z((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            if (z.size() < 24 || z.size() % 24)
            {
                fprintf(stderr, "[mods] the archive's index (%s) is %zu bytes: left as it is\n", source.c_str(), z.size());
                return;
            }
            std::unordered_set<uint32_t> keys;
            for (const auto& [key, path] : s_ov.files)
                keys.insert(ArchiveHash(key));
            std::vector<uint8_t> out;
            out.reserve(z.size());
            int removed = 0;
            for (size_t at = 0; at < z.size(); at += 24)
            {
                const uint32_t h = uint32_t(z[at]) | uint32_t(z[at + 1]) << 8 | uint32_t(z[at + 2]) << 16 | uint32_t(z[at + 3]) << 24;
                if (keys.count(h))
                {
                    removed++;
                    continue;
                }
                out.insert(out.end(), z.begin() + long(at), z.begin() + long(at + 24));
            }
            fprintf(stderr, "[mods] the archive's index (%s): %d of the mods' files left out of %zu entries (opened loose)\n",
                modIndex ? "a mod's" : "the disc's", removed, z.size() / 24);
            if (!removed && !modIndex)
                return;
            const fs::path made = DataDir() / "mods_zdir.bin";
            std::ofstream o(made, std::ios::binary | std::ios::trunc);
            o.write(reinterpret_cast<const char*>(out.data()), std::streamsize(out.size()));
            if (o)
                s_ov.index = made;
        }

        std::optional<fs::path> DiscOverlay(std::string_view rel, bool discLacks)
        {
            const std::string key = Upper(std::string(rel));
            if (key == "NFS\\ZDIR.BIN")
            {
                std::call_once(s_ov.indexOnce, MakeIndex);
                if (!s_ov.index.empty())
                    return s_ov.index;
            }
            if (auto it = s_ov.files.find(key); it != s_ov.files.end())
                return it->second;
            if (discLacks)
                if (auto it = s_ov.dirs.find(key); it != s_ov.dirs.end())
                    return it->second;
            return std::nullopt;
        }

        // ---------------------------------------------------------------- the game's cheats
        // The game's own cheat table (the 360's codes at the title screen), switched from here on the game's thread
        // (game/carbon/cheats.cpp: what each one does and where). The switches: +48 kept on while saved on (and the
        // vinyls' unlocks); Castrol cash: a button, $10,000 a press. The table's other entries (chrome cars, the quick
        // race's police and trucks) have no code left in this version: not offered.
        struct GameCheat
        {
            int id;
            bool offered;  // in the 360's own list (its +50)
            const char *es, *en, *helpEs, *helpEn;
        };
        const GameCheat kGameCheats[] = {
            { 10, true, "Nitro infinito", "Infinite nitrous", "El nitro no se gasta (el código de la 360: ← ↑ ← ↓ ← ↓ → X).",
              "The nitrous never runs out (the 360's code: ← ↑ ← ↓ ← ↓ → X)." },
            { 11, true, "Speedbreaker infinito", "Infinite speedbreaker",
              "El medidor del speedbreaker no baja mientras está prendido (el código de la 360: ↓ → → ← → ↑ ↓ X).",
              "The speedbreaker's meter doesn't go down while it's on (the 360's code: ↓ → → ← → ↑ ↓ X)." },
            { 9, true, "Carga del equipo infinita", "Infinite crew charge",
              "La habilidad de tu compañero de equipo siempre cargada (el código de la 360: ↓ ↑ ↑ → ← ← → X).",
              "Your crew member's ability always charged (the 360's code: ↓ ↑ ↑ → ← ← → X)." },
            { 12, true, "Concesionaria Mazda", "Mazda dealership", "La concesionaria de Mazda abierta (el código de la 360).",
              "The Mazda dealership open (the 360's code)." },
            { 13, true, "Vinilos con el logo de NFS Carbon", "NFS Carbon logo vinyls", "Los vinilos con el logo, en la personalización (el código de la 360).",
              "The logo vinyls, in the customisation (the 360's code)." },
            { 14, true, "Vinilos especiales de NFS Carbon", "NFS Carbon special logo vinyls",
              "Los vinilos especiales con el logo, en la personalización (el código de la 360).",
              "The special logo vinyls, in the customisation (the 360's code)." },
            { 16, true, "Vinilo de Pharrell", "Pharrell vinyl", "El vinilo de Pharrell, en la personalización (el código de la 360).",
              "The Pharrell vinyl, in the customisation (the 360's code)." },
            { 0, false, "Vinilo de Autozone", "Autozone vinyl", nullptr, nullptr },
            { 1, false, "Vinilo de Castrol Syntec", "Castrol Syntec vinyl", nullptr, nullptr },
            { 4, false, "Logo de Cooper Tire", "Cooper Tire logo", nullptr, nullptr },
        };
        std::atomic<uint32_t> s_cheatsWanted{ 0 };
        std::atomic<int> s_cashAsked{ 0 };  // the cash to add at the game's next frame
        int s_cashPick = 0;                 // how much a press adds (the menu's choice)
        std::atomic<int> s_tableSeen{ -1 };  // the game's frame saw its table (1), didn't (0), not yet asked (-1)

        // ---------------------------------------------------------------- Xenia's patch files
        struct Write
        {
            uint32_t address;
            std::vector<uint8_t> bytes;  // big-endian, as the game's memory
            std::vector<uint8_t> before; // what was there (to put back)
        };
        struct Patch
        {
            std::string name, desc, author;
            bool enabledByFile = false;
            std::vector<Write> writes;
            int codeWrites = 0;  // into the game's code: nothing here
            bool applied = false;
        };
        struct PatchFile
        {
            std::string file, title, titleId, error;
            std::vector<Patch> patches;
        };
        std::vector<PatchFile> s_patchFiles;

        // The game's code (the image's .text and the code sections after it): a write there changes nothing the port runs.
        bool InCode(uint32_t a) { return (a >= 0x82110000 && a < 0x82AADA00) || (a >= 0x82AADA00 && a < 0x82B36000); }
        bool InImage(uint32_t a, size_t n) { return a >= 0x82000000 && uint64_t(a) + n <= 0x830D0000ull; }

        void PutBe(std::vector<uint8_t>& v, uint64_t x, int bytes)
        {
            for (int i = bytes - 1; i >= 0; i--)
                v.push_back(uint8_t(x >> (8 * i)));
        }

        PatchFile ReadPatchFile(const fs::path& path)
        {
            PatchFile pf;
            pf.file = path.filename().string();
            std::ifstream in(path);
            std::stringstream ss;
            ss << in.rdbuf();
            const std::string text = ss.str();
#if TOML_EXCEPTIONS
            toml::table root;
            try
            {
                root = toml::parse(text, path.string());
            }
            catch (const toml::parse_error& e)
            {
                pf.error = std::string(e.description());
                return pf;
            }
#else
            toml::parse_result result = toml::parse(text, path.string());
            if (!result)
            {
                pf.error = std::string(result.error().description());
                return pf;
            }
            toml::table root = std::move(result).table();
#endif
            pf.title = root["title_name"].value_or(std::string());
            pf.titleId = root["title_id"].value_or(std::string());
            const toml::array* patches = root["patch"].as_array();
            if (!patches)
            {
                pf.error = "no [[patch]]";
                return pf;
            }
            for (const toml::node& node : *patches)
            {
                const toml::table* t = node.as_table();
                if (!t)
                    continue;
                Patch p;
                p.name = (*t)["name"].value_or(std::string("?"));
                p.desc = (*t)["desc"].value_or(std::string());
                p.author = (*t)["author"].value_or(std::string());
                p.enabledByFile = (*t)["is_enabled"].value_or(false);
                static const char* kinds[] = { "be8", "be16", "be32", "be64", "f32", "f64", "string", "u16string", "array" };
                for (const char* kind : kinds)
                {
                    const toml::array* list = (*t)[kind].as_array();
                    if (!list)
                        continue;
                    for (const toml::node& wn : *list)
                    {
                        const toml::table* w = wn.as_table();
                        if (!w)
                            continue;
                        Write wr;
                        wr.address = uint32_t((*w)["address"].value_or(int64_t(0)));
                        const toml::node_view<const toml::node> v = (*w)["value"];
                        const std::string k = kind;
                        if (k == "be8" || k == "be16" || k == "be32" || k == "be64")
                            PutBe(wr.bytes, uint64_t(v.value_or(int64_t(0))), k == "be8" ? 1 : k == "be16" ? 2 : k == "be32" ? 4 : 8);
                        else if (k == "f32")
                        {
                            const float f = float(v.value_or(0.0));
                            uint32_t u;
                            memcpy(&u, &f, 4);
                            PutBe(wr.bytes, u, 4);
                        }
                        else if (k == "f64")
                        {
                            const double f = v.value_or(0.0);
                            uint64_t u;
                            memcpy(&u, &f, 8);
                            PutBe(wr.bytes, u, 8);
                        }
                        else if (k == "string")
                        {
                            const std::string s = v.value_or(std::string());
                            wr.bytes.assign(s.begin(), s.end());
                        }
                        else if (k == "u16string")
                        {
                            const std::string s = v.value_or(std::string());
                            for (unsigned char c : s)
                                PutBe(wr.bytes, c, 2);
                        }
                        else  // array: "0x..." hex bytes
                        {
                            std::string s = v.value_or(std::string());
                            if (s.size() > 1 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
                                s = s.substr(2);
                            for (size_t i = 0; i + 1 < s.size(); i += 2)
                                wr.bytes.push_back(uint8_t(std::strtoul(s.substr(i, 2).c_str(), nullptr, 16)));
                        }
                        if (wr.bytes.empty() || !InImage(wr.address, wr.bytes.size()))
                            continue;
                        if (InCode(wr.address))
                            p.codeWrites++;
                        else
                            p.writes.push_back(std::move(wr));
                    }
                }
                pf.patches.push_back(std::move(p));
            }
            return pf;
        }

        void SetPatch(Patch& p, bool on);

        // The patch files read again (the menu opened, one added or removed): a patch that's applied keeps its state and
        // what it wrote over (to put it back when it's switched off); one whose file changed under it is put back first.
        void ReadPatchFiles()
        {
            std::map<std::string, Patch> before;
            for (PatchFile& f : s_patchFiles)
                for (Patch& p : f.patches)
                    if (p.applied)
                        before.emplace(f.file + "|" + p.name, std::move(p));
            s_patchFiles.clear();
            std::error_code ec;
            fs::create_directories(PatchesDir(), ec);
            std::vector<fs::path> files;
            for (auto& e : fs::directory_iterator(PatchesDir(), ec))
                if (e.is_regular_file(ec) && Lower(e.path().filename().string()).ends_with(".toml"))
                    files.push_back(e.path());
            std::sort(files.begin(), files.end());
            for (const fs::path& f : files)
            {
                PatchFile pf = ReadPatchFile(f);
                fprintf(stderr, "[mods] patch file %s: %s%zu patches%s\n", pf.file.c_str(), pf.error.empty() ? "" : (pf.error + ", ").c_str(),
                    pf.patches.size(), !pf.titleId.empty() && Lower(pf.titleId) != "454107ec" ? (", for another game (" + pf.titleId + ")").c_str() : "");
                for (Patch& p : pf.patches)
                {
                    auto it = before.find(pf.file + "|" + p.name);
                    if (it == before.end())
                        continue;
                    Patch& old = it->second;
                    bool same = old.writes.size() == p.writes.size();
                    for (size_t i = 0; same && i < p.writes.size(); i++)
                        same = old.writes[i].address == p.writes[i].address && old.writes[i].bytes == p.writes[i].bytes;
                    if (same)
                    {
                        p.applied = true;
                        for (size_t i = 0; i < p.writes.size(); i++)
                            p.writes[i].before = old.writes[i].before;
                    }
                    else
                        SetPatch(old, false);
                    before.erase(it);
                }
                s_patchFiles.push_back(std::move(pf));
            }
            for (auto& [key, old] : before)  // (their files gone: what they wrote put back)
                SetPatch(old, false);
        }

        std::string PatchKey(const std::string& file, const std::string& name) { return file + "|" + name; }

        bool ForThisGame(const PatchFile& f) { return f.error.empty() && (f.titleId.empty() || Lower(f.titleId) == "454107ec"); }

        // A patch's writes into the game's data, or what was there put back.
        void SetPatch(Patch& p, bool on)
        {
            if (!g_memory.base || on == p.applied)
                return;
            for (Write& w : p.writes)
            {
                uint8_t* at = g_memory.base + w.address;
                if (on)
                {
                    w.before.assign(at, at + w.bytes.size());
                    memcpy(at, w.bytes.data(), w.bytes.size());
                }
                else if (w.before.size() == w.bytes.size())
                    memcpy(at, w.before.data(), w.before.size());
            }
            p.applied = on;
            fprintf(stderr, "[mods] patch \"%s\": %s (%zu writes%s)\n", p.name.c_str(), on ? "on" : "off", p.writes.size(),
                p.codeWrites ? ", its code writes do nothing here" : "");
        }

        // ---------------------------------------------------------------- the menu's state
        struct State
        {
            std::vector<ModRow> mods;
            std::set<int> cheats;          // the game's, on
            std::set<std::string> patches; // PatchKey, on
            textures::Options tex;
            bool operator==(const State&) const = default;
        };
        State s_saved, s_draft;
        std::vector<std::string> s_foundOff;
        std::map<std::string, ModInfo> s_info;  // as last walked
        bool s_started = false;                 // ImageLoaded: the game is running (cheats and patches act)
        std::string s_note;                     // the last import's or removal's outcome
        bool s_noteBad = false;
        int s_pick = 0;                         // the mod "Order and remove" acts on
        std::string s_confirm;                  // a removal waiting for its second tap ("mod:<name>", "patch:<file>")
        double s_confirmUntil = 0;
        std::deque<std::string> s_helps;        // this frame's help lines (FocusedHelp keeps their pointers)

        const char* Help(std::string s)
        {
            s_helps.push_back(std::move(s));
            return s_helps.back().c_str();
        }

        void ReadOptions(State& st)
        {
            std::ifstream in(OptionsFile());
            std::string line;
            while (std::getline(in, line))
            {
                while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
                    line.pop_back();
                const size_t eq = line.find('=');
                if (eq == std::string::npos)
                    continue;
                const std::string k = line.substr(0, eq), v = line.substr(eq + 1);
                const bool on = v == "1";
                if (k == "textures") st.tex.packs = on;
                else if (k == "dump") st.tex.dump = on;
                else if (k == "half") st.tex.half = on;
                else if (k.rfind("cheat.", 0) == 0 && on) st.cheats.insert(std::atoi(k.c_str() + 6));
                else if (k.rfind("patch.", 0) == 0 && on) st.patches.insert(k.substr(6));
            }
        }

        bool WriteOptions(const State& st)
        {
            std::ofstream out(OptionsFile(), std::ios::trunc);
            if (!out)
                return false;
            out << "# NFS Carbon for Android: Settings > Mods and cheats (the mods' order is in files/mods/load_order.txt)\n";
            out << "textures=" << st.tex.packs << "\ndump=" << st.tex.dump << "\nhalf=" << st.tex.half << "\n";
            for (int id : st.cheats)
                out << "cheat." << id << "=1\n";
            for (const std::string& p : st.patches)
                out << "patch." << p << "=1\n";
            return bool(out);
        }

        // The patch switches as the files have them, for a file new to the options (its is_enabled).
        void TakeFileDefaults(State& st, const std::set<std::string>& known)
        {
            for (const PatchFile& f : s_patchFiles)
                for (const Patch& p : f.patches)
                {
                    const std::string key = PatchKey(f.file, p.name);
                    if (!known.count(key) && p.enabledByFile)
                        st.patches.insert(key);
                }
        }

        void ApplyPatches(const State& st)
        {
            for (PatchFile& f : s_patchFiles)
                for (Patch& p : f.patches)
                    SetPatch(p, ForThisGame(f) && st.patches.count(PatchKey(f.file, p.name)) != 0);
        }

        // The mods on, in order (what the game loads).
        std::vector<std::string> OnList(const std::vector<ModRow>& rows)
        {
            std::vector<std::string> out;
            for (const ModRow& r : rows)
                if (r.on)
                    out.push_back(r.name);
            return out;
        }

        void Reload()
        {
            s_foundOff.clear();
            std::vector<ModRow> disk = ReadOrder(&s_foundOff);
            // The draft keeps its order and switches for the mods still there; new ones at its end.
            std::vector<ModRow> next;
            for (const ModRow& r : s_draft.mods)
                if (std::any_of(disk.begin(), disk.end(), [&](const ModRow& d) { return d.name == r.name; }))
                    next.push_back(r);
            for (const ModRow& d : disk)
                if (std::none_of(next.begin(), next.end(), [&](const ModRow& r) { return r.name == d.name; }))
                    next.push_back(d);
            const bool clean = s_draft.mods == s_saved.mods;
            s_saved.mods = disk;
            s_draft.mods = clean ? disk : next;
            s_info.clear();
            for (const ModRow& r : disk)
                s_info[r.name] = ScanMod(r.name);
            if (s_pick >= int(s_draft.mods.size()))
                s_pick = 0;
        }

        // ---- imports (NfscActivity copies what the picker chose: Pick::Mod a folder, ModZip a .zip, Patches a file,
        // Textures a folder; the outcome comes back here)
        void TakeImports()
        {
            using jni::Pick;
            for (Pick kind : { Pick::Mod, Pick::ModZip, Pick::Patches, Pick::Textures })
            {
                jni::Picked p;
                if (!jni::TakePicked(kind, p))
                    continue;
                if (p.path.empty() && p.error.empty())
                    continue;  // (cancelled)
                const std::string what = fs::path(p.path).filename().string();
                if (!p.error.empty())
                {
                    s_noteBad = true;
                    s_note = std::string(L("No se agregó: ", "Not added: ")) + p.error;
                    continue;
                }
                s_noteBad = false;
                if (kind == Pick::Mod || kind == Pick::ModZip)
                {
                    // On, at the end of the list (the draft and the file: an import is saved at once, as in the MH ports).
                    Reload();
                    for (auto* list : { &s_draft.mods, &s_saved.mods })
                        for (ModRow& r : *list)
                            if (r.name == what)
                                r.on = true;
                    s_foundOff.erase(std::remove(s_foundOff.begin(), s_foundOff.end(), what), s_foundOff.end());
                    WriteOrder(s_saved.mods);
                    const ModInfo& m = s_info[what];
                    s_note = std::string(L("Agregado: ", "Added: ")) + what + " (" + std::to_string(m.keys.size()) + L(" archivos, ", " files, ") +
                        Mb(m.bytes) + L("). Está activado: se carga al reiniciar el juego.", "). It's on: it loads when the game starts again.");
                    if (m.keys.empty())
                    {
                        s_noteBad = true;
                        s_note += L(" OJO: no tiene archivos.", " Careful: it has no files.");
                    }
                    for (int i = 0; i < int(s_draft.mods.size()); i++)
                        if (s_draft.mods[size_t(i)].name == what)
                            s_pick = i;
                }
                else if (kind == Pick::Patches)
                {
                    ReadPatchFiles();
                    int count = 0;
                    for (const PatchFile& f : s_patchFiles)
                        if (f.file == what)
                        {
                            count = int(f.patches.size());
                            if (!f.error.empty())
                                s_noteBad = true, s_note = std::string(L("El archivo no se puede leer: ", "The file can't be read: ")) + f.error;
                            else if (!ForThisGame(f))
                                s_noteBad = true, s_note = std::string(L("Es de otro juego (", "It's for another game (")) + f.titleId +
                                    L("): este es el 454107EC.", "): this one is 454107EC.");
                        }
                    if (!s_noteBad)
                        s_note = std::string(L("Agregado: ", "Added: ")) + what + " (" + std::to_string(count) +
                            L(" trucos). Están apagados: prendé los que quieras y guardá.", " cheats). They're off: turn on the ones you want, then save.");
                }
                else
                {
                    textures::Rescan();
                    s_note = std::string(L("Agregado el pack ", "Added the pack ")) + what +
                        L(": se usa en las texturas que el juego cargue desde ahora (con Usar los packs prendido).",
                          ": used for the textures the game loads from now on (with Use the texture packs on).");
                }
            }
        }

        // ---- rows
        void ModsSection()
        {
            Section(L("MODS", "MODS"));
            Note(L("Cada mod es una carpeta en Android/data/com.nfsc.native/files/mods/, con las carpetas del disco adentro (GLOBAL, CARS, "
                   "FRONTEND, LANGUAGES, TRACKS...): sus archivos reemplazan a los del juego al leerlos, sin tocar el juego instalado. Se "
                   "cargan al iniciar el juego; donde dos cambian el mismo archivo, gana el de más abajo.",
                   "Each mod is a folder in Android/data/com.nfsc.native/files/mods/, with the disc's folders in it (GLOBAL, CARS, FRONTEND, "
                   "LANGUAGES, TRACKS...): its files replace the game's when it reads them, without touching the installed game. They load "
                   "when the game starts; where two change the same file, the lower one wins."));
            if (ActionRow(L("Agregar un mod (.zip)", "Add a mod (.zip)"), L("Elegir", "Choose"),
                    L("Copia un .zip del teléfono a la carpeta de mods (una carpeta con el nombre del .zip). Queda activado.",
                      "Copies a .zip from the phone into the mods folder (a folder named as the .zip). It's on.")))
                jni::PickFile(jni::Pick::ModZip);
            if (ActionRow(L("Agregar un mod (carpeta)", "Add a mod (folder)"), L("Elegir", "Choose"),
                    L("Copia una carpeta del teléfono a la carpeta de mods. Queda activado.", "Copies a folder from the phone into the mods folder. It's on.")))
                jni::PickFile(jni::Pick::Mod);
            const jni::Copy copy = jni::FolderCopy();
            if (copy.running)
            {
                char line[256];
                snprintf(line, sizeof(line), "%s %s · %llu / %llu MB", L("Copiando", "Copying"), copy.file.c_str(),
                    (unsigned long long)(copy.done >> 20), (unsigned long long)(copy.total >> 20));
                Note(line, kNeon);
            }
            if (!s_note.empty())
                Note(s_note.c_str(), s_noteBad ? kHot : kNeon);
            if (!s_foundOff.empty())
            {
                std::string found;
                for (const std::string& n : s_foundOff)
                    found += (found.empty() ? "" : ", ") + n;
                Note(Help(std::string(L("Encontrados en la carpeta de mods y agregados apagados: ", "Found in the mods folder and added off: ")) + found +
                         L(". Prendé los que quieras y guardá.", ". Turn on the ones you want, then save.")),
                    kAmber);
            }
            if (s_draft.mods.empty())
                Note(L("Todavía no hay mods.", "No mods yet."));
            // One switch per mod, in load order.
            std::map<std::string, int> owner;  // a file's mod (the last on wins)
            std::map<std::pair<int, int>, int> shared;
            for (int i = 0; i < int(s_draft.mods.size()); i++)
            {
                const ModRow& r = s_draft.mods[size_t(i)];
                if (!r.on)
                    continue;
                for (const std::string& k : s_info[r.name].keys)
                {
                    if (auto it = owner.find(k); it != owner.end())
                        shared[{ it->second, i }]++;
                    owner[k] = i;
                }
            }
            for (int i = 0; i < int(s_draft.mods.size()); i++)
            {
                ModRow& r = s_draft.mods[size_t(i)];
                const ModInfo& m = s_info[r.name];
                std::string help = std::to_string(i + 1) + ". " + std::to_string(m.keys.size()) + L(" archivos, ", " files, ") + Mb(m.bytes) + ".";
                if (m.index)
                    help += L(" Trae su propio índice del archivo del juego (NFS/ZDIR.BIN).", " It brings its own index of the game's archive (NFS/ZDIR.BIN).");
                if (m.keys.empty())
                    help += L(" No tiene archivos: no cambia nada.", " It has no files: it changes nothing.");
                help += L(" Se carga al iniciar el juego.", " It loads when the game starts.");
                ImGui::PushID(i);
                Toggle(r.name.c_str(), &r.on, Help(help));
                ImGui::PopID();
            }
            for (const auto& [pair, files] : shared)
            {
                const std::string& a = s_draft.mods[size_t(pair.first)].name;
                const std::string& b = s_draft.mods[size_t(pair.second)].name;
                Note(Help(a + L(" y ", " and ") + b + L(" cambian ", " change ") + std::to_string(files) +
                         L(" archivos en común: se usa el de ", " files in common: the one used is ") + b +
                         L(" (más abajo). Para usar el otro, bajalo con Ordenar.", " (lower). To use the other, move it down with Order.")),
                    kAmber);
            }
            if (!s_draft.mods.empty())
            {
                // Order and remove: the mod chosen here, then up, down or remove.
                std::vector<const char*> names;
                for (const ModRow& r : s_draft.mods)
                    names.push_back(r.name.c_str());
                s_pick = std::clamp(s_pick, 0, int(names.size()) - 1);
                Choice(L("Ordenar: el mod", "Order: the mod"), &s_pick, names.data(), int(names.size()),
                    L("Elegí un mod para subirlo, bajarlo o quitarlo.", "Choose a mod to move it up or down or remove it."));
                const int k = s_pick;
                if (ActionRow(L("Subirlo", "Move it up"), L("Subir", "Up"), L("Más arriba se carga antes: pierde donde otro cambia lo mismo.",
                        "Higher loads first: it loses where another changes the same.")) && k > 0)
                {
                    std::swap(s_draft.mods[size_t(k)], s_draft.mods[size_t(k - 1)]);
                    s_pick = k - 1;
                }
                if (ActionRow(L("Bajarlo", "Move it down"), L("Bajar", "Down"), L("Más abajo gana donde dos cambian el mismo archivo.",
                        "Lower wins where two change the same file.")) && k + 1 < int(s_draft.mods.size()))
                {
                    std::swap(s_draft.mods[size_t(k)], s_draft.mods[size_t(k + 1)]);
                    s_pick = k + 1;
                }
                const std::string name = s_draft.mods[size_t(k)].name;
                const bool asking = s_confirm == "mod:" + name && ImGui::GetTime() < s_confirmUntil;
                if (ActionRow(asking ? L("¿Borrarlo? Tocá de nuevo", "Delete it? Tap again") : L("Quitarlo", "Remove it"),
                        asking ? L("Borrar", "Delete") : L("Quitar", "Remove"),
                        L("Borra la carpeta del mod del teléfono (pide un segundo toque).", "Deletes the mod's folder from the phone (asks for a second tap)."),
                        true))
                {
                    if (!asking)
                    {
                        s_confirm = "mod:" + name;
                        s_confirmUntil = ImGui::GetTime() + 5.0;
                    }
                    else
                    {
                        s_confirm.clear();
                        std::error_code ec;
                        fs::remove_all(ModsDir() / name, ec);
                        for (auto* list : { &s_draft.mods, &s_saved.mods })
                            list->erase(std::remove_if(list->begin(), list->end(), [&](const ModRow& r) { return r.name == name; }), list->end());
                        WriteOrder(s_saved.mods);
                        Reload();
                        s_noteBad = bool(ec);
                        s_note = ec ? std::string(L("No se pudo borrar: ", "Could not delete: ")) + ec.message()
                                    : std::string(L("Quitado: ", "Removed: ")) + name + ".";
                        fprintf(stderr, "[mods] removed %s%s\n", name.c_str(), ec ? (": " + ec.message()).c_str() : "");
                    }
                }
            }
            if (ActionRow(L("Volver a buscar mods", "Rescan mods"), L("Buscar", "Rescan"),
                    L("Lee de nuevo la carpeta de mods (si pusiste o sacaste uno a mano).", "Reads the mods folder again (if you put one there or took one out by hand).")))
                Reload();
            if (OnList(s_saved.mods) != OnList(s_ov.boot))
            {
                Note(L("Los mods cambiaron desde que arrancó el juego: se cargan al reiniciarlo.", "The mods changed since the game started: they load when it starts again."),
                    kAmber);
                if (ActionRow(L("Reiniciar el juego", "Restart the game"), L("Reiniciar", "Restart"),
                        L("Cierra el juego y lo abre de nuevo con los mods guardados. Lo que no guardaste en el juego se pierde.",
                          "Closes the game and opens it again with the saved mods. What you didn't save in the game is lost."), true))
                    jni::RestartGame();
            }
        }

        void CheatsSection()
        {
            Section(L("TRUCOS DEL JUEGO", "THE GAME'S CHEATS"));
            Note(L("Los trucos del propio juego (los códigos de la 360 en la pantalla de inicio), prendidos desde acá. Actúan al guardar y "
                   "siguen al reiniciar mientras estén prendidos; los interruptores no se graban en tu partida. Solo para un jugador.",
                   "The game's own cheats (the 360's codes at the title screen), switched on from here. They act once saved and stay on "
                   "after a restart while switched on; the switches aren't written into your save. Single player only."));
            if (region::IsPalEs())
                Note(L("No disponibles con el disco europeo (PAL) por ahora.", "Not available with the European (PAL) disc yet."), kHot);
            else if (s_started && s_tableSeen.load() == 0)
                Note(L("El juego todavía no armó su lista de trucos: actúan en un momento.", "The game hasn't set up its cheat list yet: they act in a moment."));
            ImGui::BeginDisabled(region::IsPalEs());
            bool hiddenShown = false;
            for (const GameCheat& c : kGameCheats)
            {
                if (!c.offered && !hiddenShown)
                {
                    hiddenShown = true;
                    Note(L("Estos tres el juego los trae en su lista pero la 360 no los ofrecía (de otras consolas o promociones):",
                           "The game has these three in its list but the 360 didn't offer them (other consoles' or promotions'):"));
                }
                bool on = s_draft.cheats.count(c.id) != 0;
                ImGui::PushID(100 + c.id);
                if (Toggle(L(c.es, c.en), &on, c.helpEs ? L(c.helpEs, c.helpEn) : L("Un vinilo de los que el juego trae en su lista de trucos.",
                                                                                     "A vinyl the game has in its cheat list.")))
                {
                    if (on)
                        s_draft.cheats.insert(c.id);
                    else
                        s_draft.cheats.erase(c.id);
                }
                ImGui::PopID();
            }
            // Cash: what Castrol cash's code gives (its event: the career's cash, plus what it says), at each press (not a
            // switch; not waiting for SAVE): its 10,000, or more.
            static const int kAmounts[] = { 10000, 100000, 1000000 };
            static const char* kAmountNames[] = { "10.000", "100.000", "1.000.000" };
            static const char* kAmountNamesEn[] = { "10,000", "100,000", "1,000,000" };
            Choice(L("Dinero: cuánto suma", "Cash: how much it adds"), &s_cashPick, P().lang == Lang::Es ? kAmountNames : kAmountNamesEn, 3,
                L("10.000 es lo que da el código de la 360 «Castrol Cash» (↓ ↑ ← ↓ → ↑ X B).",
                  "10,000 is what the 360's «Castrol Cash» code gives (↓ ↑ ← ↓ → ↑ X B)."));
            s_cashPick = std::clamp(s_cashPick, 0, 2);
            if (ActionRow(L("Dinero de la carrera", "Career cash"), L("Sumar", "Add"),
                    L("Suma esa cantidad al dinero de la carrera profesional, como el código de Castrol, cada vez que lo tocás (al volver al "
                      "juego). Queda en tu partida cuando el juego la guarda.",
                      "Adds that much to the career's cash, as Castrol's code does, each time you tap it (when back in the game). It stays "
                      "in your save when the game saves it.")))
            {
                s_cashAsked += kAmounts[s_cashPick];
                s_noteBad = false;
                s_note = std::string(L("Dinero: +", "Cash: +")) + (P().lang == Lang::Es ? kAmountNames : kAmountNamesEn)[s_cashPick] +
                    L(" al volver al juego.", " when back in the game.");
                fprintf(stderr, "[mods] cash asked: +%d\n", kAmounts[s_cashPick]);
            }
            ImGui::EndDisabled();
        }

        void PatchesSection()
        {
            Section(L("TRUCOS DE ARCHIVOS (XENIA)", "CHEAT FILES (XENIA)"));
            Note(L("Archivos de parches de Xenia para este juego (454107EC - Need for Speed Carbon.patch.toml) en "
                   "Android/data/com.nfsc.native/files/patches/. Actúan al guardar. Los que cambian el código del juego no hacen nada acá: "
                   "este port corre el código ya traducido.",
                   "Xenia patch files for this game (454107EC - Need for Speed Carbon.patch.toml) in "
                   "Android/data/com.nfsc.native/files/patches/. They act once saved. Those that change the game's code do nothing here: "
                   "this port runs the code already translated."));
            if (ActionRow(L("Agregar trucos (.patch.toml)", "Add cheats (.patch.toml)"), L("Elegir", "Choose"),
                    L("Copia un archivo de parches de Xenia del teléfono a la carpeta patches. Sus trucos quedan apagados.",
                      "Copies a Xenia patch file from the phone into the patches folder. Its cheats start off.")))
                jni::PickFile(jni::Pick::Patches);
            if (s_patchFiles.empty())
                Note(L("Todavía no hay archivos de trucos.", "No cheat files yet."));
            int row = 0;
            for (PatchFile& f : s_patchFiles)
            {
                std::string head = f.file;
                if (!f.error.empty())
                    head += std::string(L(": no se puede leer (", ": can't be read (")) + f.error + ")";
                else if (!ForThisGame(f))
                    head += std::string(L(": es de otro juego (", ": for another game (")) + f.titleId + ")";
                Note(Help(head), f.error.empty() && ForThisGame(f) ? kText : kHot);
                ImGui::BeginDisabled(!ForThisGame(f));
                for (Patch& p : f.patches)
                {
                    const std::string key = PatchKey(f.file, p.name);
                    bool on = s_draft.patches.count(key) != 0;
                    std::string help = p.desc.empty() ? std::string(L("Un truco de Xenia.", "A Xenia cheat.")) : p.desc;
                    if (!p.author.empty())
                        help += std::string(L(" Autor: ", " Author: ")) + p.author + ".";
                    if (p.codeWrites && p.writes.empty())
                        help += L(" Cambia solo el código del juego: acá no hace nada.", " It only changes the game's code: it does nothing here.");
                    else if (p.codeWrites)
                        help += L(" Parte de lo que cambia es código del juego, que acá no hace nada.", " Part of what it changes is the game's code, which does nothing here.");
                    ImGui::PushID(1000 + row++);
                    if (Toggle(p.name.c_str(), &on, Help(help)))
                    {
                        if (on)
                            s_draft.patches.insert(key);
                        else
                            s_draft.patches.erase(key);
                    }
                    ImGui::PopID();
                }
                ImGui::EndDisabled();
                const bool asking = s_confirm == "patch:" + f.file && ImGui::GetTime() < s_confirmUntil;
                ImGui::PushID(1000 + row++);
                if (ActionRow(asking ? L("¿Borrar el archivo? Tocá de nuevo", "Delete the file? Tap again") : L("Quitar este archivo", "Remove this file"),
                        asking ? L("Borrar", "Delete") : L("Quitar", "Remove"), Help(std::string(L("Borra ", "Deletes ")) + f.file + L(" del teléfono.", " from the phone.")),
                        true))
                {
                    if (!asking)
                    {
                        s_confirm = "patch:" + f.file;
                        s_confirmUntil = ImGui::GetTime() + 5.0;
                    }
                    else
                    {
                        s_confirm.clear();
                        for (Patch& p : f.patches)
                            SetPatch(p, false);
                        std::error_code ec;
                        fs::remove(PatchesDir() / f.file, ec);
                        const std::string file = f.file;
                        for (auto* st : { &s_draft, &s_saved })
                            for (auto it = st->patches.begin(); it != st->patches.end();)
                                it = it->rfind(file + "|", 0) == 0 ? st->patches.erase(it) : std::next(it);
                        WriteOptions(s_saved);
                        s_note = std::string(L("Quitado: ", "Removed: ")) + file + ".";
                        s_noteBad = false;
                        ReadPatchFiles();
                        ImGui::PopID();
                        return;  // (the list changed under the loop)
                    }
                }
                ImGui::PopID();
            }
        }

        void TexturesSection()
        {
            Section(L("PACKS DE TEXTURAS", "TEXTURE PACKS"));
            Note(L("Cada pack es una carpeta en Android/data/com.nfsc.native/files/textures/, con archivos <nombre>.dds o .png: cada uno "
                   "reemplaza a la textura del juego de ese nombre (16 letras y números), del tamaño que sea. Los nombres salen de volcar "
                   "las texturas: van a textures/dump/ a medida que el juego las dibuja. Cada textura ocupa memoria al dibujarse.",
                   "Each pack is a folder in Android/data/com.nfsc.native/files/textures/, with <name>.dds or .png files: each one replaces "
                   "the game's texture of that name (16 letters and digits), at any size. The names come from dumping the textures: they go "
                   "to textures/dump/ as the game draws them. Each texture takes memory as it's drawn."));
            if (ActionRow(L("Agregar un pack (carpeta)", "Add a pack (folder)"), L("Elegir", "Choose"),
                    L("Copia una carpeta del teléfono a la carpeta textures.", "Copies a folder from the phone into the textures folder.")))
                jni::PickFile(jni::Pick::Textures);
            const textures::Counts c = textures::Stats();
            std::string packs = c.packs ? std::to_string(c.packs) + L(" packs (", " packs (") + c.names + "), " + std::to_string(c.files) +
                                              L(" texturas.", " textures.")
                                        : std::string(L("No hay packs.", "No packs."));
            Toggle(L("Usar los packs de texturas", "Use the texture packs"), &s_draft.tex.packs,
                Help(packs + L(" Al guardar: las texturas ya dibujadas cambian cuando el juego las vuelve a cargar (otra carrera o zona).",
                               " Once saved: textures already drawn change when the game loads them again (another race or area).")));
            static const char* sizeEs[] = { "Completo", "Mitad" };
            static const char* sizeEn[] = { "Full", "Half" };
            int half = s_draft.tex.half ? 1 : 0;
            if (Choice(L("Tamaño de las texturas del pack", "Pack texture size"), &half, P().lang == Lang::Es ? sizeEs : sizeEn, 2,
                    L("Mitad: las texturas del pack a la mitad de ancho y alto, un cuarto de la memoria, para un teléfono justo de memoria (solo "
                      "las que miden el doble del juego o más).",
                      "Half: the pack's textures at half their width and height, a quarter of the memory, for a phone short of it (only those "
                      "twice the game's size or more).")))
                s_draft.tex.half = half == 1;
            Toggle(L("Volcar las texturas del juego", "Dump the game's textures"), &s_draft.tex.dump,
                L("Guarda cada textura que el juego dibuja en textures/dump/<nombre>.dds (una vez cada una), para hacer un pack. Usa espacio: "
                  "apagalo al terminar. Solo las texturas comunes (DXT1, DXT3, DXT5 y 32 bits).",
                  "Saves each texture the game draws to textures/dump/<name>.dds (once each), to make a pack. It takes space: turn it off when "
                  "done. Only the usual textures (DXT1, DXT3, DXT5 and 32-bit)."));
            char line[160];
            snprintf(line, sizeof(line), "%s %d · %s %d", L("Reemplazadas en esta sesión:", "Replaced this session:"), c.replaced,
                L("volcadas:", "dumped:"), c.dumped);
            Note(line);
            if (ActionRow(L("Volver a buscar packs", "Rescan packs"), L("Buscar", "Rescan"),
                    L("Lee de nuevo la carpeta textures.", "Reads the textures folder again.")))
                textures::Rescan();
        }
    }

    fs::path FilesDir()
    {
        if (const char* x = std::getenv("XDG_DATA_HOME"); x && *x)
            return fs::path(x).parent_path();
        return DataDir().parent_path();
    }

    void Init()
    {
        std::error_code ec;
        for (const fs::path& d : { ModsDir(), PatchesDir(), FilesDir() / "textures" })
            fs::create_directories(d, ec);
        ReadOptions(s_saved);
        s_saved.mods = ReadOrder(&s_foundOff);
        ReadPatchFiles();
        {
            std::set<std::string> known = s_saved.patches;
            // (a file never seen: its is_enabled, as Xenia; seen ones keep the saved switches)
            std::ifstream in(OptionsFile());
            const bool fresh = !in;
            if (fresh)
                TakeFileDefaults(s_saved, known);
        }
        s_draft = s_saved;
        textures::Opt() = s_saved.tex;
        textures::Rescan();
        // The overlay: the mods on, first to last (a later one's file wins).
        s_ov.boot = s_saved.mods;
        for (const ModRow& r : s_saved.mods)
        {
            if (!r.on)
                continue;
            const fs::path root = ModRoot(r.name);
            int n = 0;
            std::error_code walk, one;
            for (auto it = fs::recursive_directory_iterator(root, walk); !walk && it != fs::recursive_directory_iterator(); it.increment(walk))
            {
                const std::string key = Upper(fs::relative(it->path(), root, one).generic_string());
                if (it->is_directory(one))
                    s_ov.dirs[key] = it->path();
                else if (it->is_regular_file(one))
                {
                    s_ov.files[key] = it->path();
                    n++;
                }
            }
            s_ov.mods++;
            fprintf(stderr, "[mods] %s: %d files over the disc\n", r.name.c_str(), n);
        }
        if (!s_ov.files.empty())
            vfs::SetDiscOverlay(DiscOverlay);
        fprintf(stderr, "[mods] %d mods on of %zu (%zu files); cheats on: %zu; patch files: %zu; texture packs %s%s\n", s_ov.mods,
            s_saved.mods.size(), s_ov.files.size(), s_saved.cheats.size(), s_patchFiles.size(), s_saved.tex.packs ? "on" : "off",
            s_saved.tex.dump ? ", dumping" : "");
        for (const ModRow& r : s_saved.mods)
            s_info[r.name] = ScanMod(r.name);
    }

    void ImageLoaded()
    {
        s_started = true;
        ApplyPatches(s_saved);
    }

    void Update()
    {
        TakeImports();
        // The saved switches, for the game's frame (game/carbon/cheats.cpp, on the game's thread).
        uint32_t want = 0;
        for (const GameCheat& c : kGameCheats)
            if (s_saved.cheats.count(c.id))
                want |= 1u << c.id;
        s_cheatsWanted.store(want, std::memory_order_relaxed);
    }

    uint32_t CheatsWanted() { return s_started ? s_cheatsWanted.load(std::memory_order_relaxed) : 0; }
    int TakeCashAwards() { return std::min(s_cashAsked.exchange(0), 100000000); }
    void NoteCheatTable(bool ready) { s_tableSeen.store(ready ? 1 : 0, std::memory_order_relaxed); }

    void MenuOpened()
    {
        Reload();
        ReadPatchFiles();
        textures::Rescan();
        s_confirm.clear();
    }

    bool Pending() { return !(s_draft == s_saved); }

    void Save()
    {
        if (!Pending())
            return;
        const bool modsChanged = s_draft.mods != s_saved.mods;
        if (modsChanged && !WriteOrder(s_draft.mods))
            ui::Toast(L("No se pudo guardar el orden de los mods.", "Could not save the mods' order."));
        if (!WriteOptions(s_draft))
            ui::Toast(L("No se pudieron guardar los trucos.", "Could not save the cheats."));
        const bool rescan = s_draft.tex.packs && !s_saved.tex.packs;
        s_saved = s_draft;
        s_foundOff.clear();
        textures::Opt() = s_saved.tex;
        if (rescan)
            textures::Rescan();
        if (s_started)
            ApplyPatches(s_saved);
        fprintf(stderr, "[mods] saved: %zu mods (%d on), %zu cheats, %zu patches; packs %d, dump %d, half %d\n", s_saved.mods.size(),
            int(std::count_if(s_saved.mods.begin(), s_saved.mods.end(), [](const ModRow& r) { return r.on; })), s_saved.cheats.size(),
            s_saved.patches.size(), int(s_saved.tex.packs), int(s_saved.tex.dump), int(s_saved.tex.half));
    }

    void Discard()
    {
        s_draft = s_saved;
        s_confirm.clear();
    }

    void TabRows()
    {
        s_helps.clear();
        ModsSection();
        CheatsSection();
        PatchesSection();
        TexturesSection();
    }
}
#endif
