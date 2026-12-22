// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: 2016 Citra Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <array>
#include <functional>
#include <set>
#include <vector>
#include <QBoxLayout>
#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QGroupBox>
#include <QIcon>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QPixmap>
#include <QPushButton>
#include <QSlider>
#include <QScreen>
#include <QStringLiteral>
#include <QtCore/qobjectdefs.h>
#include <qabstractbutton.h>
#include <qboxlayout.h>
#include <qcombobox.h>
#include <qcoreevent.h>
#include <qglobal.h>
#include <qgridlayout.h>
#include <vulkan/vulkan_core.h>

#include "common/common_types.h"
#include "common/settings.h"
#include "common/settings_enums.h"
#include "core/core.h"
#include "qt_common/config/uisettings.h"
#include "qt_common/util/vk.h"
#include "ui_configure_graphics.h"
#include "yuzu/configuration/configuration_shared.h"
#include "yuzu/configuration/configure_graphics.h"
#include "yuzu/configuration/amd_fsr4_panel.h"
#include "yuzu/configuration/intel_xess_panel.h"
#include "yuzu/configuration/nvidia_dlss_panel.h"
#include "yuzu/configuration/shared_widget.h"
#include "yuzu/fritchii/max_resolution.h"

#ifdef HAS_RESHADE
#include "yuzu/configuration/configure_post_processing.h"
#endif

namespace {
QString HeightName(u32 height) {
    if (height == 2160) {
        return QStringLiteral("4K");
    }
    if (height == 4320) {
        return QStringLiteral("8K");
    }
    return QStringLiteral("%1p").arg(height);
}
} // namespace

ConfigureGraphics::ConfigureGraphics(
    const Core::System& system_, std::vector<VkDeviceInfo::Record>& records_,
    const std::function<void()>& expose_compute_option_,
    const std::function<void(Settings::AspectRatio, Settings::ResolutionSetup)>&
        update_aspect_ratio_,
    std::shared_ptr<std::vector<ConfigurationShared::Tab*>> group_,
    const ConfigurationShared::Builder& builder, QWidget* parent)
    : ConfigurationShared::Tab(group_, parent), ui{std::make_unique<Ui::ConfigureGraphics>()},
      records{records_}, expose_compute_option{expose_compute_option_},
      update_aspect_ratio{update_aspect_ratio_}, system{system_},
      combobox_translations{builder.ComboboxTranslations()} {
    vulkan_device = Settings::values.vulkan_device.GetValue();
    RetrieveVulkanDevices();

    ui->setupUi(this);

    Setup(builder);

    for (const auto& device : vulkan_devices) {
        vulkan_device_combobox->addItem(device);
    }

    UpdateBackgroundColorButton(QColor::fromRgb(Settings::values.bg_red.GetValue(),
                                                Settings::values.bg_green.GetValue(),
                                                Settings::values.bg_blue.GetValue()));
    UpdateAPILayout();
    PopulateVSyncModeSelection(false); //< must happen after UpdateAPILayout

    // VSync setting needs to be determined after populating the VSync combobox
    const auto vsync_mode_setting = Settings::values.vsync_mode.GetValue();
    const auto vsync_mode = VSyncSettingToMode(vsync_mode_setting);
    int index{};
    for (const auto mode : vsync_mode_combobox_enum_map) {
        if (mode == vsync_mode) {
            break;
        }
        index++;
    }
    if (static_cast<unsigned long>(index) < vsync_mode_combobox_enum_map.size()) {
        vsync_mode_combobox->setCurrentIndex(index);
    }

    connect(api_combobox, qOverload<int>(&QComboBox::activated), this, [this] {
        UpdateAPILayout();
        PopulateVSyncModeSelection(false);
    });
    connect(vulkan_device_combobox, qOverload<int>(&QComboBox::activated), this,
            [this](int device) {
                UpdateDeviceSelection(device);
                PopulateVSyncModeSelection(false);
            });
    connect(ui->bg_button, &QPushButton::clicked, this, [this] {
        const QColor new_bg_color = QColorDialog::getColor(bg_color);
        if (!new_bg_color.isValid()) {
            return;
        }
        UpdateBackgroundColorButton(new_bg_color);
    });

    const auto& update_screenshot_info = [this, &builder]() {
        const auto& combobox_enumerations = builder.ComboboxTranslations().at(
            Settings::EnumMetadata<Settings::AspectRatio>::Index());
        const auto ratio_index = aspect_ratio_combobox->currentIndex();
        const auto ratio =
            static_cast<Settings::AspectRatio>(combobox_enumerations[ratio_index].first);

        const auto& combobox_enumerations_resolution = builder.ComboboxTranslations().at(
            Settings::EnumMetadata<Settings::ResolutionSetup>::Index());
        const auto res_index = resolution_combobox->currentIndex();
        const auto setup = static_cast<Settings::ResolutionSetup>(
            combobox_enumerations_resolution[res_index].first);

        update_aspect_ratio(ratio, setup);
    };

    connect(aspect_ratio_combobox, QOverload<int>::of(&QComboBox::currentIndexChanged),
            update_screenshot_info);
    connect(resolution_combobox, QOverload<int>::of(&QComboBox::currentIndexChanged),
            update_screenshot_info);

    api_combobox->setEnabled(!UISettings::values.has_broken_vulkan && api_combobox->isEnabled());
    ui->api_widget->setEnabled(
        (!UISettings::values.has_broken_vulkan || Settings::IsConfiguringGlobal()) &&
        ui->api_widget->isEnabled());

    if (Settings::IsConfiguringGlobal()) {
        ui->bg_widget->setEnabled(Settings::values.bg_red.UsingGlobal());
    }
}

