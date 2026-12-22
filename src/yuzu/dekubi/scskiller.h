// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include <QString>

#include "common/common_types.h"

class QWidget;

namespace Core {
class System;
}

namespace LichiiUi {

struct ScsGameEntry {
    QString title;
    QString path;
    u64 program_id = 0;
};

struct ScsKillerHooks {
    Core::System* system = nullptr;
    std::function<bool()> emulation_running;
    std::function<std::vector<ScsGameEntry>()> list_games;
    std::function<void()> request_live_precompile;
};

/// Handles elevated CLI helper invocations (--scs-set-nvidia-cache, --scs-shader-cleanup) before
/// the single-instance mutex or Qt GUI startup. Returns true if a CLI command was handled (with
/// its exit code in `exit_code`).
bool HandleScsKillerCli(int argc, char* argv[], int* exit_code);

/// Checks if the GPU driver version changed since the last run and invalidates stale warm markers
/// while preserving valid NX2KEPT5 translated SPIR-V caches for fast re-warming.
void CheckScsDriverUpdateOnStartup();

/// Automatically runs SCSKiller's fast pre-launch checks before a game boots (driver update check,
/// silent NVIDIA shader cache unlock, AMD persistent cache & fast-path prep). Controlled by
/// EDEN_NX2_SCS_AUTO_LAUNCH (default: enabled).
void RunScsKillerOnGameLaunch();

/// Opens the native Dekubi SCSKiller (Shader Compilation Stutter Killer & Cache Manager) dialog.
void ShowScsKillerWindow(QWidget* parent, ScsKillerHooks hooks);

} // namespace LichiiUi
