// SPDX-License-Identifier: GPL-3.0-or-later

#include "yuzu/dekubi/scskiller.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <stop_token>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QProcess>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <QWidget>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <dxgi.h>
#include <shellapi.h>
#endif

#include "common/fs/fs_paths.h"
#include "common/fs/path_util.h"
#include "common/logging.h"
#include "common/settings.h"
#include "core/core.h"
#include "qt_common/util/game.h"
#include "video_core/gpu.h"
#include "video_core/nx2_precompile.h"
#include "video_core/shader_notify.h"
#include "video_core/shader_warm/shader_warm_builder.h"
#include "yuzu/dekubi/dekubi_ui.h"
#include "yuzu/dekubi/switches_window.h"

namespace LichiiUi {
namespace {
namespace fs = std::filesystem;

constexpr u64 kOcarinaTitleId = 0x0400486024DEC000ULL;

enum class GpuVendorKind {
    Unknown = 0,
    Nvidia = 0x10DE,
    Amd = 0x1002,
    Intel = 0x8086,
};

struct GpuSnapshot {
    GpuVendorKind vendor = GpuVendorKind::Unknown;
    QString gpu_name;
    QString driver_version;
    double vram_gib = 0.0;
};

struct NvidiaCacheLimitInfo {
    bool supported = false;
    bool is_driver_default = true;
    bool is_unlimited = false;
    bool is_disabled = false;
    u32 limit_mib = 4096; // Default 4 GiB
    QString status_text;
};

struct CacheFolderStats {
    QString label;
    fs::path path;
    u64 file_count = 0;
    u64 total_bytes = 0;
    bool exists = false;
};

struct GameShaderStatus {
    u64 title_id = 0;
    QString title;
    QString game_path;
    fs::path shader_dir;
    bool has_precompiled_prep = false;
    bool has_kept_spirv = false;
    bool has_prepared_stamp = false;
    bool has_warm_compute = false;
    bool has_warm_graphics = false;
    bool has_transferable_cache = false;
    u64 precompiled_records = 0;
    u64 warm_compute_count = 0;
    u64 warm_graphics_count = 0;
    u64 total_bytes = 0;
    QString status_badge;
    QString status_color;
    QString detail_text;
};

QString FormatBytes(u64 bytes) {
    constexpr double KiB = 1024.0;
    constexpr double MiB = 1024.0 * 1024.0;
    constexpr double GiB = 1024.0 * 1024.0 * 1024.0;
    if (bytes >= static_cast<u64>(GiB)) {
        return QStringLiteral("%1 GB").arg(static_cast<double>(bytes) / GiB, 0, 'f', 2);
    }
    if (bytes >= static_cast<u64>(MiB)) {
        return QStringLiteral("%1 MB").arg(static_cast<double>(bytes) / MiB, 0, 'f', 1);
    }
    if (bytes >= static_cast<u64>(KiB)) {
        return QStringLiteral("%1 KB").arg(static_cast<double>(bytes) / KiB, 0, 'f', 0);
    }
    return QStringLiteral("%1 B").arg(bytes);
}

CacheFolderStats ScanFolder(const QString& label, const fs::path& folder) {
    CacheFolderStats stats;
    stats.label = label;
    stats.path = folder;
    std::error_code ec;
    if (!fs::is_directory(folder, ec)) {
        return stats;
    }
    stats.exists = true;
    for (fs::recursive_directory_iterator it{folder, fs::directory_options::skip_permission_denied, ec}, end;
         !ec && it != end; it.increment(ec)) {
        std::error_code entry_ec;
        if (!it->is_regular_file(entry_ec)) {
            continue;
        }
        ++stats.file_count;
        stats.total_bytes += it->file_size(entry_ec);
    }
    return stats;
}

#ifdef _WIN32
// ============================================================================
// Native NVAPI DRS Interface (Matches SCSKiller.Core.Vendors.NvidiaBackend)
// ============================================================================
constexpr u32 kNvApiIdInitialize = 0x0150E828U;
constexpr u32 kNvApiIdGetDriverAndBranchVersion = 0x2926AAADU;
constexpr u32 kNvApiIdDrsCreateSession = 0x0694D52EU;
constexpr u32 kNvApiIdDrsDestroySession = 0xDAD9CFF8U;
constexpr u32 kNvApiIdDrsLoadSettings = 0x375DBD6BU;
constexpr u32 kNvApiIdDrsSaveSettings = 0xFCBC7E14U;
constexpr u32 kNvApiIdDrsGetBaseProfile = 0xDA8466A0U;
constexpr u32 kNvApiIdDrsGetSetting = 0x73BF8338U;
constexpr u32 kNvApiIdDrsSetSetting = 0x577DD202U;
constexpr u32 kNvApiIdDrsDeleteProfileSetting = 0xE4A26362U;

constexpr u32 kShaderCacheSizeSettingId = 0x00AC8497U;
constexpr u32 kUnlimitedCacheValue = 0xFFFFFFFFU;
constexpr size_t kNvDrsSettingSize = 0x3020U; // 12320 bytes
constexpr u32 kNvDrsSettingVersion1 = 0x00013020U;
constexpr size_t kOffSettingId = 0x1004U;
constexpr size_t kOffSettingType = 0x1008U;
constexpr size_t kOffIsCurrentPredefined = 0x1010U;
constexpr size_t kOffCurrentValue = 0x201CU;

constexpr int kNvApiOk = 0;
constexpr int kNvApiSettingNotFound = -160;
constexpr int kNvApiInvalidUserPrivilege = -137;

using NvApiQueryInterfaceFn = void* (*)(u32);
using NvApiInitializeFn = int (*)();
using NvApiGetDriverAndBranchVersionFn = int (*)(u32*, char*);
using NvApiDrsCreateSessionFn = int (*)(void**);
using NvApiDrsDestroySessionFn = int (*)(void*);
using NvApiDrsLoadSettingsFn = int (*)(void*);
using NvApiDrsSaveSettingsFn = int (*)(void*);
using NvApiDrsGetBaseProfileFn = int (*)(void*, void**);
using NvApiDrsGetSettingFn = int (*)(void*, void*, u32, void*);
using NvApiDrsSetSettingFn = int (*)(void*, void*, void*);
using NvApiDrsDeleteProfileSettingFn = int (*)(void*, void*, u32);

NvApiQueryInterfaceFn GetNvApiQueryInterface() {
    static NvApiQueryInterfaceFn s_query = []() -> NvApiQueryInterfaceFn {
        HMODULE mod = LoadLibraryW(L"nvapi64.dll");
        if (!mod) {
            return nullptr;
        }
        auto fn = reinterpret_cast<NvApiQueryInterfaceFn>(
            reinterpret_cast<void*>(GetProcAddress(mod, "nvapi_QueryInterface")));
        if (!fn) {
            return nullptr;
        }
        auto init_fn = reinterpret_cast<NvApiInitializeFn>(fn(kNvApiIdInitialize));
        if (init_fn) {
            init_fn();
        }
        return fn;
    }();
    return s_query;
}

template <typename Fn>
Fn QueryNvApi(u32 id) {
    auto query = GetNvApiQueryInterface();
    if (!query) {
        return nullptr;
    }
    return reinterpret_cast<Fn>(query(id));
}

QString ReadNvidiaDriverVersion() {
    auto fn = QueryNvApi<NvApiGetDriverAndBranchVersionFn>(kNvApiIdGetDriverAndBranchVersion);
    if (!fn) {
        return {};
    }
    u32 version = 0;
    char branch[128]{};
    if (fn(&version, branch) == kNvApiOk && version > 0) {
        return QStringLiteral("%1.%2").arg(version / 100).arg(version % 100, 2, 10, QLatin1Char('0'));
    }
    return {};
}

QString ReadAmdDriverVersion() {
    char buf[256]{};
    DWORD sz = sizeof(buf);
    if (RegGetValueA(HKEY_LOCAL_MACHINE, "SOFTWARE\\AMD\\CN", "RadeonSoftwareVersion",
                     RRF_RT_REG_SZ, nullptr, buf, &sz) == ERROR_SUCCESS) {
        const QString ver = QString::fromUtf8(buf).trimmed();
        if (!ver.isEmpty()) {
            return ver;
        }
    }
    HKEY class_key = nullptr;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE,
                      "SYSTEM\\CurrentControlSet\\Control\\Class\\{4d36e968-e325-11ce-bfc1-08002be10318}",
                      0, KEY_READ, &class_key) == ERROR_SUCCESS) {
        for (DWORD idx = 0; idx < 16; ++idx) {
            char sub_name[32]{};
            std::snprintf(sub_name, sizeof(sub_name), "%04lu", static_cast<unsigned long>(idx));
            HKEY sub_key = nullptr;
            if (RegOpenKeyExA(class_key, sub_name, 0, KEY_READ, &sub_key) == ERROR_SUCCESS) {
                char matching_id[128]{};
                DWORD id_sz = sizeof(matching_id);
                if (RegGetValueA(sub_key, nullptr, "MatchingDeviceId", RRF_RT_REG_SZ, nullptr,
                                 matching_id, &id_sz) == ERROR_SUCCESS) {
                    if ( QString::fromUtf8(matching_id).contains(QStringLiteral("VEN_1002"), Qt::CaseInsensitive)) {
                        char radeon_ver[128]{};
                        DWORD r_sz = sizeof(radeon_ver);
                        if (RegGetValueA(sub_key, nullptr, "RadeonSoftwareVersion", RRF_RT_REG_SZ,
                                         nullptr, radeon_ver, &r_sz) == ERROR_SUCCESS) {
                            const QString v = QString::fromUtf8(radeon_ver).trimmed();
                            if (!v.isEmpty()) {
                                RegCloseKey(sub_key);
                                RegCloseKey(class_key);
                                return v;
                            }
                        }
                        char drv_ver[128]{};
                        DWORD d_sz = sizeof(drv_ver);
                        if (RegGetValueA(sub_key, nullptr, "DriverVersion", RRF_RT_REG_SZ,
                                         nullptr, drv_ver, &d_sz) == ERROR_SUCCESS) {
                            const QString v = QString::fromUtf8(drv_ver).trimmed();
                            if (!v.isEmpty()) {
                                RegCloseKey(sub_key);
                                RegCloseKey(class_key);
                                return v;
                            }
                        }
                    }
                }
                RegCloseKey(sub_key);
            }
        }
        RegCloseKey(class_key);
    }
    return {};
}
#endif

