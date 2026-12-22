#include "stl_shim.h"
#include "yuzu/device_tier.h"
// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>

#include <QApplication>
#include <QMessageBox>
#include <cstdlib>
#include <exception>

#include "common/fs/fs_paths.h"
#include "common/fs/path_util.h"
#include "startup_checks.h"

#if YUZU_ROOM
#include <cstring>
#include "dedicated_room/dekubi_room.h"
#endif
#ifdef __unix__
#include "qt_common/gui_settings.h"
#endif

#ifndef _WIN32
#include <sys/resource.h>
#endif

#if defined(__APPLE__)
#include <climits>
#include <cstdlib>
#include <cstring>
#endif

#include "main_window.h"
#include "dekubi/switches_window.h"
#include "yuzu/dekubi/dekubi_ui.h"
#include "yuzu/dekubi/scskiller.h"
#ifdef ENABLE_UPDATE_CHECKER
#include "updater/update_dialog.h"
#endif

#ifdef _WIN32
#include <QScreen>

static void OverrideWindowsFont() {
    // Qt5 chooses these fonts on Windows and they have fairly ugly alphanumeric/cyrillic characters
    // Asking to use "MS Shell Dlg 2" gives better other chars while leaving the Chinese Characters.
    const QString startup_font = QApplication::font().family();
    const QStringList ugly_fonts = {QStringLiteral("SimSun"), QStringLiteral("PMingLiU")};
    if (ugly_fonts.contains(startup_font)) {
        QApplication::setFont(QFont(QStringLiteral("MS Shell Dlg 2"), 9, QFont::Normal));
    }
}
#endif

#ifdef _WIN32
#include <windows.h>

static qreal GetPrimaryWindowsScale() {
    HDC hdc = GetDC(nullptr);
    if (!hdc) {
        return 1.0;
    }
    const int dpi = GetDeviceCaps(hdc, LOGPIXELSX);
    ReleaseDC(nullptr, hdc);
    return dpi > 0 ? static_cast<qreal>(dpi) / 96.0 : 1.0;
}
#endif

static void FitHighDpiScaleToScreen() {
#ifdef _WIN32
    if (qEnvironmentVariableIsSet("QT_SCALE_FACTOR")) {
        return;
    }
    const qreal ratio = GetPrimaryWindowsScale();
    RECT work_area{};
    if (!SystemParametersInfoW(SPI_GETWORKAREA, 0, &work_area, 0)) {
        return;
    }
    const qreal pixels_wide = static_cast<qreal>(work_area.right - work_area.left);
    const qreal pixels_high = static_cast<qreal>(work_area.bottom - work_area.top);
    constexpr qreal minimum_width = 1350.0;
    constexpr qreal minimum_height = 900.0;
    const qreal largest = std::min(pixels_wide / minimum_width, pixels_high / minimum_height);
    qreal fit = 1.0;
    if (ratio > 1.0 && largest < ratio) {
        fit = std::max(1.0, largest) / ratio;
    }
    if (fit < 0.99) {
        qputenv("QT_SCALE_FACTOR", QByteArray::number(fit, 'f', 3));
    }
#endif
}

static Qt::HighDpiScaleFactorRoundingPolicy GetHighDpiRoundingPolicy() {
#ifdef _WIN32
    const qreal real_ratio = GetPrimaryWindowsScale();
    const qreal real_width = static_cast<qreal>(GetSystemMetrics(SM_CXSCREEN));
    const qreal real_height = static_cast<qreal>(GetSystemMetrics(SM_CYSCREEN));
    constexpr qreal minimum_width = 1350.0;
    constexpr qreal minimum_height = 900.0;
    const qreal width_ratio = std::max(1.0, real_width / minimum_width);
    const qreal height_ratio = std::max(1.0, real_height / minimum_height);
    const qreal max_ratio = std::trunc(std::min(width_ratio, height_ratio));
    return max_ratio > real_ratio ? Qt::HighDpiScaleFactorRoundingPolicy::Round
                                  : Qt::HighDpiScaleFactorRoundingPolicy::Floor;
#else
    return Qt::HighDpiScaleFactorRoundingPolicy::PassThrough;
#endif
}

