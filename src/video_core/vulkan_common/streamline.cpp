// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// NVIDIA DLSS through NVIDIA Streamline, with Streamline's manual hooking.

#include <algorithm>
#include <array>
#include <cstdlib>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include <fmt/format.h>

#include "common/fs/fs_util.h"
#include "common/fs/path_util.h"
#include "common/logging.h"
#include "common/settings.h"
#include "video_core/vulkan_common/streamline.h"
#include "video_core/vulkan_common/streamline_api.h"

#include <sl_security.h>
#include <sl_dlss_g.h>
#include <sl_reflex.h>
#include <sl_pcl.h>
#include "video_core/renderer_vulkan/present/temporal_effects.h"

#include <softpub.h>
#include <wintrust.h>

#include "video_core/vulkan_common/vendor_module.h"

namespace Vulkan::Streamline {
namespace {

// A custom engine names itself with its own project id; an application id from NVIDIA is only
// needed without an engine type. Keep it fixed: the driver may key behaviour off it.
constexpr const char* PROJECT_ID = "8d3e2f9a-6b41-4c7e-9a52-1f0c3b7d5e64";
constexpr const wchar_t* INTERPOSER = L"sl.interposer.dll";
constexpr const wchar_t* MODEL = L"nvngx_dlss.dll";
constexpr const wchar_t* NEURAL_MODEL = L"nvngx_dlssnr.dll";
// The first DLSS with preset K.
constexpr u32 MIN_DLSS_MAJOR = 310;

using Version = std::array<u32, 4>;

struct State {
    HMODULE module{};
    Api api{};
    std::wstring plugin_dir;
    std::wstring model_dir;
    std::vector<std::string> instance_extensions;
    std::vector<std::string> device_extensions;
    bool started{};
    bool attached{};
    bool request_fg{};
    bool fg_ready{};
    bool fg_active{};
    bool fg_failed{};
    u32 graphics{}, compute{}, first_queue{};
    sl::FrameToken* evaluation{};
    sl::FrameToken* presenting{};
    PFun_slDLSSGSetOptions* set_fg{};
    PFun_slDLSSGGetState* query_fg{};
    PFun_slReflexSetOptions* reflex{};
    PFun_slReflexSleep* sleep{};
    PFun_slPCLSetMarker* marker{};
};

State& GetState() {
    static State state;
    return state;
}

int LogLevel() {
    const char* const value = std::getenv("EDEN_NX2_DLSS_LOG");
    return value ? std::atoi(value) : 0;
}

void LogFromStreamline(sl::LogType type, const char* message) {
    std::string_view text{message ? message : ""};
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) {
        text.remove_suffix(1);
    }
    switch (type) {
    case sl::LogType::eError:
        LOG_ERROR(Render_Vulkan, "Streamline: {}", text);
        break;
    case sl::LogType::eWarn:
        LOG_WARNING(Render_Vulkan, "Streamline: {}", text);
        break;
    default:
        if (LogLevel() > 0) {
            LOG_INFO(Render_Vulkan, "Streamline: {}", text);
        }
        break;
    }
}

/// Where the user may put sl.interposer.dll: EDEN_STREAMLINE_DIR, the user folder's "streamline"
/// folder, then a "streamline" folder next to the executable.
std::vector<std::filesystem::path> SearchDirs() {
    std::vector<std::filesystem::path> dirs;
    if (const char* const dir = std::getenv("EDEN_STREAMLINE_DIR"); dir && *dir) {
        dirs.emplace_back(dir);
    }
    dirs.push_back(UserFolder());
    dirs.push_back(Common::FS::GetExeDirectory() / "streamline");
    return dirs;
}

template <typename T>
bool Resolve(HMODULE module, const char* name, T*& function) {
    function = reinterpret_cast<T*>(GetProcAddress(module, name));
    if (!function) {
        LOG_ERROR(Render_Vulkan, "sl.interposer.dll has no {}", name);
    }
    return function != nullptr;
}

std::optional<Version> ReadVersion(const std::filesystem::path& path) {
    DWORD handle = 0;
    const DWORD size = GetFileVersionInfoSizeW(path.c_str(), &handle);
    if (size == 0) {
        return std::nullopt;
    }
    std::vector<u8> data(size);
    VS_FIXEDFILEINFO* info{};
    UINT length = 0;
    if (!GetFileVersionInfoW(path.c_str(), 0, size, data.data()) ||
        !VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&info), &length) || !info) {
        return std::nullopt;
    }
    return Version{HIWORD(info->dwFileVersionMS), LOWORD(info->dwFileVersionMS),
                   HIWORD(info->dwFileVersionLS), LOWORD(info->dwFileVersionLS)};
}