GpuSnapshot DetectGpuSnapshot() {
    GpuSnapshot snap;
#ifdef _WIN32
    IDXGIFactory1* factory = nullptr;
    if (SUCCEEDED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory)))) {
        IDXGIAdapter1* adapter = nullptr;
        std::uint64_t best_vram = 0;
        for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
            DXGI_ADAPTER_DESC1 desc{};
            if (SUCCEEDED(adapter->GetDesc1(&desc)) && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) {
                if (desc.DedicatedVideoMemory >= best_vram || snap.gpu_name.isEmpty()) {
                    best_vram = desc.DedicatedVideoMemory;
                    snap.gpu_name = QString::fromWCharArray(desc.Description).trimmed();
                    snap.vram_gib = static_cast<double>(best_vram) / (1024.0 * 1024.0 * 1024.0);
                    if (desc.VendorId == 0x10DE) {
                        snap.vendor = GpuVendorKind::Nvidia;
                    } else if (desc.VendorId == 0x1002) {
                        snap.vendor = GpuVendorKind::Amd;
                    } else if (desc.VendorId == 0x8086) {
                        snap.vendor = GpuVendorKind::Intel;
                    }
                }
            }
            adapter->Release();
        }
        factory->Release();
    }
    if (snap.vendor == GpuVendorKind::Nvidia) {
        snap.driver_version = ReadNvidiaDriverVersion();
    } else if (snap.vendor == GpuVendorKind::Amd) {
        snap.driver_version = ReadAmdDriverVersion();
    }
#endif
    if (snap.gpu_name.isEmpty()) {
        snap.gpu_name = QStringLiteral("Vulkan Compatible GPU");
    }
    if (snap.driver_version.isEmpty()) {
        snap.driver_version = QStringLiteral("Active System Driver");
    }
    return snap;
}

NvidiaCacheLimitInfo QueryNvidiaCacheLimit() {
    NvidiaCacheLimitInfo info;
#ifdef _WIN32
    auto create_session = QueryNvApi<NvApiDrsCreateSessionFn>(kNvApiIdDrsCreateSession);
    auto destroy_session = QueryNvApi<NvApiDrsDestroySessionFn>(kNvApiIdDrsDestroySession);
    auto load_settings = QueryNvApi<NvApiDrsLoadSettingsFn>(kNvApiIdDrsLoadSettings);
    auto get_base_profile = QueryNvApi<NvApiDrsGetBaseProfileFn>(kNvApiIdDrsGetBaseProfile);
    auto get_setting = QueryNvApi<NvApiDrsGetSettingFn>(kNvApiIdDrsGetSetting);

    if (!create_session || !destroy_session || !load_settings || !get_base_profile || !get_setting) {
        info.status_text = QStringLiteral("NVAPI not available on this system");
        return info;
    }

    void* session = nullptr;
    if (create_session(&session) != kNvApiOk || !session) {
        info.status_text = QStringLiteral("Could not open NVAPI DRS session");
        return info;
    }

    struct SessionGuard {
        void* s;
        NvApiDrsDestroySessionFn fn;
        ~SessionGuard() {
            if (s && fn) {
                fn(s);
            }
        }
    } guard{session, destroy_session};

    if (load_settings(session) != kNvApiOk) {
        info.status_text = QStringLiteral("Could not load NVIDIA DRS settings");
        return info;
    }

    void* profile = nullptr;
    if (get_base_profile(session, &profile) != kNvApiOk || !profile) {
        info.status_text = QStringLiteral("Could not read NVIDIA base profile");
        return info;
    }

    info.supported = true;
    std::vector<u8> buf(kNvDrsSettingSize, 0);
    std::memcpy(buf.data(), &kNvDrsSettingVersion1, sizeof(u32));

    const int status = get_setting(session, profile, kShaderCacheSizeSettingId, buf.data());
    if (status == kNvApiSettingNotFound) {
        info.is_driver_default = true;
        info.limit_mib = 4096;
        info.status_text = QStringLiteral("Driver Default (4 GB)");
        return info;
    }
    if (status != kNvApiOk) {
        info.status_text = QStringLiteral("Driver Default (status %1)").arg(status);
        return info;
    }

    u32 is_predefined = 0;
    u32 current_val = 0;
    std::memcpy(&is_predefined, buf.data() + kOffIsCurrentPredefined, sizeof(u32));
    std::memcpy(&current_val, buf.data() + kOffCurrentValue, sizeof(u32));

    info.is_driver_default = (is_predefined != 0);
    info.limit_mib = current_val;
    if (current_val == kUnlimitedCacheValue) {
        info.is_unlimited = true;
        info.status_text = QStringLiteral("Unlimited");
    } else if (current_val == 0) {
        info.is_disabled = true;
        info.status_text = QStringLiteral("Disabled (0 MB)");
    } else if (current_val >= 1024) {
        info.status_text = QStringLiteral("%1 GB%2")
                               .arg(current_val / 1024)
                               .arg(info.is_driver_default ? QStringLiteral(" (Driver Default)") : QString{});
    } else {
        info.status_text = QStringLiteral("%1 MB").arg(current_val);
    }
#endif
    return info;
}

bool ApplyNvidiaCacheLimitDirect(const QString& spec, QString& out_msg, bool* out_needs_admin = nullptr) {
    if (out_needs_admin) {
        *out_needs_admin = false;
    }
#ifdef _WIN32
    auto create_session = QueryNvApi<NvApiDrsCreateSessionFn>(kNvApiIdDrsCreateSession);
    auto destroy_session = QueryNvApi<NvApiDrsDestroySessionFn>(kNvApiIdDrsDestroySession);
    auto load_settings = QueryNvApi<NvApiDrsLoadSettingsFn>(kNvApiIdDrsLoadSettings);
    auto save_settings = QueryNvApi<NvApiDrsSaveSettingsFn>(kNvApiIdDrsSaveSettings);
    auto get_base_profile = QueryNvApi<NvApiDrsGetBaseProfileFn>(kNvApiIdDrsGetBaseProfile);
    auto set_setting = QueryNvApi<NvApiDrsSetSettingFn>(kNvApiIdDrsSetSetting);
    auto delete_setting = QueryNvApi<NvApiDrsDeleteProfileSettingFn>(kNvApiIdDrsDeleteProfileSetting);

    if (!create_session || !destroy_session || !load_settings || !save_settings ||
        !get_base_profile || !set_setting || !delete_setting) {
        out_msg = QStringLiteral("NVIDIA NVAPI DRS functions are not available on this system.");
        return false;
    }

    void* session = nullptr;
    if (create_session(&session) != kNvApiOk || !session) {
        out_msg = QStringLiteral("Failed to create NVAPI DRS session.");
        return false;
    }
    struct SessionGuard {
        void* s;
        NvApiDrsDestroySessionFn fn;
        ~SessionGuard() {
            if (s && fn) {
                fn(s);
            }
        }
    } guard{session, destroy_session};

    if (load_settings(session) != kNvApiOk) {
        out_msg = QStringLiteral("Failed to load NVIDIA DRS settings.");
        return false;
    }

    void* profile = nullptr;
    if (get_base_profile(session, &profile) != kNvApiOk || !profile) {
        out_msg = QStringLiteral("Failed to open NVIDIA base profile.");
        return false;
    }

    const QString clean = spec.trimmed().toLower();
    if (clean == QStringLiteral("default")) {
        const int del_res = delete_setting(session, profile, kShaderCacheSizeSettingId);
        if (del_res != kNvApiOk && del_res != kNvApiSettingNotFound) {
            if (del_res == kNvApiInvalidUserPrivilege && out_needs_admin) {
                *out_needs_admin = true;
            }
            out_msg = QStringLiteral("NvAPI_DRS_DeleteProfileSetting failed (code %1).").arg(del_res);
            return false;
        }
    } else {
        u32 value_mib = 10240;
        if (clean == QStringLiteral("unlimited")) {
            value_mib = kUnlimitedCacheValue;
        } else {
            bool ok = false;
            const u32 parsed = clean.toUInt(&ok);
            if (!ok) {
                out_msg = QStringLiteral("Invalid cache limit value: %1").arg(spec);
                return false;
            }
            value_mib = parsed;
        }

        std::vector<u8> buf(kNvDrsSettingSize, 0);
        const u32 setting_id = kShaderCacheSizeSettingId;
        const u32 setting_type = 0; // NVDRS_DWORD_TYPE
        std::memcpy(buf.data(), &kNvDrsSettingVersion1, sizeof(u32));
        std::memcpy(buf.data() + kOffSettingId, &setting_id, sizeof(u32));
        std::memcpy(buf.data() + kOffSettingType, &setting_type, sizeof(u32));
        std::memcpy(buf.data() + kOffCurrentValue, &value_mib, sizeof(u32));

        const int set_res = set_setting(session, profile, buf.data());
        if (set_res != kNvApiOk) {
            if (set_res == kNvApiInvalidUserPrivilege && out_needs_admin) {
                *out_needs_admin = true;
            }
            out_msg = QStringLiteral("NvAPI_DRS_SetSetting failed (code %1).").arg(set_res);
            return false;
        }
    }

    const int save_res = save_settings(session);
    if (save_res != kNvApiOk) {
        if (save_res == kNvApiInvalidUserPrivilege && out_needs_admin) {
            *out_needs_admin = true;
        }
        out_msg = QStringLiteral("Changing NVIDIA driver shader cache size requires Administrator privileges (code %1).").arg(save_res);
        return false;
    }

    out_msg = QStringLiteral("NVIDIA driver shader cache size updated successfully.");
    return true;
#else
    (void)spec;
    out_msg = QStringLiteral("NVIDIA DRS configuration is only supported on Windows.");
    return false;
#endif
}

