// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#ifdef _WIN32
#include <filesystem>
#include <windows.h>

namespace Vulkan::VendorModule {
enum class Publisher { Amd, Intel, Nvidia };

/// Embedded Authenticode signature, checked without network access.
bool Trusted(const std::filesystem::path& path, Publisher publisher);
/// Reject untrusted siblings a provider can discover in its plugin directory.
bool TrustedPlugins(const std::filesystem::path& directory, Publisher publisher);
/// Caller owns the returned reference. Loading never searches the working directory.
HMODULE Load(const std::filesystem::path& path, Publisher publisher);
} // namespace Vulkan::VendorModule
#endif
