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
    {ProcId::SamplerBuilderSetLodClamp, "nvnSamplerBuilderSetLodClamp"},
    {ProcId::SamplerBuilderSetReductionFilter, "nvnSamplerBuilderSetReductionFilter"},
    {ProcId::DeviceFinalizeCommandHandle, "nvnDeviceFinalizeCommandHandle"},
    {ProcId::CommandBufferBindImages, "nvnCommandBufferBindImages"},
    {ProcId::CommandBufferBindStorageBuffers, "nvnCommandBufferBindStorageBuffers"},
    {ProcId::CommandBufferDrawElementsIndirect, "nvnCommandBufferDrawElementsIndirect"},
    {ProcId::CommandBufferSetRasterizerDiscard, "nvnCommandBufferSetRasterizerDiscard"},
    {ProcId::TextureGetStride, "nvnTextureGetStride"},
    {ProcId::CommandBufferBindCoverageModulationTable, "nvnCommandBufferBindCoverageModulationTable"},
    {ProcId::TextureViewSetDepthStencilMode, "nvnTextureViewSetDepthStencilMode"},
    {ProcId::TextureViewGetDepthStencilMode, "nvnTextureViewGetDepthStencilMode"},
    {ProcId::TextureViewGetFormat, "nvnTextureViewGetFormat"},
    {ProcId::TextureViewGetSwizzle, "nvnTextureViewGetSwizzle"},
    {ProcId::TextureGetDepthStencilMode, "nvnTextureGetDepthStencilMode"},
    {ProcId::DeviceGetImageHandle, "nvnDeviceGetImageHandle"},
    {ProcId::DeviceGetTexelFetchHandle, "nvnDeviceGetTexelFetchHandle"},
    {ProcId::DeviceGetTimestampInNanoseconds, "nvnDeviceGetTimestampInNanoseconds"},
    {ProcId::DeviceInstallDebugCallback, "nvnDeviceInstallDebugCallback"},
    {ProcId::MemoryPoolBuilderGetFlags, "nvnMemoryPoolBuilderGetFlags"},
    {ProcId::MemoryPoolBuilderGetSize, "nvnMemoryPoolBuilderGetSize"},
    {ProcId::BufferInvalidateMappedRange, "nvnBufferInvalidateMappedRange"},
    {ProcId::TextureBuilderGetFlags, "nvnTextureBuilderGetFlags"},
    {ProcId::TextureBuilderGetWidth, "nvnTextureBuilderGetWidth"},
    {ProcId::TextureBuilderGetHeight, "nvnTextureBuilderGetHeight"},
    {ProcId::TextureBuilderSetPackagedTextureData, "nvnTextureBuilderSetPackagedTextureData"},
    {ProcId::TextureGetWidth, "nvnTextureGetWidth"},
    {ProcId::TextureGetHeight, "nvnTextureGetHeight"},
    {ProcId::TextureGetDepth, "nvnTextureGetDepth"},
    {ProcId::TextureGetSwizzle, "nvnTextureGetSwizzle"},
    {ProcId::TextureGetTextureAddress, "nvnTextureGetTextureAddress"},
    {ProcId::TextureInvalidateTexels, "nvnTextureInvalidateTexels"},
    {ProcId::TextureViewSetFormat, "nvnTextureViewSetFormat"},
    {ProcId::TextureViewSetSwizzle, "nvnTextureViewSetSwizzle"},
    {ProcId::TextureViewGetLevels, "nvnTextureViewGetLevels"},
    {ProcId::TextureViewGetLayers, "nvnTextureViewGetLayers"},
    {ProcId::TextureViewGetTarget, "nvnTextureViewGetTarget"},
    {ProcId::TexturePoolRegisterImage, "nvnTexturePoolRegisterImage"},
    {ProcId::TexturePoolGetMemoryPool, "nvnTexturePoolGetMemoryPool"},
    {ProcId::TexturePoolGetMemoryOffset, "nvnTexturePoolGetMemoryOffset"},
    {ProcId::TexturePoolGetSize, "nvnTexturePoolGetSize"},
    {ProcId::EventFinalize, "nvnEventFinalize"},
    {ProcId::EventGetValue, "nvnEventGetValue"},
    {ProcId::EventSignal, "nvnEventSignal"},
    {ProcId::VertexStreamStateSetDivisor, "nvnVertexStreamStateSetDivisor"},
    {ProcId::PolygonStateGetPolygonOffsetEnables, "nvnPolygonStateGetPolygonOffsetEnables"},
    {ProcId::WindowSetNumActiveTextures, "nvnWindowSetNumActiveTextures"},
    {ProcId::WindowSetPresentInterval, "nvnWindowSetPresentInterval"},
    {ProcId::CommandBufferCallCommands, "nvnCommandBufferCallCommands"},
    {ProcId::CommandBufferBindImage, "nvnCommandBufferBindImage"},
    {ProcId::CommandBufferBindTexturesDeferred, "nvnCommandBufferBindTexturesDeferred"},
    {ProcId::CommandBufferClearBuffer, "nvnCommandBufferClearBuffer"},
    {ProcId::CommandBufferClearTexture, "nvnCommandBufferClearTexture"},
    {ProcId::CommandBufferCopyTextureToBuffer, "nvnCommandBufferCopyTextureToBuffer"},
    {ProcId::CommandBufferDispatchComputeIndirect, "nvnCommandBufferDispatchComputeIndirect"},
    {ProcId::CommandBufferDrawArraysInstanced, "nvnCommandBufferDrawArraysInstanced"},
    {ProcId::CommandBufferDrawElementsInstanced, "nvnCommandBufferDrawElementsInstanced"},
    {ProcId::CommandBufferReportCounter, "nvnCommandBufferReportCounter"},
    {ProcId::CommandBufferReportValue, "nvnCommandBufferReportValue"},
    {ProcId::CommandBufferResetCounter, "nvnCommandBufferResetCounter"},
    {ProcId::CommandBufferSetBlendColor, "nvnCommandBufferSetBlendColor"},
    {ProcId::CommandBufferSetDepthRange, "nvnCommandBufferSetDepthRange"},
    {ProcId::CommandBufferSetDepthRanges, "nvnCommandBufferSetDepthRanges"},
    {ProcId::CommandBufferSetPrimitiveRestart, "nvnCommandBufferSetPrimitiveRestart"},
    {ProcId::CommandBufferSetRenderEnable, "nvnCommandBufferSetRenderEnable"},
    {ProcId::CommandBufferSetRenderEnableConditional, "nvnCommandBufferSetRenderEnableConditional"},
    {ProcId::CommandBufferSignalEvent, "nvnCommandBufferSignalEvent"},
    {ProcId::CommandBufferWaitEvent, "nvnCommandBufferWaitEvent"},
    {ProcId::CommandBufferSetCommandMemoryCallbackEnabled, "nvnCommandBufferSetCommandMemoryCallbackEnabled"},
    {ProcId::CommandBufferSetRecordingMode, "nvnCommandBufferSetRecordingMode"},
    {ProcId::CommandBufferSetTiledCacheAction, "nvnCommandBufferSetTiledCacheAction"},
    {ProcId::CommandBufferSetTiledCacheTileSize, "nvnCommandBufferSetTiledCacheTileSize"},
    {ProcId::CommandBufferSetComputeOverlapMode, "nvnCommandBufferSetComputeOverlapMode"},
    {ProcId::CommandBufferSetComputeWorkloadPriority, "nvnCommandBufferSetComputeWorkloadPriority"},
    {ProcId::CommandBufferSetShaderScratchMemory, "nvnCommandBufferSetShaderScratchMemory"},
    {ProcId::CommandBufferSetStencilCullCriteria, "nvnCommandBufferSetStencilCullCriteria"},
    {ProcId::CommandBufferSetColorReductionEnable, "nvnCommandBufferSetColorReductionEnable"},
    {ProcId::CommandBufferSetColorReductionThresholds, "nvnCommandBufferSetColorReductionThresholds"},
    {ProcId::CommandBufferBindShadingRateImage, "nvnCommandBufferBindShadingRateImage"},
    {ProcId::CommandBufferShadingRateImagePalette, "nvnCommandBufferShadingRateImagePalette"},
    {ProcId::CommandBufferSetShadingRatePaletteMode, "nvnCommandBufferSetShadingRatePaletteMode"},
    {ProcId::CommandBufferDrawMeshTasks, "nvnCommandBufferDrawMeshTasks"},
    {ProcId::CommandBufferDrawMeshTasksIndirect, "nvnCommandBufferDrawMeshTasksIndirect"},
    {ProcId::CommandBufferPushComputeConstants, "nvnCommandBufferPushComputeConstants"},
    {ProcId::CommandBufferPushComputeConstantsDeferred, "nvnCommandBufferPushComputeConstantsDeferred"},
    {ProcId::CommandBufferPushGraphicsConstants, "nvnCommandBufferPushGraphicsConstants"},
    {ProcId::CommandBufferSetGeometryProcessingMode, "nvnCommandBufferSetGeometryProcessingMode"},
    {ProcId::CommandBufferSetDepthBounds, "nvnCommandBufferSetDepthBounds"},
    {ProcId::CommandBufferSetLineWidth, "nvnCommandBufferSetLineWidth"},
    {ProcId::CommandBufferSetSampleMask, "nvnCommandBufferSetSampleMask"},
    {ProcId::CommandBufferSetConservativeRasterMode, "nvnCommandBufferSetConservativeRasterMode"},
    {ProcId::CommandBufferSetCopyRowStride, "nvnCommandBufferSetCopyRowStride"},
    {ProcId::CommandBufferSetCopyImageStride, "nvnCommandBufferSetCopyImageStride"},
    {ProcId::TextureBuilderGetSparseTileLayout, "nvnTextureBuilderGetSparseTileLayout"},
    {ProcId::TextureReadTexels, "nvnTextureReadTexels"},
    {ProcId::ProgramSetShadersExt, "nvnProgramSetShadersExt"},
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

