// SpeedBreaker runtime. GPL-3.0-or-later (see COPYING). See report.h.
//
// The system summary at the top of every log and in every report: enough to
// tell a tester's machine from another without asking them anything. The
// host facts are read here; the GPU, the display and the game install come
// from the modules that know them (SetSystemItem).
#include <stdafx.h>
#include "report.h"
#include "internal.h"

#include <user/paths.h>
#include <user/settings.h>

#include <fstream>
#include <set>
#include <sstream>

#ifdef _WIN32
#include <intrin.h>
#else
#include <sys/utsname.h>
#include <unistd.h>
#endif
#ifdef __APPLE__
#include <sys/sysctl.h>
#endif
#ifdef __ANDROID__
#include <dlfcn.h>
#include <elf.h>
#include <link.h>
#include <sys/system_properties.h>
#ifndef NT_GNU_BUILD_ID
#define NT_GNU_BUILD_ID 3
#endif
#endif

#ifndef _WIN32
extern char** environ;
#endif

namespace report
{
    namespace
    {
        std::mutex s_mutex;
        std::vector<std::pair<std::string, std::string>> s_items;  // in the order first set

        // The summary as last logged, for the crash handler (which can't build it).
        char s_logged[24 * 1024];
        std::atomic<bool> s_loggedReady{ false };

        std::string ReadFile(const char* path, size_t limit = 1 << 20)
        {
            std::ifstream in(path, std::ios::binary);
            std::string text;
            if (!in)
                return text;
            text.resize(limit);
            in.read(text.data(), std::streamsize(limit));
            text.resize(size_t(in.gcount()));
            return text;
        }

        std::string Trim(std::string s)
        {
            while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ' || s.back() == '\t'))
                s.pop_back();
            size_t start = s.find_first_not_of(" \t");
            return start == std::string::npos ? std::string() : s.substr(start);
        }

#ifdef __ANDROID__
        // An Android system property ("" when unset).
        std::string Prop(const char* name)
        {
            char value[PROP_VALUE_MAX] = "";
            __system_property_get(name, value);
            return Trim(value);
        }
#endif

        // KEY=value or KEY="value" from an os-release file.
        std::string OsReleaseValue(const std::string& text, const char* key)
        {
            std::istringstream in(text);
            std::string line;
            std::string prefix = std::string(key) + "=";
            while (std::getline(in, line))
                if (line.starts_with(prefix))
                {
                    std::string v = Trim(line.substr(prefix.size()));
                    if (v.size() >= 2 && (v.front() == '"' || v.front() == '\'') && v.back() == v.front())
                        v = v.substr(1, v.size() - 2);
                    return v;
                }
            return {};
        }

        std::string OsReleaseName(const std::string& text)
        {
            std::string name = OsReleaseValue(text, "PRETTY_NAME");
            if (name.empty())
                name = OsReleaseValue(text, "NAME");
            std::string version = OsReleaseValue(text, "VERSION_ID");
            std::string build = OsReleaseValue(text, "BUILD_ID");
            if (!version.empty() && name.find(version) == std::string::npos)
                name += " " + version;
            if (!build.empty())
                name += " (build " + build + ")";
            return name;
        }

#ifdef __APPLE__
        std::string Sysctl(const char* name)
        {
            char value[256];
            size_t size = sizeof(value);
            if (sysctlbyname(name, value, &size, nullptr, 0) != 0 || size == 0)
                return {};
            return Trim(std::string(value, strnlen(value, size)));
        }

        int64_t SysctlInt(const char* name)
        {
            int64_t value = 0;
            size_t size = sizeof(value);
            if (sysctlbyname(name, &value, &size, nullptr, 0) != 0)
                return -1;
            if (size == sizeof(int32_t))
            {
                int32_t v32;
                memcpy(&v32, &value, sizeof(v32));
                return v32;
            }
            return value;
        }
#endif

#ifdef _WIN32
        std::string Utf8(const wchar_t* wide)
        {
            int n = WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
            if (n <= 1)
                return {};
            std::string out(size_t(n - 1), '\0');
            WideCharToMultiByte(CP_UTF8, 0, wide, -1, out.data(), n, nullptr, nullptr);
            return out;
        }

