// SPDX-License-Identifier: GPL-3.0-or-later

// MainWindow's Dekubi setup, kept out of main_window.cpp so Dekubi merges stay clean. It runs
// once at the end of the constructor and does nothing in a Dekubi build.

#include <algorithm>
#include <set>
#include <QApplication>
#include <QFile>
#include <QFileInfo>
#include <QMessageBox>
#include <QPushButton>
#include <QStandardItemModel>
#include <QStatusBar>
#include <QTimer>

#include <fmt/format.h>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include "common/fs/fs.h"
#include "common/fs/fs_util.h"
#include "common/fs/path_util.h"
#include "common/logging.h"
#include "common/settings.h"
#include "core/core.h"
#include "qt_common/config/uisettings.h"
#include "qt_common/qt_common.h"
#include "qt_common/util/game.h"
#include "ui_main.h"
#include "video_core/gpu.h"
#include "video_core/shader_notify.h"
#include "yuzu/dekubi/dekubi_ui.h"
#include "yuzu/dekubi/scskiller.h"
#include "yuzu/dekubi/switches_window.h"
#include "yuzu/bootmanager.h"
#include "yuzu/dekubi/game_controls.h"
#include "yuzu/dekubi/hardware_recommend.h"
#include "yuzu/dekubi/home.h"
#include "yuzu/dekubi/mod_menu.h"
#include "yuzu/dekubi/precompile_gate.h"
#include "yuzu/dekubi/whats_new.h"
#include "yuzu/game/game_list.h"
#include "qt_common/game_list/game_list_p.h"
#include "yuzu/main_window.h"
#include "yuzu/multiplayer/state.h"
#include "yuzu/util/clickable_label.h"
#include "yuzu/fritchii/max_resolution.h"

namespace {

// Installs the OoT "Low Resolution" mods shipped in dekubi.qrc into the load folder, once, switched
// off in Add-Ons (an add-on is named after its folder, brackets included). Existing files are never
// overwritten. Returns whether settings changed.
bool InstallBundledOcarinaMods() {
    if (UISettings::values.oot_lowres_mods_installed.GetValue()) {
        return false;
    }
    constexpr u64 OcarinaOfTime = 0x0400486024DEC000ULL;
    const auto mod_dir = Common::FS::GetEdenPath(Common::FS::EdenPath::LoadDir) /
                         fmt::format("{:016X}", OcarinaOfTime);
    bool installed = false;
    bool failed = false;
    for (const char* res : {"360p", "540p", "720p"}) {
        const std::string addon = fmt::format("[Low Resolution - {}]", res);
        const auto path = mod_dir / addon / "exefs" / fmt::format("{}.pchtxt", res);
        if (Common::FS::Exists(path)) {
            continue;
        }
        QFile source(QStringLiteral(":/oot_mods/%1.pchtxt").arg(QLatin1String(res)));
        QFile target(QString::fromStdString(Common::FS::PathToUTF8String(path)));
        if (!source.open(QIODevice::ReadOnly) || !Common::FS::CreateParentDirs(path) ||
            !target.open(QIODevice::WriteOnly)) {
            LOG_ERROR(Frontend, "Bundled mods: could not install {}", addon);
            failed = true;
            continue;
        }
        target.write(source.readAll());
        auto& disabled = Settings::values.disabled_addons[OcarinaOfTime];
        if (std::find(disabled.begin(), disabled.end(), addon) == disabled.end()) {
            disabled.push_back(addon);
            std::sort(disabled.begin(), disabled.end());
        }
        installed = true;
        LOG_INFO(Frontend, "Bundled mods: installed {} for {:016X} (off in Add-Ons)", addon,
                 OcarinaOfTime);
    }
    if (installed) {
        // The game list caches OoT's add-on column; drop it so the new mods show.
        Common::FS::RemoveFile(Common::FS::GetEdenPath(Common::FS::EdenPath::CacheDir) /
                               "game_list" / fmt::format("{:016X}.pv.txt", OcarinaOfTime));
    }
    if (failed) {
        return installed; // try the rest again on the next start
    }
    UISettings::values.oot_lowres_mods_installed.SetValue(true);
    return true;
}

} // Anonymous namespace

