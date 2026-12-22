// SPDX-License-Identifier: GPL-3.0-or-later

#include "yuzu/dekubi/game_controls.h"

#include <QAction>
#include <QApplication>
#include <QCursor>
#include <QHBoxLayout>
#include <QMenu>
#include <QPainter>
#include <QStyle>
#include <QTimer>
#include <QToolButton>

#include "yuzu/dekubi/dekubi_ui.h"

namespace LichiiUi {
namespace {

constexpr Qt::WindowFlags StripFlags = Qt::Tool | Qt::FramelessWindowHint |
                                       Qt::WindowDoesNotAcceptFocus |
                                       Qt::NoDropShadowWindowHint;
// The strip shows while the mouse or touch is near the top of the game, and stays visible
// comfortably on handhelds so players can easily tap controls.
constexpr int HotZone = 160;
constexpr qint64 LingerMs = 3500;
constexpr unsigned IconColor = 0xececf1;

static QIcon MakeFpsBadgeIcon(const QString& fps_text) {
    constexpr int size = 56;
    const qreal ratio = qApp ? qApp->devicePixelRatio() : 1.0;
    QPixmap pixmap(QSize(size, size) * ratio);
    pixmap.setDevicePixelRatio(ratio);
    pixmap.fill(Qt::transparent);

    QPainter p(&pixmap);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::TextAntialiasing, true);

    const bool is_30 = fps_text.contains(QStringLiteral("30"));
    const bool is_uncapped = fps_text.contains(QStringLiteral("UNCAPPED"), Qt::CaseInsensitive);

    // Inner rounded container
    const QRectF badge_rect(6, 6, size - 12, size - 12);
    p.setBrush(QColor(18, 18, 24, 160));
    p.setPen(QPen(is_uncapped ? QColor(0x4a, 0xde, 0x80) : is_30 ? QColor(0x22, 0xc5, 0x5e, 180) : QColor(0x22, 0xc5, 0x5e), 1.5));
    p.drawRoundedRect(badge_rect, 10, 10);

    // Speedometer / Gauge arc on top
    p.setPen(QPen(is_uncapped ? QColor(0x4a, 0xde, 0x80) : QColor(0x22, 0xc5, 0x5e), 2.0, Qt::SolidLine, Qt::RoundCap));
    const int start_angle = 30 * 16;
    const int span_angle = is_uncapped ? 240 * 16 : is_30 ? 80 * 16 : 160 * 16;
    p.drawArc(QRectF(10, 10, size - 20, size - 20), start_angle, span_angle);

    // Primary Text (30, 60, or MAX)
    QFont val_font(QStringLiteral("Inter"), 12, QFont::Black);
    val_font.setStyleHint(QFont::SansSerif);
    p.setFont(val_font);
    p.setPen(is_uncapped ? QColor(0x4a, 0xde, 0x80) : QColor(0xff, 0xff, 0xff));

    const QString top_text = is_30 ? QStringLiteral("30") : (is_uncapped ? QStringLiteral("MAX") : QStringLiteral("60"));
    const QRectF top_rect(6, 11, size - 12, 20);
    p.drawText(top_rect, Qt::AlignCenter, top_text);

    // Secondary Text: "FPS"
    QFont sub_font(QStringLiteral("Inter"), 7, QFont::Bold);
    sub_font.setStyleHint(QFont::SansSerif);
    p.setFont(sub_font);
    p.setPen(QColor(0x22, 0xc5, 0x5e));
    const QRectF sub_rect(6, 28, size - 12, 14);
    p.drawText(sub_rect, Qt::AlignCenter, QStringLiteral("FPS"));

    return QIcon(pixmap);
}

} // namespace

