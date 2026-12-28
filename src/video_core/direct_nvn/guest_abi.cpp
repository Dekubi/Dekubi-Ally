// SPDX-FileCopyrightText: Copyright 2026 Dekubi Ally Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "video_core/direct_nvn/guest_abi.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <vector>

#include "common/logging.h"
#include "video_core/direct_nvn/direct_nvn_runtime.h"

namespace VideoCore::DirectNvn {

namespace {

struct ProcNameEntry {
    ProcId id;
    std::string_view name;
};

constexpr std::array<ProcNameEntry, static_cast<std::size_t>(ProcId::Count) - 1> kProcTable{{
    {ProcId::BootstrapLoader, "nvnBootstrapLoader"},
    {ProcId::DeviceGetProcAddress, "nvnDeviceGetProcAddress"},
    {ProcId::DeviceBuilderSetDefaults, "nvnDeviceBuilderSetDefaults"},
    {ProcId::DeviceBuilderSetFlags, "nvnDeviceBuilderSetFlags"},
    {ProcId::DeviceInitialize, "nvnDeviceInitialize"},
    {ProcId::DeviceFinalize, "nvnDeviceFinalize"},
    {ProcId::DeviceGetInteger, "nvnDeviceGetInteger"},
    {ProcId::DeviceGetTextureHandle, "nvnDeviceGetTextureHandle"},
    {ProcId::DeviceGetSeparateTextureHandle, "nvnDeviceGetSeparateTextureHandle"},
    {ProcId::DeviceGetSeparateSamplerHandle, "nvnDeviceGetSeparateSamplerHandle"},
    {ProcId::DeviceSetWindowOriginMode, "nvnDeviceSetWindowOriginMode"},
    {ProcId::DeviceSetDepthMode, "nvnDeviceSetDepthMode"},

    {ProcId::QueueBuilderSetDefaults, "nvnQueueBuilderSetDefaults"},
    {ProcId::QueueBuilderSetDevice, "nvnQueueBuilderSetDevice"},
    {ProcId::QueueBuilderSetFlags, "nvnQueueBuilderSetFlags"},
    {ProcId::QueueBuilderSetCommandMemorySize, "nvnQueueBuilderSetCommandMemorySize"},
    {ProcId::QueueBuilderSetControlMemorySize, "nvnQueueBuilderSetControlMemorySize"},
    {ProcId::QueueBuilderSetComputeMemorySize, "nvnQueueBuilderSetComputeMemorySize"},
    {ProcId::QueueBuilderSetCommandFlushThreshold, "nvnQueueBuilderSetCommandFlushThreshold"},
    {ProcId::QueueInitialize, "nvnQueueInitialize"},
    {ProcId::QueueFinalize, "nvnQueueFinalize"},
    {ProcId::QueueSetDebugLabel, "nvnQueueSetDebugLabel"},
    {ProcId::QueueSubmitCommands, "nvnQueueSubmitCommands"},
    {ProcId::QueueFlush, "nvnQueueFlush"},
    {ProcId::QueueFinish, "nvnQueueFinish"},
    {ProcId::QueueFenceSync, "nvnQueueFenceSync"},
    {ProcId::QueueWaitSync, "nvnQueueWaitSync"},
    {ProcId::QueuePresentTexture, "nvnQueuePresentTexture"},
    {ProcId::SyncInitialize, "nvnSyncInitialize"},
    {ProcId::SyncFinalize, "nvnSyncFinalize"},
    {ProcId::SyncWait, "nvnSyncWait"},

    {ProcId::MemoryPoolBuilderSetDefaults, "nvnMemoryPoolBuilderSetDefaults"},
    {ProcId::MemoryPoolBuilderSetDevice, "nvnMemoryPoolBuilderSetDevice"},
    {ProcId::MemoryPoolBuilderSetStorage, "nvnMemoryPoolBuilderSetStorage"},
    {ProcId::MemoryPoolBuilderSetFlags, "nvnMemoryPoolBuilderSetFlags"},
    {ProcId::MemoryPoolInitialize, "nvnMemoryPoolInitialize"},
    {ProcId::MemoryPoolFinalize, "nvnMemoryPoolFinalize"},
    {ProcId::MemoryPoolSetDebugLabel, "nvnMemoryPoolSetDebugLabel"},
    {ProcId::MemoryPoolMap, "nvnMemoryPoolMap"},
    {ProcId::MemoryPoolFlushMappedRange, "nvnMemoryPoolFlushMappedRange"},
    {ProcId::MemoryPoolInvalidateMappedRange, "nvnMemoryPoolInvalidateMappedRange"},
    {ProcId::MemoryPoolGetBufferAddress, "nvnMemoryPoolGetBufferAddress"},
    {ProcId::MemoryPoolGetSize, "nvnMemoryPoolGetSize"},
    {ProcId::MemoryPoolGetFlags, "nvnMemoryPoolGetFlags"},
    {ProcId::BufferBuilderSetDefaults, "nvnBufferBuilderSetDefaults"},
    {ProcId::BufferBuilderSetDevice, "nvnBufferBuilderSetDevice"},
    {ProcId::BufferBuilderSetStorage, "nvnBufferBuilderSetStorage"},
    {ProcId::BufferInitialize, "nvnBufferInitialize"},
    {ProcId::BufferFinalize, "nvnBufferFinalize"},
    {ProcId::BufferSetDebugLabel, "nvnBufferSetDebugLabel"},
    {ProcId::BufferGetAddress, "nvnBufferGetAddress"},
    {ProcId::BufferGetSize, "nvnBufferGetSize"},
    {ProcId::BufferMap, "nvnBufferMap"},
    {ProcId::BufferGetMemoryPool, "nvnBufferGetMemoryPool"},
    {ProcId::BufferGetMemoryOffset, "nvnBufferGetMemoryOffset"},
    {ProcId::BufferFlushMappedRange, "nvnBufferFlushMappedRange"},

    {ProcId::TextureBuilderSetDefaults, "nvnTextureBuilderSetDefaults"},
    {ProcId::TextureBuilderSetDevice, "nvnTextureBuilderSetDevice"},
    {ProcId::TextureBuilderSetTarget, "nvnTextureBuilderSetTarget"},
    {ProcId::TextureBuilderSetFormat, "nvnTextureBuilderSetFormat"},
    {ProcId::TextureBuilderSetSize2D, "nvnTextureBuilderSetSize2D"},
    {ProcId::TextureBuilderSetSize3D, "nvnTextureBuilderSetSize3D"},
    {ProcId::TextureBuilderSetLevels, "nvnTextureBuilderSetLevels"},
    {ProcId::TextureBuilderSetFlags, "nvnTextureBuilderSetFlags"},
    {ProcId::TextureBuilderSetSwizzle, "nvnTextureBuilderSetSwizzle"},
    {ProcId::TextureBuilderSetDepthStencilMode, "nvnTextureBuilderSetDepthStencilMode"},
    {ProcId::TextureBuilderSetSamples, "nvnTextureBuilderSetSamples"},
    {ProcId::TextureBuilderSetPackagedTextureLayout, "nvnTextureBuilderSetPackagedTextureLayout"},
    {ProcId::TextureBuilderSetStorage, "nvnTextureBuilderSetStorage"},
    {ProcId::TextureBuilderGetStorageSize, "nvnTextureBuilderGetStorageSize"},
    {ProcId::TextureBuilderGetStorageAlignment, "nvnTextureBuilderGetStorageAlignment"},
    {ProcId::TextureBuilderGetZCullStorageSize, "nvnTextureBuilderGetZCullStorageSize"},
    {ProcId::TextureInitialize, "nvnTextureInitialize"},
    {ProcId::TextureFinalize, "nvnTextureFinalize"},
    {ProcId::TextureSetDebugLabel, "nvnTextureSetDebugLabel"},
    {ProcId::TextureGetStorageSize, "nvnTextureGetStorageSize"},
    {ProcId::TextureGetMemoryPool, "nvnTextureGetMemoryPool"},
    {ProcId::TextureGetMemoryOffset, "nvnTextureGetMemoryOffset"},
    {ProcId::TextureGetTarget, "nvnTextureGetTarget"},
    {ProcId::TextureGetFlags, "nvnTextureGetFlags"},
    {ProcId::TextureGetFormat, "nvnTextureGetFormat"},
    {ProcId::TextureGetLevels, "nvnTextureGetLevels"},
    {ProcId::TextureGetSamples, "nvnTextureGetSamples"},
    {ProcId::TextureGetZCullStorageSize, "nvnTextureGetZCullStorageSize"},
    {ProcId::TextureWriteTexels, "nvnTextureWriteTexels"},
    {ProcId::TextureViewSetDefaults, "nvnTextureViewSetDefaults"},
    {ProcId::TextureViewSetLevels, "nvnTextureViewSetLevels"},
    {ProcId::TextureViewSetLayers, "nvnTextureViewSetLayers"},
    {ProcId::TextureViewSetTarget, "nvnTextureViewSetTarget"},
    {ProcId::SamplerBuilderSetDefaults, "nvnSamplerBuilderSetDefaults"},
    {ProcId::SamplerBuilderSetDevice, "nvnSamplerBuilderSetDevice"},
    {ProcId::SamplerBuilderSetMinMagFilter, "nvnSamplerBuilderSetMinMagFilter"},
    {ProcId::SamplerBuilderSetWrapMode, "nvnSamplerBuilderSetWrapMode"},
    {ProcId::SamplerBuilderSetMaxAnisotropy, "nvnSamplerBuilderSetMaxAnisotropy"},
    {ProcId::SamplerBuilderSetLodBias, "nvnSamplerBuilderSetLodBias"},
    {ProcId::SamplerBuilderSetCompare, "nvnSamplerBuilderSetCompare"},
    {ProcId::SamplerInitialize, "nvnSamplerInitialize"},
    {ProcId::SamplerFinalize, "nvnSamplerFinalize"},
    {ProcId::TexturePoolInitialize, "nvnTexturePoolInitialize"},
    {ProcId::TexturePoolFinalize, "nvnTexturePoolFinalize"},
    {ProcId::TexturePoolSetDebugLabel, "nvnTexturePoolSetDebugLabel"},
    {ProcId::TexturePoolRegisterTexture, "nvnTexturePoolRegisterTexture"},
    {ProcId::SamplerPoolInitialize, "nvnSamplerPoolInitialize"},
    {ProcId::SamplerPoolFinalize, "nvnSamplerPoolFinalize"},
    {ProcId::SamplerPoolSetDebugLabel, "nvnSamplerPoolSetDebugLabel"},
    {ProcId::SamplerPoolRegisterSampler, "nvnSamplerPoolRegisterSampler"},
    {ProcId::WindowBuilderSetDefaults, "nvnWindowBuilderSetDefaults"},
    {ProcId::WindowBuilderSetDevice, "nvnWindowBuilderSetDevice"},
    {ProcId::WindowBuilderSetNativeWindow, "nvnWindowBuilderSetNativeWindow"},
    {ProcId::WindowBuilderSetTextures, "nvnWindowBuilderSetTextures"},
    {ProcId::WindowBuilderSetPresentInterval, "nvnWindowBuilderSetPresentInterval"},
    {ProcId::WindowBuilderSetNumActiveTextures, "nvnWindowBuilderSetNumActiveTextures"},
    {ProcId::WindowInitialize, "nvnWindowInitialize"},
    {ProcId::WindowFinalize, "nvnWindowFinalize"},
    {ProcId::WindowSetDebugLabel, "nvnWindowSetDebugLabel"},
    {ProcId::WindowSetCrop, "nvnWindowSetCrop"},
    {ProcId::WindowGetPresentInterval, "nvnWindowGetPresentInterval"},
    {ProcId::WindowAcquireTexture, "nvnWindowAcquireTexture"},

    {ProcId::ProgramInitialize, "nvnProgramInitialize"},
    {ProcId::ProgramFinalize, "nvnProgramFinalize"},
    {ProcId::ProgramSetDebugLabel, "nvnProgramSetDebugLabel"},
    {ProcId::ProgramSetShaders, "nvnProgramSetShaders"},
    {ProcId::BlendStateSetDefaults, "nvnBlendStateSetDefaults"},
    {ProcId::BlendStateSetBlendTarget, "nvnBlendStateSetBlendTarget"},
    {ProcId::BlendStateSetBlendFunc, "nvnBlendStateSetBlendFunc"},
    {ProcId::BlendStateSetBlendEquation, "nvnBlendStateSetBlendEquation"},
    {ProcId::ColorStateSetDefaults, "nvnColorStateSetDefaults"},
    {ProcId::ColorStateSetBlendEnable, "nvnColorStateSetBlendEnable"},
    {ProcId::ColorStateSetLogicOp, "nvnColorStateSetLogicOp"},
    {ProcId::ChannelMaskStateSetDefaults, "nvnChannelMaskStateSetDefaults"},
    {ProcId::ChannelMaskStateSetChannelMask, "nvnChannelMaskStateSetChannelMask"},
    {ProcId::MultisampleStateSetDefaults, "nvnMultisampleStateSetDefaults"},
    {ProcId::MultisampleStateSetMultisampleEnable, "nvnMultisampleStateSetMultisampleEnable"},
    {ProcId::MultisampleStateSetSamples, "nvnMultisampleStateSetSamples"},
    {ProcId::MultisampleStateSetAlphaToCoverageEnable, "nvnMultisampleStateSetAlphaToCoverageEnable"},
    {ProcId::DepthStencilStateSetDefaults, "nvnDepthStencilStateSetDefaults"},
    {ProcId::DepthStencilStateSetDepthTestEnable, "nvnDepthStencilStateSetDepthTestEnable"},
    {ProcId::DepthStencilStateSetDepthWriteEnable, "nvnDepthStencilStateSetDepthWriteEnable"},
    {ProcId::DepthStencilStateSetDepthFunc, "nvnDepthStencilStateSetDepthFunc"},
    {ProcId::DepthStencilStateSetStencilTestEnable, "nvnDepthStencilStateSetStencilTestEnable"},
    {ProcId::DepthStencilStateSetStencilFunc, "nvnDepthStencilStateSetStencilFunc"},
    {ProcId::DepthStencilStateSetStencilOp, "nvnDepthStencilStateSetStencilOp"},
    {ProcId::PolygonStateSetDefaults, "nvnPolygonStateSetDefaults"},
    {ProcId::PolygonStateSetCullFace, "nvnPolygonStateSetCullFace"},
    {ProcId::PolygonStateSetFrontFace, "nvnPolygonStateSetFrontFace"},
    {ProcId::PolygonStateSetPolygonMode, "nvnPolygonStateSetPolygonMode"},
    {ProcId::PolygonStateSetPolygonOffsetEnables, "nvnPolygonStateSetPolygonOffsetEnables"},
    {ProcId::VertexAttribStateSetDefaults, "nvnVertexAttribStateSetDefaults"},
    {ProcId::VertexAttribStateSetFormat, "nvnVertexAttribStateSetFormat"},
    {ProcId::VertexAttribStateSetStreamIndex, "nvnVertexAttribStateSetStreamIndex"},
    {ProcId::VertexStreamStateSetDefaults, "nvnVertexStreamStateSetDefaults"},
    {ProcId::VertexStreamStateSetStride, "nvnVertexStreamStateSetStride"},

    {ProcId::CommandBufferInitialize, "nvnCommandBufferInitialize"},
    {ProcId::CommandBufferFinalize, "nvnCommandBufferFinalize"},
    {ProcId::CommandBufferAddCommandMemory, "nvnCommandBufferAddCommandMemory"},
    {ProcId::CommandBufferAddControlMemory, "nvnCommandBufferAddControlMemory"},
    {ProcId::CommandBufferSetMemoryCallback, "nvnCommandBufferSetMemoryCallback"},
    {ProcId::CommandBufferSetMemoryCallbackData, "nvnCommandBufferSetMemoryCallbackData"},
    {ProcId::CommandBufferBeginRecording, "nvnCommandBufferBeginRecording"},
    {ProcId::CommandBufferEndRecording, "nvnCommandBufferEndRecording"},
    {ProcId::CommandBufferIsRecording, "nvnCommandBufferIsRecording"},
    {ProcId::CommandBufferSetRenderTargets, "nvnCommandBufferSetRenderTargets"},
    {ProcId::CommandBufferSetViewport, "nvnCommandBufferSetViewport"},
    {ProcId::CommandBufferSetScissor, "nvnCommandBufferSetScissor"},
    {ProcId::CommandBufferClearColor, "nvnCommandBufferClearColor"},
    {ProcId::CommandBufferClearDepthStencil, "nvnCommandBufferClearDepthStencil"},
    {ProcId::CommandBufferBindProgram, "nvnCommandBufferBindProgram"},
    {ProcId::CommandBufferBindVertexAttribState, "nvnCommandBufferBindVertexAttribState"},
    {ProcId::CommandBufferBindVertexStreamState, "nvnCommandBufferBindVertexStreamState"},
    {ProcId::CommandBufferBindVertexBuffer, "nvnCommandBufferBindVertexBuffer"},
    {ProcId::CommandBufferBindVertexBuffers, "nvnCommandBufferBindVertexBuffers"},
    {ProcId::CommandBufferBindUniformBuffer, "nvnCommandBufferBindUniformBuffer"},
    {ProcId::CommandBufferBindUniformBuffers, "nvnCommandBufferBindUniformBuffers"},
    {ProcId::CommandBufferUpdateUniformBuffer, "nvnCommandBufferUpdateUniformBuffer"},
    {ProcId::CommandBufferBindStorageBuffer, "nvnCommandBufferBindStorageBuffer"},
    {ProcId::CommandBufferBindTexture, "nvnCommandBufferBindTexture"},
    {ProcId::CommandBufferBindSeparateTexture, "nvnCommandBufferBindSeparateTexture"},
    {ProcId::CommandBufferBindSeparateSampler, "nvnCommandBufferBindSeparateSampler"},
    {ProcId::CommandBufferSetTexturePool, "nvnCommandBufferSetTexturePool"},
    {ProcId::CommandBufferSetSamplerPool, "nvnCommandBufferSetSamplerPool"},
    {ProcId::CommandBufferBindBlendState, "nvnCommandBufferBindBlendState"},
    {ProcId::CommandBufferBindColorState, "nvnCommandBufferBindColorState"},
    {ProcId::CommandBufferBindChannelMaskState, "nvnCommandBufferBindChannelMaskState"},
    {ProcId::CommandBufferBindMultisampleState, "nvnCommandBufferBindMultisampleState"},
    {ProcId::CommandBufferBindDepthStencilState, "nvnCommandBufferBindDepthStencilState"},
    {ProcId::CommandBufferBindPolygonState, "nvnCommandBufferBindPolygonState"},
    {ProcId::CommandBufferSetPointSize, "nvnCommandBufferSetPointSize"},
    {ProcId::CommandBufferSetStencilRef, "nvnCommandBufferSetStencilRef"},
    {ProcId::CommandBufferSetStencilMask, "nvnCommandBufferSetStencilMask"},
    {ProcId::CommandBufferSetStencilValueMask, "nvnCommandBufferSetStencilValueMask"},
    {ProcId::CommandBufferSetPolygonOffsetClamp, "nvnCommandBufferSetPolygonOffsetClamp"},
    {ProcId::CommandBufferSetDepthClamp, "nvnCommandBufferSetDepthClamp"},
    {ProcId::CommandBufferSetConservativeRasterEnable, "nvnCommandBufferSetConservativeRasterEnable"},
    {ProcId::CommandBufferRestoreZCullData, "nvnCommandBufferRestoreZCullData"},
    {ProcId::CommandBufferDrawArrays, "nvnCommandBufferDrawArrays"},
    {ProcId::CommandBufferDrawElements, "nvnCommandBufferDrawElements"},
    {ProcId::CommandBufferDrawElementsBaseVertex, "nvnCommandBufferDrawElementsBaseVertex"},
    {ProcId::CommandBufferCopyBufferToTexture, "nvnCommandBufferCopyBufferToTexture"},
    {ProcId::CommandBufferCopyBufferToBuffer, "nvnCommandBufferCopyBufferToBuffer"},
    {ProcId::CommandBufferCopyTextureToTexture, "nvnCommandBufferCopyTextureToTexture"},
    {ProcId::CommandBufferBarrier, "nvnCommandBufferBarrier"},
    {ProcId::CommandBufferDispatchCompute, "nvnCommandBufferDispatchCompute"},

    {ProcId::DeviceRegisterFastClearColor, "nvnDeviceRegisterFastClearColor"},
    {ProcId::QueueBuilderGetQueueMemorySize, "nvnQueueBuilderGetQueueMemorySize"},
    {ProcId::QueueBuilderSetQueueMemory, "nvnQueueBuilderSetQueueMemory"},
    {ProcId::QueueBuilderSetPrimaryQueue, "nvnQueueBuilderSetPrimaryQueue"},
    {ProcId::MemoryPoolMapVirtual, "nvnMemoryPoolMapVirtual"},
    {ProcId::TextureBuilderSetWidth, "nvnTextureBuilderSetWidth"},
    {ProcId::TextureBuilderSetHeight, "nvnTextureBuilderSetHeight"},
    {ProcId::TextureBuilderSetDepth, "nvnTextureBuilderSetDepth"},
    {ProcId::TextureBuilderSetStride, "nvnTextureBuilderSetStride"},
    {ProcId::TextureBuilderGetStorageClass, "nvnTextureBuilderGetStorageClass"},
    {ProcId::TextureFlushTexels, "nvnTextureFlushTexels"},
    {ProcId::SamplerBuilderSetBorderColor, "nvnSamplerBuilderSetBorderColor"},
    {ProcId::SamplerGetMinMagFilter, "nvnSamplerGetMinMagFilter"},
    {ProcId::SamplerGetWrapMode, "nvnSamplerGetWrapMode"},
    {ProcId::SamplerGetLodClamp, "nvnSamplerGetLodClamp"},
    {ProcId::SamplerGetLodBias, "nvnSamplerGetLodBias"},
    {ProcId::SamplerGetCompare, "nvnSamplerGetCompare"},
    {ProcId::SamplerGetBorderColor, "nvnSamplerGetBorderColor"},
    {ProcId::SamplerGetMaxAnisotropy, "nvnSamplerGetMaxAnisotropy"},
    {ProcId::SamplerGetReductionFilter, "nvnSamplerGetReductionFilter"},
    {ProcId::ProgramBuilderSetDefaults, "nvnProgramBuilderSetDefaults"},
    {ProcId::ProgramBuilderSetDevice, "nvnProgramBuilderSetDevice"},
    {ProcId::ProgramBuilderSetShaders, "nvnProgramBuilderSetShaders"},
    {ProcId::ProgramInitializeFromBuilder, "nvnProgramInitializeFromBuilder"},
    {ProcId::EventBuilderSetDefaults, "nvnEventBuilderSetDefaults"},
    {ProcId::EventBuilderSetStorage, "nvnEventBuilderSetStorage"},
    {ProcId::EventInitialize, "nvnEventInitialize"},
    {ProcId::CommandBufferGetCommandMemoryUsed, "nvnCommandBufferGetCommandMemoryUsed"},
    {ProcId::CommandBufferGetControlMemoryUsed, "nvnCommandBufferGetControlMemoryUsed"},
    {ProcId::CommandBufferBindTextures, "nvnCommandBufferBindTextures"},
    {ProcId::CommandBufferBindSeparateTextures, "nvnCommandBufferBindSeparateTextures"},
    {ProcId::CommandBufferBindSeparateSamplers, "nvnCommandBufferBindSeparateSamplers"},
    {ProcId::CommandBufferSetViewports, "nvnCommandBufferSetViewports"},
    {ProcId::CommandBufferSetScissors, "nvnCommandBufferSetScissors"},
}};

/// AAPCS64 narrow integer/boolean helpers: upper bits of xN are caller-unspecified.
constexpr u32 NarrowU32(u64 reg) noexcept {
    return static_cast<u32>(reg & 0xFFFFFFFFULL);
}

constexpr s32 NarrowS32(u64 reg) noexcept {
    return static_cast<s32>(NarrowU32(reg));
}

constexpr bool NarrowBool(u64 reg) noexcept {
    return (reg & 0xFFULL) != 0;
}

} // namespace

std::string GuestMemoryView::ReadCString(u64 vaddr, std::size_t max_len) const {
    std::string out;
    out.reserve(64);
    for (std::size_t i = 0; i < max_len; ++i) {
        u8 ch = 0;
        if (!ReadBytes(vaddr + i, &ch, 1) || ch == 0) {
            break;
        }
        out.push_back(static_cast<char>(ch));
    }
    return out;
}

TrampolineTable::TrampolineTable(u64 stub_base_vaddr) : m_stub_base{stub_base_vaddr} {}

u64 TrampolineTable::RegisterDiagTrap(std::string_view name) {
    if (!m_diag_traps_enabled) {
        return 0;
    }
    const std::string key{name};
    if (const auto it = m_diag_indices.find(key); it != m_diag_indices.end()) {
        return DiagTrapBase() + static_cast<u64>(it->second) * kSlotStride;
    }
    if (m_diag_names.size() >= kMaxDiagTraps) {
        return 0;
    }
    const u32 idx = static_cast<u32>(m_diag_names.size());
    m_diag_names.push_back(key);
    m_diag_indices.emplace(key, idx);
    return DiagTrapBase() + static_cast<u64>(idx) * kSlotStride;
}

std::string_view TrampolineTable::DiagTrapName(u64 pc) const noexcept {
    if (!ContainsDiagTrap(pc)) {
        return {};
    }
    const u64 offset = pc - DiagTrapBase();
    if ((offset % kSlotStride) != 0) {
        return {};
    }
    const std::size_t idx = static_cast<std::size_t>(offset / kSlotStride);
    if (idx >= m_diag_names.size()) {
        return {};
    }
    return m_diag_names[idx];
}

u64 TrampolineTable::StubAddressFor(ProcId id) const noexcept {
    if (id == ProcId::Unknown || id >= ProcId::Count) {
        return 0;
    }
    return m_stub_base + static_cast<u64>(id) * kSlotStride;
}

ProcId TrampolineTable::ProcIdFromPC(u64 pc) const noexcept {
    if (!Contains(pc)) {
        return ProcId::Unknown;
    }
    const u64 offset = pc - m_stub_base;
    if ((offset % kSlotStride) != 0) {
        return ProcId::Unknown;
    }
    const u64 slot = offset / kSlotStride;
    if (slot == 0 || slot >= static_cast<u64>(ProcId::Count)) {
        return ProcId::Unknown;
    }
    return static_cast<ProcId>(slot);
}

bool TrampolineTable::WriteStubsToGuestMemory(GuestMemoryView& memory) const {
    const std::array<u32, 2> slot_words{kBrkInstruction, kRetInstruction};
    for (u32 i = 0; i < static_cast<u32>(ProcId::Count); ++i) {
        const u64 addr = m_stub_base + static_cast<u64>(i) * kSlotStride;
        if (!memory.WriteBytes(addr, slot_words.data(), sizeof(slot_words))) {
            return false;
        }
    }
    return true;
}

ProcId TrampolineTable::ResolveProcName(std::string_view name) noexcept {
    for (const auto& entry : kProcTable) {
        if (entry.name == name) {
            return entry.id;
        }
    }
    return ProcId::Unknown;
}

std::string_view TrampolineTable::ProcName(ProcId id) noexcept {
    for (const auto& entry : kProcTable) {
        if (entry.id == id) {
            return entry.name;
        }
    }
    return "<unknown>";
}

GuestAbiDispatcher::GuestAbiDispatcher(TrampolineTable& table) : m_table{table} {}

bool GuestAbiDispatcher::DispatchAtPC(u64 pc, GuestRegisters& regs, GuestMemoryView& memory,
                                      DirectNvnRuntime& runtime) {
    if (m_table.ContainsDiagTrap(pc)) {
        const std::string_view name = m_table.DiagTrapName(pc);
        const u64 lr = regs.GetX(30);
        runtime.RecordUnsupportedCall(name.empty() ? "<unknown>" : name);
        LOG_ERROR(Render_Vulkan,
                  "DirectNVN [DIAG]: GUEST CALLED UNIMPLEMENTED PROC '{}' "
                  "(x0={:#x}, x1={:#x}, x2={:#x}, x3={:#x}, lr={:#x})",
                  name.empty() ? "<unknown>" : name, regs.GetX(0), regs.GetX(1), regs.GetX(2),
                  regs.GetX(3), lr);
        regs.SetX(0, 0);
        regs.SetPC(lr);
        return true;
    }
    const ProcId id = m_table.ProcIdFromPC(pc);
    if (id == ProcId::Unknown) {
        return false;
    }
    return DispatchProc(id, regs, memory, runtime);
}

bool GuestAbiDispatcher::DispatchProc(ProcId id, GuestRegisters& regs, GuestMemoryView& memory,
                                      DirectNvnRuntime& runtime) {
    const u64 x0 = regs.GetX(0);
    const u64 x1 = regs.GetX(1);
    const u64 x2 = regs.GetX(2);
    const u64 x3 = regs.GetX(3);
    const u64 x4 = regs.GetX(4);
    const u64 x5 = regs.GetX(5);
    const u64 lr = regs.GetX(30);

    if (m_call_trace && id != ProcId::DeviceGetProcAddress) {
        LOG_INFO(Render_Vulkan, "DirectNVN [TRACE]: {} (x0={:#x}, x1={:#x}, x2={:#x}, x3={:#x})",
                 TrampolineTable::ProcName(id), x0, x1, x2, x3);
    }

    switch (id) {
    // --- Bootstrap & Device ---
    case ProcId::BootstrapLoader: {
        runtime.MutableStats().bootstrap_lookups++;
        const std::string name = memory.ReadCString(x0);
        const ProcId resolved = TrampolineTable::ResolveProcName(name);
        if (resolved == ProcId::Unknown) {
            runtime.RecordUnsupportedProc(name);
            regs.SetX(0, m_table.DiagTrapsEnabled() ? m_table.RegisterDiagTrap(name) : 0);
        } else {
            regs.SetX(0, m_table.StubAddressFor(resolved));
        }
        break;
    }
    case ProcId::DeviceGetProcAddress: {
        runtime.MutableStats().proc_lookups++;
        const std::string name = memory.ReadCString(x1);
        const ProcId resolved = TrampolineTable::ResolveProcName(name);
        if (resolved == ProcId::Unknown) {
            runtime.RecordUnsupportedProc(name);
            regs.SetX(0, m_table.DiagTrapsEnabled() ? m_table.RegisterDiagTrap(name) : 0);
        } else {
            regs.SetX(0, m_table.StubAddressFor(resolved));
        }
        break;
    }
    case ProcId::DeviceBuilderSetDefaults: {
        DeviceBuilderPod b{};
        memory.Write(x0, b);
        break;
    }
    case ProcId::DeviceBuilderSetFlags: {
        DeviceBuilderPod b{};
        if (memory.Read(x0, b)) {
            b.flags = NarrowU32(x1);
            memory.Write(x0, b);
        }
        break;
    }
    case ProcId::DeviceInitialize: {
        DeviceBuilderPod b{};
        const bool ok = memory.Read(x1, b) && runtime.DeviceInitialize(x0, b, memory);
        regs.SetX(0, ok ? NVN_TRUE : NVN_FALSE);
        break;
    }
    case ProcId::DeviceFinalize: {
        runtime.DeviceFinalize(x0, memory);
        break;
    }
    case ProcId::DeviceGetInteger: {
        s32 value = 0;
        if (runtime.DeviceGetInteger(x0, NarrowU32(x1), value, memory)) {
            memory.Write(x2, value);
        }
        break;
    }
    case ProcId::DeviceGetTextureHandle: {
        // (device, textureID, samplerID) -> packed NVNtextureHandle
        const u64 handle =
            runtime.DeviceGetTextureHandle(x0, NarrowS32(x1), NarrowS32(x2), memory);
        regs.SetX(0, handle);
        break;
    }
    case ProcId::DeviceGetSeparateTextureHandle: {
        const s32 tex_id = NarrowS32(x1);
        regs.SetX(0, tex_id >= 0 ? (static_cast<u64>(tex_id) & 0xFFFFFULL) : 0);
        break;
    }
    case ProcId::DeviceGetSeparateSamplerHandle: {
        const s32 smp_id = NarrowS32(x1);
        regs.SetX(0, smp_id >= 0 ? ((static_cast<u64>(smp_id) & 0xFFFULL) << 20) : 0);
        break;
    }
    case ProcId::DeviceSetWindowOriginMode: {
        runtime.DeviceSetWindowOriginMode(x0, NarrowU32(x1), memory);
        break;
    }
    case ProcId::DeviceSetDepthMode: {
        runtime.DeviceSetDepthMode(x0, NarrowU32(x1), memory);
        break;
    }

    // --- Queue & Sync ---
    case ProcId::QueueBuilderSetDefaults: {
        QueueBuilderPod b{};
        memory.Write(x0, b);
        break;
    }
    case ProcId::QueueBuilderSetDevice: {
        QueueBuilderPod b{};
        if (memory.Read(x0, b)) {
            b.device_vaddr = x1;
            memory.Write(x0, b);
        }
        break;
    }
    case ProcId::QueueBuilderSetFlags: {
        QueueBuilderPod b{};
        if (memory.Read(x0, b)) {
            b.flags = NarrowU32(x1);
            memory.Write(x0, b);
        }
        break;
    }
    case ProcId::QueueBuilderSetCommandMemorySize: {
        QueueBuilderPod b{};
        if (memory.Read(x0, b)) {
            b.command_memory_size = NarrowU32(x1);
            memory.Write(x0, b);
        }
        break;
    }
    case ProcId::QueueBuilderSetControlMemorySize: {
        QueueBuilderPod b{};
        if (memory.Read(x0, b)) {
            b.control_memory_size = NarrowU32(x1);
            memory.Write(x0, b);
        }
        break;
    }
    case ProcId::QueueBuilderSetComputeMemorySize: {
        QueueBuilderPod b{};
        if (memory.Read(x0, b)) {
            b.compute_memory_size = NarrowU32(x1);
            memory.Write(x0, b);
        }
        break;
    }
    case ProcId::QueueBuilderSetCommandFlushThreshold: {
        QueueBuilderPod b{};
        if (memory.Read(x0, b)) {
            b.command_flush_threshold = NarrowU32(x1);
            memory.Write(x0, b);
        }
        break;
    }
    case ProcId::QueueSetDebugLabel:
    case ProcId::MemoryPoolSetDebugLabel:
    case ProcId::BufferSetDebugLabel:
    case ProcId::TextureSetDebugLabel:
    case ProcId::TexturePoolSetDebugLabel:
    case ProcId::SamplerPoolSetDebugLabel:
    case ProcId::WindowSetDebugLabel:
    case ProcId::ProgramSetDebugLabel: {
        // Optional debug label annotation (no functional side effect).
        break;
    }
    case ProcId::QueueInitialize: {
        QueueBuilderPod b{};
        const bool ok = memory.Read(x1, b) && runtime.QueueInitialize(x0, b, memory);
        regs.SetX(0, ok ? NVN_TRUE : NVN_FALSE);
        break;
    }
    case ProcId::QueueFinalize: {
        runtime.QueueFinalize(x0, memory);
        break;
    }
    case ProcId::QueueSubmitCommands: {
        const s32 count = NarrowS32(x1);
        std::vector<NvnCommandHandle> handles;
        if (count > 0 && count <= 4096) {
            handles.resize(static_cast<std::size_t>(count));
            memory.ReadBytes(x2, handles.data(), handles.size() * sizeof(NvnCommandHandle));
        }
        runtime.QueueSubmitCommands(x0, count, handles, memory);
        break;
    }
    case ProcId::QueueFlush: {
        runtime.QueueFlush(x0, memory);
        break;
    }
    case ProcId::QueueFinish: {
        runtime.QueueFinish(x0, memory);
        break;
    }
    case ProcId::QueueFenceSync: {
        runtime.QueueFenceSync(x0, x1, static_cast<SyncCondition>(NarrowU32(x2)), NarrowU32(x3),
                               memory);
        break;
    }
    case ProcId::QueueWaitSync: {
        const bool ok = runtime.QueueWaitSync(x0, x1, memory);
        regs.SetX(0, ok ? NVN_TRUE : NVN_FALSE);
        break;
    }
    case ProcId::QueuePresentTexture: {
        runtime.QueuePresentTexture(x0, x1, NarrowS32(x2), memory);
        break;
    }
    case ProcId::SyncInitialize: {
        const bool ok = runtime.SyncInitialize(x0, x1, memory);
        regs.SetX(0, ok ? NVN_TRUE : NVN_FALSE);
        break;
    }
    case ProcId::SyncFinalize: {
        runtime.SyncFinalize(x0, memory);
        break;
    }
    case ProcId::SyncWait: {
        const SyncWaitResult res = runtime.SyncWait(x0, x1, memory);
        regs.SetX(0, static_cast<u64>(res));
        break;
    }

    // --- Memory Pools & Buffers ---
    case ProcId::MemoryPoolBuilderSetDefaults: {
        MemoryPoolBuilderPod b{};
        memory.Write(x0, b);
        break;
    }
    case ProcId::MemoryPoolBuilderSetDevice: {
        MemoryPoolBuilderPod b{};
        if (memory.Read(x0, b)) {
            b.device_vaddr = x1;
            memory.Write(x0, b);
        }
        break;
    }
    case ProcId::MemoryPoolBuilderSetStorage: {
        MemoryPoolBuilderPod b{};
        if (memory.Read(x0, b)) {
            b.storage_vaddr = x1;
            b.size = x2;
            memory.Write(x0, b);
        }
        break;
    }
    case ProcId::MemoryPoolBuilderSetFlags: {
        MemoryPoolBuilderPod b{};
        if (memory.Read(x0, b)) {
            b.flags = NarrowU32(x1);
            memory.Write(x0, b);
        }
        break;
    }
    case ProcId::MemoryPoolInitialize: {
        MemoryPoolBuilderPod b{};
        const bool ok = memory.Read(x1, b) && runtime.MemoryPoolInitialize(x0, b, memory);
        regs.SetX(0, ok ? NVN_TRUE : NVN_FALSE);
        break;
    }
    case ProcId::MemoryPoolFinalize: {
        runtime.MemoryPoolFinalize(x0, memory);
        break;
    }
    case ProcId::MemoryPoolMap: {
        regs.SetX(0, runtime.MemoryPoolMap(x0, memory));
        break;
    }
    case ProcId::MemoryPoolFlushMappedRange: {
        runtime.MemoryPoolFlushMappedRange(x0, static_cast<s64>(x1), x2, memory);
        break;
    }
    case ProcId::MemoryPoolInvalidateMappedRange: {
        runtime.MemoryPoolInvalidateMappedRange(x0, static_cast<s64>(x1), x2, memory);
        break;
    }
    case ProcId::MemoryPoolGetBufferAddress: {
        regs.SetX(0, runtime.MemoryPoolGetBufferAddress(x0, memory));
        break;
    }
    case ProcId::MemoryPoolGetSize: {
        regs.SetX(0, runtime.MemoryPoolGetSize(x0, memory));
        break;
    }
    case ProcId::MemoryPoolGetFlags: {
        regs.SetX(0, runtime.MemoryPoolGetFlags(x0, memory));
        break;
    }
    case ProcId::BufferBuilderSetDefaults: {
        BufferBuilderPod b{};
        memory.Write(x0, b);
        break;
    }
    case ProcId::BufferBuilderSetDevice: {
        BufferBuilderPod b{};
        if (memory.Read(x0, b)) {
            b.device_vaddr = x1;
            memory.Write(x0, b);
        }
        break;
    }
    case ProcId::BufferBuilderSetStorage: {
        BufferBuilderPod b{};
        if (memory.Read(x0, b)) {
            b.pool_vaddr = x1;
            b.offset = x2;
            b.size = x3;
            memory.Write(x0, b);
        }
        break;
    }
    case ProcId::BufferInitialize: {
        BufferBuilderPod b{};
        const bool ok = memory.Read(x1, b) && runtime.BufferInitialize(x0, b, memory);
        regs.SetX(0, ok ? NVN_TRUE : NVN_FALSE);
        break;
    }
    case ProcId::BufferFinalize: {
        runtime.BufferFinalize(x0, memory);
        break;
    }
    case ProcId::BufferGetAddress: {
        regs.SetX(0, runtime.BufferGetAddress(x0, memory));
        break;
    }
    case ProcId::BufferGetSize: {
        regs.SetX(0, runtime.BufferGetSize(x0, memory));
        break;
    }
    case ProcId::BufferMap: {
        regs.SetX(0, runtime.BufferMap(x0, memory));
        break;
    }
    case ProcId::BufferGetMemoryPool: {
        regs.SetX(0, runtime.BufferGetMemoryPool(x0, memory));
        break;
    }
    case ProcId::BufferGetMemoryOffset: {
        regs.SetX(0, static_cast<u64>(runtime.BufferGetMemoryOffset(x0, memory)));
        break;
    }
    case ProcId::BufferFlushMappedRange: {
        runtime.BufferFlushMappedRange(x0, static_cast<s64>(x1), x2, memory);
        break;
    }

    // --- Textures, Samplers & Windows ---
    case ProcId::TextureBuilderSetDefaults: {
        TextureBuilderPod b{};
        memory.Write(x0, b);
        break;
    }
    case ProcId::TextureBuilderSetDevice: {
        TextureBuilderPod b{};
        if (memory.Read(x0, b)) {
            b.device_vaddr = x1;
            memory.Write(x0, b);
        }
        break;
    }
    case ProcId::TextureBuilderSetTarget: {
        TextureBuilderPod b{};
        if (memory.Read(x0, b)) {
            b.target = NarrowU32(x1);
            memory.Write(x0, b);
        }
        break;
    }
    case ProcId::TextureBuilderSetFormat: {
        TextureBuilderPod b{};
        if (memory.Read(x0, b)) {
            b.format = NarrowU32(x1);
            memory.Write(x0, b);
        }
        break;
    }
    case ProcId::TextureBuilderSetSize2D: {
        TextureBuilderPod b{};
        if (memory.Read(x0, b)) {
            b.width = NarrowU32(x1);
            b.height = NarrowU32(x2);
            b.depth = 1;
            memory.Write(x0, b);
        }
        break;
    }
    case ProcId::TextureBuilderSetSize3D: {
        TextureBuilderPod b{};
        if (memory.Read(x0, b)) {
            b.width = NarrowU32(x1);
            b.height = NarrowU32(x2);
            b.depth = std::max(1U, NarrowU32(x3));
            memory.Write(x0, b);
        }
        break;
    }
    case ProcId::TextureBuilderSetLevels: {
        TextureBuilderPod b{};
        if (memory.Read(x0, b)) {
            b.levels = std::max(1U, NarrowU32(x1));
            memory.Write(x0, b);
        }
        break;
    }
    case ProcId::TextureBuilderSetFlags: {
        TextureBuilderPod b{};
        if (memory.Read(x0, b)) {
            b.flags = NarrowU32(x1);
            memory.Write(x0, b);
        }
        break;
    }
    case ProcId::TextureBuilderSetSwizzle: {
        TextureBuilderPod b{};
        if (memory.Read(x0, b)) {
            b.swizzle = {static_cast<u8>(NarrowU32(x1)), static_cast<u8>(NarrowU32(x2)),
                         static_cast<u8>(NarrowU32(x3)), static_cast<u8>(NarrowU32(x4))};
            memory.Write(x0, b);
        }
        break;
    }
    case ProcId::TextureBuilderSetDepthStencilMode: {
        TextureBuilderPod b{};
        if (memory.Read(x0, b)) {
            b.depth_stencil_mode = NarrowU32(x1);
            memory.Write(x0, b);
        }
        break;
    }
    case ProcId::TextureBuilderSetSamples: {
        TextureBuilderPod b{};
        if (memory.Read(x0, b)) {
            b.samples = NarrowU32(x1);
            memory.Write(x0, b);
        }
        break;
    }
    case ProcId::TextureBuilderSetPackagedTextureLayout: {
        // Direct NVN manages optimal host VkImage layouts internally.
        break;
    }
    case ProcId::TextureBuilderSetStorage: {
        TextureBuilderPod b{};
        if (memory.Read(x0, b)) {
            b.pool_vaddr = x1;
            b.pool_offset = x2;
            memory.Write(x0, b);
        }
        break;
    }
    case ProcId::TextureBuilderGetStorageSize: {
        TextureBuilderPod b{};
        regs.SetX(0, memory.Read(x0, b) ? runtime.TextureBuilderGetStorageSize(b) : 0);
        break;
    }
    case ProcId::TextureBuilderGetStorageAlignment: {
        TextureBuilderPod b{};
        regs.SetX(0, memory.Read(x0, b) ? runtime.TextureBuilderGetStorageAlignment(b) : 0);
        break;
    }
    case ProcId::TextureBuilderGetZCullStorageSize: {
        regs.SetX(0, 0);
        break;
    }
    case ProcId::TextureInitialize: {
        TextureBuilderPod b{};
        const bool ok = memory.Read(x1, b) && runtime.TextureInitialize(x0, b, memory);
        regs.SetX(0, ok ? NVN_TRUE : NVN_FALSE);
        break;
    }
    case ProcId::TextureFinalize: {
        runtime.TextureFinalize(x0, memory);
        break;
    }
    case ProcId::TextureGetMemoryPool: {
        regs.SetX(0, runtime.TextureGetMemoryPool(x0, memory));
        break;
    }
    case ProcId::TextureGetMemoryOffset: {
        regs.SetX(0, static_cast<u64>(runtime.TextureGetMemoryOffset(x0, memory)));
        break;
    }
    case ProcId::TextureGetTarget: {
        regs.SetX(0, runtime.TextureGetTarget(x0, memory));
        break;
    }
    case ProcId::TextureGetFlags: {
        regs.SetX(0, runtime.TextureGetFlags(x0, memory));
        break;
    }
    case ProcId::TextureGetFormat: {
        regs.SetX(0, runtime.TextureGetFormat(x0, memory));
        break;
    }
    case ProcId::TextureGetLevels: {
        regs.SetX(0, static_cast<u64>(static_cast<u32>(runtime.TextureGetLevels(x0, memory))));
        break;
    }
    case ProcId::TextureGetSamples: {
        regs.SetX(0, static_cast<u64>(static_cast<u32>(runtime.TextureGetSamples(x0, memory))));
        break;
    }
    case ProcId::TextureGetZCullStorageSize: {
        regs.SetX(0, 0);
        break;
    }
    case ProcId::TextureGetStorageSize: {
        regs.SetX(0, runtime.TextureGetStorageSize(x0, memory));
        break;
    }
    case ProcId::TextureWriteTexels: {
        // (texture, textureView, region, data)
        TextureViewPod view{};
        const bool has_view = (x1 != 0) && memory.Read(x1, view);
        CopyRegion region{};
        if (x2 != 0 && memory.Read(x2, region)) {
            runtime.TextureWriteTexels(x0, has_view ? &view : nullptr, region, x3, memory);
        }
        break;
    }
    case ProcId::TextureViewSetDefaults: {
        TextureViewPod v{};
        memory.Write(x0, v);
        break;
    }
    case ProcId::TextureViewSetLevels: {
        TextureViewPod v{};
        if (memory.Read(x0, v)) {
            v.min_level = NarrowU32(x1);
            v.num_levels = NarrowU32(x2);
            v.flags |= 1U << 0;
            memory.Write(x0, v);
        }
        break;
    }
    case ProcId::TextureViewSetLayers: {
        TextureViewPod v{};
        if (memory.Read(x0, v)) {
            v.min_layer = NarrowU32(x1);
            v.num_layers = NarrowU32(x2);
            v.flags |= 1U << 1;
            memory.Write(x0, v);
        }
        break;
    }
    case ProcId::TextureViewSetTarget: {
        TextureViewPod v{};
        if (memory.Read(x0, v)) {
            v.target = NarrowU32(x1);
            v.flags |= 1U << 2;
            memory.Write(x0, v);
        }
        break;
    }
    case ProcId::SamplerBuilderSetDefaults: {
        SamplerBuilderPod b{};
        memory.Write(x0, b);
        break;
    }
    case ProcId::SamplerBuilderSetDevice: {
        SamplerBuilderPod b{};
        if (memory.Read(x0, b)) {
            b.device_vaddr = x1;
            memory.Write(x0, b);
        }
        break;
    }
    case ProcId::SamplerBuilderSetMinMagFilter: {
        SamplerBuilderPod b{};
        if (memory.Read(x0, b)) {
            b.min_filter = static_cast<u8>(NarrowU32(x1));
            b.mag_filter = static_cast<u8>(NarrowU32(x2));
            memory.Write(x0, b);
        }
        break;
    }
    case ProcId::SamplerBuilderSetWrapMode: {
        SamplerBuilderPod b{};
        if (memory.Read(x0, b)) {
            b.wrap_s = static_cast<u8>(NarrowU32(x1));
            b.wrap_t = static_cast<u8>(NarrowU32(x2));
            b.wrap_r = static_cast<u8>(NarrowU32(x3));
            memory.Write(x0, b);
        }
        break;
    }
    case ProcId::SamplerBuilderSetMaxAnisotropy: {
        SamplerBuilderPod b{};
        if (memory.Read(x0, b)) {
            b.max_anisotropy = regs.GetF32(0);
            memory.Write(x0, b);
        }
        break;
    }
    case ProcId::SamplerBuilderSetLodBias: {
        SamplerBuilderPod b{};
        if (memory.Read(x0, b)) {
            b.lod_bias = regs.GetF32(0);
            memory.Write(x0, b);
        }
        break;
    }
    case ProcId::SamplerBuilderSetCompare: {
        SamplerBuilderPod b{};
        if (memory.Read(x0, b)) {
            b.compare_mode = static_cast<u8>(NarrowU32(x1));
            b.compare_func = static_cast<u8>(NarrowU32(x2));
            memory.Write(x0, b);
        }
        break;
    }
    case ProcId::SamplerInitialize: {
        SamplerBuilderPod b{};
        const bool ok = memory.Read(x1, b) && runtime.SamplerInitialize(x0, b, memory);
        regs.SetX(0, ok ? NVN_TRUE : NVN_FALSE);
        break;
    }
    case ProcId::SamplerFinalize: {
        runtime.SamplerFinalize(x0, memory);
        break;
    }
    case ProcId::TexturePoolInitialize: {
        // (pool, memoryPool, offset, numDescriptors)
        const bool ok = runtime.TexturePoolInitialize(x0, x1, static_cast<s64>(x2), NarrowS32(x3),
                                                      memory);
        regs.SetX(0, ok ? NVN_TRUE : NVN_FALSE);
        break;
    }
    case ProcId::TexturePoolFinalize: {
        runtime.TexturePoolFinalize(x0, memory);
        break;
    }
    case ProcId::TexturePoolRegisterTexture: {
        // (pool, id, texture, view)
        runtime.TexturePoolRegisterTexture(x0, NarrowS32(x1), x2, memory);
        break;
    }
    case ProcId::SamplerPoolInitialize: {
        // (pool, memoryPool, offset, numDescriptors)
        const bool ok = runtime.SamplerPoolInitialize(x0, x1, static_cast<s64>(x2), NarrowS32(x3),
                                                      memory);
        regs.SetX(0, ok ? NVN_TRUE : NVN_FALSE);
        break;
    }
    case ProcId::SamplerPoolFinalize: {
        runtime.SamplerPoolFinalize(x0, memory);
        break;
    }
    case ProcId::SamplerPoolRegisterSampler: {
        // (pool, id, sampler)
        runtime.SamplerPoolRegisterSampler(x0, NarrowS32(x1), x2, memory);
        break;
    }
    case ProcId::WindowBuilderSetDefaults: {
        WindowBuilderPod b{};
        memory.Write(x0, b);
        break;
    }
    case ProcId::WindowBuilderSetDevice: {
        WindowBuilderPod b{};
        if (memory.Read(x0, b)) {
            b.device_vaddr = x1;
            memory.Write(x0, b);
        }
        break;
    }
    case ProcId::WindowBuilderSetNativeWindow: {
        WindowBuilderPod b{};
        if (memory.Read(x0, b)) {
            b.native_window_vaddr = x1;
            memory.Write(x0, b);
        }
        break;
    }
    case ProcId::WindowBuilderSetTextures: {
        WindowBuilderPod b{};
        if (memory.Read(x0, b)) {
            b.num_textures = NarrowU32(x1);
            b.textures_array_vaddr = x2;
            memory.Write(x0, b);
        }
        break;
    }
    case ProcId::WindowBuilderSetPresentInterval: {
        WindowBuilderPod b{};
        if (memory.Read(x0, b)) {
            b.present_interval = NarrowU32(x1);
            memory.Write(x0, b);
        }
        break;
    }
    case ProcId::WindowBuilderSetNumActiveTextures: {
        WindowBuilderPod b{};
        if (memory.Read(x0, b)) {
            b.num_active_textures = NarrowU32(x1);
            memory.Write(x0, b);
        }
        break;
    }
    case ProcId::WindowInitialize: {
        WindowBuilderPod b{};
        const bool ok = memory.Read(x1, b) && runtime.WindowInitialize(x0, b, memory);
        regs.SetX(0, ok ? NVN_TRUE : NVN_FALSE);
        break;
    }
    case ProcId::WindowFinalize: {
        runtime.WindowFinalize(x0, memory);
        break;
    }
    case ProcId::WindowSetCrop: {
        runtime.WindowSetCrop(x0, NarrowS32(x1), NarrowS32(x2), NarrowS32(x3), NarrowS32(x4),
                              memory);
        break;
    }
    case ProcId::WindowGetPresentInterval: {
        regs.SetX(0, static_cast<u64>(static_cast<u32>(runtime.WindowGetPresentInterval(x0, memory))));
        break;
    }
    case ProcId::WindowAcquireTexture: {
        s32 idx = 0;
        const auto res = runtime.WindowAcquireTexture(x0, x1, idx, memory);
        if (res == WindowAcquireTextureResult::Success && x2 != 0) {
            memory.Write(x2, idx);
        }
        regs.SetX(0, static_cast<u64>(res));
        break;
    }

    // --- Programs & State Objects ---
    case ProcId::ProgramInitialize: {
        const bool ok = runtime.ProgramInitialize(x0, x1, memory);
        regs.SetX(0, ok ? NVN_TRUE : NVN_FALSE);
        break;
    }
    case ProcId::ProgramFinalize: {
        runtime.ProgramFinalize(x0, memory);
        break;
    }
    case ProcId::ProgramSetShaders: {
        const s32 count = NarrowS32(x1);
        std::vector<ShaderDataGuest> stages;
        if (count > 0 && count <= 6) {
            stages.resize(static_cast<std::size_t>(count));
            memory.ReadBytes(x2, stages.data(), stages.size() * sizeof(ShaderDataGuest));
        }
        const bool ok = runtime.ProgramSetShaders(x0, count, stages, memory);
        regs.SetX(0, ok ? NVN_TRUE : NVN_FALSE);
        break;
    }
    case ProcId::BlendStateSetDefaults: {
        BlendStatePod s{};
        memory.Write(x0, s);
        break;
    }
    case ProcId::BlendStateSetBlendTarget: {
        BlendStatePod s{};
        if (memory.Read(x0, s)) {
            s.target = static_cast<u8>(NarrowU32(x1));
            memory.Write(x0, s);
        }
        break;
    }
    case ProcId::BlendStateSetBlendFunc: {
        BlendStatePod s{};
        if (memory.Read(x0, s)) {
            s.src_color = static_cast<u8>(NarrowU32(x1));
            s.dst_color = static_cast<u8>(NarrowU32(x2));
            s.src_alpha = static_cast<u8>(NarrowU32(x3));
            s.dst_alpha = static_cast<u8>(NarrowU32(x4));
            memory.Write(x0, s);
        }
        break;
    }
    case ProcId::BlendStateSetBlendEquation: {
        BlendStatePod s{};
        if (memory.Read(x0, s)) {
            s.color_eq = static_cast<u8>(NarrowU32(x1));
            s.alpha_eq = static_cast<u8>(NarrowU32(x2));
            memory.Write(x0, s);
        }
        break;
    }
    case ProcId::ColorStateSetDefaults: {
        ColorStatePod s{};
        memory.Write(x0, s);
        break;
    }
    case ProcId::ColorStateSetBlendEnable: {
        ColorStatePod s{};
        if (memory.Read(x0, s)) {
            const u32 idx = NarrowU32(x1);
            if (idx < kMaxColorAttachments) {
                if (NarrowBool(x2)) {
                    s.blend_enable_mask |= static_cast<u16>(1U << idx);
                } else {
                    s.blend_enable_mask &= static_cast<u16>(~(1U << idx));
                }
                memory.Write(x0, s);
            }
        }
        break;
    }
    case ProcId::ColorStateSetLogicOp: {
        ColorStatePod s{};
        if (memory.Read(x0, s)) {
            s.logic_op = static_cast<u8>(NarrowU32(x1));
            memory.Write(x0, s);
        }
        break;
    }
    case ProcId::ChannelMaskStateSetDefaults: {
        ChannelMaskStatePod s{};
        memory.Write(x0, s);
        break;
    }
    case ProcId::ChannelMaskStateSetChannelMask: {
        // (state, index, r, g, b, a)
        ChannelMaskStatePod s{};
        if (memory.Read(x0, s)) {
            const u32 idx = NarrowU32(x1);
            if (idx < kMaxColorAttachments) {
                const u32 bits = (NarrowBool(x2) ? 1U : 0U) | (NarrowBool(x3) ? 2U : 0U) |
                                 (NarrowBool(x4) ? 4U : 0U) | (NarrowBool(x5) ? 8U : 0U);
                const u32 shift = idx * 4U;
                s.mask = (s.mask & ~(0xFU << shift)) | (bits << shift);
                memory.Write(x0, s);
            }
        }
        break;
    }
    case ProcId::MultisampleStateSetDefaults: {
        MultisampleStatePod s{};
        memory.Write(x0, s);
        break;
    }
    case ProcId::MultisampleStateSetMultisampleEnable: {
        MultisampleStatePod s{};
        if (memory.Read(x0, s)) {
            s.multisample_enable = NarrowBool(x1) ? 1 : 0;
            memory.Write(x0, s);
        }
        break;
    }
    case ProcId::MultisampleStateSetSamples: {
        MultisampleStatePod s{};
        if (memory.Read(x0, s)) {
            s.samples = static_cast<u8>(NarrowU32(x1));
            memory.Write(x0, s);
        }
        break;
    }
    case ProcId::MultisampleStateSetAlphaToCoverageEnable: {
        MultisampleStatePod s{};
        if (memory.Read(x0, s)) {
            s.alpha_to_coverage_enable = NarrowBool(x1) ? 1 : 0;
            memory.Write(x0, s);
        }
        break;
    }
    case ProcId::DepthStencilStateSetDefaults: {
        DepthStencilStatePod s{};
        memory.Write(x0, s);
        break;
    }
    case ProcId::DepthStencilStateSetDepthTestEnable: {
        DepthStencilStatePod s{};
        if (memory.Read(x0, s)) {
            s.depth_test_enable = NarrowBool(x1) ? 1 : 0;
            memory.Write(x0, s);
        }
        break;
    }
    case ProcId::DepthStencilStateSetDepthWriteEnable: {
        DepthStencilStatePod s{};
        if (memory.Read(x0, s)) {
            s.depth_write_enable = NarrowBool(x1) ? 1 : 0;
            memory.Write(x0, s);
        }
        break;
    }
    case ProcId::DepthStencilStateSetDepthFunc: {
        DepthStencilStatePod s{};
        if (memory.Read(x0, s)) {
            s.depth_func = NarrowU32(x1);
            memory.Write(x0, s);
        }
        break;
    }
    case ProcId::DepthStencilStateSetStencilTestEnable: {
        DepthStencilStatePod s{};
        if (memory.Read(x0, s)) {
            s.stencil_test_enable = NarrowBool(x1) ? 1 : 0;
            memory.Write(x0, s);
        }
        break;
    }
    case ProcId::DepthStencilStateSetStencilFunc:
    case ProcId::DepthStencilStateSetStencilOp: {
        // Stencil func/op state (accepted cleanly without trapping).
        break;
    }
    case ProcId::PolygonStateSetDefaults: {
        PolygonStatePod s{};
        memory.Write(x0, s);
        break;
    }
    case ProcId::PolygonStateSetCullFace: {
        PolygonStatePod s{};
        if (memory.Read(x0, s)) {
            s.cull_face = static_cast<u8>(NarrowU32(x1));
            memory.Write(x0, s);
        }
        break;
    }
    case ProcId::PolygonStateSetFrontFace: {
        PolygonStatePod s{};
        if (memory.Read(x0, s)) {
            s.front_face = static_cast<u8>(NarrowU32(x1));
            memory.Write(x0, s);
        }
        break;
    }
    case ProcId::PolygonStateSetPolygonMode: {
        PolygonStatePod s{};
        if (memory.Read(x0, s)) {
            s.polygon_mode = static_cast<u8>(NarrowU32(x1));
            memory.Write(x0, s);
        }
        break;
    }
    case ProcId::PolygonStateSetPolygonOffsetEnables: {
        PolygonStatePod s{};
        if (memory.Read(x0, s)) {
            s.offset_enables = static_cast<u8>(NarrowU32(x1));
            memory.Write(x0, s);
        }
        break;
    }
    case ProcId::VertexAttribStateSetDefaults: {
        VertexAttribStatePod s{};
        memory.Write(x0, s);
        break;
    }
    case ProcId::VertexAttribStateSetFormat: {
        VertexAttribStatePod s{};
        if (memory.Read(x0, s)) {
            const u32 fmt = NarrowU32(x1);
            if (fmt > 0xFFU) {
                LOG_WARNING(Render_Vulkan,
                            "DirectNVN: VertexAttribStateSetFormat format {} > 255 unsupported",
                            fmt);
                s.format = static_cast<u8>(Format::None);
                s.stream_index |= 0x80U;
            } else {
                s.format = static_cast<u8>(fmt);
                if (fmt == static_cast<u32>(Format::None)) {
                    s.stream_index |= 0x80U;
                } else {
                    s.stream_index &= 0x7FU;
                }
            }
            s.relative_offset = static_cast<u16>(NarrowU32(x2));
            memory.Write(x0, s);
        }
        break;
    }
    case ProcId::VertexAttribStateSetStreamIndex: {
        VertexAttribStatePod s{};
        if (memory.Read(x0, s)) {
            const u8 disabled_bit = static_cast<u8>(s.stream_index & 0x80U);
            s.stream_index = static_cast<u8>((NarrowU32(x1) & 0x7FU) | disabled_bit);
            memory.Write(x0, s);
        }
        break;
    }
    case ProcId::VertexStreamStateSetDefaults: {
        VertexStreamStatePod s{};
        memory.Write(x0, s);
        break;
    }
    case ProcId::VertexStreamStateSetStride: {
        VertexStreamStatePod s{};
        if (memory.Read(x0, s)) {
            s.stride = NarrowU32(x1);
            memory.Write(x0, s);
        }
        break;
    }

    // --- Command Buffer Recording ---
    case ProcId::CommandBufferInitialize: {
        const bool ok = runtime.CommandBufferInitialize(x0, x1, memory);
        regs.SetX(0, ok ? NVN_TRUE : NVN_FALSE);
        break;
    }
    case ProcId::CommandBufferFinalize: {
        runtime.CommandBufferFinalize(x0, memory);
        break;
    }
    case ProcId::CommandBufferAddCommandMemory: {
        runtime.CommandBufferAddCommandMemory(x0, x1, static_cast<s64>(x2), x3, memory);
        break;
    }
    case ProcId::CommandBufferAddControlMemory: {
        runtime.CommandBufferAddControlMemory(x0, x1, x2, memory);
        break;
    }
    case ProcId::CommandBufferSetMemoryCallback:
    case ProcId::CommandBufferSetMemoryCallbackData:
    case ProcId::CommandBufferSetPointSize:
    case ProcId::CommandBufferRestoreZCullData: {
        // Direct NVN records dynamic host token lists (never runs out of command/control memory)
        // and does not require ZCull state restore on desktop Vulkan.
        break;
    }
    case ProcId::CommandBufferBeginRecording: {
        runtime.CommandBufferBeginRecording(x0, memory);
        break;
    }
    case ProcId::CommandBufferEndRecording: {
        regs.SetX(0, runtime.CommandBufferEndRecording(x0, memory));
        break;
    }
    case ProcId::CommandBufferIsRecording: {
        regs.SetX(0, runtime.CommandBufferIsRecording(x0, memory) ? NVN_TRUE : NVN_FALSE);
        break;
    }
    case ProcId::CommandBufferSetRenderTargets: {
        // (cmdBuf, numColors, colors**, colorViews**, depthStencil*, depthStencilView*)
        CmdSetRenderTargets tok{};
        const s32 raw_count = NarrowS32(x1);
        const u32 count =
            raw_count > 0 ? std::min(static_cast<u32>(raw_count), kMaxColorAttachments) : 0U;
        tok.num_colors = count;
        for (u32 i = 0; i < count; ++i) {
            u64 tex_ptr = 0;
            if (x2 != 0 && memory.Read(x2 + i * sizeof(u64), tex_ptr) && tex_ptr != 0) {
                if (auto tid = runtime.ResolveTextureId(tex_ptr, memory)) {
                    tok.color_texture_ids[i] = *tid;
                }
            }
        }
        if (x4 != 0) {
            if (auto did = runtime.ResolveTextureId(x4, memory)) {
                tok.depth_texture_id = *did;
            }
        }
        runtime.CommandBufferPushToken(x0, tok, memory);
        break;
    }
    case ProcId::CommandBufferSetViewport: {
        CmdSetViewport tok{NarrowS32(x1), NarrowS32(x2), NarrowS32(x3), NarrowS32(x4)};
        runtime.CommandBufferPushToken(x0, tok, memory);
        break;
    }
    case ProcId::CommandBufferSetScissor: {
        CmdSetScissor tok{NarrowS32(x1), NarrowS32(x2), NarrowS32(x3), NarrowS32(x4)};
        runtime.CommandBufferPushToken(x0, tok, memory);
        break;
    }
    case ProcId::CommandBufferClearColor: {
        // (cmdBuf, index, const float color[4], mask)
        CmdClearColor tok{};
        tok.index = NarrowU32(x1);
        if (x2 != 0) {
            memory.ReadBytes(x2, tok.color.data(), sizeof(tok.color));
        }
        runtime.CommandBufferPushToken(x0, tok, memory);
        break;
    }
    case ProcId::CommandBufferClearDepthStencil: {
        // AAPCS64: x0=cmdBuf, s0=depthValue, x1=depthMask(bool), x2=stencilValue, x3=stencilMask
        CmdClearDepthStencil tok{};
        tok.depth = regs.GetF32(0);
        tok.depth_mask = NarrowBool(x1);
        tok.stencil = NarrowU32(x2);
        tok.stencil_mask = NarrowU32(x3);
        runtime.CommandBufferPushToken(x0, tok, memory);
        break;
    }
    case ProcId::CommandBufferBindProgram: {
        CmdBindProgram tok{};
        if (auto pid = runtime.ResolveProgramId(x1, memory)) {
            tok.program_id = *pid;
        }
        tok.stage_bits = NarrowU32(x2);
        runtime.CommandBufferPushToken(x0, tok, memory);
        break;
    }
    case ProcId::CommandBufferBindVertexAttribState: {
        CmdBindVertexAttribState tok{};
        const s32 raw_count = NarrowS32(x1);
        tok.count = raw_count > 0 ? std::min(static_cast<u32>(raw_count), kMaxVertexAttribs) : 0U;
        if (tok.count > 0 && x2 != 0) {
            memory.ReadBytes(x2, tok.attribs.data(), tok.count * sizeof(VertexAttribStatePod));
        }
        runtime.CommandBufferPushToken(x0, tok, memory);
        break;
    }
    case ProcId::CommandBufferBindVertexStreamState: {
        CmdBindVertexStreamState tok{};
        const s32 raw_count = NarrowS32(x1);
        tok.count = raw_count > 0 ? std::min(static_cast<u32>(raw_count), kMaxVertexStreams) : 0U;
        if (tok.count > 0 && x2 != 0) {
            memory.ReadBytes(x2, tok.streams.data(), tok.count * sizeof(VertexStreamStatePod));
        }
        runtime.CommandBufferPushToken(x0, tok, memory);
        break;
    }
    case ProcId::CommandBufferBindVertexBuffer: {
        CmdBindVertexBuffer tok{NarrowU32(x1), x2, x3};
        runtime.CommandBufferPushToken(x0, tok, memory);
        break;
    }
    case ProcId::CommandBufferBindVertexBuffers: {
        // (cmdBuf, first, count, const NVNbufferRange* buffers)
        const s32 first = NarrowS32(x1);
        const s32 count = NarrowS32(x2);
        if (first >= 0 && count > 0 && x3 != 0) {
            const u32 n = std::min<u32>(static_cast<u32>(count), kMaxVertexStreams);
            for (u32 i = 0; i < n; ++i) {
                BufferRangePod r{};
                if (memory.Read(x3 + static_cast<u64>(i) * sizeof(BufferRangePod), r)) {
                    runtime.CommandBufferPushToken(
                        x0, CmdBindVertexBuffer{static_cast<u32>(first) + i, r.address, r.size},
                        memory);
                }
            }
        }
        break;
    }
    case ProcId::CommandBufferBindUniformBuffer: {
        CmdBindUniformBuffer tok{static_cast<ShaderStage>(NarrowU32(x1)), NarrowU32(x2), x3, x4};
        runtime.CommandBufferPushToken(x0, tok, memory);
        break;
    }
    case ProcId::CommandBufferBindUniformBuffers: {
        // (cmdBuf, stage, first, count, const NVNbufferRange* buffers)
        const auto stage = static_cast<ShaderStage>(NarrowU32(x1));
        const s32 first = NarrowS32(x2);
        const s32 count = NarrowS32(x3);
        if (first >= 0 && count > 0 && x4 != 0) {
            const u32 n = std::min<u32>(static_cast<u32>(count), 16U);
            for (u32 i = 0; i < n; ++i) {
                BufferRangePod r{};
                if (memory.Read(x4 + static_cast<u64>(i) * sizeof(BufferRangePod), r)) {
                    runtime.CommandBufferPushToken(
                        x0,
                        CmdBindUniformBuffer{stage, static_cast<u32>(first) + i, r.address, r.size},
                        memory);
                }
            }
        }
        break;
    }
    case ProcId::CommandBufferUpdateUniformBuffer: {
        // (cmdBuf, buffer, bufferSize, updateOffset, updateSize, data)
        const s64 update_off = static_cast<s64>(x3);
        const u64 update_size = x4;
        if (x1 != 0 && x5 != 0 && update_off >= 0 && update_size > 0 && update_size <= 65536ULL) {
            const u64 uoff = static_cast<u64>(update_off);
            if (uoff <= x2 && update_size <= x2 - uoff &&
                uoff <= (std::numeric_limits<u64>::max)() - x1) {
                CmdUpdateUniformBuffer tok{};
                tok.dst_address = x1 + uoff;
                tok.data.resize(static_cast<std::size_t>(update_size));
                if (memory.ReadBytes(x5, tok.data.data(), tok.data.size())) {
                    runtime.CommandBufferPushToken(x0, std::move(tok), memory);
                }
            }
        }
        break;
    }
    case ProcId::CommandBufferBindStorageBuffer: {
        CmdBindStorageBuffer tok{static_cast<ShaderStage>(NarrowU32(x1)), NarrowU32(x2), x3, x4};
        runtime.CommandBufferPushToken(x0, tok, memory);
        break;
    }
    case ProcId::CommandBufferBindTexture: {
        // Standard 4-arg NVN ABI: (cmdBuf, stage, index, packed NVNtextureHandle).
        // Never inspect caller-saved scratch register x4.
        CmdBindTexture tok{};
        tok.stage = static_cast<ShaderStage>(NarrowU32(x1));
        tok.index = NarrowU32(x2);
        tok.use_packed_handle = true;
        tok.packed_handle = x3;
        runtime.CommandBufferPushToken(x0, tok, memory);
        break;
    }
    case ProcId::CommandBufferBindSeparateTexture: {
        CmdBindSeparateTexture tok{static_cast<ShaderStage>(NarrowU32(x1)), NarrowU32(x2), x3};
        runtime.CommandBufferPushToken(x0, tok, memory);
        break;
    }
    case ProcId::CommandBufferBindSeparateSampler: {
        CmdBindSeparateSampler tok{static_cast<ShaderStage>(NarrowU32(x1)), NarrowU32(x2), x3};
        runtime.CommandBufferPushToken(x0, tok, memory);
        break;
    }
    case ProcId::CommandBufferSetTexturePool: {
        CmdSetTexturePool tok{};
        if (auto pid = runtime.ResolveTexturePoolId(x1, memory)) {
            tok.pool_id = *pid;
        }
        runtime.CommandBufferPushToken(x0, tok, memory);
        break;
    }
    case ProcId::CommandBufferSetSamplerPool: {
        CmdSetSamplerPool tok{};
        if (auto pid = runtime.ResolveSamplerPoolId(x1, memory)) {
            tok.pool_id = *pid;
        }
        runtime.CommandBufferPushToken(x0, tok, memory);
        break;
    }
    case ProcId::CommandBufferBindBlendState: {
        CmdBindBlendState tok{};
        if (x1 != 0 && memory.Read(x1, tok.state)) {
            runtime.CommandBufferPushToken(x0, tok, memory);
        }
        break;
    }
    case ProcId::CommandBufferBindColorState: {
        CmdBindColorState tok{};
        if (x1 != 0 && memory.Read(x1, tok.state)) {
            runtime.CommandBufferPushToken(x0, tok, memory);
        }
        break;
    }
    case ProcId::CommandBufferBindChannelMaskState: {
        CmdBindChannelMaskState tok{};
        if (x1 != 0 && memory.Read(x1, tok.state)) {
            runtime.CommandBufferPushToken(x0, tok, memory);
        }
        break;
    }
    case ProcId::CommandBufferBindMultisampleState: {
        CmdBindMultisampleState tok{};
        if (x1 != 0 && memory.Read(x1, tok.state)) {
            runtime.CommandBufferPushToken(x0, tok, memory);
        }
        break;
    }
    case ProcId::CommandBufferBindDepthStencilState: {
        CmdBindDepthStencilState tok{};
        if (x1 != 0 && memory.Read(x1, tok.state)) {
            runtime.CommandBufferPushToken(x0, tok, memory);
        }
        break;
    }
    case ProcId::CommandBufferBindPolygonState: {
        CmdBindPolygonState tok{};
        if (x1 != 0 && memory.Read(x1, tok.state)) {
            runtime.CommandBufferPushToken(x0, tok, memory);
        }
        break;
    }
    case ProcId::CommandBufferSetStencilRef:
    case ProcId::CommandBufferSetStencilMask:
    case ProcId::CommandBufferSetStencilValueMask:
    case ProcId::CommandBufferSetPolygonOffsetClamp:
    case ProcId::CommandBufferSetDepthClamp:
    case ProcId::CommandBufferSetConservativeRasterEnable: {
        // Dynamic raster/stencil state hooks (recorded cleanly without trapping).
        break;
    }
    case ProcId::CommandBufferDrawArrays: {
        CmdDrawArrays tok{static_cast<DrawPrimitive>(NarrowU32(x1)), NarrowS32(x2), NarrowS32(x3)};
        runtime.CommandBufferPushToken(x0, tok, memory);
        break;
    }
    case ProcId::CommandBufferDrawElements: {
        CmdDrawElements tok{static_cast<DrawPrimitive>(NarrowU32(x1)),
                            static_cast<IndexType>(NarrowU32(x2)), NarrowS32(x3), x4, 0};
        runtime.CommandBufferPushToken(x0, tok, memory);
        break;
    }
    case ProcId::CommandBufferDrawElementsBaseVertex: {
        CmdDrawElements tok{static_cast<DrawPrimitive>(NarrowU32(x1)),
                            static_cast<IndexType>(NarrowU32(x2)), NarrowS32(x3), x4,
                            NarrowS32(x5)};
        runtime.CommandBufferPushToken(x0, tok, memory);
        break;
    }
    case ProcId::CommandBufferCopyBufferToTexture: {
        // (cmdBuf, srcBufferAddr, dstTexture*, dstView*, dstRegion*, flags)
        CmdCopyBufferToTexture tok{};
        tok.src_address = x1;
        if (auto tid = runtime.ResolveTextureId(x2, memory)) {
            tok.dst_texture_id = *tid;
        }
        if (x4 != 0) {
            memory.Read(x4, tok.region);
        }
        runtime.CommandBufferPushToken(x0, tok, memory);
        break;
    }
    case ProcId::CommandBufferCopyBufferToBuffer: {
        // (cmdBuf, src, dst, size, flags)
        CmdCopyBufferToBuffer tok{x1, x2, x3};
        runtime.CommandBufferPushToken(x0, tok, memory);
        break;
    }
    case ProcId::CommandBufferCopyTextureToTexture: {
        // (cmdBuf, srcTex*, srcView*, srcRegion*, dstTex*, dstView*, dstRegion*, flags)
        CmdCopyTextureToTexture tok{};
        if (auto sid = runtime.ResolveTextureId(x1, memory)) {
            tok.src_texture_id = *sid;
        }
        if (auto did = runtime.ResolveTextureId(x4, memory)) {
            tok.dst_texture_id = *did;
        }
        TextureViewPod sv{};
        if (x2 != 0 && memory.Read(x2, sv) && (sv.flags & 1U) != 0) {
            tok.src_mip = sv.min_level;
        }
        TextureViewPod dv{};
        if (x5 != 0 && memory.Read(x5, dv) && (dv.flags & 1U) != 0) {
            tok.dst_mip = dv.min_level;
        }
        if (x3 != 0) {
            memory.Read(x3, tok.src_region);
        }
        const u64 x6 = regs.GetX(6);
        const u64 x7 = regs.GetX(7);
        if (x6 != 0) {
            memory.Read(x6, tok.dst_region);
        }
        tok.flags = NarrowU32(x7);
        runtime.CommandBufferPushToken(x0, tok, memory);
        break;
    }
    case ProcId::CommandBufferBarrier: {
        CmdBarrier tok{NarrowU32(x1)};
        runtime.CommandBufferPushToken(x0, tok, memory);
        break;
    }
    case ProcId::CommandBufferDispatchCompute: {
        CmdDispatchCompute tok{NarrowU32(x1), NarrowU32(x2), NarrowU32(x3)};
        runtime.CommandBufferPushToken(x0, tok, memory);
        break;
    }
    case ProcId::DeviceRegisterFastClearColor: {
        // Fast-clear color hint on Tegra; Vulkan clears with exact color values.
        break;
    }
    case ProcId::QueueBuilderGetQueueMemorySize: {
        // Return standard 64 KiB aligned queue scratch memory requirement.
        regs.SetX(0, 65536ULL);
        break;
    }
    case ProcId::QueueBuilderSetQueueMemory:
    case ProcId::QueueBuilderSetPrimaryQueue: {
        break;
    }
    case ProcId::MemoryPoolMapVirtual: {
        regs.SetX(0, NVN_TRUE);
        break;
    }
    case ProcId::TextureBuilderSetWidth: {
        TextureBuilderPod b{};
        if (memory.Read(x0, b)) {
            b.width = static_cast<u32>((std::max)(1, NarrowS32(x1)));
            memory.Write(x0, b);
        }
        break;
    }
    case ProcId::TextureBuilderSetHeight: {
        TextureBuilderPod b{};
        if (memory.Read(x0, b)) {
            b.height = static_cast<u32>((std::max)(1, NarrowS32(x1)));
            memory.Write(x0, b);
        }
        break;
    }
    case ProcId::TextureBuilderSetDepth: {
        TextureBuilderPod b{};
        if (memory.Read(x0, b)) {
            b.depth = static_cast<u32>((std::max)(1, NarrowS32(x1)));
            memory.Write(x0, b);
        }
        break;
    }
    case ProcId::TextureBuilderSetStride: {
        TextureBuilderPod b{};
        if (memory.Read(x0, b)) {
            b.stride = static_cast<u32>(x1);
            memory.Write(x0, b);
        }
        break;
    }
    case ProcId::TextureBuilderGetStorageClass: {
        regs.SetX(0, 0x100ULL);
        break;
    }
    case ProcId::TextureFlushTexels: {
        break;
    }
    case ProcId::SamplerBuilderSetBorderColor: {
        SamplerBuilderPod b{};
        if (x1 != 0 && memory.Read(x0, b)) {
            memory.ReadBytes(x1, b.border_color.data(), sizeof(b.border_color));
            memory.Write(x0, b);
        }
        break;
    }
    case ProcId::SamplerGetMinMagFilter: {
        if (auto p = runtime.SamplerGetParams(x0, memory)) {
            if (x1 != 0) {
                const u32 min_f = p->min_filter;
                memory.Write(x1, min_f);
            }
            if (x2 != 0) {
                const u32 mag_f = p->mag_filter;
                memory.Write(x2, mag_f);
            }
        }
        break;
    }
    case ProcId::SamplerGetWrapMode: {
        if (auto p = runtime.SamplerGetParams(x0, memory)) {
            if (x1 != 0) {
                const u32 ws = p->wrap_s;
                memory.Write(x1, ws);
            }
            if (x2 != 0) {
                const u32 wt = p->wrap_t;
                memory.Write(x2, wt);
            }
            if (x3 != 0) {
                const u32 wr = p->wrap_r;
                memory.Write(x3, wr);
            }
        }
        break;
    }
    case ProcId::SamplerGetLodClamp: {
        if (auto p = runtime.SamplerGetParams(x0, memory)) {
            if (x1 != 0) {
                memory.Write(x1, p->min_lod);
            }
            if (x2 != 0) {
                memory.Write(x2, p->max_lod);
            }
        }
        break;
    }
    case ProcId::SamplerGetLodBias: {
        f32 bias = 0.0f;
        if (auto p = runtime.SamplerGetParams(x0, memory)) {
            bias = p->lod_bias;
        }
        regs.SetF32(0, bias);
        break;
    }
    case ProcId::SamplerGetCompare: {
        if (auto p = runtime.SamplerGetParams(x0, memory)) {
            if (x1 != 0) {
                const u32 cm = p->compare_mode;
                memory.Write(x1, cm);
            }
            if (x2 != 0) {
                const u32 cf = p->compare_func;
                memory.Write(x2, cf);
            }
        }
        break;
    }
    case ProcId::SamplerGetBorderColor: {
        if (x1 != 0) {
            if (auto p = runtime.SamplerGetParams(x0, memory)) {
                memory.WriteBytes(x1, p->border_color.data(), sizeof(p->border_color));
            }
        }
        break;
    }
    case ProcId::SamplerGetMaxAnisotropy: {
        f32 aniso = 1.0f;
        if (auto p = runtime.SamplerGetParams(x0, memory)) {
            aniso = p->max_anisotropy;
        }
        regs.SetF32(0, aniso);
        break;
    }
    case ProcId::SamplerGetReductionFilter: {
        u32 rf = 0;
        if (auto p = runtime.SamplerGetParams(x0, memory)) {
            rf = p->reduction_filter;
        }
        regs.SetX(0, rf);
        break;
    }
    case ProcId::ProgramBuilderSetDefaults: {
        ProgramBuilderPod b{};
        memory.Write(x0, b);
        break;
    }
    case ProcId::ProgramBuilderSetDevice: {
        ProgramBuilderPod b{};
        if (memory.Read(x0, b)) {
            b.device_vaddr = x1;
            memory.Write(x0, b);
        }
        break;
    }
    case ProcId::ProgramBuilderSetShaders: {
        ProgramBuilderPod b{};
        if (memory.Read(x0, b)) {
            b.count = static_cast<u32>((std::max)(0, NarrowS32(x1)));
            b.shaders_vaddr = x2;
            memory.Write(x0, b);
        }
        break;
    }
    case ProcId::ProgramInitializeFromBuilder: {
        ProgramBuilderPod b{};
        const bool ok = memory.Read(x1, b) && runtime.ProgramInitializeFromBuilder(x0, b, memory);
        regs.SetX(0, ok ? NVN_TRUE : NVN_FALSE);
        break;
    }
    case ProcId::EventBuilderSetDefaults: {
        EventBuilderPod b{};
        memory.Write(x0, b);
        break;
    }
    case ProcId::EventBuilderSetStorage: {
        EventBuilderPod b{};
        if (memory.Read(x0, b)) {
            b.pool_vaddr = x1;
            b.offset = static_cast<s64>(x2);
            memory.Write(x0, b);
        }
        break;
    }
    case ProcId::EventInitialize: {
        EventBuilderPod b{};
        const bool ok = memory.Read(x1, b) && runtime.EventInitialize(x0, b, memory);
        regs.SetX(0, ok ? NVN_TRUE : NVN_FALSE);
        break;
    }
    case ProcId::CommandBufferGetCommandMemoryUsed: {
        regs.SetX(0, runtime.CommandBufferGetCommandMemoryUsed(x0, memory));
        break;
    }
    case ProcId::CommandBufferGetControlMemoryUsed: {
        regs.SetX(0, runtime.CommandBufferGetControlMemoryUsed(x0, memory));
        break;
    }
    case ProcId::CommandBufferBindTextures: {
        // (cmdBuf, stage, first, count, const NVNtextureHandle* textures)
        const auto stage = static_cast<ShaderStage>(NarrowU32(x1));
        const u32 first = NarrowU32(x2);
        const s32 count = NarrowS32(x3);
        const u64 handles_ptr = x4;
        if (count > 0 && count <= 32 && handles_ptr != 0) {
            for (s32 i = 0; i < count; ++i) {
                u64 h = 0;
                if (memory.Read(handles_ptr + static_cast<u64>(i) * sizeof(u64), h)) {
                    CmdBindTexture tok{stage, first + static_cast<u32>(i), 0, 0, h, true};
                    runtime.CommandBufferPushToken(x0, tok, memory);
                }
            }
        }
        break;
    }
    case ProcId::CommandBufferBindSeparateTextures: {
        // (cmdBuf, stage, first, count, const NVNseparateTextureHandle* handles)
        const auto stage = static_cast<ShaderStage>(NarrowU32(x1));
        const u32 first = NarrowU32(x2);
        const s32 count = NarrowS32(x3);
        const u64 handles_ptr = x4;
        if (count > 0 && count <= 32 && handles_ptr != 0) {
            for (s32 i = 0; i < count; ++i) {
                u64 h = 0;
                if (memory.Read(handles_ptr + static_cast<u64>(i) * sizeof(u64), h)) {
                    CmdBindSeparateTexture tok{stage, first + static_cast<u32>(i), h};
                    runtime.CommandBufferPushToken(x0, tok, memory);
                }
            }
        }
        break;
    }
    case ProcId::CommandBufferBindSeparateSamplers: {
        // (cmdBuf, stage, first, count, const NVNseparateSamplerHandle* handles)
        const auto stage = static_cast<ShaderStage>(NarrowU32(x1));
        const u32 first = NarrowU32(x2);
        const s32 count = NarrowS32(x3);
        const u64 handles_ptr = x4;
        if (count > 0 && count <= 32 && handles_ptr != 0) {
            for (s32 i = 0; i < count; ++i) {
                u64 h = 0;
                if (memory.Read(handles_ptr + static_cast<u64>(i) * sizeof(u64), h)) {
                    CmdBindSeparateSampler tok{stage, first + static_cast<u32>(i), h};
                    runtime.CommandBufferPushToken(x0, tok, memory);
                }
            }
        }
        break;
    }
    case ProcId::CommandBufferSetViewports: {
        // (cmdBuf, first, count, const float* viewports) -- 4 floats per viewport
        const u32 first = NarrowU32(x1);
        const s32 count = NarrowS32(x2);
        const u64 vp_ptr = x3;
        if (first == 0 && count > 0 && vp_ptr != 0) {
            std::array<f32, 4> vp{};
            if (memory.ReadBytes(vp_ptr, vp.data(), sizeof(vp))) {
                CmdSetViewport tok{static_cast<s32>(vp[0]), static_cast<s32>(vp[1]),
                                   static_cast<s32>(vp[2]), static_cast<s32>(vp[3])};
                runtime.CommandBufferPushToken(x0, tok, memory);
            }
        }
        break;
    }
    case ProcId::CommandBufferSetScissors: {
        // (cmdBuf, first, count, const int* scissors) -- 4 ints per scissor
        const u32 first = NarrowU32(x1);
        const s32 count = NarrowS32(x2);
        const u64 sc_ptr = x3;
        if (first == 0 && count > 0 && sc_ptr != 0) {
            std::array<s32, 4> sc{};
            if (memory.ReadBytes(sc_ptr, sc.data(), sizeof(sc))) {
                CmdSetScissor tok{sc[0], sc[1], sc[2], sc[3]};
                runtime.CommandBufferPushToken(x0, tok, memory);
            }
        }
        break;
    }
    default: {
        runtime.RecordUnsupportedCall(TrampolineTable::ProcName(id));
        regs.SetX(0, 0);
        break;
    }
    }

    // Return cleanly to caller (AAPCS64 LR = x30).
    regs.SetPC(lr);
    return true;
}

} // namespace VideoCore::DirectNvn
