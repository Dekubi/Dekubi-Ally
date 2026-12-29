// SPDX-FileCopyrightText: Copyright 2026 Dekubi Ally Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "common/common_types.h"

namespace VideoCore::DirectNvn {

/// Clean-room Direct NVN HLE ABI types, enums, and opaque handle headers.
/// Never stores raw host pointers inside guest memory: every opaque guest NVN object
/// starts with a 16-byte generation-checked handle header.

using NvnBoolean = u8;
using NvnBufferAddress = u64;
using NvnCommandHandle = u64;
using NvnTextureHandle = u64;

constexpr NvnBoolean NVN_FALSE = 0;
constexpr NvnBoolean NVN_TRUE = 1;
constexpr u64 NVN_WAIT_TIMEOUT_MAXIMUM = ~u64{0};

/// Unique 4CC magics for host-validated guest opaque object headers.
namespace Magic {
constexpr u32 Device = 0x444E564EU;        // "NVND"
constexpr u32 Queue = 0x514E564EU;         // "NVNQ"
constexpr u32 MemoryPool = 0x504E564EU;    // "NVNP"
constexpr u32 Buffer = 0x424E564EU;        // "NVNB"
constexpr u32 Texture = 0x544E564EU;       // "NVNT"
constexpr u32 Sampler = 0x534E564EU;       // "NVNS"
constexpr u32 Program = 0x474E564EU;       // "NVNG"
constexpr u32 CommandBuffer = 0x434E564EU; // "NVNC"
constexpr u32 Sync = 0x594E564EU;          // "NVNY"
constexpr u32 Window = 0x574E564EU;        // "NVNW"
constexpr u32 TexturePool = 0x584E564EU;   // "NVNX"
constexpr u32 SamplerPool = 0x4D4E564EU;   // "NVNM"
constexpr u32 Event = 0x454E564EU;         // "NVNE"
constexpr u32 Finalized = 0xDEADDEADU;
} // namespace Magic

/// Fixed 16-byte handle written at offset 0 of guest-allocated opaque NVN objects.
/// Fits safely inside every public NVN object without exposing host pointers to guest RAM.
struct OpaqueObjectHeader {
    u32 magic = 0;
    u32 generation = 0;
    u32 id = 0;
    u32 flags = 0;
};
static_assert(sizeof(OpaqueObjectHeader) == 16);
static_assert(alignof(OpaqueObjectHeader) == 4);

enum class MemoryPoolFlags : u32 {
    None = 0,
    CpuNoAccess = 1U << 0,
    CpuUncached = 1U << 1,
    CpuCached = 1U << 2,
    GpuNoAccess = 1U << 3,
    GpuUncached = 1U << 4,
    GpuCached = 1U << 5,
    ShaderCode = 1U << 6,
    Compressible = 1U << 7,
    Physical = 1U << 8,
    Virtual = 1U << 9,
};

constexpr bool HasFlag(u32 mask, MemoryPoolFlags flag) {
    return (mask & static_cast<u32>(flag)) != 0;
}

enum class TextureTarget : u32 {
    Target1D = 0,
    Target2D = 1,
    Target3D = 2,
    Target1DArray = 3,
    Target2DArray = 4,
    Target2DMultisample = 5,
    Target2DMultisampleArray = 6,
    TargetRectangle = 7,
    TargetCubemap = 8,
    TargetCubemapArray = 9,
    TargetBuffer = 10,
};

enum class Format : u32 {
    None = 0,
    R8 = 1,
    R8SN = 2,
    R8UI = 3,
    R8I = 4,
    R16F = 5,
    R16 = 6,
    R16SN = 7,
    R16UI = 8,
    R16I = 9,
    R32F = 10,
    R32UI = 11,
    R32I = 12,
    RG8 = 13,
    RG8SN = 14,
    RG8UI = 15,
    RG8I = 16,
    RG16F = 17,
    RG16 = 18,
    RG16SN = 19,
    RG16UI = 20,
    RG16I = 21,
    RG32F = 22,
    RG32UI = 23,
    RG32I = 24,
    RGB8 = 25,
    RGB8SN = 26,
    RGB8UI = 27,
    RGB8I = 28,
    RGB16F = 29,
    RGB16 = 30,
    RGB16SN = 31,
    RGB16UI = 32,
    RGB16I = 33,
    RGB32F = 34,
    RGB32UI = 35,
    RGB32I = 36,
    RGBA8 = 37,
    RGBA8SN = 38,
    RGBA8UI = 39,
    RGBA8I = 40,
    RGBA16F = 41,
    RGBA16 = 42,
    RGBA16SN = 43,
    RGBA16UI = 44,
    RGBA16I = 45,
    RGBA32F = 46,
    RGBA32UI = 47,
    RGBA32I = 48,
    Depth16 = 50,
    Depth24 = 51,
    Depth32F = 52,
    Depth24Stencil8 = 53,
    Depth32FStencil8 = 54,
    RGBA8_SRGB = 56,
    RGB565 = 60,
    RGB10A2 = 61,
    RGB10A2UI = 62,
    R11G11B10F = 63,
    RGB9E5F = 64,
    RGB_DXT1 = 65,
    RGBA_DXT1 = 66,
    RGBA_DXT3 = 67,
    RGBA_DXT5 = 68,
    RGB_DXT1_SRGB = 69,
    RGBA_DXT1_SRGB = 70,
    RGBA_DXT3_SRGB = 71,
    RGBA_DXT5_SRGB = 72,
    RGTC1_UNORM = 73,
    RGTC1_SNORM = 74,
    RGTC2_UNORM = 75,
    RGTC2_SNORM = 76,
    BPTC_UNORM = 77,
    BPTC_SRGB = 78,
    BPTC_SFLOAT = 79,
    BPTC_UFLOAT = 80,
    RGB10A2SN = 105,
    BGRA8 = 108,
    BGRA8_SRGB = 109,
};

enum class ShaderStage : u32 {
    Vertex = 0,
    Fragment = 1,
    Geometry = 2,
    TessControl = 3,
    TessEvaluation = 4,
    Compute = 5,
    Task = 6,
    Mesh = 7,
};

enum class ShaderStageBits : u32 {
    Vertex = 1U << 0,
    Fragment = 1U << 1,
    Geometry = 1U << 2,
    TessControl = 1U << 3,
    TessEvaluation = 1U << 4,
    Compute = 1U << 5,
    AllGraphics = 0x1FU,
};

enum class DrawPrimitive : u32 {
    Points = 0,
    Lines = 1,
    LineLoop = 2,
    LineStrip = 3,
    Triangles = 4,
    TriangleStrip = 5,
    TriangleFan = 6,
};

enum class IndexType : u32 {
    UnsignedByte = 0,
    UnsignedShort = 1,
    UnsignedInt = 2,
};

enum class CompareFunc : u32 {
    Never = 1,
    Less = 2,
    Equal = 3,
    LEqual = 4,
    Greater = 5,
    NotEqual = 6,
    GEqual = 7,
    Always = 8,
};

enum class BlendFunc : u32 {
    Zero = 1,
    One = 2,
    SrcColor = 3,
    OneMinusSrcColor = 4,
    SrcAlpha = 5,
    OneMinusSrcAlpha = 6,
    DstAlpha = 7,
    OneMinusDstAlpha = 8,
    DstColor = 9,
    OneMinusDstColor = 10,
    SrcAlphaSaturate = 11,
    ConstantColor = 0x61,
    OneMinusConstantColor = 0x62,
    ConstantAlpha = 0x63,
    OneMinusConstantAlpha = 0x64,
};

enum class BlendEquation : u32 {
    Add = 1,
    Sub = 2,
    ReverseSub = 3,
    Min = 4,
    Max = 5,
};

enum class Face : u32 {
    None = 0,
    Front = 1,
    Back = 2,
    FrontAndBack = 3,
};

enum class WindowOriginMode : u32 {
    LowerLeft = 0,
    UpperLeft = 1,
};

enum class DepthMode : u32 {
    NearIsNegativeW = 0,
    NearIsZero = 1,
};

enum class FrontFace : u32 {
    CW = 0,
    CCW = 1,
};

enum class MinFilter : u32 {
    Nearest = 0,
    Linear = 1,
    NearestMipmapNearest = 2,
    LinearMipmapNearest = 3,
    NearestMipmapLinear = 4,
    LinearMipmapLinear = 5,
};

enum class MagFilter : u32 {
    Nearest = 0,
    Linear = 1,
};

enum class WrapMode : u32 {
    Clamp = 0,
    Repeat = 1,
    MirrorClamp = 2,
    MirrorClampToEdge = 3,
    MirrorClampToBorder = 4,
    ClampToBorder = 5,
    MirroredRepeat = 6,
    ClampToEdge = 7,
};

enum class SyncCondition : u32 {
    AllGpuCommandsComplete = 0,
    GraphicsWorldSpaceComplete = 1,
};

enum class SyncWaitResult : u32 {
    AlreadySignaled = 0,
    ConditionSatisfied = 1,
    TimeoutExpired = 2,
    Failed = 3,
};

enum class WindowAcquireTextureResult : u32 {
    Success = 0,
    NativeError = 1,
};

/// Bits of TextureViewPod::flags: which fields the guest set.
enum TextureViewFlags : u32 {
    ViewHasLevels = 1U << 0,
    ViewHasLayers = 1U << 1,
    ViewHasTarget = 1U << 2,
    ViewHasFormat = 1U << 3,
    ViewHasSwizzle = 1U << 4,
    ViewHasDepthStencilMode = 1U << 5,
};

/// Compact POD guest builder & state structs (stored in guest memory with explicit size bounds).
struct DeviceBuilderPod {
    u32 flags = 0;
    u32 reserved = 0;
};
static_assert(sizeof(DeviceBuilderPod) <= 64);

struct QueueBuilderPod {
    u64 device_vaddr = 0;
    u32 flags = 0;
    u32 command_memory_size = 0;
    u32 control_memory_size = 0;
    u32 compute_memory_size = 0;
    u32 command_flush_threshold = 0;
    u32 reserved = 0;
};
static_assert(sizeof(QueueBuilderPod) <= 64);

struct MemoryPoolBuilderPod {
    u64 device_vaddr = 0;
    u64 storage_vaddr = 0;
    u64 size = 0;
    u32 flags = 0;
    u32 reserved = 0;
};
static_assert(sizeof(MemoryPoolBuilderPod) <= 64);

struct BufferBuilderPod {
    u64 device_vaddr = 0;
    u64 pool_vaddr = 0;
    u64 offset = 0;
    u64 size = 0;
};
static_assert(sizeof(BufferBuilderPod) <= 64);

struct TextureBuilderPod {
    u64 device_vaddr = 0;
    u64 pool_vaddr = 0;
    u64 pool_offset = 0;
    u32 target = static_cast<u32>(TextureTarget::Target2D);
    u32 format = static_cast<u32>(Format::RGBA8);
    u32 width = 1;
    u32 height = 1;
    u32 depth = 1;
    u32 levels = 1;
    u32 flags = 0;
    u32 samples = 0;
    u32 depth_stencil_mode = 0;
    u32 stride = 0;
    std::array<u8, 4> swizzle{2, 3, 4, 5}; // R, G, B, A
    u64 packaged_data_vaddr = 0;
    // From a packaged texture's layout record: its texels are already tiled in pool memory.
    u32 packaged_size = 0; // 0 = not packaged
    u32 packaged_block_height_log2 = 0;

