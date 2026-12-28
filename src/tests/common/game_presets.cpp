// SPDX-License-Identifier: GPL-3.0-or-later

#include <memory>
#include <catch2/catch_test_macros.hpp>
#include "common/game_presets.h"

namespace {
void SetConflictingPreferences(Settings::Values& settings, bool per_game) {
    const auto set = [per_game](auto& setting, auto value) {
        setting.SetGlobal(!per_game);
        setting.SetValue(value);
    };
    set(settings.renderer_backend, Settings::RendererBackend::Null);
    set(settings.resolution_setup, Settings::ResolutionSetup::Res2X);
    set(settings.gpu_accuracy, Settings::GpuAccuracy::High);
    set(settings.use_asynchronous_shaders, false);
    set(settings.astc_recompression, Settings::AstcRecompression::Uncompressed);
    set(settings.vram_usage_mode, Settings::VramUsageMode::Aggressive);
    set(settings.use_reactive_flushing, true);
    set(settings.vsync_mode, Settings::VSyncMode::Immediate);
    set(settings.scaling_filter, Settings::ScalingFilter::NearestNeighbor);
    set(settings.anti_aliasing, Settings::AntiAliasing::Smaa);
}

void CheckPreset(const Settings::Values& settings) {
    CHECK(settings.renderer_backend.GetValue() == Settings::RendererBackend::Vulkan);
    CHECK(settings.resolution_setup.GetValue() == Settings::ResolutionSetup::Res1X);
    CHECK(settings.gpu_accuracy.GetValue() == Settings::GpuAccuracy::Low);
    CHECK(settings.use_asynchronous_shaders.GetValue());
    CHECK(settings.astc_recompression.GetValue() == Settings::AstcRecompression::Bc3);
    CHECK(settings.vram_usage_mode.GetValue() == Settings::VramUsageMode::Conservative);
    CHECK_FALSE(settings.use_reactive_flushing.GetValue());
    CHECK(settings.vsync_mode.GetValue() == Settings::VSyncMode::FifoRelaxed);
    CHECK(settings.use_docked_mode.GetValue() == Settings::ConsoleMode::Handheld);
    CHECK(settings.scaling_filter.GetValue() == Settings::ScalingFilter::ScaleForce);
    CHECK(settings.anti_aliasing.GetValue() == Settings::AntiAliasing::Fxaa);
}

void CheckPreferences(const Settings::Values& settings, bool global = false) {
    CHECK(settings.renderer_backend.GetValue(global) == Settings::RendererBackend::Null);
    CHECK(settings.resolution_setup.GetValue(global) == Settings::ResolutionSetup::Res2X);
    CHECK(settings.gpu_accuracy.GetValue(global) == Settings::GpuAccuracy::High);
    CHECK_FALSE(settings.use_asynchronous_shaders.GetValue(global));
    CHECK(settings.astc_recompression.GetValue(global) ==
          Settings::AstcRecompression::Uncompressed);
    CHECK(settings.vram_usage_mode.GetValue(global) == Settings::VramUsageMode::Aggressive);
    CHECK(settings.use_reactive_flushing.GetValue(global));
    CHECK(settings.vsync_mode.GetValue(global) == Settings::VSyncMode::Immediate);
    CHECK(settings.scaling_filter.GetValue(global) == Settings::ScalingFilter::NearestNeighbor);
    CHECK(settings.anti_aliasing.GetValue(global) == Settings::AntiAliasing::Smaa);
}
} // namespace

TEST_CASE("Display filter defaults use FSR and no extra AA", "[game_presets]") {
    auto settings = std::make_unique<Settings::Values>();
    CHECK(settings->scaling_filter.GetDefault() == Settings::ScalingFilter::Fsr);
    CHECK(settings->anti_aliasing.GetDefault() == Settings::AntiAliasing::None);
}

TEST_CASE("Accepted MKW settings replace visible global preferences", "[game_presets]") {
    auto settings = std::make_unique<Settings::Values>();
    SetConflictingPreferences(*settings, false);
    Settings::SetMarioKartWorldRecommendedSettings(*settings, true);
    CheckPreset(*settings);
    CHECK(settings->renderer_backend.UsingGlobal());
    CHECK(settings->gpu_accuracy.UsingGlobal());
    CHECK(settings->renderer_backend.GetValue(true) == Settings::RendererBackend::Vulkan);
    CHECK(settings->gpu_accuracy.GetValue(true) == Settings::GpuAccuracy::Low);
}

TEST_CASE("MKW preset overrides saved settings for the session", "[game_presets]") {
    auto settings = std::make_unique<Settings::Values>();
    SetConflictingPreferences(*settings, false);
    SetConflictingPreferences(*settings, true);
    REQUIRE(
        Settings::ApplyMarioKartWorldPreset(*settings, Settings::MarioKartWorldProgramId, true));
    CheckPreset(*settings);
    CheckPreferences(*settings, true);
    for (const auto& restore : settings->linkage.restore_functions) {
        restore();
    }
    CheckPreferences(*settings);
    CHECK(settings->renderer_backend.UsingGlobal());
    CHECK(settings->resolution_setup.UsingGlobal());
    REQUIRE(
        Settings::ApplyMarioKartWorldPreset(*settings, Settings::MarioKartWorldProgramId, true));
    CheckPreset(*settings);
}

