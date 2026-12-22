// SPDX-License-Identifier: GPL-3.0-or-later

#include "yuzu/dekubi/saves_window.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <stdexcept>
#include <utility>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

#include <JlCompress.h>
#include <fmt/format.h>
#include <QApplication>
#include <QComboBox>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialog>
#include <QFileDialog>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QStandardPaths>
#include <QUrl>
#include <QVBoxLayout>

#include "common/fs/fs_paths.h"
#include "common/fs/path_util.h"
#include "common/common_types.h"

namespace LichiiUi {
namespace {
namespace fs = std::filesystem;

/// A profile folder's saves: <nand>/user/save/0000000000000000 (one folder per user profile id,
/// one per game inside).
struct Place {
    QString name;
    fs::path root;
};

fs::path SaveRoot(const fs::path& nand) {
    return nand / "user" / "save" / "0000000000000000";
}

std::vector<Place> Places() {
    using namespace Common::FS;
    std::vector<Place> places{
        {QStringLiteral("Dekubi"), SaveRoot(GetEdenPath(EdenPath::NANDDir))}};
    constexpr std::array<std::pair<EmuPath, const char*>, 2> others{
        {{LegacyEdenDir, "Eden"}, {LichiiDir, "Dekubi"}}};
    for (const auto& [path, name] : others) {
        if (fs::is_directory(GetLegacyPath(path) / NAND_DIR)) {
            places.push_back({QString::fromLatin1(name), SaveRoot(GetLegacyPath(path) / NAND_DIR)});
        }
    }
    return places;
}

QString Text(const fs::path& path) {
    return QString::fromStdString(Common::FS::PathToUTF8String(path));
}

/// The user profile folders (32 hex digits) in a save root.
std::vector<fs::path> Profiles(const fs::path& root) {
    std::vector<fs::path> result;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(root, ec)) {
        const auto name = entry.path().filename().string();
        if (entry.is_directory(ec) && name.size() == 32 &&
            std::ranges::all_of(name, [](char c) { return std::isxdigit(static_cast<unsigned char>(c)); })) {
            result.push_back(entry.path());
        }
    }
    return result;
}

/// Where the saves under `root` are backed up before a change: <nand>/user/save-backups/<time>.
/// Picked before asking, so the question can say where (the owner, 2026-11-11: always back up,
/// and say where).
fs::path BackupPath(const fs::path& root) {
    const auto stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss"));
    return root.parent_path().parent_path() / "save-backups" / stamp.toStdString();
}

/// Copies `root` to `target` (always made, even when there were no saves yet).
fs::path Backup(const fs::path& root, const fs::path& target) {
    fs::create_directories(target);
    if (fs::is_directory(root)) {
        fs::copy(root, target, fs::copy_options::recursive | fs::copy_options::overwrite_existing);
    }
    return target;
}

/// The user profiles an install really has, as save folder names, from its
/// <nand>/system/save/8000000000000010/su/avators/profiles.dat (8 users of 0xC8 bytes after a
/// 0x10 header; a user's id is 16 bytes, written as its high then low 64-bit half in hex).
std::vector<std::string> SystemProfiles(const fs::path& save_root) {
    // save_root: <nand>/user/save/0000000000000000
    const fs::path nand = save_root.parent_path().parent_path().parent_path();
    std::ifstream file(nand / "system" / "save" / "8000000000000010" / "su" / "avators" /
                           "profiles.dat",
                       std::ios::binary);
    std::vector<char> data((std::istreambuf_iterator<char>(file)), {});
    std::vector<std::string> ids;
    for (std::size_t offset = 0x10; offset + 0xC8 <= data.size(); offset += 0xC8) {
        u64 low{};
        u64 high{};
        std::memcpy(&low, data.data() + offset, sizeof(low));
        std::memcpy(&high, data.data() + offset + 8, sizeof(high));
        if (low != 0 || high != 0) {
            ids.push_back(fmt::format("{:016X}{:016X}", high, low));
        }
    }
    return ids;
}

/// Each game's saves from `from` into `to`, replacing that game's saves there. Each install
/// makes its own user profile, so the saves go into the profile the target really has (its
/// profiles.dat): v5.8.3 kept the source's folder name when the target had no saves yet, and the
/// game never saw them ("Orphaned Profiles Detected", 2026-11-11). Returns how many games.
int CopySaves(const fs::path& from, const fs::path& to) {
    auto sources = Profiles(from);
    const auto users = SystemProfiles(to);
    // With several source profiles, the one the source install's first user owns goes last, so
    // its saves win where both have the same game.
    if (const auto source_users = SystemProfiles(from); !source_users.empty()) {
        std::ranges::stable_partition(sources, [&](const fs::path& p) {
            return p.filename().string() != source_users.front();
        });
    }
    const auto target_profile = [&](const fs::path& source) {
        if (users.empty()) {
            return to / source.filename(); // no profile file: keep the folder as it was
        }
        // The target user with saves already, else its first user.
        for (const auto& id : users) {
            if (fs::is_directory(to / id)) {
                return to / id;
            }
        }
        return to / users.front();
    };
    int games = 0;
    for (const auto& source : sources) {
        const fs::path profile = target_profile(source);
        fs::create_directories(profile);
        for (const auto& game : fs::directory_iterator(source)) {
            if (!game.is_directory()) {
                continue;
            }
            const auto target = profile / game.path().filename();
            fs::remove_all(target);
            fs::copy(game.path(), target, fs::copy_options::recursive);
            ++games;
        }
    }
    return games;
}

/// Tests only: EDEN_NX2_SAVES_TEST_FILE answers the export/import file dialog (the sandbox tests
/// can't drive Windows' own dialog reliably).
QString TestFile() {
    return qEnvironmentVariable("EDEN_NX2_SAVES_TEST_FILE");
}

void Done(QWidget* parent, int games, const fs::path& backup) {
    QString text = games == 1 ? QObject::tr("Done: the saves of 1 game were copied.")
                              : QObject::tr("Done: the saves of %1 games were copied.").arg(games);
    text += QObject::tr("\n\nThe saves that were there before are backed up in:\n%1")
                .arg(Text(backup));
    QMessageBox box(QMessageBox::Information, QObject::tr("Saves"), text, QMessageBox::Ok, parent);
    QAbstractButton* open = box.addButton(QObject::tr("Open backup"), QMessageBox::ActionRole);
    box.exec();
    if (box.clickedButton() == open) {
        QDesktopServices::openUrl(QUrl::fromLocalFile(Text(backup)));
    }
}

} // namespace

