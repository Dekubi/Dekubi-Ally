// SPDX-FileCopyrightText: Copyright 2026 Dekubi Ally Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <variant>
#include <vector>

#include "common/common_types.h"
#include "video_core/direct_nvn/nvn_types.h"

namespace VideoCore::DirectNvn {

constexpr u32 kMaxColorAttachments = 8;
constexpr u32 kMaxVertexAttribs = 16;
constexpr u32 kMaxVertexStreams = 16;

struct CmdSetRenderTargets {
    u32 num_colors = 0;
    std::array<u32, kMaxColorAttachments> color_texture_ids{};
    u32 depth_texture_id = 0; // 0 = none
};

struct CmdSetViewport {
    s32 x = 0;
    s32 y = 0;
    s32 width = 0;
    s32 height = 0;
};

struct CmdSetScissor {
    s32 x = 0;
    s32 y = 0;
    s32 width = 0;
    s32 height = 0;
};

struct CmdClearColor {
    u32 index = 0;
    std::array<f32, 4> color{};
};

struct CmdClearDepthStencil {
    f32 depth = 1.0f;
    bool depth_mask = true;
    u32 stencil = 0;
    u32 stencil_mask = 0;
};

struct CmdBindProgram {
    u32 program_id = 0;
    u32 stage_bits = 0;
};

struct CmdBindVertexAttribState {
    u32 count = 0;
    std::array<VertexAttribStatePod, kMaxVertexAttribs> attribs{};
};

struct CmdBindVertexStreamState {
    u32 count = 0;
    std::array<VertexStreamStatePod, kMaxVertexStreams> streams{};
};

struct CmdBindVertexBuffer {
    u32 index = 0;
    NvnBufferAddress address = 0;
    u64 size = 0;
};

struct CmdBindUniformBuffer {
    ShaderStage stage = ShaderStage::Vertex;
    u32 index = 0;
    NvnBufferAddress address = 0;
    u64 size = 0;
};

struct CmdBindStorageBuffer {
    ShaderStage stage = ShaderStage::Compute;
    u32 index = 0;
    NvnBufferAddress address = 0;
    u64 size = 0;
};

struct CmdBindTexture {
    ShaderStage stage = ShaderStage::Fragment;
    u32 index = 0;
    u32 texture_id = 0;
    u32 sampler_id = 0;
    bool use_packed_handle = false;
    NvnTextureHandle packed_handle = 0;
};

struct CmdBindSeparateTexture {
    ShaderStage stage = ShaderStage::Fragment;
    u32 index = 0;
    NvnTextureHandle handle = 0;
};

struct CmdBindSeparateSampler {
    ShaderStage stage = ShaderStage::Fragment;
    u32 index = 0;
    NvnTextureHandle handle = 0;
};

struct CmdSetTexturePool {
    u32 pool_id = 0;
};

struct CmdSetSamplerPool {
    u32 pool_id = 0;
};

struct CmdBindBlendState {
    BlendStatePod state{};
};

struct CmdBindColorState {
    ColorStatePod state{};
};

struct CmdBindChannelMaskState {
    ChannelMaskStatePod state{};
};

struct CmdBindMultisampleState {
    MultisampleStatePod state{};
};

struct CmdBindDepthStencilState {
    DepthStencilStatePod state{};
};

struct CmdBindPolygonState {
    PolygonStatePod state{};
};

struct CmdUpdateUniformBuffer {
    NvnBufferAddress dst_address = 0;
    std::vector<u8> data;
};

struct CmdDrawArrays {
    DrawPrimitive mode = DrawPrimitive::Triangles;
    s32 first = 0;
    s32 count = 0;
};

struct CmdDrawElements {
    DrawPrimitive mode = DrawPrimitive::Triangles;
    IndexType index_type = IndexType::UnsignedShort;
    s32 count = 0;
    NvnBufferAddress index_buffer = 0;
    s32 base_vertex = 0;
};

struct CmdCopyBufferToTexture {
    NvnBufferAddress src_address = 0;
    u32 dst_texture_id = 0;
    CopyRegion region{};
};

struct CmdCopyBufferToBuffer {
    NvnBufferAddress src_address = 0;
    NvnBufferAddress dst_address = 0;
    u64 size = 0;
};

struct CmdCopyTextureToTexture {
    u32 src_texture_id = 0;
    u32 dst_texture_id = 0;
    u32 src_mip = 0;
    u32 dst_mip = 0;
    CopyRegion src_region{};
    CopyRegion dst_region{};
    u32 flags = 0;
};

struct CmdBarrier {
    u32 flags = 0;
};

struct CmdDispatchCompute {
    u32 groups_x = 1;
    u32 groups_y = 1;
    u32 groups_z = 1;
};

using CommandToken = std::variant<
    CmdSetRenderTargets,
    CmdSetViewport,
    CmdSetScissor,
    CmdClearColor,
    CmdClearDepthStencil,
    CmdBindProgram,
    CmdBindVertexAttribState,
    CmdBindVertexStreamState,
    CmdBindVertexBuffer,
    CmdBindUniformBuffer,
    CmdBindStorageBuffer,
    CmdBindTexture,
    CmdBindSeparateTexture,
    CmdBindSeparateSampler,
    CmdSetTexturePool,
    CmdSetSamplerPool,
    CmdBindBlendState,
    CmdBindColorState,
    CmdBindChannelMaskState,
    CmdBindMultisampleState,
    CmdBindDepthStencilState,
    CmdBindPolygonState,
    CmdUpdateUniformBuffer,
    CmdDrawArrays,
    CmdDrawElements,
    CmdCopyBufferToTexture,
    CmdCopyBufferToBuffer,
    CmdCopyTextureToTexture,
    CmdBarrier,
    CmdDispatchCompute>;

struct RecordedCommandList {
    std::vector<CommandToken> tokens;
};

} // namespace VideoCore::DirectNvn
