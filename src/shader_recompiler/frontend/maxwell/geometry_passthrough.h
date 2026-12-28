// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <array>
#include "shader_recompiler/varying_state.h"

namespace Shader::Maxwell {

// Donkey Kong Bananza leaves the skip registers cleared. Inverting every bit would
// declare inputs such as VertexId and FrontFace that cannot enter a geometry shader.
// Preserve explicit masks except on hosts requiring the stricter lowering.
inline VaryingState GeometryPassthroughMask(const std::array<u32, 8>& skip, bool trim_lowered) {
    const bool trim = trim_lowered || std::ranges::all_of(skip, [](u32 word) { return !word; });
    VaryingState result;
    for (size_t i = 0; i < skip.size() * 32; ++i) {
        const auto attr = static_cast<IR::Attribute>(i);
        const bool position = attr >= IR::Attribute::PositionX && attr <= IR::Attribute::PositionW;
        result.mask[i] = (!trim || position || IR::IsGeneric(attr)) &&
                         ((skip[i / 32] >> (i % 32)) & 1) == 0;
    }
    return result;
}

} // namespace Shader::Maxwell