void ConfigureGraphics::PopulateVSyncModeSelection(bool use_setting) {
    const Settings::RendererBackend backend{GetCurrentGraphicsBackend()};
    if (backend == Settings::RendererBackend::Null) {
        vsync_mode_combobox->setEnabled(false);
        return;
    }
    vsync_mode_combobox->setEnabled(true);

    const int current_index = //< current selected vsync mode from combobox
        vsync_mode_combobox->currentIndex();
    const auto current_mode = //< current selected vsync mode as a VkPresentModeKHR
        current_index == -1 || use_setting
            ? VSyncSettingToMode(Settings::values.vsync_mode.GetValue())
            : vsync_mode_combobox_enum_map[current_index];
    int index{};
    const int device{vulkan_device_combobox->currentIndex()}; //< current selected Vulkan device

    const auto& present_modes = //< relevant vector of present modes for the selected device or API
        backend == Settings::RendererBackend::Vulkan && device > -1 ? device_present_modes[device]
                                                                    : default_present_modes;

    vsync_mode_combobox->clear();
    vsync_mode_combobox_enum_map.clear();
    vsync_mode_combobox_enum_map.reserve(present_modes.size());
    for (const auto present_mode : present_modes) {
        const auto mode_name = TranslateVSyncMode(present_mode, backend);
        if (mode_name.isEmpty()) {
            continue;
        }

        vsync_mode_combobox->insertItem(index, mode_name);
        vsync_mode_combobox_enum_map.push_back(present_mode);
        if (present_mode == current_mode) {
            vsync_mode_combobox->setCurrentIndex(index);
        }
        index++;
    }

    if (!Settings::IsConfiguringGlobal()) {
        vsync_restore_global_button->setVisible(!Settings::values.vsync_mode.UsingGlobal());

        const Settings::VSyncMode global_vsync_mode = Settings::values.vsync_mode.GetValue(true);
        vsync_restore_global_button->setEnabled(
            ((backend == Settings::RendererBackend::OpenGL_GLSL ||
              backend == Settings::RendererBackend::OpenGL_GLASM ||
              backend == Settings::RendererBackend::OpenGL_SPIRV) &&
             (global_vsync_mode == Settings::VSyncMode::Immediate ||
              global_vsync_mode == Settings::VSyncMode::Fifo)) ||
            backend == Settings::RendererBackend::Vulkan);
    }
}

void ConfigureGraphics::UpdateVsyncSetting() const {
    const Settings::RendererBackend backend{GetCurrentGraphicsBackend()};
    if (backend == Settings::RendererBackend::Null) {
        return;
    }

    const auto mode = vsync_mode_combobox_enum_map[vsync_mode_combobox->currentIndex()];
    const auto vsync_mode = PresentModeToSetting(mode);
    Settings::values.vsync_mode.SetValue(vsync_mode);
}

void ConfigureGraphics::UpdateDeviceSelection(int device) {
    if (device == -1) {
        return;
    }
    if (GetCurrentGraphicsBackend() == Settings::RendererBackend::Vulkan) {
        vulkan_device = device;
    }
    UpdateAmdFsr4Visibility();
    UpdateIntelXessVisibility();
}

ConfigureGraphics::~ConfigureGraphics() = default;

void ConfigureGraphics::SetConfiguration() {}