// ============================================================================
// Windows D3DSCache Automatic Disk Cleanup Protection
// (Matches SCSKiller.Core.App.D3DSCache.CleanupKept / KeepFromCleanup)
// ============================================================================
constexpr const char* kD3DSCacheVolumeCacheKey =
    "SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Explorer\\VolumeCaches\\D3D Shader Cache";

bool IsWindowsShaderCleanupProtected() {
#ifdef _WIN32
    DWORD val = 1;
    DWORD sz = sizeof(val);
    const LSTATUS st = RegGetValueA(HKEY_LOCAL_MACHINE, kD3DSCacheVolumeCacheKey, "Autorun",
                                    RRF_RT_REG_DWORD, nullptr, &val, &sz);
    if (st == ERROR_FILE_NOT_FOUND) {
        return true;
    }
    if (st == ERROR_SUCCESS) {
        return val == 0;
    }
#endif
    return false;
}

bool ApplyWindowsShaderCleanupDirect(bool keep_safe, QString& out_msg, bool* out_needs_admin = nullptr) {
    if (out_needs_admin) {
        *out_needs_admin = false;
    }
#ifdef _WIN32
    HKEY key = nullptr;
    const LSTATUS open_st = RegOpenKeyExA(HKEY_LOCAL_MACHINE, kD3DSCacheVolumeCacheKey, 0,
                                          KEY_READ | KEY_WRITE, &key);
    if (open_st == ERROR_ACCESS_DENIED) {
        if (out_needs_admin) {
            *out_needs_admin = true;
        }
        out_msg = QStringLiteral("Administrator rights are required to update Windows Disk Cleanup settings.");
        return false;
    }
    if (open_st != ERROR_SUCCESS || !key) {
        out_msg = QStringLiteral("Windows Disk Cleanup has no D3D Shader Cache entry on this PC.");
        return false;
    }

    if (keep_safe) {
        DWORD current = 1;
        DWORD sz = sizeof(current);
        if (RegGetValueA(key, nullptr, "Autorun", RRF_RT_REG_DWORD, nullptr, &current, &sz) == ERROR_SUCCESS &&
            current != 0) {
            RegSetValueExA(key, "SCSKillerAutorun", 0, REG_DWORD,
                           reinterpret_cast<const BYTE*>(&current), sizeof(current));
        }
        const DWORD zero = 0;
        const LSTATUS set_st = RegSetValueExA(key, "Autorun", 0, REG_DWORD,
                                              reinterpret_cast<const BYTE*>(&zero), sizeof(zero));
        RegCloseKey(key);
        if (set_st != ERROR_SUCCESS) {
            out_msg = QStringLiteral("Failed to write Autorun=0 (error %1).").arg(set_st);
            return false;
        }
        out_msg = QStringLiteral("Windows automatic disk cleanup will no longer delete compiled shaders.");
        return true;
    } else {
        DWORD saved = 1;
        DWORD sz = sizeof(saved);
        if (RegGetValueA(key, nullptr, "SCSKillerAutorun", RRF_RT_REG_DWORD, nullptr, &saved, &sz) !=
            ERROR_SUCCESS || saved == 0) {
            saved = 1;
        }
        const LSTATUS set_st = RegSetValueExA(key, "Autorun", 0, REG_DWORD,
                                              reinterpret_cast<const BYTE*>(&saved), sizeof(saved));
        RegDeleteValueA(key, "SCSKillerAutorun");
        RegCloseKey(key);
        if (set_st != ERROR_SUCCESS) {
            out_msg = QStringLiteral("Failed to restore Autorun (error %1).").arg(set_st);
            return false;
        }
        out_msg = QStringLiteral("Windows automatic disk cleanup is allowed to clear compiled shaders again.");
        return true;
    }
#else
    (void)keep_safe;
    out_msg = QStringLiteral("Windows Disk Cleanup setting is only available on Windows.");
    return false;
#endif
}

bool RunElevatedSelfCommand(const QString& flag, const QString& arg, QString& out_msg) {
#ifdef _WIN32
    wchar_t exe_buf[MAX_PATH]{};
    if (GetModuleFileNameW(nullptr, exe_buf, MAX_PATH) == 0) {
        out_msg = QStringLiteral("Could not determine executable path.");
        return false;
    }
    const QString result_file =
        QDir::temp().filePath(QStringLiteral("dekubi_scs_result_%1.txt").arg(GetCurrentProcessId()));
    QFile::remove(result_file);

    const QString params = QStringLiteral("%1 %2 --result \"%3\"").arg(flag, arg, result_file);
    const std::wstring params_w = params.toStdWString();

    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS;
    sei.lpVerb = L"runas";
    sei.lpFile = exe_buf;
    sei.lpParameters = params_w.c_str();
    sei.nShow = SW_HIDE;

    if (!ShellExecuteExW(&sei)) {
        const DWORD err = GetLastError();
        if (err == ERROR_CANCELLED) {
            out_msg = QStringLiteral("Administrator elevation was cancelled.");
        } else {
            out_msg = QStringLiteral("Failed to start elevated helper (error %1).").arg(err);
        }
        return false;
    }

    if (sei.hProcess) {
        WaitForSingleObject(sei.hProcess, 15000);
        DWORD exit_code = 1;
        GetExitCodeProcess(sei.hProcess, &exit_code);
        CloseHandle(sei.hProcess);

        QFile res(result_file);
        if (res.open(QIODevice::ReadOnly)) {
            out_msg = QString::fromUtf8(res.readAll()).trimmed();
            res.close();
        }
        QFile::remove(result_file);
        if (exit_code == 0) {
            if (out_msg.isEmpty()) {
                out_msg = QStringLiteral("Setting applied successfully.");
            }
            return true;
        }
        if (out_msg.isEmpty()) {
            out_msg = QStringLiteral("Elevated helper exited with code %1.").arg(exit_code);
        }
        return false;
    }
#else
    (void)flag;
    (void)arg;
#endif
    out_msg = QStringLiteral("Elevation not supported on this platform.");
    return false;
}

// ============================================================================
// Persistent Switch Helper (Updates user nx2_switches.txt + live environment)
// ============================================================================
void SetPersistentSwitch(const std::string& key, const std::string& value) {
#ifdef _WIN32
    _putenv_s(key.c_str(), value.c_str());
#else
    setenv(key.c_str(), value.c_str(), 1);
#endif
    qputenv(key.c_str(), QByteArray::fromStdString(value));

    const fs::path path = Nx2UserSwitchFile();
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);

    std::vector<std::string> lines;
    bool replaced = false;
    if (fs::exists(path, ec)) {
        std::ifstream in(path);
        std::string line;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            std::string trimmed = line;
            const auto first = trimmed.find_first_not_of(" \t");
            if (first != std::string::npos && trimmed[first] != '#') {
                const auto eq = trimmed.find('=', first);
                if (eq != std::string::npos) {
                    std::string k = trimmed.substr(first, eq - first);
                    while (!k.empty() && (k.back() == ' ' || k.back() == '\t')) {
                        k.pop_back();
                    }
                    if (k == key) {
                        lines.push_back(key + "=" + value);
                        replaced = true;
                        continue;
                    }
                }
            }
            lines.push_back(line);
        }
    }
    if (!replaced) {
        lines.push_back(key + "=" + value);
    }
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    for (const auto& l : lines) {
        out << l << '\n';
    }
}

std::string GetSwitchOrDefault(const char* key, const char* def) {
    const char* val = std::getenv(key);
    if (val && *val) {
        return std::string{val};
    }
    return std::string{def};
}