// The NX2 switches are read from the environment (EDEN_NX2_*), which a GUI launch has no way to
// set. nx2_switches.txt holds "NAME=VALUE" lines, one per line, '#' comments. A variable already
// in the real environment always wins, so a launcher script can still override one run; between
// files the later one wins, so the copy next to the executable (shipped with the build) can be
// overridden by %APPDATA%\dekubi\nx2_switches.txt without editing the one that gets replaced.
// Fritchii 6.2, once per switch file: v6.1 tied the GPU threads to the P-cores of hybrid Intel
// CPUs, and players worked around the fps it cost with EDEN_HYBRID_CORES=0. 6.2's default lets
// Windows place them, and the switch would keep it (and the Intel P-cores setting) from applying.
// The line is turned into a comment saying why, a marker line records the check, and a line the
// player adds back afterwards stays. Returns what was done, for the switch summary in the log.
// RetireSwitchLine does it for any one line: `setting` (e.g. "EDEN_HYBRID_CORES=0") becomes a
// comment ending in `why`, `marker` records the check, and `note` is returned when it acted.
static std::string RetireSwitchLine(const std::filesystem::path& path, std::string_view setting,
                                    std::string_view marker, std::string_view why,
                                    std::string_view note) {
    const std::string_view Marker = marker;
    std::ifstream in{path, std::ios::binary};
    if (!in) {
        return {};
    }
    const std::string text{std::istreambuf_iterator<char>(in), {}};
    in.close();
    if (text.find(Marker) != std::string::npos) {
        return {};
    }
    const std::string newline = text.find("\r\n") != std::string::npos ? "\r\n" : "\n";
    std::string out;
    bool retired = false;
    size_t start = 0;
    while (start < text.size()) {
        size_t end = text.find('\n', start);
        const bool last = end == std::string::npos;
        std::string line = text.substr(start, last ? std::string::npos : end - start);
        start = last ? text.size() : end + 1;
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        std::string bare = line;
        bare.erase(std::remove_if(bare.begin(), bare.end(),
                                  [](char c) { return c == ' ' || c == '\t'; }),
                   bare.end());
        if (bare == setting) {
            out += "# " + line + "   (" + std::string{why} + " Remove the # to use it again.)" +
                   newline;
            retired = true;
        } else {
            out += line;
            if (!last) {
                out += newline;
            }
        }
    }
    if (!out.empty() && out.substr(out.size() - newline.size()) != newline) {
        out += newline;
    }
    out += std::string{Marker} + newline;
    std::ofstream file{path, std::ios::binary | std::ios::trunc};
    if (!file || !file.write(out.data(), static_cast<std::streamsize>(out.size()))) {
        return {};
    }
    return retired ? std::string{setting} + " turned off in " + path.filename().string() + " (" +
                         std::string{note} + ")"
                   : std::string{};
}

static std::string RetireHybridCoresOff(const std::filesystem::path& path) {
    return RetireSwitchLine(path, "EDEN_HYBRID_CORES=0", "# Fritchii 6.2 checked EDEN_HYBRID_CORES",
                            "turned off by Fritchii 6.2: no longer needed.",
                            "no longer needed with 6.2");
}

// Dekubi 2.0.5: FRITCHII_HOST_ZSTD=0 was a test for the 2.0.3 Linux crash when entering a game
// (the GCC build). The Clang build (2.0.4) unpacks on the host without it, which is faster.
static std::string RetireHostZstdOff(const std::filesystem::path& path) {
#ifdef _WIN32
    (void)path;
    return {};
#else
    return RetireSwitchLine(path, "FRITCHII_HOST_ZSTD=0", "# Dekubi 2.0.5 checked FRITCHII_HOST_ZSTD",
                            "turned off by Dekubi 2.0.5: the crash it worked around is fixed.",
                            "the 2.0.3 crash it worked around is fixed");
#endif
}

static void ParseSwitchFile(const std::filesystem::path& path,
                            std::map<std::string, std::string>& entries) {
    std::ifstream file{path};
    if (!file) {
        return;
    }
    constexpr const char* blank = " \t\r";
    std::string line;
    while (std::getline(file, line)) {
        line.erase(0, line.find_first_not_of(blank));
        line.erase(line.find_last_not_of(blank) + 1);
        if (line.empty() || line[0] == '#') {
            continue;
        }
        const auto eq = line.find('=');
        if (eq == std::string::npos) {
            continue;
        }
        std::string name = line.substr(0, eq);
        std::string value = line.substr(eq + 1);
        name.erase(name.find_last_not_of(blank) + 1);
        value.erase(0, value.find_first_not_of(blank));
        if (value.size() >= 2 && value.front() == '"' && value.back() == '"') {
            value = value.substr(1, value.size() - 2);
        }
        if (!name.empty()) {
            entries.insert_or_assign(std::move(name), std::move(value));
        }
    }
}

