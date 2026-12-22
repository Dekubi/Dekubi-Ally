// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: 2016 Citra Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <memory>
#include <QApplication>
#include <QBoxLayout>
#include <QScrollArea>
#include <QScrollBar>
#include <QTabWidget>
#include <QScreen>
#include <QTabBar>
#include <QKeyEvent>
#include <QLabel>
#include <QPushButton>
#include <QSlider>
#include "common/logging.h"
#include "common/settings.h"
#include "common/settings_enums.h"
#include "core/core.h"
#include "qt_common/config/uisettings.h"
#include "qt_common/util/vk.h"
#include "ui_configure.h"
#include "yuzu/configuration/configure_applets.h"
#include "yuzu/configuration/configure_audio.h"
#include "yuzu/configuration/configure_cpu.h"
#include "yuzu/configuration/configure_debug_tab.h"
#include "yuzu/configuration/configure_dialog.h"
#include "yuzu/configuration/configure_filesystem.h"
#include "yuzu/configuration/configure_general.h"
#include "yuzu/configuration/configure_graphics.h"
#include "yuzu/configuration/configure_graphics_advanced.h"
#include "yuzu/configuration/configure_graphics_extensions.h"
#include "yuzu/configuration/configure_hotkeys.h"
#include "yuzu/configuration/configure_input.h"
#include "yuzu/configuration/configure_input_player.h"
#include "yuzu/configuration/configure_network.h"
#include "yuzu/configuration/configure_profile_manager.h"
#include "yuzu/configuration/configure_system.h"
#include "yuzu/configuration/configure_ui.h"
#include "yuzu/configuration/configure_web.h"
#include "yuzu/hotkeys.h"
#include "yuzu/dekubi/dekubi_ui.h"

