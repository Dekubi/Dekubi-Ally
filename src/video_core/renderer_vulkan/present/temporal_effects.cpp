// SPDX-License-Identifier: GPL-3.0-or-later
#include <algorithm>
#include <chrono>
#include <cmath>
#include <optional>
#include <utility>
#include "common/logging.h"
#include "common/settings.h"
#include "video_core/frame_gen/runtime_status.h"
#include "video_core/gpu.h"
#include "video_core/host_shaders/temporal_inputs_comp_spv.h"
#include "video_core/host_shaders/temporal_warp_comp_spv.h"
#include "video_core/renderer_vulkan/present/amd_frame_generation.h"
#include "video_core/renderer_vulkan/present/temporal_effects.h"
#include "video_core/renderer_vulkan/present/neural_rendering.h"
#include "video_core/renderer_vulkan/vk_present_manager.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/vulkan_common/vulkan_device.h"
#ifdef EGLANTINE_STREAMLINE
#include "video_core/vulkan_common/streamline.h"
#endif

namespace Vulkan::Temporal {
namespace {
using Clock = std::chrono::steady_clock;
struct PrepareParams {
    std::array<float, 2> scale;
    u32 inverted;
};
struct WarpParams {
    std::array<float, 2> angles;
    float tangent;
    float aspect;
};
struct Inputs {
    Inputs(const Device& device, MemoryAllocator& allocator, VkExtent2D size)
        : depth(device, allocator, size, VK_FORMAT_R32_SFLOAT),
          vectors(device, allocator, size, VK_FORMAT_R16G16_SFLOAT) {}
    Texture depth;
    Texture vectors;
};
bool Covers(VkExtent2D extent, VkExtent2D input) {
    // A letterboxed composite or a second viewport needs its own transform, never reuse
    // a full-frame vector field for either of those.
    const double ratio = (static_cast<double>(extent.width) * input.height) /
                         (static_cast<double>(extent.height) * input.width);
    return extent.width >= input.width && extent.height >= input.height &&
           std::abs(ratio - 1.0) < 0.003;
}
} // namespace

struct Effects::Impl {
    const Device& device;
    MemoryAllocator& allocator;
    Scheduler& scheduler;
    Tegra::GPU& gpu;
    const bool native{Requested("DEKUBI_NATIVE_FG")};
    const bool warp{Requested("DEKUBI_FRAME_WARP")};
    const bool neural{Requested("DEKUBI_DLSS_NR")};
    bool disabled{};
    bool amd_disabled{};
    bool discontinuity{true};
    bool duplicate{};
    bool logged_warp{};
    u64 interpolated{};
    std::optional<Pass> prepare;
    std::optional<Pass> reprojection;
    std::optional<Inputs> textures;
    std::optional<Texture> corrected;
    std::optional<Snapshot> pending;
    std::unique_ptr<AmdFrameGeneration> amd;
    std::unique_ptr<NeuralRendering> nr;
    Clock::time_point last{};
    std::array<float, 2> filtered{};

    Impl(const Device& device_, MemoryAllocator& allocator_, Scheduler& scheduler_, Tegra::GPU& gpu_)
        : device{device_}, allocator{allocator_}, scheduler{scheduler_}, gpu{gpu_} {}

    void Failure(const vk::Exception& e) {
        if (e.GetResult() == VK_ERROR_DEVICE_LOST) {
            throw e;
        }
        LOG_WARNING(Render_Vulkan, "Optional temporal pass unavailable ({}), using normal renderer",
                    e.what());
        disabled = true;
        pending.reset();
    }

    void Capture(Motion input) {
        if (disabled || (!warp && !neural && !(native && Settings::FrameGenActive()))) return;
        if (pending || duplicate) {
            // Two temporal scenes before one present are ambiguous. Do not mix cameras.
            duplicate = true;
            pending.reset();
            return;
        }
        if (!input.depth || !input.vectors || !input.size.width || !input.size.height ||
            !std::isfinite(input.vertical_fov) || input.vertical_fov <= 0.0f ||
            input.vertical_fov >= 3.14f || !Pass::Supported(device)) return;
        if (!prepare) {
            prepare.emplace(device, TEMPORAL_INPUTS_COMP_SPV, 2, 2, sizeof(PrepareParams));
        }
        if (!textures || !SameSize(textures->depth.size, input.size)) {
            if (textures) scheduler.Finish();
            textures.emplace(device, allocator, input.size);
            discontinuity = true;
        }
        pending = Snapshot{&textures->depth, &textures->vectors, input.size, input.jitter,
                           input.vertical_fov, input.reset || discontinuity};
        scheduler.RequestOutsideRenderPassOperationContext();
        scheduler.Record([this, input](vk::CommandBuffer cmd) {
            Barrier(cmd);
            textures->depth.Discard(cmd);
            textures->vectors.Discard(cmd);
            const PrepareParams params{input.scale, input.inverted ? 1u : 0u};
            prepare->Run(cmd, input.size, params, {{input.depth}, {input.vectors}},
                         {*textures->depth.view, *textures->vectors.view});
        });
        scheduler.InvalidateState();
    }