std::string VersionText(const std::filesystem::path& path) {
    const std::optional<Version> version = path.empty() ? std::nullopt : ReadVersion(path);
    if (!version) {
        return {};
    }
    const Version& v = *version;
    return v[3] == 0 ? fmt::format("{}.{}.{}", v[0], v[1], v[2])
                     : fmt::format("{}.{}.{}.{}", v[0], v[1], v[2], v[3]);
}

/// The NVIDIA app keeps every DLSS it downloads under ProgramData; pick the newest.
std::filesystem::path FindAppModel() {
    const wchar_t* const program_data = _wgetenv(L"ProgramData");
    if (!program_data) {
        return {};
    }
    const std::filesystem::path root =
        std::filesystem::path{program_data} / L"NVIDIA" / L"NGX" / L"models" / L"dlss" / L"versions";
    std::filesystem::path best_path;
    Version best{};
    std::error_code ec;
    for (const auto& version_dir : std::filesystem::directory_iterator(root, ec)) {
        std::error_code files_ec;
        for (const auto& file :
             std::filesystem::directory_iterator(version_dir.path() / L"files", files_ec)) {
            if (file.path().extension() != L".bin") {
                continue;
            }
            const std::optional<Version> version = ReadVersion(file.path());
            if (version && (*version)[0] >= MIN_DLSS_MAJOR && *version > best) {
                best = *version;
                best_path = file.path();
            }
        }
    }
    return best_path;
}

/// Copies the NVIDIA app's DLSS into our folder as nvngx_dlss.dll, the name Streamline loads.
std::filesystem::path UseAppModel(const DlssFiles& files) {
    const std::filesystem::path dir = UserFolder() / L"nvidia-app";
    const std::filesystem::path target = dir / MODEL;
    std::error_code ec;
    const bool current = std::filesystem::is_regular_file(target, ec) &&
                         std::filesystem::file_size(target, ec) ==
                             std::filesystem::file_size(files.app_model, ec) &&
                         ReadVersion(target) == ReadVersion(files.app_model);
    if (!current) {
        if (!IsSignedByNvidia(files.app_model)) {
            LOG_WARNING(Render_Vulkan, "The NVIDIA app's DLSS {} is not signed by NVIDIA",
                        Common::FS::PathToUTF8String(files.app_model));
            return {};
        }
        std::filesystem::create_directories(dir, ec);
        std::filesystem::copy_file(files.app_model, target,
                                   std::filesystem::copy_options::overwrite_existing, ec);
        if (ec) {
            LOG_WARNING(Render_Vulkan, "Could not copy the NVIDIA app's DLSS to {}: {}",
                        Common::FS::PathToUTF8String(target), ec.message());
            return {};
        }
    }
    if (!IsSignedByNvidia(target)) {
        LOG_WARNING(Render_Vulkan, "Cached DLSS {} is not signed by NVIDIA",
                    Common::FS::PathToUTF8String(target));
        return {};
    }
    return dir;
}

bool Load(State& state, const std::filesystem::path& path) {
    if (!IsStreamlineModule(path)) {
        LOG_ERROR(Render_Vulkan, "{} is not signed by NVIDIA; not loading it",
                  Common::FS::PathToUTF8String(path));
        return false;
    }
    state.module = VendorModule::Load(path, VendorModule::Publisher::Nvidia);
    if (!state.module) {
        LOG_ERROR(Render_Vulkan, "Could not load {} (error {})", Common::FS::PathToUTF8String(path),
                  GetLastError());
        return false;
    }
    Api& api = state.api;
    const HMODULE m = state.module;
    if (Resolve(m, "slInit", api.init) && Resolve(m, "slShutdown", api.shutdown) &&
        Resolve(m, "slIsFeatureSupported", api.is_feature_supported) &&
        Resolve(m, "slGetFeatureRequirements", api.get_feature_requirements) &&
        Resolve(m, "slGetFeatureVersion", api.get_feature_version) &&
        Resolve(m, "slGetFeatureFunction", api.get_feature_function) &&
        Resolve(m, "slGetNewFrameToken", api.get_new_frame_token) &&
        Resolve(m, "slSetConstants", api.set_constants) &&
        Resolve(m, "slEvaluateFeature", api.evaluate_feature) &&
        Resolve(m, "slFreeResources", api.free_resources) &&
        Resolve(m, "slSetVulkanInfo", api.set_vulkan_info)) {
        return true;
    }
    FreeLibrary(state.module);
    state.module = nullptr;
    state.api = {};
    return false;
}

std::vector<std::string> Names(uint32_t count, const char** names) {
    std::vector<std::string> result;
    for (uint32_t i = 0; i < count; ++i) {
        result.emplace_back(names[i]);
    }
    return result;
}

} // Anonymous namespace

std::filesystem::path UserFolder() {
    return Common::FS::GetEdenPath(Common::FS::EdenPath::StreamlineDir);
}

bool IsStreamlineModule(const std::filesystem::path& path) {
    return sl::security::verifyEmbeddedSignature(path.c_str());
}