    bool operator==(const TextureBuilderPod&) const = default;
};
static_assert(sizeof(TextureBuilderPod) <= 128);

/// Switch 2 games keep other locals 16 bytes after a view, so it must not be larger than that.
struct TextureViewPod {
    u8 flags = 0;
    u8 target = 0;
    u16 format = 0;
    u8 min_level = 0;
    u8 num_levels = 0;
    u16 min_layer = 0;
    u16 num_layers = 0;
    std::array<u8, 4> swizzle{2, 3, 4, 5}; // R, G, B, A
    u8 depth_stencil_mode = 0;             // 0 = depth, 1 = stencil
    u8 reserved = 0;

    bool operator==(const TextureViewPod&) const = default;
};
static_assert(sizeof(TextureViewPod) == 16);

struct SamplerBuilderPod {
    u64 device_vaddr = 0;
    f32 max_anisotropy = 1.0f;
    f32 lod_bias = 0.0f;
    f32 min_lod = 0.0f;
    f32 max_lod = 1000.0f;
    std::array<f32, 4> border_color{0.0f, 0.0f, 0.0f, 0.0f};
    u8 min_filter = static_cast<u8>(MinFilter::Nearest);
    u8 mag_filter = static_cast<u8>(MagFilter::Nearest);
    u8 wrap_s = static_cast<u8>(WrapMode::ClampToEdge);
    u8 wrap_t = static_cast<u8>(WrapMode::ClampToEdge);
    u8 wrap_r = static_cast<u8>(WrapMode::ClampToEdge);
    u8 compare_mode = 0;
    u8 compare_func = static_cast<u8>(CompareFunc::Less);
    u8 reduction_filter = 0;
};
static_assert(sizeof(SamplerBuilderPod) <= 64);

struct ProgramBuilderPod {
    u64 device_vaddr = 0;
    u64 shaders_vaddr = 0;
    u32 count = 0;
    u32 reserved = 0;
};
static_assert(sizeof(ProgramBuilderPod) <= 64);

struct EventBuilderPod {
    u64 pool_vaddr = 0;
    s64 offset = 0;
};
static_assert(sizeof(EventBuilderPod) <= 32);

struct WindowBuilderPod {
    u64 device_vaddr = 0;
    u64 native_window_vaddr = 0;
    u64 textures_array_vaddr = 0;
    u32 num_textures = 0;
    u32 num_active_textures = 0;
    u32 present_interval = 1;
    u32 reserved = 0;
};
static_assert(sizeof(WindowBuilderPod) <= 64);

/// Guest-side NVNshaderData descriptor passed to nvnProgramSetShaders.
/// For Phase 3 synthetic proofs, `control` points to a `DirectSpirvShaderHeader`
/// (`magic == kDirectSpirvMagic`) or (Phase 4+) a Maxwell/Ampere control header.
struct ShaderDataGuest {
    NvnBufferAddress data = 0;
    u64 control_vaddr = 0;
};
static_assert(sizeof(ShaderDataGuest) == 16);

constexpr u32 kDirectSpirvMagic = 0x56505344U;      // "DSPV" (Direct SPIR-V test payload)
constexpr u32 kNvnGlslcControlMagic = 0x98761234U; // Real Switch NVN GLSLC UCodeControl magic
constexpr std::size_t kNvnGlslcControlSize = 0xE0; // a stage's control section on Switch 2
constexpr u32 kNvnGlslcDataMagic = 0x12345678U;    // Real Switch NVN GLSLC UCodeData magic

struct DirectSpirvShaderHeader {
    u32 magic = kDirectSpirvMagic;
    u32 stage = 0;       // ShaderStage
    u32 byte_size = 0;   // SPIR-V byte size (multiple of 4)
    u32 flags = 0;
    u64 spirv_vaddr = 0; // Guest VAddr of SPIR-V u32 words (or 0 to read from ShaderDataGuest::data)
};
static_assert(sizeof(DirectSpirvShaderHeader) == 24);

struct BlendStatePod {
    u8 target = 0;
    u8 src_color = static_cast<u8>(BlendFunc::One);
    u8 dst_color = static_cast<u8>(BlendFunc::Zero);
    u8 src_alpha = static_cast<u8>(BlendFunc::One);
    u8 dst_alpha = static_cast<u8>(BlendFunc::Zero);
    u8 color_eq = static_cast<u8>(BlendEquation::Add);
    u8 alpha_eq = static_cast<u8>(BlendEquation::Add);
    u8 reserved = 0;

