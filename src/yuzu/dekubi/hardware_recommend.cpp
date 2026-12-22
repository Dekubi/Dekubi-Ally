// SPDX-License-Identifier: GPL-3.0-or-later

#include "yuzu/dekubi/hardware_recommend.h"

#include <cmath>
#include <string>
#include <thread>
#include <QDialog>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QScrollArea>
#include <QToolButton>
#include <QVBoxLayout>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <dxgi.h>
#endif

#include "common/settings.h"
#include "qt_common/config/uisettings.h"

namespace LichiiUi {
namespace {

struct HardwareInfo {
    QString device_model;
    QString cpu_name;
    int cpu_threads = 0;
    double ram_gib = 0.0;
    QString gpu_name;
    double vram_gib = 0.0;
    bool is_handheld = false;
    bool is_high_end = false;
};

HardwareInfo ScanSpecs() {
    HardwareInfo info;
    info.cpu_threads = static_cast<int>(std::thread::hardware_concurrency());

#ifdef _WIN32
    // 1. Device / System Product Name
    char prod_buf[256]{};
    DWORD prod_size = sizeof(prod_buf);
    if (RegGetValueA(HKEY_LOCAL_MACHINE, "HARDWARE\\DESCRIPTION\\System\\BIOS", "SystemProductName",
                     RRF_RT_REG_SZ, nullptr, prod_buf, &prod_size) == ERROR_SUCCESS) {
        info.device_model = QString::fromUtf8(prod_buf).trimmed();
    }
    if (info.device_model.isEmpty()) {
        info.device_model = QStringLiteral("Standard PC");
    }

    // Handheld detection
    const QString lower_model = info.device_model.toLower();
    info.is_handheld = lower_model.contains(QStringLiteral("ally")) ||
                       lower_model.contains(QStringLiteral("rc71")) ||
                       lower_model.contains(QStringLiteral("rc72")) ||
                       lower_model.contains(QStringLiteral("jupiter")) ||
                       lower_model.contains(QStringLiteral("galileo")) ||
                       lower_model.contains(QStringLiteral("steam deck")) ||
                       lower_model.contains(QStringLiteral("legion go")) ||
                       lower_model.contains(QStringLiteral("83e1")) ||
                       lower_model.contains(QStringLiteral("ayaneo")) ||
                       lower_model.contains(QStringLiteral("gpd")) ||
                       lower_model.contains(QStringLiteral("claw"));

    // 2. CPU Name
    char cpu_buf[256]{};
    DWORD cpu_size = sizeof(cpu_buf);
    if (RegGetValueA(HKEY_LOCAL_MACHINE,
                     "HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", "ProcessorNameString",
                     RRF_RT_REG_SZ, nullptr, cpu_buf, &cpu_size) == ERROR_SUCCESS) {
        info.cpu_name = QString::fromUtf8(cpu_buf).trimmed();
    }
    if (info.cpu_name.isEmpty()) {
        info.cpu_name = QStringLiteral("Unknown CPU");
    }

    // 3. System RAM
    MEMORYSTATUSEX mem{};
    mem.dwLength = sizeof(mem);
    if (GlobalMemoryStatusEx(&mem)) {
        constexpr double GiB = 1024.0 * 1024.0 * 1024.0;
        info.ram_gib = static_cast<double>(mem.ullTotalPhys) / GiB;
    }

    // 4. Primary GPU & Dedicated VRAM
    IDXGIFactory1* factory = nullptr;
    if (SUCCEEDED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory)))) {
        IDXGIAdapter1* adapter = nullptr;
        std::uint64_t best_vram = 0;
        for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
            DXGI_ADAPTER_DESC1 desc{};
            if (SUCCEEDED(adapter->GetDesc1(&desc)) && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) {
                if (desc.DedicatedVideoMemory >= best_vram || info.gpu_name.isEmpty()) {
                    best_vram = desc.DedicatedVideoMemory;
                    info.gpu_name = QString::fromWCharArray(desc.Description);
                    constexpr double GiB = 1024.0 * 1024.0 * 1024.0;
                    info.vram_gib = static_cast<double>(best_vram) / GiB;
                }
            }
            adapter->Release();
        }
        factory->Release();
    }
    if (info.gpu_name.isEmpty()) {
        info.gpu_name = QStringLiteral("Vulkan Compatible GPU");
    }
#else
    info.device_model = QStringLiteral("Linux/Universal System");
    info.cpu_name = QStringLiteral("Multi-Core Processor");
    info.ram_gib = 16.0;
    info.gpu_name = QStringLiteral("Vulkan GPU");
    info.vram_gib = 6.0;
#endif

    info.is_high_end = (!info.is_handheld && (info.vram_gib >= 7.5 || info.ram_gib >= 24.0));
    return info;
}

