// SPDX-License-Identifier: GPL-3.0-or-later
// Parameter names and model codec adapted from MKW-THWOMP 0.4.0 vk_dlssnr.c.
// Use the typed NGX interfaces and the existing, signed Streamline device session.
#include <optional>
#include "common/logging.h"
#include "common/settings.h"
#include "video_core/host_shaders/temporal_nr_codec_comp_spv.h"
#include "video_core/renderer_vulkan/present/neural_rendering.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/vulkan_common/vulkan_device.h"

#ifdef DEKUBI_NGX_HEADERS
#include "video_core/vulkan_common/streamline.h"
#include "video_core/vulkan_common/vendor_module.h"
#include <nvsdk_ngx_vk.h>
#endif

namespace Vulkan::Temporal {
struct NeuralRendering::Impl {
    VkExtent2D extent;
    explicit Impl(VkExtent2D size) : extent{size} {}
#ifdef DEKUBI_NGX_HEADERS
    using Params = NVSDK_NGX_Parameter;
    static bool Failed(NVSDK_NGX_Result result) {
        return result != NVSDK_NGX_Result_Success;
    }
    HMODULE module{};
    Params* params{};
    NVSDK_NGX_Handle* feature{};
    decltype(&NVSDK_NGX_VULKAN_GetCapabilityParameters) capabilities{};
    decltype(&NVSDK_NGX_VULKAN_AllocateParameters) allocate{};
    decltype(&NVSDK_NGX_VULKAN_DestroyParameters) destroy{};
    decltype(&NVSDK_NGX_VULKAN_CreateFeature1) create{};
    decltype(&NVSDK_NGX_VULKAN_ReleaseFeature) release{};
    decltype(&NVSDK_NGX_VULKAN_EvaluateFeature) evaluate{};
    VkDevice logical{};
    std::optional<Pass> codec;
    Texture encoded;
    Texture prediction;
    Texture output;
    bool failed{};
    u64 evaluations{};

    ~Impl() {
        if (feature && release) release(feature);
        if (params && destroy) destroy(params);
        if (module) FreeLibrary(module);
    }

    bool Attach(const Device& device, MemoryAllocator& allocator) {
        if (!Streamline::IsDlssAvailable() || !device.CanRunNeuralRendering() ||
            Settings::values.nvidia_dlss_version.GetValue() != "DLSS 5" ||
            !Streamline::HasVerifiedNeuralModel()) return false;
        // Never take ownership of NGX initialization or issue shutdown against another client.
        if (!GetModuleHandleExW(0, L"_nvngx.dll", &module) &&
            !GetModuleHandleExW(0, L"nvngx.dll", &module)) return false;
        std::array<wchar_t, 32768> path{};
        const auto len = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
        if (!len || len >= path.size() ||
            !VendorModule::Trusted(path.data(), VendorModule::Publisher::Nvidia)) return false;
        const auto resolve = [this](auto& fn, const char* name) {
            fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(GetProcAddress(module, name));
            return fn != nullptr;
        };
        if (!resolve(capabilities, "NVSDK_NGX_VULKAN_GetCapabilityParameters") ||
            !resolve(allocate, "NVSDK_NGX_VULKAN_AllocateParameters") ||
            !resolve(destroy, "NVSDK_NGX_VULKAN_DestroyParameters") ||
            !resolve(create, "NVSDK_NGX_VULKAN_CreateFeature1") ||
            !resolve(release, "NVSDK_NGX_VULKAN_ReleaseFeature") ||
            !resolve(evaluate, "NVSDK_NGX_VULKAN_EvaluateFeature")) return false;
        Params* caps{};
        if (Failed(capabilities(&caps)) || !caps) return false;
        int available{};
        const auto status = caps->Get("DLSSNR.Available", &available);
        destroy(caps);
        if (Failed(status) || available != 1 ||
            Failed(allocate(&params)) || !params) return false;

        logical = *device.GetLogical();
        codec.emplace(device, TEMPORAL_NR_CODEC_COMP_SPV, 2, 1, 5 * sizeof(s32));
        constexpr auto format = VK_FORMAT_R16G16B16A16_SFLOAT;
        encoded = Texture(device, allocator, extent, format);
        prediction = Texture(device, allocator, extent, format);
        output = Texture(device, allocator, extent, format);
        return true;
    }

    static NVSDK_NGX_Resource_VK Describe(const Texture& texture, bool write) {
        NVSDK_NGX_Resource_VK resource{};
        resource.Type = NVSDK_NGX_RESOURCE_VK_TYPE_VK_IMAGEVIEW;
        auto& view = resource.Resource.ImageViewInfo;
        view.ImageView = *texture.view;
        view.Image = *texture.image;
        view.SubresourceRange = ColorRange;
        view.Format = texture.format;
        view.Width = texture.size.width;
        view.Height = texture.size.height;
        resource.ReadWrite = write;
        return resource;
    }