static std::filesystem::path GetSwitchExeDirectory(const char* argv0) {
#ifdef _WIN32
    return Common::FS::GetExeDirectory();
#else
    std::error_code ec;
#ifdef __linux__
    if (auto exe = std::filesystem::read_symlink("/proc/self/exe", ec); !ec) {
        return exe.parent_path();
    }
#endif
    const auto exe = std::filesystem::absolute(argv0, ec);
    return ec ? std::filesystem::path{} : exe.parent_path();
#endif
}

// Built into the Frizti builds so players don't have to set anything: the switches tuned for
// Ocarina of Time. Either nx2_switches.txt overrides any of them (=0 turns one off).
// Not EDEN_NX2_WRITTEN_SSBO_MARK_KIB=64 (built in from v4 to v5.5): writes past its cap were not
// tracked, one of the gaps behind the huge glowing triangles (the other: native compute write
// extents, see BufferCache::ExtentTrust). Castle Town: 43.4/45.0 fps with it, 44.6/43.0 without;
// the triangles still showed without it alone (2026-11-09).
constexpr std::pair<const char*, const char*> BuiltinSwitches[] = {
    {"EDEN_NX2_GRAPHICS_SSBO_BARE", "0"},
    {"EDEN_NX2_ACQUIRE_PRECHECK", "2"},   {"EDEN_NX2_MACRO_SINK", "1"},
    {"EDEN_NX2_COMPUTE_SINK", "1"},       {"EDEN_NX2_RING_PAIRS", "1"},
    {"EDEN_NX2_UBO_INPLACE", "1"},        {"EDEN_NX2_PIPELINE_CLEAN", "1"},
    {"EDEN_NX2_LIST_WAIT_SKIP", "1"},     {"EDEN_NX2_PREFLUSH", "1"},
    {"EDEN_NX2_SEM_FAST", "2"},
    {"EDEN_NX2_READ_THROTTLE", "0"},
    {"EDEN_NX2_TC_CEILING_MIB", "7680"},
    {"EDEN_NX2_JIT_WARM", "1"},
    {"EDEN_NX2_GPU_WAKE", "1"},
    // Fritchii v6.5 built-in GPU front/back, JIT, and OneFollower defaults
    {"FRITCHII_GATHER_ONE_LOCK", "1"},    {"FRITCHII_GATHER_EMPTY_TEST", "1"},
    {"FRITCHII_FENCE_COMMIT_FAST", "1"},  {"FRITCHII_FRONT_RAN_READS", "1"},
    {"FRITCHII_VERTEX_INPUT_COMPACT", "1"}, {"FRITCHII_BIND_ADDR_MEMO", "1"},
    {"FRITCHII_WORKER_SPIN", "20"},       {"FRITCHII_CB_WORDS_BLOCK", "1"},
    {"FRITCHII_BANK_FLAGGED", "1"},
    {"EDEN_NX2_SPLIT", "2"},              {"EDEN_NX2_FENCE_BATCH", "1"},
    // Recompiler
    {"FRITCHII_JIT_INDIRECT_CACHE", "2"}, {"FRITCHII_JIT_RSQRT_ZERO", "2"},
    {"FRITCHII_JIT_NO_FRAME_POINTER", "1"}, {"FRITCHII_JIT_FLAG_BRANCH", "2"},
    {"FRITCHII_JIT_FAR_CODE", "1"},
#if defined(_WIN32) || defined(__clang__)
    // Linux builds use Clang like Fritchii's (2.0.4). The 0x4 jumps first blamed on chaining were
    // the zero-page trim erasing live memory (fixed in 2.0.2).
    {"FRITCHII_JIT_CHAIN", "6"},
#else
    // GCC 13 builds broke chained code on Linux (games jumped to 0x4, 2026-11-23): off with GCC.
    // FRITCHII_JIT_CHAIN=6 in the environment still turns it on for tests.
    {"FRITCHII_JIT_CHAIN", "0"},
#endif
    {"FRITCHII_JIT_BLOCK_LIST", "1"},     {"FRITCHII_JIT_INLINE_CNTPCT", "1"},
    {"FRITCHII_JIT_STATE_REFS", "1"},     {"FRITCHII_JIT_SHARED", "1"},
    {"FRITCHII_STORE_MEMO", "2"},
    // GPU front and back
    {"EDEN_NX2_EXP37", "1"},              {"EDEN_NX2_EXP103", "64"},
    {"EDEN_NX2_EXP123", "3"},             {"EDEN_NX2_LIGHT_TABLE_ARRAYS", "1"},
    {"FRITCHII_MEMSTAGE_TICKS", "1"},     {"FRITCHII_STAMP_READ_PAGES", "2"},
    {"FRITCHII_LIST_COPY_SKIP", "1"},     {"FRITCHII_DISPATCH_WALK_SUMMARY", "1"},
    {"FRITCHII_FRONT_CALL_LEAN", "1"},    {"FRITCHII_FRONT_LIST_LANE", "3"},
    {"FRITCHII_NOTED_FAST", "1"},         {"FRITCHII_FRONT_TRIM_RANGE", "1"},
    {"FRITCHII_FRONT_TRIM_QMD", "1"},     {"FRITCHII_FRONT_ASYNC_TABLE", "1"},
    {"FRITCHII_DEPTH_POOL_BIG", "1"},     {"FRITCHII_RAM_GPU_ENTRIES", "1"},
    {"FRITCHII_SMALL_CARD", "2"},         {"FRITCHII_READ_SIDE_COPY", "3"},
    {"FRITCHII_GPU_SIBLINGS_FREE", "1"},  {"FRITCHII_PACE_FIX", "3"},
    {"FRITCHII_HOST_ZSTD", "3"},
    // One follower (E/R GPU threads)
    {"FRITCHII_ONEF_LEAN", "1"},          {"FRITCHII_ONEF_AHEAD", "0"},
    {"FRITCHII_ONEF_POSTED", "1"},        {"FRITCHII_ONEF_COPY_E", "1"},
    {"FRITCHII_ONEF_UNLEND", "55"},       {"FRITCHII_ONEF_GATHER_E", "1"},
    {"FRITCHII_ONEF_OP_CLEAR", "1"},      {"FRITCHII_ONEF_OP_INVAL", "1"},
    {"FRITCHII_ONEF_POST_FENCE", "1"},    {"FRITCHII_ONEF_FLUSH_E", "1"},
    {"FRITCHII_ONEF_OP_DMA", "1"},        {"FRITCHII_ONEF_OP_LISTKEEP", "1"},
    {"FRITCHII_ONEF_SEM_E", "1"},         {"FRITCHII_ONEF_UNLENT_RESET", "1"},
    {"FRITCHII_ONEF_UNLENT_VALUES", "1"}, {"FRITCHII_ONEF_BIND_SEED", "1"},
    {"FRITCHII_ONEF_OP_DISPATCH", "7"},   {"FRITCHII_ONEF_UNION_FILTER", "1"},
    {"FRITCHII_ONEF_SOFT_RELEASE_E", "1"}, {"FRITCHII_ONEF_POST_FENCE_REPORT", "1"},
    {"FRITCHII_ONEF_CARRY_OPS", "1"},     {"FRITCHII_ONEF_KEY_KEEP", "2"},
    {"FRITCHII_ONEF_CB_LEAN", "3"},       {"FRITCHII_ONEF_DISPATCH_RANGES", "1"},
    {"FRITCHII_ONEF_POST_IDLE", "2"},     {"FRITCHII_ONEF_RAISE_AFTER_LEND", "1"},
    {"FRITCHII_ASYNC_COMPUTE_SKIP", "1"},
    {"FRITCHII_COVERED_RETIRE", "4"},
    {"FRITCHII_COLLECT_LAND_UNDER", "1"},
#ifdef _WIN32
    {"FRITCHII_JIT_PIN", "1"},            {"FRITCHII_JIT_PIN_REGS", "x8,x0"},
    {"FRITCHII_ONEF_PIN", "2"},           {"FRITCHII_GPU_PRIORITY", "2"},
    {"FRITCHII_ZERO_TRIM_BATCH", "1"},    {"FRITCHII_ZERO_TRIM_CHUNK", "1"},
    {"FRITCHII_ZERO_UPLOAD", "1"},        {"FRITCHII_REPORT_WAIT", "1"},
    {"FRITCHII_FENCE_COPY_UNLOCKED", "1"},
#endif
};