bool IsSignedByNvidia(const std::filesystem::path& path) {
    return VendorModule::Trusted(path, VendorModule::Publisher::Nvidia);
}

namespace {
// Streamline can discover helpers next to both the loader and a custom model. A missing
// optional runtime is normal. Never pass a directory containing an untrusted one to SL.
bool TrustedOptionalModules(const std::filesystem::path& dir) {
    return VendorModule::TrustedPlugins(dir, VendorModule::Publisher::Nvidia);
}
} // Anonymous namespace

DlssFiles FindDlssFiles() {
    DlssFiles files;
    files.folder = UserFolder();
    std::error_code ec;
    for (const std::filesystem::path& dir : SearchDirs()) {
        if (std::filesystem::is_regular_file(dir / INTERPOSER, ec)) {
            files.folder = dir;
            files.interposer = dir / INTERPOSER;
            break;
        }
    }
    if (std::filesystem::is_regular_file(files.folder / MODEL, ec)) {
        files.model = files.folder / MODEL;
    }
    files.app_model = FindAppModel();
    files.interposer_version = VersionText(files.interposer);
    files.model_version = VersionText(files.model);
    files.app_model_version = VersionText(files.app_model);

    const std::string chosen = Settings::values.nvidia_dlss_version.GetValue();
    if (!chosen.empty() && chosen != "auto") {
        for (const auto& m : GetAvailableDlssModels()) {
            if (m.id == chosen && m.ready) {
                files.active_version_name = m.name;
                if (!m.version.empty()) {
                    files.model_version = m.version;
                }
                break;
            }
        }
    }

    return files;
}

std::vector<DlssModelEntry> GetAvailableDlssModels() {
    std::vector<DlssModelEntry> models;
    DlssFiles files;
    files.folder = UserFolder();
    std::error_code ec;
    for (const std::filesystem::path& dir : SearchDirs()) {
        if (std::filesystem::is_regular_file(dir / INTERPOSER, ec)) {
            files.folder = dir;
            files.interposer = dir / INTERPOSER;
            break;
        }
    }
    if (std::filesystem::is_regular_file(files.folder / MODEL, ec)) {
        files.model = files.folder / MODEL;
    }
    files.app_model = FindAppModel();
    files.model_version = VersionText(files.model);
    files.app_model_version = VersionText(files.app_model);

    const auto& auto_ver = files.model.empty() ? files.app_model_version : files.model_version;
    models.push_back({
        .id = "auto",
        .name = auto_ver.empty() ? "Auto (Newest / NVIDIA App)"
                                 : fmt::format("Auto (DLSS {})", auto_ver),
        .version = auto_ver,
        .path = !files.model.empty() ? files.model : files.app_model,
        .ready = !files.model.empty() || !files.app_model.empty(),
    });

    // Scan user/streamline/versions
    const std::filesystem::path versions_dir = UserFolder() / "versions";
    if (std::filesystem::is_directory(versions_dir, ec)) {
        for (const auto& entry : std::filesystem::directory_iterator(versions_dir, ec)) {
            const auto& path = entry.path();
            if (entry.is_directory(ec)) {
                const auto target = path / MODEL;
                const auto nr_target = path / NEURAL_MODEL;
                const bool has_dll = std::filesystem::is_regular_file(target, ec);
                const bool has_nr_dll = std::filesystem::is_regular_file(nr_target, ec);
                // MKW-THWOMP uses a separate NGX feature for Neural Rendering. The
                // Streamline SR entry point cannot evaluate a standalone NR model.
                const bool ready = has_dll && IsSignedByNvidia(target) && TrustedOptionalModules(path);
                const std::string ver = ready ? VersionText(target) : std::string{};
                const std::string stem = Common::FS::PathToUTF8String(path.filename());
                const std::string display_stem = stem == "DLSS 5" ? "DLSS 5 (Super Resolution)" : stem;
                const char* reason = has_dll ? "signature check failed"
                                     : has_nr_dll ? "Neural Rendering only, no SR model"
                                                  : "needs nvngx_dlss.dll";
                models.push_back({
                    .id = stem,
                    .name = ready
                                ? (ver.empty() ? display_stem : fmt::format("{} ({})", display_stem, ver))
                                : fmt::format("{} ({})", stem, reason),
                    .version = ver,
                    .path = path,
                    .ready = ready,
                });
            } else if (entry.is_regular_file(ec) && path.extension() == L".dll") {
                if (_wcsicmp(path.filename().c_str(), NEURAL_MODEL) == 0 ||
                    !IsSignedByNvidia(path)) {
                    continue;
                }
                const std::string ver = VersionText(path);
                const std::string stem = Common::FS::PathToUTF8String(path.stem());
                models.push_back({
                    .id = stem,
                    .name = ver.empty() ? stem : fmt::format("{} ({})", stem, ver),
                    .version = ver,
                    .path = path,
                    .ready = true,
                });
            }
        }
    }

    // Also scan NVIDIA App versions if available
    const wchar_t* const program_data = _wgetenv(L"ProgramData");
    if (program_data) {
        const std::filesystem::path root = std::filesystem::path{program_data} / L"NVIDIA" /
                                           L"NGX" / L"models" / L"dlss" / L"versions";
        std::error_code ota_ec;
        for (const auto& version_dir : std::filesystem::directory_iterator(root, ota_ec)) {
            std::error_code files_ec;
            for (const auto& file :
                 std::filesystem::directory_iterator(version_dir.path() / L"files", files_ec)) {
                if (file.path().extension() != L".bin") {
                    continue;
                }
                const std::optional<Version> version = ReadVersion(file.path());
                if (version && (*version)[0] >= MIN_DLSS_MAJOR) {
                    const std::string ver_str = VersionText(file.path());
                    const std::string id = "ota:" + Common::FS::PathToUTF8String(version_dir.path().filename());
                    if (std::none_of(models.begin(), models.end(), [&](const auto& m) { return m.id == id; })) {
                        models.push_back({
                            .id = id,
                            .name = fmt::format("NVIDIA App OTA {}", ver_str),
                            .version = ver_str,
                            .path = file.path(),
                            .ready = true,
                        });
                    }
                    break;
                }
            }
        }
    }

    return models;
}