void ConfigureGraphics::Setup(const ConfigurationShared::Builder& builder) {
    QLayout* api_layout = ui->api_widget->layout();
    QWidget* api_grid_widget = new QWidget(this);
    QVBoxLayout* api_grid_layout = new QVBoxLayout(api_grid_widget);
    api_grid_layout->setContentsMargins(0, 0, 0, 0);
    api_layout->addWidget(api_grid_widget);

    QLayout& graphics_layout = *ui->graphics_widget->layout();

    std::map<u32, QWidget*> hold_graphics;
    std::vector<QWidget*> hold_api;
    QCheckBox* frame_gen_checkbox = nullptr;

    for (const auto setting : Settings::values.linkage.by_category[Settings::Category::Renderer]) {
#ifndef HAS_RESHADE
        if (setting->Id() == Settings::values.post_shader_enabled.Id()) {
            continue;
        }
#endif
        if (setting->Id() == Settings::values.nvidia_dlss_version.Id() ||
            setting->Id() == Settings::values.nvidia_dlss.Id()) {
            continue;
        }
#ifndef EGLANTINE_STREAMLINE
        // Only builds with NVIDIA Streamline (Windows) can use it.
        if (setting->Id() == Settings::values.nvidia_dlss.Id() ||
            setting->Id() == Settings::values.nvidia_dlss_quality.Id() ||
            setting->Id() == Settings::values.nvidia_dlss_preset.Id()) {
            continue;
        }
#endif

        ConfigurationShared::Widget* widget = [&]() {
            if (setting->Id() == Settings::values.fsr_sharpening_slider.Id()) {
                // FSR needs a reversed slider and a 0.5 multiplier
                return builder.BuildWidget(
                    setting, apply_funcs, ConfigurationShared::RequestType::ReverseSlider, true,
                    0.5f, nullptr, tr("%", "FSR/SGSR sharpening percentage (e.g. 50%)"));
            } else if (setting->Id() == Settings::values.frame_gen_multiplier.Id()) {
                return builder.BuildWidget(
                    setting, apply_funcs, ConfigurationShared::RequestType::SpinBox, true,
                    1.0f, nullptr, tr("x", "Frame multiplier suffix (e.g. 2x, 3x, 4x)"));
            } else {
                return builder.BuildWidget(setting, apply_funcs);
            }
        }();

        if (widget == nullptr) {
            continue;
        }
        if (!widget->Valid()) {
            widget->deleteLater();
            continue;
        }

        if (setting->Id() == Settings::values.renderer_backend.Id()) {
            // Add the renderer combobox now so it's at the top
            api_grid_layout->addWidget(widget);
            api_combobox = widget->combobox;
            api_restore_global_button = widget->restore_button;
            if (!Settings::IsConfiguringGlobal()) {
                api_restore_global_button->connect(api_restore_global_button,
                                                   &QAbstractButton::clicked,
                                                   [this](bool) { UpdateAPILayout(); });
                // Detach API's restore button and place it where we want
                // Lets us put it on the side, and it will automatically scale if there's a
                // second combobox (vulkan_device)
                widget->layout()->removeWidget(api_restore_global_button);
                api_layout->addWidget(api_restore_global_button);
            }
        } else if (setting->Id() == Settings::values.vulkan_device.Id()) {
            // Keep track of vulkan_device's combobox so we can populate it
            hold_api.push_back(widget);
            vulkan_device_combobox = widget->combobox;
            vulkan_device_widget = widget;
        } else if (setting->Id() == Settings::values.vsync_mode.Id()) {
            // Keep track of vsync_mode's combobox so we can populate it
            vsync_mode_combobox = widget->combobox;

            // Since vsync is populated at runtime, we have to manually set up the button for
            // restoring the global setting.
            if (!Settings::IsConfiguringGlobal()) {
                QPushButton* restore_button =
                    ConfigurationShared::Widget::CreateRestoreGlobalButton(
                        Settings::values.vsync_mode.UsingGlobal(), widget);
                restore_button->setEnabled(true);
                widget->layout()->addWidget(restore_button);

                restore_button->connect(restore_button, &QAbstractButton::clicked,
                                        [restore_button, this](bool) {
                                            Settings::values.vsync_mode.SetGlobal(true);
                                            PopulateVSyncModeSelection(true);

                                            restore_button->setVisible(false);
                                        });

                std::function<void()> set_non_global = [restore_button, this]() {
                    Settings::values.vsync_mode.SetGlobal(false);
                    UpdateVsyncSetting();
                    restore_button->setVisible(true);
                };
                widget->combobox->connect(widget->combobox,
                                          QOverload<int>::of(&QComboBox::activated),
                                          [set_non_global]() { set_non_global(); });
                vsync_restore_global_button = restore_button;
            }
            hold_graphics.emplace(setting->Id(), widget);
        } else if (setting->Id() == Settings::values.scaling_filter.Id() &&
                   widget->combobox != nullptr) {
            QWidget* group = new QWidget(this);
            QVBoxLayout* group_layout = new QVBoxLayout(group);
            group_layout->setContentsMargins(0, 0, 0, 0);
            group_layout->setSpacing(2);
            group_layout->addWidget(widget);
            scaling_filter_combobox = widget->combobox;
            filter_note = new QLabel(group);
            filter_note->setWordWrap(true);
            group_layout->addWidget(filter_note);
            connect(scaling_filter_combobox, QOverload<int>::of(&QComboBox::currentIndexChanged),
                    this, [this](int) { UpdateWindowFilterNote(); });
            hold_graphics.emplace(setting->Id(), group);
        } else if (setting->Id() == Settings::values.aspect_ratio.Id()) {
            // Keep track of the aspect ratio combobox to update other UI tabs that need it
            aspect_ratio_combobox = widget->combobox;
            hold_graphics.emplace(setting->Id(), widget);
        } else if (setting->Id() == Settings::values.resolution_setup.Id()) {
            // Keep track of the resolution combobox to update other UI tabs that need it
            resolution_combobox = widget->combobox;
            if (resolution_combobox != nullptr) {
                connect(resolution_combobox, QOverload<int>::of(&QComboBox::currentIndexChanged),
                        this, [this](int) { UpdateWindowFilterNote(); });
                // Rows named by the handheld picture (a 720p screen): 0.5x 360p, 1x 720p,
                // 1.5x 1080p, 2x 1440p, 3x 2160p. The scaler multiplies by n / 2^k, so 240p and
                // 480p (1/3, 2/3) can't be offered. Other rows stay hidden unless selected.
                if (auto* view = qobject_cast<QListView*>(resolution_combobox->view())) {
                    static constexpr std::array<u32, 5> offered{360, 720, 1080, 1440, 2160};
                    for (int r = 0; r < resolution_combobox->count(); ++r) {
                        Settings::ResolutionScalingInfo info{};
                        Settings::TranslateResolutionInfo(
                            static_cast<Settings::ResolutionSetup>(
                                resolution_combobox->itemData(r).toUInt()),
                            info);
                        const u32 handheld = 720U * info.up_scale >> info.down_shift;
                        const u32 docked = 1080U * info.up_scale >> info.down_shift;
                        const bool shown = std::find(offered.begin(), offered.end(), handheld) !=
                                           offered.end();
                        view->setRowHidden(r, !shown && r != resolution_combobox->currentIndex());
                        // Docked the same scale is 1.5x taller: say so, so "1080p" on a docked
                        // PC isn't mistaken for 1080p (it is 1620p there).
                        resolution_combobox->setItemText(
                            r, tr("%1p (%2p docked)").arg(handheld).arg(docked));
                    }
                }
            }
            hold_graphics.emplace(setting->Id(), widget);
#ifdef HAS_RESHADE
        } else if (setting->Id() == Settings::values.post_shader_enabled.Id()) {
            QPushButton* post_shader_button = new QPushButton(tr("Configure Effects..."), widget);
            post_shader_button->setVisible(widget->checkbox->isChecked());

            connect(post_shader_button, &QAbstractButton::clicked, this, [this]() {
                ConfigurePostProcessing dialog(this);
                dialog.exec();
            });
            connect(widget->checkbox, &QCheckBox::toggled, post_shader_button,
                    &QWidget::setVisible);

            QBoxLayout* row = qobject_cast<QBoxLayout*>(widget->layout());
            row->insertWidget(1, post_shader_button);

            hold_graphics.emplace(setting->Id(), widget);
#endif
        } else if (setting->Id() == Settings::values.oot_anti_aliasing.Id() &&
                   widget->combobox != nullptr) {
            // Upscaler-specific panels sit directly underneath the Upscaler dropdown.
            QWidget* group = new QWidget(this);
            QVBoxLayout* group_layout = new QVBoxLayout(group);
            group_layout->setContentsMargins(0, 0, 0, 0);
            group_layout->setSpacing(4);
            group_layout->addWidget(widget);
            oot_aa_combobox = widget->combobox;
            upscaler_common_container = new QWidget(group);
            QVBoxLayout* upscaler_common_layout = new QVBoxLayout(upscaler_common_container);
            upscaler_common_layout->setContentsMargins(12, 4, 0, 4);
            upscaler_common_layout->setSpacing(6);
            group_layout->addWidget(upscaler_common_container);
#ifdef EGLANTINE_STREAMLINE
            dlss_settings_container = new QWidget(group);
            QVBoxLayout* dlss_layout = new QVBoxLayout(dlss_settings_container);
            dlss_layout->setContentsMargins(12, 4, 0, 4);
            dlss_layout->setSpacing(6);
            nvidia_dlss_panel = new NvidiaDlssPanel(dlss_settings_container);
            dlss_layout->addWidget(nvidia_dlss_panel);
            group_layout->addWidget(dlss_settings_container);
#endif
            amd_fsr4_panel = new AmdFsr4Panel(group);
            group_layout->addWidget(amd_fsr4_panel);
            intel_xess_panel = new IntelXessPanel(group);
            group_layout->addWidget(intel_xess_panel);
            connect(oot_aa_combobox, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
                    [this](int) {
                        UpdateDlssVisibility();
                        UpdateAmdFsr4Visibility();
                        UpdateIntelXessVisibility();
                    });
            UpdateDlssVisibility();
            hold_graphics.emplace(setting->Id(), group);
        } else if (setting->Id() == Settings::values.frame_gen.Id()) {
            frame_gen_checkbox = widget->checkbox;
            hold_graphics.emplace(setting->Id(), widget);
        } else {
            hold_graphics.emplace(setting->Id(), widget);
        }
    }

    // Max Resolution widget (1:1 with Fritchii)
    QWidget* max_res_widget = new QWidget(this);
    QHBoxLayout* max_res_layout = new QHBoxLayout(max_res_widget);
    max_res_layout->setContentsMargins(0, 0, 0, 0);
    QLabel* max_res_label = new QLabel(tr("Max Resolution:"), max_res_widget);
    max_res_label->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    max_res_combobox = new QComboBox(max_res_widget);
    max_res_combobox->addItem(tr("Off (up to 1080p)"), false);
    max_res_combobox->addItem(tr("On (1440p)"), true);
    max_res_combobox->setCurrentIndex(FritchiiMaxResolution::Saved() ? 1 : 0);
    max_res_combobox->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    max_res_combobox->setMinimumWidth(160);
    max_res_layout->addWidget(max_res_label);
    max_res_layout->addWidget(max_res_combobox);

    connect(max_res_combobox, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int) { UpdateWindowFilterNote(); });

    apply_funcs.push_back([this](bool) {
        if (max_res_combobox) {
            FritchiiMaxResolution::Save(max_res_combobox->currentIndex() == 1);
        }
    });

    // 1:1 Fritchii Graphics layout ordering
    const std::vector<u32> primary_order = {
        Settings::values.resolution_setup.Id(),
        // max_res_widget inserted here
        Settings::values.oot_anti_aliasing.Id(),
        Settings::values.vsync_mode.Id(),
        Settings::values.scaling_filter.Id(),
        Settings::values.game_dlss_network.Id(),
        Settings::values.fsr_sharpening_slider.Id(),
        Settings::values.aspect_ratio.Id(),
        Settings::values.anti_aliasing.Id(),
        Settings::values.oot_movie_upscale.Id(),
#ifdef HAS_RESHADE
        Settings::values.post_shader_enabled.Id(),
#endif
        Settings::values.use_asynchronous_gpu_emulation.Id(),
        Settings::values.fullscreen_mode.Id(),
    };

    std::set<u32> placed_ids;

    for (const u32 id : primary_order) {
        if (id == Settings::values.oot_anti_aliasing.Id()) {
            graphics_layout.addWidget(max_res_widget);
        }
        if (const auto it = hold_graphics.find(id); it != hold_graphics.end()) {
            graphics_layout.addWidget(it->second);
            placed_ids.insert(id);
        }
    }

    // Place shared upscaler quality/sharpness/resolution controls under Upscaler for all temporal
    // upscalers (DLSS, PSSR / FSR 4 INT8, Intel XeSS, AMD FSR 4, AMD FSR 3.1).
    if (upscaler_common_container != nullptr) {
        auto* common_layout = qobject_cast<QVBoxLayout*>(upscaler_common_container->layout());
        const std::vector<u32> common_sub_order = {
            Settings::values.nvidia_dlss_quality.Id(),
            Settings::values.oot_texture_sharpness.Id(),
            Settings::values.oot_lod_bias_custom.Id(),
            Settings::values.oot_upscale_output.Id(),
            Settings::values.oot_render_height.Id(),
        };
        for (const u32 id : common_sub_order) {
            if (const auto it = hold_graphics.find(id); it != hold_graphics.end()) {
                if (common_layout != nullptr) {
                    common_layout->addWidget(it->second);
                }
                placed_ids.insert(id);
            }
        }
    }

    // Place DLSS-specific tuning controls inside the DLSS container under Upscaler
