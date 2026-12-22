// SPDX-FileCopyrightText: Copyright 2026 Dekubi Ally Project
// SPDX-License-Identifier: GPL-3.0-or-later

// Intel XeSS 3.x (through libxess.dll Vulkan API) in place of a game's temporal
// upscaler evaluation (e.g. Ocarina of Time). Loaded dynamically at runtime so
// Dekubi has no hard link dependency when libxess.dll is absent.

#pragma once

#include <array>
#include <atomic>

#include "common/common_types.h"
#include "video_core/vulkan_common/vulkan_wrapper.h"

namespace Vulkan {

class Device;
class MemoryAllocator;
class Scheduler;

class XessUpscaler {
public:
    struct Image {
        VkImageView view;
        VkImage image;
        VkFormat format;
        VkImageSubresourceRange range;     ///< The view's level and layer, with the view's aspect.
        VkImageAspectFlags barrier_aspect; ///< Every aspect of the image's format.
    };

    struct Inputs {
        Image color;          ///< Jittered colour at the render size.
        Image depth;          ///< Device depth at the render size.
        Image motion_vectors; ///< Motion to the previous frame at the render size.
        VkExtent2D render_size;
        VkExtent2D upscale_size;
        std::array<f32, 2> jitter;
        std::array<f32, 2> motion_vector_scale;
        bool reset;
        bool depth_inverted = false;
        bool hdr = false;
    };

    /// Returns true if libxess.dll can be loaded and exposes the Vulkan XeSS API.
    [[nodiscard]] static bool IsAvailable();

    /// Throws vk::Exception if XeSS context creation fails on this device.
    explicit XessUpscaler(const Device& device, Scheduler& scheduler,
                          MemoryAllocator& memory_allocator);
    ~XessUpscaler();

    /// Records one XeSS evaluation into OutputView() (RGBA16F at upscale_size, GENERAL layout).
    /// Returns false if XeSS failed so the caller can fall back to FSR 3.1.
    bool Upscale(const Inputs& inputs);

    [[nodiscard]] bool Failed() const noexcept {
        return failed.load(std::memory_order_relaxed);
    }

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
    void CreateOutput(VkExtent2D upscale_size);

    const Device& device;
    Scheduler& scheduler;
    MemoryAllocator& memory_allocator;
    void* context{}; ///< xess_context_handle_t
    VkExtent2D render_extent{};
    VkExtent2D upscale_extent{};
    u32 init_flags_used{};
    u32 quality_used{};
    bool initialized{};
    u64 frame_index{};
    vk::Image output_image;
    vk::ImageView output_view;
    vk::Sampler point_sampler;
    vk::Sampler linear_sampler;
    std::atomic<bool> failed{false};
};

} // namespace Vulkan