static std::string g_switch_summary;
static std::vector<std::pair<std::string, std::string>> g_switch_groups;

std::string Nx2SwitchSummary() {
    return g_switch_summary;
}

std::vector<std::pair<std::string, std::string>> Nx2SwitchGroups() {
    return g_switch_groups;
}

static bool IsTestSwitch(std::string_view name) {
    return name.starts_with("FRITCHII_") || name.starts_with("EDEN_NX2_") ||
           name.starts_with("LICHII_") || name.starts_with("DEKUBI_");
}

bool Nx2IsTestSwitch(std::string_view name) {
    return IsTestSwitch(name);
}

std::filesystem::path Nx2UserSwitchFile() {
#ifdef _WIN32
    const auto app_data = Common::FS::GetAppDataRoamingDirectory();
#else
    const auto app_data = Common::FS::GetDataDirectory("XDG_CONFIG_HOME");
#endif
    return app_data / EDEN_DIR / "nx2_switches.txt";
}

std::filesystem::path Nx2LegacyUserSwitchFile() {
    return Nx2UserSwitchFile().parent_path().parent_path() / EDEN_LEGACY_DIR / "nx2_switches.txt";
}

static void LoadNx2Switches(const char* argv0) {
    std::map<std::string, std::string> from_environment;
#ifdef _WIN32
    char** const environment = _environ;
#else
    char** const environment = environ;
#endif
    for (char** it = environment; it != nullptr && *it != nullptr; ++it) {
        const std::string_view entry{*it};
        const auto eq = entry.find('=');
        if (eq != std::string_view::npos && IsTestSwitch(entry.substr(0, eq))) {
            from_environment.emplace(entry.substr(0, eq), entry.substr(eq + 1));
        }
    }

    std::map<std::string, std::string> entries;
    std::map<std::string, int> origin;
    const auto take = [&](std::map<std::string, std::string>&& file, int source) {
        for (auto& [name, value] : file) {
            origin.insert_or_assign(name, source);
            entries.insert_or_assign(name, std::move(value));
        }
    };
    for (const auto& [name, value] : BuiltinSwitches) {
        entries.emplace(name, value);
        origin.emplace(name, 3);
    }
    for (const auto& [name, value] : DeviceTier::Defaults()) {
        entries[name] = value;
        origin[name] = 3;
    }
    if (const auto exe_dir = GetSwitchExeDirectory(argv0); !exe_dir.empty()) {
        std::map<std::string, std::string> file;
        ParseSwitchFile(exe_dir / "nx2_switches.txt", file);
        take(std::move(file), 2);
    }
    auto user_file = Nx2UserSwitchFile();
    if (!std::filesystem::exists(user_file)) {
        user_file = Nx2LegacyUserSwitchFile();
    }
    std::string hybrid_note = RetireHybridCoresOff(user_file);
    if (const std::string zstd_note = RetireHostZstdOff(user_file); !zstd_note.empty()) {
        hybrid_note += (hybrid_note.empty() ? "" : "; ") + zstd_note;
    }
    {
        std::map<std::string, std::string> file;
        ParseSwitchFile(user_file, file);
        take(std::move(file), 1);
    }

    constexpr const char* SourceNames[] = {"environment", "user nx2_switches.txt",
                                           "nx2_switches.txt next to the exe", "built in"};
    std::vector<std::string> groups(std::size(SourceNames));
    const auto add = [&groups](int source, const std::string& name, const std::string& value) {
        groups[source] += fmt::format("{}{}={}", groups[source].empty() ? "" : ", ", name, value);
    };
    for (const auto& [name, value] : from_environment) {
        add(0, name, value);
    }
    for (const auto& [name, value] : entries) {
        if (!from_environment.contains(name)) {
            add(origin[name], name, value);
        }
    }
    g_switch_summary.clear();
    g_switch_groups.clear();
    for (size_t i = 0; i < groups.size(); ++i) {
        if (!groups[i].empty()) {
            g_switch_summary += fmt::format("{}{}: {}", g_switch_summary.empty() ? "" : "; ",
                                            SourceNames[i], groups[i]);
            g_switch_groups.emplace_back(SourceNames[i], groups[i]);
        }
    }

    if (!hybrid_note.empty()) {
        g_switch_summary += fmt::format("{}{}", g_switch_summary.empty() ? "" : "; ", hybrid_note);
    }

    for (const auto& [name, value] : entries) {
        if (std::getenv(name.c_str()) != nullptr) {
            continue;
        }
#ifdef _WIN32
        _putenv_s(name.c_str(), value.c_str());
#else
        setenv(name.c_str(), value.c_str(), 1);
#endif
    }
}