#ifdef EGLANTINE_STREAMLINE
    if (dlss_settings_container != nullptr) {
        auto* dlss_layout = qobject_cast<QVBoxLayout*>(dlss_settings_container->layout());
        const std::vector<u32> dlss_sub_order = {
            Settings::values.nvidia_dlss_preset.Id(),
            Settings::values.oot_dlss_jitter.Id(),
        };
        for (const u32 id : dlss_sub_order) {
            if (const auto it = hold_graphics.find(id); it != hold_graphics.end()) {
                if (dlss_layout != nullptr) {
                    dlss_layout->addWidget(it->second);
                }
                placed_ids.insert(id);
            }
        }
    }
#endif

    // Dekubi Frame Generation Suite (DLSS-G, LSFG, XeSS-FG, FSR 3.1, ANR-FG)
    auto* fg_group = new QGroupBox(tr("Frame Generation (DLSS-G, LSFG, XeSS-FG, FSR 3.1, ANR-FG)"), this);
    auto* fg_layout = new QVBoxLayout(fg_group);
    fg_layout->setContentsMargins(14, 12, 14, 12);
    fg_layout->setSpacing(8);

    const std::vector<u32> frame_gen_order = {
        Settings::values.frame_gen.Id(),
        Settings::values.frame_gen_type.Id(),
        Settings::values.frame_gen_multiplier.Id(),
        Settings::values.frame_gen_target_rate.Id(),
        Settings::values.frame_gen_flow_scale_auto.Id(),
        Settings::values.frame_gen_flow_scale.Id(),
        Settings::values.frame_gen_queue_target.Id(),
    };

    std::vector<QWidget*> fg_setting_widgets;
    for (const u32 id : frame_gen_order) {
        if (const auto it = hold_graphics.find(id); it != hold_graphics.end()) {
            fg_layout->addWidget(it->second);
            placed_ids.insert(id);
            if (id != Settings::values.frame_gen.Id()) {
                fg_setting_widgets.push_back(it->second);
            }
        }
    }
    graphics_layout.addWidget(fg_group);

    // Keep Frame Gen options visible inside the group, enable/disable when toggled
    if (frame_gen_checkbox != nullptr) {
        const auto update_fg_enabled = [fg_setting_widgets](bool checked) {
            for (auto* widget : fg_setting_widgets) {
                if (widget != nullptr) {
                    widget->setEnabled(checked);
                }
            }
        };
        update_fg_enabled(frame_gen_checkbox->isChecked());
        connect(frame_gen_checkbox, &QCheckBox::toggled, this, update_fg_enabled);
    }

    if (ui->bg_widget) {
        graphics_layout.addWidget(ui->bg_widget);
    }

    for (const auto& [id, widget] : hold_graphics) {
        if (placed_ids.find(id) == placed_ids.end()) {
            graphics_layout.addWidget(widget);
        }
    }

    for (auto widget : hold_api) {
        api_grid_layout->addWidget(widget);
    }

    // Background color is too specific to build into the new system, so we manage it here
    // (3 settings, all collected into a single widget with a QColor to manage on top)
    if (Settings::IsConfiguringGlobal()) {
        apply_funcs.push_back([this](bool powered_on) {
            Settings::values.bg_red.SetValue(static_cast<u8>(bg_color.red()));
            Settings::values.bg_green.SetValue(static_cast<u8>(bg_color.green()));
            Settings::values.bg_blue.SetValue(static_cast<u8>(bg_color.blue()));
        });
    } else {
        QPushButton* bg_restore_button = ConfigurationShared::Widget::CreateRestoreGlobalButton(
            Settings::values.bg_red.UsingGlobal(), ui->bg_widget);
        ui->bg_widget->layout()->addWidget(bg_restore_button);

        bg_restore_button->connect(bg_restore_button, &QAbstractButton::clicked,
                                   [bg_restore_button, this](bool) {
                                       const int r = Settings::values.bg_red.GetValue(true);
                                       const int g = Settings::values.bg_green.GetValue(true);
                                       const int b = Settings::values.bg_blue.GetValue(true);
                                       UpdateBackgroundColorButton(QColor::fromRgb(r, g, b));

                                       bg_restore_button->setVisible(false);
                                       bg_restore_button->setEnabled(false);
                                   });

        ui->bg_button->connect(ui->bg_button, &QAbstractButton::clicked, [bg_restore_button](bool) {
            bg_restore_button->setVisible(true);
            bg_restore_button->setEnabled(true);
        });

        apply_funcs.push_back([bg_restore_button, this](bool powered_on) {
            const bool using_global = !bg_restore_button->isEnabled();
            Settings::values.bg_red.SetGlobal(using_global);
            Settings::values.bg_green.SetGlobal(using_global);
            Settings::values.bg_blue.SetGlobal(using_global);
            if (!using_global) {
                Settings::values.bg_red.SetValue(static_cast<u8>(bg_color.red()));
                Settings::values.bg_green.SetValue(static_cast<u8>(bg_color.green()));
                Settings::values.bg_blue.SetValue(static_cast<u8>(bg_color.blue()));
            }
        });
    }
    UpdateWindowFilterNote();
}