void ShowSavesWindow(QWidget* parent, const std::function<bool()>& emulation_running) {
    const auto places = Places();
    QDialog dialog(parent);
    dialog.setObjectName(QStringLiteral("DekubiSavesDialog"));
    dialog.setWindowTitle(QObject::tr("Saves"));
    dialog.setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    dialog.setMinimumSize(620, 440);
    dialog.resize(660, 480);
    QFont big = dialog.font();
    big.setPointSizeF(big.pointSizeF() * 1.15);
    dialog.setFont(big);
    auto* layout = new QGridLayout(&dialog);
    layout->setContentsMargins(32, 28, 32, 28);
    layout->setHorizontalSpacing(24);
    layout->setVerticalSpacing(20);

    const auto blocked = [&] {
        if (emulation_running && emulation_running()) {
            QMessageBox::information(&dialog, QObject::tr("Saves"),
                                     QObject::tr("Close the game first."));
            return true;
        }
        return false;
    };
    const auto failed = [&](const std::exception& error) {
        QMessageBox::warning(&dialog, QObject::tr("Saves"),
                             QObject::tr("That didn't work:\n%1")
                                 .arg(QString::fromUtf8(error.what())));
    };
    const fs::path dekubi = places.front().root;
    // Every change backs up first and says where, before and after (the owner, 2026-11-11).
    const auto confirm = [&](const QString& question, const fs::path& backup_path) {
        return QMessageBox::question(
                   &dialog, QObject::tr("Saves"),
                   question + QObject::tr("\n\nThe saves there now are backed up first, in:\n%1")
                                  .arg(Text(backup_path))) == QMessageBox::Yes;
    };

    auto* export_button = new QPushButton(QObject::tr("Export..."), &dialog);
    export_button->setObjectName(QStringLiteral("DekubiSaveButton"));
    export_button->setMinimumHeight(48);
    export_button->setMinimumWidth(130);
    layout->addWidget(new QLabel(QObject::tr("Your saves to a .zip file"), &dialog), 0, 0);
    layout->addWidget(export_button, 0, 1);
    QObject::connect(export_button, &QPushButton::clicked, &dialog, [&] {
        if (blocked()) {
            return;
        }
        if (Profiles(dekubi).empty()) {
            QMessageBox::information(&dialog, QObject::tr("Saves"),
                                     QObject::tr("Dekubi has no saves yet."));
            return;
        }
        const QString name =
            QObject::tr("Dekubi saves %1.zip")
                .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd")));
        const QString file = !TestFile().isEmpty() ? TestFile() : QFileDialog::getSaveFileName(
            &dialog, QObject::tr("Export saves"),
            QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation) + QLatin1Char('/') +
                name,
            QObject::tr("Zip files (*.zip)"));
        if (file.isEmpty()) {
            return;
        }
        if (!JlCompress::compressDir(file, Text(dekubi), true)) {
            QMessageBox::warning(&dialog, QObject::tr("Saves"),
                                 QObject::tr("Could not write %1").arg(file));
            return;
        }
        QMessageBox::information(&dialog, QObject::tr("Saves"),
                                 QObject::tr("Saves exported to:\n%1").arg(file));
    });

    auto* import_button = new QPushButton(QObject::tr("Import..."), &dialog);
    import_button->setObjectName(QStringLiteral("DekubiSaveButton"));
    import_button->setMinimumHeight(48);
    import_button->setMinimumWidth(130);
    layout->addWidget(new QLabel(QObject::tr("Saves from a .zip file"), &dialog), 1, 0);
    layout->addWidget(import_button, 1, 1);
    QObject::connect(import_button, &QPushButton::clicked, &dialog, [&] {
        if (blocked()) {
            return;
        }
        const QString file = !TestFile().isEmpty() ? TestFile() : QFileDialog::getOpenFileName(
            &dialog, QObject::tr("Import saves"),
            QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation),
            QObject::tr("Zip files (*.zip)"));
        if (file.isEmpty()) {
            return;
        }
        const fs::path temp = dekubi.parent_path().parent_path() / "save-import";
        try {
            fs::remove_all(temp);
            fs::create_directories(temp);
            if (JlCompress::extractDir(file, Text(temp)).isEmpty()) {
                throw std::runtime_error("the zip file is empty or can't be read");
            }
            // A Dekubi export holds the profile folders; a zip of the whole save folder has
            // 0000000000000000 above them.
            fs::path root = temp;
            if (Profiles(root).empty() && !Profiles(temp / "0000000000000000").empty()) {
                root = temp / "0000000000000000";
            }
            if (Profiles(root).empty()) {
                throw std::runtime_error("no saves in that zip file");
            }
            const auto backup_path = BackupPath(dekubi);
            if (!confirm(QObject::tr("Import these saves into Dekubi? The games' saves in "
                                     "Dekubi are replaced."),
                         backup_path)) {
                fs::remove_all(temp);
                return;
            }
            const auto backup = Backup(dekubi, backup_path);
            const int games = CopySaves(root, dekubi);
            fs::remove_all(temp);
            Done(&dialog, games, backup);
        } catch (const std::exception& error) {
            std::error_code ec;
            fs::remove_all(temp, ec);
            failed(error);
        }
    });

    auto* from = new QComboBox(&dialog);
    auto* to = new QComboBox(&dialog);
    from->setMinimumHeight(44);
    to->setMinimumHeight(44);
    for (const auto& place : places) {
        from->addItem(place.name);
        to->addItem(place.name);
    }
    from->setCurrentIndex(places.size() > 1 ? 1 : 0);
    to->setCurrentIndex(0);
    auto* copy_button = new QPushButton(QObject::tr("Copy"), &dialog);
    copy_button->setObjectName(QStringLiteral("DekubiSaveButton"));
    copy_button->setMinimumHeight(48);
    copy_button->setMinimumWidth(130);
    auto* copy_row = new QHBoxLayout;
    copy_row->addWidget(new QLabel(QObject::tr("Copy saves from"), &dialog));
    copy_row->addWidget(from);
    copy_row->addWidget(new QLabel(QObject::tr("to"), &dialog));
    copy_row->addWidget(to);
    copy_row->addStretch(1);
    layout->addLayout(copy_row, 2, 0);
    layout->addWidget(copy_button, 2, 1);
    const auto update = [=] {
        copy_button->setEnabled(places.size() > 1 && from->currentIndex() != to->currentIndex());
    };
    QObject::connect(from, &QComboBox::currentIndexChanged, &dialog, update);
    QObject::connect(to, &QComboBox::currentIndexChanged, &dialog, update);
    update();
    QObject::connect(copy_button, &QPushButton::clicked, &dialog, [&] {
        if (blocked()) {
            return;
        }
        const Place& source = places[from->currentIndex()];
        const Place& target = places[to->currentIndex()];
        if (Profiles(source.root).empty()) {
            QMessageBox::information(&dialog, QObject::tr("Saves"),
                                     QObject::tr("%1 has no saves.").arg(source.name));
            return;
        }
        QString question = QObject::tr("Copy the saves from %1 to %2? The games' saves in %2 "
                                       "are replaced.")
                               .arg(source.name, target.name);
        if (target.name != QStringLiteral("Dekubi")) {
            question += QObject::tr(" Close %1 first.").arg(target.name);
        }
        const auto backup_path = BackupPath(target.root);
        if (!confirm(question, backup_path)) {
            return;
        }
        try {
            const auto backup = Backup(target.root, backup_path);
            const int games = CopySaves(source.root, target.root);
            Done(&dialog, games, backup);
        } catch (const std::exception& error) {
            failed(error);
        }
    });

    // v1.1.0: saves in a profile folder Dekubi has no user for (v5.8.3's copy left some there:
    // "Orphaned Profiles Detected") go into its user's profile.
    const auto orphans = [&] {
        const auto users = SystemProfiles(dekubi);
        std::vector<fs::path> result;
        if (users.empty()) {
            return result;
        }
        for (const auto& profile : Profiles(dekubi)) {
            if (std::ranges::find(users, profile.filename().string()) == users.end()) {
                result.push_back(profile);
            }
        }
        return result;
    };
    int row = 3;
    if (!orphans().empty()) {
        auto* fix_button = new QPushButton(QObject::tr("Fix"), &dialog);
        fix_button->setObjectName(QStringLiteral("DekubiSaveButton"));
        fix_button->setMinimumHeight(48);
        fix_button->setMinimumWidth(130);
        layout->addWidget(new QLabel(QObject::tr("Saves that don't show up in the game"), &dialog),
                          row, 0);
        layout->addWidget(fix_button, row, 1);
        ++row;
        QObject::connect(fix_button, &QPushButton::clicked, &dialog, [&, fix_button] {
            if (blocked()) {
                return;
            }
            const auto backup_path = BackupPath(dekubi);
            if (!confirm(QObject::tr("Move the saves that don't show up into your Dekubi "
                                     "profile?"),
                         backup_path)) {
                return;
            }
            try {
                const auto backup = Backup(dekubi, backup_path);
                const auto users = SystemProfiles(dekubi);
                fs::path user = dekubi / users.front();
                for (const auto& id : users) {
                    if (fs::is_directory(dekubi / id)) {
                        user = dekubi / id;
                        break;
                    }
                }
                fs::create_directories(user);
                int games = 0;
                for (const auto& orphan : orphans()) {
                    for (const auto& game : fs::directory_iterator(orphan)) {
                        if (!game.is_directory()) {
                            continue;
                        }
                        const auto target = user / game.path().filename();
                        fs::remove_all(target);
                        fs::copy(game.path(), target, fs::copy_options::recursive);
                        ++games;
                    }
                    fs::remove_all(orphan); // copied above, and in the backup
                }
                fix_button->setEnabled(false);
                Done(&dialog, games, backup);
            } catch (const std::exception& error) {
                failed(error);
            }
        });
    }

    auto* close = new QPushButton(QObject::tr("Close"), &dialog);
    close->setObjectName(QStringLiteral("DekubiSavePrimary"));
    close->setMinimumHeight(48);
    close->setMinimumWidth(130);
    QObject::connect(close, &QPushButton::clicked, &dialog, &QDialog::accept);
    layout->addWidget(close, row, 1);

    struct SavesKeyFilter : public QObject {
        QDialog* dlg;
        explicit SavesKeyFilter(QDialog* d) : QObject(d), dlg(d) {}
        bool eventFilter(QObject* watched, QEvent* event) override {
            if (event->type() == QEvent::KeyPress) {
                auto* ke = static_cast<QKeyEvent*>(event);
                const int k = ke->key();
                if (k == Qt::Key_Escape) {
                    dlg->accept();
                    return true;
                }
                if (k == Qt::Key_Return || k == Qt::Key_Enter || k == Qt::Key_Space) {
                    if (auto* btn = qobject_cast<QAbstractButton*>(QApplication::focusWidget())) {
                        btn->click();
                        return true;
                    }
                }
            }
            return false;
        }
    };
    dialog.installEventFilter(new SavesKeyFilter(&dialog));
    export_button->setFocus();
    dialog.exec();
}

} // namespace LichiiUi



