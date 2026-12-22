// SPDX-FileCopyrightText: Copyright 2026 Dekubi Ally Project
// SPDX-License-Identifier: GPL-3.0-or-later

// Custom Native Vulkan PSSR / FSR4-Style Temporal Super-Resolution Upscaler:
// Runs 100% natively in Vulkan on any GPU (NVIDIA, AMD, Intel, ROG Ally, Steam Deck)
// without DX12 interop or external DLLs. Combines closest-depth velocity dilation,
// edge-directed anisotropic Lanczos2 reconstruction, 5-tap Catmull-Rom history
// reprojection, perceptual YCoCg variance clipping, reactive-mask anti-ghosting,
// and spectral contrast-adaptive sharpening.

#pragma once

#include <array>
#include <memory>

#include "common/common_types.h"
#include "video_core/renderer_vulkan/vk_update_descriptor.h"
#include "video_core/vulkan_common/vulkan_wrapper.h"

namespace Vulkan {

class DescriptorPool;
class Device;
class MemoryAllocator;
class Scheduler;

class PssrUpscaler {
public:
    struct Inputs {
        VkImageView color;          ///< Jittered colour at render_size (GENERAL layout).
        VkImageView depth;          ///< Device depth at render_size (GENERAL layout).
        VkImageView motion_vectors; ///< Motion vectors in render pixels (GENERAL layout).
        VkImageView reactive_mask{}; ///< Optional reactive/effects mask (GENERAL layout).
        VkExtent2D render_size;
        VkExtent2D upscale_size;
        std::array<f32, 2> jitter;
        bool reset;
        f32 sharpness = 0.65f; ///< 0.0 (off) to 1.0 (max adaptive spectral sharpening).
    };

    explicit PssrUpscaler(const Device& device, Scheduler& scheduler,
                          MemoryAllocator& memory_allocator, DescriptorPool& descriptor_pool,
                          ComputePassDescriptorQueue& descriptor_queue);
    ~PssrUpscaler();

    /// Records Pass 1 (temporal accumulation) + Pass 2 (spectral sharpening) into OutputView()
    /// (RGBA16F at upscale_size, GENERAL layout).
    void Upscale(const Inputs& inputs);

    [[nodiscard]] VkImage OutputImage() const noexcept {
        return *output_image;
    }
    [[nodiscard]] VkImageView OutputView() const noexcept {
        return *output_view;
    }
    [[nodiscard]] VkSampler PointSampler() const noexcept {
        return *point_sampler;
    }
    [[nodiscard]] VkSampler LinearSampler() const noexcept {
        return *linear_sampler;
    }

private:
    class TemporalPass;
    class SharpenPass;

    struct Texture {
        vk::Image image;
        vk::ImageView view;
    };

    void CreateResources(VkExtent2D upscale_size);
    Texture CreateTexture(VkFormat format, u32 width, u32 height);

    const Device& device;
    Scheduler& scheduler;
    MemoryAllocator& memory_allocator;
    ComputePassDescriptorQueue& descriptor_queue;

    vk::Sampler point_sampler;
    vk::Sampler linear_sampler;
    std::unique_ptr<TemporalPass> temporal_pass;
    std::unique_ptr<SharpenPass> sharpen_pass;

    std::array<Texture, 2> history;
    Texture default_reactive;
    vk::Image output_image;
    vk::ImageView output_view;

    VkExtent2D upscale_extent{};
    u32 frame_parity{};
    u64 frame_index{};
    bool first_frame{true};
};

} // namespace Vulkan