const QString ConfigureGraphics::TranslateVSyncMode(VkPresentModeKHR mode,
                                                    Settings::RendererBackend backend) const {
    switch (mode) {
    case VK_PRESENT_MODE_IMMEDIATE_KHR:
        return (backend == Settings::RendererBackend::OpenGL_GLSL ||
                backend == Settings::RendererBackend::OpenGL_GLASM ||
                backend == Settings::RendererBackend::OpenGL_SPIRV)
                   ? tr("Off")
                   : QStringLiteral("Immediate (%1)").arg(tr("VSync Off"));
    case VK_PRESENT_MODE_MAILBOX_KHR:
        return QStringLiteral("Mailbox (%1)").arg(tr("Recommended"));
    case VK_PRESENT_MODE_FIFO_KHR:
        return (backend == Settings::RendererBackend::OpenGL_GLSL ||
                backend == Settings::RendererBackend::OpenGL_GLASM ||
                backend == Settings::RendererBackend::OpenGL_SPIRV)
                   ? tr("On")
                   : QStringLiteral("FIFO (%1)").arg(tr("VSync On"));
    case VK_PRESENT_MODE_FIFO_RELAXED_KHR:
        return QStringLiteral("FIFO Relaxed");
    default:
        return {};
    }
}

int ConfigureGraphics::FindIndex(u32 enumeration, int value) const {
    for (u32 i = 0; enumeration < combobox_translations.size() &&
                    i < combobox_translations.at(enumeration).size();
         i++)
        if (combobox_translations.at(enumeration)[i].first == u32(value))
            return i;
    return -1;
}

