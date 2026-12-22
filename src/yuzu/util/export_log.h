// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <vector>

#include "common/common_types.h"
#include <QString>

class QWidget;

namespace VkDeviceInfo {
class Record;
}

namespace ExportLog {

/// Asks where to save (Desktop by default), then writes one zip that players can post in a
/// Discord issue: this session's log, the previous one, and a short summary of the PC, the
/// build and the settings that matter for support. The Windows user name and PC name are
/// removed from everything. Shows the zip in Explorer and says in plain words what is inside.
void Export(QWidget* parent, const std::vector<VkDeviceInfo::Record>& vk_device_records);

/// Silently bundles this session's log, previous session's log, and anonymized hardware info,
/// and sends it to the log relay (Dekubi's Discord) when the player agreed (share_logs). Any game
/// since 3.0.1; a yes given before 3.0.1 (share_logs_all_asked not set) still covers OoT only.
void SyncGameLogBackground(const std::vector<VkDeviceInfo::Record>& vk_device_records,
                           u64 program_id, const QString& game_name,
                           const QString& reason = QString());

} // namespace ExportLog
