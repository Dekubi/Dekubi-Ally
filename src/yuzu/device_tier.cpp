#include "yuzu/device_tier.h"

#include <cstdint>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <dxgi.h>
#else
#include <fstream>
#include <sstream>
#include <sys/sysinfo.h>
#include <unistd.h>
#include <cstdlib>
#endif

namespace DeviceTier {
namespace {
void SetDefault(const char* key, const char* value) {
#ifdef _WIN32
    if (GetEnvironmentVariableA(key, nullptr, 0) == 0) {
        SetEnvironmentVariableA(key, value);
        _putenv_s(key, value);
    }
#else
    if (std::getenv(key) == nullptr) {
        setenv(key, value, 0);
    }
#endif
}

std::string ProductName() {
#ifdef _WIN32
    char buf[256]{};
    DWORD size = sizeof(buf);
    if (RegGetValueA(HKEY_LOCAL_MACHINE, "HARDWARE\\DESCRIPTION\\System\\BIOS", "SystemProductName",
                     RRF_RT_REG_SZ, nullptr, buf, &size) != ERROR_SUCCESS) {
        return {};
    }
    return buf;
#else
    std::ifstream file("/sys/class/dmi/id/product_name");
    if (!file.is_open()) {
        file.open("/sys/devices/virtual/dmi/id/product_name");
    }
    if (file.is_open()) {
        std::string line;
        if (std::getline(file, line)) {
            return line;
        }
    }
    return {};
#endif
}

#ifndef _WIN32
std::string BoardName() {
    std::ifstream file("/sys/class/dmi/id/board_name");
    if (!file.is_open()) {
        file.open("/sys/devices/virtual/dmi/id/board_name");
    }
    if (file.is_open()) {
        std::string line;
        if (std::getline(file, line)) {
            return line;
        }
    }
    return {};
}

std::uint64_t TotalSystemRam() {
    struct sysinfo info{};
    if (sysinfo(&info) == 0) {
        return static_cast<std::uint64_t>(info.totalram) * info.mem_unit;
    }
    return 0;
}
#endif

std::uint64_t DedicatedVram() {
#ifdef _WIN32
    std::uint64_t best = 0;
    IDXGIFactory1* factory = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory)))) {
        return 0;
    }
    IDXGIAdapter1* adapter = nullptr;
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
        DXGI_ADAPTER_DESC1 desc{};
        if (SUCCEEDED(adapter->GetDesc1(&desc)) && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) &&
            desc.DedicatedVideoMemory > best) {
            best = desc.DedicatedVideoMemory;
        }
        adapter->Release();
    }
    factory->Release();
    return best;
#else
    return 0;
#endif
}

bool Contains(const std::string& s, const char* needle) {
    return s.find(needle) != std::string::npos;
}

const char* DetectTier() {
    constexpr std::uint64_t GiB = 1024ull * 1024ull * 1024ull;
#ifdef _WIN32
    MEMORYSTATUSEX mem{};
    mem.dwLength = sizeof(mem);
    GlobalMemoryStatusEx(&mem);
    const std::uint64_t ram = mem.ullTotalPhys;
    const std::uint64_t vram = DedicatedVram();
#else
    const std::uint64_t ram = TotalSystemRam();
    const std::uint64_t vram = 0;
    const std::string board = BoardName();
#endif
    const std::string model = ProductName();
    const bool ally = Contains(model, "ROG Ally") || Contains(model, "RC71") || Contains(model, "RC72")
#ifndef _WIN32
                      || Contains(board, "RC71") || Contains(board, "RC72")
#endif
                      ;
    const bool deck = Contains(model, "Jupiter") || Contains(model, "Galileo") || Contains(model, "Steam Deck")
#ifndef _WIN32
                      || Contains(board, "Jupiter") || Contains(board, "Galileo")
#endif
                      ;
    const bool legion = Contains(model, "Legion Go") || Contains(model, "83E1")
#ifndef _WIN32
                        || Contains(board, "83E1")
#endif
                        ;
    const bool other_handheld = Contains(model, "AYANEO") || Contains(model, "AyaNeo") ||
                                Contains(model, "G161") || Contains(model, "GPD") ||
                                Contains(model, "Claw");
    if (deck) {
        return "deck";
    }
    if (ally || legion || other_handheld) {
        return "ally";
    }
    if (ram <= 9 * GiB || (vram != 0 && vram <= 4 * GiB + GiB / 2)) {
        return "low";
    }
    if (vram != 0 && vram <= 8 * GiB + GiB / 2) {
        return "mid";
    }
    return "high";
}

