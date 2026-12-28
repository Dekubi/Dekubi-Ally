// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "common/settings.h"

namespace Settings {

inline constexpr u64 MarioKartWorldProgramId = 0x0400C3F00006E000ULL;

// Session presets adapted from Eglantine daily 20261226 and Lichii nightly.
inline constexpr u64 KirbyForgottenLandNx2ProgramId = 0x04004D300C5AE001ULL;
inline constexpr u64 MarioPartyJamboreeNx2ProgramId = 0x0400965017338001ULL;
inline constexpr u64 HyruleWarriorsProgramId = 0x04003F40232DE000ULL;
inline constexpr u64 DonkeyKongBananzaProgramId = 0x040074A01BF12000ULL;
inline constexpr u64 SplatoonRaidersProgramId = 0x0400380020056000ULL;
inline constexpr u64 YoshiProgramId = 0x0400245021D2C000ULL;
inline constexpr u64 KirbyAirRidersProgramId = 0x040077201BE50000ULL;
inline constexpr u64 DuskbloodsNetworkTestProgramId = 0x0400D1D02399A000ULL;
inline constexpr u64 OcarinaProgramId = 0x0400486024DEC000ULL;

struct SessionPreset {
    u64 id;
    const char* title;
};

inline constexpr SessionPreset SessionPresets[] = {
    {DonkeyKongBananzaProgramId, "Donkey Kong Bananza"},
    {HyruleWarriorsProgramId, "Hyrule Warriors: Age of Imprisonment"},
    {KirbyAirRidersProgramId, "Kirby Air Riders"},
    {MarioKartWorldProgramId, "Mario Kart World (docked)"},
    {OcarinaProgramId, "Ocarina of Time"},
    {SplatoonRaidersProgramId, "Splatoon Raiders"},
    {DuskbloodsNetworkTestProgramId, "The Duskbloods Network Test"},
    {YoshiProgramId, "Yoshi and the Mysterious Book"},
};

inline bool ApplySessionPreset(Values& settings, u64 id) {
    const auto apply = [](auto& setting, auto value) {
        setting.SetGlobal(false);
        setting.SetValue(value);
    };
    switch (id) {
    case SplatoonRaidersProgramId:
        apply(settings.vsync_mode, VSyncMode::Mailbox);
        return true;
    case DuskbloodsNetworkTestProgramId:
        apply(settings.use_reactive_flushing, true);
        return true;
    case DonkeyKongBananzaProgramId:
        apply(settings.sync_memory_operations, false);
        [[fallthrough]];
    case HyruleWarriorsProgramId:
        apply(settings.gpu_clock, GpuClock::Normal);
        apply(settings.skip_cpu_inner_invalidation, false);
        break;
    case MarioKartWorldProgramId:
    case OcarinaProgramId:
    case KirbyAirRidersProgramId:
    case YoshiProgramId:
        break;
    default:
        return false;
    }
    apply(settings.renderer_backend, RendererBackend::Vulkan);
    apply(settings.resolution_setup, ResolutionSetup::Res1X);
    apply(settings.gpu_accuracy, GpuAccuracy::Low);
    apply(settings.use_asynchronous_shaders, true);
    apply(settings.astc_recompression, AstcRecompression::Bc3);
    apply(settings.vram_usage_mode, VramUsageMode::Conservative);
    apply(settings.use_docked_mode, ConsoleMode::Docked);
    if (id != YoshiProgramId) {
        apply(settings.use_reactive_flushing,
              id != MarioKartWorldProgramId && id != KirbyAirRidersProgramId);
        apply(settings.vsync_mode, VSyncMode::Mailbox);
    }
    // Leave the user's temporal reconstruction and its display filter intact.
    const auto aa = settings.oot_anti_aliasing.GetValue();
    if (!settings.nvidia_dlss.GetValue() &&
        (aa == OotAntiAliasing::Game || aa == OotAntiAliasing::NoSharpening)) {
        apply(settings.scaling_filter, ScalingFilter::ScaleForce);
        apply(settings.anti_aliasing, id == MarioKartWorldProgramId || id == YoshiProgramId
                                          ? AntiAliasing::None
                                          : AntiAliasing::Fxaa);
    }
    return true;
}

inline void SetMarioKartWorldRecommendedSettings(Values& settings, bool global) {
    const auto session = [global](auto& setting, auto value) {
        setting.SetGlobal(global);
        setting.SetValue(value);
    };
    session(settings.renderer_backend, RendererBackend::Vulkan);
    session(settings.resolution_setup, ResolutionSetup::Res1X);
    session(settings.gpu_accuracy, GpuAccuracy::Low);
    session(settings.use_asynchronous_shaders, true);
    session(settings.astc_recompression, AstcRecompression::Bc3);
    session(settings.vram_usage_mode, VramUsageMode::Conservative);
    session(settings.use_reactive_flushing, false);
    session(settings.vsync_mode, VSyncMode::FifoRelaxed);
    session(settings.use_docked_mode, ConsoleMode::Handheld);
    session(settings.scaling_filter, ScalingFilter::ScaleForce);
    session(settings.anti_aliasing, AntiAliasing::Fxaa);
}

inline bool ApplyMarioKartWorldPreset(Values& settings, u64 program_id, bool accepted) {
    if (!accepted || program_id != MarioKartWorldProgramId) {
        return false;
    }
    SetMarioKartWorldRecommendedSettings(settings, false);
    return true;
}

} // namespace Settings
