// SPDX-FileCopyrightText: Copyright 2026 Dekubi Ally Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <functional>
#include <optional>
#include <set>
#include <tuple>
#include <utility>
#include <bitset>
#include <span>
#include <string>
#include <vector>

#include "common/common_types.h"
#include "shader_recompiler/backend/bindings.h"
#include "shader_recompiler/runtime_info.h"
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
    StorageImage = 3,
};

/// Where a GLSLC uniform or storage binding gets its memory from.
enum class BindingSource : u32 {
    Bound = 0,       // the API slot nvn_slot
    DriverConstants, // c[0]: the storage buffer addresses and sizes the driver writes
    ShaderConstants, // c[1]: constants stored after the shader code (data_address, data_size)
    UniformRecord,   // storage buffer that is really uniform buffer nvn_slot (Switch 2 compute)
    UniformPointer,  // storage buffer whose address is in uniform buffer nvn_slot at cbuf_offset
    None,            // only read by code that reflection already replaced (texture handles)
};

struct ReflectedBinding {
    u32 vk_binding = 0;
    ReflectedBindingKind kind = ReflectedBindingKind::UniformBuffer;
    ShaderStage stage = ShaderStage::Fragment;
    u32 nvn_slot = 0;
    u32 descriptor_count = 1;
    u32 cbuf_index = 0;
    u32 cbuf_offset = 0;
    bool is_written = false;
    u32 indirect_offset = ~0U; // the address is in the buffer found so far, at this offset
    BindingSource source = BindingSource::Bound;
    u64 data_address = 0;
    u64 data_size = 0;
    Shader::TextureType texture_type = Shader::TextureType::Color2D;
    std::vector<u32> handle_program; // computes each element's handle, empty for a texture slot
};

/// Offset in c[0] of a stage's storage buffer records {u64 address, u32 size, u32 pad}.
[[nodiscard]] constexpr u32 DriverStorageOffset(ShaderStage stage) {
    switch (stage) {
    case ShaderStage::Vertex:
        return 0x110;
    case ShaderStage::TessControl:
        return 0x210;
    case ShaderStage::TessEvaluation:
        return 0x310;
    case ShaderStage::Geometry:
        return 0x410;
    case ShaderStage::Fragment:
        return 0x510;
    case ShaderStage::Task:
        return 0x670;
    case ShaderStage::Mesh:
        return 0x770;
    case ShaderStage::Compute: // packed per program, see ComputeConstantsLayout
        break;
    }
    return 0;
}

/// Switch 2 compute programs read c[0] and c[2] from one packed block: group counts, push
/// constants, uniform and storage buffer records of 16 bytes, then 8-byte texture and image
/// handles. The counts are in the program's control section.
struct ComputeConstantsLayout {
    static constexpr u32 kPushOffset = 0x10;
    u32 push_dwords = 0;
    u32 uniforms = 0;
    u32 storages = 0;
    u32 textures = 0;
    u32 images = 0;
    u32 size = 0; // 0 = not a Switch 2 compute program

    /// `control` is the control section from its start.
    [[nodiscard]] static constexpr ComputeConstantsLayout FromControl(
        std::span<const u8, 0xC0> control) {
        return {control[0xA9], control[0xB1], control[0xB2], control[0xB3], control[0xB6],
                control[0xBA] | (u32{control[0xBB]} << 8)};
    }
    [[nodiscard]] constexpr u32 UniformOffset() const {
        return (kPushOffset + push_dwords * 4 + 15) & ~15U;
    }
    [[nodiscard]] constexpr u32 StorageOffset() const {
        return UniformOffset() + uniforms * 16;
    }
    [[nodiscard]] constexpr u32 TextureOffset() const {
        return StorageOffset() + storages * 16;
    }
    [[nodiscard]] constexpr u32 ImageOffset() const {
        return TextureOffset() + textures * 8;
    }
    [[nodiscard]] constexpr bool IsConsistent() const {
        return size == ImageOffset() + images * 8;
    }
};
constexpr u32 kDriverStorageSlots = 16;
constexpr u32 kDriverBaseVertexOffset = 0x640; // followed by the base instance
constexpr u32 kDriverConstantsSize = 0x900;

/// Translates a standalone Maxwell or Switch 2 Ampere binary shader directly into validated SPIR-V
/// words + reflected descriptor bindings using shader_recompiler without any Maxwell3D dependency.
struct ShaderTranslationResult {
    bool ok = false;
    bool needs_live_bindings = false; // translate again once its uniform buffers are bound
    std::vector<u32> spirv;
    Shader::Info info{};
    std::vector<ReflectedBinding> reflected_bindings;
    std::bitset<32> per_primitive_generics; // mesh programs
    std::string error;
};