const std::string& Tier() {
    static const std::string tier = DetectTier();
    return tier;
}
} // namespace

std::vector<std::pair<std::string, std::string>> Defaults() {
    // Fritchii v6.5's proven core speed & memory defaults live in fritchii_switch_defaults.cpp.
    // Do NOT force experimental/unshipped switches here (e.g. FRITCHII_OCCLUSION_VISIBLE=1
    // conflicts with v6.5's FRITCHII_OCCL_FLAG=3 and hides opaque world geometry in Castle Town).
    // Only apply universal memory discipline + per-device hardware tier tuning below.
    std::vector<std::pair<std::string, std::string>> out = {
        {"EDEN_NX2_SEC_RESERVE", "1"},
        {"EDEN_NX2_ZERO_TRIM", "1"},
        {"EDEN_NX2_ZERO_TRIM_IDLE", "1"},
        // Faster shader translation, same SPIR-V. Set here: editing the pass would change the shader
        // stamp, and players would prepare every pipeline again.
        {"EDEN_NX2_SSA_BLOCK_VALUES", "1"},
    };

    const std::string& tier = Tier();
    if (tier == "deck") {
        out.emplace_back("EDEN_NX2_TC_CEILING_MIB", "2560");
        out.emplace_back("EDEN_NX2_WARM_THREADS", "2");
        out.emplace_back("FRITCHII_ONEF_AMD", "0");
        out.emplace_back("EDEN_NX2_HANDHELD_IGPU_LIMIT", "1300");
        out.emplace_back("EDEN_NX2_GPU_WATCHDOG", "45"); // 2.0.7, Lichii 386: frozen GPU closes
        // 2.0.8: the collector skips images it may not delete before they use up its pass.
        out.emplace_back("FRITCHII_TC_COLLECT_EVICTABLE", "1");
        // 2.0.9 (ships Fritchii's OoT recipe): the first-run preparation beside the game uses half
        // the threads and parks for 3 s after a frame over 50 ms (Fritchii's prep throttle).
        out.emplace_back("FRITCHII_PREP_THROTTLE", "2");
        out.emplace_back("FRITCHII_AMD_NOPERSPECTIVE", "1");
        out.emplace_back("FRITCHII_HOSTTIMING_SPIN_BUDGET", "12");
        out.emplace_back("DEKUBI_STAGING_SHRINK_MIB", "64");
        out.emplace_back("FRITCHII_SPARSE_RESERVE", "12");
        out.emplace_back("DEKUBI_COLLECT_MAX_QUEUED", "160");
        out.emplace_back("DEKUBI_COLLECT_MAX_STAGING_MIB", "256");
        // 2.0.8 freeze fix (Bazzite log 152253: GPU heap 5989 of 6609 MiB on an OoT area load,
        // 3.6 GB of it buffers, 422 MiB empty space in 16 MiB buffer-pool blocks): Fritchii's
        // small-card buffer packing (4 MiB pool blocks, best-fit placement), which its profile
        // skips on iGPUs. Placement only; nothing is deleted or waited for.
        out.emplace_back("FRITCHII_BUFFER_POOL_BLOCK_MB", "4");
        out.emplace_back("FRITCHII_VRAM_PACK", "1");
    } else if (tier == "ally") {
        // 2.0.5: 2048 (was 3072). The ROG Ally's ~11.4 GB is shared by game and GPU; 2048 is what
        // stopped the out-of-memory errors on Windows and the OOM kills on Bazzite.
        out.emplace_back("EDEN_NX2_TC_CEILING_MIB", "2048");
        out.emplace_back("EDEN_NX2_WARM_THREADS", "4");
        out.emplace_back("FRITCHII_ONEF_AMD", "0");
        out.emplace_back("EDEN_NX2_HANDHELD_IGPU_LIMIT", "1300");
        out.emplace_back("EDEN_NX2_GPU_WATCHDOG", "45"); // 2.0.7, Lichii 386: frozen GPU closes
        // 2.0.8: the collector skips images it may not delete before they use up its pass.
        out.emplace_back("FRITCHII_TC_COLLECT_EVICTABLE", "1");
        // 2.0.9 (ships Fritchii's OoT recipe): the first-run preparation beside the game uses half
        // the threads and parks for 3 s after a frame over 50 ms (Fritchii's prep throttle).
        out.emplace_back("FRITCHII_PREP_THROTTLE", "2");
        out.emplace_back("FRITCHII_AMD_NOPERSPECTIVE", "1");
        out.emplace_back("FRITCHII_HOSTTIMING_SPIN_BUDGET", "18");
        out.emplace_back("DEKUBI_STAGING_SHRINK_MIB", "96");
        out.emplace_back("FRITCHII_SPARSE_RESERVE", "12");
        out.emplace_back("DEKUBI_COLLECT_MAX_QUEUED", "192");
        out.emplace_back("DEKUBI_COLLECT_MAX_STAGING_MIB", "192"); // 2.0.5: was 320 (VMA slack)
        // 2.0.8 freeze fix (Bazzite log 152253: GPU heap 5989 of 6609 MiB on an OoT area load,
        // 3.6 GB of it buffers, 422 MiB empty space in 16 MiB buffer-pool blocks): Fritchii's
        // small-card buffer packing (4 MiB pool blocks, best-fit placement), which its profile
        // skips on iGPUs. Placement only; nothing is deleted or waited for.
        out.emplace_back("FRITCHII_BUFFER_POOL_BLOCK_MB", "4");
        out.emplace_back("FRITCHII_VRAM_PACK", "1");
    } else if (tier == "low") {
        out.emplace_back("EDEN_NX2_TC_CEILING_MIB", "2560");
        out.emplace_back("EDEN_NX2_WARM_THREADS", "2");
        out.emplace_back("EDEN_NX2_HANDHELD_IGPU_LIMIT", "1300");
        out.emplace_back("EDEN_NX2_GPU_WATCHDOG", "45"); // 2.0.7, Lichii 386: frozen GPU closes
        // 2.0.8: the collector skips images it may not delete before they use up its pass.
        out.emplace_back("FRITCHII_TC_COLLECT_EVICTABLE", "1");
        // 2.0.9 (ships Fritchii's OoT recipe): the first-run preparation beside the game uses half
        // the threads and parks for 3 s after a frame over 50 ms (Fritchii's prep throttle).
        out.emplace_back("FRITCHII_PREP_THROTTLE", "2");
        out.emplace_back("FRITCHII_HOSTTIMING_SPIN_BUDGET", "15");
        out.emplace_back("DEKUBI_STAGING_SHRINK_MIB", "64");
        out.emplace_back("FRITCHII_SPARSE_RESERVE", "12");
        out.emplace_back("DEKUBI_COLLECT_MAX_QUEUED", "160");
        out.emplace_back("DEKUBI_COLLECT_MAX_STAGING_MIB", "256");
    } else if (tier == "mid") {
        out.emplace_back("EDEN_NX2_TC_CEILING_MIB", "5120");
        out.emplace_back("EDEN_NX2_WARM_THREADS", "4");
    } else {
        out.emplace_back("EDEN_NX2_WARM_THREADS", "8");
    }
    return out;
}

void Apply() {
    for (const auto& [key, value] : Defaults()) {
        SetDefault(key.c_str(), value.c_str());
    }
#ifdef _WIN32
    SetEnvironmentVariableA("DEKUBI_DEVICE_TIER", Tier().c_str());
    _putenv_s("DEKUBI_DEVICE_TIER", Tier().c_str());

    // On handhelds and laptops, prevent Windows from putting emulator threads
    // into Power Throttling (EcoQoS) mode which drops clocks to 1.2 GHz on battery.
    PROCESS_POWER_THROTTLING_STATE power_throttling{};
    power_throttling.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    power_throttling.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
    power_throttling.StateMask = 0;
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &power_throttling, sizeof(power_throttling));
    SetPriorityClass(GetCurrentProcess(), ABOVE_NORMAL_PRIORITY_CLASS);
#else
    setenv("DEKUBI_DEVICE_TIER", Tier().c_str(), 1);
#endif
}
} // namespace DeviceTier