int main(int argc, char* argv[]) {
    int scs_exit_code = 0;
    if (LichiiUi::HandleScsKillerCli(argc, argv, &scs_exit_code)) {
        return scs_exit_code;
    }
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--prepare-shaders") == 0) {
            qputenv("EDEN_NX2_SCS_STDOUT_PROGRESS", "1");
            qputenv("DEKUBI_ALLOW_MULTIPLE_INSTANCES", "1");
        }
    }
#ifdef _WIN32
    // Single-instance guard: prevent launching a second instance of Dekubi
    HANDLE single_instance_mutex = nullptr;
    if (qgetenv("DEKUBI_ALLOW_MULTIPLE_INSTANCES") != "1") {
        single_instance_mutex = CreateMutexW(nullptr, TRUE, L"Local\\Dekubi_Single_Instance_Mutex");
        if (single_instance_mutex != nullptr && GetLastError() == ERROR_ALREADY_EXISTS) {
            CloseHandle(single_instance_mutex);
            HWND existing_wnd = nullptr;
            EnumWindows([](HWND hwnd, LPARAM lParam) -> BOOL {
                wchar_t title[256];
                if (GetWindowTextW(hwnd, title, 256) > 0) {
                    if (wcsstr(title, L"Dekubi") != nullptr) {
                        *reinterpret_cast<HWND*>(lParam) = hwnd;
                        return FALSE;
                    }
                }
                return TRUE;
            }, reinterpret_cast<LPARAM>(&existing_wnd));
            if (existing_wnd) {
                if (IsIconic(existing_wnd)) {
                    ShowWindow(existing_wnd, SW_RESTORE);
                }
                SetForegroundWindow(existing_wnd);
            }
            return 0;
        }
    }
