// SPDX-FileCopyrightText: Copyright 2026 Dekubi Ally Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "video_core/direct_nvn/shader_translator.h"

#include <algorithm>
#include <cstring>
#include <optional>

#include "common/logging.h"
#include "shader_recompiler/backend/bindings.h"
#include "shader_recompiler/backend/spirv/emit_spirv.h"
#include "shader_recompiler/environment.h"
#include "shader_recompiler/exception.h"
#include "shader_recompiler/frontend/ampere/lower_to_maxwell.h"
#include "shader_recompiler/frontend/ampere/program_address_map.h"
#include "shader_recompiler/frontend/ampere/program_capture.h"
#include "shader_recompiler/frontend/ir/basic_block.h"
#include "shader_recompiler/frontend/ir/program.h"
#include "shader_recompiler/frontend/maxwell/control_flow.h"
#include "shader_recompiler/frontend/maxwell/location.h"
#include "shader_recompiler/frontend/maxwell/translate_program.h"
#include "shader_recompiler/host_translate_info.h"
#include "shader_recompiler/object_pool.h"
#include "shader_recompiler/profile.h"
#include "shader_recompiler/program_header.h"
#include "shader_recompiler/runtime_info.h"
#include "shader_recompiler/stage.h"
#include "video_core/renderer_vulkan/vk_shader_util.h"
#include "video_core/renderer_vulkan/vk_pipeline_cache.h"
#include "video_core/vulkan_common/vulkan_device.h"

namespace VideoCore::DirectNvn {

namespace {

std::optional<Shader::Stage> ToRecompilerStage(ShaderStage stage) {
    switch (stage) {
    case ShaderStage::Vertex:
        return Shader::Stage::VertexB;
    case ShaderStage::Fragment:
        return Shader::Stage::Fragment;
    case ShaderStage::Geometry:
        return Shader::Stage::Geometry;
    case ShaderStage::TessControl:
        return Shader::Stage::TessellationControl;
    case ShaderStage::TessEvaluation:
        return Shader::Stage::TessellationEval;
    case ShaderStage::Compute:
        return Shader::Stage::Compute;
    case ShaderStage::Task:
        return Shader::Stage::Task;
    case ShaderStage::Mesh:
        return Shader::Stage::Mesh;
    }
    return std::nullopt;
}

/// Standalone Shader::Environment operating solely on an in-memory Maxwell binary buffer.
/// Zero dependency on Tegra::Engines::Maxwell3D or Tegra::MemoryManager.
class DirectNvnShaderEnvironment final : public Shader::Environment {
public:
    DirectNvnShaderEnvironment(DirectNvn::ShaderStage nvn_stage, Shader::Stage shader_stage,
                               std::span<const u8> binary,
                               std::array<u32, 3> wg_size, u32 shared_mem_size,
                               u32 sph_offset, bool force_glslc, const ShaderLinkInput& link)
        : m_binary{binary}, m_link{link}, m_nvn_stage{nvn_stage},
          m_workgroup_size{std::max(1U, wg_size[0]), std::max(1U, wg_size[1]),
                           std::max(1U, wg_size[2])},
          m_shared_mem_size{shared_mem_size},
          m_is_glslc{sph_offset != 0 || force_glslc} {
        stage = shader_stage;
        mesh_registers = link.mesh_registers;
        start_address = (stage == Shader::Stage::Compute)
                            ? sph_offset
                            : (sph_offset + static_cast<u32>(sizeof(Shader::ProgramHeader)));
        is_proprietary_driver = false;
        if (stage != Shader::Stage::Compute &&
            binary.size() >= static_cast<std::size_t>(sph_offset) + sizeof(Shader::ProgramHeader)) {
            std::memcpy(&sph, binary.data() + sph_offset, sizeof(Shader::ProgramHeader));
        }
    }