GameControls::GameControls(QWidget* owner, GameControlHooks hooks_)
    : QWidget(owner, StripFlags), hooks{std::move(hooks_)} {
    setObjectName(QStringLiteral("LichiiStrip"));
    setAttribute(Qt::WA_TranslucentBackground);
    setAttribute(Qt::WA_ShowWithoutActivating);
    setAttribute(Qt::WA_AcceptTouchEvents, true);

    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(12, 10, 12, 10);
    layout->setSpacing(8);

    pause_button = Button(QStringLiteral("pause"), tr("Pause (F4)"), hooks.pause);
    layout->addWidget(pause_button);
    layout->addWidget(Button(QStringLiteral("restart"), tr("Restart (F5)"), hooks.restart));

    auto* stop_button = Button(QStringLiteral("stop"), tr("Stop Emulation (F6)"), hooks.stop);
    stop_button->setObjectName(QStringLiteral("LichiiStripStop"));
    layout->addWidget(stop_button);

    fullscreen_button = Button(QStringLiteral("fullscreen"), tr("Fullscreen (F11)"), hooks.fullscreen);
    layout->addWidget(fullscreen_button);

    if (hooks.toggle_fps) {
        fps_button = Button(QStringLiteral("speed"), tr("Frame Rate (30 / 60 / Uncapped)"), nullptr);
        fps_button->setIconSize(QSize(44, 44));
        const QString initial_fps = hooks.fps_text ? hooks.fps_text() : QStringLiteral("60 FPS");
        shown_fps_text = initial_fps;
        fps_button->setIcon(MakeFpsBadgeIcon(initial_fps));
        fps_button->setToolTip(tr("Frame Rate: %1 (Click to cycle / Right-click for options)").arg(initial_fps));

        connect(fps_button, &QToolButton::clicked, this, [this] {
            if (hooks.toggle_fps) {
                hooks.toggle_fps();
                if (hooks.fps_text && fps_button) {
                    shown_fps_text = hooks.fps_text();
                    fps_button->setIcon(MakeFpsBadgeIcon(shown_fps_text));
                    fps_button->setToolTip(tr("Frame Rate: %1 (Click to cycle / Right-click for options)").arg(shown_fps_text));
                }
            }
        });

        fps_button->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(fps_button, &QToolButton::customContextMenuRequested, this, [this](const QPoint& pos) {
            QMenu menu(this);
            const QString current = hooks.fps_text ? hooks.fps_text() : QString();
            const bool is_30 = current.contains(QStringLiteral("30"));
            const bool is_uncapped = current.contains(QStringLiteral("UNCAPPED"), Qt::CaseInsensitive);

            auto* act_30 = menu.addAction(tr("30 FPS (Battery Saver)"));
            act_30->setCheckable(true);
            act_30->setChecked(is_30);

            auto* act_60 = menu.addAction(tr("60 FPS (Smooth Standard)"));
            act_60->setCheckable(true);
            act_60->setChecked(!is_30 && !is_uncapped);

            auto* act_uncapped = menu.addAction(tr("Uncapped (Max Performance / 120Hz-240Hz+)"));
            act_uncapped->setCheckable(true);
            act_uncapped->setChecked(is_uncapped);

            QAction* chosen = menu.exec(fps_button->mapToGlobal(pos));
            if (hooks.set_fps_mode) {
                if (chosen == act_30) {
                    hooks.set_fps_mode(0);
                } else if (chosen == act_60) {
                    hooks.set_fps_mode(1);
                } else if (chosen == act_uncapped) {
                    hooks.set_fps_mode(2);
                }
            } else if (chosen && hooks.toggle_fps) {
                hooks.toggle_fps();
            }
            if (hooks.fps_text && fps_button) {
                shown_fps_text = hooks.fps_text();
                fps_button->setIcon(MakeFpsBadgeIcon(shown_fps_text));
                fps_button->setToolTip(tr("Frame Rate: %1 (Click to cycle / Right-click for options)").arg(shown_fps_text));
            }
        });

        layout->addWidget(fps_button);
    }

    classic = new QMenu(this);
    for (QMenu* menu : hooks.menus) {
        classic->addMenu(menu);
    }
    auto* menu_button = Button(QStringLiteral("menu"), tr("Menu"), nullptr);
    connect(menu_button, &QToolButton::clicked, this, [this, menu_button] {
        // 3.0.0: the pop-up menu again (owner: the 2.0.7 PS5-style screens were buggy).
        classic->exec(menu_button->mapToGlobal(QPoint(0, menu_button->height() + 8)));
    });
    layout->addWidget(menu_button);
    adjustSize();

    timer = new QTimer(this);
    timer->setInterval(100);
    connect(timer, &QTimer::timeout, this, &GameControls::Tick);
}

