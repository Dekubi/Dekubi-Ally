// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <chrono>
#include <optional>

#include "common/common_types.h"

namespace Vulkan {

struct FrameGenPlan {
    size_t generations{};
    bool warm{};
};

class FrameGenPacer {
public:
    FrameGenPacer();
    ~FrameGenPacer();

    [[nodiscard]] FrameGenPlan Plan(size_t capacity);

    /// Marks the end of frame-generation submission so the XeLL low-latency pacer can
    /// track actual render/submit time and keep the present queue shallow.
    void MarkSubmitEnd();

    /// Returns true if Intel XeLL (libxell.dll) was loaded from user/xess/.
    [[nodiscard]] static bool IsXellLoaded();

    void Reset();

private:
    using Clock = std::chrono::steady_clock;

    void LowLatencyPace(Clock::time_point now, f32 target_rate);
    void Stabilize(Clock::time_point now);
    void DeferEvaluations(Clock::duration amount);
    void UpdateLimit(Clock::time_point now, f32 base_rate, f32 target_rate, size_t ceiling);

    std::optional<Clock::time_point> last_frame;
    std::optional<Clock::time_point> last_plan_start;
    std::optional<Clock::time_point> stable_until;
    std::optional<Clock::time_point> probe_until;
    std::optional<Clock::time_point> next_probe;
    std::optional<Clock::time_point> deficit_since;
    f32 smoothed_interval{};
    f32 smoothed_submit_ms{};
    f32 output_credit{};
    f32 probe_base_rate{};
    f32 unloaded_base_rate{};
    size_t issued_generations{};
    size_t probe_previous_limit{};
    size_t limit{};
    u32 probe_failures{};
    u32 xell_frame_id{};
};

} // namespace Vulkan