#endif
#ifdef ENABLE_UPDATE_CHECKER
    // Before the switches are added to the environment, which a restart must not inherit.
    Updater::PrepareLaunch();
#endif
    LoadNx2Switches(argv[0]);
    DeviceTier::Apply();
    LichiiUi::CheckScsDriverUpdateOnStartup();
    // Dekubi: NVIDIA's driver shader cache must hold OoT's ~120,000 prepared pipelines. Its size
    // is a Control Panel setting newer drivers no longer show ("Shader Cache Size"); the driver
    // also reads these variables, for this process only (nothing system-wide changes). A value
    // already set (the player's, or nx2_switches.txt) wins.
    if (LichiiUi::Enabled()) {
        if (!qEnvironmentVariableIsSet("__GL_SHADER_DISK_CACHE_SKIP_CLEANUP")) {
            qputenv("__GL_SHADER_DISK_CACHE_SKIP_CLEANUP", "1");
        }
        if (!qEnvironmentVariableIsSet("__GL_SHADER_DISK_CACHE_SIZE")) {
            qputenv("__GL_SHADER_DISK_CACHE_SIZE", "10737418240"); // 10 GiB
        }
    }
#if YUZU_ROOM
    bool launch_room = false;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--room") == 0) {
            launch_room = true;
        }
    }

    if (launch_room) {
        LaunchRoom(argc, argv, true);
        return 0;
    }
#endif

    bool has_broken_vulkan = false;
    bool is_child = false;
    if (CheckEnvVars(&is_child)) {
        return 0;
    }

    if (StartupChecks(argv[0], &has_broken_vulkan,
                      Settings::values.perform_vulkan_check.GetValue())) {
        return 0;
    }

#ifdef YUZU_CRASH_DUMPS
    Breakpad::InstallCrashHandler();
#endif

    // Init settings params
    QCoreApplication::setOrganizationName(QStringLiteral("eden"));
    QCoreApplication::setApplicationName(QStringLiteral("Dekubi"));

    // Increases the maximum open file limit.
    // TODO: This should be common to all frontends.
#ifdef _WIN32
    // MSVCRT limits this to 2048 for some inexplicable (and likely arcane) reason,
    // so we have to account for that as well.