QToolButton* GameControls::Button(const QString& icon, const QString& tip, QAction* action) {
    auto* button = new QToolButton(this);
    button->setObjectName(QStringLiteral("LichiiStripButton"));
    button->setAttribute(Qt::WA_AcceptTouchEvents, true);
    button->setIcon(Glyph(icon, IconColor, 28));
    button->setIconSize(QSize(28, 28));
    button->setFixedSize(56, 56);
    button->setToolTip(tip);
    button->setFocusPolicy(Qt::NoFocus);
    button->setCursor(Qt::PointingHandCursor);
    if (action) {
        connect(button, &QToolButton::clicked, action, &QAction::trigger);
    }
    return button;
}

void GameControls::Start() {
    since_hot.invalidate();
    timer->start();
}

void GameControls::Stop() {
    timer->stop();
    hide();
}

void GameControls::Tick() {
    QWidget* render = hooks.render ? hooks.render() : nullptr;
    const bool usable = render && render->isVisible() &&
                        QApplication::applicationState() == Qt::ApplicationActive &&
                        QApplication::activeModalWidget() == nullptr &&
                        QApplication::activePopupWidget() == nullptr;
    if (!usable) {
        if (!classic->isVisible()) {
            hide();
        }
        return;
    }
    // A separate game window (single window mode off) owns the strip, so it stays above it.
    if (parentWidget() != render->window()) {
        setParent(render->window(), StripFlags);
    }

    const QRect area(render->mapToGlobal(QPoint(0, 0)), render->size());
    const QPoint cursor = QCursor::pos();
    const QRect hot(area.left(), area.top(), area.width(), HotZone);
    if (hot.contains(cursor) || (isVisible() && frameGeometry().contains(cursor))) {
        since_hot.restart();
    }
    const bool wanted = since_hot.isValid() && since_hot.elapsed() < LingerMs;
    if (!wanted) {
        hide();
        return;
    }

    const bool running = hooks.running ? hooks.running() : true;
    if (running != shown_running || !isVisible()) {
        shown_running = running;
        pause_button->setIcon(Glyph(running ? QStringLiteral("pause") : QStringLiteral("play"),
                                    IconColor, 28));
        pause_button->setToolTip(running ? tr("Pause (F4)") : tr("Continue (F4)"));
        pause_button->setProperty("paused", !running);
        pause_button->style()->unpolish(pause_button);
        pause_button->style()->polish(pause_button);
    }
    const bool fullscreen = hooks.fullscreen && hooks.fullscreen->isChecked();
    if (fullscreen != shown_fullscreen || !isVisible()) {
        shown_fullscreen = fullscreen;
        fullscreen_button->setIcon(Glyph(
            fullscreen ? QStringLiteral("fullscreen-exit") : QStringLiteral("fullscreen"),
            IconColor, 28));
        fullscreen_button->setToolTip(fullscreen ? tr("Leave fullscreen (F11)") : tr("Fullscreen (F11)"));
    }
    if (fps_button && hooks.fps_text) {
        const QString fps_text = hooks.fps_text();
        if (fps_text != shown_fps_text || !isVisible()) {
            shown_fps_text = fps_text;
            fps_button->setIcon(MakeFpsBadgeIcon(fps_text));
            fps_button->setToolTip(tr("Frame Rate: %1 (Click to cycle / Right-click for options)").arg(fps_text));
        }
    }
    Place(area);
    if (!isVisible()) {
        show();
    }
    raise();
}

void GameControls::Place(const QRect& area) {
    const QSize size = sizeHint();
    move(area.left() + (area.width() - size.width()) / 2, area.top() + 16);
}

void GameControls::paintEvent(QPaintEvent*) {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QPen(QColor(255, 255, 255, 30), 1.5));
    painter.setBrush(QColor(0x13, 0x13, 0x18, 245));
    painter.drawRoundedRect(QRectF(rect()).adjusted(1, 1, -1, -1), 18, 18);
}

} // namespace LichiiUi