void ConfigureGraphics::ApplyConfiguration() {
    const bool powered_on = system.IsPoweredOn();
    for (const auto& func : apply_funcs) {
        func(powered_on);
    }

    UpdateVsyncSetting();

    if (oot_aa_combobox) {
        const auto val = static_cast<Settings::OotAntiAliasing>(
            oot_aa_combobox->currentData().toUInt());
        if (val == Settings::OotAntiAliasing::Dlss) {
            Settings::values.nvidia_dlss.SetValue(true);
            Settings::values.game_dlss_network.SetValue(true);
        }
    }

    Settings::RefreshNvidiaDlssRuntimeSettings();

    Settings::values.vulkan_device.SetGlobal(true);
    auto const index = Settings::EnumMetadata<Settings::RendererBackend>::Index();
    if (Settings::IsConfiguringGlobal() ||
        (!Settings::IsConfiguringGlobal() && api_restore_global_button->isEnabled())) {
        auto backend =
            index >= combobox_translations.size() ||
                    size_t(api_combobox->currentIndex()) >= combobox_translations.at(index).size()
                ? Settings::values.renderer_backend.GetValue()
                : Settings::RendererBackend(
                      combobox_translations.at(index)[api_combobox->currentIndex()].first);
        switch (backend) {
        case Settings::RendererBackend::Vulkan:
            Settings::values.vulkan_device.SetGlobal(Settings::IsConfiguringGlobal());
            Settings::values.vulkan_device.SetValue(vulkan_device_combobox->currentIndex());
            break;
        case Settings::RendererBackend::OpenGL_GLSL:
        case Settings::RendererBackend::OpenGL_SPIRV:
        case Settings::RendererBackend::OpenGL_GLASM:
        case Settings::RendererBackend::Null:
            break;
        }
    }
}

void ConfigureGraphics::changeEvent(QEvent* event) {
    if (event->type() == QEvent::LanguageChange) {
        RetranslateUI();
    }

    QWidget::changeEvent(event);
}

void ConfigureGraphics::RetranslateUI() {
    ui->retranslateUi(this);
}

void ConfigureGraphics::UpdateBackgroundColorButton(QColor color) {
    bg_color = color;

    QPixmap pixmap(ui->bg_button->size());
    pixmap.fill(bg_color);

    const QIcon color_icon(pixmap);
    ui->bg_button->setIcon(color_icon);
}

