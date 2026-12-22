// SPDX-License-Identifier: GPL-3.0-or-later

#include "yuzu/fritchii/max_resolution.h"

#include <algorithm>
#include <string>

#include <fmt/format.h>

#include <QWidget>

#include "common/common_types.h"
#include "common/fs/fs.h"
#include "common/fs/path_util.h"
#include "common/logging.h"
#include "common/settings.h"
#include "qt_common/util/vk.h"

namespace FritchiiMaxResolution {
namespace {

constexpr u64 OcarinaTitleId = 0x0400486024DEC000ULL;
constexpr const char* AddonName = "Max Resolution (built-in)";

} // Anonymous namespace

bool Saved() {
    const auto it = Settings::values.disabled_addons.find(OcarinaTitleId);
    return it == Settings::values.disabled_addons.end() ||
           std::find(it->second.begin(), it->second.end(), AddonName) == it->second.end();
}

void Save(bool on) {
    if (on == Saved()) {
        return;
    }
    auto& disabled = Settings::values.disabled_addons[OcarinaTitleId];
    if (on) {
        std::erase(disabled, std::string{AddonName});
    } else {
        disabled.emplace_back(AddonName);
        std::sort(disabled.begin(), disabled.end());
    }
    Common::FS::RemoveFile(Common::FS::GetEdenPath(Common::FS::EdenPath::CacheDir) / "game_list" /
                           fmt::format("{:016X}.pv.txt", OcarinaTitleId));
}

bool SwitchOffOnce() {
    const auto marker_path =
        Common::FS::GetEdenPath(Common::FS::EdenPath::ConfigDir) / ".maxres_checked";
    if (Common::FS::Exists(marker_path)) {
        return false;
    }
    (void)Common::FS::NewFile(marker_path);
    const bool was_on = Saved();
    Save(false);
    LOG_INFO(Frontend, "Max Resolution: switched off once (was {})", was_on ? "on" : "off");
    return true;
}

bool OfferOnce(QWidget* parent, const std::vector<VkDeviceInfo::Record>& records) {
    return false;
}

} // namespace FritchiiMaxResolution