    bool Record(vk::CommandBuffer cmd, VkImageView scene, const Snapshot& input) {
        if (!feature) {
            params->Set("CreationNodeMask", 1u);
            params->Set("VisibilityNodeMask", 1u);
            params->Set("DLSSNR.Enabled", 1u);
            params->Set("DLSSNR.Width", extent.width);
            params->Set("DLSSNR.Height", extent.height);
            params->Set("DLSSNR.Hint.Render.Preset", 0u);
            params->Set("DLSSNR.Style", 0u);
            params->Set("DLSSNR.Intensity", 1.0f);
            params->Set("DLSSNR.LocalStructureStrength", 1.0f);
            params->Set("DLSSNR.LocalToneStrength", 1.0f);
            params->Set("DLSSNR.SkinStructureStrength", -1.0f);
            params->Set("DLSSNR.UseAutoMask", 0u);
            // The donor's ID is reserved in older headers. Only use it after the explicit
            // driver capability check above, never infer availability from a filename.
            constexpr auto id = static_cast<NVSDK_NGX_Feature>(18);
            if (Failed(create(logical, *cmd, id, params, &feature)) || !feature) {
                return false;
            }
        }
        Barrier(cmd);
        encoded.Discard(cmd);
        prediction.Discard(cmd);
        std::array<s32, 5> pc{0, 0, static_cast<s32>(extent.width), static_cast<s32>(extent.height), 0};
        codec->Run(cmd, extent, pc, {{scene}, {scene}}, {*encoded.view});
        auto color = Describe(encoded, false);
        auto target = Describe(prediction, true);
        auto depth = Describe(*input.depth, false);
        auto vectors = Describe(*input.vectors, false);
        const auto set = [this](const char* key, NVSDK_NGX_Resource_VK& value) {
            params->Set(key, static_cast<void*>(&value));
            const auto& view = value.Resource.ImageViewInfo;
            const std::string prefix{key};
            params->Set((prefix + "SubrectBaseX").c_str(), 0u);
            params->Set((prefix + "SubrectBaseY").c_str(), 0u);
            params->Set((prefix + "SubrectWidth").c_str(), view.Width);
            params->Set((prefix + "SubrectHeight").c_str(), view.Height);
        };
        set("DLSSNR.Color", color);
        set("DLSSNR.Output", target);
        set("DLSSNR.Depth", depth);
        set("DLSSNR.MVec", vectors);
        params->Set("DLSSNR.DepthInverted", 0u);
        params->Set("DLSSNR.Reset", input.reset || !evaluations ? 1u : 0u);
        params->Set("DLSSNR.MVecScaleX", 1.0f);
        params->Set("DLSSNR.MVecScaleY", 1.0f);
        const auto status = evaluate(*cmd, feature, params, nullptr);
        Barrier(cmd);
        if (Failed(status)) return false;
        output.Discard(cmd);
        pc[4] = 1;
        codec->Run(cmd, extent, pc, {{scene}, {*prediction.view}}, {*output.view});
        if (++evaluations == 1 || evaluations % 600 == 0) {
            LOG_INFO(Render_Vulkan, "DLSS 5 Neural Rendering evaluations: {}", evaluations);
        }
        return true;
    }
#endif
};

NeuralRendering::NeuralRendering(const Device& device, MemoryAllocator& allocator, VkExtent2D size)
    : impl{std::make_unique<Impl>(size)} {
#ifdef DEKUBI_NGX_HEADERS
    impl->failed = !impl->Attach(device, allocator);
    if (!impl->failed) return;
#endif
    LOG_INFO(Render_Vulkan, "DLSS NR unavailable, keeping the existing upscaler output");
}

NeuralRendering::~NeuralRendering() = default;
VkExtent2D NeuralRendering::Size() const { return impl->extent; }

Effects::Scene NeuralRendering::Evaluate(Scheduler& scheduler, Effects::Scene scene,
                                         const Snapshot& input) {
#ifdef DEKUBI_NGX_HEADERS
    if (impl->failed) return scene;
    scheduler.RequestOutsideRenderPassOperationContext();
    bool success{};
    scheduler.Record([this, &success, view = scene.view, input](vk::CommandBuffer cmd) {
        success = impl->Record(cmd, view, input);
    });
    scheduler.WaitWorker();
    scheduler.InvalidateState();
    if (success) return {*impl->output.view, *impl->output.image};
    impl->failed = true;
    LOG_WARNING(Render_Vulkan, "DLSS NR declined this scene, retaining the original image");
#endif
    return scene;
}
} // namespace Vulkan::Temporal
