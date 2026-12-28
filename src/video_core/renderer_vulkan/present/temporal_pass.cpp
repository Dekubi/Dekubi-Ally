// SPDX-License-Identifier: GPL-3.0-or-later
#include <cstdlib>
#include <string_view>
#include "common/assert.h"
#include "video_core/renderer_vulkan/present/temporal_pass.h"
#include "video_core/renderer_vulkan/present/util.h"
#include "video_core/renderer_vulkan/vk_shader_util.h"
#include "video_core/vulkan_common/vulkan_device.h"
#include "video_core/vulkan_common/vulkan_memory_allocator.h"

namespace Vulkan::Temporal {
bool SameSize(VkExtent2D a, VkExtent2D b) {
    return a.width == b.width && a.height == b.height;
}

bool Requested(const char* key) {
    const char* value = std::getenv(key);
    return value && std::string_view{value} == "1";
}

void Barrier(vk::CommandBuffer cmd) {
    const VkMemoryBarrier memory{
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .pNext = nullptr,
        .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
    };
    cmd.PipelineBarrier(VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                        0, memory, {}, {});
}

void Transition(vk::CommandBuffer cmd, VkImage image, VkImageLayout from, VkImageLayout to) {
    constexpr VkAccessFlags access = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    const VkImageMemoryBarrier barrier{
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .pNext = nullptr,
        .srcAccessMask = from == VK_IMAGE_LAYOUT_UNDEFINED ? 0u : access,
        .dstAccessMask = access,
        .oldLayout = from,
        .newLayout = to,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = image,
        .subresourceRange = ColorRange,
    };
    cmd.PipelineBarrier(VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                        0, {}, {}, barrier);
}

Texture::Texture(const Device& device, MemoryAllocator& allocator, VkExtent2D extent, VkFormat fmt)
    : size{extent}, format{fmt} {
    image = allocator.CreateImage({
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = fmt,
        .extent = {size.width, size.height, 1},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                 VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    });
    view = device.GetLogical().CreateImageView({
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = *image,
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = fmt,
        .subresourceRange = ColorRange,
    });
}

void Texture::Discard(vk::CommandBuffer cmd) const {
    Transition(cmd, *image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
}

namespace {
PFN_vkCmdPushDescriptorSetKHR PushFunction(const Device& device) {
    const auto proc = device.GetDispatchLoader().vkGetDeviceProcAddr;
    if (!proc || !device.IsKhrPushDescriptorSupported() || device.MaxPushDescriptors() < 8) {
        return nullptr;
    }
    return reinterpret_cast<PFN_vkCmdPushDescriptorSetKHR>(
        proc(*device.GetLogical(), "vkCmdPushDescriptorSetKHR"));
}
} // namespace

bool Pass::Supported(const Device& device) {
    return PushFunction(device) != nullptr;
}

Pass::Pass(const Device& device, std::span<const u32> code, u32 reads, u32 writes, u32 bytes,
           std::initializer_list<u32> specialization)
    : push{PushFunction(device)}, input_count{reads}, output_count{writes}, push_size{bytes},
      nearest{CreateNearestNeighborSampler(device)}, linear{CreateBilinearSampler(device)} {
    std::array<VkDescriptorSetLayoutBinding, 8> bindings{};
    if (!push || reads + writes > bindings.size()) {
        throw vk::Exception(VK_ERROR_FEATURE_NOT_PRESENT);
    }
    for (u32 i = 0; i < reads + writes; ++i) {
        bindings[i] = {i, i < reads ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER
                                   : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                       1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    }
    descriptors = device.GetLogical().CreateDescriptorSetLayout({
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR,
        .bindingCount = reads + writes,
        .pBindings = bindings.data(),
    });
    const VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, bytes};
    const VkDescriptorSetLayout set = *descriptors;
    layout = device.GetLogical().CreatePipelineLayout({
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1,
        .pSetLayouts = &set,
        .pushConstantRangeCount = 1,
        .pPushConstantRanges = &range,
    });
    const auto shader = BuildShader(device, code);
    if (specialization.size() == 0) {
        pipeline = CreateWrappedComputePipeline(device, layout, *shader);
        return;
    }
    std::array<VkSpecializationMapEntry, 8> constants{};
    if (specialization.size() > constants.size()) throw vk::Exception(VK_ERROR_INITIALIZATION_FAILED);
    for (u32 i = 0; i < specialization.size(); ++i) {
        constants[i] = {i, i * static_cast<u32>(sizeof(u32)), sizeof(u32)};
    }
    const VkSpecializationInfo info{static_cast<u32>(specialization.size()), constants.data(),
                                    specialization.size() * sizeof(u32), specialization.begin()};
    pipeline = device.GetLogical().CreateComputePipeline(VkComputePipelineCreateInfo{
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_COMPUTE_BIT,
            .module = *shader,
            .pName = "main",
            .pSpecializationInfo = &info,
        },
        .layout = *layout,
    });
}

void Pass::Execute(vk::CommandBuffer cmd, VkExtent2D size, const void* data, u32 bytes,
                   std::initializer_list<Sample> sampled,
                   std::initializer_list<VkImageView> storage) const {
    ASSERT(sampled.size() == input_count && storage.size() == output_count && bytes == push_size);
    std::array<VkDescriptorImageInfo, 8> images{};
    std::array<VkWriteDescriptorSet, 8> writes{};
    u32 count{};
    for (const auto& sample : sampled) {
        images[count++] = {sample.linear ? *linear : *nearest, sample.view, VK_IMAGE_LAYOUT_GENERAL};
    }
    for (const auto view : storage) {
        images[count++] = {VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL};
    }
    for (u32 i = 0; i < count; ++i) {
        writes[i] = VkWriteDescriptorSet{
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstBinding = i,
            .descriptorCount = 1,
            .descriptorType = i < input_count ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER
                                              : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
            .pImageInfo = &images[i],
        };
    }
    cmd.BindPipeline(VK_PIPELINE_BIND_POINT_COMPUTE, *pipeline);
    push(*cmd, VK_PIPELINE_BIND_POINT_COMPUTE, *layout, 0, count, writes.data());
    cmd.PushConstants(*layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, bytes, data);
    cmd.Dispatch((size.width + 7) / 8, (size.height + 7) / 8, 1);
    Barrier(cmd);
}
} // namespace Vulkan::Temporal