// ============================================================================
// Per-Game Shader Cache & Precompiled Pipeline Inspector
// ============================================================================
u64 ReadNx2PrepRecordCount(const fs::path& prep_file) {
    std::ifstream in(prep_file, std::ios::binary);
    if (!in) {
        return 0;
    }
    std::array<char, 8> magic{};
    u32 version = 0;
    u32 env_count = 0;
    u32 record_count = 0;
    in.read(magic.data(), magic.size())
        .read(reinterpret_cast<char*>(&version), sizeof(version))
        .read(reinterpret_cast<char*>(&env_count), sizeof(env_count))
        .read(reinterpret_cast<char*>(&record_count), sizeof(record_count));
    if (!in || std::string_view{magic.data(), magic.size()} != "NX2PREP1") {
        return 0;
    }
    return record_count;
}

GameShaderStatus InspectGameShaderCache(const ScsGameEntry& game) {
    GameShaderStatus st;
    st.title_id = game.program_id;
    st.title = game.title;
    st.game_path = game.path;

    const fs::path shader_root = Common::FS::GetEdenPath(Common::FS::EdenPath::ShaderDir);
    char hex_id[32]{};
    std::snprintf(hex_id, sizeof(hex_id), "%016llx", static_cast<unsigned long long>(game.program_id));
    st.shader_dir = shader_root / hex_id;

    std::error_code ec;
    if (fs::is_directory(st.shader_dir, ec)) {
        for (fs::directory_iterator it{st.shader_dir, ec}, end; !ec && it != end; it.increment(ec)) {
            if (!it->is_regular_file(ec)) {
                continue;
            }
            const auto fname = it->path().filename().string();
            const u64 fsize = it->file_size(ec);
            st.total_bytes += fsize;

            if (fname.ends_with(".nx2prep")) {
                st.has_precompiled_prep = true;
                st.precompiled_records = std::max(st.precompiled_records, ReadNx2PrepRecordCount(it->path()));
            } else if (fname.starts_with("precompiled_infos.") && fname.ends_with(".bin")) {
                st.has_kept_spirv = true;
            } else if (fname.starts_with("precompiled_prepared.") && fname.ends_with(".txt")) {
                st.has_prepared_stamp = (fsize > 0);
            } else if (fname == "warm-compute.bin") {
                st.has_warm_compute = (fsize > 0);
                st.warm_compute_count = VideoCommon::ShaderWarm::ReadWarmCount(it->path());
            } else if (fname == "warm-graphics.bin") {
                st.has_warm_graphics = (fsize > 0);
                st.warm_graphics_count = VideoCommon::ShaderWarm::ReadWarmCount(it->path());
            } else if (fname.starts_with("vulkan-") && fname.ends_with(".bin")) {
                st.has_transferable_cache = (fsize > 0);
            }
        }
    }

    if (!st.has_precompiled_prep) {
        if (const auto recipe = VideoCommon::Nx2Precompile::FindRecipe(game.program_id, st.shader_dir, 54)) {
            st.has_precompiled_prep = true;
            if (st.precompiled_records == 0 && game.program_id == kOcarinaTitleId) {
                st.precompiled_records = 132606;
            }
        }
    }

    if (st.has_prepared_stamp && st.has_kept_spirv) {
        st.status_badge = QStringLiteral("WARMED (100% KEPT SPIR-V)");
        st.status_color = QStringLiteral("#22c55e");
    } else if (st.has_prepared_stamp || (st.has_warm_compute && st.has_warm_graphics)) {
        st.status_badge = QStringLiteral("WARMED");
        st.status_color = QStringLiteral("#4ade80");
    } else if (st.has_precompiled_prep || st.precompiled_records > 0 || st.has_transferable_cache) {
        st.status_badge = QStringLiteral("READY TO WARM");
        st.status_color = QStringLiteral("#f59e0b");
    } else {
        st.status_badge = QStringLiteral("READY (EXTRACT FROM GAME)");
        st.status_color = QStringLiteral("#38bdf8");
    }

    QStringList parts;
    if (st.precompiled_records > 0) {
        parts << QStringLiteral("%1 precompiled pipelines").arg(st.precompiled_records);
    }
    if (st.has_kept_spirv) {
        parts << QStringLiteral("NX2KEPT5 zero-translation SPIR-V active");
    }
    if (st.has_warm_compute || st.has_warm_graphics) {
        parts << QStringLiteral("Warm archives: %1 compute / %2 graphics")
                     .arg(st.warm_compute_count)
                     .arg(st.warm_graphics_count);
    }
    parts << QStringLiteral("Cache on disk: %1").arg(FormatBytes(st.total_bytes));
    st.detail_text = parts.join(QStringLiteral("  •  "));
    return st;
}

QString FindStandaloneScsKillerExe() {
    const QStringList candidates = {
        QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("SCSKiller/SCSKiller.exe")),
        QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("SCSKiller/current/SCSKiller.exe")),
        QStringLiteral("C:/Users/User/projects/SCSKiller/SCSKiller.exe"),
        QStringLiteral("C:/Users/User/projects/SCSKiller/current/SCSKiller.exe"),
    };
    for (const QString& c : candidates) {
        if (QFileInfo::exists(c)) {
            return c;
        }
    }
    return {};
}

} // namespace

bool HandleScsKillerCli(int argc, char* argv[], int* exit_code) {
    QString nvidia_cache_arg;
    QString shader_cleanup_arg;
    QString result_path;

    for (int i = 1; i < argc; ++i) {
        const std::string_view arg{argv[i]};
        if (arg == "--scs-set-nvidia-cache" && i + 1 < argc) {
            nvidia_cache_arg = QString::fromUtf8(argv[++i]);
        } else if (arg == "--scs-shader-cleanup" && i + 1 < argc) {
            shader_cleanup_arg = QString::fromUtf8(argv[++i]);
        } else if (arg == "--result" && i + 1 < argc) {
            result_path = QString::fromUtf8(argv[++i]);
        }
    }

    if (nvidia_cache_arg.isEmpty() && shader_cleanup_arg.isEmpty()) {
        return false;
    }

    QString message;
    bool ok = false;
    if (!nvidia_cache_arg.isEmpty()) {
        ok = ApplyNvidiaCacheLimitDirect(nvidia_cache_arg, message, nullptr);
    } else if (!shader_cleanup_arg.isEmpty()) {
        const bool keep = (shader_cleanup_arg.compare(QStringLiteral("keep"), Qt::CaseInsensitive) == 0);
        ok = ApplyWindowsShaderCleanupDirect(keep, message, nullptr);
    }

    if (!result_path.isEmpty()) {
        QFile out(result_path);
        if (out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            out.write(message.toUtf8());
            out.close();
        }
    }

    if (exit_code) {
        *exit_code = ok ? 0 : 1;
    }
    return true;
}

void CheckScsDriverUpdateOnStartup() {
    if (GetSwitchOrDefault("EDEN_NX2_SCS_AUTO_REWARM", "1") == "0") {
        return;
    }
    const GpuSnapshot snap = DetectGpuSnapshot();
    if (snap.driver_version.isEmpty()) {
        return;
    }
    const fs::path shader_root = Common::FS::GetEdenPath(Common::FS::EdenPath::ShaderDir);
    std::error_code ec;
    fs::create_directories(shader_root, ec);
    const fs::path driver_stamp_file = shader_root / "scskiller_driver.txt";
    const std::string current_stamp =
        QStringLiteral("%1 | %2").arg(snap.gpu_name, snap.driver_version).toStdString();

    std::string previous_stamp;
    if (fs::exists(driver_stamp_file, ec)) {
        std::ifstream in(driver_stamp_file);
        std::getline(in, previous_stamp);
        if (!previous_stamp.empty() && previous_stamp.back() == '\r') {
            previous_stamp.pop_back();
        }
    }

    if (!previous_stamp.empty() && previous_stamp != current_stamp) {
        LOG_INFO(Frontend,
                 "SCSKiller: GPU driver changed ({} -> {}): clearing stale driver warm markers "
                 "while keeping translated NX2KEPT5 SPIR-V for fast re-warming",
                 previous_stamp, current_stamp);
        for (fs::directory_iterator it{shader_root, ec}, end; !ec && it != end; it.increment(ec)) {
            if (!it->is_directory(ec)) {
                continue;
            }
            for (fs::directory_iterator sub{it->path(), ec}, sub_end; !ec && sub != sub_end;
                 sub.increment(ec)) {
                if (!sub->is_regular_file(ec)) {
                    continue;
                }
                const std::string fname = sub->path().filename().string();
                if (fname.ends_with(".done") ||
                    (fname.starts_with("precompiled_prepared.") && fname.ends_with(".txt"))) {
                    fs::remove(sub->path(), ec);
                }
            }
        }
    }

    std::ofstream out(driver_stamp_file, std::ios::binary | std::ios::trunc);
    out << current_stamp << '\n';
}