ConfigureDialog::ConfigureDialog(QWidget* parent, HotkeyRegistry& registry_,
                                 InputCommon::InputSubsystem* input_subsystem,
                                 std::vector<VkDeviceInfo::Record>& vk_device_records,
                                 Core::System& system_, bool enable_web_config)
    : QDialog(parent), ui{std::make_unique<Ui::ConfigureDialog>()}, registry(registry_),
      system{system_},
      builder{std::make_unique<ConfigurationShared::Builder>(this, !system_.IsPoweredOn())},
      applets_tab{std::make_unique<ConfigureApplets>(system_, nullptr, *builder, this)},
      audio_tab{std::make_unique<ConfigureAudio>(system_, nullptr, *builder, this)},
      cpu_tab{std::make_unique<ConfigureCpu>(system_, nullptr, *builder, this)},
      debug_tab_tab{std::make_unique<ConfigureDebugTab>(system_, this)},
      filesystem_tab{std::make_unique<ConfigureFilesystem>(this)},
      general_tab{std::make_unique<ConfigureGeneral>(system_, nullptr, *builder, this)},
      graphics_advanced_tab{
          std::make_unique<ConfigureGraphicsAdvanced>(system_, nullptr, *builder, this)},
      graphics_extensions_tab{
          std::make_unique<ConfigureGraphicsExtensions>(system_, nullptr, *builder, this)},
      ui_tab{std::make_unique<ConfigureUi>(system_, this)},
      graphics_tab{std::make_unique<ConfigureGraphics>(
          system_, vk_device_records, [&]() { graphics_advanced_tab->ExposeComputeOption(); },
          [this](Settings::AspectRatio ratio, Settings::ResolutionSetup setup) {
              ui_tab->UpdateScreenshotInfo(ratio, setup);
          },
          nullptr, *builder, this)},
      hotkeys_tab{std::make_unique<ConfigureHotkeys>(system_.HIDCore(), this)},
      input_tab{std::make_unique<ConfigureInput>(system_, this)},
      network_tab{std::make_unique<ConfigureNetwork>(system_, this)},
      profile_tab{std::make_unique<ConfigureProfileManager>(system_, this)},
      system_tab{std::make_unique<ConfigureSystem>(system_, nullptr, *builder, this)},
      web_tab{std::make_unique<ConfigureWeb>(this)} {
    Settings::SetConfiguringGlobal(true);

    ui->setupUi(this);

    ui->tabWidget->addTab(applets_tab.get(), tr("Applets"));
    ui->tabWidget->addTab(audio_tab.get(), tr("Audio"));
    ui->tabWidget->addTab(cpu_tab.get(), tr("CPU"));
    ui->tabWidget->addTab(debug_tab_tab.get(), tr("Debug"));
    ui->tabWidget->addTab(filesystem_tab.get(), tr("Filesystem"));
    ui->tabWidget->addTab(general_tab.get(), tr("General"));
    ui->tabWidget->addTab(graphics_tab.get(), tr("Graphics"));
    ui->tabWidget->addTab(graphics_advanced_tab.get(), tr("GraphicsAdvanced"));
    ui->tabWidget->addTab(graphics_extensions_tab.get(), tr("GraphicsExtra"));
    ui->tabWidget->addTab(hotkeys_tab.get(), tr("Hotkeys"));
    ui->tabWidget->addTab(input_tab.get(), tr("Controls"));
    ui->tabWidget->addTab(profile_tab.get(), tr("Profiles"));
    ui->tabWidget->addTab(network_tab.get(), tr("Network"));
    ui->tabWidget->addTab(system_tab.get(), tr("System"));
    ui->tabWidget->addTab(ui_tab.get(), tr("Game List"));
    ui->tabWidget->addTab(web_tab.get(), tr("Web"));

    web_tab->SetWebServiceConfigEnabled(enable_web_config);
    hotkeys_tab->Populate(registry);

    input_tab->Initialize(input_subsystem);

    general_tab->SetResetCallback([&] { this->close(); });

    SetConfiguration();
    PopulateSelectionList();

    connect(ui->tabWidget, &QTabWidget::currentChanged, this, [this](int index) {
        if (index != -1) {
            debug_tab_tab->SetCurrentIndex(0);
        }
    });
    connect(ui_tab.get(), &ConfigureUi::LanguageChanged, this, &ConfigureDialog::OnLanguageChanged);
    connect(general_tab.get(), &ConfigureGeneral::ExternalContentDirsChanged, this,
            &ConfigureDialog::ExternalContentDirsChanged);
    connect(ui->selectorList, &QListWidget::itemSelectionChanged, this,
            &ConfigureDialog::UpdateVisibleTabs);

    if (system.IsPoweredOn()) {
        QPushButton* apply_button = ui->buttonBox->addButton(QDialogButtonBox::Apply);
        connect(apply_button, &QAbstractButton::clicked, this,
                &ConfigureDialog::HandleApplyButtonClicked);
    }

    adjustSize();
    ui->selectorList->setCurrentRow(0);
    if (LichiiUi::Enabled()) {
        // After the first group is shown: its pages sit in scroll areas by then, so the window
        // can take a normal size.
        setWindowTitle(tr("Settings"));
        ui->label->setText(tr("Some settings can't change while a game runs."));
        ui->label->setVisible(system.IsPoweredOn());
        ui->selectorList->setFixedWidth(200);
        layout()->setSizeConstraint(QLayout::SetNoConstraint);
        setMinimumSize(640, 460);
        // 2.0.7: the size comes from the screen it opens on (a 7" 1080p handheld and a 4K
        // monitor both fit) and stays put while categories change.
        const QScreen* const screen = parentWidget() ? parentWidget()->screen() : this->screen();
        const QRect avail = screen ? screen->availableGeometry() : QRect{0, 0, 1280, 800};
        const int width = std::clamp(avail.width() * 72 / 100, 640, 1600);
        const int height = std::clamp(avail.height() * 85 / 100, 460, 1100);
        resize(width, height);
        move(avail.center() - QPoint{width / 2, height / 2});
        // Touch: bigger rows in the category list.
        ui->selectorList->setStyleSheet(QStringLiteral("QListWidget::item { padding: 12px 8px; }"));

        // A normal window (minimise, maximise, close), with an optional full screen that is
        // remembered: the "Full screen" button or F11.
        setWindowFlag(Qt::WindowContextHelpButtonHint, false);
        setWindowFlag(Qt::WindowMinMaxButtonsHint, true);
        setWindowFlag(Qt::WindowCloseButtonHint, true);
        fullscreen_button = ui->buttonBox->addButton(QString{}, QDialogButtonBox::ActionRole);
        connect(fullscreen_button, &QPushButton::clicked, this, &ConfigureDialog::ToggleFullScreen);
        if (UISettings::values.settings_fullscreen.GetValue()) {
            setWindowState(windowState() | Qt::WindowFullScreen);
        }
        UpdateFullScreenButton();

        // OoT's own values (Configure Game) beat these, the usual "my settings didn't apply".
        if (const QStringList overrides = LichiiUi::OcarinaGameOverrides();
            !overrides.isEmpty()) {
            auto* const banner = new QWidget(this);
            auto* const row = new QHBoxLayout(banner);
            row->setContentsMargins(0, 0, 0, 8);
            auto* const text = new QLabel(
                tr("Ocarina of Time keeps its own value for %n of these settings, so changes "
                   "here don't reach it.",
                   nullptr, static_cast<int>(overrides.size())),
                banner);
            text->setWordWrap(true);
            text->setToolTip(overrides.join(QLatin1Char('\n')));
            auto* const use_global = new QPushButton(tr("Use these for OoT too"), banner);
            row->addWidget(text, 1);
            row->addWidget(use_global);
            if (auto* const main = qobject_cast<QBoxLayout*>(layout())) {
                main->insertWidget(0, banner);
            }
            connect(use_global, &QPushButton::clicked, this, [banner] {
                if (LichiiUi::ClearOcarinaGameOverrides()) {
                    banner->hide();
                }
            });
        }
    }

    ui->selectorList->setFocus();
}