void ConfigureGraphics::UpdateAPILayout() {
    bool runtime_lock = !system.IsPoweredOn();
    bool need_global = !(Settings::IsConfiguringGlobal() || api_restore_global_button->isEnabled());
    vulkan_device = Settings::values.vulkan_device.GetValue(need_global);
    vulkan_device_widget->setEnabled(!need_global && runtime_lock);

    const auto current_backend = GetCurrentGraphicsBackend();
    const bool is_vulkan = current_backend == Settings::RendererBackend::Vulkan;
    vulkan_device_widget->setVisible(is_vulkan);
    if (is_vulkan && int(vulkan_device) < vulkan_device_combobox->count()) {
        vulkan_device_combobox->setCurrentIndex(vulkan_device);
    }
    UpdateDlssVisibility();
    UpdateAmdFsr4Visibility();
    UpdateIntelXessVisibility();
}

void ConfigureGraphics::UpdateDlssVisibility() {
    if (oot_aa_combobox == nullptr) {
        return;
    }
    const auto picked = static_cast<Settings::OotAntiAliasing>(
        oot_aa_combobox->currentData().toUInt());
    const bool any_upscaler = picked == Settings::OotAntiAliasing::Dlss ||
                              picked == Settings::OotAntiAliasing::Pssr ||
                              picked == Settings::OotAntiAliasing::Xess ||
                              picked == Settings::OotAntiAliasing::Fsr4 ||
                              picked == Settings::OotAntiAliasing::Fsr3;
    if (upscaler_common_container != nullptr) {
        upscaler_common_container->setVisible(any_upscaler);
    }
#ifdef EGLANTINE_STREAMLINE
    if (dlss_settings_container == nullptr) {
        return;
    }
    const bool dlss_picked = picked == Settings::OotAntiAliasing::Dlss;
    dlss_settings_container->setVisible(dlss_picked);
    if (dlss_picked && nvidia_dlss_panel != nullptr) {
        nvidia_dlss_panel->Refresh();
    }
#endif
}

void ConfigureGraphics::UpdateAmdFsr4Visibility() {
    if (oot_aa_combobox == nullptr || amd_fsr4_panel == nullptr) {
        return;
    }
    // AMD's FSR 4 runtime is Windows-only and runs on the GPUs IsFsr4CapableGpu names.
#ifdef _WIN32
    const int device = vulkan_device_combobox ? vulkan_device_combobox->currentIndex() : -1;
    const bool capable = GetCurrentGraphicsBackend() == Settings::RendererBackend::Vulkan &&
                         device >= 0 && static_cast<size_t>(device) < records.size() &&
                         records[device].fsr4_capable;
#else
    constexpr bool capable = false;
#endif
    const int fsr4_row =
        oot_aa_combobox->findData(static_cast<u32>(Settings::OotAntiAliasing::Fsr4));
    const bool fsr4_picked = fsr4_row >= 0 && oot_aa_combobox->currentIndex() == fsr4_row;
    // Keep AMD FSR 4 / Redstone always selectable on all hardware
    if (auto* view = qobject_cast<QListView*>(oot_aa_combobox->view()); view && fsr4_row >= 0) {
        view->setRowHidden(fsr4_row, false);
    }
    amd_fsr4_panel->setVisible(fsr4_picked);
    if (fsr4_picked) {
        amd_fsr4_panel->Refresh();
    }
}

void ConfigureGraphics::UpdateIntelXessVisibility() {
    if (oot_aa_combobox == nullptr || intel_xess_panel == nullptr) {
        return;
    }
    const int xess_row =
        oot_aa_combobox->findData(static_cast<u32>(Settings::OotAntiAliasing::Xess));
    const bool xess_picked = xess_row >= 0 && oot_aa_combobox->currentIndex() == xess_row;
    intel_xess_panel->setVisible(xess_picked);
    if (xess_picked) {
        intel_xess_panel->Refresh();
    }
}

void ConfigureGraphics::RetrieveVulkanDevices() {
    vulkan_devices.clear();
    vulkan_devices.reserve(records.size());
    device_present_modes.clear();
    device_present_modes.reserve(records.size());
    for (const auto& record : records) {
        vulkan_devices.push_back(QString::fromStdString(record.name));
        device_present_modes.push_back(record.vsync_support);

        if (record.has_broken_compute) {
            expose_compute_option();
        }
    }
}