bool Start() {
    State& state = GetState();
    if (state.started) {
        return true;
    }
    const char* const native = std::getenv("DEKUBI_NATIVE_FG");
    state.request_fg = native && std::string_view{native} == "1" && Settings::FrameGenActive() &&
                       Settings::values.frame_gen_type.GetValue() == Settings::FrameGenType::DlssG;
    state.graphics = state.compute = state.first_queue = 0;
    state.fg_active = state.fg_failed = state.fg_ready = false;
    state.evaluation = state.presenting = nullptr;
    if (!state.request_fg && !Settings::values.nvidia_dlss.GetValue()) {
        return false;
    }
    {
        const DlssFiles files = FindDlssFiles();
        if (files.interposer.empty()) {
            LOG_WARNING(Render_Vulkan,
                        "NVIDIA DLSS is on, but sl.interposer.dll (NVIDIA Streamline) is not in "
                        "{} (the Graphics settings can download it); using FSR 3.1",
                        Common::FS::PathToUTF8String(files.folder));
            return false;
        }
        // Keep the interposer resident, but reselect the model on every game restart.
        if (state.module && std::filesystem::path{state.plugin_dir} != files.folder) {
            LOG_WARNING(Render_Vulkan, "Streamline loader path changed, restart Dekubi Ally to switch");
            return false;
        }
        if (!TrustedOptionalModules(files.folder) ||
            (!state.module && !Load(state, files.interposer))) {
            return false;
        }
        state.plugin_dir = files.folder.wstring();
        state.model_dir.clear();

        const std::string chosen = Settings::values.nvidia_dlss_version.GetValue();
        std::filesystem::path custom_path;
        if (!chosen.empty() && chosen != "auto") {
            for (const auto& m : GetAvailableDlssModels()) {
                if (m.id == chosen && m.ready) {
                    custom_path = m.path;
                    break;
                }
            }
        }

        if (!custom_path.empty()) {
            std::error_code ec;
            if (std::filesystem::is_directory(custom_path, ec)) {
                const auto target = custom_path / MODEL;
                if (std::filesystem::is_regular_file(target, ec) && IsSignedByNvidia(target)) {
                    state.model_dir = custom_path.wstring();
                    LOG_INFO(Render_Vulkan, "Using custom DLSS '{}' from {}", chosen,
                             Common::FS::PathToUTF8String(custom_path));
                }
            } else if (std::filesystem::is_regular_file(custom_path, ec) &&
                       IsSignedByNvidia(custom_path)) {
                const auto active_dir = UserFolder() / L"active";
                const auto target = active_dir / MODEL;
                std::filesystem::create_directories(active_dir, ec);
                std::filesystem::copy_file(custom_path, target,
                                           std::filesystem::copy_options::overwrite_existing, ec);
                if (!ec && IsSignedByNvidia(target)) {
                    state.model_dir = active_dir.wstring();
                    LOG_INFO(Render_Vulkan, "Using staged custom DLSS '{}' from {}", chosen,
                             Common::FS::PathToUTF8String(custom_path));
                }
            }
        }

        if (state.model_dir.empty()) {
            if (!files.model.empty() && !IsSignedByNvidia(files.model)) {
                LOG_WARNING(Render_Vulkan, "DLSS model {} is not signed by NVIDIA; using FSR 3.1",
                            Common::FS::PathToUTF8String(files.model));
                return false;
            }
            if (files.model.empty() && !files.app_model.empty()) {
                if (const std::filesystem::path dir = UseAppModel(files); !dir.empty()) {
                    state.model_dir = dir.wstring();
                    LOG_INFO(Render_Vulkan, "Using the NVIDIA app's DLSS {}", files.app_model_version);
                }
            } else if (files.model.empty()) {
                LOG_WARNING(Render_Vulkan, "No nvngx_dlss.dll in {} and no DLSS from the NVIDIA app",
                            Common::FS::PathToUTF8String(files.folder));
            }
        }
    }

    if (!state.model_dir.empty() && !TrustedOptionalModules(state.model_dir)) {
        return false;
    }

    // Streamline's plugins come from the loader's folder or the NVIDIA app's downloads (OTA); the
    // DLSS model from the loader's folder, else the NVIDIA app's copy.
    const wchar_t* plugin_paths[] = {state.plugin_dir.c_str(), state.model_dir.c_str()};
    if (state.request_fg) {
        for (auto* name : {L"sl.dlss_g.dll", L"sl.reflex.dll", L"sl.pcl.dll", L"nvngx_dlssg.dll"}) {
            if (!IsSignedByNvidia(std::filesystem::path{state.plugin_dir} / name)) {
                state.request_fg = false;
                break;
            }
        }
        state.request_fg &= Resolve(state.module, "slSetTagForFrame", state.api.tag_frame);
        if (!state.request_fg) {
            LOG_WARNING(Render_Vulkan, "DLSS-G requires the signed FG, Reflex and PCL modules");
            if (!Settings::values.nvidia_dlss.GetValue()) return false;
        }
    }
    const sl::Feature features[] = {sl::kFeatureDLSS, sl::kFeatureDLSS_G, sl::kFeatureReflex,
                                    sl::kFeaturePCL};
    sl::Preferences preferences{};
    preferences.logLevel = LogLevel() >= 2 ? sl::LogLevel::eVerbose : sl::LogLevel::eDefault;
    preferences.logMessageCallback = LogFromStreamline;
    preferences.pathsToPlugins = plugin_paths;
    preferences.numPathsToPlugins = state.model_dir.empty() ? 1 : 2;
    preferences.flags = sl::PreferenceFlags::eDisableCLStateTracking |
                        sl::PreferenceFlags::eUseManualHooking;
    const char* const disable_ota = std::getenv("DEKUBI_DISABLE_STREAMLINE_OTA");
    if (disable_ota && std::string_view{disable_ota} == "1") {
        LOG_INFO(Render_Vulkan, "Streamline OTA disabled for this process");
    } else {
        preferences.flags = preferences.flags | sl::PreferenceFlags::eAllowOTA |
                            sl::PreferenceFlags::eLoadDownloadedPlugins;
    }
    preferences.featuresToLoad = features;
    preferences.numFeaturesToLoad = state.request_fg ? 4 : 1;
    if (state.request_fg) {
        preferences.flags = preferences.flags | sl::PreferenceFlags::eUseFrameBasedResourceTagging;
    }
    preferences.engine = sl::EngineType::eCustom;
    preferences.engineVersion = "1.0";
    preferences.projectId = PROJECT_ID;
    preferences.renderAPI = sl::RenderAPI::eVulkan;
    const Api& api = state.api;
    if (const sl::Result result = api.init(preferences, sl::kSDKVersion);
        result != sl::Result::eOk) {
        LOG_ERROR(Render_Vulkan, "NVIDIA Streamline failed to start (result {}); using FSR 3.1",
                  static_cast<int>(result));
        return false;
    }
    sl::FeatureRequirements requirements{};
    if (const sl::Result result = api.get_feature_requirements(sl::kFeatureDLSS, requirements);
        result != sl::Result::eOk) {
        LOG_WARNING(Render_Vulkan,
                    "Streamline found no DLSS plugin (result {}); put sl.dlss.dll next to "
                    "sl.interposer.dll or install the NVIDIA app. Using FSR 3.1",
                    static_cast<int>(result));
        api.shutdown();
        return false;
    }
    if (requirements.vkNumComputeQueuesRequired != 0 ||
        requirements.vkNumGraphicsQueuesRequired != 0) {
        LOG_WARNING(Render_Vulkan, "This DLSS wants extra Vulkan queues; using FSR 3.1");
        api.shutdown();
        return false;
    }
    state.instance_extensions =
        Names(requirements.vkNumInstanceExtensions, requirements.vkInstanceExtensions);
    state.device_extensions =
        Names(requirements.vkNumDeviceExtensions, requirements.vkDeviceExtensions);
    // The KHR and EXT buffer device address extensions can't both be enabled.
    if (state.request_fg) {
        const auto append = [](auto& dst, const auto& names) {
            for (const auto& name : names) {
                if (std::ranges::find(dst, name) == dst.end()) dst.push_back(name);
            }
        };
        for (auto feature : {sl::kFeatureDLSS_G, sl::kFeatureReflex, sl::kFeaturePCL}) {
            sl::FeatureRequirements q{};
            if (api.get_feature_requirements(feature, q) != sl::Result::eOk ||
                q.vkNumOpticalFlowQueuesRequired || q.vkNumGraphicsQueuesRequired > 2 ||
                q.vkNumComputeQueuesRequired > 2 ||
                !std::ranges::all_of(Names(q.vkNumFeatures12, q.vkFeatures12), [](const auto& f) {
                    return f == "bufferDeviceAddress" || f == "timelineSemaphore";
                }) ||
                !std::ranges::all_of(Names(q.vkNumFeatures13, q.vkFeatures13), [](const auto& f) {
                    return f == "synchronization2";
                })) {
                LOG_WARNING(Render_Vulkan, "Unsupported Streamline FG device requirements");
                api.shutdown();
                return false;
            }
            append(state.instance_extensions, Names(q.vkNumInstanceExtensions, q.vkInstanceExtensions));
            append(state.device_extensions, Names(q.vkNumDeviceExtensions, q.vkDeviceExtensions));
            state.graphics += q.vkNumGraphicsQueuesRequired;
            state.compute += q.vkNumComputeQueuesRequired;
        }
    }
    const auto& device_extensions = state.device_extensions;
    if (std::ranges::find(device_extensions, VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME) !=
        device_extensions.end()) {
        std::erase(state.device_extensions, VK_EXT_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME);
    }
    sl::FeatureVersion version{};
    api.get_feature_version(sl::kFeatureDLSS, version);
    LOG_INFO(Render_Vulkan, "NVIDIA Streamline {} started from {} (DLSS {})",
             version.versionSL.toStr(),
             Common::FS::PathToUTF8String(std::filesystem::path{state.plugin_dir}),
             version.versionNGX.toStr());
    state.started = true;
    return true;
}

