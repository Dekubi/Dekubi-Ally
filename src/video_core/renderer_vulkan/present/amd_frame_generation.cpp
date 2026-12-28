// SPDX-License-Identifier: GPL-3.0-or-later
// FidelityFX 2.4 provider setup and PrepareV2 adapted from MKW-THWOMP 0.4.0 vk_fsr_fg.cpp.
#include "video_core/renderer_vulkan/present/amd_frame_generation.h"
#include "common/logging.h"
#include "video_core/vulkan_common/ffx_files.h"
#include "video_core/vulkan_common/vendor_module.h"
#include "video_core/vulkan_common/vulkan_device.h"

#ifdef _WIN32
#include "api/include/ffx_api.h"
#include "api/include/vk/ffx_api_vk.h"
// The SDK spells its own deprecation pragmas as unexpanded macro names on clang-cl.
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunknown-pragmas"
#endif
#include "framegeneration/include/ffx_framegeneration.h"
#if defined(__clang__)
#pragma clang diagnostic pop
#endif
#endif

namespace Vulkan::Temporal {
struct AmdFrameGeneration::Impl {
    VkExtent2D size{};
    VkFormat format{};
    Texture result;
    bool ready{};
#ifdef _WIN32
    HMODULE provider{};
    HMODULE loader{};
    PfnFfxCreateContext create{};
    PfnFfxDestroyContext destroy{};
    PfnFfxConfigure configure{};
    PfnFfxDispatch dispatch{};
    ffxContext context{};
    u64 sequence{};

    ~Impl() {
        if (context && destroy) destroy(&context, nullptr);
        if (loader) FreeLibrary(loader);
        if (provider) FreeLibrary(provider);
    }

    bool Start(const Device& device) {
        const auto dir = FfxRuntime::Folder();
        const auto library = dir / L"amd_fidelityfx_framegeneration_vk.dll";
        const auto api = dir / L"amd_fidelityfx_loader_vk.dll";
        using VendorModule::Publisher;
        if (!VendorModule::TrustedPlugins(dir, Publisher::Amd) ||
            !VendorModule::Trusted(library, Publisher::Amd) ||
            !VendorModule::Trusted(api, Publisher::Amd)) {
            return false;
        }
        provider = VendorModule::Load(library, Publisher::Amd);
        if (!provider) return false;
        loader = VendorModule::Load(api, Publisher::Amd);
        if (!loader) return false;
        create = reinterpret_cast<PfnFfxCreateContext>(GetProcAddress(loader, "ffxCreateContext"));
        destroy = reinterpret_cast<PfnFfxDestroyContext>(GetProcAddress(loader, "ffxDestroyContext"));
        configure = reinterpret_cast<PfnFfxConfigure>(GetProcAddress(loader, "ffxConfigure"));
        dispatch = reinterpret_cast<PfnFfxDispatch>(GetProcAddress(loader, "ffxDispatch"));
        if (!create || !destroy || !configure || !dispatch) return false;

        ffxCreateContextDescFrameGenerationVersion version{};
        version.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION_VERSION;
        version.version = FFX_FRAMEGENERATION_VERSION;
        ffxCreateBackendVKDesc backend{};
        backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_VK;
        backend.header.pNext = &version.header;
        backend.deviceContext = {*device.GetLogical(), static_cast<VkPhysicalDevice>(device.GetPhysical()),
                                 device.GetDispatchLoader().vkGetDeviceProcAddr};
        ffxCreateContextDescFrameGeneration desc{};
        desc.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION;
        desc.header.pNext = &backend.header;
        desc.displaySize = {size.width, size.height};
        desc.maxRenderSize = desc.displaySize;
        desc.backBufferFormat = ffxApiGetSurfaceFormatVK(format);
        const auto rc = create(&context, &desc.header, nullptr);
        if (rc != FFX_API_RETURN_OK || !context) {
            LOG_WARNING(Render_Vulkan, "AMD frame generation context failed ({})", static_cast<u32>(rc));
            return false;
        }
        return true;
    }

    static FfxApiResource Resource(VkImage image, VkExtent2D extent, VkFormat fmt, bool output) {
        FfxApiResource value{};
        value.resource = reinterpret_cast<void*>(image);
        value.description.type = FFX_API_RESOURCE_TYPE_TEXTURE2D;
        value.description.format = ffxApiGetSurfaceFormatVK(fmt);
        value.description.width = extent.width;
        value.description.height = extent.height;
        value.description.depth = 1;
        value.description.mipCount = 1;
        value.description.usage = output ? FFX_API_RESOURCE_USAGE_UAV : FFX_API_RESOURCE_USAGE_READ_ONLY;
        value.state = output ? FFX_API_RESOURCE_STATE_UNORDERED_ACCESS : FFX_API_RESOURCE_STATE_COMPUTE_READ;
        return value;
    }