    bool operator==(const BlendStatePod&) const = default;
};
static_assert(sizeof(BlendStatePod) == 8);

struct ColorStatePod {
    u16 blend_enable_mask = 0; // Bit i = blend enabled for color target i
    u8 logic_op = 0;
    u8 alpha_test = 0;

    bool operator==(const ColorStatePod&) const = default;
};
static_assert(sizeof(ColorStatePod) == 4);

struct ChannelMaskStatePod {
    u32 mask = 0xFFFFFFFFU; // 4 bits (R,G,B,A) per color target (8 targets)

    bool operator==(const ChannelMaskStatePod&) const = default;
};
static_assert(sizeof(ChannelMaskStatePod) == 4);

struct MultisampleStatePod {
    u8 multisample_enable = 1;
    u8 alpha_to_coverage_enable = 0;
    u8 alpha_to_coverage_dither = 1;
    u8 samples = 0;
    u32 sample_mask = 0xFFFFFFFFU;

    bool operator==(const MultisampleStatePod&) const = default;
};
static_assert(sizeof(MultisampleStatePod) <= 24);

struct DepthStencilStatePod {
    u8 depth_test_enable = 0;
    u8 depth_write_enable = 0;
    u8 stencil_test_enable = 0;
    u8 reserved = 0;
    u32 depth_func = static_cast<u32>(CompareFunc::Less);