bool WantsDevice() {
    const State& state = GetState();
    return state.started && !state.attached;
}

std::vector<std::string> InstanceExtensions() {
    const State& state = GetState();
    return state.started ? state.instance_extensions : std::vector<std::string>{};
}

std::vector<std::string> DeviceExtensions() {
    const State& state = GetState();
    return state.started ? state.device_extensions : std::vector<std::string>{};
}

u32 ReserveQueues(u32 base, const VkQueueFamilyProperties& family, bool features) {
    auto& state = GetState();
    if (!state.started || !state.request_fg) return base;
    const u32 total = base + state.graphics + state.compute;
    if (!features || !(family.queueFlags & VK_QUEUE_COMPUTE_BIT) ||
        total > family.queueCount || total > 8) {
        LOG_WARNING(Render_Vulkan, "Insufficient independent queues or features for DLSS-G");
        Stop();
        return base;
    }
    state.first_queue = base;
    return total;
}

bool AttachDevice(VkInstance instance, VkPhysicalDevice physical, VkDevice device,
                  u32 graphics_family, vk::DeviceDispatch& dld) {
    State& state = GetState();
    if (!WantsDevice()) {
        return false;
    }
    sl::VulkanInfo info{};
    info.device = device;
    info.instance = instance;
    info.physicalDevice = physical;
    info.computeQueueFamily = graphics_family;
    info.graphicsQueueFamily = graphics_family;
    if (state.request_fg) {
        if (state.graphics) info.graphicsQueueIndex = state.first_queue;
        if (state.compute) info.computeQueueIndex = state.first_queue + state.graphics;
    }
    if (const sl::Result result = state.api.set_vulkan_info(info); result != sl::Result::eOk) {
        LOG_ERROR(Render_Vulkan, "Streamline did not take the Vulkan device (result {})",
                  static_cast<int>(result));
        Stop();
        return false;
    }
    sl::AdapterInfo adapter{};
    adapter.vkPhysicalDevice = physical;
    if (const sl::Result result = state.api.is_feature_supported(sl::kFeatureDLSS, adapter);
        result != sl::Result::eOk) {
        LOG_WARNING(Render_Vulkan,
                    "NVIDIA DLSS is not supported on this GPU or driver (Streamline result {}); "
                    "using FSR 3.1",
                    static_cast<int>(result));
        Stop();
        return false;
    }
    // Manual hooking: Streamline does its per-frame work in these.
    bool hooks_ok = true;
    const auto hook = [&](auto& function, const char* name) {
        if (const FARPROC proxy = GetProcAddress(state.module, name)) {
            function = reinterpret_cast<std::remove_reference_t<decltype(function)>>(proxy);
        } else {
            hooks_ok = false;
            LOG_WARNING(Render_Vulkan, "sl.interposer.dll has no {}", name);
        }
    };
    hook(dld.vkCreateSwapchainKHR, "vkCreateSwapchainKHR");
    hook(dld.vkDestroySwapchainKHR, "vkDestroySwapchainKHR");
    hook(dld.vkGetSwapchainImagesKHR, "vkGetSwapchainImagesKHR");
    hook(dld.vkAcquireNextImageKHR, "vkAcquireNextImageKHR");
    hook(dld.vkQueuePresentKHR, "vkQueuePresentKHR");
    hook(dld.vkDeviceWaitIdle, "vkDeviceWaitIdle");
    state.attached = true;
    if (state.request_fg && hooks_ok) {
        const auto bind = [&](sl::Feature feature, const char* name, auto& entry) {
            void* address{};
            if (state.api.is_feature_supported(feature, adapter) != sl::Result::eOk ||
                state.api.get_feature_function(feature, name, address) != sl::Result::eOk ||
                !address) return false;
            entry = reinterpret_cast<std::remove_reference_t<decltype(entry)>>(address);
            return true;
        };
        state.fg_ready = bind(sl::kFeatureDLSS_G, "slDLSSGSetOptions", state.set_fg) &&
                         bind(sl::kFeatureDLSS_G, "slDLSSGGetState", state.query_fg) &&
                         bind(sl::kFeatureReflex, "slReflexSetOptions", state.reflex) &&
                         bind(sl::kFeatureReflex, "slReflexSleep", state.sleep) &&
                         bind(sl::kFeaturePCL, "slPCLSetMarker", state.marker);
        LOG_INFO(Render_Vulkan, "Streamline DLSS-G adapter and hooks ready: {}", state.fg_ready);
    }
    LOG_INFO(Render_Vulkan, "NVIDIA DLSS is available through Streamline");
    return true;
}