    bool Run(vk::CommandBuffer cmd, const Snapshot& input, VkImage color, float elapsed_ms) {
        ffxConfigureDescFrameGeneration cfg{};
        cfg.header.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION;
        cfg.frameGenerationEnabled = true;
        cfg.flags = FFX_FRAMEGENERATION_FLAG_NO_SWAPCHAIN_CONTEXT_NOTIFY;
        cfg.generationRect = {0, 0, size.width, size.height};
        cfg.frameID = ++sequence;
        auto rc = configure(&context, &cfg.header);
        if (rc != FFX_API_RETURN_OK) {
            LOG_WARNING(Render_Vulkan, "AMD manual FG configure failed ({})", static_cast<u32>(rc));
            ready = false;
            return false;
        }
        const auto depth = *input.depth->image;
        const auto motion = *input.vectors->image;
        for (VkImage image : {depth, motion, color}) {
            Transition(cmd, image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        }
        result.Discard(cmd);
        ffxDispatchDescFrameGenerationPrepareV2 prep{};
        prep.header.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE_V2;
        prep.frameID = sequence;
        prep.commandList = *cmd;
        prep.renderSize = {input.size.width, input.size.height};
        prep.jitterOffset = {input.jitter[0], input.jitter[1]};
        prep.motionVectorScale = {1.0f, 1.0f};
        prep.frameTimeDelta = elapsed_ms;
        prep.reset = input.reset || sequence == 1;
        prep.cameraNear = 0.1f;
        prep.cameraFar = 10000.0f;
        prep.cameraFovAngleVertical = input.vertical_fov;
        prep.viewSpaceToMetersFactor = 1.0f;
        prep.cameraRight[0] = prep.cameraUp[1] = prep.cameraForward[2] = 1.0f;
        prep.depth = Resource(depth, input.size, input.depth->format, false);
        prep.motionVectors = Resource(motion, input.size, input.vectors->format, false);
        rc = dispatch(&context, &prep.header);
        ffxDispatchDescFrameGeneration generate{};
        if (rc == FFX_API_RETURN_OK) {
            Barrier(cmd);
            generate.header.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION;
            generate.commandList = *cmd;
            generate.frameID = sequence;
            generate.presentColor = Resource(color, size, format, false);
            generate.outputs[0] = Resource(*result.image, size, format, true);
            generate.numGeneratedFrames = 1;
            generate.reset = prep.reset;
            generate.backbufferTransferFunction = FFX_API_BACKBUFFER_TRANSFER_FUNCTION_SRGB;
            generate.minMaxLuminance[1] = 100.0f;
            generate.generationRect = cfg.generationRect;
            rc = dispatch(&context, &generate.header);
        }
        for (VkImage image : {depth, motion, color}) {
            Transition(cmd, image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
        }
        Barrier(cmd);
        if (rc != FFX_API_RETURN_OK) {
            LOG_WARNING(Render_Vulkan, "AMD frame generation dispatch failed ({})", static_cast<u32>(rc));
            ready = false;
            return false;
        }
        return !prep.reset && generate.numGeneratedFrames == 1;
    }
#endif
};

AmdFrameGeneration::AmdFrameGeneration(const Device& device, MemoryAllocator& allocator,
                                       VkExtent2D size, VkFormat format)
    : impl{std::make_unique<Impl>()} {
    impl->size = size;
    impl->format = format;
#ifdef _WIN32
    if ((format == VK_FORMAT_R8G8B8A8_UNORM || format == VK_FORMAT_B8G8R8A8_UNORM) &&
        impl->Start(device)) {
        impl->result = Texture{device, allocator, size, format};
        impl->ready = true;
    }
#else
    (void)device;
    (void)allocator;
#endif
}

AmdFrameGeneration::~AmdFrameGeneration() = default;
bool AmdFrameGeneration::Ready() const { return impl->ready; }
VkExtent2D AmdFrameGeneration::Size() const { return impl->size; }
VkFormat AmdFrameGeneration::Format() const { return impl->format; }

bool AmdFrameGeneration::Record(vk::CommandBuffer cmd, const Snapshot& inputs, VkImage color,
                                float elapsed_ms) {
#ifdef _WIN32
    return impl->ready && impl->Run(cmd, inputs, color, elapsed_ms);
#else
    return false;
#endif
}

void AmdFrameGeneration::Copy(vk::CommandBuffer cmd, VkImage destination) const {
    const VkImage source = *impl->result.image;
    Transition(cmd, source, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    Transition(cmd, destination, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    const VkImageCopy copy{
        .srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
        .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
        .extent = {impl->size.width, impl->size.height, 1},
    };
    cmd.CopyImage(source, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, destination,
                  VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, copy);
    Transition(cmd, destination, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
    Transition(cmd, source, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
}
} // namespace Vulkan::Temporal