    bool operator==(const DepthStencilStatePod&) const = default;
};
static_assert(sizeof(DepthStencilStatePod) == 8);

struct PolygonStatePod {
    u8 cull_face = static_cast<u8>(Face::None);
    u8 front_face = static_cast<u8>(FrontFace::CCW);
    u8 polygon_mode = 0;
    u8 offset_enables = 0;

    bool operator==(const PolygonStatePod&) const = default;
};
static_assert(sizeof(PolygonStatePod) == 4);

struct VertexAttribStatePod {
    u8 format = static_cast<u8>(Format::None);
    u8 stream_index = 0x80U; // bits 0..6 = stream index, bit 7 = disabled (1 = disabled)
    u16 relative_offset = 0;

    constexpr bool Enabled() const noexcept {
        return (stream_index & 0x80U) == 0 && format != static_cast<u8>(Format::None);
    }
    constexpr u32 StreamIndex() const noexcept { return stream_index & 0x7FU; }

    bool operator==(const VertexAttribStatePod&) const = default;
};
static_assert(sizeof(VertexAttribStatePod) == 4);

struct VertexStreamStatePod {
    u32 stride = 0;
    u32 divisor = 0;

    bool operator==(const VertexStreamStatePod&) const = default;
};
static_assert(sizeof(VertexStreamStatePod) == 8);

struct BufferRangePod {
    NvnBufferAddress address = 0;
    u64 size = 0;
};
static_assert(sizeof(BufferRangePod) == 16);

struct CopyRegion {
    s32 xoffset = 0;
    s32 yoffset = 0;
    s32 zoffset = 0;
    s32 width = 0;
    s32 height = 0;
    s32 depth = 1;
};
static_assert(sizeof(CopyRegion) == 24);

/// Canonical Direct NVN proc IDs mapped 1-to-1 to synthetic guest trampoline slots.
enum class ProcId : u32 {
    Unknown = 0,

