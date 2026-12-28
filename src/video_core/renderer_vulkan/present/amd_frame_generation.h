// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "video_core/renderer_vulkan/present/temporal_effects.h"

namespace Vulkan::Temporal {
/// Use the SDK's explicit interpolation dispatch. Dekubi retains Vulkan swapchain ownership.
class AmdFrameGeneration {
public:
    AmdFrameGeneration(const Device& device, MemoryAllocator& allocator, VkExtent2D size,
                       VkFormat format);
    ~AmdFrameGeneration();
    bool Ready() const;
    bool Record(vk::CommandBuffer cmd, const Snapshot& inputs, VkImage color, float elapsed_ms);
    void Copy(vk::CommandBuffer cmd, VkImage destination) const;
    VkExtent2D Size() const;
    VkFormat Format() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
} // namespace Vulkan::Temporal