/// Whether the 8 bytes at c[index][offset] of a Switch 2 shader can be a storage buffer address.
/// c[0] has them in the driver's records only: the rest is counts, push constants and handles.
[[nodiscard]] constexpr bool IsStoragePointerSlot(ShaderStage stage,
                                                  const ComputeConstantsLayout& compute, u32 index,
                                                  u32 offset) {
    if (index == 1 || index == 2) {
        return false; // the compiler's constants and texture handles
    }
    if (index != 0) {
        return true;
    }
    const bool is_compute = stage == ShaderStage::Compute;
    if (is_compute && compute.size == 0) {
        return true; // layout unknown
    }
    const u32 begin = is_compute ? compute.UniformOffset() : DriverStorageOffset(stage);
    const u32 end = is_compute ? compute.TextureOffset() : begin + kDriverStorageSlots * 16;
    return offset >= begin && offset < end && offset % 16 == 0;
}

/// What is bound when a program is used. A uniform buffer can mix buffer addresses with numbers, and
/// a sampler does not say whether its texture holds integers: only the bindings tell.
struct LiveBindings {
    struct Slot {
        ShaderStage stage;
        bool image; // a storage image, not a sampled texture
        u32 index;
        auto operator<=>(const Slot&) const = default;
    };
    using Constant = std::tuple<ShaderStage, u32, u32>; // stage, constant buffer, offset
    std::function<NvnBufferAddress(ShaderStage, u32 slot)> uniform_address;
    std::function<std::optional<u64>(NvnBufferAddress)> read; // nothing where no memory is mapped
    std::function<bool(const Slot&)> is_integer;
    // Answers given to the translator; they outlive one translation.
    std::set<Constant>& pointers;
    std::set<Constant>& null_constants; // may become pointers later
    std::set<Slot>& integer_slots;
};

/// Sends the bytes of `now` that differ from `last` to `out`, and brings `last` up to date.
bool CopyChangedBytes(std::span<const u8> now, std::span<u8> last, std::span<u8> out);

/// SET_MESH_SHADER_A, SET_MESH_SHADER_B and SET_MESH_INIT_SHADER of a Switch 2 task or mesh
/// shader, from its control section: 0x58 threads and task payload bytes (u16 each), 0x5F output
/// topology, 0x60 most vertices and primitives (u16 each). Empty when a value is out of range.
[[nodiscard]] std::optional<std::array<u32, 3>> MeshRegistersFromControl(
    std::span<const u8, 0x64> control);

/// What a shader needs besides its own code.
struct ShaderLinkInput {
    std::array<u32, 3> mesh_registers{};
    std::array<Shader::AttributeType, 32> vertex_inputs{}; // what a vertex shader's inputs hold
    std::span<const u8> constants;                   // c[1] contents
    const ShaderTranslationResult* previous = nullptr; // stage that feeds this one
    std::span<const u64> native_code;                // lowered Switch 2 code with its address map
    ComputeConstantsLayout compute{};
    const LiveBindings* live = nullptr; // null when translated before its first use
    bool near_is_negative_w = false; // clip space depth is -w..w, Vulkan's is 0..w
};

/// Lists what the runtime binds for a translated stage, in the order the SPIR-V numbers it.
void CollectReflectedBindings(const Shader::Info& info, ShaderStage stage, u32 base_binding,
                              bool is_glslc, bool is_switch2, const ComputeConstantsLayout& compute,
                              std::vector<ReflectedBinding>& out);

[[nodiscard]] ShaderTranslationResult TranslateMaxwellBinaryToSpirv(
    ShaderStage stage, std::span<const u8> binary, const Vulkan::Device& device,
    std::array<u32, 3> compute_workgroup_size = {1, 1, 1}, u32 compute_shared_memory_size = 0,
    u32 sph_offset = 0, Shader::Backend::Bindings* shared_bindings = nullptr,
    bool force_glslc = false, const ShaderLinkInput& link = {});

[[nodiscard]] ShaderTranslationResult TranslateAmpereBinaryToSpirv(
    ShaderStage stage, std::span<const u8> binary, const Vulkan::Device& device,
    std::array<u32, 3> compute_workgroup_size = {1, 1, 1}, u32 compute_shared_memory_size = 0,
    Shader::Backend::Bindings* shared_bindings = nullptr);

[[nodiscard]] ShaderTranslationResult TranslateSwitch2GlslcAmpereToSpirv(
    ShaderStage stage, std::span<const u8> code_area, const Vulkan::Device& device,
    std::array<u32, 3> compute_workgroup_size = {1, 1, 1}, u32 compute_shared_memory_size = 0,
    Shader::Backend::Bindings* shared_bindings = nullptr, ShaderLinkInput link = {});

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