void MainWindow::SetUpLichiiUi() {
    if (!LichiiUi::Enabled()) {
        return;
    }

    if (InstallBundledOcarinaMods()) {
        OnSaveConfig();
    }

    // Only prompt/switch off Max Resolution on very small cards (< 6 GB) so cards with
    // 8 GB+ (like RTX 5060, RTX 4080, etc.) keep crisp native resolution without downscaling.
    // FritchiiMaxResolution::SwitchOffOnce();

    // For players whose cache went bad: the game's whole shader folder (pipeline caches,
    // precompiled pipelines and what their preparation kept), after a confirmation. Not while a
    // game runs, which has those files open.
    constexpr u64 OcarinaOfTime = 0x0400486024DEC000ULL;
    const auto delete_shader_cache = [this](u64 program_id) {
        const QString title = tr("Delete Shader Cache");
        if (emulation_running || boot_in_progress) {
            QMessageBox::information(this, title, tr("Stop the game first."));
            return;
        }
        QMessageBox box(QMessageBox::Warning, title,
                        program_id == OcarinaOfTime ? tr("Delete OoT's shader cache?")
                                                    : tr("Delete this game's shader cache?"),
                        QMessageBox::NoButton, this);
        box.setInformativeText(tr("Only if the game crashes or looks wrong because of it. The "
                                  "shaders are prepared again on the next start."));
        QPushButton* remove = box.addButton(tr("Delete"), QMessageBox::DestructiveRole);
        box.setDefaultButton(box.addButton(QMessageBox::Cancel));
        box.exec();
        if (box.clickedButton() == remove) {
            QtCommon::Game::RemoveAllTransferableShaderCaches(program_id);
        }
    };

    LichiiUi::RestructureMenus(
        *ui, *this,
        {.export_log = [this] { OnExportLog(); },
         .whats_new = [this] { LichiiUi::ShowWhatsNew(this); },
         .delete_shader_cache = [delete_shader_cache] { delete_shader_cache(OcarinaOfTime); },
         .switches =
             [this] {
                 LichiiUi::ShowSwitchesWindow(
                     this, [this] { return emulation_running || boot_in_progress; });
             }});

    // Shutdown clears emulation_running before the window closes. Keep deferred prompts
    // out of that interval so their modal loops cannot keep the application alive.
    // "What's new" once per version after an update, when nothing else is on screen: no other
    // dialog (first-launch question, update offer, restart note) and no game running.
    const bool used_before = Settings::values.oot_fps_asked.GetValue();
    if (LichiiUi::ShouldShowWhatsNew(used_before)) {
        auto* timer = new QTimer(this);
        timer->setInterval(1500);
        connect(timer, &QTimer::timeout, this, [this, timer] {
            const bool first_question_pending =
                !launched_with_game && !Settings::values.oot_fps_asked.GetValue();
            if (QApplication::activeModalWidget() != nullptr || first_question_pending ||
                close_pending || emulation_running || boot_in_progress) {
                return;
            }
            timer->stop();
            timer->deleteLater();
            LichiiUi::MarkWhatsNewSeen();
            OnSaveConfig();
            LichiiUi::ShowWhatsNew(this);
        });
        timer->start();
    } else if (!used_before) {
        OnSaveConfig(); // a first install recorded its version
    }

#ifdef _WIN32
    // On 8 GB PCs, remind once to set Windows virtual memory (page file) to at least 16 GB.
    if (!UISettings::values.pagefile_notice_shown.GetValue()) {
        MEMORYSTATUSEX mem{};
        mem.dwLength = sizeof(mem);
        if (GlobalMemoryStatusEx(&mem)) {
            constexpr u64 GiB = 1024ULL * 1024ULL * 1024ULL;
            const u64 phys_ram = mem.ullTotalPhys;
            const u64 commit_limit = mem.ullTotalPageFile;
            const u64 pagefile_size = commit_limit > phys_ram ? (commit_limit - phys_ram) : 0;
            if (phys_ram <= 9 * GiB && pagefile_size < 12 * GiB) {
                auto* timer = new QTimer(this);
                timer->setInterval(1500);
                connect(timer, &QTimer::timeout, this, [this, timer] {
                    const bool first_question_pending =
                        !launched_with_game && !Settings::values.oot_fps_asked.GetValue();
                    if (QApplication::activeModalWidget() != nullptr || first_question_pending ||
                        close_pending || emulation_running || boot_in_progress) {
                        return;
                    }
                    timer->stop();
                    timer->deleteLater();
                    UISettings::values.pagefile_notice_shown.SetValue(true);
                    OnSaveConfig();
                    QMessageBox::information(
                        this, tr("Virtual Memory"),
                        tr("Your PC has 8 GB of RAM. Ocarina of Time needs more memory than that, "
                           "so Windows uses the page file. To avoid out-of-memory crashes, set "
                           "Windows virtual memory (page file) to at least 16 GB: Settings > "
                           "System > About > Advanced system settings > Performance Settings > "
                           "Advanced > Virtual memory."));
                });
                timer->start();
            }
        }
    }
#endif

    // Log sharing: asked once; nothing is sent unless the player says yes. 3.0.1 asks once more
    // (every game now, not only OoT), also those who answered the OoT-only question.
    // A process that forbids uploads must not collect or persist first-run consent.
    // Leave the question pending for the next normal launch.
    if (qEnvironmentVariableIntValue("DEKUBI_DISABLE_LOG_SHARING") != 1 &&
        !UISettings::values.share_logs_all_asked.GetValue()) {
        auto* timer = new QTimer(this);
        timer->setInterval(2000);
        connect(timer, &QTimer::timeout, this, [this, timer] {
            const bool first_question_pending =
                !launched_with_game && !Settings::values.oot_fps_asked.GetValue();
            if (QApplication::activeModalWidget() != nullptr || first_question_pending ||
                close_pending || emulation_running || boot_in_progress) {
                return;
            }
            timer->stop();
            timer->deleteLater();
            const auto answer = QMessageBox::question(
                this, tr("Help improve Dekubi"),
                tr("When you stop a game or it hits an error, may Dekubi send its log and a "
                   "short system summary (CPU, GPU, settings, the game's name) to the Dekubi "
                   "developers? This now covers every game, not only Ocarina of Time.\n\n"
                   "An anonymous performance summary (game, GPU, FPS) may appear on the "
                   "Dekubi website (dekubi.github.io).\n\n"
                   "Your Windows user name and PC name are removed first. Nothing else from your "
                   "PC is sent. You can change this later in the settings file "
                   "(share_logs)."),
                QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
            UISettings::values.share_logs.SetValue(answer == QMessageBox::Yes);
            UISettings::values.share_logs_asked.SetValue(true);
            UISettings::values.share_logs_all_asked.SetValue(true);
            UISettings::values.share_logs_public.SetValue(answer == QMessageBox::Yes);
            OnSaveConfig();
        });
        timer->start();
    }

    // Hardware auto-recommendation: scan specs on first launch and show closeable recommendation popup.
    if (!UISettings::values.hardware_recommendation_shown.GetValue()) {
        auto* rec_timer = new QTimer(this);
        rec_timer->setInterval(1200);
        connect(rec_timer, &QTimer::timeout, this, [this, rec_timer] {
            if (QApplication::activeModalWidget() != nullptr || close_pending ||
                emulation_running || boot_in_progress) {
                return;
            }
            rec_timer->stop();
            rec_timer->deleteLater();
            LichiiUi::ShowHardwareRecommendationDialog(this, false);
            OnSaveConfig();
        });
        rec_timer->start();
    }

    const auto open_scskiller = [this] {
        LichiiUi::ShowScsKillerWindow(
            this,
            {.system = QtCommon::system.get(),
             .emulation_running = [this] { return emulation_running || boot_in_progress; },
             .list_games =
                 [this]() -> std::vector<LichiiUi::ScsGameEntry> {
                     std::vector<LichiiUi::ScsGameEntry> out;
                     std::set<QString> seen;
                     auto* model = game_list ? game_list->GetModel() : nullptr;
                     if (!model) {
                         return out;
                     }
                     const auto add_item = [&](const QStandardItem* item) {
                         if (!item || item->data(GameListItem::TypeRole).toInt() !=
                                          static_cast<int>(GameListItemType::Game)) {
                             return;
                         }
                         const QString path =
                             item->data(GameListItemPath::FullPathRole).toString();
                         if (path.isEmpty() || !seen.insert(path).second) {
                             return;
                         }
                         LichiiUi::ScsGameEntry entry;
                         entry.path = path;
                         entry.program_id =
                             item->data(GameListItemPath::ProgramIdRole).toULongLong();
                         entry.title = item->data(GameListItemPath::TitleRole).toString();
                         if (entry.title.isEmpty()) {
                             entry.title = QFileInfo(path).completeBaseName();
                         }
                         out.push_back(std::move(entry));
                     };
                     for (int row = 0; row < model->rowCount(); ++row) {
                         const QStandardItem* top = model->item(row);
                         if (!top) {
                             continue;
                         }
                         if (top->hasChildren()) {
                             for (int child = 0; child < top->rowCount(); ++child) {
                                 add_item(top->child(child));
                             }
                         } else {
                             add_item(top);
                         }
                     }
                     return out;
                 },
             .request_live_precompile =
                 [] {
                     if (QtCommon::system && QtCommon::system->IsPoweredOn()) {
                         auto& notify = QtCommon::system->GPU().ShaderNotify();
                         notify.SetPrecompileFullSpeed(true);
                         notify.RequestPrecompile();
                     }
                 }});
    };

    // 2.0.7/2.0.8 (owner): no SCSKiller launch option anywhere; its features run automatically.

    if (ui->menu_Help) {
        ui->menu_Help->addAction(tr("Auto-Recommend Hardware Settings..."), [this] {
            LichiiUi::ShowHardwareRecommendationDialog(this, true);
            OnSaveConfig();
        });
    }

    // Status bar: the everyday controls stay (60/30 FPS, docked, volume); renderer, accuracy,
    // filter, anti-aliasing and effects move into one Graphics button. The old buttons stay
    // hidden: they still hold the state the rest of the window updates.
    for (QWidget* expert : {static_cast<QWidget*>(renderer_status_button),
                            static_cast<QWidget*>(gpu_accuracy_button),
                            static_cast<QWidget*>(filter_status_button),
                            static_cast<QWidget*>(aa_status_button),
                            static_cast<QWidget*>(post_shader_status_button),
                            static_cast<QWidget*>(refresh_button)}) {
        if (expert) {
            expert->hide();
        }
    }
    multiplayer_state->GetStatusText()->hide();
    LichiiUi::GraphicsHooks graphics{
        .refresh =
            [this] {
                UpdateStatusButtons();
#ifdef HAS_RESHADE
                UpdatePostShaderText();
#endif
            },
        .renderer_locked = [this] { return !renderer_status_button->isEnabled(); },
        .open_settings = [this] { OnConfigure(); },
#ifdef HAS_RESHADE
        .open_effects = [this] { OnPostProcessingShaders(); },
#endif
    };
    statusBar()->insertPermanentWidget(0, LichiiUi::MakeGraphicsButton(this, graphics));

    // Home screen and rail.
    LichiiUi::HomeHooks home{
        .play = [this](const QString& path, u64 program_id) { OnGameListLoadFile(path, program_id); },
        .add_folder = [this] { OnGameListAddDirectory(); },
        .open_settings = [this] { OnConfigure(); },
        .open_scskiller = open_scskiller,
        .game_settings =
            [this](u64 program_id, const std::string& path) {
                OpenPerGameConfiguration(program_id, path);
            },
        .delete_shader_cache = delete_shader_cache,
        .game_menu =
            [this](QMenu& menu, u64 program_id, const std::string& path) {
                game_list->AddGameMenu(menu, program_id, path);
            },
        .game_list_empty = [this] { return game_list->IsEmpty(); },
        .single_window = [this] { return ui->action_Single_Window_Mode->isChecked(); },
        .emulation_running = [this] { return emulation_running; },
        .is_fullscreen = [this] { return ui->action_Fullscreen && ui->action_Fullscreen->isChecked(); },
        .return_to_game =
            [this] {
                if (render_window) {
                    render_window->setFocus();
                }
            },
        .model = game_list->GetModel(),
        .help_menu = ui->menu_Help,
        .classic_menus = {ui->menu_File, ui->menu_Emulation, ui->menu_View, ui->menu_Tools,
                          ui->menu_Help},
    };
    dekubi_home = new LichiiUi::Home(this, ui->horizontalLayout, game_list,
                                         game_list_placeholder, std::move(home));
    connect(this, &MainWindow::EmulationStarting, dekubi_home,
            &LichiiUi::Home::OnEmulationStarting);
    connect(this, &MainWindow::EmulationStopping, dekubi_home,
            &LichiiUi::Home::OnEmulationStopping);

    // In-game controls: the menu bar is gone and the rail steps aside while a game runs.
    auto* controls = new LichiiUi::GameControls(
        this, {.render = [this] { return static_cast<QWidget*>(render_window); },
               .running = [] { return QtCommon::emu_thread && QtCommon::emu_thread->IsRunning(); },
               .pause = ui->action_Pause,
               .restart = ui->action_Restart,
               .stop = ui->action_Stop,
               .fullscreen = ui->action_Fullscreen,
               .menus = {ui->menu_File, ui->menu_Emulation, ui->menu_View, ui->menu_Tools,
                         ui->menu_Help},
               .toggle_fps = [this] { OnToggleOotFrameRate(); },
               .set_fps_mode = [this](int mode) { SetFrameRateMode(mode); },
               .fps_text =
                   [] {
                       if (Settings::values.oot_30fps.GetValue()) return QStringLiteral("30 FPS");
                       if (!Settings::values.oot_high_refresh.GetValue()) return QStringLiteral("60 FPS");
                       return QStringLiteral("UNCAPPED");
                   }});
    connect(this, &MainWindow::EmulationStarting, controls, &LichiiUi::GameControls::Start);
    connect(this, &MainWindow::EmulationStopping, controls, &LichiiUi::GameControls::Stop);

    // "Preparing shaders" before the game starts when its precompiled pipelines need preparing.
    auto* gate = new LichiiUi::PrecompileGate(
        this, statusBar(),
        {.pause = [this] { OnPauseGame(); },
         .resume = [this] { OnStartGame(); },
         .game_name = [] {
             return QtCommon::system &&
                            QtCommon::system->GetApplicationProcessProgramID() == OcarinaOfTime
                        ? QStringLiteral("OoT")
                        : tr("the game");
         }});
    connect(this, &MainWindow::EmulationStarting, gate,
            &LichiiUi::PrecompileGate::OnEmulationStarting);
    connect(this, &MainWindow::EmulationStopping, gate,
            &LichiiUi::PrecompileGate::OnEmulationStopping);

    // OoT's mod menu (F2 or the Mods button).
    auto* mod_menu = new LichiiUi::ModMenu(this, statusBar());
    connect(this, &MainWindow::EmulationStarting, mod_menu,
            &LichiiUi::ModMenu::OnEmulationStarting);
    connect(this, &MainWindow::EmulationStopping, mod_menu,
            &LichiiUi::ModMenu::OnEmulationStopping);
}



