// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <array>
#include <initializer_list>
#include <span>
#include "video_core/vulkan_common/vulkan_wrapper.h"

namespace Vulkan {
class MemoryAllocator;
class Device;

namespace Temporal {
constexpr VkImageSubresourceRange ColorRange{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
bool SameSize(VkExtent2D a, VkExtent2D b);
bool Requested(const char* key);
void Barrier(vk::CommandBuffer cmd);
void Transition(vk::CommandBuffer cmd, VkImage image, VkImageLayout from, VkImageLayout to);

/// Private images on the graphics queue. Never retain a borrowed guest image view for presentation.
struct Texture {
    vk::Image image;
    vk::ImageView view;
    VkExtent2D size{};
    VkFormat format{};
    Texture() = default;
    Texture(const Device& device, MemoryAllocator& allocator, VkExtent2D extent, VkFormat format);
    void Discard(vk::CommandBuffer cmd) const;
};

/// Push sampled views followed by storage views. Each dispatch captures its own descriptors.
class Pass {
public:
    Pass(const Device& device, std::span<const u32> code, u32 reads, u32 writes, u32 bytes,
         std::initializer_list<u32> specialization = {});
    static bool Supported(const Device& device);
    struct Sample {
        VkImageView view;
        bool linear{};
    };
    template <class Params>
    void Run(vk::CommandBuffer cmd, VkExtent2D size, const Params& data,
             std::initializer_list<Sample> sampled, std::initializer_list<VkImageView> storage) const {
        Execute(cmd, size, &data, sizeof(data), sampled, storage);
    }
private:
    void Execute(vk::CommandBuffer cmd, VkExtent2D size, const void* data, u32 bytes,
                 std::initializer_list<Sample> sampled,
                 std::initializer_list<VkImageView> storage) const;
    PFN_vkCmdPushDescriptorSetKHR push{};
    u32 input_count{};
    u32 output_count{};
    u32 push_size{};
    vk::Sampler nearest;
    vk::Sampler linear;
    vk::DescriptorSetLayout descriptors;
    vk::PipelineLayout layout;
    vk::Pipeline pipeline;
};
} // namespace Temporal
} // namespace Vulkan
