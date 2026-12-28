// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <array>
#include <memory>
#include "video_core/renderer_vulkan/present/temporal_pass.h"

namespace Tegra { class GPU; }

namespace Vulkan {
struct Frame;
class Scheduler;
namespace Temporal {

struct Motion {
    VkImageView depth{};
    VkImageView vectors{};
    VkExtent2D size{};
    std::array<float, 2> scale{};
    std::array<float, 2> jitter{};
    float vertical_fov{};
    bool inverted{};
    bool reset{};
};

/// Only owned snapshots may cross the boundary between a guest draw and host composition.
struct Snapshot {
    const Texture* depth{};
    const Texture* vectors{};
    VkExtent2D size{};
    std::array<float, 2> jitter{};
    float vertical_fov{};
    bool reset{};
};

enum class Output { Fallback, Interpolated, ProviderPresent };

class Effects {
public:
    Effects(const Device& device, MemoryAllocator& allocator, Scheduler& scheduler,
            Tegra::GPU& gpu);
    ~Effects();
    void Capture(Motion input);
    struct Scene {
        VkImageView view{};
        VkImage image{};
    };
    Scene Enhance(Scene scene, VkExtent2D size);
    void Drop();
    Output Process(Frame& frame, VkFormat format, size_t requested, u32 buffers);
    void CopyInterpolation(Frame& destination);
private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
} // namespace Temporal
} // namespace Vulkan