bool HasFrameGeneration() {
    return GetState().fg_ready;
}

sl::Result GetRenderToken(sl::FrameToken*& frame, u32 index) {
    auto& s = GetState();
    const auto status = s.api.get_new_frame_token(frame, s.fg_ready ? nullptr : &index);
    if (s.fg_ready) s.evaluation = status == sl::Result::eOk ? frame : nullptr;
    return status;
}

void CancelGeneration() {
    auto& s = GetState();
    s.evaluation = s.presenting = nullptr;
    if (!s.fg_active) return;
    const sl::ViewportHandle viewport{0u};
    sl::DLSSGOptions off{};
    if (s.set_fg(viewport, off) != sl::Result::eOk) {
        s.fg_failed = true;
        LOG_ERROR(Render_Vulkan, "Streamline rejected the request to suspend generation");
        return; // Keep the active state until a retry actually succeeds.
    }
    s.reflex(sl::ReflexOptions{});
    s.fg_active = false;
}

namespace {
sl::float4x4 Identity() {
    sl::float4x4 matrix;
    matrix.setRow(0, {1.0f, 0.0f, 0.0f, 0.0f});
    matrix.setRow(1, {0.0f, 1.0f, 0.0f, 0.0f});
    matrix.setRow(2, {0.0f, 0.0f, 1.0f, 0.0f});
    matrix.setRow(3, {0.0f, 0.0f, 0.0f, 1.0f});
    return matrix;
}

sl::Resource GenerationResource(const Temporal::Texture& image) {
    sl::Resource resource{sl::ResourceType::eTex2d, *image.image, nullptr, *image.view,
                          static_cast<u32>(VK_IMAGE_LAYOUT_GENERAL)};
    resource.width = image.size.width;
    resource.height = image.size.height;
    resource.nativeFormat = static_cast<u32>(image.format);
    resource.mipLevels = resource.arrayLayers = 1;
    resource.flags = 0;
    resource.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                     VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    return resource;
}
} // namespace