    // Bootstrap & Device
    BootstrapLoader,
    DeviceGetProcAddress,
    DeviceBuilderSetDefaults,
    DeviceBuilderSetFlags,
    DeviceInitialize,
    DeviceFinalize,
    DeviceGetInteger,
    DeviceGetTextureHandle,
    DeviceGetSeparateTextureHandle,
    DeviceGetSeparateSamplerHandle,
    DeviceSetWindowOriginMode,
    DeviceSetDepthMode,

    // Queue & Sync
    QueueBuilderSetDefaults,
    QueueBuilderSetDevice,
    QueueBuilderSetFlags,
    QueueBuilderSetCommandMemorySize,
    QueueBuilderSetControlMemorySize,
    QueueBuilderSetComputeMemorySize,
    QueueBuilderSetCommandFlushThreshold,
    QueueInitialize,
    QueueFinalize,
    QueueSetDebugLabel,
    QueueSubmitCommands,
    QueueFlush,
    QueueFinish,
    QueueFenceSync,
    QueueWaitSync,
    QueuePresentTexture,
    SyncInitialize,
    SyncFinalize,
    SyncWait,

    // Memory Pools & Buffers
    MemoryPoolBuilderSetDefaults,
    MemoryPoolBuilderSetDevice,
    MemoryPoolBuilderSetStorage,
    MemoryPoolBuilderSetFlags,
    MemoryPoolInitialize,
    MemoryPoolFinalize,
    MemoryPoolSetDebugLabel,
    MemoryPoolMap,
    MemoryPoolFlushMappedRange,
    MemoryPoolInvalidateMappedRange,
    MemoryPoolGetBufferAddress,
    MemoryPoolGetSize,
    MemoryPoolGetFlags,
    BufferBuilderSetDefaults,
    BufferBuilderSetDevice,
    BufferBuilderSetStorage,
    BufferInitialize,
    BufferFinalize,
    BufferSetDebugLabel,
    BufferGetAddress,
    BufferGetSize,
    BufferMap,
    BufferGetMemoryPool,
    BufferGetMemoryOffset,
    BufferFlushMappedRange,