namespace {
QString FilterProsCons(Settings::ScalingFilter filter) {
    using F = Settings::ScalingFilter;
    switch (filter) {
    case F::Area:
        return ConfigureGraphics::tr("Cleanest when the picture is bigger than your screen. A bit "
                                     "soft when stretching a smaller one.");
    case F::ScaleForce:
        return ConfigureGraphics::tr("Clean, sharp edges when stretching a smaller picture. "
                                     "Shimmers when shrinking a bigger one.");
    case F::Fsr:
        return ConfigureGraphics::tr("Sharpest when stretching a smaller picture, can look "
                                     "over-sharpened. Shimmers when shrinking.");
    case F::Fsr3:
        return ConfigureGraphics::tr("Like FSR 1 with softer sharpening. Shimmers when "
                                     "shrinking.");
    case F::Bicubic:
    case F::ZeroTangent:
        return ConfigureGraphics::tr("Balanced and sharp when stretching. Shimmers when "
                                     "shrinking.");
    case F::Mitchell:
        return ConfigureGraphics::tr("Smooth with few halos. A little soft.");
    case F::BSpline:
        return ConfigureGraphics::tr("Very smooth. Blurry.");
    case F::Lanczos:
        return ConfigureGraphics::tr("Very sharp. Halos around bright edges, shimmers when "
                                     "shrinking.");
    case F::Spline1:
        return ConfigureGraphics::tr("Sharp and light. Shimmers when shrinking.");
    case F::Gaussian:
        return ConfigureGraphics::tr("Very soft and never shimmers. Blurry.");
    case F::Bilinear:
        return ConfigureGraphics::tr("The cheapest. Soft, and shimmers when shrinking.");
    case F::NearestNeighbor:
        return ConfigureGraphics::tr("Crisp pixels at exactly 2x or 3x. Blocky otherwise.");
    case F::Mmpx:
        return ConfigureGraphics::tr("Made for pixel-art games, not OoT.");
    case F::Sgsr:
    case F::SgsrEdge:
        return ConfigureGraphics::tr("A phone upscaler for Snapdragon chips, not tuned for PCs.");
    case F::Xess:
        return ConfigureGraphics::tr("Intel XeSS neural upscaling.");
    case F::Pssr:
        return ConfigureGraphics::tr("PSSR: perceptual spatial super-resolution with edge reconstruction.");
    case F::Dlss:
        return ConfigureGraphics::tr("NVIDIA DLSS (Deep Learning Super Sampling): Hardware AI tensor accelerated neural upscaling.");
    case F::Auto:
        break;
    }
    return {};
}
} // Anonymous namespace

void ConfigureGraphics::UpdateWindowFilterNote() {
    if (filter_note == nullptr || scaling_filter_combobox == nullptr ||
        scaling_filter_combobox->currentIndex() < 0) {
        return;
    }
    using F = Settings::ScalingFilter;
    const auto& filters =
        combobox_translations.at(Settings::EnumMetadata<F>::Index());
    const auto row = static_cast<size_t>(scaling_filter_combobox->currentIndex());
    if (row >= filters.size()) {
        filter_note->clear();
        return;
    }
    const auto filter = static_cast<F>(filters[row].first);

    u32 picture = 0;
    if (resolution_combobox != nullptr && resolution_combobox->currentIndex() >= 0) {
        Settings::ResolutionScalingInfo info{};
        Settings::TranslateResolutionInfo(
            static_cast<Settings::ResolutionSetup>(
                resolution_combobox->currentData().toUInt()),
            info);
        const bool max_res_on = max_res_combobox ? (max_res_combobox->currentIndex() == 1)
                                                 : FritchiiMaxResolution::Saved();
        const u32 base = (Settings::IsDockedMode() && max_res_on) ? 1440U
                       : Settings::IsDockedMode() ? 1080U : 720U;
        picture = base * info.up_scale >> info.down_shift;
    }
    const QScreen* const screen = window() != nullptr ? window()->screen() : nullptr;
    const u32 screen_height =
        screen != nullptr ? static_cast<u32>(qRound(screen->size().height() *
                                                    screen->devicePixelRatio()))
                          : 0;

    const bool known = picture != 0 && screen_height != 0;
    const bool bigger = known && picture * 20 > screen_height * 21;
    const bool smaller = known && picture * 21 < screen_height * 20;
    const F best = bigger ? F::Area : F::ScaleForce;
    QString advice;
    if (bigger) {
        advice = tr("Your picture (%1) is bigger than your screen (%2): Area looks best.")
                     .arg(HeightName(picture), HeightName(screen_height));
    } else if (smaller) {
        advice = tr("Your picture (%1) is smaller than your screen (%2): ScaleForce looks best, "
                    "FSR 1 is sharper.")
                     .arg(HeightName(picture), HeightName(screen_height));
    } else if (known) {
        advice = tr("Your picture matches your screen (%1): every filter looks the same.")
                     .arg(HeightName(screen_height));
    }

    QString text;
    if (filter == F::Auto) {
        text = known ? tr("Auto uses %1 for you now, and switches by itself.")
                           .arg(bigger ? tr("Area") : tr("ScaleForce"))
                     : tr("Area when the picture is bigger than your screen, ScaleForce when it "
                          "is smaller.");
    } else {
        text = FilterProsCons(filter);
    }
    if (!advice.isEmpty() && (filter == F::Auto || filter == best || !(bigger || smaller))) {
        text += QStringLiteral("\n") + advice;
    } else if (!advice.isEmpty()) {
        text += QStringLiteral("\n") + advice + QStringLiteral(" ") + tr("Or pick Auto.");
    }
    filter_note->setText(text);
}
Settings::RendererBackend ConfigureGraphics::GetCurrentGraphicsBackend() const {
    const auto selected_backend = [&]() {
        auto const index = Settings::EnumMetadata<Settings::RendererBackend>::Index();
        if (!Settings::IsConfiguringGlobal() && !api_restore_global_button->isEnabled())
            return Settings::values.renderer_backend.GetValue(true);
        return index >= combobox_translations.size() || size_t(api_combobox->currentIndex()) >=
                                                            combobox_translations.at(index).size()
                   ? Settings::values.renderer_backend.GetValue()
                   : Settings::RendererBackend(
                         combobox_translations.at(index).at(api_combobox->currentIndex()).first);
    }();

    if (selected_backend == Settings::RendererBackend::Vulkan &&
        UISettings::values.has_broken_vulkan)
        return Settings::RendererBackend::OpenGL_GLSL;
    return selected_backend;
}