// The render worker owns the tags until WaitWorker. Synchronous present then owns the
// same frame token until EndPresent. No tag points into guest-backed storage.
bool TagGeneration(vk::CommandBuffer cmd, const Temporal::Snapshot& input, VkExtent2D color,
                   VkFormat format, u32 buffers, u32 extra) {
    auto& s = GetState();
    if (!s.fg_ready || s.fg_failed || !extra || !buffers) return false;
    const sl::ViewportHandle viewport{0u};
    auto* frame = s.evaluation;
    s.evaluation = nullptr;
    if (!frame && (s.api.get_new_frame_token(frame, nullptr) != sl::Result::eOk || !frame)) {
        return false;
    }
    if (!s.fg_active) {
        sl::ReflexOptions reflex{};
        reflex.mode = sl::ReflexMode::eLowLatency;
        if (s.reflex(reflex) != sl::Result::eOk) return false;
        s.fg_active = true;
    }
    if (s.sleep(*frame) != sl::Result::eOk) return false;
    sl::DLSSGOptions options{};
    options.mode = sl::DLSSGMode::eOn;
    options.numFramesToGenerate = extra;
    options.numBackBuffers = buffers;
    options.mvecDepthWidth = input.size.width;
    options.mvecDepthHeight = input.size.height;
    options.colorWidth = color.width;
    options.colorHeight = color.height;
    options.colorBufferFormat = static_cast<u32>(format);
    options.mvecBufferFormat = static_cast<u32>(input.vectors->format);
    options.depthBufferFormat = static_cast<u32>(input.depth->format);
    // No separate cleanup queue. The presenting queue must own the wait.
    options.queueParallelismMode = sl::DLSSGQueueParallelismMode::eBlockPresentingClientQueue;
    if (s.set_fg(viewport, options) != sl::Result::eOk) return false;

    sl::Constants c{};
    c.cameraViewToClip = c.clipToCameraView = c.clipToLensClip = Identity();
    c.clipToPrevClip = c.prevClipToClip = Identity();
    c.jitterOffset = {input.jitter[0], input.jitter[1]};
    c.mvecScale = {1.0f / input.size.width, 1.0f / input.size.height};
    c.cameraPinholeOffset = {0.0f, 0.0f};
    c.cameraPos = {0.0f, 0.0f, 0.0f};
    c.cameraUp = {0.0f, 1.0f, 0.0f};
    c.cameraRight = {1.0f, 0.0f, 0.0f};
    c.cameraFwd = {0.0f, 0.0f, 1.0f};
    c.cameraNear = 0.1f;
    c.cameraFar = 1000.0f;
    c.cameraFOV = input.vertical_fov;
    c.cameraAspectRatio = static_cast<float>(input.size.width) / input.size.height;
    c.depthInverted = sl::eFalse;
    c.cameraMotionIncluded = sl::eTrue;
    c.motionVectors3D = c.motionVectorsJittered = sl::eFalse;
    c.reset = input.reset ? sl::eTrue : sl::eFalse;
    if (s.api.set_constants(c, *frame, viewport) != sl::Result::eOk) return false;
    auto depth = GenerationResource(*input.depth);
    auto vectors = GenerationResource(*input.vectors);
    sl::Extent extent{0, 0, input.size.width, input.size.height};
    const sl::ResourceTag tags[]{
        {&depth, sl::kBufferTypeDepth, sl::ResourceLifecycle::eOnlyValidNow, &extent},
        {&vectors, sl::kBufferTypeMotionVectors, sl::ResourceLifecycle::eOnlyValidNow, &extent}};
    Temporal::Barrier(cmd);
    const auto result = s.api.tag_frame(*frame, viewport, tags, 2,
                                        reinterpret_cast<sl::CommandBuffer*>(*cmd));
    Temporal::Barrier(cmd);
    if (result != sl::Result::eOk) return false;
    s.presenting = frame;
    s.marker(sl::PCLMarker::eRenderSubmitStart, *frame);
    return true;
}