void RunScsKillerOnGameLaunch() {
    if (GetSwitchOrDefault("EDEN_NX2_SCS_AUTO_LAUNCH", "1") == "0") {
        return;
    }

    // 1. Check for GPU driver updates and clear stale warm markers while keeping valid SPIR-V.
    CheckScsDriverUpdateOnStartup();

    // 2. Ensure fast-path precompiled shader loading & background OS cache pre-read are active.
    auto set_env_if_unset = [](const char* name, const char* value) {
        if (const char* cur = std::getenv(name); cur != nullptr && cur[0] != '\0') {
            return;
        }
#ifdef _WIN32
        SetEnvironmentVariableA(name, value);
        _putenv_s(name, value);
#else
        setenv(name, value, 0);
#endif
    };
    if (GetSwitchOrDefault("EDEN_NX2_PRECOMPILED_FAST", "1") != "0") {
        set_env_if_unset("EDEN_NX2_PRECOMPILED_FAST", "1");
        set_env_if_unset("FRITCHII_PREP_FASTPATH_IO", "1");
    }

    const GpuSnapshot snap = DetectGpuSnapshot();
    if (snap.vendor == GpuVendorKind::Nvidia) {
        // 3. Silently ensure NVIDIA's driver shader cache isn't capped at the tiny 4 GB default.
        const NvidiaCacheLimitInfo nv = QueryNvidiaCacheLimit();
        if (nv.supported && !nv.is_unlimited &&
            (nv.is_disabled || nv.is_driver_default || nv.limit_mib < 10240U)) {
            QString msg;
            bool needs_admin = false;
            if (ApplyNvidiaCacheLimitDirect(QStringLiteral("10gb"), msg, &needs_admin)) {
                LOG_INFO(Frontend, "SCSKiller (Auto): Raised NVIDIA driver shader cache to 10 GB");
            } else if (!needs_admin) {
                LOG_WARNING(Frontend, "SCSKiller (Auto): NVIDIA cache unlock skipped: {}",
                            msg.toStdString());
            }
        }
    } else if (snap.vendor == GpuVendorKind::Amd) {
        // 4. On AMD GPUs, keep persistent VkPipelineCache enabled unless explicitly disabled.
        if (GetSwitchOrDefault("EDEN_NX2_AMD_APP_CACHE", "1") != "0") {
            set_env_if_unset("EDEN_NX2_AMD_APP_CACHE", "1");
        }
    }

#ifdef _WIN32
    // 5. (2.0.7, the SCSKiller window is gone) keep Windows Disk Cleanup away from the shader
    // caches automatically; without admin rights it is skipped quietly (no UAC prompt).
    if (!IsWindowsShaderCleanupProtected()) {
        QString msg;
        bool needs_admin = false;
        if (ApplyWindowsShaderCleanupDirect(true, msg, &needs_admin)) {
            LOG_INFO(Frontend, "SCSKiller (Auto): Windows Disk Cleanup now keeps shader caches");
        } else {
            LOG_INFO(Frontend, "SCSKiller (Auto): Disk Cleanup protection skipped{}: {}",
                     needs_admin ? " (needs admin)" : "", msg.toStdString());
        }
    }
#endif

    LOG_INFO(Frontend, "SCSKiller (Auto): Pre-launch checks complete ({} | {})",
             snap.gpu_name.toStdString(), snap.driver_version.toStdString());
}