void ConfigureDialog::ToggleFullScreen() {
    const bool full = !isFullScreen();
    setWindowState(full ? (windowState() | Qt::WindowFullScreen)
                        : (windowState() & ~Qt::WindowFullScreen));
    UISettings::values.settings_fullscreen.SetValue(full);
    UpdateFullScreenButton();
}

void ConfigureDialog::UpdateFullScreenButton() {
    if (fullscreen_button) {
        fullscreen_button->setText(isFullScreen() ||
                                           UISettings::values.settings_fullscreen.GetValue()
                                       ? tr("Exit full screen (F11)")
                                       : tr("Full screen (F11)"));
    }
}

namespace {
// 3.0.1: a controller's Right / A from the category list lands on the tab's first option, not
// on the page's scroll area (which takes no input).
void FocusFirstOption(QWidget* page) {
    for (QWidget* const widget : page->findChildren<QWidget*>()) {
        if (widget->isVisibleTo(page) && widget->isEnabled() &&
            (widget->focusPolicy() & Qt::TabFocus) && !qobject_cast<QScrollBar*>(widget) &&
            !qobject_cast<QScrollArea*>(widget) && !qobject_cast<QTabBar*>(widget) &&
            !qobject_cast<QTabWidget*>(widget)) {
            widget->setFocus(Qt::TabFocusReason);
            return;
        }
    }
    page->setFocus(Qt::TabFocusReason);
}
} // namespace

void ConfigureDialog::keyPressEvent(QKeyEvent* event) {
    const int key = event->key();

    if (key == Qt::Key_F11 && fullscreen_button) {
        ToggleFullScreen();
        return;
    }

    // Bumpers (LB / RB) switch sub-tabs or categories
    if (key == Qt::Key_PageUp || key == Qt::Key_PageDown) {
        if (ui->tabWidget->count() > 1) {
            int idx = ui->tabWidget->currentIndex();
            const int count = ui->tabWidget->count();
            idx = (key == Qt::Key_PageDown) ? (idx + 1) % count : (idx - 1 + count) % count;
            ui->tabWidget->setCurrentIndex(idx);
            event->accept();
            return;
        } else if (ui->selectorList->count() > 1) {
            int row = ui->selectorList->currentRow();
            const int count = ui->selectorList->count();
            row = (key == Qt::Key_PageDown) ? (row + 1) % count : (row - 1 + count) % count;
            ui->selectorList->setCurrentRow(row);
            event->accept();
            return;
        }
    }

    // Escape (Gamepad [B]): if inside subtab, return focus to selectorList; if already on selectorList, reject/close
    if (key == Qt::Key_Escape) {
        if (ui->selectorList->hasFocus()) {
            reject();
            event->accept();
            return;
        } else {
            ui->selectorList->setFocus(Qt::TabFocusReason);
            event->accept();
            return;
        }
    }

    // Left arrow: if inside tabWidget or sub-widgets (and not a slider), hand focus back to selectorList
    if (key == Qt::Key_Left) {
        QWidget* focused = QApplication::focusWidget();
        if (focused && focused != ui->selectorList && !qobject_cast<QSlider*>(focused)) {
            ui->selectorList->setFocus(Qt::TabFocusReason);
            event->accept();
            return;
        }
    }

    // Right arrow: if on selectorList, move focus into active subtab
    if (key == Qt::Key_Right) {
        if (ui->selectorList->hasFocus()) {
            if (auto* curr = ui->tabWidget->currentWidget()) {
                FocusFirstOption(curr);
                event->accept();
                return;
            }
        }
    }

    // Enter / Return (Gamepad [A]): if focused on selectorList, advance into subtab; if button/checkbox, click it
    if (key == Qt::Key_Return || key == Qt::Key_Enter || key == Qt::Key_Space) {
        QWidget* focused = QApplication::focusWidget();
        if (focused == ui->selectorList) {
            if (auto* curr = ui->tabWidget->currentWidget()) {
                FocusFirstOption(curr);
                event->accept();
                return;
            }
        } else if (auto* btn = qobject_cast<QAbstractButton*>(focused)) {
            btn->click();
            event->accept();
            return;
        }
    }

    QDialog::keyPressEvent(event);
}

ConfigureDialog::~ConfigureDialog() = default;

void ConfigureDialog::SetConfiguration() {}