TEST_CASE("MKW preset does not change unrelated games", "[game_presets]") {
    auto settings = std::make_unique<Settings::Values>();
    SetConflictingPreferences(*settings, false);
    CHECK_FALSE(Settings::ApplyMarioKartWorldPreset(*settings, 0, true));
    CHECK_FALSE(Settings::ApplyMarioKartWorldPreset(*settings,
                                                    Settings::MarioKartWorldProgramId + 1, true));
    CheckPreferences(*settings);
    CHECK(settings->renderer_backend.UsingGlobal());
    CHECK(settings->resolution_setup.UsingGlobal());
}

TEST_CASE("Declining the MKW preset preserves global and per-game preferences", "[game_presets]") {
    auto settings = std::make_unique<Settings::Values>();
    for (bool per_game : {false, true}) {
        SetConflictingPreferences(*settings, per_game);
        CHECK_FALSE(Settings::ApplyMarioKartWorldPreset(*settings,
                                                        Settings::MarioKartWorldProgramId, false));
        CheckPreferences(*settings);
        CHECK(settings->renderer_backend.UsingGlobal() == !per_game);
        CHECK(settings->resolution_setup.UsingGlobal() == !per_game);
    }
}

TEST_CASE("Session presets stay scoped to their title and restore globals", "[game_presets]") {
    for (const auto& preset : Settings::SessionPresets) {
        CAPTURE(preset.title);
        auto s = std::make_unique<Settings::Values>();
        SetConflictingPreferences(*s, false);
        s->use_reactive_flushing.SetValue(false);
        s->skip_cpu_inner_invalidation.SetValue(true);
        s->sync_memory_operations.SetValue(true);
        s->gpu_clock.SetValue(Settings::GpuClock::Boost);
        REQUIRE_FALSE(Settings::ApplySessionPreset(*s, preset.id + 1));
        REQUIRE(Settings::ApplySessionPreset(*s, preset.id));
        if (preset.id == Settings::SplatoonRaidersProgramId) {
            CHECK(s->vsync_mode.GetValue() == Settings::VSyncMode::Mailbox);
            CHECK(s->renderer_backend.UsingGlobal());
            CHECK(s->use_reactive_flushing.UsingGlobal());
        } else if (preset.id == Settings::DuskbloodsNetworkTestProgramId) {
            CHECK(s->use_reactive_flushing.GetValue());
            CHECK(s->renderer_backend.UsingGlobal());
            CHECK(s->vsync_mode.UsingGlobal());
        } else {
            CHECK(s->renderer_backend.GetValue() == Settings::RendererBackend::Vulkan);
            CHECK(s->use_docked_mode.GetValue() == Settings::ConsoleMode::Docked);
            CHECK(s->vsync_mode.UsingGlobal() == (preset.id == Settings::YoshiProgramId));
            const bool bananza = preset.id == Settings::DonkeyKongBananzaProgramId;
            const bool normal = bananza || preset.id == Settings::HyruleWarriorsProgramId;
            CHECK(s->sync_memory_operations.GetValue() == !bananza);
            CHECK(s->skip_cpu_inner_invalidation.GetValue() == !normal);
            CHECK(s->gpu_clock.GetValue() == (normal ? Settings::GpuClock::Normal
                                                     : Settings::GpuClock::Boost));
        }
        for (const auto& restore : s->linkage.restore_functions) {
            restore();
        }
        CHECK(s->renderer_backend.GetValue() == Settings::RendererBackend::Null);
        CHECK(s->vsync_mode.GetValue() == Settings::VSyncMode::Immediate);
        CHECK_FALSE(s->use_reactive_flushing.GetValue());
        CHECK(s->skip_cpu_inner_invalidation.GetValue());
        CHECK(s->sync_memory_operations.GetValue());
    }
}

TEST_CASE("Session presets preserve temporal upscalers", "[game_presets]") {
    using AA = Settings::OotAntiAliasing;
    for (const auto aa : {AA::Fsr3, AA::Fsr4, AA::Xess, AA::Pssr, AA::Dlss}) {
        auto s = std::make_unique<Settings::Values>();
        SetConflictingPreferences(*s, false);
        s->oot_anti_aliasing.SetValue(aa);
        REQUIRE(Settings::ApplySessionPreset(*s, Settings::OcarinaProgramId));
        CHECK(s->oot_anti_aliasing.GetValue() == aa);
        CHECK(s->scaling_filter.GetValue() == Settings::ScalingFilter::NearestNeighbor);
        CHECK(s->anti_aliasing.GetValue() == Settings::AntiAliasing::Smaa);
    }
}
