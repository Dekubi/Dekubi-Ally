// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <mutex>
#include <system_error>

#include "common/fs/path_util.h"
#include "common/logging.h"
#include "video_core/vulkan_common/ffx_runtime.h"
#include "video_core/vulkan_common/vendor_module.h"

#ifdef _WIN32
#include <array>
#include <cstdio>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include <windows.h>
#include <bcrypt.h>
#include <softpub.h>
#include <wincrypt.h>
#include <wintrust.h>
#endif

namespace Vulkan::FfxRuntime {

std::filesystem::path Folder() {
    return Common::FS::GetEdenPath(Common::FS::EdenPath::FidelityFxDir);
}

bool HasCustomFsr4Vk() {
#ifdef _WIN32
    std::error_code ec;
    const auto custom_dll = Folder() / "amd_fidelityfx_upscaler_vk.dll";
    return std::filesystem::is_regular_file(custom_dll, ec) && !ec;
#else
    return false;
#endif
}

bool FilesPresent() {
    const std::filesystem::path folder = Folder();
    std::error_code ec;
    bool pinned_ok = true;
    for (const File& file : FILES) {
        if (std::filesystem::file_size(folder / file.name, ec) != file.size || ec) {
            pinned_ok = false;
            break;
        }
    }
    return pinned_ok || HasCustomFsr4Vk();
}

#ifdef _WIN32

bool IsSignedByAmd(const std::filesystem::path& path) {
    return VendorModule::Trusted(path, VendorModule::Publisher::Amd);
}

bool HasSha256(const std::filesystem::path& path, std::string_view sha256) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        return false;
    }
    BCRYPT_ALG_HANDLE algorithm{};
    if (!BCRYPT_SUCCESS(
            BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0))) {
        return false;
    }
    BCRYPT_HASH_HANDLE hash{};
    if (!BCRYPT_SUCCESS(BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0))) {
        BCryptCloseAlgorithmProvider(algorithm, 0);
        return false;
    }
    std::vector<char> buffer(1 << 20);
    bool ok = true;
    while (ok && stream) {
        stream.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const auto read = static_cast<ULONG>(stream.gcount());
        ok = read == 0 || BCRYPT_SUCCESS(BCryptHashData(
                              hash, reinterpret_cast<PUCHAR>(buffer.data()), read, 0));
    }
    std::array<UCHAR, 32> digest{};
    ok = ok && stream.eof() &&
         BCRYPT_SUCCESS(BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0));
    BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(algorithm, 0);
    if (!ok || sha256.size() != digest.size() * 2) {
        return false;
    }
    std::array<char, 3> hex{};
    for (size_t i = 0; i < digest.size(); ++i) {
        std::snprintf(hex.data(), hex.size(), "%02x", digest[i]);
        if (sha256.substr(i * 2, 2) != std::string_view{hex.data(), 2}) {
            return false;
        }
    }
    return true;
}

namespace {

struct Loaded : Api {
    HMODULE module{};
};

std::mutex mutex;
std::weak_ptr<const Loaded> current;

/// Once every file checks out it isn't hashed again this session; a failed check is retried, so
/// files downloaded after a game ran are used by the next one.
bool FilesVerified() {
    const std::filesystem::path folder = Folder();
    for (const File& file : FILES) {
        const std::filesystem::path path = folder / file.name;
        std::error_code ec;
        const char* problem = nullptr;
        if (!std::filesystem::is_regular_file(path, ec)) {
            problem = "missing";
        } else if (std::filesystem::file_size(path, ec) != file.size ||
                   !HasSha256(path, file.sha256)) {
            problem = "not the pinned AMD FidelityFX SDK file";
        } else if (!IsSignedByAmd(path)) {
            problem = "not signed by AMD";
        }
        if (problem) {
            LOG_INFO(Render_Vulkan, "AMD FSR 4: {} is {}; using FSR 3.1",
                     Common::FS::PathToUTF8String(path), problem);
            return false;
        }
    }
    return true;
}

} // Anonymous namespace

std::shared_ptr<const Api> Acquire() {
    std::scoped_lock lock{mutex};
    if (auto existing = current.lock()) {
        return existing;
    }
    if (!VendorModule::TrustedPlugins(Folder(), VendorModule::Publisher::Amd)) return nullptr;
    const bool pinned_ok = FilesVerified();
    const bool custom_ok = !pinned_ok && HasCustomFsr4Vk();
    if (!pinned_ok && !custom_ok) {
        return nullptr;
    }
    // Load the official AMD loader if verified, otherwise load the custom FSR4VK INT8 DLL directly.
    const std::filesystem::path dll_path =
        pinned_ok ? (Folder() / FILES[0].name) : (Folder() / "amd_fidelityfx_upscaler_vk.dll");
    const HMODULE module = VendorModule::Load(dll_path, VendorModule::Publisher::Amd);
    if (!module) {
        LOG_WARNING(Render_Vulkan, "AMD FSR 4: failed to load {} (error {})",
                    Common::FS::PathToUTF8String(dll_path), GetLastError());
        return nullptr;
    }
    auto loaded = std::make_unique<Loaded>();
    loaded->module = module;
    loaded->create_context =
        reinterpret_cast<PfnFfxCreateContext>(GetProcAddress(module, "ffxCreateContext"));
    loaded->destroy_context =
        reinterpret_cast<PfnFfxDestroyContext>(GetProcAddress(module, "ffxDestroyContext"));
    loaded->query = reinterpret_cast<PfnFfxQuery>(GetProcAddress(module, "ffxQuery"));
    loaded->dispatch = reinterpret_cast<PfnFfxDispatch>(GetProcAddress(module, "ffxDispatch"));
    if (!loaded->create_context || !loaded->destroy_context || !loaded->query ||
        !loaded->dispatch) {
        LOG_WARNING(Render_Vulkan, "AMD FSR 4: {} lacks FFX API exports",
                    Common::FS::PathToUTF8String(dll_path));
        FreeLibrary(module);
        return nullptr;
    }
    if (custom_ok) {
        LOG_INFO(Render_Vulkan, "AMD FSR 4: Custom FSR4VK INT8 runtime loaded from {}",
                 Common::FS::PathToUTF8String(dll_path));
    } else {
        LOG_INFO(Render_Vulkan, "AMD FSR 4: FidelityFX SDK {} runtime loaded", SDK_VERSION);
    }
    // The upscaler the loader brought in goes with it, so the next game loads both afresh with
    // its own device (CheezyEmu found a kept AMD DLL holding the stopped game's device). Holders
    // destroy their contexts first. The deleter takes the lock: release happens outside it.
    std::shared_ptr<const Loaded> shared{loaded.release(), [](const Loaded* l) {
                                             std::scoped_lock unload_lock{mutex};
                                             FreeLibrary(l->module);
                                             // The provider loader and FG may each hold this
                                             // module. Release only our own reference.
                                             LOG_INFO(Render_Vulkan,
                                                      "AMD FSR 4: FidelityFX runtime unloaded");
                                             delete l;
                                         }};
    current = shared;
    return shared;
}

#else

bool IsSignedByAmd(const std::filesystem::path&) {
    return false;
}

bool HasSha256(const std::filesystem::path&, std::string_view) {
    return false;
}

std::shared_ptr<const Api> Acquire() {
    return nullptr;
}

#endif

} // namespace Vulkan::FfxRuntime