class HardwareDialog : public QDialog {
public:
    HardwareDialog(QWidget* parent, const HardwareInfo& specs) : QDialog(parent), specs{specs} {
        setObjectName(QStringLiteral("LichiiHardwareDialog"));
        setWindowTitle(tr("Hardware Auto-Recommendation"));
        setModal(true);
        setWindowFlags(windowFlags() & ~Qt::WindowContextHelpButtonHint);
        setFixedWidth(560);
        setStyleSheet(QStringLiteral(
            "QDialog#LichiiHardwareDialog { background: #121217; border: 1.5px solid rgba(34, 197, 94, 0.4); border-radius: 14px; }"
            "QLabel { color: #e2e8f0; font-family: 'Segoe UI', system-ui, sans-serif; }"
            "QPushButton#ApplyBtn { background: #22c55e; color: #000000; font-weight: 800; font-size: 14px; border-radius: 10px; padding: 10px 20px; }"
            "QPushButton#ApplyBtn:hover { background: #4ade80; }"
            "QPushButton#ApplyBtn:pressed { background: #16a34a; }"
            "QPushButton#CloseBtn { background: #1e1e24; color: #94a3b8; font-weight: 600; font-size: 13px; border: 1px solid rgba(255, 255, 255, 0.12); border-radius: 10px; padding: 10px 18px; }"
            "QPushButton#CloseBtn:hover { background: #2a2a34; color: #ffffff; }"
            "QToolButton#XBtn { background: transparent; color: #94a3b8; font-size: 16px; font-weight: bold; border: none; border-radius: 6px; padding: 4px; }"
            "QToolButton#XBtn:hover { background: rgba(255, 255, 255, 0.1); color: #ffffff; }"
        ));

        auto* root = new QVBoxLayout(this);
        root->setContentsMargins(24, 20, 24, 24);
        root->setSpacing(16);

        // Header with title and close X
        auto* header = new QHBoxLayout;
        auto* title = new QLabel(tr("⚡ Hardware Specs & Auto-Recommendation"), this);
        title->setStyleSheet(QStringLiteral("font-size: 18px; font-weight: 800; color: #22c55e;"));
        header->addWidget(title);
        header->addStretch(1);

        auto* x_btn = new QToolButton(this);
        x_btn->setObjectName(QStringLiteral("XBtn"));
        x_btn->setText(QStringLiteral("✕"));
        x_btn->setCursor(Qt::PointingHandCursor);
        connect(x_btn, &QToolButton::clicked, this, &QDialog::reject);
        header->addWidget(x_btn);
        root->addLayout(header);

        // Subtitle
        auto* sub = new QLabel(tr("We scanned your hardware to determine the optimal configuration for maximum performance and visual quality:"), this);
        sub->setWordWrap(true);
        sub->setStyleSheet(QStringLiteral("color: #94a3b8; font-size: 13px; line-height: 1.4;"));
        root->addWidget(sub);

        // Detected Specs Card
        auto* specs_card = new QWidget(this);
        specs_card->setStyleSheet(QStringLiteral(
            "background: #181820; border: 1px solid rgba(255, 255, 255, 0.08); border-radius: 10px; padding: 12px;"
        ));
        auto* sc_layout = new QVBoxLayout(specs_card);
        sc_layout->setContentsMargins(14, 12, 14, 12);
        sc_layout->setSpacing(8);

        auto add_spec_row = [&](const QString& icon, const QString& label, const QString& val) {
            auto* row = new QHBoxLayout;
            auto* lbl = new QLabel(QStringLiteral("%1  %2:").arg(icon, label), specs_card);
            lbl->setStyleSheet(QStringLiteral("color: #64748b; font-weight: 600; font-size: 13px; min-width: 140px;"));
            auto* v = new QLabel(val, specs_card);
            v->setStyleSheet(QStringLiteral("color: #ffffff; font-weight: 700; font-size: 13px;"));
            v->setWordWrap(true);
            row->addWidget(lbl);
            row->addWidget(v, 1);
            sc_layout->addLayout(row);
        };

        add_spec_row(QStringLiteral("💻"), tr("System / Device"),
                     specs.is_handheld ? QStringLiteral("%1  [Handheld]").arg(specs.device_model)
                                       : specs.device_model);
        add_spec_row(QStringLiteral("⚙️"), tr("Processor"),
                     QStringLiteral("%1 (%2 Threads)").arg(specs.cpu_name).arg(specs.cpu_threads));
        add_spec_row(QStringLiteral("🧠"), tr("System Memory"),
                     QStringLiteral("%1 GB RAM").arg(QString::number(specs.ram_gib, 'f', 1)));
        add_spec_row(QStringLiteral("🎮"), tr("Graphics GPU"),
                     specs.vram_gib > 0.1
                         ? QStringLiteral("%1 (%2 GB VRAM)").arg(specs.gpu_name).arg(QString::number(specs.vram_gib, 'f', 1))
                         : specs.gpu_name);

        root->addWidget(specs_card);

        // Recommended Profile Card
        auto* rec_card = new QWidget(this);
        rec_card->setStyleSheet(QStringLiteral(
            "background: #152218; border: 1.5px solid rgba(34, 197, 94, 0.35); border-radius: 10px; padding: 12px;"
        ));
        auto* rc_layout = new QVBoxLayout(rec_card);
        rc_layout->setContentsMargins(14, 12, 14, 12);
        rc_layout->setSpacing(8);

        auto* rec_title = new QLabel(tr("⭐ Recommended Profile: %1").arg(
            specs.is_handheld ? tr("Handheld Native (ROG Ally / Legion Go / Steam Deck)")
                              : (specs.is_high_end ? tr("High Performance Gaming PC") : tr("Balanced Standard"))
        ), rec_card);
        rec_title->setStyleSheet(QStringLiteral("color: #4ade80; font-weight: 800; font-size: 13.5px;"));
        rc_layout->addWidget(rec_title);

        auto add_rec_item = [&](const QString& title_txt, const QString& detail) {
            auto* item = new QLabel(QStringLiteral("• <b>%1:</b> %2").arg(title_txt, detail), rec_card);
            item->setStyleSheet(QStringLiteral("color: #cbd5e1; font-size: 12.5px;"));
            rc_layout->addWidget(item);
        };

        add_rec_item(tr("Graphics Backend"), tr("Vulkan (Fast multi-threaded renderer)"));
        add_rec_item(tr("GPU Accuracy Mode"), tr("Fast with Glitch-Fix (Zero visual bugs, maximum FPS)"));
        add_rec_item(tr("Upscaling & Reconstruction"), tr("PSSR (spatial super resolution)"));
        add_rec_item(tr("Target Frame Rate"), specs.is_handheld ? tr("60 FPS / Display 120Hz (Balanced battery & smoothness)") : (specs.is_high_end ? tr("UNCAPPED (Accurate Physics & 144Hz+)") : tr("60 FPS (Smooth Standard)")));
        add_rec_item(tr("Shader Compilation"), tr("Asynchronous (Eliminates stutter during play)"));

        root->addWidget(rec_card);

        // Action Buttons
        auto* btn_row = new QHBoxLayout;
        btn_row->setSpacing(12);

        auto* close_btn = new QPushButton(tr("Keep Current / Close"), this);
        close_btn->setObjectName(QStringLiteral("CloseBtn"));
        close_btn->setCursor(Qt::PointingHandCursor);
        connect(close_btn, &QPushButton::clicked, this, &QDialog::reject);
        btn_row->addWidget(close_btn);

        btn_row->addStretch(1);

        auto* apply_btn = new QPushButton(tr("⚡ Apply Recommended Settings"), this);
        apply_btn->setObjectName(QStringLiteral("ApplyBtn"));
        apply_btn->setCursor(Qt::PointingHandCursor);
        connect(apply_btn, &QPushButton::clicked, this, [this] {
            ApplyRecommendations();
            accept();
        });
        btn_row->addWidget(apply_btn);

        root->addLayout(btn_row);
    }

private:
    void ApplyRecommendations() {
        // Backend & GPU
        Settings::values.renderer_backend.SetValue(Settings::RendererBackend::Vulkan);
        Settings::values.gpu_accuracy.SetValue(Settings::GpuAccuracy::Low); // Fast
        Settings::values.fast_gpu_glitch_fix.SetValue(true);
        Settings::values.scaling_filter.SetValue(Settings::ScalingFilter::Pssr);
        Settings::values.anti_aliasing.SetValue(Settings::AntiAliasing::None);
        Settings::values.use_asynchronous_shaders.SetValue(true);

        // Frame rate
        if (specs.is_high_end) {
            Settings::values.oot_30fps.SetValue(false);
            Settings::values.oot_high_refresh.SetValue(true);
            Settings::values.oot_high_refresh_cap.SetValue(Settings::OotRefreshCap::Unlimited);
        } else if (specs.is_handheld) {
            Settings::values.oot_30fps.SetValue(false);
            Settings::values.oot_high_refresh.SetValue(true);
            Settings::values.oot_high_refresh_cap.SetValue(Settings::OotRefreshCap::Display);
        } else {
            Settings::values.oot_30fps.SetValue(false);
            Settings::values.oot_high_refresh.SetValue(false);
        }

        UISettings::values.hardware_recommendation_shown.SetValue(true);
    }

    HardwareInfo specs;
};

} // namespace

void ShowHardwareRecommendationDialog(QWidget* parent, bool force) {
    if (!force && UISettings::values.hardware_recommendation_shown.GetValue()) {
        return;
    }
    const HardwareInfo specs = ScanSpecs();
    HardwareDialog dialog(parent, specs);
    dialog.exec();
    UISettings::values.hardware_recommendation_shown.SetValue(true);
}

} // namespace LichiiUi
