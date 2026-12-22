// SPDX-FileCopyrightText: Copyright 2026 Dekubi Ally Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "video_core/renderer_vulkan/vk_pssr_upscaler.h"

#include <array>
#include <cstring>

#include "common/logging.h"
#include "video_core/host_shaders/pssr_spectral_sharpen_comp_spv.h"
#include "video_core/host_shaders/pssr_temporal_upscale_comp_spv.h"
#include "video_core/renderer_vulkan/vk_compute_pass.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/vulkan_common/vulkan_device.h"
#include "video_core/vulkan_common/vulkan_memory_allocator.h"

namespace Vulkan {
namespace {

constexpr VkFormat HISTORY_FORMAT = VK_FORMAT_R16G16B16A16_SFLOAT;

struct TemporalPushConstants {
    f32 render_width;
    f32 render_height;
    f32 upscale_width;
    f32 upscale_height;
    f32 jitter_x;
    f32 jitter_y;
    f32 reset;
    f32 has_reactive;
};

struct SharpenPushConstants {
    f32 upscale_width;
    f32 upscale_height;
    f32 sharpness;
    f32 pad;
};

constexpr std::array<VkDescriptorSetLayoutBinding, 6> TEMPORAL_BINDINGS{{
    {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
    {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
    {2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
    {3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
    {4, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
    {5, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
}};

constexpr std::array<VkDescriptorUpdateTemplateEntry, 6> TEMPORAL_TEMPLATES{{
    {0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 0 * sizeof(DescriptorUpdateEntry),
     sizeof(DescriptorUpdateEntry)},
    {1, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1 * sizeof(DescriptorUpdateEntry),
     sizeof(DescriptorUpdateEntry)},
    {2, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2 * sizeof(DescriptorUpdateEntry),
     sizeof(DescriptorUpdateEntry)},
    {3, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 3 * sizeof(DescriptorUpdateEntry),
     sizeof(DescriptorUpdateEntry)},
    {4, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 4 * sizeof(DescriptorUpdateEntry),
     sizeof(DescriptorUpdateEntry)},
    {5, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 5 * sizeof(DescriptorUpdateEntry),
     sizeof(DescriptorUpdateEntry)},
}};

constexpr DescriptorBankInfo TEMPORAL_BANK{
    .uniform_buffers = 0,
    .storage_buffers = 0,
    .texture_buffers = 0,
    .image_buffers = 0,
    .textures = 5,
    .images = 1,
    .score = 6,
};

constexpr VkPushConstantRange TEMPORAL_PC_RANGE{
    .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
    .offset = 0,
    .size = sizeof(TemporalPushConstants),
};

constexpr std::array<VkDescriptorSetLayoutBinding, 2> SHARPEN_BINDINGS{{
    {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
    {1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
}};

constexpr std::array<VkDescriptorUpdateTemplateEntry, 2> SHARPEN_TEMPLATES{{
    {0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 0 * sizeof(DescriptorUpdateEntry),
     sizeof(DescriptorUpdateEntry)},
    {1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1 * sizeof(DescriptorUpdateEntry),
     sizeof(DescriptorUpdateEntry)},
}};

constexpr DescriptorBankInfo SHARPEN_BANK{
    .uniform_buffers = 0,
    .storage_buffers = 0,
    .texture_buffers = 0,
    .image_buffers = 0,
    .textures = 1,
    .images = 1,
    .score = 2,
};

constexpr VkPushConstantRange SHARPEN_PC_RANGE{
    .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
    .offset = 0,
    .size = sizeof(SharpenPushConstants),
};

VkImageMemoryBarrier GeneralBarrier(VkImage image, VkAccessFlags src_access,
                                    VkAccessFlags dst_access,
                                    VkImageLayout old_layout = VK_IMAGE_LAYOUT_GENERAL) {
    return VkImageMemoryBarrier{
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .pNext = nullptr,
        .srcAccessMask = src_access,
        .dstAccessMask = dst_access,
        .oldLayout = old_layout,
        .newLayout = VK_IMAGE_LAYOUT_GENERAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = image,
        .subresourceRange =
            {
                .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                .baseMipLevel = 0,
                .levelCount = 1,
                .baseArrayLayer = 0,
                .layerCount = 1,
            },
    };
}

} // namespace

class PssrUpscaler::TemporalPass final : public ComputePass {
public:
    TemporalPass(const Device& device_, Scheduler& scheduler_, DescriptorPool& pool)
        : ComputePass(device_, scheduler_, pool, TEMPORAL_BINDINGS, TEMPORAL_TEMPLATES,
                      TEMPORAL_BANK, TEMPORAL_PC_RANGE, PSSR_TEMPORAL_UPSCALE_COMP_SPV) {}

    void Record(Scheduler& scheduler_, const DescriptorUpdateEntry* data, VkImage dst_image,
                const TemporalPushConstants& pc, VkExtent2D extent) {
        const VkDescriptorSet set = descriptor_allocator.Commit();
        device.GetLogical().UpdateDescriptorSet(set, *descriptor_template, data);
        scheduler_.Record([this, set, dst_image, pc, extent](vk::CommandBuffer cmdbuf) {
            cmdbuf.BindPipeline(VK_PIPELINE_BIND_POINT_COMPUTE, *pipeline);
            cmdbuf.BindDescriptorSets(VK_PIPELINE_BIND_POINT_COMPUTE, *layout, 0, set, {});
            cmdbuf.PushConstants(*layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
            cmdbuf.Dispatch((extent.width + 7) / 8, (extent.height + 7) / 8, 1);
            cmdbuf.PipelineBarrier(
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0,
                GeneralBarrier(dst_image, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT));
        });
    }
};

class PssrUpscaler::SharpenPass final : public ComputePass {
public:
    SharpenPass(const Device& device_, Scheduler& scheduler_, DescriptorPool& pool)
        : ComputePass(device_, scheduler_, pool, SHARPEN_BINDINGS, SHARPEN_TEMPLATES, SHARPEN_BANK,
                      SHARPEN_PC_RANGE, PSSR_SPECTRAL_SHARPEN_COMP_SPV) {}

    void Record(Scheduler& scheduler_, const DescriptorUpdateEntry* data, VkImage dst_image,
                const SharpenPushConstants& pc, VkExtent2D extent) {
        const VkDescriptorSet set = descriptor_allocator.Commit();
        device.GetLogical().UpdateDescriptorSet(set, *descriptor_template, data);
        scheduler_.Record([this, set, dst_image, pc, extent](vk::CommandBuffer cmdbuf) {
            cmdbuf.BindPipeline(VK_PIPELINE_BIND_POINT_COMPUTE, *pipeline);
            cmdbuf.BindDescriptorSets(VK_PIPELINE_BIND_POINT_COMPUTE, *layout, 0, set, {});
            cmdbuf.PushConstants(*layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
            cmdbuf.Dispatch((extent.width + 7) / 8, (extent.height + 7) / 8, 1);
            cmdbuf.PipelineBarrier(
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0,
                GeneralBarrier(dst_image, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT));
        });
    }
};

PssrUpscaler::PssrUpscaler(const Device& device_, Scheduler& scheduler_,
                           MemoryAllocator& memory_allocator_, DescriptorPool& descriptor_pool,
                           ComputePassDescriptorQueue& descriptor_queue_)
    : device{device_}, scheduler{scheduler_}, memory_allocator{memory_allocator_},
      descriptor_queue{descriptor_queue_} {
    const auto make_sampler = [&](VkFilter filter) {
        return device.GetLogical().CreateSampler(VkSamplerCreateInfo{
            .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
            .magFilter = filter,
            .minFilter = filter,
            .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
            .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
            .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
            .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
            .mipLodBias = 0.0f,
            .anisotropyEnable = VK_FALSE,
            .maxAnisotropy = 1.0f,
            .compareEnable = VK_FALSE,
            .compareOp = VK_COMPARE_OP_ALWAYS,
            .minLod = 0.0f,
            .maxLod = 0.0f,
            .borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK,
            .unnormalizedCoordinates = VK_FALSE,
        });
    };
    point_sampler = make_sampler(VK_FILTER_NEAREST);
    linear_sampler = make_sampler(VK_FILTER_LINEAR);
    temporal_pass = std::make_unique<TemporalPass>(device, scheduler, descriptor_pool);
    sharpen_pass = std::make_unique<SharpenPass>(device, scheduler, descriptor_pool);
    default_reactive = CreateTexture(VK_FORMAT_R8_UNORM, 1, 1);

    scheduler.RequestOutsideRenderPassOperationContext();
    scheduler.Record([img = *default_reactive.image](vk::CommandBuffer cmdbuf) {
        constexpr VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                               GeneralBarrier(img, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                                              VK_IMAGE_LAYOUT_UNDEFINED));
        cmdbuf.ClearColorImage(img, VK_IMAGE_LAYOUT_GENERAL, VkClearColorValue{}, range);
        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                               0, GeneralBarrier(img, VK_ACCESS_TRANSFER_WRITE_BIT,
                                                 VK_ACCESS_SHADER_READ_BIT));
    });
    LOG_INFO(Render_Vulkan, "Custom Native Vulkan PSSR / FSR4-Style Temporal Upscaler initialized");
}

PssrUpscaler::~PssrUpscaler() = default;

PssrUpscaler::Texture PssrUpscaler::CreateTexture(VkFormat format, u32 width, u32 height) {
    Texture tex{};
    tex.image = memory_allocator.CreateImage(VkImageCreateInfo{
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = format,
        .extent = {width, height, 1},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                 VK_IMAGE_USAGE_TRANSFER_DST_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .queueFamilyIndexCount = 0,
        .pQueueFamilyIndices = nullptr,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    });
    tex.view = device.GetLogical().CreateImageView(VkImageViewCreateInfo{
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .image = *tex.image,
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = format,
        .components = {},
        .subresourceRange =
            {
                .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                .baseMipLevel = 0,
                .levelCount = 1,
                .baseArrayLayer = 0,
                .layerCount = 1,
            },
    });
    return tex;
}

void PssrUpscaler::CreateResources(VkExtent2D upscale_size) {
    if (output_image) {
        scheduler.Finish();
    }
    history[0] = CreateTexture(HISTORY_FORMAT, upscale_size.width, upscale_size.height);
    history[1] = CreateTexture(HISTORY_FORMAT, upscale_size.width, upscale_size.height);
    auto out = CreateTexture(HISTORY_FORMAT, upscale_size.width, upscale_size.height);
    output_image = std::move(out.image);
    output_view = std::move(out.view);
    upscale_extent = upscale_size;
    first_frame = true;

    scheduler.RequestOutsideRenderPassOperationContext();
    scheduler.Record([h0 = *history[0].image, h1 = *history[1].image,
                      out_img = *output_image](vk::CommandBuffer cmdbuf) {
        constexpr VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        const std::array to_clear{
            GeneralBarrier(h0, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED),
            GeneralBarrier(h1, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED),
            GeneralBarrier(out_img, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED),
        };
        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                               {}, {}, to_clear);
        cmdbuf.ClearColorImage(h0, VK_IMAGE_LAYOUT_GENERAL, VkClearColorValue{}, range);
        cmdbuf.ClearColorImage(h1, VK_IMAGE_LAYOUT_GENERAL, VkClearColorValue{}, range);
        cmdbuf.ClearColorImage(out_img, VK_IMAGE_LAYOUT_GENERAL, VkClearColorValue{}, range);
        const std::array to_compute{
            GeneralBarrier(h0, VK_ACCESS_TRANSFER_WRITE_BIT,
                           VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT),
            GeneralBarrier(h1, VK_ACCESS_TRANSFER_WRITE_BIT,
                           VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT),
            GeneralBarrier(out_img, VK_ACCESS_TRANSFER_WRITE_BIT,
                           VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT),
        };
        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                               0, {}, {}, to_compute);
    });
}

void PssrUpscaler::Upscale(const Inputs& in) {
    if (!output_image || in.upscale_size.width != upscale_extent.width ||
        in.upscale_size.height != upscale_extent.height) {
        CreateResources(in.upscale_size);
    }

    const bool reset = in.reset || first_frame;
    const u32 dst_idx = frame_parity;
    const u32 src_idx = 1u - frame_parity;
    frame_parity = src_idx;
    first_frame = false;

    const TemporalPushConstants tpc{
        .render_width = static_cast<f32>(in.render_size.width),
        .render_height = static_cast<f32>(in.render_size.height),
        .upscale_width = static_cast<f32>(in.upscale_size.width),
        .upscale_height = static_cast<f32>(in.upscale_size.height),
        .jitter_x = in.jitter[0],
        .jitter_y = in.jitter[1],
        .reset = reset ? 1.0f : 0.0f,
        .has_reactive = in.reactive_mask != VK_NULL_HANDLE ? 1.0f : 0.0f,
    };

    scheduler.RequestOutsideRenderPassOperationContext();
    descriptor_queue.Acquire(scheduler, 6);
    descriptor_queue.AddSampledImage(in.color, *linear_sampler);
    descriptor_queue.AddSampledImage(in.depth, *point_sampler);
    descriptor_queue.AddSampledImage(in.motion_vectors, *point_sampler);
    descriptor_queue.AddSampledImage(*history[src_idx].view, *linear_sampler);
    descriptor_queue.AddSampledImage(
        in.reactive_mask != VK_NULL_HANDLE ? in.reactive_mask : *default_reactive.view,
        *linear_sampler);
    descriptor_queue.AddImage(*history[dst_idx].view);
    temporal_pass->Record(scheduler, descriptor_queue.UpdateData(), *history[dst_idx].image, tpc,
                          in.upscale_size);

    const SharpenPushConstants spc{
        .upscale_width = static_cast<f32>(in.upscale_size.width),
        .upscale_height = static_cast<f32>(in.upscale_size.height),
        .sharpness = in.sharpness,
        .pad = 0.0f,
    };
    descriptor_queue.Acquire(scheduler, 2);
    descriptor_queue.AddSampledImage(*history[dst_idx].view, *point_sampler);
    descriptor_queue.AddImage(*output_view);
    sharpen_pass->Record(scheduler, descriptor_queue.UpdateData(), *output_image, spc,
                         in.upscale_size);

    const u64 idx = frame_index++;
    if (idx % 120 == 0 || reset) {
        LOG_INFO(Render_Vulkan,
                 "Ocarina Custom PSSR/FSR4-Vulkan evaluated frame={} {}x{} -> {}x{} reset={} "
                 "reactive={} jitter=({:.3f},{:.3f})",
                 idx, in.render_size.width, in.render_size.height, in.upscale_size.width,
                 in.upscale_size.height, reset, in.reactive_mask != VK_NULL_HANDLE, in.jitter[0],
                 in.jitter[1]);
    }
}

} // namespace Vulkan