#ifdef __MSVCRT__
    _setmaxstdio(2048);
#else
    _setmaxstdio(8192);
#endif // __MSVCRT__
#elif defined(__unix__) || defined(__APPLE__)
    // Raise the open file limit to at least 8192, or the hard limit.
    // Most sane systems should not hit the hard limit here.
    struct rlimit rl;
    if (getrlimit(RLIMIT_NOFILE, &rl) == 0) {
        rl.rlim_cur = std::min<rlim_t>(1048576, rl.rlim_max);
        setrlimit(RLIMIT_NOFILE, &rl);
    }
#endif // _WIN32

#if defined(__APPLE__)
    // Convert the relative path to an absolute path before the chdir
    char resolved[PATH_MAX];
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-u") == 0 || strcmp(argv[i], "-input-profile") == 0) {
            ++i;
        } else if (argv[i][0] != '-' && argv[i][0] != '/' && realpath(argv[i], resolved)) {
            argv[i] = strdup(resolved);
        }
    }

    // If you start a bundle (binary) on OSX without the Terminal, the working directory is "/".
    // But since we require the working directory to be the executable path for the location of
    // the user folder in the Qt Frontend, we need to cd into that working directory
    const auto bin_path = Common::FS::GetBundleDirectory() / "..";
    chdir(Common::FS::PathToUTF8String(bin_path).c_str());
#endif

#ifdef __unix__
    // Set the DISPLAY variable in order to open web browsers
    // TODO (lat9nq): Find a better solution for AppImages to start external applications
    if (QString::fromLocal8Bit(qgetenv("DISPLAY")).isEmpty()) {
        qputenv("DISPLAY", ":0");
    }

    if (GraphicsBackend::GetForceX11() && qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM"))
        qputenv("QT_QPA_PLATFORM", "xcb");

    // Fix the Wayland appId. This needs to match the name of the .desktop file without the .desktop
    // suffix.
    QGuiApplication::setDesktopFileName(QStringLiteral("io.github.zortos293.lichii"));
#endif

    // Dekubi: Windows' own scale (125%, 150%, 175%), as large as the screen leaves the windows
    // the room they were laid out for (1350x900, the rounding's minimum below). The rounding
    // turned a 4K screen at 150% into 200% and 125% into 100%; passing a large scale through as
    // is left a 1440p screen at 175% only ~820 units tall, below Game Settings' OK button.
    auto rounding_policy = GetHighDpiRoundingPolicy();
    if (LichiiUi::Enabled()) {
        rounding_policy = Qt::HighDpiScaleFactorRoundingPolicy::PassThrough;
        FitHighDpiScaleToScreen();
    }
    QApplication::setHighDpiScaleFactorRoundingPolicy(rounding_policy);

#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
    // Disables the "?" button on all dialogs. Disabled by default on Qt6.
    QCoreApplication::setAttribute(Qt::AA_DisableWindowContextHelpButton);
#endif

    // Enables the core to make the qt created contexts current on std::threads
    QCoreApplication::setAttribute(Qt::AA_DontCheckOpenGLContextThreadAffinity);

#ifdef _WIN32
    QApplication::setStyle(QStringLiteral("windowsvista"));
#endif

    QApplication app(argc, argv);

#ifdef _WIN32
    OverrideWindowsFont();
#endif

    // Workaround for QTBUG-85409, for Suzhou numerals the number 1 is actually \u3021
    // so we can see if we get \u3008 instead
    // TL;DR all other number formats are consecutive in unicode code points
    // This bug is fixed in Qt6, specifically 6.0.0-alpha1
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
    const QLocale locale = QLocale::system();
    if (QStringLiteral("\u3008") == locale.toString(1)) {
        QLocale::setDefault(QLocale::system().name());
    }
#endif

    // Qt changes the locale and causes issues in float conversion using std::to_string() when
    // generating shaders
    setlocale(LC_ALL, "C");

    try {
        MainWindow main_window{has_broken_vulkan};
        main_window.show();
        app.connect(&app, &QGuiApplication::applicationStateChanged, &main_window,
                    &MainWindow::OnAppFocusStateChanged);
        return app.exec();
    } catch (const std::exception& exception) {
        QMessageBox::critical(nullptr, QObject::tr("Dekubi startup stopped"),
                              QString::fromUtf8(exception.what()));
        return EXIT_FAILURE;
    }
}