    u64 ReadInstruction(u32 address) override {
        if (static_cast<std::size_t>(address) > m_binary.size() ||
            m_binary.size() - static_cast<std::size_t>(address) < sizeof(u64)) {
            throw Shader::RuntimeError(
                "Maxwell instruction address {:#x} out of range (size={:#x})", address,
                m_binary.size());
        }
        u64 word = 0;
        std::memcpy(&word, m_binary.data() + address, sizeof(word));
        return word;
    }

    u32 TranslateProgramAddress(u32 address) const override {
        if (!IsNativeProgram()) {
            return address;
        }
        const auto translated = Shader::Ampere::NativeProgramAddress(m_link.native_code, address);
        if (!translated) {
            throw Shader::RuntimeError("Invalid native indirect branch address {:#x}", address);
        }
        return *translated;
    }

    bool IsNativeProgram() const override { return !m_link.native_code.empty(); }

    bool HasNativeInstructions() const override { return IsNativeProgram(); }

    bool IsCbufStorageBufferPointer(u32 index, u32 offset) override {
        if (!IsStoragePointerSlot(m_nvn_stage, m_link.compute, index, offset)) {
            return false;
        }
        if (index < 3) {
            return true;
        }
        if (m_link.live == nullptr) {
            m_needs_live_bindings = true;
            return true;
        }
        const LiveBindings::Constant constant{m_nvn_stage, index, offset};
        if (m_link.live->pointers.contains(constant)) {
            return true;
        }
        const u64 address = ReadLive(index, offset);
        if (address != 0 && m_link.live->read(address)) {
            m_link.live->pointers.insert(constant);
            return true;
        }
        if (address == 0) {
            m_link.live->null_constants.insert(constant);
        }
        return false;
    }

    /// A pointer in memory was seen as one before the program was used.
    bool NeedsLiveBindings() const { return m_needs_live_bindings; }

    u32 ReadCbufValue(u32 index, u32 offset) override {
        u32 value = 0;
        if (index == 1 && offset + sizeof(value) <= m_link.constants.size()) {
            std::memcpy(&value, m_link.constants.data() + offset, sizeof(value));
        } else if (index == 2 && IsNativeProgram()) {
            value = offset; // stands for the handle: IsTexturePixelFormatInteger gets it back
        } else if (index >= 3 && m_link.live != nullptr) {
            value = static_cast<u32>(ReadLive(index, offset));
        }
        return value;
    }

    Shader::TextureType ReadTextureType(u32) override { return Shader::TextureType::Color2D; }

    Shader::TexturePixelFormat ReadTexturePixelFormat(u32) override {
        return Shader::TexturePixelFormat::A8B8G8R8_UNORM;
    }

    bool IsTexturePixelFormatInteger(u32 handle) override {
        const bool compute = stage == Shader::Stage::Compute;
        const bool image = compute && handle >= m_link.compute.ImageOffset();
        const u32 first = image     ? m_link.compute.ImageOffset()
                          : compute ? m_link.compute.TextureOffset()
                                    : 0x20U;
        if (m_link.live == nullptr || handle < first) {
            return false;
        }
        const LiveBindings::Slot slot{m_nvn_stage, image, (handle - first) / 8U};
        if (!m_link.live->is_integer(slot)) {
            return false;
        }
        m_link.live->integer_slots.insert(slot);
        return true;
    }

    u32 ReadViewportTransformState() override { return 1; }

    u32 TextureBoundBuffer() const override { return m_is_glslc ? 2U : 0U; }

    u32 LocalMemorySize() const override {
        return stage == Shader::Stage::Compute ? 0U : static_cast<u32>(sph.LocalMemorySize());
    }

    u32 SharedMemorySize() const override { return m_shared_mem_size; }

    std::array<u32, 3> WorkgroupSize() const override { return m_workgroup_size; }

    bool HasHLEMacroState() const override { return false; }

    std::optional<Shader::ReplaceConstant> GetReplaceConstBuffer(u32, u32) override {
        return std::nullopt;
    }

