// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <charconv>
#include <string_view>
#include "common/common_types.h"

namespace Vulkan {
// A bounded supplement to the boot set. Never trust an external shader pack or
// disable normal eviction. The budget includes space for guest resources.
inline u32 ExtraTitlePipelines(std::string_view selected, u64 title, bool integrated, u64 used,
                              u64 budget) {
    if (selected.size() != 16 || !title || budget <= used) return 0;
    u64 parsed{};
    const auto end = selected.data() + selected.size();
    const auto result = std::from_chars(selected.data(), end, parsed, 16);
    if (result.ec != std::errc{} || result.ptr != end || parsed != title) return 0;
    constexpr u64 reserve = 1024ULL * 1024 * 1024;
    constexpr u64 allowance = 1024 * 1024;
    if (budget - used <= reserve) return 0;
    const u64 room = (budget - used - reserve) / allowance;
    const u32 cap = integrated ? 64 : 256;
    return room >= cap ? cap : static_cast<u32>(room);
}
} // namespace Vulkan