    // Textures, Samplers & Windows
    TextureBuilderSetDefaults,
    TextureBuilderSetDevice,
    TextureBuilderSetTarget,
    TextureBuilderSetFormat,
    TextureBuilderSetSize2D,
    TextureBuilderSetSize3D,
    TextureBuilderSetLevels,
    TextureBuilderSetFlags,
    TextureBuilderSetSwizzle,
    TextureBuilderSetDepthStencilMode,
    TextureBuilderSetSamples,
    TextureBuilderSetPackagedTextureLayout,
    TextureBuilderSetStorage,
    TextureBuilderGetStorageSize,
    TextureBuilderGetStorageAlignment,
    TextureBuilderGetZCullStorageSize,
    TextureInitialize,
    TextureFinalize,
    TextureSetDebugLabel,
    TextureGetStorageSize,
    TextureGetMemoryPool,
    TextureGetMemoryOffset,
    TextureGetTarget,
    TextureGetFlags,
    TextureGetFormat,
    TextureGetLevels,
    TextureGetSamples,
    TextureGetZCullStorageSize,
    TextureWriteTexels,
    TextureViewSetDefaults,
    TextureViewSetLevels,
    TextureViewSetLayers,
    TextureViewSetTarget,
    SamplerBuilderSetDefaults,
    SamplerBuilderSetDevice,
    SamplerBuilderSetMinMagFilter,
    SamplerBuilderSetWrapMode,
    SamplerBuilderSetMaxAnisotropy,
    SamplerBuilderSetLodBias,
    SamplerBuilderSetCompare,
    SamplerInitialize,
    SamplerFinalize,
    TexturePoolInitialize,
    TexturePoolFinalize,
    TexturePoolSetDebugLabel,
    TexturePoolRegisterTexture,
    SamplerPoolInitialize,
    SamplerPoolFinalize,
    SamplerPoolSetDebugLabel,
    SamplerPoolRegisterSampler,
    WindowBuilderSetDefaults,
    WindowBuilderSetDevice,
    WindowBuilderSetNativeWindow,
    WindowBuilderSetTextures,
    WindowBuilderSetPresentInterval,
    WindowBuilderSetNumActiveTextures,
    WindowInitialize,
    WindowFinalize,
    WindowSetDebugLabel,
    WindowSetCrop,
    WindowGetPresentInterval,
    WindowAcquireTexture,

    // Programs & State Objects
    ProgramInitialize,
    ProgramFinalize,
    ProgramSetDebugLabel,
    ProgramSetShaders,
    BlendStateSetDefaults,
    BlendStateSetBlendTarget,
    BlendStateSetBlendFunc,
    BlendStateSetBlendEquation,
    ColorStateSetDefaults,
    ColorStateSetBlendEnable,
    ColorStateSetLogicOp,
    ChannelMaskStateSetDefaults,
    ChannelMaskStateSetChannelMask,
    MultisampleStateSetDefaults,
    MultisampleStateSetMultisampleEnable,
    MultisampleStateSetSamples,
    MultisampleStateSetAlphaToCoverageEnable,
    DepthStencilStateSetDefaults,
    DepthStencilStateSetDepthTestEnable,
    DepthStencilStateSetDepthWriteEnable,
    DepthStencilStateSetDepthFunc,
    DepthStencilStateSetStencilTestEnable,
    DepthStencilStateSetStencilFunc,
    DepthStencilStateSetStencilOp,
    PolygonStateSetDefaults,
    PolygonStateSetCullFace,
    PolygonStateSetFrontFace,
    PolygonStateSetPolygonMode,
    PolygonStateSetPolygonOffsetEnables,
    VertexAttribStateSetDefaults,
    VertexAttribStateSetFormat,
    VertexAttribStateSetStreamIndex,
    VertexStreamStateSetDefaults,
    VertexStreamStateSetStride,