    Scene Enhance(Scene scene, VkExtent2D size) {
        if (!pending || disabled || !scene.view || !Covers(size, pending->size)) return scene;
        if (neural) {
            if (!nr || !SameSize(nr->Size(), size)) {
                if (nr) scheduler.Finish();
                nr.reset();
                nr = std::make_unique<NeuralRendering>(device, allocator, size);
            }
            scene = nr->Evaluate(scheduler, scene, *pending);
        }
        if (!warp) return scene;
        if (!reprojection) {
            reprojection.emplace(device, TEMPORAL_WARP_COMP_SPV, 2, 1, sizeof(WarpParams));
        }
        if (!corrected || !SameSize(corrected->size, size)) {
            if (corrected) scheduler.Finish();
            corrected.emplace(device, allocator, size, VK_FORMAT_R16G16B16A16_SFLOAT);
        }
        // Sample the emulated controller on the Vulkan worker, as late as possible before
        // the game composites its HUD. Never sample global keyboard or mouse state.
        scheduler.RequestOutsideRenderPassOperationContext();
        scheduler.Record([this, scene, size, snapshot = *pending](vk::CommandBuffer cmd) {
            const auto stick = gpu.FrameWarpStick();
            for (size_t i = 0; i < filtered.size(); ++i) {
                const auto axis = std::clamp(stick[i], -1.0f, 1.0f);
                const float target = std::abs(axis) < 0.12f ? 0.0f : axis * (i ? 0.020f : 0.032f);
                filtered[i] = snapshot.reset ? 0.0f : std::lerp(filtered[i], target, 0.65f);
            }
            const WarpParams params{filtered, std::tan(snapshot.vertical_fov * 0.5f),
                                    static_cast<float>(size.width) / static_cast<float>(size.height)};
            Barrier(cmd);
            corrected->Discard(cmd);
            reprojection->Run(cmd, size, params, {{scene.view, true}, {*snapshot.depth->view}},
                              {*corrected->view});
            if (!std::exchange(logged_warp, true)) {
                LOG_INFO(Render_Vulkan, "Pre-HUD depth reprojection recorded at {}x{}", size.width,
                         size.height);
            }
        });
        scheduler.InvalidateState();
        return {*corrected->view, *corrected->image};
    }