namespace {

enum class CallLock {
    None,         // only guest memory of the caller, or the runtime has its own locks for it
    ReadTables,   // looks objects up, or records into the caller's command buffer
    ChangeTables, // adds, removes or changes buffers and command buffers, which a replay never uses,
                  // or command lists, which a replay holds on to
    Calls,        // work for the queues, in order
    All,          // the replay stops for these
};

/// The locks a call needs. Calls not listed take all of them.
constexpr CallLock LockFor(ProcId id) {
    switch (id) {
    case ProcId::BufferBuilderSetDefaults:
    case ProcId::BufferBuilderSetDevice:
    case ProcId::BufferBuilderSetStorage:
    case ProcId::BufferSetDebugLabel:
    case ProcId::BlendStateSetDefaults:
    case ProcId::BlendStateSetBlendTarget:
    case ProcId::BlendStateSetBlendFunc:
    case ProcId::BlendStateSetBlendEquation:
    case ProcId::ColorStateSetDefaults:
    case ProcId::ColorStateSetBlendEnable:
    case ProcId::ColorStateSetLogicOp:
    case ProcId::ChannelMaskStateSetDefaults:
    case ProcId::ChannelMaskStateSetChannelMask:
    case ProcId::MultisampleStateSetDefaults:
    case ProcId::MultisampleStateSetMultisampleEnable:
    case ProcId::MultisampleStateSetSamples:
    case ProcId::MultisampleStateSetAlphaToCoverageEnable:
    case ProcId::DepthStencilStateSetDefaults:
    case ProcId::DepthStencilStateSetDepthTestEnable:
    case ProcId::DepthStencilStateSetDepthWriteEnable:
    case ProcId::DepthStencilStateSetDepthFunc:
    case ProcId::DepthStencilStateSetStencilTestEnable:
    case ProcId::DepthStencilStateSetStencilFunc:
    case ProcId::DepthStencilStateSetStencilOp:
    case ProcId::PolygonStateSetDefaults:
    case ProcId::PolygonStateSetCullFace:
    case ProcId::PolygonStateSetFrontFace:
    case ProcId::PolygonStateSetPolygonMode:
    case ProcId::PolygonStateSetPolygonOffsetEnables:
    case ProcId::VertexAttribStateSetDefaults:
    case ProcId::VertexAttribStateSetFormat:
    case ProcId::VertexAttribStateSetStreamIndex:
    case ProcId::VertexStreamStateSetDefaults:
    case ProcId::VertexStreamStateSetStride:
    case ProcId::VertexStreamStateSetDivisor:
    case ProcId::TextureViewSetDefaults:
    case ProcId::TextureViewSetFormat:
    case ProcId::TextureViewSetLevels:
    case ProcId::TextureViewSetLayers:
    case ProcId::TextureViewSetTarget:
    case ProcId::CommandBufferResetCounter:
    case ProcId::CommandBufferSetRecordingMode:
    case ProcId::CommandBufferSetPointSize:
    case ProcId::CommandBufferSetTiledCacheAction:
    case ProcId::CommandBufferSetTiledCacheTileSize:
    case ProcId::CommandBufferSetComputeOverlapMode:
    case ProcId::CommandBufferSetConservativeRasterEnable:
    case ProcId::CommandBufferBindShadingRateImage:
    case ProcId::CommandBufferShadingRateImagePalette:
    case ProcId::CommandBufferSetMemoryCallback:
    case ProcId::CommandBufferSetMemoryCallbackData:
    case ProcId::CommandBufferSetStencilRef:
    case ProcId::CommandBufferSetStencilMask:
    case ProcId::CommandBufferSetStencilValueMask:
    case ProcId::CommandBufferSetPolygonOffsetClamp:
    case ProcId::CommandBufferSetDepthClamp:
    case ProcId::CommandBufferSetDepthBounds:
    case ProcId::CommandBufferSetLineWidth:
    case ProcId::DeviceBuilderSetDefaults:
    case ProcId::DeviceBuilderSetFlags:
    case ProcId::DeviceGetSeparateTextureHandle:
    case ProcId::DeviceGetSeparateSamplerHandle:
    case ProcId::QueueBuilderSetDefaults:
    case ProcId::QueueBuilderSetDevice:
    case ProcId::QueueBuilderSetFlags:
    case ProcId::QueueBuilderSetCommandMemorySize:
    case ProcId::QueueBuilderSetControlMemorySize:
    case ProcId::QueueBuilderSetComputeMemorySize:
    case ProcId::QueueBuilderSetCommandFlushThreshold:
    case ProcId::QueueSetDebugLabel:
    case ProcId::MemoryPoolBuilderSetDefaults:
    case ProcId::MemoryPoolBuilderSetDevice:
    case ProcId::MemoryPoolBuilderSetStorage:
    case ProcId::MemoryPoolBuilderSetFlags:
    case ProcId::MemoryPoolSetDebugLabel:
    case ProcId::TextureBuilderSetDefaults:
    case ProcId::TextureBuilderSetDevice:
    case ProcId::TextureBuilderSetTarget:
    case ProcId::TextureBuilderSetFormat:
    case ProcId::TextureBuilderSetSize2D:
    case ProcId::TextureBuilderSetSize3D:
    case ProcId::TextureBuilderSetLevels:
    case ProcId::TextureBuilderSetFlags:
    case ProcId::TextureBuilderSetSwizzle:
    case ProcId::TextureBuilderSetDepthStencilMode:
    case ProcId::TextureBuilderSetSamples:
    case ProcId::TextureBuilderSetPackagedTextureLayout:
    case ProcId::TextureBuilderSetStorage:
    case ProcId::TextureBuilderGetStorageSize:
    case ProcId::TextureBuilderGetStorageAlignment:
    case ProcId::TextureBuilderGetZCullStorageSize:
    case ProcId::TextureSetDebugLabel:
    case ProcId::SamplerBuilderSetDefaults:
    case ProcId::SamplerBuilderSetDevice:
    case ProcId::SamplerBuilderSetMinMagFilter:
    case ProcId::SamplerBuilderSetWrapMode:
    case ProcId::SamplerBuilderSetMaxAnisotropy:
    case ProcId::SamplerBuilderSetLodBias:
    case ProcId::SamplerBuilderSetCompare:
    case ProcId::TexturePoolSetDebugLabel:
    case ProcId::SamplerPoolSetDebugLabel:
    case ProcId::WindowBuilderSetDefaults:
    case ProcId::WindowBuilderSetDevice:
    case ProcId::WindowBuilderSetNativeWindow:
    case ProcId::WindowBuilderSetTextures:
    case ProcId::WindowBuilderSetPresentInterval:
    case ProcId::WindowBuilderSetNumActiveTextures:
    case ProcId::WindowSetDebugLabel:
    case ProcId::ProgramSetDebugLabel:
    case ProcId::QueueBuilderGetQueueMemorySize:
    case ProcId::QueueBuilderSetQueueMemory:
    case ProcId::QueueBuilderSetPrimaryQueue:
    case ProcId::TextureBuilderSetWidth:
    case ProcId::TextureBuilderSetHeight:
    case ProcId::TextureBuilderSetDepth:
    case ProcId::TextureBuilderSetStride:
    case ProcId::TextureBuilderGetStorageClass:
    case ProcId::SamplerBuilderSetBorderColor:
    case ProcId::ProgramBuilderSetDefaults:
    case ProcId::ProgramBuilderSetDevice:
    case ProcId::ProgramBuilderSetShaders:
    case ProcId::EventBuilderSetDefaults:
    case ProcId::EventBuilderSetStorage:
    case ProcId::SamplerBuilderSetLodClamp:
    case ProcId::SamplerBuilderSetReductionFilter:
    case ProcId::TextureViewSetDepthStencilMode:
    case ProcId::TextureViewGetDepthStencilMode:
    case ProcId::TextureViewGetFormat:
    case ProcId::TextureViewGetSwizzle:
    case ProcId::DeviceGetImageHandle:
    case ProcId::DeviceGetTexelFetchHandle:
    case ProcId::MemoryPoolBuilderGetFlags:
    case ProcId::MemoryPoolBuilderGetSize:
    case ProcId::TextureBuilderGetFlags:
    case ProcId::TextureBuilderGetWidth:
    case ProcId::TextureBuilderGetHeight:
    case ProcId::TextureBuilderSetPackagedTextureData:
    case ProcId::TextureViewSetSwizzle:
    case ProcId::TextureViewGetLevels:
    case ProcId::TextureViewGetLayers:
    case ProcId::TextureViewGetTarget:
    case ProcId::PolygonStateGetPolygonOffsetEnables:
    // Not implemented: only counted, under a lock of its own.
    case ProcId::CommandBufferBindCoverageModulationTable:
    case ProcId::CommandBufferPushComputeConstantsDeferred:
    case ProcId::CommandBufferPushGraphicsConstants:
    case ProcId::CommandBufferSetGeometryProcessingMode:
    case ProcId::CommandBufferSetSampleMask:
    case ProcId::CommandBufferSetConservativeRasterMode:
    case ProcId::CommandBufferSetCopyRowStride:
    case ProcId::CommandBufferSetCopyImageStride:
    case ProcId::TextureBuilderGetSparseTileLayout:
    case ProcId::TextureReadTexels:
    case ProcId::MemoryPoolFlushMappedRange: // the runtime locks the pool
    case ProcId::MemoryPoolInvalidateMappedRange:
    case ProcId::SyncWait: // may take long, and another thread may have to end the wait
    case ProcId::EventSignal:
    case ProcId::EventGetValue:
    case ProcId::DeviceGetTimestampInNanoseconds: // reads the game's own memory
        return CallLock::None;
    case ProcId::DeviceGetTextureHandle:
    case ProcId::MemoryPoolMap:
    case ProcId::MemoryPoolGetBufferAddress:
    case ProcId::MemoryPoolGetSize:
    case ProcId::MemoryPoolGetFlags:
    case ProcId::BufferGetAddress:
    case ProcId::BufferGetSize:
    case ProcId::BufferMap:
    case ProcId::BufferFlushMappedRange:
    case ProcId::CommandBufferBeginRecording:
    case ProcId::CommandBufferGetCommandMemoryUsed:
    case ProcId::CommandBufferGetControlMemoryUsed:
    case ProcId::CommandBufferCallCommands:
    case ProcId::CommandBufferBindImage:
    case ProcId::CommandBufferBindImages:
    case ProcId::CommandBufferSetRasterizerDiscard:
    case ProcId::CommandBufferClearBuffer:
    case ProcId::CommandBufferClearTexture:
    case ProcId::CommandBufferClearColor:
    case ProcId::CommandBufferClearDepthStencil:
    case ProcId::CommandBufferCopyTextureToBuffer:
    case ProcId::CommandBufferCopyBufferToTexture:
    case ProcId::CommandBufferCopyTextureToTexture:
    case ProcId::CommandBufferCopyBufferToBuffer:
    case ProcId::CommandBufferDispatchCompute:
    case ProcId::CommandBufferDispatchComputeIndirect:
    case ProcId::CommandBufferDrawMeshTasks:
    case ProcId::CommandBufferDrawMeshTasksIndirect:
    case ProcId::CommandBufferDrawArrays:
    case ProcId::CommandBufferDrawArraysInstanced:
    case ProcId::CommandBufferDrawElements:
    case ProcId::CommandBufferDrawElementsBaseVertex:
    case ProcId::CommandBufferDrawElementsInstanced:
    case ProcId::CommandBufferDrawElementsIndirect:
    case ProcId::CommandBufferReportCounter:
    case ProcId::CommandBufferReportValue:
    case ProcId::CommandBufferSetBlendColor:
    case ProcId::CommandBufferSetDepthRange:
    case ProcId::CommandBufferSetPrimitiveRestart:
    case ProcId::CommandBufferSetRenderEnable:
    case ProcId::CommandBufferSetRenderEnableConditional:
    case ProcId::CommandBufferSetRenderTargets:
    case ProcId::CommandBufferSetViewport:
    case ProcId::CommandBufferSetViewports:
    case ProcId::CommandBufferSetScissor:
    case ProcId::CommandBufferSetScissors:
    case ProcId::CommandBufferSetTexturePool:
    case ProcId::CommandBufferSetSamplerPool:
    case ProcId::CommandBufferBindProgram:
    case ProcId::CommandBufferBindVertexAttribState:
    case ProcId::CommandBufferBindVertexStreamState:
    case ProcId::CommandBufferBindVertexBuffer:
    case ProcId::CommandBufferBindVertexBuffers:
    case ProcId::CommandBufferBindUniformBuffer:
    case ProcId::CommandBufferBindUniformBuffers:
    case ProcId::CommandBufferBindStorageBuffer:
    case ProcId::CommandBufferBindStorageBuffers:
    case ProcId::CommandBufferBindTexture:
    case ProcId::CommandBufferBindTextures:
    case ProcId::CommandBufferBindTexturesDeferred:
    case ProcId::CommandBufferBindSeparateTexture:
    case ProcId::CommandBufferBindSeparateSampler:
    case ProcId::CommandBufferBindBlendState:
    case ProcId::CommandBufferBindColorState:
    case ProcId::CommandBufferBindChannelMaskState:
    case ProcId::CommandBufferBindMultisampleState:
    case ProcId::CommandBufferBindDepthStencilState:
    case ProcId::CommandBufferBindPolygonState:
    case ProcId::CommandBufferPushComputeConstants:
    case ProcId::CommandBufferUpdateUniformBuffer:
    case ProcId::CommandBufferBarrier:
    case ProcId::DeviceGetInteger:
    case ProcId::BufferGetMemoryPool:
    case ProcId::BufferGetMemoryOffset:
    case ProcId::TextureGetStorageSize:
    case ProcId::TextureGetMemoryPool:
    case ProcId::TextureGetMemoryOffset:
    case ProcId::TextureGetTarget:
    case ProcId::TextureGetFlags:
    case ProcId::TextureGetFormat:
    case ProcId::TextureGetLevels:
    case ProcId::TextureGetSamples:
    case ProcId::TextureGetZCullStorageSize:
    case ProcId::WindowGetPresentInterval:
    case ProcId::CommandBufferIsRecording:
    case ProcId::SamplerGetMinMagFilter:
    case ProcId::SamplerGetWrapMode:
    case ProcId::SamplerGetLodClamp:
    case ProcId::SamplerGetLodBias:
    case ProcId::SamplerGetCompare:
    case ProcId::SamplerGetBorderColor:
    case ProcId::SamplerGetMaxAnisotropy:
    case ProcId::SamplerGetReductionFilter:
    case ProcId::CommandBufferBindSeparateTextures:
    case ProcId::CommandBufferBindSeparateSamplers:
    case ProcId::TextureGetStride:
    case ProcId::TextureGetDepthStencilMode:
    case ProcId::TextureGetWidth:
    case ProcId::TextureGetHeight:
    case ProcId::TextureGetDepth:
    case ProcId::TextureGetSwizzle:
    case ProcId::TextureGetTextureAddress:
    case ProcId::TexturePoolGetMemoryPool:
    case ProcId::TexturePoolGetMemoryOffset:
    case ProcId::TexturePoolGetSize:
    case ProcId::CommandBufferSetDepthRanges:
    case ProcId::CommandBufferSetCommandMemoryCallbackEnabled:
    case ProcId::CommandBufferSetComputeWorkloadPriority:
    case ProcId::CommandBufferSetShaderScratchMemory:
    case ProcId::CommandBufferSetStencilCullCriteria:
    case ProcId::CommandBufferSetColorReductionEnable:
    case ProcId::CommandBufferSetColorReductionThresholds:
    case ProcId::CommandBufferSetShadingRatePaletteMode:
    case ProcId::CommandBufferSignalEvent:
    case ProcId::CommandBufferWaitEvent:
        return CallLock::ReadTables;
    case ProcId::BufferInitialize:
    case ProcId::BufferFinalize:
    case ProcId::CommandBufferInitialize:
    case ProcId::CommandBufferFinalize:
    case ProcId::CommandBufferEndRecording:
    case ProcId::CommandBufferAddCommandMemory:
    case ProcId::CommandBufferAddControlMemory:
        return CallLock::ChangeTables;
    case ProcId::QueueSubmitCommands:
    case ProcId::QueueFlush:
    case ProcId::QueueFinish:
    case ProcId::QueueFenceSync:
    case ProcId::QueuePresentTexture:
        return CallLock::Calls;
    default: // also BufferInvalidateMappedRange: it may have to stop the replay itself
        return CallLock::All;
    }
}

} // namespace

