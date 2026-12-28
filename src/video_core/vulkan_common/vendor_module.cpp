// SPDX-License-Identifier: GPL-3.0-or-later
#include "video_core/vulkan_common/vendor_module.h"

#ifdef _WIN32
#include <array>
#include <cwchar>
#include <string_view>
#include <softpub.h>
#include <wincrypt.h>
#include <wintrust.h>
#include "common/fs/path_util.h"
#include "common/logging.h"

namespace Vulkan::VendorModule {
namespace {
bool Matches(std::wstring_view name, Publisher publisher) {
    switch (publisher) {
    case Publisher::Nvidia:
        return name == L"NVIDIA Corporation";
    case Publisher::Intel:
        return name == L"Intel Corporation" || name == L"Intel(R) Client Computing Group";
    case Publisher::Amd: {
        constexpr std::wstring_view base = L"Advanced Micro Devices";
        if (!name.starts_with(base)) {
            return false;
        }
        const auto suffix = name.substr(base.size());
        return suffix.empty() || suffix == L" Inc." || suffix == L", Inc." ||
               suffix == L" Inc" || suffix == L", Inc" || suffix == L" Incorporated";
    }
    }
    return false;
}

bool Check(const std::filesystem::path& path, HANDLE handle, Publisher publisher) {
    WINTRUST_FILE_INFO file{};
    file.cbStruct = sizeof(file);
    file.pcwszFilePath = path.c_str();
    file.hFile = handle;
    WINTRUST_DATA data{};
    data.cbStruct = sizeof(data);
    data.dwUIChoice = WTD_UI_NONE;
    data.fdwRevocationChecks = WTD_REVOKE_NONE;
    data.dwUnionChoice = WTD_CHOICE_FILE;
    data.pFile = &file;
    data.dwStateAction = WTD_STATEACTION_VERIFY;
    data.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL;
    GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    bool valid = WinVerifyTrust(nullptr, &action, &data) == ERROR_SUCCESS;
    if (valid) {
        auto* provider = WTHelperProvDataFromStateData(data.hWVTStateData);
        auto* signer = provider ? WTHelperGetProvSignerFromChain(provider, 0, FALSE, 0) : nullptr;
        auto* cert = signer ? WTHelperGetProvCertFromChain(signer, 0) : nullptr;
        wchar_t name[256]{};
        valid = cert && cert->pCert &&
                CertGetNameStringW(cert->pCert, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, nullptr, name,
                                   static_cast<DWORD>(std::size(name))) > 1 &&
                Matches(name, publisher);
    }
    data.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust(nullptr, &action, &data);
    return valid;
}

std::filesystem::path LocalPath(const std::filesystem::path& path) {
    std::error_code ec;
    if (path.empty() || path.native().starts_with(L"\\\\")) {
        return {};
    }
    auto absolute = std::filesystem::absolute(path, ec);
    if (ec || GetDriveTypeW(absolute.root_path().c_str()) == DRIVE_REMOTE ||
        !std::filesystem::is_regular_file(absolute, ec)) {
        return {};
    }
    return absolute;
}
} // namespace

bool Trusted(const std::filesystem::path& path, Publisher publisher) {
    const auto absolute = LocalPath(path);
    return !absolute.empty() && Check(absolute, nullptr, publisher);
}

bool TrustedPlugins(const std::filesystem::path& directory, Publisher publisher) {
    std::error_code ec;
    if (directory.empty() || directory.native().starts_with(L"\\\\") ||
        GetDriveTypeW(directory.root_path().c_str()) == DRIVE_REMOTE) return false;
    for (std::filesystem::directory_iterator it{directory, ec}, end; !ec && it != end;
         it.increment(ec)) {
        const auto& path = it->path();
        if (_wcsicmp(path.extension().c_str(), L".dll") != 0) continue;
        const auto name = path.filename().wstring();
        const auto prefix = [&](const wchar_t* p) {
            return _wcsnicmp(name.c_str(), p, std::wcslen(p)) == 0;
        };
        const bool candidate = publisher == Publisher::Amd ? prefix(L"amd_fidelityfx_") :
                               publisher == Publisher::Intel ? prefix(L"libxell") || prefix(L"libxess") :
                               prefix(L"sl.") || prefix(L"nvngx") || prefix(L"NvLowLatency");
        if (candidate && !Trusted(path, publisher)) {
            LOG_WARNING(Render_Vulkan, "Rejected unverified provider {}",
                        Common::FS::PathToUTF8String(path.filename()));
            return false;
        }
    }
    return !ec;
}

HMODULE Load(const std::filesystem::path& path, Publisher publisher) {
    const auto absolute = LocalPath(path);
    if (absolute.empty()) {
        return nullptr;
    }
    // Hold the file against replacement from verification through LoadLibraryEx.
    const HANDLE file = CreateFileW(absolute.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return nullptr;
    }
    HMODULE module{};
    if (Check(absolute, file, publisher)) {
        module = LoadLibraryExW(absolute.c_str(), nullptr,
                                LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    } else {
        LOG_WARNING(Render_Vulkan, "Rejected unverified graphics module {}",
                    Common::FS::PathToUTF8String(absolute.filename()));
    }
    CloseHandle(file);
    return module;
}
} // namespace Vulkan::VendorModule
#endif
