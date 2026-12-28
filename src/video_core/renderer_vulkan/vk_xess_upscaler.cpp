// SPDX-FileCopyrightText: Copyright 2026 Dekubi Ally Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "video_core/renderer_vulkan/vk_xess_upscaler.h"

#include <array>
#include <filesystem>
#include <mutex>

#include "common/fs/path_util.h"
#include "common/logging.h"
#include "common/settings.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/vulkan_common/vulkan_device.h"
#include "video_core/vulkan_common/vulkan_memory_allocator.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <xess/xess.h>
#include <xess/xess_vk.h>
#endif

#include "video_core/vulkan_common/vendor_module.h"

namespace Vulkan {
namespace {

constexpr VkFormat OUTPUT_FORMAT = VK_FORMAT_R16G16B16A16_SFLOAT;

VkImageMemoryBarrier Barrier(const XessUpscaler::Image& img, VkAccessFlags src_access,
                             VkAccessFlags dst_access, VkImageLayout old_layout,
                             VkImageLayout new_layout) {
    VkImageSubresourceRange range = img.range;
    range.aspectMask = img.barrier_aspect;
    return VkImageMemoryBarrier{
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .pNext = nullptr,
        .srcAccessMask = src_access,
        .dstAccessMask = dst_access,
        .oldLayout = old_layout,
        .newLayout = new_layout,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = img.image,
        .subresourceRange = range,
    };
}

#ifdef _WIN32
struct XessApi {
    HMODULE module{};
    decltype(&::xessGetVersion) get_version{};
    decltype(&::xessVKCreateContext) vk_create_context{};
    decltype(&::xessVKInit) vk_init{};
    decltype(&::xessVKExecute) vk_execute{};
    decltype(&::xessDestroyContext) destroy_context{};
    decltype(&::xessSetVelocityScale) set_velocity_scale{};
    decltype(&::xessSetJitterScale) set_jitter_scale{};
    bool loaded{};

