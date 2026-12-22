// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QWidget>

namespace LichiiUi {

/// Scans hardware specs and displays an auto-recommendation popup dialog with optimal settings.
/// If force is false, it only shows if UISettings::values.hardware_recommendation_shown is false.
void ShowHardwareRecommendationDialog(QWidget* parent, bool force = false);

} // namespace LichiiUi
