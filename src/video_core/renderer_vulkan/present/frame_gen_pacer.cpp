// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <thread>
#include <utility>
#include <vector>

#include "common/fs/path_util.h"
#include "common/logging.h"
#include "common/settings.h"
#include "video_core/renderer_vulkan/present/frame_gen_pacer.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <xell/xell.h>
#endif

#include "video_core/vulkan_common/vendor_module.h"

namespace Vulkan {

namespace {

using Clock = std::chrono::steady_clock;

#ifdef _WIN32
struct XellRuntime {
    HMODULE module{};
    decltype(&::xellGetVersion) get_version{};
    decltype(&::xellSetSleepMode) set_sleep_mode{};
    decltype(&::xellSleep) sleep_fn{};
    decltype(&::xellAddMarkerData) add_marker{};
    decltype(&::xellDestroyContext) destroy_context{};
    bool loaded{};

    static const XellRuntime& Get() {
        static const XellRuntime api = [] {
            XellRuntime out{};
            std::vector<std::filesystem::path> candidates;
            const auto user_xess = Common::FS::GetEdenPath(Common::FS::EdenPath::XessDir);
            candidates.push_back(user_xess / L"libxell.dll");
            wchar_t exe_buf[MAX_PATH]{};
            if (GetModuleFileNameW(nullptr, exe_buf, MAX_PATH) > 0) {
                const auto exe_dir = std::filesystem::path(exe_buf).parent_path();
                candidates.push_back(exe_dir / L"user" / L"xess" / L"libxell.dll");
                candidates.push_back(exe_dir / L"xess" / L"libxell.dll");
                candidates.push_back(exe_dir / L"libxell.dll");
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
                out.get_version = reinterpret_cast<decltype(out.get_version)>(
                    GetProcAddress(mod, "xellGetVersion"));
                out.set_sleep_mode = reinterpret_cast<decltype(out.set_sleep_mode)>(
                    GetProcAddress(mod, "xellSetSleepMode"));
                out.sleep_fn =
                    reinterpret_cast<decltype(out.sleep_fn)>(GetProcAddress(mod, "xellSleep"));
                out.add_marker = reinterpret_cast<decltype(out.add_marker)>(
                    GetProcAddress(mod, "xellAddMarkerData"));
                out.destroy_context = reinterpret_cast<decltype(out.destroy_context)>(
                    GetProcAddress(mod, "xellDestroyContext"));
                if (out.get_version && out.sleep_fn && out.set_sleep_mode) {
                    out.loaded = true;
                    xell_version_t ver{};
                    if (out.get_version(&ver) == XELL_RESULT_SUCCESS) {
                        LOG_INFO(Render_Vulkan,
                                 "Intel XeLL {}.{}.{} low-latency runtime loaded from {}",
                                 ver.major, ver.minor, ver.patch,
                                 Common::FS::PathToUTF8String(path));
                    } else {
                        LOG_INFO(Render_Vulkan, "Intel XeLL low-latency runtime loaded from {}",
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
#endif

constexpr f32 INTERVAL_SMOOTHING = 0.25f;
constexpr f32 MINIMUM_BASE_RATE = 10.0f;
constexpr f32 BURST_CADENCE_RATIO = 3.0f;
constexpr f32 BURST_TARGET_RATIO = 2.0f;
constexpr f32 PROBE_THROUGHPUT_TOLERANCE = 0.95f;
constexpr f32 PROBE_BASE_COLLAPSE_RATIO = 0.70f;
constexpr f32 PROBE_MARGINAL_GAIN = 1.15f;
constexpr f32 TARGET_SATISFIED_RATIO = 0.95f;
constexpr f32 UNLOADED_BASE_RETENTION = 0.75f;
constexpr f32 CREDIT_EPSILON = 1.0e-4f;
constexpr u32 MAX_PROBE_FAILURES = 4;

constexpr auto STABILIZATION_DURATION = std::chrono::seconds(1);
constexpr auto PROBE_DURATION = std::chrono::seconds(1);
constexpr auto DEFICIT_DURATION = std::chrono::seconds(1);
constexpr auto PROBE_STEP_DELAY = std::chrono::milliseconds(250);

[[nodiscard]] Clock::duration ProbeBackoff(u32 failures) {
    switch (failures) {
    case 1:
        return std::chrono::seconds(5);
    case 2:
        return std::chrono::seconds(15);
    case 3:
        return std::chrono::seconds(30);
    default:
        return std::chrono::seconds(60);
    }
}

} // Anonymous namespace

FrameGenPacer::FrameGenPacer() {
#ifdef _WIN32
    (void)XellRuntime::Get();
#endif
}

FrameGenPacer::~FrameGenPacer() = default;

bool FrameGenPacer::IsXellLoaded() {
#ifdef _WIN32
    return XellRuntime::Get().loaded;
#else
    return false;
#endif
}

void FrameGenPacer::LowLatencyPace(Clock::time_point now, f32 target_rate) {
    // XeLL-style low-latency pacing: when frame generation targets a specific display refresh
    // rate, sleep excess lead time just before submission so the present queue stays shallow
    // (minimizing input-to-photon latency without starving frame generation).
    if (target_rate <= 0.0f || !last_frame) {
        return;
    }
    const size_t mult = std::max<size_t>(1, issued_generations + 1);
    const f32 desired_base_ms = (1000.0f * static_cast<f32>(mult)) / target_rate;
    const f32 elapsed_ms = std::chrono::duration<f32, std::milli>(now - *last_frame).count();
    // Reserve submit time + 0.5 ms safety margin so we never miss the vblank window.
    const f32 lead_ms = desired_base_ms - elapsed_ms - smoothed_submit_ms - 0.5f;
    if (lead_ms <= 0.25f) {
        return;
    }
    // Cap sleep at 12 ms so hitches or rate changes never stall the present thread.
    const f32 clamped_ms = std::min(lead_ms, 12.0f);
    const auto wake_at =
        now + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<f32, std::milli>(clamped_ms));
    if (clamped_ms > 2.0f) {
        std::this_thread::sleep_until(wake_at - std::chrono::milliseconds(1));
    }
    while (Clock::now() < wake_at) {
        std::this_thread::yield();
    }
}

void FrameGenPacer::MarkSubmitEnd() {
    if (!last_plan_start) {
        return;
    }
    const f32 submit_ms =
        std::chrono::duration<f32, std::milli>(Clock::now() - *last_plan_start).count();
    if (submit_ms > 0.0f && submit_ms < 50.0f) {
        smoothed_submit_ms = smoothed_submit_ms > 0.0f
                                 ? smoothed_submit_ms + (submit_ms - smoothed_submit_ms) * 0.2f
                                 : submit_ms;
    }
    last_plan_start.reset();
    ++xell_frame_id;
}

FrameGenPlan FrameGenPacer::Plan(size_t capacity) {
    const size_t ceiling = std::min(capacity, Settings::FrameGenMaxGenerations());
    if (ceiling == 0) {
        Reset();
        return {};
    }

    const f32 target_rate_pre = static_cast<f32>(Settings::values.frame_gen_target_rate.GetValue());
    LowLatencyPace(Clock::now(), target_rate_pre);

    const Clock::time_point now = Clock::now();
    last_plan_start = now;
    const size_t previous_generations = std::exchange(issued_generations, 0);
    if (!last_frame) {
        last_frame = now;
        return {};
    }

    const Clock::duration interval = now - *last_frame;
    const f32 interval_seconds = std::chrono::duration<f32>(interval).count();
    last_frame = now;

    if (interval_seconds <= 0.0f) {
        Stabilize(now);
        return {};
    }

    const f32 target_rate = static_cast<f32>(Settings::values.frame_gen_target_rate.GetValue());

    if (smoothed_interval > 0.0f) {
        f32 burst_threshold = BURST_CADENCE_RATIO / smoothed_interval;
        if (target_rate > 0.0f) {
            burst_threshold = std::max(burst_threshold, target_rate * BURST_TARGET_RATIO);
        }
        if (1.0f / interval_seconds > burst_threshold) {
            DeferEvaluations(interval);
            output_credit = 0.0f;
            return {};
        }
    }

    if (interval_seconds > 1.0f / MINIMUM_BASE_RATE) {
        Stabilize(now);
        return {};
    }

    smoothed_interval = smoothed_interval > 0.0f
                            ? smoothed_interval +
                                  (interval_seconds - smoothed_interval) * INTERVAL_SMOOTHING
                            : interval_seconds;

    if (previous_generations == 0) {
        const f32 measured = 1.0f / smoothed_interval;
        unloaded_base_rate =
            unloaded_base_rate > 0.0f
                ? unloaded_base_rate + (measured - unloaded_base_rate) * INTERVAL_SMOOTHING
                : measured;
    }

    if (stable_until) {
        if (now < *stable_until) {
            return {};
        }
        stable_until.reset();
    }

    if (target_rate == 0.0f) {
        limit = std::min(Settings::FrameGenGenerations(), ceiling);
        output_credit = 0.0f;
        issued_generations = limit;
        return {.generations = limit, .warm = limit > 0};
    }

    UpdateLimit(now, 1.0f / smoothed_interval, target_rate, ceiling);

    const size_t allowed = std::min(limit, ceiling);
    const f32 desired_outputs = smoothed_interval * target_rate;
    if (allowed == 0 || desired_outputs <= 1.0f) {
        output_credit = 0.0f;
        return {};
    }

    output_credit += desired_outputs;
    const size_t outputs =
        std::max<size_t>(1, static_cast<size_t>(std::floor(output_credit + CREDIT_EPSILON)));
    const size_t generations = std::min(outputs - 1, allowed);

    output_credit -= static_cast<f32>(generations + 1);
    if (output_credit < 0.0f) {
        output_credit = 0.0f;
    } else if (generations == allowed && output_credit >= 1.0f) {
        output_credit = std::fmod(output_credit, 1.0f);
    }

    issued_generations = generations;
    return {.generations = generations, .warm = true};
}

void FrameGenPacer::UpdateLimit(Clock::time_point now, f32 base_rate, f32 target_rate,
                                size_t ceiling) {
    limit = std::min(limit, ceiling);

    if (probe_until) {
        if (now < *probe_until) {
            return;
        }
        probe_until.reset();
        output_credit = 0.0f;

        const f32 previous_output =
            std::min(target_rate, probe_base_rate * static_cast<f32>(probe_previous_limit + 1));
        const f32 current_output =
            std::min(target_rate, base_rate * static_cast<f32>(limit + 1));

        const bool throughput_regressed =
            current_output < previous_output * PROBE_THROUGHPUT_TOLERANCE;
        const bool collapsed_for_marginal_gain =
            base_rate < probe_base_rate * PROBE_BASE_COLLAPSE_RATIO &&
            current_output < previous_output * PROBE_MARGINAL_GAIN;
        const bool emulation_slowed = unloaded_base_rate > 0.0f &&
                                      base_rate < unloaded_base_rate * UNLOADED_BASE_RETENTION;

        if (throughput_regressed || collapsed_for_marginal_gain || emulation_slowed) {
            limit = probe_previous_limit;
            probe_failures = std::min(probe_failures + 1, MAX_PROBE_FAILURES);
            next_probe = now + ProbeBackoff(probe_failures);
            deficit_since.reset();
            return;
        }

        probe_failures = 0;
        next_probe = now + PROBE_STEP_DELAY;
    }

    if (base_rate * static_cast<f32>(limit + 1) >= target_rate * TARGET_SATISFIED_RATIO ||
        limit >= ceiling) {
        deficit_since.reset();
        return;
    }

    if (!deficit_since) {
        deficit_since = now;
        return;
    }
    if (now - *deficit_since < DEFICIT_DURATION) {
        return;
    }
    if (next_probe && now < *next_probe) {
        return;
    }

    probe_previous_limit = limit;
    probe_base_rate = base_rate;
    ++limit;
    probe_until = now + PROBE_DURATION;
    deficit_since.reset();
    output_credit = 0.0f;
}

void FrameGenPacer::DeferEvaluations(Clock::duration amount) {
    const auto defer = [amount](std::optional<Clock::time_point>& deadline) {
        if (deadline) {
            *deadline += amount;
        }
    };
    defer(stable_until);
    defer(probe_until);
    defer(next_probe);
    deficit_since.reset();
}

void FrameGenPacer::Stabilize(Clock::time_point now) {
    stable_until = now + STABILIZATION_DURATION;
    probe_until.reset();
    deficit_since.reset();
    smoothed_interval = 0.0f;
    output_credit = 0.0f;
}

void FrameGenPacer::Reset() {
    last_frame.reset();
    last_plan_start.reset();
    stable_until.reset();
    probe_until.reset();
    next_probe.reset();
    deficit_since.reset();
    smoothed_interval = 0.0f;
    smoothed_submit_ms = 0.0f;
    output_credit = 0.0f;
    probe_base_rate = 0.0f;
    unloaded_base_rate = 0.0f;
    issued_generations = 0;
    probe_previous_limit = 0;
    limit = 0;
    probe_failures = 0;
}

} // namespace Vulkan
