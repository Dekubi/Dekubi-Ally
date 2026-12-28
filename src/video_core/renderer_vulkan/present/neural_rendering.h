// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "video_core/renderer_vulkan/present/temporal_effects.h"

namespace Vulkan::Temporal {
/// A separate NGX feature. Never classify a Super Resolution evaluation as Neural Rendering.
class NeuralRendering {
public:
    NeuralRendering(const Device& device, MemoryAllocator& allocator, VkExtent2D extent);
    ~NeuralRendering();
    VkExtent2D Size() const;
    Effects::Scene Evaluate(Scheduler& scheduler, Effects::Scene scene, const Snapshot& input);
private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
} // namespace Vulkan::Temporal