    // Command Buffer Recording
    CommandBufferInitialize,
    CommandBufferFinalize,
    CommandBufferAddCommandMemory,
    CommandBufferAddControlMemory,
    CommandBufferSetMemoryCallback,
    CommandBufferSetMemoryCallbackData,
    CommandBufferBeginRecording,
    CommandBufferEndRecording,
    CommandBufferIsRecording,
    CommandBufferSetRenderTargets,
    CommandBufferSetViewport,
    CommandBufferSetScissor,
    CommandBufferClearColor,
    CommandBufferClearDepthStencil,
    CommandBufferBindProgram,
    CommandBufferBindVertexAttribState,
    CommandBufferBindVertexStreamState,
    CommandBufferBindVertexBuffer,
    CommandBufferBindVertexBuffers,
    CommandBufferBindUniformBuffer,
    CommandBufferBindUniformBuffers,
    CommandBufferUpdateUniformBuffer,
    CommandBufferBindStorageBuffer,
    CommandBufferBindTexture,
    CommandBufferBindSeparateTexture,
    CommandBufferBindSeparateSampler,
    CommandBufferSetTexturePool,
    CommandBufferSetSamplerPool,
    CommandBufferBindBlendState,
    CommandBufferBindColorState,
    CommandBufferBindChannelMaskState,
    CommandBufferBindMultisampleState,
    CommandBufferBindDepthStencilState,
    CommandBufferBindPolygonState,
    CommandBufferSetPointSize,
    CommandBufferSetStencilRef,
    CommandBufferSetStencilMask,
    CommandBufferSetStencilValueMask,
    CommandBufferSetPolygonOffsetClamp,
    CommandBufferSetDepthClamp,
    CommandBufferSetConservativeRasterEnable,
    CommandBufferRestoreZCullData,
    CommandBufferDrawArrays,
    CommandBufferDrawElements,
    CommandBufferDrawElementsBaseVertex,
    CommandBufferCopyBufferToTexture,
    CommandBufferCopyBufferToBuffer,
    CommandBufferCopyTextureToTexture,
    CommandBufferBarrier,
    CommandBufferDispatchCompute,

    // Switch 2 / OoT Measured Procs (Phase 6e)
    DeviceRegisterFastClearColor,
    QueueBuilderGetQueueMemorySize,
    QueueBuilderSetQueueMemory,
    QueueBuilderSetPrimaryQueue,
    MemoryPoolMapVirtual,
    TextureBuilderSetWidth,
    TextureBuilderSetHeight,
    TextureBuilderSetDepth,
    TextureBuilderSetStride,
    TextureBuilderGetStorageClass,
    TextureFlushTexels,
    SamplerBuilderSetBorderColor,
    SamplerGetMinMagFilter,
    SamplerGetWrapMode,
    SamplerGetLodClamp,
    SamplerGetLodBias,
    SamplerGetCompare,
    SamplerGetBorderColor,
    SamplerGetMaxAnisotropy,
    SamplerGetReductionFilter,
    ProgramBuilderSetDefaults,
    ProgramBuilderSetDevice,
    ProgramBuilderSetShaders,
    ProgramInitializeFromBuilder,
    EventBuilderSetDefaults,
    EventBuilderSetStorage,
    EventInitialize,
    CommandBufferGetCommandMemoryUsed,
    CommandBufferGetControlMemoryUsed,
    CommandBufferBindTextures,
    CommandBufferBindSeparateTextures,
    CommandBufferBindSeparateSamplers,
    CommandBufferSetViewports,
    CommandBufferSetScissors,

    SamplerBuilderSetLodClamp,
    SamplerBuilderSetReductionFilter,