    Output Process(Frame& frame, VkFormat format, size_t requested, u32 buffers) {
        const auto input = std::exchange(pending, std::nullopt);
        duplicate = false;
        const auto now = Clock::now();
        const float elapsed = std::chrono::duration<float, std::milli>(now - last).count();
        last = now;
        const bool was_reset = std::exchange(discontinuity, true);
        const VkExtent2D size{frame.width, frame.height};
        if (!input || disabled || !Covers(size, input->size)) return Output::Fallback;
        auto snapshot = *input;
        snapshot.reset |= was_reset || elapsed <= 0 || elapsed > 100.0f;
        discontinuity = false;
        if (!native || !Settings::FrameGenActive()) return Output::Fallback;
        const auto type = Settings::values.frame_gen_type.GetValue();
#ifdef EGLANTINE_STREAMLINE
        if (type == Settings::FrameGenType::DlssG && Streamline::HasFrameGeneration() &&
            requested && !frame.generated) {
            bool tagged{};
            scheduler.RequestOutsideRenderPassOperationContext();
            scheduler.Record([&tagged, snapshot, size, format, buffers, requested](vk::CommandBuffer cmd) {
                tagged = Streamline::TagGeneration(cmd, snapshot, size, format, buffers,
                                                    static_cast<u32>(requested));
            });
            scheduler.WaitWorker();
            scheduler.InvalidateState();
            if (tagged) {
                VideoCore::FrameGen::active_backend.store(VideoCore::FrameGen::Backend::Inactive,
                                                          std::memory_order_relaxed);
                return Output::ProviderPresent;
            }
        }
#endif
        if (type == Settings::FrameGenType::XessFg && !scheduler.intel_present_unavailable &&
            device.CanShareWithD3D12() && !frame.generated &&
            (format == VK_FORMAT_B8G8R8A8_UNORM || format == VK_FORMAT_R8G8B8A8_UNORM)) {
            frame.native_input = snapshot;
            return Output::ProviderPresent;
        }
        if (type != Settings::FrameGenType::Fsr3 || amd_disabled ||
            Settings::FrameGenMultiplier() != 2) {
            if (amd) discontinuity = true;
            return Output::Fallback;
        }
        if (!amd || !SameSize(amd->Size(), size) || amd->Format() != format) {
            if (amd) scheduler.Finish();
            amd.reset();
            amd = std::make_unique<AmdFrameGeneration>(device, allocator, size, format);
            if (!amd->Ready()) {
                amd_disabled = true;
                LOG_WARNING(Render_Vulkan, "Native AMD FG unavailable, keeping optical flow");
                return Output::Fallback;
            }
        }
        bool generated{};
        scheduler.RequestOutsideRenderPassOperationContext();
        scheduler.Record([this, &generated, snapshot, image = *frame.image,
                          dt = std::clamp(elapsed, 1.0f, 100.0f)](vk::CommandBuffer cmd) {
            generated = amd->Record(cmd, snapshot, image, dt);
        });
        // The optional provider can decline an individual dispatch. Resolve this on the
        // recording worker before deciding which images to submit. No GPU wait is elided.
        scheduler.WaitWorker();
        scheduler.InvalidateState();
        amd_disabled = !amd->Ready();
        if (!generated || requested != 1) return Output::Fallback;
        if (++interpolated == 1 || interpolated % 600 == 0) {
            LOG_INFO(Render_Vulkan, "FidelityFX native interpolation dispatches: {}", interpolated);
        }
        VideoCore::FrameGen::active_backend.store(VideoCore::FrameGen::Backend::FidelityFX,
                                                  std::memory_order_relaxed);
        return Output::Interpolated;
    }
};

Effects::Effects(const Device& device, MemoryAllocator& allocator, Scheduler& scheduler,
                 Tegra::GPU& gpu)
    : impl{std::make_unique<Impl>(device, allocator, scheduler, gpu)} {
    if (impl->native || impl->warp || impl->neural) scheduler.temporal_effects = this;
}

Effects::~Effects() {
    impl->scheduler.temporal_effects = nullptr;
}

void Effects::Capture(Motion input) {
    try {
        impl->Capture(input);
    } catch (const vk::Exception& e) {
        impl->Failure(e);
    }
}

Effects::Scene Effects::Enhance(Scene scene, VkExtent2D size) {
    try {
        return impl->Enhance(scene, size);
    } catch (const vk::Exception& e) {
        impl->Failure(e);
        return scene;
    }
}

void Effects::Drop() {
#ifdef EGLANTINE_STREAMLINE
    if (Streamline::HasFrameGeneration()) {
        impl->scheduler.WaitWorker();
        Streamline::CancelGeneration();
    }
#endif
    impl->pending.reset();
    impl->duplicate = false;
    impl->discontinuity = true;
}

Output Effects::Process(Frame& frame, VkFormat format, size_t requested, u32 buffers) {
    auto result = Output::Fallback;
    try {
        if (impl->scheduler.temporal_effects)
            result = impl->Process(frame, format, requested, buffers);
    } catch (const vk::Exception& e) {
        impl->Failure(e);
    }
#ifdef EGLANTINE_STREAMLINE
    if (Streamline::HasFrameGeneration() &&
        (result != Output::ProviderPresent || frame.native_input)) {
        impl->scheduler.WaitWorker();
        Streamline::CancelGeneration();
    }
#endif
    return result;
}

void Effects::CopyInterpolation(Frame& destination) {
    impl->scheduler.Record([this, image = *destination.image](vk::CommandBuffer cmd) {
        impl->amd->Copy(cmd, image);
    });
}
} // namespace Vulkan::Temporal