GuestAbiDispatcher::GuestAbiDispatcher(TrampolineTable& table) : m_table{table} {}

bool GuestAbiDispatcher::DispatchAtPC(u64 pc, GuestRegisters& regs, GuestMemoryView& memory,
                                      DirectNvnRuntime& runtime) {
    if (m_table.ContainsDiagTrap(pc)) {
        std::shared_lock lock{m_tables}; // names are added under it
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
    std::unique_lock calls{m_calls, std::defer_lock};
    std::unique_lock change{m_tables, std::defer_lock};
    std::shared_lock read{m_tables, std::defer_lock};
    std::optional<DirectNvnRuntime::ReplayOwner> owner;
    switch (LockFor(id)) {
    case CallLock::None:
        break;
    case CallLock::ReadTables:
        read.lock();
        break;
    case CallLock::ChangeTables:
        change.lock();
        break;
    case CallLock::Calls:
        calls.lock();
        break;
    case CallLock::All:
        calls.lock();
        owner.emplace(runtime, memory); // waits for the replay before others have to wait for us
        change.lock();
        break;
    }
    return Handle(id, regs, memory, runtime);
}

bool GuestAbiDispatcher::Handle(ProcId id, GuestRegisters& regs, GuestMemoryView& memory,
                                DirectNvnRuntime& runtime) {
    const u64 x0 = regs.GetX(0);
    const u64 x1 = regs.GetX(1);
    const u64 x2 = regs.GetX(2);
    const u64 x3 = regs.GetX(3);
    const u64 x4 = regs.GetX(4);
    const u64 x5 = regs.GetX(5);
    const u64 lr = regs.GetX(30);

    if (m_call_trace && id != ProcId::DeviceGetProcAddress &&
        runtime.Stats().direct_presents >= m_trace_after_presents) {
        LOG_INFO(Render_Vulkan,
                 "DirectNVN [TRACE]: {} (x0={:#x}, x1={:#x}, x2={:#x}, x3={:#x}, lr={:#x})",
                 TrampolineTable::ProcName(id), x0, x1, x2, x3, lr);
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
        if (m_call_trace) {
            LOG_INFO(Render_Vulkan, "DirectNVN [TRACE] DeviceInitialize result={}", ok);
        }
        break;
    }
    case ProcId::DeviceFinalize: {
        runtime.DeviceFinalize(x0, memory);
        break;
    }
    case ProcId::DeviceGetInteger: {
        s32 value = 0;
        const bool ok = runtime.DeviceGetInteger(x0, NarrowU32(x1), value, memory);
        const bool written = ok && memory.Write(x2, value);
        if (m_call_trace) {
            LOG_INFO(Render_Vulkan, "DirectNVN [TRACE] DeviceGetInteger pname={} ok={} written={} value={}", x1, ok, written, value);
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
        // The part of a BNTX texture record from its layout word on: log2 block height, 6 words,
        // size, alignment, swizzle, dimension.
        TextureBuilderPod b{};
        std::array<u32, 8> words{};
        if (memory.Read(x0, b) && memory.Read(x1, words)) {
            b.packaged_block_height_log2 = words[0] & 7U;
            b.packaged_size = words[7];
            memory.Write(x0, b);
        }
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
            v.min_level = static_cast<u8>(x1);
            v.num_levels = static_cast<u8>(x2);
            v.flags |= ViewHasLevels;
            memory.Write(x0, v);
        }
        break;
    }
    case ProcId::TextureViewSetLayers: {
        TextureViewPod v{};
        if (memory.Read(x0, v)) {
            v.min_layer = static_cast<u16>(x1);
            v.num_layers = static_cast<u16>(x2);
            v.flags |= ViewHasLayers;
            memory.Write(x0, v);
        }
        break;
    }
    case ProcId::TextureViewSetFormat: {
        TextureViewPod v{};
        if (memory.Read(x0, v)) {
            v.format = static_cast<u16>(x1);
            v.flags |= ViewHasFormat;
            memory.Write(x0, v);
        }
        break;
    }
    case ProcId::TextureViewSetSwizzle: {
        TextureViewPod v{};
        if (memory.Read(x0, v)) {
            v.swizzle = {static_cast<u8>(x1), static_cast<u8>(x2), static_cast<u8>(x3),
                         static_cast<u8>(x4)};
            v.flags |= ViewHasSwizzle;
            memory.Write(x0, v);
        }
        break;
    }
    case ProcId::TextureViewSetDepthStencilMode: {
        TextureViewPod v{};
        if (memory.Read(x0, v)) {
            v.depth_stencil_mode = static_cast<u8>(x1);
            v.flags |= ViewHasDepthStencilMode;
            memory.Write(x0, v);
        }
        break;
    }
    case ProcId::TextureViewGetFormat:
    case ProcId::TextureViewGetDepthStencilMode: {
        TextureViewPod v{};
        const bool format = id == ProcId::TextureViewGetFormat;
        const bool set = memory.Read(x0, v) &&
                         (v.flags & (format ? ViewHasFormat : ViewHasDepthStencilMode)) != 0;
        if (set) {
            memory.Write(x1, format ? u32{v.format} : u32{v.depth_stencil_mode});
        }
        regs.SetX(0, set ? NVN_TRUE : NVN_FALSE);
        break;
    }
    case ProcId::TextureViewGetSwizzle: {
        TextureViewPod v{};
        const bool set = memory.Read(x0, v) && (v.flags & ViewHasSwizzle) != 0;
        if (set) {
            const std::array<u64, 4> out{x1, x2, x3, x4};
            for (std::size_t i = 0; i < out.size(); ++i) {
                memory.Write(out[i], u32{v.swizzle[i]});
            }
        }
        regs.SetX(0, set ? NVN_TRUE : NVN_FALSE);
        break;
    }
    case ProcId::TextureViewGetLevels:
    case ProcId::TextureViewGetLayers:
    case ProcId::TextureViewGetTarget: {
        // (view, out...) -> whether the guest set the field
        TextureViewPod v{};
        const u32 flag = id == ProcId::TextureViewGetLevels   ? ViewHasLevels
                         : id == ProcId::TextureViewGetLayers ? ViewHasLayers
                                                              : ViewHasTarget;
        const bool set = memory.Read(x0, v) && (v.flags & flag) != 0;
        if (set && id == ProcId::TextureViewGetTarget) {
            memory.Write(x1, static_cast<u32>(v.target));
        } else if (set) {
            const bool levels = id == ProcId::TextureViewGetLevels;
            memory.Write(x1, levels ? u32{v.min_level} : u32{v.min_layer});
            memory.Write(x2, levels ? u32{v.num_levels} : u32{v.num_layers});
        }
        regs.SetX(0, set ? NVN_TRUE : NVN_FALSE);
        break;
    }
    case ProcId::TextureBuilderSetPackagedTextureData: {
        TextureBuilderPod b{};
        if (memory.Read(x0, b)) {
            b.packaged_data_vaddr = x1;
            memory.Write(x0, b);
        }
        break;
    }
    case ProcId::TextureBuilderGetFlags:
    case ProcId::TextureBuilderGetWidth:
    case ProcId::TextureBuilderGetHeight: {
        TextureBuilderPod b{};
        memory.Read(x0, b);
        regs.SetX(0, id == ProcId::TextureBuilderGetFlags   ? b.flags
                     : id == ProcId::TextureBuilderGetWidth ? b.width
                                                            : b.height);
        break;
    }
    case ProcId::TextureGetWidth:
    case ProcId::TextureGetHeight:
    case ProcId::TextureGetDepth:
    case ProcId::TextureGetTextureAddress: {
        const auto info = runtime.TextureGetInfo(x0, memory).value_or(DirectNvnRuntime::TextureInfo{});
        regs.SetX(0, id == ProcId::TextureGetWidth    ? info.width
                     : id == ProcId::TextureGetHeight ? info.height
                     : id == ProcId::TextureGetDepth  ? info.depth
                                                      : info.gpu_address);
        break;
    }
    case ProcId::TextureGetStride: {
        const auto info = runtime.TextureGetInfo(x0, memory);
        regs.SetX(0, info ? info->stride : 0U);
        break;
    }
    case ProcId::TextureGetDepthStencilMode: {
        const auto info = runtime.TextureGetInfo(x0, memory);
        regs.SetX(0, info ? info->depth_stencil_mode : 0U);
        break;
    }
    case ProcId::TextureGetSwizzle: {
        // (texture, r*, g*, b*, a*)
        if (const auto info = runtime.TextureGetInfo(x0, memory)) {
            const std::array<u64, 4> out{x1, x2, x3, x4};
            for (std::size_t i = 0; i < out.size(); ++i) {
                if (out[i] != 0) {
                    memory.Write(out[i], static_cast<u32>(info->swizzle[i]));
                }
            }
        }
        break;
    }
    case ProcId::DeviceGetImageHandle:
    case ProcId::DeviceGetTexelFetchHandle: {
        regs.SetX(0, NarrowU32(x1));
        break;
    }
    case ProcId::DeviceGetTimestampInNanoseconds: {
        // (device, const NVNcounterData*); reports already store nanoseconds
        u64 timestamp = 0;
        memory.Read(x1 + sizeof(u64), timestamp);
        regs.SetX(0, timestamp);
        break;
    }
    case ProcId::MemoryPoolBuilderGetFlags:
    case ProcId::MemoryPoolBuilderGetSize: {
        MemoryPoolBuilderPod b{};
        memory.Read(x0, b);
        regs.SetX(0, id == ProcId::MemoryPoolBuilderGetFlags ? b.flags : b.size);
        break;
    }
    case ProcId::BufferInvalidateMappedRange: {
        runtime.BufferInvalidateMappedRange(x0, static_cast<s64>(x1), x2, memory);
        break;
    }
    case ProcId::TexturePoolGetMemoryPool:
    case ProcId::TexturePoolGetMemoryOffset:
    case ProcId::TexturePoolGetSize: {
        const auto info = runtime.TexturePoolGetInfo(x0, memory);
        regs.SetX(0, id == ProcId::TexturePoolGetMemoryPool     ? info.mem_pool_vaddr
                     : id == ProcId::TexturePoolGetMemoryOffset ? static_cast<u64>(info.offset)
                                                                : info.num_descriptors);
        break;
    }
    case ProcId::EventFinalize: {
        runtime.EventFinalize(x0, memory);
        break;
    }
    case ProcId::EventGetValue: {
        u32 value = 0;
        if (const u64 vaddr = runtime.EventGetStorage(x0, memory)) {
            memory.Read(vaddr, value);
        }
        regs.SetX(0, value);
        break;
    }
    case ProcId::EventSignal: {
        // (event, signalMode, value)
        runtime.EventSignal(x0, NarrowU32(x2), memory);
        break;
    }
    case ProcId::VertexStreamStateSetDivisor: {
        VertexStreamStatePod s{};
        if (memory.Read(x0, s)) {
            s.divisor = NarrowU32(x1);
            memory.Write(x0, s);
        }
        break;
    }
    case ProcId::PolygonStateGetPolygonOffsetEnables: {
        PolygonStatePod s{};
        memory.Read(x0, s);
        regs.SetX(0, s.offset_enables);
        break;
    }
    case ProcId::WindowSetNumActiveTextures: {
        runtime.WindowSetNumActiveTextures(x0, NarrowS32(x1), memory);
        break;
    }
    case ProcId::WindowSetPresentInterval: {
        runtime.WindowSetPresentInterval(x0, NarrowS32(x1), memory);
        break;
    }
    case ProcId::TextureViewSetTarget: {
        TextureViewPod v{};
        if (memory.Read(x0, v)) {
            v.target = static_cast<u8>(x1);
            v.flags |= ViewHasTarget;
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
    case ProcId::SamplerBuilderSetLodClamp: {
        SamplerBuilderPod b{};
        if (memory.Read(x0, b)) {
            b.min_lod = regs.GetF32(0);
            b.max_lod = regs.GetF32(1);
            memory.Write(x0, b);
        }
        break;
    }
    case ProcId::SamplerBuilderSetReductionFilter: {
        SamplerBuilderPod b{};
        if (memory.Read(x0, b)) {
            b.reduction_filter = static_cast<u8>(NarrowU32(x1));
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
    case ProcId::TexturePoolRegisterImage:
    case ProcId::TexturePoolRegisterTexture: {
        // (pool, id, texture, view)
        TextureViewPod view{};
        if (x3 != 0) {
            memory.Read(x3, view);
        }
        runtime.TexturePoolRegisterTexture(x0, NarrowS32(x1), x2, memory, view);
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
    case ProcId::ProgramSetShadersExt:
    case ProcId::ProgramSetShaders: {
        // The Ext records append one pointer to NVNshaderData.
        const u64 stride = sizeof(ShaderDataGuest) +
                           (id == ProcId::ProgramSetShadersExt ? sizeof(u64) : 0);
        const s32 count = NarrowS32(x1);
        std::vector<ShaderDataGuest> stages;
        if (count > 0 && count <= 6) {
            stages.resize(static_cast<std::size_t>(count));
            for (std::size_t i = 0; i < stages.size(); ++i) {
                memory.Read(x2 + i * stride, stages[i]);
            }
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
    case ProcId::CommandBufferCallCommands: {
        // (cmdBuf, count, const NVNcommandHandle* handles)
        CmdCallCommands tok{};
        const s32 count = NarrowS32(x1);
        if (count > 0 && count <= 4096 && x2 != 0) {
            tok.handles.resize(static_cast<std::size_t>(count));
            if (memory.ReadBytes(x2, tok.handles.data(), tok.handles.size() * sizeof(u64))) {
                runtime.CommandBufferPushToken(x0, std::move(tok), memory);
            }
        }
        break;
    }
    case ProcId::CommandBufferBindImage: {
        CmdBindImage tok{static_cast<ShaderStage>(NarrowU32(x1)), NarrowU32(x2), x3};
        runtime.CommandBufferPushToken(x0, tok, memory);
        break;
    }
    case ProcId::CommandBufferBindImages: {
        // (cmdBuf, stage, first, count, const NVNimageHandle* handles)
        const u32 count = std::min(NarrowU32(x3), 64U);
        for (u32 i = 0; i < count; ++i) {
            CmdBindImage tok{static_cast<ShaderStage>(NarrowU32(x1)), NarrowU32(x2) + i, 0};
            if (memory.Read(x4 + i * sizeof(u64), tok.handle)) {
                runtime.CommandBufferPushToken(x0, tok, memory);
            }
        }
        break;
    }
    case ProcId::CommandBufferDrawElementsIndirect: {
        // (cmdBuf, mode, type, indexBuffer, indirectBuffer)
        CmdDrawElements tok{};
        tok.mode = static_cast<DrawPrimitive>(NarrowU32(x1));
        tok.index_type = static_cast<IndexType>(NarrowU32(x2));
        tok.index_buffer = x3;
        tok.indirect = x4;
        runtime.CommandBufferPushToken(x0, tok, memory);
        break;
    }
    case ProcId::CommandBufferSetRasterizerDiscard: {
        runtime.CommandBufferPushToken(x0, CmdSetRasterizerDiscard{NarrowBool(x1)}, memory);
        break;
    }
    case ProcId::DeviceFinalizeCommandHandle: {
        runtime.FinalizeCommandHandle(x1);
        break;
    }
    case ProcId::CommandBufferClearBuffer: {
        runtime.CommandBufferPushToken(x0, CmdClearBuffer{x1, x2, NarrowU32(x3)}, memory);
        break;
    }
    case ProcId::CommandBufferClearTexture: {
        // (cmdBuf, texture*, view*, region*, const float color[4], mask)
        CmdClearTexture tok{};
        tok.texture_id = runtime.ResolveTextureId(x1, memory).value_or(0);
        if (x2 != 0) {
            memory.Read(x2, tok.view);
        }
        if (x4 != 0) {
            memory.ReadBytes(x4, tok.color.data(), sizeof(tok.color));
        }
        runtime.CommandBufferPushToken(x0, tok, memory);
        break;
    }
    case ProcId::CommandBufferCopyTextureToBuffer: {
        // (cmdBuf, srcTexture*, srcView*, srcRegion*, dstBufferAddr, flags)
        CmdCopyTextureToBuffer tok{};
        tok.src_texture_id = runtime.ResolveTextureId(x1, memory).value_or(0);
        if (x2 != 0) {
            memory.Read(x2, tok.src_view);
        }
        if (x3 != 0) {
            memory.Read(x3, tok.region);
        }
        tok.dst_address = x4;
        runtime.CommandBufferPushToken(x0, tok, memory);
        break;
    }
    case ProcId::CommandBufferDispatchComputeIndirect: {
        runtime.CommandBufferPushToken(x0, CmdDispatchCompute{1, 1, 1, x1}, memory);
        break;
    }
    case ProcId::CommandBufferDrawMeshTasks:
        // (cmdBuf, first, count)
        runtime.CommandBufferPushToken(x0, CmdDrawMeshTasks{NarrowU32(x1), NarrowU32(x2)}, memory);
        break;
    case ProcId::CommandBufferDrawMeshTasksIndirect:
        // (cmdBuf, buffer): u32 count, u32 first
        runtime.CommandBufferPushToken(x0, CmdDrawMeshTasks{0, 0, x1}, memory);
        break;
    case ProcId::CommandBufferSetDepthBounds:
        // (cmdBuf, enable, near, far); the whole range is the same as no test
        if (NarrowU32(x1) != 0 && (regs.GetF32(0) > 0.0f || regs.GetF32(1) < 1.0f)) {
            runtime.RecordUnsupportedCall("nvnCommandBufferSetDepthBounds");
        }
        break;
    case ProcId::CommandBufferSetLineWidth:
        if (regs.GetF32(0) != 1.0f) {
            runtime.RecordUnsupportedCall("nvnCommandBufferSetLineWidth");
        }
        break;
    case ProcId::CommandBufferDrawArraysInstanced: {
        // (cmdBuf, mode, first, count, baseInstance, instanceCount)
        runtime.CommandBufferPushToken(
            x0,
            CmdDrawArrays{static_cast<DrawPrimitive>(NarrowU32(x1)), NarrowS32(x2), NarrowS32(x3),
                          NarrowS32(x4), NarrowS32(x5)},
            memory);
        break;
    }
    case ProcId::CommandBufferDrawElementsInstanced: {
        // (cmdBuf, mode, type, count, indexBuffer, baseVertex, baseInstance, instanceCount)
        runtime.CommandBufferPushToken(
            x0,
            CmdDrawElements{static_cast<DrawPrimitive>(NarrowU32(x1)),
                            static_cast<IndexType>(NarrowU32(x2)), NarrowS32(x3), x4,
                            NarrowS32(x5), NarrowS32(regs.GetX(6)), NarrowS32(regs.GetX(7))},
            memory);
        break;
    }
    case ProcId::CommandBufferReportCounter: {
        // (cmdBuf, counter, bufferAddr). Counters 0 and 0x10 are timestamps (bottom and top of pipe).
        const u32 counter = NarrowU32(x1);
        runtime.CommandBufferPushToken(
            x0, CmdWriteMemory{x2, 0, 0, true, counter == 0 || counter == 0x10}, memory);
        break;
    }
    case ProcId::CommandBufferReportValue: {
        // (cmdBuf, value, bufferAddr)
        runtime.CommandBufferPushToken(x0, CmdWriteMemory{x2, 0, NarrowU32(x1), false}, memory);
        break;
    }
    case ProcId::CommandBufferSignalEvent: {
        // (cmdBuf, event*, signalMode, signalLocation, flags, value)
        if (const u64 vaddr = runtime.EventGetStorage(x1, memory)) {
            runtime.CommandBufferPushToken(x0, CmdWriteMemory{0, vaddr, NarrowU32(x5), false},
                                           memory);
        }
        break;
    }
    case ProcId::CommandBufferSetBlendColor: {
        CmdSetBlendColor tok{};
        if (x1 != 0 && memory.ReadBytes(x1, tok.color.data(), sizeof(tok.color))) {
            runtime.CommandBufferPushToken(x0, tok, memory);
        }
        break;
    }
    case ProcId::CommandBufferSetDepthRange: {
        runtime.CommandBufferPushToken(x0, CmdSetDepthRange{regs.GetF32(0), regs.GetF32(1)},
                                       memory);
        break;
    }
    case ProcId::CommandBufferSetDepthRanges: {
        // (cmdBuf, first, count, const float* ranges); one viewport is replayed
        CmdSetDepthRange tok{};
        if (x1 == 0 && x3 != 0 && memory.Read(x3, tok)) {
            runtime.CommandBufferPushToken(x0, tok, memory);
        }
        break;
    }
    case ProcId::CommandBufferSetPrimitiveRestart: {
        runtime.CommandBufferPushToken(x0, CmdSetPrimitiveRestart{NarrowBool(x1)}, memory);
        break;
    }
    case ProcId::CommandBufferSetRenderEnable: {
        runtime.CommandBufferPushToken(x0, CmdSetRenderEnable{NarrowBool(x1)}, memory);
        break;
    }
    case ProcId::CommandBufferSetRenderEnableConditional: {
        // (cmdBuf, mode, bufferAddr), mode 0 = if equal, 1 = if not equal
        runtime.CommandBufferPushToken(x0, CmdSetRenderEnableConditional{x2, NarrowU32(x1) == 0},
                                       memory);
        break;
    }
    case ProcId::CommandBufferWaitEvent: {
        // (cmdBuf, event*, waitMode, value); mode 0 waits for an equal value
        if (const u64 vaddr = runtime.EventGetStorage(x1, memory)) {
            runtime.CommandBufferPushToken(
                x0, CmdWaitEvent{vaddr, NarrowU32(x3), NarrowU32(x2) != 0}, memory);
        }
        break;
    }
    // Hints, caches and Tegra-only features that cannot change what a correct frame looks like.
    case ProcId::CommandBufferResetCounter:
    case ProcId::CommandBufferSetCommandMemoryCallbackEnabled:
    case ProcId::CommandBufferSetRecordingMode:
    case ProcId::CommandBufferSetTiledCacheAction:
    case ProcId::CommandBufferSetTiledCacheTileSize:
    case ProcId::CommandBufferSetComputeOverlapMode:
    case ProcId::CommandBufferSetComputeWorkloadPriority:
    case ProcId::CommandBufferSetShaderScratchMemory:
    case ProcId::CommandBufferSetStencilCullCriteria:
    case ProcId::CommandBufferSetColorReductionEnable:
    case ProcId::CommandBufferSetColorReductionThresholds:
    case ProcId::CommandBufferBindShadingRateImage:
    case ProcId::CommandBufferShadingRateImagePalette:
    case ProcId::CommandBufferSetShadingRatePaletteMode:
    case ProcId::DeviceInstallDebugCallback:
    case ProcId::TextureInvalidateTexels: {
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
            u64 view_ptr = 0;
            if (x3 != 0 && memory.Read(x3 + i * sizeof(u64), view_ptr) && view_ptr != 0) {
                memory.Read(view_ptr, tok.color_views[i]);
            }
        }
        if (x4 != 0) {
            if (auto did = runtime.ResolveTextureId(x4, memory)) {
                tok.depth_texture_id = *did;
            }
            if (x5 != 0) {
                memory.Read(x5, tok.depth_view);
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
    case ProcId::CommandBufferBindStorageBuffers:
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
                    const u32 index = static_cast<u32>(first) + i;
                    CommandToken tok = CmdBindUniformBuffer{stage, index, r.address, r.size};
                    if (id == ProcId::CommandBufferBindStorageBuffers) {
                        tok = CmdBindStorageBuffer{stage, index, r.address, r.size};
                    }
                    runtime.CommandBufferPushToken(x0, std::move(tok), memory);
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
        if (x3 != 0) {
            memory.Read(x3, tok.dst_view);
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
        if (x2 != 0 && memory.Read(x2, sv)) {
            tok.src_mip = (sv.flags & ViewHasLevels) != 0 ? u32{sv.min_level} : 0U;
            tok.src_layer = (sv.flags & ViewHasLayers) != 0 ? u32{sv.min_layer} : 0U;
        }
        TextureViewPod dv{};
        if (x5 != 0 && memory.Read(x5, dv)) {
            tok.dst_mip = (dv.flags & ViewHasLevels) != 0 ? u32{dv.min_level} : 0U;
            tok.dst_layer = (dv.flags & ViewHasLayers) != 0 ? u32{dv.min_layer} : 0U;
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
    case ProcId::CommandBufferPushComputeConstants: {
        // (cmdBuf, index, offset, size, data); only index 0 has been seen.
        if (NarrowU32(x1) != 0 || x2 > kMaxPushConstantBytes ||
            NarrowU32(x3) > kMaxPushConstantBytes - x2) {
            runtime.RecordUnsupportedCall("nvnCommandBufferPushComputeConstants(args)");
            break;
        }
        CmdPushComputeConstants tok{NarrowU32(x2), std::vector<u8>(NarrowU32(x3))};
        if (memory.ReadBytes(x4, tok.data.data(), tok.data.size())) {
            runtime.CommandBufferPushToken(x0, std::move(tok), memory);
        }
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
    case ProcId::CommandBufferBindTexturesDeferred:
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
                    CmdBindTexture tok{.stage = stage,
                                       .index = first + static_cast<u32>(i),
                                       .use_packed_handle = true,
                                       .packed_handle = h};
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