        std::string RegistryString(const wchar_t* key, const wchar_t* value)
        {
            wchar_t buffer[256];
            DWORD size = sizeof(buffer);
            if (RegGetValueW(HKEY_LOCAL_MACHINE, key, value, RRF_RT_REG_SZ, nullptr, buffer, &size) != ERROR_SUCCESS)
                return {};
            return Trim(Utf8(buffer));
        }

        DWORD RegistryNumber(const wchar_t* key, const wchar_t* value)
        {
            DWORD number = 0, size = sizeof(number);
            if (RegGetValueW(HKEY_LOCAL_MACHINE, key, value, RRF_RT_REG_DWORD, nullptr, &number, &size) != ERROR_SUCCESS)
                return 0;
            return number;
        }

        // Windows 10 and 11 both report 10.0: the build tells them apart.
        std::string OsText()
        {
            RTL_OSVERSIONINFOW version{};
            version.dwOSVersionInfoSize = sizeof(version);
            using RtlGetVersionFn = LONG(WINAPI*)(RTL_OSVERSIONINFOW*);
            if (auto get = reinterpret_cast<RtlGetVersionFn>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion")))
                get(&version);
            const wchar_t* key = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
            std::string display = RegistryString(key, L"DisplayVersion");
            std::string edition = RegistryString(key, L"EditionID");
            return std::format("Windows {}{}{}{} (build {}.{}), x64", version.dwBuildNumber >= 22000 ? 11 : 10,
                edition.empty() ? "" : " ", edition, display.empty() ? "" : " " + display, version.dwBuildNumber,
                RegistryNumber(key, L"UBR"));
        }

        std::string MachineText()
        {
            // Lenovo keeps the model's name in SystemVersion ("ThinkPad T14
            // Gen 1") and its type number in SystemProductName.
            const wchar_t* key = L"HARDWARE\\DESCRIPTION\\System\\BIOS";
            std::string text = Trim(RegistryString(key, L"SystemManufacturer") + " " + RegistryString(key, L"SystemProductName"));
            std::string version = RegistryString(key, L"SystemVersion");
            if (!version.empty() && version != "None" && text.find(version) == std::string::npos)
                text += " (" + version + ")";
            return text;
        }

        std::string CpuText()
        {
            int r[4];
            char brand[49] = "";
            __cpuid(r, int(0x80000000));
            if (unsigned(r[0]) >= 0x80000004u)
                for (int i = 0; i < 3; i++)
                {
                    __cpuid(r, int(0x80000002 + i));
                    memcpy(brand + 16 * i, r, 16);
                }
            DWORD bytes = 0;
            GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &bytes);
            std::vector<uint8_t> buffer(bytes);
            size_t cores = 0;
            if (bytes && GetLogicalProcessorInformationEx(RelationProcessorCore,
                    reinterpret_cast<SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buffer.data()), &bytes))
                for (DWORD at = 0; at < bytes;)
                {
                    auto* info = reinterpret_cast<SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buffer.data() + at);
                    cores++;
                    at += info->Size;
                }
            std::string model = Trim(brand);
            return std::format("{}, {} cores / {} threads", model.empty() ? "unknown CPU" : model, cores, std::thread::hardware_concurrency());
        }

        std::string MemoryText()
        {
            constexpr double kGiB = 1024.0 * 1024.0 * 1024.0;
            MEMORYSTATUSEX m{};
            m.dwLength = sizeof(m);
            GlobalMemoryStatusEx(&m);
            return std::format("{:.1f} GB ({:.1f} GB available at startup), commit limit {:.1f} GB", double(m.ullTotalPhys) / kGiB,
                double(m.ullAvailPhys) / kGiB, double(m.ullTotalPageFile) / kGiB);
        }

        // Mains or battery, and Windows' power mode (Settings > System >
        // Power): on the ThinkPad, Best performance ran a race 25% faster
        // than Balanced, on the same settings.
        std::string PowerText()
        {
            std::string text = "power source unknown";
            SYSTEM_POWER_STATUS status{};
            if (GetSystemPowerStatus(&status))
            {
                text = status.ACLineStatus == 1 ? "on AC power" : status.ACLineStatus == 0 ? "on battery" : "power source unknown";
                if (status.BatteryFlag != 128 && status.BatteryFlag != 255 && status.BatteryLifePercent <= 100)
                    text += std::format(", battery {}%", status.BatteryLifePercent);
                if (status.SystemStatusFlag == 1)
                    text += ", battery saver on";
            }
            // powrprof's PowerGetEffectiveOverlayScheme, looked up so that a
            // Windows without it still starts.
            using OverlayFn = DWORD(WINAPI*)(GUID*);
            if (HMODULE powrprof = LoadLibraryExW(L"powrprof.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32))
            {
                GUID overlay{};
                auto get = reinterpret_cast<OverlayFn>(GetProcAddress(powrprof, "PowerGetEffectiveOverlayScheme"));
                if (get && get(&overlay) == ERROR_SUCCESS)
                {
                    std::string id = std::format("{:08x}-{:04x}-{:04x}-{:02x}{:02x}-{:02x}{:02x}{:02x}{:02x}{:02x}{:02x}", overlay.Data1,
                        overlay.Data2, overlay.Data3, overlay.Data4[0], overlay.Data4[1], overlay.Data4[2], overlay.Data4[3],
                        overlay.Data4[4], overlay.Data4[5], overlay.Data4[6], overlay.Data4[7]);
                    const char* mode = id == "00000000-0000-0000-0000-000000000000"   ? "Balanced"
                                       : id == "ded574b5-45a0-4f42-8737-46345c09c238" ? "Best performance"
                                       : id == "961cc777-2547-4f9d-8174-7d86181b8a7a" ? "Best power efficiency"
                                                                                        : nullptr;
                    text += mode ? std::format("; power mode {}", mode) : std::format("; power mode overlay {}", id);
                }
                FreeLibrary(powrprof);
            }
            return text;
        }
#else
        std::string OsText()
        {
            struct utsname u{};
            uname(&u);
            // As strings up to their NUL: std::format takes a char array whole, NULs and all, and the NUL after
            // "Linux" ended the summary there in the log (fputs) and the crash reports (nfsc-registro, 2026-11-28).
            std::string kernel = std::format("{} {} {}", std::string_view(u.sysname), std::string_view(u.release), std::string_view(u.machine));
#ifdef __ANDROID__
            // The phone's Android, from its build properties (no serials, no account: the release, the API level,
            // the security patch and the firmware's build name, the same for every phone of that model and update).
            return std::format("Android {} (API {}, security patch {}, build {}), {}", Prop("ro.build.version.release"),
                Prop("ro.build.version.sdk"), Prop("ro.build.version.security_patch"), Prop("ro.build.display.id"), kernel);
#endif
#if defined(__APPLE__) && TARGET_OS_IOS
            return std::format("{} {} ({}), {}", Sysctl("hw.machine").starts_with("iPad") ? "iPadOS" : "iOS",
                Sysctl("kern.osproductversion"), Sysctl("kern.osversion"), kernel);
#elif defined(__APPLE__)
            return std::format("macOS {} ({}), {}", Sysctl("kern.osproductversion"), Sysctl("kern.osversion"), kernel);
#else
            std::string os = OsReleaseName(ReadFile("/etc/os-release"));
            // A distrobox/toolbox container shows the host's root at /run/host:
            // the host (SteamOS) is what the tester knows, the container what
            // the game was built in.
            std::string host = OsReleaseName(ReadFile("/run/host/etc/os-release"));
            if (!host.empty() && host != os)
                return std::format("{}, {}; in a container: {}", host, kernel, os.empty() ? "Linux" : os);
            return std::format("{}, {}", os.empty() ? "Linux" : os, kernel);
#endif
        }

        std::string MachineText()
        {
#ifdef __ANDROID__
            // The model and its chip (SoC) as Android names them: "samsung SM-S938U1 (pa3q), SoC Qualcomm SM8750 (sun)".
            {
            std::string text = Prop("ro.product.manufacturer") + " " + Prop("ro.product.model") + " (" + Prop("ro.product.device") + ")";
            std::string soc = Trim(Prop("ro.soc.manufacturer") + " " + Prop("ro.soc.model"));
            std::string board = Prop("ro.board.platform");
            if (board.empty())
                board = Prop("ro.hardware");
            text += ", SoC " + (soc.empty() ? std::string("?") : soc) + (board.empty() ? "" : " (" + board + ")");
            return text;
            }
#endif
#if defined(__APPLE__) && TARGET_OS_IOS
            return Sysctl("hw.machine");  // e.g. iPad14,6 (hw.model is the board name)
#elif defined(__APPLE__)
            return Sysctl("hw.model");
#else
            std::string vendor = Trim(ReadFile("/sys/class/dmi/id/sys_vendor", 256));
            std::string product = Trim(ReadFile("/sys/class/dmi/id/product_name", 256));
            std::string text = Trim(vendor + " " + product);
            // Valve's code names.
            if (vendor == "Valve" && product == "Jupiter")
                text += " (Steam Deck LCD)";
            else if (vendor == "Valve" && product == "Galileo")
                text += " (Steam Deck OLED)";
            else if (vendor == "Valve" && product == "Fremont")
                text += " (Steam Machine)";
            return text;
#endif
        }

        std::string CpuText()
        {
            unsigned logical = std::thread::hardware_concurrency();
#ifdef __APPLE__
            std::string model = Sysctl("machdep.cpu.brand_string");
            int64_t perf = SysctlInt("hw.perflevel0.physicalcpu"), eff = SysctlInt("hw.perflevel1.physicalcpu");
            if (perf > 0 && eff > 0)
                return std::format("{}, {} performance + {} efficiency cores", model, perf, eff);
            return std::format("{}, {} cores / {} threads", model, SysctlInt("hw.physicalcpu"), logical);
#else
            std::string info = ReadFile("/proc/cpuinfo", 4 << 20);
            std::string model;
            std::set<std::pair<std::string, std::string>> cores;
            std::string physical;
            std::istringstream in(info);
            std::string line;
            while (std::getline(in, line))
            {
                size_t colon = line.find(':');
                if (colon == std::string::npos)
                    continue;
                std::string key = Trim(line.substr(0, colon)), value = Trim(line.substr(colon + 1));
                if (key == "model name" && model.empty())
                    model = value;
                else if (key == "physical id")
                    physical = value;
                else if (key == "core id")
                    cores.insert({ physical, value });
            }
#ifdef __ANDROID__
            // ARM's /proc/cpuinfo names no model: the clusters and their top clocks say which chip it is.
            std::string clusters;
            for (int policy = 0; policy < 16; policy++)
            {
                const std::string dir = std::format("/sys/devices/system/cpu/cpufreq/policy{}/", policy);
                const std::string cpus = Trim(ReadFile((dir + "related_cpus").c_str(), 256));
                const std::string top = Trim(ReadFile((dir + "cpuinfo_max_freq").c_str(), 64));
                if (cpus.empty() || top.empty())
                    continue;
                clusters += std::format("{}cpus {} up to {:.2f} GHz", clusters.empty() ? "" : ", ", cpus, std::atof(top.c_str()) / 1e6);
            }
            if (!clusters.empty())
                return std::format("{} cores ({})", logical, clusters);
#endif
            if (cores.empty())
                return std::format("{}, {} threads", model.empty() ? "unknown CPU" : model, logical);
            return std::format("{}, {} cores / {} threads", model.empty() ? "unknown CPU" : model, cores.size(), logical);
#endif
        }

        std::string MemoryText()
        {
            constexpr double kGiB = 1024.0 * 1024.0 * 1024.0;
#ifdef __APPLE__
            return std::format("{:.1f} GB", double(SysctlInt("hw.memsize")) / kGiB);
#else
            std::string info = ReadFile("/proc/meminfo");
            auto field = [&](const char* key) -> double {
                size_t at = info.find(std::string(key) + ":");
                return at == std::string::npos ? -1.0 : std::atof(info.c_str() + at + strlen(key) + 1) * 1024.0;
            };
            double total = field("MemTotal"), available = field("MemAvailable"), swap = field("SwapTotal");
            return std::format("{:.1f} GB ({:.1f} GB available at startup), swap {:.1f} GB", total / kGiB, available / kGiB,
                std::max(swap, 0.0) / kGiB);
#endif
        }
#endif

        // How it was launched: Game Mode, from Steam, in a container.
        std::string SessionText()
        {
            std::vector<std::string> parts;
            auto env = [](const char* name) -> std::string {
                const char* v = std::getenv(name);
                return v ? v : "";
            };
            // What the environment says; whether the game went with Game
            // Mode (NFSMW_GAME_MODE can say otherwise) is on the Display line.
            if (!env("GAMESCOPE_WAYLAND_DISPLAY").empty())
                parts.push_back("under gamescope (GAMESCOPE_WAYLAND_DISPLAY)");
            if (!env("XDG_CURRENT_DESKTOP").empty())
                parts.push_back("XDG_CURRENT_DESKTOP=" + env("XDG_CURRENT_DESKTOP"));
            if (!env("XDG_SESSION_TYPE").empty())
                parts.push_back(env("XDG_SESSION_TYPE") + " session");
            if (!env("SteamGameId").empty() || !env("SteamAppId").empty())
                parts.push_back("launched from Steam");
            if (env("SteamDeck") == "1")
                parts.push_back("SteamDeck=1");
            if (!env("CONTAINER_ID").empty())
                parts.push_back("container " + env("CONTAINER_ID"));
#ifndef _WIN32
            else if (access("/run/.containerenv", F_OK) == 0 || access("/.dockerenv", F_OK) == 0)
                parts.push_back("in a container");
#else
            DWORD sessionId = 0;
            if (ProcessIdToSessionId(GetCurrentProcessId(), &sessionId) && sessionId == 0)
                parts.push_back("session 0 (no desktop: a service or SSH)");
            if (GetSystemMetrics(SM_REMOTESESSION))
                parts.push_back("Remote Desktop");
#endif
            if (!env("NFSMW_LIFELINE_PID").empty())
                parts.push_back("scripts/steamos/speedbreaker.sh");
            std::string text;
            for (const std::string& p : parts)
                text += (text.empty() ? "" : "; ") + p;
            return text.empty() ? "desktop" : text;
        }

        std::string EnvironmentText()
        {
            std::vector<std::string> vars;
#ifdef _WIN32
            if (wchar_t* block = GetEnvironmentStringsW())
            {
                for (const wchar_t* e = block; *e; e += wcslen(e) + 1)
                    if (wcsncmp(e, L"NFSMW_", 6) == 0)
                        vars.push_back(Utf8(e));
                FreeEnvironmentStringsW(block);
            }
#else
            for (char** e = environ; e && *e; e++)
                if (strncmp(*e, "NFSMW_", 6) == 0 || strncmp(*e, "NFSC_", 5) == 0)  // (NFSC_: the Android port's own)
                    vars.push_back(*e);
#endif
            std::sort(vars.begin(), vars.end());
            std::string text;
            for (const std::string& v : vars)
                text += (text.empty() ? "" : " ") + v;
            return text.empty() ? "(no NFSMW_* variables)" : text;
        }

        std::string SettingsText()
        {
            std::string text = std::format("Settings ({}):\n", settings::DefaultPath().string());
            for (const settings::Option& o : settings::Options())
            {
                text += std::format("  {}.{} = {}", o.table, o.key, settings::FormatValue(o.id, settings::GetValue(o.id)));
                if (o.forced)
                    text += "  (not offered in this build: forced)";
                else if (const char* env = settings::EnvOverride(o.id))
                    text += std::format("  (from {}; saved: {})", env, settings::FormatValue(o.id, settings::GetStoredValue(o.id)));
                else if (settings::RestartPending(o.id))
                    text += std::format("  (saved: {}, from the next launch)", settings::FormatValue(o.id, settings::GetStoredValue(o.id)));
                text += '\n';
            }
            std::string error = settings::LastError();
            if (!error.empty())
                text += "  settings.toml: " + error + "\n";
            return text;
        }
    }

#ifdef __ANDROID__
    namespace
    {
        // This library's GNU build id (its .note.gnu.build-id: the same id as the unstripped copy whose symbols name
        // a crash report's frames) and the kit it was built from on the phone (files/libspeedbreaker.id, the
        // builder's: "<kit id> <default.xex SHA-256>").
        std::string LibraryText()
        {
            Dl_info self{};
            if (!dladdr(reinterpret_cast<const void*>(&LibraryText), &self) || !self.dli_fbase)
                return "?";
            struct Found
            {
                const void* base;
                std::string id;
            } found{ self.dli_fbase, {} };
            dl_iterate_phdr([](dl_phdr_info* info, size_t, void* data) -> int {
                Found& f = *static_cast<Found*>(data);
                for (int i = 0; i < info->dlpi_phnum; i++)
                {
                    const ElfW(Phdr)& ph = info->dlpi_phdr[i];
                    if (ph.p_type != PT_LOAD || ph.p_offset != 0 || reinterpret_cast<const void*>(info->dlpi_addr + ph.p_vaddr) != f.base)
                        continue;
                    for (int j = 0; j < info->dlpi_phnum; j++)
                    {
                        const ElfW(Phdr)& note = info->dlpi_phdr[j];
                        if (note.p_type != PT_NOTE)
                            continue;
                        const uint8_t* at = reinterpret_cast<const uint8_t*>(info->dlpi_addr + note.p_vaddr);
                        const uint8_t* end = at + note.p_memsz;
                        while (at + sizeof(ElfW(Nhdr)) <= end)
                        {
                            const auto* n = reinterpret_cast<const ElfW(Nhdr)*>(at);
                            const uint8_t* name = at + sizeof(ElfW(Nhdr));
                            const uint8_t* desc = name + ((n->n_namesz + 3) & ~3u);
                            if (n->n_type == NT_GNU_BUILD_ID && n->n_namesz == 4 && memcmp(name, "GNU", 4) == 0 && desc + n->n_descsz <= end)
                                for (uint32_t k = 0; k < n->n_descsz; k++)
                                    f.id += std::format("{:02x}", desc[k]);
                            at = desc + ((n->n_descsz + 3) & ~3u);
                        }
                    }
                    return 1;
                }
                return 0;
            }, &found);
            std::string file = self.dli_fname ? self.dli_fname : "?";
            if (size_t slash = file.rfind('/'); slash != std::string::npos)
                file = file.substr(slash + 1);
            std::string text = std::format("{}, build id {}", file, found.id.empty() ? "?" : found.id);
            const char* home = std::getenv("HOME");
            std::string built = home ? Trim(ReadFile((std::string(home) + "/libspeedbreaker.id").c_str(), 512)) : std::string();
            text += built.empty() ? ", not built on this phone" : ", built on this phone from kit " + built.substr(0, built.find(' '));
            return text;
        }
    }
#endif

    void SetSystemItem(const char* key, std::string value)
    {
        std::lock_guard lock(s_mutex);
        for (auto& item : s_items)
            if (item.first == key)
            {
                item.second = std::move(value);
                return;
            }
        s_items.emplace_back(key, std::move(value));
    }

    std::string SystemSummary()
    {
        std::string text;
        text += "Build: SpeedBreaker " + std::string(BuildString()) + "\n";
        text += "OS: " + OsText() + "\n";
        if (std::string machine = MachineText(); !machine.empty())
            text += "Machine: " + machine + "\n";
        text += "CPU: " + CpuText() + "\n";
        text += "RAM: " + MemoryText() + "\n";
#ifdef __ANDROID__
        text += "Library: " + LibraryText() + "\n";
#endif
#ifdef _WIN32
        text += "Power: " + PowerText() + "\n";
#endif
        {
            std::lock_guard lock(s_mutex);
            for (const auto& [key, value] : s_items)
                text += key + ": " + value + "\n";
        }
        text += "Session: " + SessionText() + "\n";
        text += "Environment: " + EnvironmentText() + "\n";
        text += "Data: " + GetUserPath().string() + " (logs in logs/" + (portable::Current().Active() ? "; portable mode" : "")
            + "), caches: " + GetCachePath().string() + "\n";
        text += SettingsText();
        return text;
    }

    void LogSystemSummary()
    {
        std::string text = SystemSummary();
        // No NUL in it: a char array formatted whole (VkPhysicalDeviceProperties::deviceName in "GPU", uname's fields)
        // carries its padding, and the first NUL ended the summary in the log (fputs) and in crash reports.
        std::erase(text, '\0');
        std::istringstream in(text);
        std::string line;
        std::string logged;
        while (std::getline(in, line))
            logged += "[system] " + line + "\n";
        fputs(logged.c_str(), stderr);
        if (!s_loggedReady.load(std::memory_order_acquire))
        {
            snprintf(s_logged, sizeof(s_logged), "%s", text.c_str());
            s_loggedReady.store(true, std::memory_order_release);
        }
    }

    namespace detail
    {
        const char* LoggedSystemSummary()
        {
            return s_loggedReady.load(std::memory_order_acquire) ? s_logged : "";
        }
    }
}