    static const XessApi& Get() {
        static const XessApi api = [] {
            XessApi out{};
            std::vector<std::filesystem::path> candidates;
            const auto user_xess = Common::FS::GetEdenPath(Common::FS::EdenPath::XessDir);
            candidates.push_back(user_xess / L"libxess.dll");
            wchar_t exe_buf[MAX_PATH]{};
            if (GetModuleFileNameW(nullptr, exe_buf, MAX_PATH) > 0) {
                const auto exe_dir = std::filesystem::path(exe_buf).parent_path();
                candidates.push_back(exe_dir / L"user" / L"xess" / L"libxess.dll");
                candidates.push_back(exe_dir / L"xess" / L"libxess.dll");
                candidates.push_back(exe_dir / L"libxess.dll");
            }
            for (const auto& path : candidates) {
                std::error_code ec;
                if (!std::filesystem::exists(path, ec)) {
                    continue;
                }
                HMODULE mod = VendorModule::Load(path, VendorModule::Publisher::Intel);
                if (!mod) {
                    continue;
                }
                out.module = mod;
                out.get_version =
                    reinterpret_cast<decltype(out.get_version)>(GetProcAddress(mod, "xessGetVersion"));
                out.vk_create_context = reinterpret_cast<decltype(out.vk_create_context)>(
                    GetProcAddress(mod, "xessVKCreateContext"));
                out.vk_init =
                    reinterpret_cast<decltype(out.vk_init)>(GetProcAddress(mod, "xessVKInit"));
                out.vk_execute =
                    reinterpret_cast<decltype(out.vk_execute)>(GetProcAddress(mod, "xessVKExecute"));
                out.destroy_context = reinterpret_cast<decltype(out.destroy_context)>(
                    GetProcAddress(mod, "xessDestroyContext"));
                out.set_velocity_scale = reinterpret_cast<decltype(out.set_velocity_scale)>(
                    GetProcAddress(mod, "xessSetVelocityScale"));
                out.set_jitter_scale = reinterpret_cast<decltype(out.set_jitter_scale)>(
                    GetProcAddress(mod, "xessSetJitterScale"));
                if (out.vk_create_context && out.vk_init && out.vk_execute && out.destroy_context) {
                    out.loaded = true;
                    xess_version_t ver{};
                    if (out.get_version && out.get_version(&ver) == XESS_RESULT_SUCCESS) {
                        LOG_INFO(Render_Vulkan, "Loaded Intel XeSS {}.{}.{} from {}", ver.major,
                                 ver.minor, ver.patch, Common::FS::PathToUTF8String(path));
                    } else {
                        LOG_INFO(Render_Vulkan, "Loaded Intel XeSS from {}",
                                 Common::FS::PathToUTF8String(path));
                    }
                    break;
                }
                FreeLibrary(mod);
                out = {};
            }
            return out;
        }();
        return api;
    }
};

xess_quality_settings_t PickXessQuality(VkExtent2D render_size, VkExtent2D upscale_size) {
    switch (Settings::values.nvidia_dlss_quality.GetValue()) {
    case Settings::NvidiaDlssQuality::Native:
        return XESS_QUALITY_SETTING_AA;
    case Settings::NvidiaDlssQuality::UltraQuality:
        return XESS_QUALITY_SETTING_ULTRA_QUALITY;
    case Settings::NvidiaDlssQuality::Quality:
        return XESS_QUALITY_SETTING_QUALITY;
    case Settings::NvidiaDlssQuality::Balanced:
        return XESS_QUALITY_SETTING_BALANCED;
    case Settings::NvidiaDlssQuality::Performance:
        return XESS_QUALITY_SETTING_PERFORMANCE;
    case Settings::NvidiaDlssQuality::UltraPerformance:
        return XESS_QUALITY_SETTING_ULTRA_PERFORMANCE;
    case Settings::NvidiaDlssQuality::Automatic:
    default:
        break;
    }
    if (render_size.height == 0 || upscale_size.height == 0) {
        return XESS_QUALITY_SETTING_QUALITY;
    }
    const f32 ratio = static_cast<f32>(upscale_size.height) / static_cast<f32>(render_size.height);
    if (ratio <= 1.05f) {
        return XESS_QUALITY_SETTING_AA;
    }
    if (ratio <= 1.35f) {
        return XESS_QUALITY_SETTING_ULTRA_QUALITY;
    }
    if (ratio <= 1.55f) {
        return XESS_QUALITY_SETTING_QUALITY;
    }
    if (ratio <= 1.80f) {
        return XESS_QUALITY_SETTING_BALANCED;
    }
    if (ratio <= 2.25f) {
        return XESS_QUALITY_SETTING_PERFORMANCE;
    }
    return XESS_QUALITY_SETTING_ULTRA_PERFORMANCE;
}
#endif

} // namespace

bool XessUpscaler::IsAvailable() {
#ifdef _WIN32
    return XessApi::Get().loaded;
#else
    return false;
#endif
}

XessUpscaler::XessUpscaler(const Device& device_, Scheduler& scheduler_,
                           MemoryAllocator& memory_allocator_)
    : device{device_}, scheduler{scheduler_}, memory_allocator{memory_allocator_} {
#ifdef _WIN32
    const auto& api = XessApi::Get();
    if (!api.loaded) {
        throw vk::Exception(VK_ERROR_FEATURE_NOT_PRESENT);
    }
    xess_context_handle_t ctx{};
    const xess_result_t res = api.vk_create_context(
        device.GetInstance(), static_cast<VkPhysicalDevice>(device.GetPhysical()),
        *device.GetLogical(), &ctx);
    if (res != XESS_RESULT_SUCCESS || !ctx) {
        LOG_WARNING(Render_Vulkan, "Intel XeSS xessVKCreateContext failed (code {})",
                    static_cast<int>(res));
        throw vk::Exception(VK_ERROR_INITIALIZATION_FAILED);
    }
    context = ctx;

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
    LOG_INFO(Render_Vulkan, "Intel XeSS Vulkan context created successfully");
#else
    throw vk::Exception(VK_ERROR_FEATURE_NOT_PRESENT);
#endif
}

XessUpscaler::~XessUpscaler() {
#ifdef _WIN32
    if (context) {
        scheduler.Finish();
        const auto& api = XessApi::Get();
        if (api.destroy_context) {
            api.destroy_context(static_cast<xess_context_handle_t>(context));
        }
        context = nullptr;
    }
#endif
}

void XessUpscaler::CreateOutput(VkExtent2D upscale_size) {
    if (output_image) {
        scheduler.Finish();
    }
    output_image = memory_allocator.CreateImage(VkImageCreateInfo{
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = OUTPUT_FORMAT,
        .extent = {upscale_size.width, upscale_size.height, 1},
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
    output_view = device.GetLogical().CreateImageView(VkImageViewCreateInfo{
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .image = *output_image,
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = OUTPUT_FORMAT,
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
    scheduler.RequestOutsideRenderPassOperationContext();
    scheduler.Record([image = *output_image](vk::CommandBuffer cmdbuf) {
        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                               VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0,
                               VkImageMemoryBarrier{
                                   .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                   .pNext = nullptr,
                                   .srcAccessMask = 0,
                                   .dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
                                   .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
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
                               });
    });
}

bool XessUpscaler::Upscale(const Inputs& in) {
#ifdef _WIN32
    if (failed.load(std::memory_order_relaxed) || !context) {
        return false;
    }
    const auto& api = XessApi::Get();
    const xess_quality_settings_t quality = PickXessQuality(in.render_size, in.upscale_size);
    u32 flags = XESS_INIT_FLAG_NONE;
    if (!in.hdr) {
        flags |= XESS_INIT_FLAG_LDR_INPUT_COLOR;
    } else {
        flags |= XESS_INIT_FLAG_ENABLE_AUTOEXPOSURE;
    }
    if (in.depth_inverted) {
        flags |= XESS_INIT_FLAG_INVERTED_DEPTH;
    }

    const bool extent_changed = !output_image || in.render_size.width != render_extent.width ||
                                in.render_size.height != render_extent.height ||
                                in.upscale_size.width != upscale_extent.width ||
                                in.upscale_size.height != upscale_extent.height;
    const bool needs_init =
        !initialized || extent_changed || flags != init_flags_used ||
        static_cast<u32>(quality) != quality_used;

    if (needs_init) {
        scheduler.Finish();
        if (extent_changed) {
            CreateOutput(in.upscale_size);
            render_extent = in.render_size;
            upscale_extent = in.upscale_size;
        }
        xess_vk_init_params_t params{};
        params.outputResolution = {in.upscale_size.width, in.upscale_size.height};
        params.qualitySetting = quality;
        params.initFlags = flags;
        const xess_result_t res =
            api.vk_init(static_cast<xess_context_handle_t>(context), &params);
        if (res != XESS_RESULT_SUCCESS) {
            LOG_WARNING(Render_Vulkan,
                        "Intel XeSS xessVKInit failed (code {}) for {}x{} -> {}x{}; falling back",
                        static_cast<int>(res), in.render_size.width, in.render_size.height,
                        in.upscale_size.width, in.upscale_size.height);
            failed.store(true, std::memory_order_relaxed);
            return false;
        }
        if (api.set_velocity_scale) {
            api.set_velocity_scale(static_cast<xess_context_handle_t>(context),
                                   in.motion_vector_scale[0], in.motion_vector_scale[1]);
        }
        if (api.set_jitter_scale) {
            api.set_jitter_scale(static_cast<xess_context_handle_t>(context), 1.0f, 1.0f);
        }
        init_flags_used = flags;
        quality_used = static_cast<u32>(quality);
        initialized = true;
        LOG_INFO(Render_Vulkan, "Intel XeSS initialized: {}x{} -> {}x{} (quality={}, flags={:#x})",
                 in.render_size.width, in.render_size.height, in.upscale_size.width,
                 in.upscale_size.height, static_cast<int>(quality), flags);
    }

    const bool reset = in.reset || needs_init;
    const u64 index = frame_index++;
    scheduler.RequestOutsideRenderPassOperationContext();
    scheduler.Record([this, in, reset, index, output_image_handle = *output_image,
                      output_view_handle = *output_view](vk::CommandBuffer cmdbuf) {
        const auto& xapi = XessApi::Get();
        constexpr VkAccessFlags WRITES =
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
            VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;

        const std::array to_read{
            Barrier(in.color, WRITES, VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_GENERAL,
                    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL),
            Barrier(in.depth, WRITES, VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_GENERAL,
                    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL),
            Barrier(in.motion_vectors, WRITES, VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_GENERAL,
                    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL),
        };
        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                               VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, {}, {}, to_read);

        auto to_xess_img = [](const Image& img, VkExtent2D ext) {
            xess_vk_image_view_info info{};
            info.imageView = img.view;
            info.image = img.image;
            info.subresourceRange = img.range;
            info.format = img.format;
            info.width = ext.width;
            info.height = ext.height;
            return info;
        };

        xess_vk_execute_params_t exec{};
        exec.colorTexture = to_xess_img(in.color, in.render_size);
        exec.velocityTexture = to_xess_img(in.motion_vectors, in.render_size);
        exec.depthTexture = to_xess_img(in.depth, in.render_size);
        exec.outputTexture = xess_vk_image_view_info{
            .imageView = output_view_handle,
            .image = output_image_handle,
            .subresourceRange =
                {
                    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                    .baseMipLevel = 0,
                    .levelCount = 1,
                    .baseArrayLayer = 0,
                    .layerCount = 1,
                },
            .format = OUTPUT_FORMAT,
            .width = in.upscale_size.width,
            .height = in.upscale_size.height,
        };
        exec.jitterOffsetX = in.jitter[0];
        exec.jitterOffsetY = in.jitter[1];
        exec.exposureScale = 1.0f;
        exec.resetHistory = reset ? 1u : 0u;
        exec.inputWidth = in.render_size.width;
        exec.inputHeight = in.render_size.height;

        const xess_result_t res =
            xapi.vk_execute(static_cast<xess_context_handle_t>(context), *cmdbuf, &exec);
        if (res != XESS_RESULT_SUCCESS) {
            LOG_WARNING(Render_Vulkan, "Intel XeSS xessVKExecute failed (code {}) at frame {}",
                        static_cast<int>(res), index);
            failed.store(true, std::memory_order_relaxed);
        } else if (index % 120 == 0 || reset) {
            LOG_INFO(Render_Vulkan,
                     "Ocarina Intel XeSS evaluated frame={} {}x{} -> {}x{} reset={} jitter=({:.3f},{:.3f})",
                     index, in.render_size.width, in.render_size.height, in.upscale_size.width,
                     in.upscale_size.height, reset, in.jitter[0], in.jitter[1]);
        }

        const std::array to_general{
            Barrier(in.color, VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT,
                    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL),
            Barrier(in.depth, VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT,
                    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL),
            Barrier(in.motion_vectors, VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT,
                    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL),
            VkImageMemoryBarrier{
                .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                .pNext = nullptr,
                .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
                .dstAccessMask = VK_ACCESS_SHADER_READ_BIT,
                .oldLayout = VK_IMAGE_LAYOUT_GENERAL,
                .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = output_image_handle,
                .subresourceRange =
                    {
                        .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                        .baseMipLevel = 0,
                        .levelCount = 1,
                        .baseArrayLayer = 0,
                        .layerCount = 1,
                    },
            },
        };
        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                               VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, {}, {}, to_general);
    });
    return !failed.load(std::memory_order_relaxed);
#else
    return false;
#endif
}

} // namespace Vulkan