void ConfigureDialog::ApplyConfiguration() {
    general_tab->ApplyConfiguration();
    ui_tab->ApplyConfiguration();
    system_tab->ApplyConfiguration();
    profile_tab->ApplyConfiguration();
    filesystem_tab->ApplyConfiguration();
    input_tab->ApplyConfiguration();
    hotkeys_tab->ApplyConfiguration(registry);
    cpu_tab->ApplyConfiguration();
    graphics_tab->ApplyConfiguration();
    graphics_advanced_tab->ApplyConfiguration();
    graphics_extensions_tab->ApplyConfiguration();
    audio_tab->ApplyConfiguration();
    debug_tab_tab->ApplyConfiguration();
    web_tab->ApplyConfiguration();
    network_tab->ApplyConfiguration();
    applets_tab->ApplyConfiguration();
    system.ApplySettings();
    Settings::LogSettings();
}

void ConfigureDialog::changeEvent(QEvent* event) {
    if (event->type() == QEvent::LanguageChange) {
        RetranslateUI();
    }

    QDialog::changeEvent(event);
}

void ConfigureDialog::RetranslateUI() {
    const int old_row = ui->selectorList->currentRow();
    const int old_index = ui->tabWidget->currentIndex();

    ui->retranslateUi(this);

    PopulateSelectionList();
    ui->selectorList->setCurrentRow(old_row);

    UpdateVisibleTabs();
    ui->tabWidget->setCurrentIndex(old_index);
}

void ConfigureDialog::HandleApplyButtonClicked() {
    UISettings::values.configuration_applied = true;
    ApplyConfiguration();
}

Q_DECLARE_METATYPE(QList<QWidget*>);

void ConfigureDialog::PopulateSelectionList() {
    const std::array<std::pair<QString, QList<QWidget*>>, 6> items{
        {{tr("General"),
          {general_tab.get(), hotkeys_tab.get(), ui_tab.get(), web_tab.get(), debug_tab_tab.get()}},
         {tr("System"),
          {system_tab.get(), profile_tab.get(), network_tab.get(), filesystem_tab.get(),
           applets_tab.get()}},
         {tr("CPU"), {cpu_tab.get()}},
         {tr("Graphics"),
          {graphics_tab.get(), graphics_advanced_tab.get(), graphics_extensions_tab.get()}},
         {tr("Audio"), {audio_tab.get()}},
         {tr("Controls"), input_tab->GetSubTabs()}},
    };

    // Dekubi: everyday settings first, everything a player rarely needs under Advanced.
    const std::array<std::pair<QString, QList<QWidget*>>, 6> dekubi_items{
        {{tr("General"), {general_tab.get(), ui_tab.get(), hotkeys_tab.get()}},
         {tr("Graphics"),
          {graphics_tab.get(), graphics_advanced_tab.get(), graphics_extensions_tab.get()}},
         {tr("Controls"), input_tab->GetSubTabs()},
         {tr("Audio"), {audio_tab.get()}},
         {tr("System"), {system_tab.get(), profile_tab.get()}},
         {tr("Advanced"),
          {cpu_tab.get(), network_tab.get(), filesystem_tab.get(), applets_tab.get(),
           web_tab.get(), debug_tab_tab.get()}}},
    };
    if (LichiiUi::Enabled()) {
        ui_tab->setAccessibleName(tr("Interface"));
        hotkeys_tab->setAccessibleName(tr("Shortcuts"));
        profile_tab->setAccessibleName(tr("Users"));
    }

    [[maybe_unused]] const QSignalBlocker blocker(ui->selectorList);

    ui->selectorList->clear();
    for (const auto& entry : LichiiUi::Enabled() ? dekubi_items : items) {
        auto* const item = new QListWidgetItem(entry.first);
        item->setData(Qt::UserRole, QVariant::fromValue(entry.second));

        ui->selectorList->addItem(item);
    }
}

void ConfigureDialog::OnLanguageChanged(const QString& locale) {
    emit LanguageChanged(locale);
    //  Reloading the game list is needed to force retranslation.
    UISettings::values.is_game_list_reload_pending = true;
    // first apply the configuration, and then restore the display
    ApplyConfiguration();
    RetranslateUI();
    SetConfiguration();
}

void ConfigureDialog::UpdateVisibleTabs() {
    const auto items = ui->selectorList->selectedItems();
    if (items.isEmpty()) {
        return;
    }

    [[maybe_unused]] const QSignalBlocker blocker(ui->tabWidget);

    ui->tabWidget->clear();

    const auto tabs = qvariant_cast<QList<QWidget*>>(items[0]->data(Qt::UserRole));

    // 3.0.0: every category shows its tabs again, as in 2.0.6 (owner).
    ui->tabWidget->tabBar()->setVisible(true);

    for (auto* const tab : tabs) {
        LOG_DEBUG(Frontend, "{}", tab->accessibleName().toStdString());
        ui->tabWidget->addTab(LichiiUi::SettingsPage(tab), tab->accessibleName());
    }
}



