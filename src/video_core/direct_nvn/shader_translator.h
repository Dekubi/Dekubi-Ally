// SPDX-FileCopyrightText: Copyright 2026 Dekubi Ally Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <span>
#include <string>
#include <vector>

#include "common/common_types.h"
#include "shader_recompiler/backend/bindings.h"
#include "shader_recompiler/shader_info.h"
#include "video_core/direct_nvn/nvn_types.h"

namespace Vulkan {
class Device;
}

namespace VideoCore::DirectNvn {

/// Magic for Maxwell binary shader control headers passed to DirectNvnRuntime::ProgramSetShaders.
constexpr u32 kMaxwellBinaryMagic = 0x4C57584DU; // "MXWL"

/// Magic for Switch 2 Ampere binary shader control headers (lowered via Ampere::LowerToMaxwellWith).
constexpr u32 kAmpereBinaryMagic = 0x52504D41U; // "AMPR"

enum class ReflectedBindingKind : u32 {
    UniformBuffer = 0,
    StorageBuffer = 1,
    CombinedImageSampler = 2,
};

struct ReflectedBinding {
    u32 vk_binding = 0;
    ReflectedBindingKind kind = ReflectedBindingKind::UniformBuffer;
    ShaderStage stage = ShaderStage::Fragment;
    u32 nvn_slot = 0;
    u32 descriptor_count = 1;
    u32 cbuf_index = 0;
    u32 cbuf_offset = 0;
};

/// Translates a standalone Maxwell or Switch 2 Ampere binary shader directly into validated SPIR-V
/// words + reflected descriptor bindings using shader_recompiler without any Maxwell3D dependency.
struct ShaderTranslationResult {
    bool ok = false;
    std::vector<u32> spirv;
    Shader::Info info{};
    std::vector<ReflectedBinding> reflected_bindings;
    std::string error;
};

[[nodiscard]] ShaderTranslationResult TranslateMaxwellBinaryToSpirv(
    ShaderStage stage, std::span<const u8> binary, const Vulkan::Device& device,
    std::array<u32, 3> compute_workgroup_size = {1, 1, 1}, u32 compute_shared_memory_size = 0,
    u32 sph_offset = 0, Shader::Backend::Bindings* shared_bindings = nullptr,
    bool force_glslc = false);

[[nodiscard]] ShaderTranslationResult TranslateAmpereBinaryToSpirv(
    ShaderStage stage, std::span<const u8> binary, const Vulkan::Device& device,
    std::array<u32, 3> compute_workgroup_size = {1, 1, 1}, u32 compute_shared_memory_size = 0,
    Shader::Backend::Bindings* shared_bindings = nullptr);

[[nodiscard]] ShaderTranslationResult TranslateSwitch2GlslcAmpereToSpirv(
    ShaderStage stage, std::span<const u8> code_area, const Vulkan::Device& device,
    std::array<u32, 3> compute_workgroup_size = {1, 1, 1}, u32 compute_shared_memory_size = 0,
    Shader::Backend::Bindings* shared_bindings = nullptr);

enum class NvnControlFormat : u32 {
    Unknown = 0,
    DirectSpirv,
    MaxwellBinary,
    AmpereBinary,
    RawMaxwellSph,
};

struct ParsedNvnShaderControl {
    NvnControlFormat format = NvnControlFormat::Unknown;
    ShaderStage stage = ShaderStage::Fragment;
    u32 byte_size = 0;
    u64 payload_vaddr = 0;
    std::array<u32, 4> raw_header_words{};
};

/// Inspects an NVNshaderData control block (either synthetic test headers or a raw 0x50-byte
/// Maxwell ProgramHeader) and identifies the shader format/stage cleanly.
[[nodiscard]] ParsedNvnShaderControl ParseNvnShaderControl(std::span<const u8> control_bytes,
                                                           NvnBufferAddress gpu_data_addr);

} // namespace VideoCore::DirectNvn