bool CanPresent() {
    auto& s = GetState();
    if (s.fg_active && !s.presenting) CancelGeneration();
    return !s.fg_active || s.presenting;
}

void BeginPresent() {
    auto& s = GetState();
    if (!s.presenting) return;
    s.marker(sl::PCLMarker::eRenderSubmitEnd, *s.presenting);
    s.marker(sl::PCLMarker::ePresentStart, *s.presenting);
}

u32 EndPresent(bool queued) {
    auto& s = GetState();
    if (!s.presenting) return 0;
    s.marker(sl::PCLMarker::ePresentEnd, *s.presenting);
    s.presenting = nullptr;
    sl::DLSSGState reported{};
    if (s.query_fg(sl::ViewportHandle{0u}, reported, nullptr) != sl::Result::eOk ||
        reported.status != sl::DLSSGStatus::eOk) {
        LOG_WARNING(Render_Vulkan, "DLSS-G rejected frame, status {:#x}. Using optical flow",
                    static_cast<u32>(reported.status));
        s.fg_failed = true;
        CancelGeneration();
        return 0;
    }
    // The SDK reports the number since the previous query, including the real frame.
    if (!queued || reported.numFramesActuallyPresented <= 1 ||
        reported.numFramesActuallyPresented > 8) return 0;
    return reported.numFramesActuallyPresented - 1;
}

bool HasVerifiedNeuralModel() {
    const auto& state = GetState();
    return state.attached && !state.model_dir.empty() &&
           IsSignedByNvidia(std::filesystem::path{state.model_dir} / NEURAL_MODEL);
}

bool IsDlssAvailable() {
    const State& state = GetState();
    return state.started && state.attached && Settings::values.nvidia_dlss.GetValue();
}

void Stop() {
    State& state = GetState();
    if (!state.started) {
        return;
    }
    CancelGeneration();
    state.fg_ready = false;
    const sl::Result result = state.api.shutdown();
    state.started = false;
    state.attached = false;
    LOG_INFO(Render_Vulkan, "NVIDIA Streamline stopped (result {})", static_cast<int>(result));
}

const Api& GetApi() {
    return GetState().api;
}

} // namespace Vulkan::Streamline
