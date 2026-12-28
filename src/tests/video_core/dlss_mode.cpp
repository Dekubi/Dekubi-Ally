// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>
#include "common/settings.h"
#include "video_core/dlss_mode.h"
#include "video_core/frame_gen/runtime_status.h"
#include "video_core/renderer_vulkan/title_prewarm.h"

namespace Mode = VideoCommon::DlssMode;
using Quality = Settings::NvidiaDlssQuality;

TEST_CASE("DLSS defaults to Auto and round-trips explicit saved values", "[dlss_mode]") {
    using Preset = Settings::DlssPreset;
    REQUIRE(Settings::values.nvidia_dlss_preset.GetDefault() == Preset::Auto);
    REQUIRE(Settings::values.nvidia_dlss_quality.GetDefault() == Quality::Automatic);
    Settings::Linkage linkage;
    Settings::Setting<Preset> preset{linkage, Preset::K, "preset", Settings::Category::Renderer};
    preset.LoadString("");
    REQUIRE(preset.GetValue() == Preset::K);
    preset.LoadString("invalid");
    REQUIRE(preset.GetValue() == Preset::K);
    for (const auto& [name, value] : Settings::EnumMetadata<Preset>::Canonicalizations()) {
        preset.SetValue(value);
        const auto saved = preset.ToString();
        preset.LoadString("");
        preset.LoadString(saved);
        REQUIRE(preset.GetValue() == value);
    }
    Settings::Setting<Quality> quality{linkage, Quality::Automatic, "quality",
                                       Settings::Category::Renderer};
    quality.LoadString("1");
    REQUIRE(quality.GetValue() == Quality::Native);
}

TEST_CASE("Ultra Quality preserves existing DLSS settings and requires a matching SDK range",
          "[dlss_mode]") {
    REQUIRE(static_cast<u32>(Quality::UltraPerformance) == 5);
    REQUIRE(static_cast<u32>(Quality::UltraQuality) == 6);
    constexpr Mode::Extent input{1536, 864};
    constexpr Mode::Extent output{1920, 1080};
    REQUIRE(Mode::Preferred(input, output) == Quality::UltraQuality);
    const auto choice = Mode::Select(Quality::UltraQuality, input, output,
                                     [](Quality mode) -> std::optional<Mode::Range> {
                                         if (mode == Quality::Quality)
                                             return Mode::Range{{1280, 720}, {1600, 900}};
                                         return std::nullopt;
                                     });
    REQUIRE(choice.mode == Quality::Quality);
    REQUIRE(choice.fallback);
}

TEST_CASE("Present counters separate accepted frames and drop stale samples", "[frame_gen]") {
    using namespace VideoCore::FrameGen;
    using namespace std::chrono_literals;
    PresentCounter count;
    const auto start = PresentCounter::Clock::time_point{} + 1s;
    count.Record(false, start);
    count.Record(true, start + 100ms);
    count.Record(true, start + 500ms);
    count.Record(false, start + 1s);
    const auto interval = queued_rates.load();
    count.Record(false, start + 4s);
    const auto idle = queued_rates.load();
    count.Reset();
    REQUIRE(interval.real == 1.0f);
    REQUIRE(interval.generated == 2.0f);
    REQUIRE(idle.real == 0.0f);
    REQUIRE(idle.generated == 0.0f);
}

TEST_CASE("Extra title prewarming requires a full matching ID and spare heap budget",
          "[pipeline_cache]") {
    using Vulkan::ExtraTitlePipelines;
    constexpr u64 mib = 1ULL << 20;
    constexpr auto id = "00000000000000aB";
    REQUIRE(ExtraTitlePipelines(id, 0xab, false, 0, 2048 * mib) == 256);
    REQUIRE(ExtraTitlePipelines(id, 0xab, true, 0, 2048 * mib) == 64);
    REQUIRE(ExtraTitlePipelines(id, 0xab, false, 1000 * mib, 2048 * mib) == 24);
    REQUIRE(ExtraTitlePipelines(id, 0xab, true, 2048 * mib, 1024 * mib) == 0);
    REQUIRE(ExtraTitlePipelines(id, 0xab, false, 0, 0) == 0);
    REQUIRE(ExtraTitlePipelines(id, 0xac, false, 0, 2048 * mib) == 0);
    REQUIRE(ExtraTitlePipelines("ab", 0xab, false, 0, 2048 * mib) == 0);
    REQUIRE(ExtraTitlePipelines("00000000000000az", 0xa, false, 0, 2048 * mib) == 0);
}

TEST_CASE("DLSS validates both dimensions and inclusive NGX size bounds", "[dlss_mode]") {
    constexpr Mode::Extent output{3840, 2160};
    constexpr Mode::Range range{{1280, 720}, {2560, 1440}};
    REQUIRE(Mode::Fits(range.min, output, Quality::Quality, range));
    REQUIRE(Mode::Fits(range.max, output, Quality::Quality, range));
    REQUIRE_FALSE(Mode::Fits({1280, 719}, output, Quality::Quality, range));
    REQUIRE_FALSE(Mode::Fits({2561, 1440}, output, Quality::Quality, range));
    REQUIRE_FALSE(Mode::Fits({1920, 1441}, output, Quality::Quality, range));
    REQUIRE_FALSE(Mode::Fits({}, output, Quality::Quality, {}));
    REQUIRE_FALSE(Mode::Fits(range.max, output, Quality::Native, range));
    REQUIRE(Mode::Fits(range.max, range.max, Quality::Native, range));
}

TEST_CASE("DLSS requested modes fall back to a validated automatic mode", "[dlss_mode]") {
    const auto query = [](Quality mode) -> std::optional<Mode::Range> {
        if (mode == Quality::Quality)
            return Mode::Range{{2400, 1350}, {2700, 1520}};
        if (mode == Quality::Performance)
            return Mode::Range{{1800, 1000}, {2000, 1200}};
        return std::nullopt;
    };
    const auto valid = Mode::Select(Quality::Quality, {2560, 1440}, {3840, 2160}, query);
    REQUIRE(valid.mode == Quality::Quality);
    REQUIRE_FALSE(valid.fallback);
    const auto fallback = Mode::Select(Quality::Quality, {1920, 1080}, {3840, 2160}, query);
    REQUIRE(fallback.mode == Quality::Performance);
    REQUIRE(fallback.fallback);
    REQUIRE(fallback.requested_range->min.width == 2400);
    const auto unavailable = Mode::Select(Quality::Balanced, {1920, 1080}, {3840, 2160}, query);
    REQUIRE(unavailable.mode == Quality::Performance);
    REQUIRE(unavailable.fallback);
    REQUIRE_FALSE(unavailable.requested_range);
    const auto automatic = Mode::Select(Quality::Automatic, {2560, 1200}, {3840, 2160}, query);
    REQUIRE_FALSE(automatic.mode);
    REQUIRE_FALSE(automatic.fallback);
}

TEST_CASE("Automatic DLSS checks other modes when its ratio heuristic is invalid", "[dlss_mode]") {
    const auto result = Mode::Select(Quality::Automatic, {2560, 1440}, {3840, 2160},
                                     [](Quality mode) -> std::optional<Mode::Range> {
                                         if (mode == Quality::Balanced)
                                             return Mode::Range{{2000, 1000}, {3000, 1500}};
                                         return std::nullopt;
                                     });
    REQUIRE(result.mode == Quality::Balanced);
    REQUIRE_FALSE(result.fallback);
}