    // Switch 2 OoT
    DeviceFinalizeCommandHandle,
    CommandBufferBindImages,
    CommandBufferBindStorageBuffers,
    CommandBufferDrawElementsIndirect,
    CommandBufferSetRasterizerDiscard,
    TextureGetStride,
    CommandBufferBindCoverageModulationTable,
    TextureViewSetDepthStencilMode,
    TextureViewGetDepthStencilMode,
    TextureViewGetFormat,
    TextureViewGetSwizzle,
    TextureGetDepthStencilMode,
    DeviceGetImageHandle,
    DeviceGetTexelFetchHandle,
    DeviceGetTimestampInNanoseconds,
    DeviceInstallDebugCallback,
    MemoryPoolBuilderGetFlags,
    MemoryPoolBuilderGetSize,
    BufferInvalidateMappedRange,
    TextureBuilderGetFlags,
    TextureBuilderGetWidth,
    TextureBuilderGetHeight,
    TextureBuilderSetPackagedTextureData,
    TextureGetWidth,
    TextureGetHeight,
    TextureGetDepth,
    TextureGetSwizzle,
    TextureGetTextureAddress,
    TextureInvalidateTexels,
    TextureViewSetFormat,
    TextureViewSetSwizzle,
    TextureViewGetLevels,
    TextureViewGetLayers,
    TextureViewGetTarget,
    TexturePoolRegisterImage,
    TexturePoolGetMemoryPool,
    TexturePoolGetMemoryOffset,
    TexturePoolGetSize,
    EventFinalize,
    EventGetValue,
    EventSignal,
    VertexStreamStateSetDivisor,
    PolygonStateGetPolygonOffsetEnables,
    WindowSetNumActiveTextures,
    WindowSetPresentInterval,
    CommandBufferCallCommands,
    CommandBufferBindImage,
    CommandBufferBindTexturesDeferred,
    CommandBufferClearBuffer,
    CommandBufferClearTexture,
    CommandBufferCopyTextureToBuffer,
    CommandBufferDispatchComputeIndirect,
    CommandBufferDrawArraysInstanced,
    CommandBufferDrawElementsInstanced,
    CommandBufferReportCounter,
    CommandBufferReportValue,
    CommandBufferResetCounter,
    CommandBufferSetBlendColor,
    CommandBufferSetDepthRange,
    CommandBufferSetDepthRanges,
    CommandBufferSetPrimitiveRestart,
    CommandBufferSetRenderEnable,
    CommandBufferSetRenderEnableConditional,
    CommandBufferSignalEvent,
    CommandBufferWaitEvent,
    CommandBufferSetCommandMemoryCallbackEnabled,
    CommandBufferSetRecordingMode,
    CommandBufferSetTiledCacheAction,
    CommandBufferSetTiledCacheTileSize,
    CommandBufferSetComputeOverlapMode,
    CommandBufferSetComputeWorkloadPriority,
    CommandBufferSetShaderScratchMemory,
    CommandBufferSetStencilCullCriteria,
    CommandBufferSetColorReductionEnable,
    CommandBufferSetColorReductionThresholds,
    CommandBufferBindShadingRateImage,
    CommandBufferShadingRateImagePalette,
    CommandBufferSetShadingRatePaletteMode,
    CommandBufferDrawMeshTasks,
    CommandBufferDrawMeshTasksIndirect,
    CommandBufferPushComputeConstants,
    CommandBufferPushComputeConstantsDeferred,
    CommandBufferPushGraphicsConstants,
    CommandBufferSetGeometryProcessingMode,
    CommandBufferSetDepthBounds,
    CommandBufferSetLineWidth,
    CommandBufferSetSampleMask,
    CommandBufferSetConservativeRasterMode,
    CommandBufferSetCopyRowStride,
    CommandBufferSetCopyImageStride,
    TextureBuilderGetSparseTileLayout,
    TextureReadTexels,
    ProgramSetShadersExt,

    Count,
};

struct DirectNvnStats {
    u64 bootstrap_lookups = 0;
    u64 proc_lookups = 0;
    u64 unsupported_proc_lookups = 0;
    u64 unsupported_calls = 0;
    u64 direct_submits = 0;
    u64 direct_draws = 0;
    u64 direct_dispatches = 0;
    u64 direct_copies = 0;
    u64 direct_presents = 0;
    u64 pipelines_created = 0;
    u64 pipeline_cache_hits = 0;
    bool bypassed_gpu_emulation = true;
};

} // namespace VideoCore::DirectNvn