void ShowScsKillerWindow(QWidget* parent, ScsKillerHooks hooks) {
    auto* dialog = new QDialog(parent);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(QObject::tr("Dekubi Ally — SCSKiller (Shader Stutter Killer & Cache Manager)"));
    dialog->setMinimumSize(860, 720);
    dialog->resize(920, 780);
    dialog->setStyleSheet(QStringLiteral(
        "QDialog { background-color: #101216; color: #f4f4f6; }"
        "QFrame#ScsCard { background-color: #171a21; border: 1px solid #262b36; border-radius: 12px; }"
        "QFrame#ScsHeaderCard { background: qlineargradient(x1:0, y1:0, x2:1, y2:0, stop:0 #13281c, stop:1 #171a21); "
        "                       border: 1px solid #22c55e; border-radius: 12px; }"
        "QLabel { color: #e4e4e7; }"
        "QPushButton { background-color: #232730; color: #f4f4f6; border: 1px solid #343a46; "
        "              border-radius: 8px; padding: 8px 16px; font-weight: 600; min-height: 22px; }"
        "QPushButton:hover { background-color: #2e3440; border-color: #4ade80; }"
        "QPushButton:disabled { background-color: #181a20; color: #636975; border-color: #22262e; }"
        "QPushButton#ScsPrimaryBtn { background-color: #22c55e; color: #09140d; border: 1px solid #4ade80; font-weight: 700; }"
        "QPushButton#ScsPrimaryBtn:hover { background-color: #4ade80; }"
        "QPushButton#ScsDangerBtn { background-color: #2b1719; color: #fca5a5; border: 1px solid #7f1d1d; }"
        "QPushButton#ScsDangerBtn:hover { background-color: #451a1d; border-color: #ef4444; }"
        "QComboBox { background-color: #232730; color: #f4f4f6; border: 1px solid #343a46; "
        "            border-radius: 7px; padding: 6px 12px; min-height: 22px; }"
        "QComboBox:hover { border-color: #22c55e; }"
        "QCheckBox { color: #e4e4e7; spacing: 8px; font-weight: 500; }"
        "QCheckBox::indicator { width: 18px; height: 18px; border-radius: 4px; border: 1px solid #4b5563; background: #1f242d; }"
        "QCheckBox::indicator:checked { background-color: #22c55e; border-color: #4ade80; }"
        "QProgressBar { background-color: #1f242d; border: 1px solid #2e3440; border-radius: 6px; text-align: center; color: #ffffff; font-weight: 700; min-height: 20px; }"
        "QProgressBar::chunk { background-color: #22c55e; border-radius: 5px; }"
        "QScrollArea { border: none; background: transparent; }"));

    auto* root_layout = new QVBoxLayout(dialog);
    root_layout->setContentsMargins(18, 18, 18, 18);
    root_layout->setSpacing(12);

    // ========================================================================
    // Top Banner
    // ========================================================================
    auto* header_card = new QFrame(dialog);
    header_card->setObjectName(QStringLiteral("ScsHeaderCard"));
    auto* header_layout = new QHBoxLayout(header_card);
    header_layout->setContentsMargins(18, 14, 18, 14);

    auto* header_text_col = new QVBoxLayout;
    auto* title_lbl = new QLabel(QStringLiteral(
        "<span style='font-size:16pt; font-weight:800; color:#4ade80;'>⚡ SCSKiller — Shader Compilation Stutter Killer</span>"), header_card);
    auto* sub_lbl = new QLabel(QObject::tr(
        "Eliminates in-game shader compilation stutters via ahead-of-time Vulkan pipeline warming, "
        "NX2KEPT5 zero-translation SPIR-V caching, AMD careful multi-pass retention, and GPU driver cache unlocking."), header_card);
    sub_lbl->setWordWrap(true);
    sub_lbl->setStyleSheet(QStringLiteral("color: #a1a1aa; font-size: 9.5pt;"));
    header_text_col->addWidget(title_lbl);
    header_text_col->addWidget(sub_lbl);
    header_layout->addLayout(header_text_col, 1);

    const QString standalone_exe = FindStandaloneScsKillerExe();
    if (!standalone_exe.isEmpty()) {
        auto* launch_ext_btn = new QPushButton(QObject::tr("🚀 Launch Standalone SCSKiller App"), header_card);
        QObject::connect(launch_ext_btn, &QPushButton::clicked, dialog, [standalone_exe] {
            QProcess::startDetached(standalone_exe, {}, QFileInfo(standalone_exe).absolutePath());
        });
        header_layout->addWidget(launch_ext_btn);
    }
    root_layout->addWidget(header_card);

    // Scrollable main content
    auto* scroll = new QScrollArea(dialog);
    scroll->setWidgetResizable(true);
    auto* content = new QWidget(scroll);
    auto* content_layout = new QVBoxLayout(content);
    content_layout->setContentsMargins(2, 2, 6, 2);
    content_layout->setSpacing(14);

    const GpuSnapshot gpu = DetectGpuSnapshot();

    // ========================================================================
    // Card 1: GPU Driver Shader Cache & Windows Cleanup Protection
    // ========================================================================
    auto* driver_card = new QFrame(content);
    driver_card->setObjectName(QStringLiteral("ScsCard"));
    auto* driver_layout = new QVBoxLayout(driver_card);
    driver_layout->setContentsMargins(16, 14, 16, 14);
    driver_layout->setSpacing(10);

    const QString vendor_badge =
        gpu.vendor == GpuVendorKind::Nvidia ? QStringLiteral("NVIDIA")
        : gpu.vendor == GpuVendorKind::Amd  ? QStringLiteral("AMD")
        : gpu.vendor == GpuVendorKind::Intel ? QStringLiteral("INTEL")
                                             : QStringLiteral("VULKAN");

    auto* gpu_title = new QLabel(QStringLiteral(
        "<b style='font-size:11.5pt; color:#4ade80;'>1. GPU Driver Shader Cache & OS Protection</b>"
        "<br><span style='color:#d4d4d8;'>Active GPU: <b>%1</b> (%2)  •  Driver: <b>%3</b></span>")
        .arg(gpu.gpu_name.toHtmlEscaped(), vendor_badge, gpu.driver_version.toHtmlEscaped()), driver_card);
    driver_layout->addWidget(gpu_title);

    auto* cache_inventory_lbl = new QLabel(driver_card);
    cache_inventory_lbl->setWordWrap(true);
    cache_inventory_lbl->setStyleSheet(QStringLiteral(
        "background-color: #111318; border: 1px solid #262b36; border-radius: 8px; padding: 10px; font-size: 9.5pt;"));
    driver_layout->addWidget(cache_inventory_lbl);

    // NVIDIA Shader Cache Size Unlocker Row
    auto* nv_row = new QHBoxLayout;
    auto* nv_label = new QLabel(driver_card);
    nv_label->setWordWrap(true);
    auto* nv_combo = new QComboBox(driver_card);
    nv_combo->addItem(QObject::tr("Driver Default (4 GB)"), QStringLiteral("default"));
    nv_combo->addItem(QObject::tr("10 GB (Recommended for OoT)"), QStringLiteral("10240"));
    nv_combo->addItem(QObject::tr("32 GB (Heavy Library)"), QStringLiteral("32768"));
    nv_combo->addItem(QObject::tr("64 GB"), QStringLiteral("65536"));
    nv_combo->addItem(QObject::tr("128 GB"), QStringLiteral("131072"));
    nv_combo->addItem(QObject::tr("Unlimited"), QStringLiteral("unlimited"));
    nv_combo->setCurrentIndex(1); // Default selection 10 GB

    auto* nv_apply_btn = new QPushButton(QObject::tr("Unlock / Apply Cache Size"), driver_card);
    nv_apply_btn->setObjectName(QStringLiteral("ScsPrimaryBtn"));
    nv_row->addWidget(nv_label, 1);
    nv_row->addWidget(nv_combo);
    nv_row->addWidget(nv_apply_btn);
    driver_layout->addLayout(nv_row);

    // Windows Disk Cleanup Protection Row
    auto* cleanup_row = new QHBoxLayout;
    auto* cleanup_label = new QLabel(driver_card);
    cleanup_label->setWordWrap(true);
    auto* cleanup_btn = new QPushButton(driver_card);
    cleanup_row->addWidget(cleanup_label, 1);
    cleanup_row->addWidget(cleanup_btn);
    driver_layout->addLayout(cleanup_row);

    auto* driver_feedback_lbl = new QLabel(driver_card);
    driver_feedback_lbl->setWordWrap(true);
    driver_feedback_lbl->setVisible(false);
    driver_layout->addWidget(driver_feedback_lbl);

    content_layout->addWidget(driver_card);

    // ========================================================================
    // Card 2: SCSKiller Warming Engine & Stutter Elimination Settings
    // ========================================================================
    auto* engine_card = new QFrame(content);
    engine_card->setObjectName(QStringLiteral("ScsCard"));
    auto* engine_layout = new QVBoxLayout(engine_card);
    engine_layout->setContentsMargins(16, 14, 16, 14);
    engine_layout->setSpacing(10);

    auto* engine_title = new QLabel(QStringLiteral(
        "<b style='font-size:11.5pt; color:#4ade80;'>2. SCSKiller Warming Engine Configuration</b>"), engine_card);
    engine_layout->addWidget(engine_title);

    // Mode & Threads Row
    auto* mode_row = new QHBoxLayout;
    auto* mode_lbl = new QLabel(QObject::tr("<b>Warming Strategy:</b>"), engine_card);
    auto* mode_combo = new QComboBox(engine_card);
    mode_combo->addItem(QObject::tr("Auto (Fast on NVIDIA, Careful Multi-Pass on AMD)"), QStringLiteral("auto"));
    mode_combo->addItem(QObject::tr("Careful Multi-Pass (2 threads, batched flushes — best driver retention)"), QStringLiteral("1"));
    mode_combo->addItem(QObject::tr("Fast Single-Pass (All CPU threads — fastest compile)"), QStringLiteral("0"));

    const std::string cur_careful = GetSwitchOrDefault("EDEN_NX2_SCS_CAREFUL", "auto");
    if (cur_careful == "1") {
        mode_combo->setCurrentIndex(1);
    } else if (cur_careful == "0") {
        mode_combo->setCurrentIndex(2);
    } else {
        mode_combo->setCurrentIndex(0);
    }

    auto* threads_lbl = new QLabel(QObject::tr("<b>Worker Threads:</b>"), engine_card);
    auto* threads_combo = new QComboBox(engine_card);
    threads_combo->addItem(QObject::tr("Auto (%1 threads)").arg(VideoCommon::Nx2Precompile::Threads()), QStringLiteral("auto"));
    for (int t : {1, 2, 4, 6, 8, 12, 16}) {
        threads_combo->addItem(QObject::tr("%1 threads").arg(t), QString::number(t));
    }
    const std::string cur_threads = GetSwitchOrDefault("EDEN_NX2_PRECOMPILE_THREADS", "auto");
    const int t_idx = threads_combo->findData(QString::fromStdString(cur_threads));
    if (t_idx >= 0) {
        threads_combo->setCurrentIndex(t_idx);
    }

    mode_row->addWidget(mode_lbl);
    mode_row->addWidget(mode_combo, 1);
    mode_row->addSpacing(12);
    mode_row->addWidget(threads_lbl);
    mode_row->addWidget(threads_combo);
    engine_layout->addLayout(mode_row);

    auto* cb_fast_kept = new QCheckBox(QObject::tr(
        "NX2KEPT5 Zero-Translation SPIR-V Fast Path (Draw precompiled pipelines without GPU-thread translation)"), engine_card);
    cb_fast_kept->setChecked(GetSwitchOrDefault("EDEN_NX2_PRECOMPILED_FAST", "1") != "0");

    auto* cb_cross_vendor = new QCheckBox(QObject::tr(
        "Cross-Vendor Recipe Adaptation (Adapt NVIDIA-recorded pipeline keys to AMD / Intel dynamic states)"), engine_card);
    cb_cross_vendor->setChecked(GetSwitchOrDefault("EDEN_NX2_SCS_CROSS_VENDOR", "1") != "0");

    auto* cb_amd_app_cache = new QCheckBox(QObject::tr(
        "Persistent AMD App Pipeline Cache (Keep compiled VkPipelineCache file across restarts on AMD)"), engine_card);
    cb_amd_app_cache->setChecked(GetSwitchOrDefault("EDEN_NX2_AMD_APP_CACHE", "1") != "0");

    auto* cb_auto_launch = new QCheckBox(QObject::tr(
        "Auto-Run SCSKiller on Game Launch (Driver check, NVIDIA cache unlock & fast-path prep)"), engine_card);
    cb_auto_launch->setChecked(GetSwitchOrDefault("EDEN_NX2_SCS_AUTO_LAUNCH", "1") != "0");

    auto* cb_auto_rewarm = new QCheckBox(QObject::tr(
        "Auto-Rewarm After GPU Driver Update (Automatically re-warm kept SPIR-V when driver version changes)"), engine_card);
    cb_auto_rewarm->setChecked(GetSwitchOrDefault("EDEN_NX2_SCS_AUTO_REWARM", "1") != "0");

    engine_layout->addWidget(cb_auto_launch);
    engine_layout->addWidget(cb_fast_kept);
    engine_layout->addWidget(cb_cross_vendor);
    engine_layout->addWidget(cb_amd_app_cache);
    engine_layout->addWidget(cb_auto_rewarm);

    QObject::connect(mode_combo, &QComboBox::currentIndexChanged, dialog, [mode_combo] {
        const QString val = mode_combo->currentData().toString();
        if (val == QStringLiteral("auto")) {
            SetPersistentSwitch("EDEN_NX2_SCS_CAREFUL", "");
        } else {
            SetPersistentSwitch("EDEN_NX2_SCS_CAREFUL", val.toStdString());
        }
    });
    QObject::connect(threads_combo, &QComboBox::currentIndexChanged, dialog, [threads_combo] {
        const QString val = threads_combo->currentData().toString();
        if (val != QStringLiteral("auto")) {
            SetPersistentSwitch("EDEN_NX2_PRECOMPILE_THREADS", val.toStdString());
        }
    });
    QObject::connect(cb_auto_launch, &QCheckBox::toggled, dialog, [](bool checked) {
        SetPersistentSwitch("EDEN_NX2_SCS_AUTO_LAUNCH", checked ? "1" : "0");
    });
    QObject::connect(cb_fast_kept, &QCheckBox::toggled, dialog, [](bool checked) {
        SetPersistentSwitch("EDEN_NX2_PRECOMPILED_FAST", checked ? "1" : "0");
    });
    QObject::connect(cb_cross_vendor, &QCheckBox::toggled, dialog, [](bool checked) {
        SetPersistentSwitch("EDEN_NX2_SCS_CROSS_VENDOR", checked ? "1" : "0");
    });
    QObject::connect(cb_amd_app_cache, &QCheckBox::toggled, dialog, [](bool checked) {
        SetPersistentSwitch("EDEN_NX2_AMD_APP_CACHE", checked ? "1" : "0");
    });
    QObject::connect(cb_auto_rewarm, &QCheckBox::toggled, dialog, [](bool checked) {
        SetPersistentSwitch("EDEN_NX2_SCS_AUTO_REWARM", checked ? "1" : "0");
    });

    content_layout->addWidget(engine_card);

    // ========================================================================
    // Card 3: Per-Game Shader Precompilation & Cache Manager
    // ========================================================================
    auto* games_card = new QFrame(content);
    games_card->setObjectName(QStringLiteral("ScsCard"));
    auto* games_layout = new QVBoxLayout(games_card);
    games_layout->setContentsMargins(16, 14, 16, 14);
    games_layout->setSpacing(10);

    auto* games_header_row = new QHBoxLayout;
    auto* games_title = new QLabel(QStringLiteral(
        "<b style='font-size:11.5pt; color:#4ade80;'>3. Game Shader Precompilation & Cache Manager</b>"), games_card);
    auto* open_shader_root_btn = new QPushButton(QObject::tr("📂 Open Shader Cache Folder"), games_card);
    QObject::connect(open_shader_root_btn, &QPushButton::clicked, dialog, [] {
        const fs::path root = Common::FS::GetEdenPath(Common::FS::EdenPath::ShaderDir);
        std::error_code ec;
        fs::create_directories(root, ec);
        QDesktopServices::openUrl(QUrl::fromLocalFile(QString::fromStdString(Common::FS::PathToUTF8String(root))));
    });
    games_header_row->addWidget(games_title, 1);
    games_header_row->addWidget(open_shader_root_btn);
    games_layout->addLayout(games_header_row);

    auto* games_list_container = new QWidget(games_card);
    auto* games_list_layout = new QVBoxLayout(games_list_container);
    games_list_layout->setContentsMargins(0, 0, 0, 0);
    games_list_layout->setSpacing(10);
    games_layout->addWidget(games_list_container);

    // Active Compile Progress Section
    auto* compile_progress_box = new QFrame(games_card);
    compile_progress_box->setStyleSheet(QStringLiteral(
        "QFrame { background-color: #111613; border: 1px solid #22c55e; border-radius: 8px; }"));
    auto* cp_layout = new QVBoxLayout(compile_progress_box);
    cp_layout->setContentsMargins(12, 10, 12, 10);
    auto* cp_stage_lbl = new QLabel(QObject::tr("Idle"), compile_progress_box);
    cp_stage_lbl->setStyleSheet(QStringLiteral("color: #4ade80; font-weight: 700;"));
    auto* cp_bar = new QProgressBar(compile_progress_box);
    cp_bar->setRange(0, 100);
    cp_bar->setValue(0);
    compile_progress_box->setVisible(false);
    cp_layout->addWidget(cp_stage_lbl);
    cp_layout->addWidget(cp_bar);
    games_layout->addWidget(compile_progress_box);

    content_layout->addWidget(games_card);
    content_layout->addStretch(1);
    scroll->setWidget(content);
    root_layout->addWidget(scroll, 1);

    // Bottom Bar
    auto* bottom_row = new QHBoxLayout;
    auto* refresh_btn = new QPushButton(QObject::tr("🔄 Refresh Cache Status"), dialog);
    auto* close_btn = new QPushButton(QObject::tr("Close"), dialog);
    bottom_row->addWidget(refresh_btn);
    bottom_row->addStretch(1);
    bottom_row->addWidget(close_btn);
    root_layout->addLayout(bottom_row);
    QObject::connect(close_btn, &QPushButton::clicked, dialog, &QDialog::accept);

    // Shared worker thread state attached to dialog lifetime
    struct CompileWorkerState {
        std::jthread worker;
        std::atomic<bool> busy{false};
        ~CompileWorkerState() {
            if (worker.joinable()) {
                worker.request_stop();
                worker.join();
            }
        }
    };
    auto worker_state = std::make_shared<CompileWorkerState>();
    QObject::connect(dialog, &QObject::destroyed, [worker_state] {
        if (worker_state->worker.joinable()) {
            worker_state->worker.request_stop();
            worker_state->worker.join();
        }
    });

    // Function to refresh all driver & game stats
    auto refresh_all = std::make_shared<std::function<void()>>();
    *refresh_all = [=]() {
        // 1. Scan Driver & OS Cache Folders
        std::vector<CacheFolderStats> folders;
#ifdef _WIN32
        if (const char* local = std::getenv("LOCALAPPDATA")) {
            const fs::path local_path{local};
            folders.push_back(ScanFolder(QStringLiteral("NVIDIA DXCache (Vulkan/DX12)"), local_path / "NVIDIA/DXCache"));
            folders.push_back(ScanFolder(QStringLiteral("NVIDIA GLCache (Vulkan/OpenGL)"), local_path / "NVIDIA/GLCache"));
            folders.push_back(ScanFolder(QStringLiteral("AMD VkCache (Vulkan)"), local_path / "AMD/VkCache"));
            folders.push_back(ScanFolder(QStringLiteral("AMD DxcCache (DX12/Shader)"), local_path / "AMD/DxcCache"));
            folders.push_back(ScanFolder(QStringLiteral("Windows D3DSCache"), local_path / "D3DSCache"));
        }
#endif
        const fs::path dekubi_shader_dir = Common::FS::GetEdenPath(Common::FS::EdenPath::ShaderDir);
        folders.push_back(ScanFolder(QStringLiteral("Dekubi Shader & Kept SPIR-V Cache"), dekubi_shader_dir));

        QStringList folder_lines;
        u64 total_driver_bytes = 0;
        for (const auto& f : folders) {
            if (f.exists && f.total_bytes > 0) {
                total_driver_bytes += f.total_bytes;
                folder_lines << QStringLiteral("• <b>%1:</b> %2 (%3 files)")
                                    .arg(f.label.toHtmlEscaped(), FormatBytes(f.total_bytes))
                                    .arg(f.file_count);
            }
        }
        if (folder_lines.isEmpty()) {
            folder_lines << QObject::tr("• No driver shader cache files populated yet.");
        } else {
            folder_lines.prepend(QStringLiteral("<b>Total Shader Caches on Disk: %1</b>").arg(FormatBytes(total_driver_bytes)));
        }
        cache_inventory_lbl->setText(folder_lines.join(QStringLiteral("<br>")));

        // 2. NVIDIA Cache Limit Status
        const NvidiaCacheLimitInfo nv_info = QueryNvidiaCacheLimit();
        if (gpu.vendor == GpuVendorKind::Nvidia || nv_info.supported) {
            const bool too_small = !nv_info.is_unlimited && nv_info.limit_mib < 10240;
            nv_label->setText(QStringLiteral(
                "<b>NVIDIA Driver Shader Cache Limit:</b> <span style='color:%1; font-weight:700;'>%2</span><br>"
                "<span style='color:#a1a1aa; font-size:9pt;'>%3</span>")
                .arg(too_small ? QStringLiteral("#f59e0b") : QStringLiteral("#4ade80"),
                     nv_info.status_text.toHtmlEscaped(),
                     too_small ? QObject::tr("Warning: 4 GB default is too small for OoT's 132k pipelines and causes eviction stutters. Set to 10 GB+ or Unlimited.")
                               : QObject::tr("Large enough to hold all precompiled OoT & game pipelines without eviction.")));
            nv_combo->setEnabled(true);
            nv_apply_btn->setEnabled(true);
        } else {
            nv_label->setText(QObject::tr(
                "<b>Driver Shader Cache Limit:</b> Managed automatically by %1 driver (Persistent App Cache enabled).")
                .arg(vendor_badge));
            nv_combo->setEnabled(false);
            nv_apply_btn->setEnabled(false);
        }

        // 3. Windows Disk Cleanup Protection Status
        const bool cleanup_kept = IsWindowsShaderCleanupProtected();
        cleanup_label->setText(QStringLiteral(
            "<b>Windows Automatic Disk Cleanup Protection:</b> <span style='color:%1; font-weight:700;'>%2</span><br>"
            "<span style='color:#a1a1aa; font-size:9pt;'>%3</span>")
            .arg(cleanup_kept ? QStringLiteral("#4ade80") : QStringLiteral("#f59e0b"),
                 cleanup_kept ? QObject::tr("Protected (Shaders Kept)") : QObject::tr("Unprotected (Disk Cleanup Can Wipe Shaders)"),
                 QObject::tr("Prevents Windows Storage Sense / Disk Cleanup from deleting compiled D3DSCache shaders.")));
        cleanup_btn->setText(cleanup_kept ? QObject::tr("Allow Windows Cleanup") : QObject::tr("🛡️ Keep Shaders Safe"));
        cleanup_btn->setObjectName(cleanup_kept ? QString{} : QStringLiteral("ScsPrimaryBtn"));
        cleanup_btn->style()->unpolish(cleanup_btn);
        cleanup_btn->style()->polish(cleanup_btn);

        // 4. Populate Game List
        QLayoutItem* child = nullptr;
        while ((child = games_list_layout->takeAt(0)) != nullptr) {
            if (child->widget()) {
                child->widget()->deleteLater();
            }
            delete child;
        }

        std::vector<ScsGameEntry> games;
        if (hooks.list_games) {
            games = hooks.list_games();
        }
        const bool has_oot = std::ranges::any_of(games, [](const ScsGameEntry& g) {
            return g.program_id == kOcarinaTitleId;
        });
        if (!has_oot) {
            games.insert(games.begin(), ScsGameEntry{
                .title = QStringLiteral("The Legend of Zelda: Ocarina of Time"),
                .path = QString{},
                .program_id = kOcarinaTitleId,
            });
        }

        for (const auto& g : games) {
            if (g.program_id == 0) {
                continue;
            }
            const GameShaderStatus st = InspectGameShaderCache(g);

            auto* row_frame = new QFrame(games_list_container);
            row_frame->setStyleSheet(QStringLiteral(
                "QFrame { background-color: #111318; border: 1px solid #262b36; border-radius: 9px; }"));
            auto* row_layout = new QHBoxLayout(row_frame);
            row_layout->setContentsMargins(14, 10, 14, 10);

            auto* info_col = new QVBoxLayout;
            auto* name_lbl = new QLabel(QStringLiteral(
                "<span style='font-size:10.5pt; font-weight:700; color:#f4f4f6;'>%1</span> "
                "&nbsp;<span style='background-color:#1e2420; color:%2; border:1px solid %2; "
                "border-radius:4px; padding:2px 6px; font-size:8.5pt; font-weight:700;'>%3</span>")
                .arg(st.title.toHtmlEscaped(), st.status_color, st.status_badge), row_frame);
            auto* detail_lbl = new QLabel(st.detail_text, row_frame);
            detail_lbl->setStyleSheet(QStringLiteral("color: #a1a1aa; font-size: 9pt; border: none;"));
            info_col->addWidget(name_lbl);
            info_col->addWidget(detail_lbl);
            row_layout->addLayout(info_col, 1);

            const bool is_running = hooks.emulation_running && hooks.emulation_running();

            auto* warm_btn = new QPushButton(
                is_running ? QObject::tr("⚡ Pre-Warm Live") : QObject::tr("⚡ Compile / Warm Shaders"),
                row_frame);
            warm_btn->setObjectName(QStringLiteral("ScsPrimaryBtn"));
            warm_btn->setEnabled(!worker_state->busy.load() && (is_running || !st.game_path.isEmpty()));
            if (!is_running && st.game_path.isEmpty() && st.precompiled_records > 0) {
                warm_btn->setToolTip(QObject::tr("Recipe ready (%1 pipelines). Start the game or add your game folder to run full compilation.").arg(st.precompiled_records));
            }

            QObject::connect(warm_btn, &QPushButton::clicked, dialog, [=] {
                if (hooks.emulation_running && hooks.emulation_running()) {
                    if (hooks.request_live_precompile) {
                        hooks.request_live_precompile();
                    }
                    compile_progress_box->setVisible(true);
                    cp_stage_lbl->setText(QObject::tr("⚡ Live Vulkan Precompile triggered in-game (Full Speed)..."));
                    cp_bar->setRange(0, 0);
                    return;
                }
                if (st.game_path.isEmpty() || !hooks.system) {
                    return;
                }
                if (worker_state->busy.exchange(true)) {
                    return;
                }
                compile_progress_box->setVisible(true);
                cp_stage_lbl->setText(QObject::tr("Starting SCSKiller shader extraction & compilation for %1...").arg(st.title));
                cp_bar->setRange(0, 100);
                cp_bar->setValue(0);

                // Also remove precompiled_prepared stamp so next game launch runs full driver pipeline build
                std::error_code rm_ec;
                if (fs::is_directory(st.shader_dir, rm_ec)) {
                    for (fs::directory_iterator it{st.shader_dir, rm_ec}, end; !rm_ec && it != end; it.increment(rm_ec)) {
                        const auto fn = it->path().filename().string();
                        if (fn.starts_with("precompiled_prepared.") && fn.ends_with(".txt")) {
                            fs::remove(it->path(), rm_ec);
                        }
                    }
                }

                if (worker_state->worker.joinable()) {
                    worker_state->worker.request_stop();
                    worker_state->worker.join();
                }

                const fs::path gpath{Common::FS::ToU8String(st.game_path.toStdString())};
                const u64 tid = st.title_id;
                const QString gtitle = st.title;
                Core::System* sys = hooks.system;

                worker_state->worker = std::jthread([=](std::stop_token stop) {
                    const auto on_prog = [=](const VideoCommon::ShaderWarm::Progress& p) {
                        const int pct = (p.total > 0) ? static_cast<int>((p.done * 100) / p.total) : 0;
                        const QString stage_str = QString::fromStdString(p.stage);
                        QMetaObject::invokeMethod(dialog, [=] {
                            cp_stage_lbl->setText(QStringLiteral("⚡ %1: %2 (%3 / %4)")
                                                      .arg(gtitle, stage_str)
                                                      .arg(p.done)
                                                      .arg(p.total));
                            cp_bar->setRange(0, p.total > 0 ? 100 : 0);
                            cp_bar->setValue(pct);
                        }, Qt::QueuedConnection);
                    };

                    const auto res = VideoCommon::ShaderWarm::BuildWarmFiles(*sys, gpath, tid, on_prog, stop);
                    worker_state->busy.store(false);

                    QMetaObject::invokeMethod(dialog, [=] {
                        cp_bar->setRange(0, 100);
                        if (res.ok) {
                            cp_bar->setValue(100);
                            cp_stage_lbl->setText(QStringLiteral(
                                "✅ %1: Prepared %2 compute, %3 vertex, %4 fragment programs (Ready for zero-stutter Vulkan warm)!")
                                .arg(gtitle)
                                .arg(res.compute_programs)
                                .arg(res.vertex_programs)
                                .arg(res.fragment_programs));
                        } else {
                            cp_bar->setValue(0);
                            cp_stage_lbl->setText(QStringLiteral("⚠️ %1: %2")
                                                      .arg(gtitle, QString::fromStdString(res.error)));
                        }
                        (*refresh_all)();
                    }, Qt::QueuedConnection);
                });
            });

            auto* clear_btn = new QPushButton(QObject::tr("🗑️ Clear Cache"), row_frame);
            clear_btn->setObjectName(QStringLiteral("ScsDangerBtn"));
            clear_btn->setEnabled(!is_running && st.total_bytes > 0);
            QObject::connect(clear_btn, &QPushButton::clicked, dialog, [=] {
                if (hooks.emulation_running && hooks.emulation_running()) {
                    QMessageBox::information(dialog, QObject::tr("Clear Shader Cache"),
                                             QObject::tr("Stop the running game first."));
                    return;
                }
                if (QMessageBox::question(
                        dialog, QObject::tr("Clear Shader Cache"),
                        QObject::tr("Clear all cached shaders and kept SPIR-V files for %1?\nThey will be rebuilt on the next compile or launch.")
                            .arg(st.title)) == QMessageBox::Yes) {
                    VideoCommon::ShaderWarm::DeleteWarmFiles(st.title_id);
                    QtCommon::Game::RemoveAllTransferableShaderCaches(st.title_id);
                    (*refresh_all)();
                }
            });

            row_layout->addWidget(warm_btn);
            row_layout->addWidget(clear_btn);
            games_list_layout->addWidget(row_frame);
        }
    };

    QObject::connect(refresh_btn, &QPushButton::clicked, dialog, [refresh_all] {
        (*refresh_all)();
    });

    QObject::connect(nv_apply_btn, &QPushButton::clicked, dialog, [=] {
        const QString spec = nv_combo->currentData().toString();
        // Always update process-level environment & persistent switch too
        if (spec == QStringLiteral("unlimited")) {
            SetPersistentSwitch("__GL_SHADER_DISK_CACHE_SIZE", "137438953472"); // 128 GiB
        } else if (spec != QStringLiteral("default")) {
            const u64 bytes = static_cast<u64>(spec.toULongLong()) * 1024ULL * 1024ULL;
            if (bytes > 0) {
                SetPersistentSwitch("__GL_SHADER_DISK_CACHE_SIZE", std::to_string(bytes));
            }
        }
        QString msg;
        bool needs_admin = false;
        bool ok = ApplyNvidiaCacheLimitDirect(spec, msg, &needs_admin);
        if (!ok && needs_admin) {
            ok = RunElevatedSelfCommand(QStringLiteral("--scs-set-nvidia-cache"), spec, msg);
        }
        driver_feedback_lbl->setVisible(true);
        driver_feedback_lbl->setStyleSheet(QStringLiteral("color: %1; font-weight: 600;")
                                               .arg(ok ? QStringLiteral("#4ade80") : QStringLiteral("#f59e0b")));
        driver_feedback_lbl->setText(msg);
        (*refresh_all)();
    });

    QObject::connect(cleanup_btn, &QPushButton::clicked, dialog, [=] {
        const bool currently_protected = IsWindowsShaderCleanupProtected();
        const bool target_keep = !currently_protected;
        QString msg;
        bool needs_admin = false;
        bool ok = ApplyWindowsShaderCleanupDirect(target_keep, msg, &needs_admin);
        if (!ok && needs_admin) {
            ok = RunElevatedSelfCommand(QStringLiteral("--scs-shader-cleanup"),
                                        target_keep ? QStringLiteral("keep") : QStringLiteral("allow"),
                                        msg);
        }
        driver_feedback_lbl->setVisible(true);
        driver_feedback_lbl->setStyleSheet(QStringLiteral("color: %1; font-weight: 600;")
                                               .arg(ok ? QStringLiteral("#4ade80") : QStringLiteral("#f59e0b")));
        driver_feedback_lbl->setText(msg);
        (*refresh_all)();
    });

    (*refresh_all)();
    dialog->show();
}

} // namespace LichiiUi