    void Dump(u64, u64) override {}

private:
    u64 ReadLive(u32 index, u32 offset) const {
        const NvnBufferAddress buffer = m_link.live->uniform_address(m_nvn_stage, index - 3U);
        return buffer != 0 ? m_link.live->read(buffer + offset).value_or(0) : 0;
    }

    bool m_needs_live_bindings = false;
    std::span<const u8> m_binary;
    const ShaderLinkInput& m_link;
    DirectNvn::ShaderStage m_nvn_stage;
    std::array<u32, 3> m_workgroup_size;
    u32 m_shared_mem_size;
    bool m_is_glslc = false;
};

} // namespace

void CollectReflectedBindings(const Shader::Info& info, ShaderStage stage, u32 base_binding,
                              bool is_glslc, bool is_switch2,
                              const ComputeConstantsLayout& compute,
                              std::vector<ReflectedBinding>& out) {
    out.clear();
    u32 next_binding = base_binding;
    // Matches spirv_emit_context.cpp unified binding order:
    // ConstantBuffers -> StorageBuffers -> TextureBuffers -> ImageBuffers -> Textures -> Images.
    // On Switch NVN GLSLC: c[0]=driver, c[1]=compiler, c[2]=texture handles, c[3+i]=user UBO i.
    for (const auto& cb : info.constant_buffer_descriptors) {
        for (u32 i = 0; i < cb.count; ++i) {
            const u32 hw_bank = cb.index + i;
            const u32 nvn_ubo_slot = (is_glslc && hw_bank >= 3U) ? (hw_bank - 3U) : hw_bank;
            out.push_back(ReflectedBinding{
                .vk_binding = next_binding++,
                .kind = ReflectedBindingKind::UniformBuffer,
                .stage = stage,
                .nvn_slot = nvn_ubo_slot,
                .descriptor_count = 1,
                .cbuf_index = hw_bank,
                .cbuf_offset = 0,
                .source = !is_glslc || hw_bank >= 3U ? BindingSource::Bound
                          : hw_bank == 0U            ? BindingSource::DriverConstants
                          : hw_bank == 1U            ? BindingSource::ShaderConstants
                                                     : BindingSource::None,
            });
        }
    }
    for (u32 s = 0; s < info.storage_buffers_descriptors.size(); ++s) {
        const auto& sb = info.storage_buffers_descriptors[s];
        u32 slot = s;
        auto source = BindingSource::Bound;
        if (compute.size != 0U && sb.cbuf_index == 0U) {
            const bool uniform = sb.cbuf_offset < compute.StorageOffset();
            slot = (sb.cbuf_offset -
                    (uniform ? compute.UniformOffset() : compute.StorageOffset())) / 16U;
            source = uniform ? BindingSource::UniformRecord : BindingSource::Bound;
        } else if (is_glslc && sb.cbuf_index == 0U) {
            const u32 record = (sb.cbuf_offset - DriverStorageOffset(stage)) / 16U;
            slot = record < kDriverStorageSlots ? record : s;
        } else if (is_glslc && sb.cbuf_index >= 3U) {
            slot = sb.cbuf_index - 3U;
            source = BindingSource::UniformPointer;
        }
        for (u32 i = 0; i < sb.count; ++i) {
            out.push_back(ReflectedBinding{
                .vk_binding = next_binding++,
                .kind = ReflectedBindingKind::StorageBuffer,
                .stage = stage,
                .nvn_slot = slot + i,
                .descriptor_count = 1,
                .cbuf_index = sb.cbuf_index,
                .cbuf_offset = sb.cbuf_offset,
                .is_written = sb.is_written,
                .indirect_offset = sb.indirect_offset,
                .source = source,
            });
        }
    }
    next_binding += static_cast<u32>(info.texture_buffer_descriptors.size() +
                                     info.image_buffer_descriptors.size());
    for (u32 t = 0; t < info.texture_descriptors.size(); ++t) {
        const auto& td = info.texture_descriptors[t];
        // On Switch NVN GLSLC, bound textures start at c[2][0x168] (4 bytes per packed handle);
        // Switch 2 graphics stages keep 8-byte handles from c[2][0x20].
        u32 tex_slot = t;
        if (compute.size != 0U && td.cbuf_index == 2U) {
            tex_slot = (td.cbuf_offset - compute.TextureOffset()) / 8U;
        } else if (is_switch2 && stage != ShaderStage::Compute && td.cbuf_index == 2U &&
            td.cbuf_offset >= 0x20U) {
            tex_slot = (td.cbuf_offset - 0x20U) / 8U;
        } else if (is_glslc && td.cbuf_index == 2U && td.cbuf_offset >= 0x168U) {
            tex_slot = (td.cbuf_offset - 0x168U) / 4U;
        }
        out.push_back(ReflectedBinding{
            .vk_binding = next_binding++,
            .kind = ReflectedBindingKind::CombinedImageSampler,
            .stage = stage,
            .nvn_slot = tex_slot,
            .descriptor_count = std::max(1U, td.count),
            .cbuf_index = td.cbuf_index,
            .cbuf_offset = td.cbuf_offset,
            .texture_type = td.type,
            .handle_program = td.handle_program != ~0U ? info.handle_programs[td.handle_program]
                                                       : std::vector<u32>{},
        });
    }
    for (u32 i = 0; i < info.image_descriptors.size(); ++i) {
        const auto& id = info.image_descriptors[i];
        out.push_back(ReflectedBinding{
            .vk_binding = next_binding++,
            .kind = ReflectedBindingKind::StorageImage,
            .stage = stage,
            .nvn_slot = compute.size != 0U && id.cbuf_index == 2U
                            ? (id.cbuf_offset - compute.ImageOffset()) / 8U
                            : i,
            .descriptor_count = std::max(1U, id.count),
            .cbuf_index = id.cbuf_index,
            .cbuf_offset = id.cbuf_offset,
            .texture_type = id.type,
        });
    }
}

ShaderTranslationResult TranslateMaxwellBinaryToSpirv(ShaderStage stage, std::span<const u8> binary,
                                                      const Vulkan::Device& device,
                                                      std::array<u32, 3> compute_workgroup_size,
                                                      u32 compute_shared_memory_size,
                                                      u32 sph_offset,
                                                      Shader::Backend::Bindings* shared_bindings,
                                                      bool force_glslc,
                                                      const ShaderLinkInput& link) {
    ShaderTranslationResult result{};
    const auto maybe_stage = ToRecompilerStage(stage);
    if (!maybe_stage) {
        result.error = "Unsupported Direct NVN shader stage";
        return result;
    }
    const Shader::Stage recompiler_stage = *maybe_stage;
    // Compute needs at least scheduling word (8 B) + 1 instruction (8 B) = 16 B.
    const std::size_t min_size =
        static_cast<std::size_t>(sph_offset) +
        ((recompiler_stage == Shader::Stage::Compute)
             ? (2 * sizeof(u64))
             : (sizeof(Shader::ProgramHeader) + sizeof(u64)));
    if (binary.size() < min_size) {
        result.error = "Maxwell binary shorter than minimum header + instruction size";
        return result;
    }

    try {
        DirectNvnShaderEnvironment env(stage, recompiler_stage, binary, compute_workgroup_size,
                                       compute_shared_memory_size, sph_offset, force_glslc, link);

        Shader::Profile profile = Vulkan::MakeShaderProfile(device);
        profile.support_native_ndc = false; // the pipelines leave the depth range to the shader
        Shader::HostTranslateInfo host_info = Vulkan::MakeHostTranslateInfo(device, profile);
        host_info.min_ssbo_alignment = std::max<u64>(16, host_info.min_ssbo_alignment);
        profile.min_ssbo_alignment = host_info.min_ssbo_alignment;

        Shader::ObjectPool<Shader::IR::Inst> inst_pool;
        Shader::ObjectPool<Shader::IR::Block> block_pool;
        Shader::ObjectPool<Shader::Maxwell::Flow::Block> cfg_blocks;

        const u32 cfg_offset = (recompiler_stage == Shader::Stage::Compute)
                                   ? sph_offset
                                   : (sph_offset + static_cast<u32>(sizeof(Shader::ProgramHeader)));
        Shader::Maxwell::Flow::CFG cfg(env, cfg_blocks, cfg_offset);
        Shader::IR::Program program =
            Shader::Maxwell::TranslateProgram(inst_pool, block_pool, env, cfg, host_info);

        Shader::RuntimeInfo runtime_info{};
        if (link.previous != nullptr) {
            runtime_info.previous_stage_stores = link.previous->info.stores;
            runtime_info.previous_stage_legacy_stores_mapping =
                link.previous->info.legacy_stores_mapping;
            runtime_info.per_primitive_generics = link.previous->per_primitive_generics;
        } else {
            runtime_info.previous_stage_stores.mask.set();
        }
        if (stage == ShaderStage::Vertex) {
            runtime_info.generic_input_types = link.vertex_inputs;
        }
        runtime_info.convert_depth_mode =
            link.near_is_negative_w &&
            (stage == ShaderStage::Vertex || stage == ShaderStage::Mesh);
        Shader::Maxwell::ConvertLegacyToGeneric(program, runtime_info);
        Shader::Backend::Bindings local_bindings{};
        Shader::Backend::Bindings& bindings =
            (shared_bindings != nullptr) ? *shared_bindings : local_bindings;
        const u32 base_binding = bindings.unified;
        result.spirv =
            Shader::Backend::SPIRV::EmitSPIRV(profile, runtime_info, program, bindings);
        result.info = program.info;
        result.needs_live_bindings = env.NeedsLiveBindings();
        if (recompiler_stage == Shader::Stage::Mesh) {
            for (const u32 line : program.mesh.primitive_lines) {
                const auto attribute = static_cast<Shader::IR::Attribute>(line);
                if (Shader::IR::IsGeneric(attribute)) {
                    result.per_primitive_generics.set(
                        Shader::IR::GenericAttributeIndex(attribute));
                }
            }
        }
        CollectReflectedBindings(result.info, stage, base_binding, sph_offset != 0 || force_glslc,
                                 !link.native_code.empty(), link.compute,
                                 result.reflected_bindings);

        const std::string problem = Vulkan::FindSpirvIdProblem(result.spirv);
        if (!problem.empty()) {
            result.error = "SPIR-V self-check failed: " + problem;
            result.spirv.clear();
            return result;
        }
        result.ok = !result.spirv.empty();
        if (!result.ok) {
            result.error = "EmitSPIRV returned empty SPIR-V stream";
        }
    } catch (const std::exception& ex) {
        result.ok = false;
        result.error = ex.what();
        LOG_ERROR(Render_Vulkan, "DirectNVN: Maxwell->SPIR-V translation failed: {}", ex.what());
    }
    return result;
}

bool CopyChangedBytes(std::span<const u8> now, std::span<u8> last, std::span<u8> out) {
    bool changed = false;
    constexpr std::size_t kBlock = 256;
    for (std::size_t at = 0; at < now.size(); at += kBlock) {
        const std::size_t size = (std::min)(kBlock, now.size() - at);
        if (std::memcmp(now.data() + at, last.data() + at, size) == 0) {
            continue;
        }
        for (std::size_t i = at; i < at + size; ++i) {
            const u8 byte = now[i]; // read once: a guest thread may be writing it
            if (byte != last[i]) {
                out[i] = last[i] = byte;
                changed = true;
            }
        }
    }
    return changed;
}

std::optional<std::array<u32, 3>> MeshRegistersFromControl(std::span<const u8, 0x64> control) {
    const auto half = [&](std::size_t offset) -> u32 {
        u16 value;
        std::memcpy(&value, control.data() + offset, sizeof(value));
        return value;
    };
    constexpr u32 kPayloadLine = 128;
    const u32 threads = half(0x58);
    const u32 lines = (half(0x5A) + kPayloadLine - 1) / kPayloadLine;
    const u32 vertices = half(0x60);
    const u32 primitives = half(0x62);
    // Triangles are proven against the console driver's registers, points and lines are inferred.
    // A task shader has no topology.
    constexpr std::array<u32, 4> kTopologies{0, 0, 1, 4};
    const u32 topology = control[0x5F];
    if (threads == 0 || threads > 32 || lines > 0x1FF || vertices > 256 || primitives > 256 ||
        topology >= kTopologies.size()) {
        return std::nullopt;
    }
    return std::array<u32, 3>{kTopologies[topology] | vertices << 4 | primitives << 13,
                              threads << 20, threads | lines << 12 | lines << 22};
}

ShaderTranslationResult TranslateAmpereBinaryToSpirv(ShaderStage stage, std::span<const u8> binary,
                                                     const Vulkan::Device& device,
                                                     std::array<u32, 3> compute_workgroup_size,
                                                     u32 compute_shared_memory_size,
                                                     Shader::Backend::Bindings* shared_bindings) {
    ShaderTranslationResult result{};
    const auto maybe_stage = ToRecompilerStage(stage);
    if (!maybe_stage) {
        result.error = "Unsupported Direct NVN Ampere shader stage";
        return result;
    }
    const bool is_compute = (*maybe_stage == Shader::Stage::Compute);
    const std::size_t header_bytes = is_compute ? 0 : sizeof(Shader::ProgramHeader);
    if (binary.size() < header_bytes + sizeof(Shader::Ampere::Instruction)) {
        result.error = "Ampere binary shorter than header + 1 instruction (16 B)";
        return result;
    }
    const std::size_t code_bytes = binary.size() - header_bytes;
    if ((code_bytes % sizeof(Shader::Ampere::Instruction)) != 0) {
        result.error = "Ampere instruction stream not 16-byte aligned";
        return result;
    }

    const std::size_t insn_count = code_bytes / sizeof(Shader::Ampere::Instruction);
    std::vector<Shader::Ampere::Instruction> ampere_insns(insn_count);
    std::memcpy(ampere_insns.data(), binary.data() + header_bytes, code_bytes);

    Shader::Ampere::LoweringOptions opts{};
    opts.geometry = (*maybe_stage == Shader::Stage::Geometry);
    if (*maybe_stage == Shader::Stage::TessellationControl) {
        opts.tessellation_stage = Shader::Ampere::TessellationStage::Control;
    } else if (*maybe_stage == Shader::Stage::TessellationEval) {
        opts.tessellation_stage = Shader::Ampere::TessellationStage::Evaluation;
    }

    const auto lowered = Shader::Ampere::LowerToMaxwell(ampere_insns, opts);
    if (!lowered) {
        result.error = "Ampere->Maxwell lowering failed: " + std::string(lowered.error);
        return result;
    }

    // Pack lowered 64-bit Maxwell instructions into 32-byte scheduled blocks (1 sched word + 3 insns).
    std::vector<u8> maxwell_bin;
    if (!is_compute) {
        maxwell_bin.resize(sizeof(Shader::ProgramHeader));
        std::memcpy(maxwell_bin.data(), binary.data(), sizeof(Shader::ProgramHeader));
    }
    auto append_u64 = [&](u64 word) {
        const std::size_t off = maxwell_bin.size();
        maxwell_bin.resize(off + sizeof(u64));
        std::memcpy(maxwell_bin.data() + off, &word, sizeof(u64));
    };
    if (is_compute) {
        for (std::size_t i = 0; i < lowered.instructions.size(); ++i) {
            if ((i % 3) == 0) {
                append_u64(0ULL);
            }
            append_u64(lowered.instructions[i]);
        }
    } else {
        // Graphics starts at 0x50 (which is 16 mod 32): 2 instructions fit before 0x60 sched word,
        // then 1 sched word per 3 instructions — matching address_of(i) = 0x50 + i*8 + ((i+1)/3)*8.
        for (std::size_t i = 0; i < lowered.instructions.size(); ++i) {
            if (i >= 2 && ((i - 2) % 3) == 0) {
                append_u64(0ULL);
            }
            append_u64(lowered.instructions[i]);
        }
    }

    return TranslateMaxwellBinaryToSpirv(stage, maxwell_bin, device, compute_workgroup_size,
                                         compute_shared_memory_size, 0, shared_bindings);
}

ShaderTranslationResult TranslateSwitch2GlslcAmpereToSpirv(
    ShaderStage stage, std::span<const u8> code_area, const Vulkan::Device& device,
    std::array<u32, 3> compute_workgroup_size, u32 compute_shared_memory_size,
    Shader::Backend::Bindings* shared_bindings, ShaderLinkInput link) {
    ShaderTranslationResult result{};
    const auto maybe_stage = ToRecompilerStage(stage);
    if (!maybe_stage) {
        result.error = "Unsupported Direct NVN Switch 2 Ampere shader stage";
        return result;
    }
    const bool is_compute = (*maybe_stage == Shader::Stage::Compute);
    constexpr std::size_t kNativeHeaderSize = 128;
    constexpr std::size_t kSphSize = sizeof(Shader::ProgramHeader);
    const std::size_t start = is_compute ? 0 : kNativeHeaderSize;
    if (code_area.size() <= start + sizeof(Shader::Ampere::Instruction)) {
        result.error = "Switch 2 Ampere code area shorter than header + 1 instruction";
        return result;
    }

    const std::size_t available = code_area.size() - start;
    const std::size_t max_count = available / sizeof(Shader::Ampere::Instruction);
    std::vector<Shader::Ampere::Instruction> native;
    Shader::Ampere::ProgramCaptureState capture;
    bool complete = false;
    for (u32 index = 0; index < Shader::Ampere::ProgramCaptureState::MaximumInstructions; ++index) {
        if (index >= max_count) {
            break;
        }
        Shader::Ampere::Instruction insn;
        std::memcpy(&insn, code_area.data() + start + index * sizeof(insn), sizeof(insn));
        native.push_back(insn);
        const auto status = capture.Observe(insn, index);
        if (status == Shader::Ampere::ProgramCaptureState::Result::InvalidTarget) {
            result.error = "Switch 2 Ampere branch outside capture bounds";
            return result;
        }
        if (status == Shader::Ampere::ProgramCaptureState::Result::Complete) {
            complete = true;
            break;
        }
    }
    if (!complete || native.empty()) {
        result.error = "Switch 2 Ampere capture incomplete inside code area";
        return result;
    }

    Shader::Ampere::LoweringOptions opts{};
    opts.geometry = (*maybe_stage == Shader::Stage::Geometry);
    opts.tensor = true;
    opts.native_code_address = 0x100000000ULL + start;
    if (*maybe_stage == Shader::Stage::TessellationControl) {
        opts.tessellation_stage = Shader::Ampere::TessellationStage::Control;
    } else if (*maybe_stage == Shader::Stage::TessellationEval) {
        opts.tessellation_stage = Shader::Ampere::TessellationStage::Evaluation;
    }

    const auto lowered = Shader::Ampere::LowerToMaxwell(native, opts);
    if (!lowered) {
        const auto& insn =
            native[std::min<std::size_t>(lowered.error_offset / sizeof(native[0]), native.size() - 1)];
        result.error = fmt::format(
            "Switch 2 Ampere->Maxwell lowering failed: {} at {:#x}: {:08x} {:08x} {:08x} {:08x}",
            lowered.error, lowered.error_offset, insn.words[0], insn.words[1], insn.words[2],
            insn.words[3]);
        return result;
    }

    // Every stage starts at 0x50, as LowerToMaxwellWith lays out its branches:
    // address_of(i) = 0x50 + i*8 + ((i+1)/3)*8. Compute leaves the header zero.
    std::vector<u64> code(kSphSize / sizeof(u64));
    if (!is_compute) {
        std::memcpy(code.data(), code_area.data(), kSphSize);
    }
    for (const u64 insn : lowered.instructions) {
        if ((code.size() * sizeof(u64)) % 32 == 0) {
            code.push_back(0ULL);
        }
        code.push_back(insn);
    }
    code.push_back(0ULL);
    Shader::Ampere::AppendNativeAddressMap(code, lowered.source_instruction_offsets);
    link.native_code = code;

    return TranslateMaxwellBinaryToSpirv(
        stage, {reinterpret_cast<const u8*>(code.data()), code.size() * sizeof(u64)}, device,
        compute_workgroup_size, compute_shared_memory_size,
        is_compute ? static_cast<u32>(kSphSize) : 0U, shared_bindings, /*force_glslc=*/true, link);
}

ParsedNvnShaderControl ParseNvnShaderControl(std::span<const u8> control_bytes,
                                             NvnBufferAddress gpu_data_addr) {
    ParsedNvnShaderControl out{};
    if (control_bytes.size() >= sizeof(out.raw_header_words)) {
        std::memcpy(out.raw_header_words.data(), control_bytes.data(),
                    sizeof(out.raw_header_words));
    }
    if (control_bytes.size() >= sizeof(DirectSpirvShaderHeader)) {
        DirectSpirvShaderHeader hdr{};
        std::memcpy(&hdr, control_bytes.data(), sizeof(hdr));
        if (hdr.magic == kDirectSpirvMagic || hdr.magic == kMaxwellBinaryMagic ||
            hdr.magic == kAmpereBinaryMagic) {
            out.format = (hdr.magic == kDirectSpirvMagic)
                             ? NvnControlFormat::DirectSpirv
                             : (hdr.magic == kAmpereBinaryMagic ? NvnControlFormat::AmpereBinary
                                                                : NvnControlFormat::MaxwellBinary);
            out.stage = static_cast<ShaderStage>(hdr.stage);
            out.byte_size = hdr.byte_size;
            out.payload_vaddr = hdr.spirv_vaddr != 0 ? hdr.spirv_vaddr : gpu_data_addr;
            return out;
        }
    }
    if (control_bytes.size() >= sizeof(Shader::ProgramHeader)) {
        Shader::ProgramHeader sph{};
        std::memcpy(&sph, control_bytes.data(), sizeof(sph));
        const u32 sph_type = static_cast<u32>(sph.common0.sph_type.Value());
        if (sph_type == 1U || sph_type == 2U) {
            out.format = NvnControlFormat::RawMaxwellSph;
            switch (static_cast<u32>(sph.common0.shader_type.Value())) {
            case 1U: // Vertex
                out.stage = ShaderStage::Vertex;
                break;
            case 2U: // TessellationControl
                out.stage = ShaderStage::TessControl;
                break;
            case 3U: // TessellationEvaluation
                out.stage = ShaderStage::TessEvaluation;
                break;
            case 4U: // Geometry
                out.stage = ShaderStage::Geometry;
                break;
            case 5U: // Fragment
            default:
                out.stage = ShaderStage::Fragment;
                break;
            }
            out.payload_vaddr = gpu_data_addr;
            return out;
        }
    }
    return out;
}

} // namespace VideoCore::DirectNvn
