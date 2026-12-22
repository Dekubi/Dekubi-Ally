// SPDX-License-Identifier: GPL-3.0-or-later

#include "yuzu/dekubi/home.h"

#include <algorithm>
#include <cmath>
#include <set>
#include <vector>

#include <QApplication>
#include <QBoxLayout>
#include <QDateTime>
#include <QDir>
#include <QEasingCurve>
#include <QEvent>
#include <QFile>
#include <QFileInfo>
#include <QGraphicsDropShadowEffect>
#include <QKeyEvent>
#include <QLabel>
#include <QLinearGradient>
#include <QMainWindow>
#include <QMenu>
#include <QMenuBar>
#include <QMetaObject>
#include <QPainter>
#include <QPainterPath>
#include <QPropertyAnimation>
#include <QPushButton>
#include <QRadialGradient>
#include <QScrollArea>
#include <QScrollBar>
#include <QScroller>
#include <QScrollerProperties>
#include <QSignalBlocker>
#include <QStandardItemModel>
#include <QStyle>
#include <QTimer>
#include <QToolButton>
#include <QVariantAnimation>
#include <QtConcurrent/QtConcurrentRun>

#include "common/fs/path_util.h"
#include "common/logging.h"
#include "qt_common/game_list/game_list_p.h"
#include "yuzu/dekubi/dekubi_ui.h"
#include "yuzu/dekubi/saves_window.h"
#include "yuzu/util/icon_search.h"

namespace LichiiUi {
namespace {

constexpr u64 OcarinaOfTime = 0x0400486024DEC000ULL;
constexpr int CoverWidth = 220;
constexpr int CoverHeight = 220;
constexpr int TileIconSmall = 104;
constexpr int TileSizeSmall = 116;
constexpr int TileIconActive = 142;
constexpr int TileSizeActive = 156;

using Game = HomeGame;

/// Optional widescreen hero artwork next to the game file ("<name>_bg.jpg", "backdrop.png", etc.).
QPixmap LocalBackdrop(const QString& game_path) {
    if (game_path.isEmpty()) {
        return {};
    }
    const QFileInfo info(game_path);
    const QDir dir = info.absoluteDir();
    const QString base = info.completeBaseName();
    const QStringList candidates{QString(base + QStringLiteral("_bg")),
                                 QString(base + QStringLiteral("_hero")),
                                 QStringLiteral("backdrop"), QStringLiteral("hero")};
    for (const QString& name : candidates) {
        for (const char* ext : {".png", ".jpg", ".jpeg", ".webp"}) {
            const QFileInfo candidate(dir.filePath(name + QLatin1String(ext)));
            if (!candidate.isFile() || candidate.size() > 24 * 1024 * 1024) {
                continue;
            }
            QPixmap pixmap;
            if (pixmap.load(candidate.filePath())) {
                return pixmap;
            }
        }
    }
    return {};
}

/// Fast 3-pass separable box blur (~true Gaussian) to turn low-res 256x256 Switch icons into a
/// silky, zero-pixelation atmospheric backdrop while high-res (>=720px) hero art stays razor sharp.
QImage GaussianBlurImage(const QImage& source, int radius) {
    if (source.isNull() || radius <= 0) {
        return source;
    }
    QImage img = source.convertToFormat(QImage::Format_ARGB32);
    const int w = img.width();
    const int h = img.height();
    if (w < 2 || h < 2) {
        return img;
    }
    const int r = std::min(radius, std::min(w, h) / 2);
    if (r <= 0) {
        return img;
    }
    const int span = 2 * r + 1;
    std::vector<QRgb> tmp(static_cast<size_t>(w) * static_cast<size_t>(h));

    for (int pass = 0; pass < 3; ++pass) {
        // Horizontal pass: img -> tmp
        for (int y = 0; y < h; ++y) {
            const QRgb* row_in = reinterpret_cast<const QRgb*>(img.constScanLine(y));
            QRgb* row_out = tmp.data() + static_cast<size_t>(y) * static_cast<size_t>(w);
            int sr = 0, sg = 0, sb = 0;
            for (int i = -r; i <= r; ++i) {
                const QRgb px = row_in[std::clamp(i, 0, w - 1)];
                sr += qRed(px);
                sg += qGreen(px);
                sb += qBlue(px);
            }
            for (int x = 0; x < w; ++x) {
                row_out[x] = qRgb(sr / span, sg / span, sb / span);
                const QRgb sub = row_in[std::clamp(x - r, 0, w - 1)];
                const QRgb add = row_in[std::clamp(x + r + 1, 0, w - 1)];
                sr += qRed(add) - qRed(sub);
                sg += qGreen(add) - qGreen(sub);
                sb += qBlue(add) - qBlue(sub);
            }
        }
        // Vertical pass: tmp -> img
        for (int x = 0; x < w; ++x) {
            int sr = 0, sg = 0, sb = 0;
            for (int i = -r; i <= r; ++i) {
                const QRgb px = tmp[static_cast<size_t>(std::clamp(i, 0, h - 1)) *
                                        static_cast<size_t>(w) +
                                    static_cast<size_t>(x)];
                sr += qRed(px);
                sg += qGreen(px);
                sb += qBlue(px);
            }
            for (int y = 0; y < h; ++y) {
                reinterpret_cast<QRgb*>(img.scanLine(y))[x] =
                    qRgb(sr / span, sg / span, sb / span);
                const QRgb sub = tmp[static_cast<size_t>(std::clamp(y - r, 0, h - 1)) *
                                         static_cast<size_t>(w) +
                                     static_cast<size_t>(x)];
                const QRgb add = tmp[static_cast<size_t>(std::clamp(y + r + 1, 0, h - 1)) *
                                         static_cast<size_t>(w) +
                                     static_cast<size_t>(x)];
                sr += qRed(add) - qRed(sub);
                sg += qGreen(add) - qGreen(sub);
                sb += qBlue(add) - qBlue(sub);
            }
        }
    }
    return img;
}

/// Full-bleed PS5-style dynamic hero backdrop with smooth crossfade and Dekubi obsidian-emerald
/// readability vignettes.
class HeroBackdropWidget final : public QWidget {
public:
    explicit HeroBackdropWidget(QWidget* parent = nullptr) : QWidget(parent) {
        anim = new QVariantAnimation(this);
        anim->setDuration(260);
        anim->setEasingCurve(QEasingCurve::OutCubic);
        connect(anim, &QVariantAnimation::valueChanged, this, [this](const QVariant& val) {
            blend = val.toReal();
            update();
        });
    }

    void SetBackdrop(const QPixmap& art) {
        if (art.cacheKey() == curr_art.cacheKey() && !art.isNull()) {
            return;
        }
        prev_art = curr_art;
        cached_prev = cached_curr;
        curr_art = art;
        cached_curr = {};
        if (prev_art.isNull()) {
            blend = 1.0;
            update();
            return;
        }
        anim->stop();
        blend = 0.0;
        anim->setStartValue(0.0);
        anim->setEndValue(1.0);
        anim->start();
    }

    void ClearBackdrop() {
        prev_art = {};
        curr_art = {};
        cached_prev = {};
        cached_curr = {};
        blend = 1.0;
        update();
    }

protected:
    void resizeEvent(QResizeEvent* event) override {
        QWidget::resizeEvent(event);
        cached_prev = {};
        cached_curr = {};
        cached_size = size();
    }

    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        const QRect r = rect();
        p.fillRect(r, QColor(0x0b, 0x0c, 0x10));

        if (cached_size != r.size()) {
            cached_prev = {};
            cached_curr = {};
            cached_size = r.size();
        }

        const auto prepare = [&](const QPixmap& src, QPixmap& cache) -> const QPixmap& {
            if (!cache.isNull() || src.isNull() || r.isEmpty()) {
                return cache;
            }
            const qreal dpr = devicePixelRatioF();
            const QSize target_px(std::max(1, static_cast<int>(std::lround(r.width() * dpr))),
                                  std::max(1, static_cast<int>(std::lround(r.height() * dpr))));
            QPixmap out(target_px);
            out.setDevicePixelRatio(dpr);
            out.fill(QColor(0x0b, 0x0c, 0x10));

            QPainter bp(&out);
            bp.setRenderHint(QPainter::SmoothPixmapTransform, true);

            const bool is_high_res = (src.width() >= 720 && src.height() >= 300);
            if (is_high_res) {
                // High-res widescreen hero art: render 100% razor-sharp with zero blur
                const QPixmap scaled =
                    src.scaled(target_px, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
                const int extra_w = std::max(0, scaled.width() - target_px.width());
                const int extra_h = std::max(0, scaled.height() - target_px.height());
                const int sx = static_cast<int>(extra_w * 0.45);
                const int sy = static_cast<int>(extra_h * 0.38);
                bp.drawPixmap(QRect(0, 0, r.width(), r.height()), scaled,
                              QRect(sx, sy, target_px.width(), target_px.height()));
            } else {
                // Low-res Switch icon fallback: silky Gaussian blur so there is zero pixelation
                const int work_w = 384;
                const int work_h = std::max(
                    160, static_cast<int>(std::lround(work_w * static_cast<double>(r.height()) /
                                                      std::max(1, r.width()))));
                QImage work = src.toImage().scaled(work_w, work_h, Qt::KeepAspectRatioByExpanding,
                                                   Qt::SmoothTransformation);
                const int cx = std::max(0, (work.width() - work_w) / 2);
                const int cy = std::max(0, static_cast<int>((work.height() - work_h) * 0.36));
                work = work.copy(cx, cy, std::min(work_w, work.width()),
                                 std::min(work_h, work.height()));
                const QPixmap blurred = QPixmap::fromImage(GaussianBlurImage(work, 9));
                bp.drawPixmap(QRect(0, 0, r.width(), r.height()), blurred);
            }
            bp.end();

            cache = std::move(out);
            return cache;
        };

        if (!prev_art.isNull() && blend < 0.999) {
            const QPixmap& prev_img = prepare(prev_art, cached_prev);
            if (!prev_img.isNull()) {
                p.setOpacity(1.0);
                p.drawPixmap(r, prev_img);
            }
        }
        if (!curr_art.isNull()) {
            const QPixmap& curr_img = prepare(curr_art, cached_curr);
            if (!curr_img.isNull()) {
                p.setOpacity(std::clamp(blend, 0.0, 1.0));
                p.drawPixmap(r, curr_img);
            }
        }
        p.setOpacity(1.0);

        // 1. Left-to-right PS5 readability scrim (deep obsidian on left, open showcase on right)
        QLinearGradient left_grad(0, 0, r.width(), 0);
        left_grad.setColorAt(0.00, QColor(10, 11, 16, 244));
        left_grad.setColorAt(0.28, QColor(10, 11, 16, 212));
        left_grad.setColorAt(0.54, QColor(10, 11, 16, 118));
        left_grad.setColorAt(0.82, QColor(10, 11, 16, 48));
        left_grad.setColorAt(1.00, QColor(10, 11, 16, 130));
        p.fillRect(r, left_grad);

        // 2. Top scrim for crisp header & PS5 game tile row
        QLinearGradient top_grad(0, 0, 0, r.height() * 0.40);
        top_grad.setColorAt(0.00, QColor(10, 11, 16, 224));
        top_grad.setColorAt(0.55, QColor(10, 11, 16, 128));
        top_grad.setColorAt(1.00, QColor(10, 11, 16, 0));
        p.fillRect(QRect(0, 0, r.width(), static_cast<int>(r.height() * 0.40)), top_grad);

        // 3. Bottom scrim for hero buttons & controller legend
        const int bot_y = static_cast<int>(r.height() * 0.56);
        QLinearGradient bot_grad(0, bot_y, 0, r.height());
        bot_grad.setColorAt(0.00, QColor(10, 11, 16, 0));
        bot_grad.setColorAt(0.55, QColor(10, 11, 16, 168));
        bot_grad.setColorAt(1.00, QColor(10, 11, 16, 246));
        p.fillRect(QRect(0, bot_y, r.width(), r.height() - bot_y), bot_grad);

        // 4. Subtle Dekubi emerald ambient glow near lower-left hero zone
        QRadialGradient emerald_glow(QPointF(r.width() * 0.16, r.height() * 0.80),
                                     std::max(r.width(), r.height()) * 0.42);
        emerald_glow.setColorAt(0.0, QColor(34, 197, 94, 28));
        emerald_glow.setColorAt(1.0, QColor(34, 197, 94, 0));
        p.fillRect(r, emerald_glow);
    }

private:
    QPixmap prev_art;
    QPixmap curr_art;
    QPixmap cached_prev;
    QPixmap cached_curr;
    QSize cached_size;
    qreal blend = 1.0;
    QVariantAnimation* anim = nullptr;
};

/// True for a missing or fully transparent icon (some dumps have none).
bool IsBlank(const QPixmap& pixmap) {
    if (pixmap.isNull()) {
        return true;
    }
    const QImage image = pixmap.toImage();
    const int step_x = std::max(1, image.width() / 16);
    const int step_y = std::max(1, image.height() / 16);
    for (int y = 0; y < image.height(); y += step_y) {
        for (int x = 0; x < image.width(); x += step_x) {
            if (qAlpha(image.pixel(x, y)) != 0) {
                return false;
            }
        }
    }
    return true;
}

QPixmap Rounded(const QPixmap& source, int width, int height, int radius) {
    const qreal ratio = qApp->devicePixelRatio();
    QPixmap out(QSize(width, height) * ratio);
    out.setDevicePixelRatio(ratio);
    out.fill(Qt::transparent);
    {
        QPainter painter(&out);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        QPainterPath clip;
        clip.addRoundedRect(QRectF(0, 0, width, height), radius, radius);
        painter.setClipPath(clip);
        if (source.isNull()) {
            painter.fillRect(QRect(0, 0, width, height), QColor(0x24, 0x23, 0x2c));
        } else {
            const QPixmap scaled = source.scaled(
                QSize(width, height) * ratio,
                Qt::KeepAspectRatioByExpanding,
                Qt::SmoothTransformation
            );
            const int sx = (scaled.width() / ratio - width) / 2;
            const int sy = (scaled.height() / ratio - height) / 2;
            painter.drawPixmap(QRect(0, 0, width, height), scaled,
                               QRect(sx * ratio, sy * ratio, width * ratio, height * ratio));
        }
    }
    return out;
}

QPixmap GetOrGenerateCover(const Game& game, int width, int height, int radius) {
    if (!game.icon.isNull() && !IsBlank(game.icon)) {
        return Rounded(game.icon, width, height, radius);
    }
    return GenerateStyledCover(game.title, game.program_id, width, height, radius);
}

/// A cover the player put next to the game file: "<file name>.png" or "icon.png".
QPixmap LocalCover(const QString& game_path) {
    const QFileInfo info(game_path);
    const QDir dir = info.absoluteDir();
    for (const QString& base : {info.completeBaseName(), QStringLiteral("icon")}) {
        for (const char* ext : {".png", ".jpg", ".jpeg", ".webp"}) {
            const QFileInfo candidate(dir.filePath(base + QLatin1String(ext)));
            if (!candidate.isFile() || candidate.size() > 16 * 1024 * 1024) {
                continue;
            }
            QPixmap pixmap;
            if (pixmap.load(candidate.filePath())) {
                return pixmap;
            }
        }
    }
    return {};
}

QString AutoIconCachePath(u64 program_id, const QString& title) {
    const auto cache_dir = Common::FS::GetEdenPath(Common::FS::EdenPath::CacheDir) / "auto_icons";
    const QString dir_path = QString::fromStdString(Common::FS::PathToUTF8String(cache_dir));
    QString key;
    if (program_id != 0) {
        key = QString::number(program_id, 16).rightJustified(16, QLatin1Char('0'));
    } else {
        key = QStringLiteral("title_") + QString::number(qHash(title.trimmed().toLower()), 16);
    }
    return QDir(dir_path).filePath(key + QStringLiteral(".png"));
}

QPixmap LoadCachedAutoIcon(u64 program_id, const QString& title) {
    const QString path = AutoIconCachePath(program_id, title);
    if (!QFileInfo::exists(path)) {
        return {};
    }
    QPixmap pixmap;
    if (pixmap.load(path) && !IsBlank(pixmap)) {
        return pixmap;
    }
    return {};
}

void SaveCachedAutoIcon(u64 program_id, const QString& title, const QByteArray& png_bytes) {
    if (png_bytes.isEmpty()) {
        return;
    }
    const QString path = AutoIconCachePath(program_id, title);
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        file.write(png_bytes);
    }
}

QString AutoBackdropCachePath(u64 program_id, const QString& title) {
    const auto cache_dir =
        Common::FS::GetEdenPath(Common::FS::EdenPath::CacheDir) / "auto_backdrops";
    const QString dir_path = QString::fromStdString(Common::FS::PathToUTF8String(cache_dir));
    QString key;
    if (program_id != 0) {
        key = QString::number(program_id, 16).rightJustified(16, QLatin1Char('0'));
    } else {
        key = QStringLiteral("title_") + QString::number(qHash(title.trimmed().toLower()), 16);
    }
    return QDir(dir_path).filePath(key + QStringLiteral(".jpg"));
}

QPixmap LoadCachedAutoBackdrop(u64 program_id, const QString& title) {
    const QString path = AutoBackdropCachePath(program_id, title);
    if (!QFileInfo::exists(path)) {
        return {};
    }
    QPixmap pixmap;
    if (pixmap.load(path) && pixmap.width() >= 720) {
        return pixmap;
    }
    return {};
}

void SaveCachedAutoBackdrop(u64 program_id, const QString& title, const QByteArray& img_bytes) {
    if (img_bytes.isEmpty()) {
        return;
    }
    const QString path = AutoBackdropCachePath(program_id, title);
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        file.write(img_bytes);
    }
}

std::vector<Game> CollectGames(QStandardItemModel* model, const QPixmap&) {
    std::vector<Game> games;
    std::set<QString> seen;
    if (!model) {
        return games;
    }
    const auto add = [&](const QStandardItem* item) {
        if (item->data(GameListItem::TypeRole).toInt() !=
            static_cast<int>(GameListItemType::Game)) {
            return;
        }
        const QString path = item->data(GameListItemPath::FullPathRole).toString();
        if (path.isEmpty() || !seen.insert(path).second) {
            return;
        }
        Game game;
        game.path = path;
        game.program_id = item->data(GameListItemPath::ProgramIdRole).toULongLong();
        game.title = item->data(GameListItemPath::TitleRole).toString();
        if (game.title.isEmpty()) {
            game.title = QFileInfo(path).completeBaseName();
        }
        const QByteArray icon_data = item->data(GameListItemPath::IconDataRole).toByteArray();
        if (!game.icon.loadFromData(icon_data)) {
            game.icon = item->data(Qt::DecorationRole).value<QPixmap>();
        }
        if (IsBlank(game.icon)) {
            game.icon = LocalCover(path);
        }
        if (IsBlank(game.icon)) {
            game.icon = LoadCachedAutoIcon(game.program_id, game.title);
        }
        if (IsBlank(game.icon)) {
            game.icon = {};
            game.missing_icon = true;
        }
        games.push_back(std::move(game));
    };
    for (int row = 0; row < model->rowCount(); ++row) {
        const QStandardItem* top = model->item(row);
        if (!top) {
            continue;
        }
        if (top->hasChildren()) {
            for (int child = 0; child < top->rowCount(); ++child) {
                add(top->child(child));
            }
        } else {
            add(top);
        }
    }
    return games;
}

} // namespace

Home::Home(QMainWindow* window_, QBoxLayout* central, QWidget* game_list_, QWidget* placeholder_,
           HomeHooks hooks_)
    : QObject(window_), window{window_}, game_list{game_list_}, placeholder{placeholder_},
      hooks{std::move(hooks_)} {
    window->menuBar()->setFixedHeight(0);

    rail = MakeRail();
    central->insertWidget(0, rail);

    edge_toggle_btn = new QToolButton(window);
    edge_toggle_btn->setObjectName(QStringLiteral("LichiiEdgeToggle"));
    edge_toggle_btn->setText(QStringLiteral("<"));
    edge_toggle_btn->setToolTip(tr("Collapse Sidebar"));
    edge_toggle_btn->setCursor(Qt::PointingHandCursor);
    edge_toggle_btn->setFocusPolicy(Qt::NoFocus);
    edge_toggle_btn->setAttribute(Qt::WA_AlwaysStackOnTop, true);
    edge_toggle_btn->setFixedSize(16, 46);
    connect(edge_toggle_btn, &QToolButton::clicked, this, &Home::ToggleRail);
    // Note: edge_toggle_btn is an overlay floating child of window.
    // It is NEVER inserted into central layout so it takes ZERO layout width
    // and never causes black bars or letterboxing.
    edge_toggle_btn->hide();

    page = MakePage();
    central->addWidget(page, 1);

    if (auto* gl_layout = qobject_cast<QVBoxLayout*>(game_list->layout())) {
        library_resume_banner = new QWidget(game_list);
        library_resume_banner->setObjectName(QStringLiteral("LichiiLibraryResumeBanner"));
        auto* b_layout = new QHBoxLayout(library_resume_banner);
        b_layout->setContentsMargins(16, 8, 16, 8);
        b_layout->setSpacing(12);

        auto* b_lbl = new QLabel(tr("🎮   EMULATION IN PROGRESS"), library_resume_banner);
        b_lbl->setStyleSheet(QStringLiteral("color: #4ade80; font-weight: 800; font-size: 13px; letter-spacing: 1px;"));

        library_resume_btn = new QPushButton(Icon(QStringLiteral("play"), 18), tr("✕   RESUME GAME"), library_resume_banner);
        library_resume_btn->setObjectName(QStringLiteral("LichiiResumeBtn"));
        library_resume_btn->setCursor(Qt::PointingHandCursor);
        library_resume_btn->setFocusPolicy(Qt::StrongFocus);
        library_resume_btn->setMinimumHeight(38);
        connect(library_resume_btn, &QPushButton::clicked, this, &Home::CloseInGameOverlay);

        b_layout->addWidget(b_lbl);
        b_layout->addStretch(1);
        b_layout->addWidget(library_resume_btn);
        gl_layout->insertWidget(0, library_resume_banner);
        library_resume_banner->hide();
    }

    window->installEventFilter(this);
    game_list->installEventFilter(this);
    placeholder->installEventFilter(this);
    page->installEventFilter(this);

    refresh_timer = new QTimer(this);
    refresh_timer->setSingleShot(true);
    refresh_timer->setInterval(150);
    connect(refresh_timer, &QTimer::timeout, this, &Home::Refresh);
    if (hooks.model) {
        const auto later = [this] { refresh_timer->start(); };
        connect(hooks.model, &QAbstractItemModel::rowsInserted, this, later);
        connect(hooks.model, &QAbstractItemModel::rowsRemoved, this, later);
        connect(hooks.model, &QAbstractItemModel::modelReset, this, later);
        connect(hooks.model, &QAbstractItemModel::dataChanged, this, later);
    }
    QTimer::singleShot(0, this, &Home::Restore);
}

Home::~Home() {
    if (auto_icon_cancel) {
        auto_icon_cancel->store(true);
    }
}

QToolButton* Home::RailButton(const QString& icon, const QString& text, const QString& tip) {
    auto* button = new QToolButton(rail);
    button->setObjectName(QStringLiteral("LichiiRailButton"));
    button->setToolButtonStyle(Qt::ToolButtonTextUnderIcon);
    button->setIcon(Icon(icon, 24));
    button->setIconSize(QSize(24, 24));
    button->setText(text);
    button->setToolTip(tip.isEmpty() ? text : tip);
    button->setCursor(Qt::PointingHandCursor);
    button->setFocusPolicy(Qt::StrongFocus);
    button->setFixedSize(68, 58);
    button->installEventFilter(this);
    rail_buttons.push_back(button);
    return button;
}

QWidget* Home::MakeRail() {
    rail = new QWidget;
    rail->setObjectName(QStringLiteral("LichiiRail"));
    rail->setAttribute(Qt::WA_StyledBackground);
    rail->setMinimumWidth(0);
    rail->setMaximumWidth(84);
    rail->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Expanding);
    auto* layout = new QVBoxLayout(rail);
    layout->setContentsMargins(8, 12, 8, 16);
    layout->setSpacing(8);

    rail_buttons.clear();

    collapse_rail_btn = new QToolButton(rail);
    collapse_rail_btn->setObjectName(QStringLiteral("LichiiRailCollapse"));
    collapse_rail_btn->setText(QStringLiteral("❮"));
    collapse_rail_btn->setToolTip(tr("Collapse Sidebar"));
    collapse_rail_btn->setFixedSize(36, 32);
    collapse_rail_btn->setCursor(Qt::PointingHandCursor);
    collapse_rail_btn->setFocusPolicy(Qt::NoFocus);
    connect(collapse_rail_btn, &QToolButton::clicked, this, [this] { SetRailExpanded(false, true); });

    auto* top_row = new QHBoxLayout;
    top_row->setContentsMargins(0, 0, 0, 4);
    top_row->addStretch(1);
    top_row->addWidget(collapse_rail_btn);
    top_row->addStretch(1);
    layout->addLayout(top_row);

    home_button = RailButton(QStringLiteral("library"), tr("Home"), tr("Home & Featured"));
    home_button->setCheckable(true);
    home_button->setChecked(true);
    connect(home_button, &QToolButton::clicked, this, [this] {
        if (hooks.emulation_running && hooks.emulation_running() && page->isVisible()) {
            CloseInGameOverlay();
            return;
        }
        ShowHome();
    });

    list_button = RailButton(QStringLiteral("list"), tr("Library"), tr("All Games List"));
    list_button->setCheckable(true);
    connect(list_button, &QToolButton::clicked, this, [this] {
        if (hooks.emulation_running && hooks.emulation_running() && game_list->isVisible()) {
            CloseInGameOverlay();
            return;
        }
        ShowList();
    });

    settings_rail_btn = RailButton(QStringLiteral("settings"), tr("Settings"), tr("Settings"));
    connect(settings_rail_btn, &QToolButton::clicked, this, [this] { hooks.open_settings(); });

    saves_rail_btn = RailButton(QStringLiteral("community"), tr("Saves"), tr("Saves Manager"));
    connect(saves_rail_btn, &QToolButton::clicked, this, [this] {
        ShowSavesWindow(window, hooks.emulation_running);
    });

    scskiller_rail_btn = RailButton(QStringLiteral("scskiller"), tr("SCSKiller"),
                                    tr("SCSKiller — Shader Stutter Killer & Cache Manager"));
    connect(scskiller_rail_btn, &QToolButton::clicked, this, [this] {
        if (hooks.open_scskiller) {
            hooks.open_scskiller();
        }
    });

    help_rail_btn = RailButton(QStringLiteral("help"), tr("Help"), tr("Help & About"));
    connect(help_rail_btn, &QToolButton::clicked, this, [this] {
        if (hooks.help_menu) {
            // 3.0.0: the pop-up menu again (owner: the 2.0.7 PS5-style screens were buggy).
            hooks.help_menu->exec(help_rail_btn->mapToGlobal(QPoint(help_rail_btn->width() + 8, 0)));
        }
    });

    auto* classic = new QMenu(rail);
    for (QMenu* menu : hooks.classic_menus) {
        classic->addMenu(menu);
    }
    menu_button = RailButton(QStringLiteral("menu"), tr("Menu"), tr("Main Menu"));
    connect(menu_button, &QToolButton::clicked, this, [this, classic] {
        // 3.0.0: the pop-up menu again (owner: the 2.0.7 PS5-style screens were buggy).
        const QSize size = classic->sizeHint();
        classic->exec(menu_button->mapToGlobal(
            QPoint(menu_button->width() + 8, menu_button->height() - size.height())));
    });

    layout->addWidget(home_button);
    layout->addWidget(list_button);
    layout->addWidget(settings_rail_btn);
    layout->addWidget(saves_rail_btn);
    // 2.0.7: no SCSKiller launcher (owner); its automatic features keep running.
    scskiller_rail_btn->hide();
    layout->addWidget(help_rail_btn);
    layout->addStretch(1);
    layout->addWidget(menu_button);
    return rail;
}

void Home::ShowGameContextMenu() {
    if (hero_path.isEmpty()) {
        return;
    }
    QMenu menu(page);
    if (hooks.game_menu) {
        hooks.game_menu(menu, hero_id, hero_path.toStdString());
    } else {
        menu.addAction(tr("Game Settings..."), &menu, [this] {
            hooks.game_settings(hero_id, hero_path.toStdString());
        });
    }
    menu.addSeparator();
    menu.addAction(tr("Delete Shader Cache..."), &menu,
                   [this] { hooks.delete_shader_cache(hero_id); });

    if (options_btn && options_btn->isVisible()) {
        menu.exec(options_btn->mapToGlobal(QPoint(0, options_btn->height() + 4)));
    } else {
        menu.exec(QCursor::pos());
    }
}

QWidget* Home::MakeControllerGuide() {
    auto* bar = new QWidget;
    bar->setObjectName(QStringLiteral("LichiiGuide"));
    auto* layout = new QHBoxLayout(bar);
    layout->setContentsMargins(4, 10, 4, 4);
    layout->setSpacing(20);

    const auto badge = [](const QString& key, const QString& label, const QString& bg) {
        auto* box = new QWidget;
        auto* hl = new QHBoxLayout(box);
        hl->setContentsMargins(0, 0, 0, 0);
        hl->setSpacing(6);

        auto* key_lbl = new QLabel(key);
        key_lbl->setStyleSheet(QStringLiteral(
            "background: %1; color: #000000; font-size: 11px; font-weight: 800; "
            "border-radius: 9px; min-width: 18px; max-width: 18px; min-height: 18px; max-height: 18px; "
            "qproperty-alignment: AlignCenter;").arg(bg));

        auto* text_lbl = new QLabel(label);
        text_lbl->setStyleSheet(QStringLiteral("color: #9a9aa8; font-size: 13px; font-weight: 600;"));

        hl->addWidget(key_lbl);
        hl->addWidget(text_lbl);
        return box;
    };

    layout->addWidget(badge(QStringLiteral("A"), tr("Play"), QStringLiteral("#22c55e")));
    layout->addWidget(badge(QStringLiteral("X"), tr("Options"), QStringLiteral("#3b82f6")));
    layout->addWidget(badge(QStringLiteral("Y"), tr("Saves"), QStringLiteral("#eab308")));
    layout->addWidget(badge(QStringLiteral("B"), tr("Back"), QStringLiteral("#ef4444")));

    auto* nav_box = new QWidget;
    auto* nhl = new QHBoxLayout(nav_box);
    nhl->setContentsMargins(0, 0, 0, 0);
    nhl->setSpacing(6);
    auto* nav_badge = new QLabel(QStringLiteral("◀ ▶"));
    nav_badge->setStyleSheet(QStringLiteral(
        "background: #2a2a35; color: #ececf1; font-size: 11px; font-weight: 700; "
        "border-radius: 9px; padding: 0 6px; min-height: 18px; max-height: 18px; "
        "qproperty-alignment: AlignCenter;"));
    auto* nav_text = new QLabel(tr("Navigate"));
    nav_text->setStyleSheet(QStringLiteral("color: #9a9aa8; font-size: 13px; font-weight: 600;"));
    nhl->addWidget(nav_badge);
    nhl->addWidget(nav_text);
    layout->addWidget(nav_box);

    auto* bump_box = new QWidget;
    auto* bhl = new QHBoxLayout(bump_box);
    bhl->setContentsMargins(0, 0, 0, 0);
    bhl->setSpacing(6);
    auto* bump_badge = new QLabel(QStringLiteral("LB / RB"));
    bump_badge->setStyleSheet(QStringLiteral(
        "background: #2a2a35; color: #ececf1; font-size: 10px; font-weight: 700; "
        "border-radius: 9px; padding: 0 6px; min-height: 18px; max-height: 18px; "
        "qproperty-alignment: AlignCenter;"));
    auto* bump_text = new QLabel(tr("Page"));
    bump_text->setStyleSheet(QStringLiteral("color: #9a9aa8; font-size: 13px; font-weight: 600;"));
    bhl->addWidget(bump_badge);
    bhl->addWidget(bump_text);
    layout->addWidget(bump_box);

    auto* touch_box = new QWidget;
    auto* thl = new QHBoxLayout(touch_box);
    thl->setContentsMargins(0, 0, 0, 0);
    thl->setSpacing(6);
    auto* touch_badge = new QLabel(QStringLiteral("TOUCH"));
    touch_badge->setStyleSheet(QStringLiteral(
        "background: #22c55e; color: #000000; font-size: 9px; font-weight: 800; "
        "border-radius: 9px; padding: 0 5px; min-height: 18px; max-height: 18px; "
        "qproperty-alignment: AlignCenter;"));
    auto* touch_text = new QLabel(tr("Tap & Swipe"));
    touch_text->setStyleSheet(QStringLiteral("color: #9a9aa8; font-size: 13px; font-weight: 600;"));
    thl->addWidget(touch_badge);
    thl->addWidget(touch_text);
    layout->addWidget(touch_box);

    layout->addStretch(1);
    return bar;
}

QWidget* Home::MakePage() {
    page = new HeroBackdropWidget;
    page->setObjectName(QStringLiteral("LichiiHome"));
    page->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(page, &QWidget::customContextMenuRequested, this, [this](const QPoint&) {
        ShowGameContextMenu();
    });

    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(36, 16, 36, 14);
    layout->setSpacing(0);

    // 1. Top Bar (PS5 Header): "GAMES" category, DEKUBI ALLY brand, Saves, Discord, Donate, List View
    auto* links = new QHBoxLayout;
    links->setSpacing(12);

    auto* brand_badge = new QLabel(tr("🎮  GAMES"));
    brand_badge->setStyleSheet(QStringLiteral(
        "color: #22c55e; font-size: 14px; font-weight: 800; letter-spacing: 1.5px; padding: 6px 16px; "
        "background: rgba(34, 197, 94, 0.15); border: 1.5px solid rgba(34, 197, 94, 0.4); border-radius: 18px;"));
    links->addWidget(brand_badge);

    auto* sys_tag = new QLabel(tr("DEKUBI ALLY"));
    sys_tag->setStyleSheet(QStringLiteral(
        "color: #64748b; font-size: 12px; font-weight: 700; letter-spacing: 1.5px; margin-left: 6px;"));
    links->addWidget(sys_tag);

    links->addStretch(1);

    const auto link = [this](const QString& icon, const QString& text, void (*open)()) {
        auto* button = new QPushButton(Icon(icon, 18), text, page);
        button->setObjectName(QStringLiteral("LichiiLink"));
        button->setIconSize(QSize(18, 18));
        button->setCursor(Qt::PointingHandCursor);
        button->setFocusPolicy(Qt::StrongFocus);
        button->setMinimumHeight(40);
        button->installEventFilter(this);
        connect(button, &QPushButton::clicked, this, [open] { open(); });
        return button;
    };

    saves_btn = new QPushButton(Icon(QStringLiteral("community"), 18), tr("Saves"), page);
    saves_btn->setObjectName(QStringLiteral("LichiiLink"));
    saves_btn->setIconSize(QSize(18, 18));
    saves_btn->setCursor(Qt::PointingHandCursor);
    saves_btn->setFocusPolicy(Qt::StrongFocus);
    saves_btn->setMinimumHeight(40);
    saves_btn->installEventFilter(this);
    connect(saves_btn, &QPushButton::clicked, this, [this] {
        ShowSavesWindow(window, hooks.emulation_running);
    });

    scskiller_btn = new QPushButton(Icon(QStringLiteral("scskiller"), 18), tr("SCSKiller"), page);
    scskiller_btn->setObjectName(QStringLiteral("LichiiLink"));
    scskiller_btn->setIconSize(QSize(18, 18));
    scskiller_btn->setCursor(Qt::PointingHandCursor);
    scskiller_btn->setFocusPolicy(Qt::StrongFocus);
    scskiller_btn->setMinimumHeight(40);
    scskiller_btn->installEventFilter(this);
    connect(scskiller_btn, &QPushButton::clicked, this, [this] {
        if (hooks.open_scskiller) {
            hooks.open_scskiller();
        }
    });
    scskiller_btn->hide(); // 2.0.7: no SCSKiller launcher (owner)

    auto* list_toggle = new QPushButton(Icon(QStringLiteral("list"), 16), tr("Library"), page);
    list_toggle->setObjectName(QStringLiteral("LichiiLink"));
    list_toggle->setCursor(Qt::PointingHandCursor);
    list_toggle->setMinimumHeight(40);
    list_toggle->installEventFilter(this);
    connect(list_toggle, &QPushButton::clicked, this, &Home::ShowList);

    resume_top_btn = new QPushButton(Icon(QStringLiteral("play"), 18), tr("✕  RESUME GAME"), page);
    resume_top_btn->setObjectName(QStringLiteral("LichiiResumeBtn"));
    resume_top_btn->setCursor(Qt::PointingHandCursor);
    resume_top_btn->setFocusPolicy(Qt::StrongFocus);
    resume_top_btn->setMinimumHeight(40);
    resume_top_btn->installEventFilter(this);
    resume_top_btn->hide();
    connect(resume_top_btn, &QPushButton::clicked, this, &Home::CloseInGameOverlay);

    links->addWidget(resume_top_btn);
    links->addWidget(scskiller_btn);
    links->addWidget(saves_btn);
    links->addWidget(link(QStringLiteral("community"), tr("Discord"), &OpenDiscord));
    links->addWidget(link(QStringLiteral("heart"), tr("Donate"), &OpenDonate));
    links->addWidget(list_toggle);
    layout->addLayout(links);
    layout->addSpacing(14);

    // 2. Upper Area: PS5-style Horizontal Game Cards Shelf
    auto* shelf_header = new QHBoxLayout;
    shelf_header->setContentsMargins(0, 0, 0, 6);
    shelf_header->setSpacing(10);

    shelf_label = new QLabel(tr("ALL GAMES"));
    shelf_label->setObjectName(QStringLiteral("LichiiShelfTitle"));
    shelf_header->addWidget(shelf_label);
    shelf_header->addStretch(1);

    auto* scroll_left = new QToolButton(page);
    scroll_left->setObjectName(QStringLiteral("LichiiShelfNav"));
    scroll_left->setText(QStringLiteral("◀"));
    scroll_left->setToolTip(tr("Scroll Left"));
    scroll_left->setFixedSize(36, 36);
    scroll_left->setCursor(Qt::PointingHandCursor);
    connect(scroll_left, &QToolButton::clicked, this, [this] {
        if (scroll_area) {
            auto* bar = scroll_area->horizontalScrollBar();
            bar->setValue(bar->value() - 320);
        }
    });

    auto* scroll_right = new QToolButton(page);
    scroll_right->setObjectName(QStringLiteral("LichiiShelfNav"));
    scroll_right->setText(QStringLiteral("▶"));
    scroll_right->setToolTip(tr("Scroll Right"));
    scroll_right->setFixedSize(36, 36);
    scroll_right->setCursor(Qt::PointingHandCursor);
    connect(scroll_right, &QToolButton::clicked, this, [this] {
        if (scroll_area) {
            auto* bar = scroll_area->horizontalScrollBar();
            bar->setValue(bar->value() + 320);
        }
    });

    shelf_header->addWidget(scroll_left);
    shelf_header->addWidget(scroll_right);
    layout->addLayout(shelf_header);

    scroll_area = new QScrollArea(page);
    scroll_area->setObjectName(QStringLiteral("LichiiScrollArea"));
    scroll_area->setFrameShape(QFrame::NoFrame);
    scroll_area->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll_area->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll_area->setWidgetResizable(true);
    scroll_area->setFixedHeight(TileSizeActive + 16);
    scroll_area->viewport()->setAutoFillBackground(false);
    scroll_area->viewport()->setAttribute(Qt::WA_TranslucentBackground);

    row_box = new QWidget(scroll_area);
    row_box->setObjectName(QStringLiteral("LichiiRowBox"));
    row_box->setAutoFillBackground(false);
    row = new QHBoxLayout(row_box);
    row->setContentsMargins(4, 6, 16, 6);
    row->setSpacing(12);
    row->setAlignment(Qt::AlignLeft | Qt::AlignTop);
    scroll_area->setWidget(row_box);

    // Kinetic touch gestures
    QScroller::grabGesture(scroll_area->viewport(), QScroller::LeftMouseButtonGesture);
    if (auto* scroller = QScroller::scroller(scroll_area->viewport())) {
        QScrollerProperties props = scroller->scrollerProperties();
        props.setScrollMetric(QScrollerProperties::OvershootDragDistanceFactor, 0.2);
        props.setScrollMetric(QScrollerProperties::OvershootScrollDistanceFactor, 0.2);
        props.setScrollMetric(QScrollerProperties::DecelerationFactor, 0.15);
        scroller->setScrollerProperties(props);
    }
    layout->addWidget(scroll_area);

    selected_tile_label = new QLabel(page);
    selected_tile_label->setObjectName(QStringLiteral("LichiiSelectedTileTitle"));
    selected_tile_label->setContentsMargins(6, 2, 0, 0);
    layout->addWidget(selected_tile_label);
    layout->addSpacing(8);

    // 3. Lower Area: PS5-style Hero Showcase (Badges, Big Title, Subtitle, Play, Options, Cover Art)
    auto* hero = new QHBoxLayout;
    hero->setSpacing(36);
    hero->setContentsMargins(0, 0, 0, 12);

    auto* side = new QVBoxLayout;
    side->setSpacing(8);
    side->addStretch(1);

    badges = new QLabel;
    badges->setTextFormat(Qt::RichText);
    side->addWidget(badges);

    title = new QLabel;
    title->setObjectName(QStringLiteral("LichiiHeroTitle"));
    title->setWordWrap(true);
    title->setMaximumWidth(780);
    auto* title_shadow = new QGraphicsDropShadowEffect(title);
    title_shadow->setBlurRadius(20);
    title_shadow->setOffset(0, 2);
    title_shadow->setColor(QColor(0, 0, 0, 200));
    title->setGraphicsEffect(title_shadow);
    side->addWidget(title);

    subtitle = new QLabel;
    subtitle->setObjectName(QStringLiteral("LichiiHeroSubtitle"));
    auto* sub_shadow = new QGraphicsDropShadowEffect(subtitle);
    sub_shadow->setBlurRadius(12);
    sub_shadow->setOffset(0, 1);
    sub_shadow->setColor(QColor(0, 0, 0, 180));
    subtitle->setGraphicsEffect(sub_shadow);
    side->addWidget(subtitle);
    side->addSpacing(14);

    auto* hero_actions = new QHBoxLayout;
    hero_actions->setSpacing(12);

    play = new QPushButton;
    play->setObjectName(QStringLiteral("LichiiPlay"));
    play->setCursor(Qt::PointingHandCursor);
    play->setFocusPolicy(Qt::StrongFocus);
    play->setMinimumHeight(52);
    play->setMinimumWidth(210);
    play->setIconSize(QSize(20, 20));
    play->installEventFilter(this);
    connect(play, &QPushButton::clicked, this, [this] {
        if (hooks.emulation_running && hooks.emulation_running()) {
            CloseInGameOverlay();
            return;
        }
        if (hero_path.isEmpty()) {
            hooks.add_folder();
        } else {
            hooks.play(hero_path, hero_id);
        }
    });
    hero_actions->addWidget(play);

    resume_hero_btn = new QPushButton(Icon(QStringLiteral("play"), 20), tr("✕  RESUME GAME"), page);
    resume_hero_btn->setObjectName(QStringLiteral("LichiiResumeHeroBtn"));
    resume_hero_btn->setCursor(Qt::PointingHandCursor);
    resume_hero_btn->setFocusPolicy(Qt::StrongFocus);
    resume_hero_btn->setMinimumHeight(52);
    resume_hero_btn->setMinimumWidth(180);
    resume_hero_btn->setIconSize(QSize(20, 20));
    resume_hero_btn->installEventFilter(this);
    resume_hero_btn->hide();
    connect(resume_hero_btn, &QPushButton::clicked, this, &Home::CloseInGameOverlay);
    hero_actions->addWidget(resume_hero_btn);

    options_btn = new QPushButton(QStringLiteral("•••"), page);
    options_btn->setObjectName(QStringLiteral("LichiiHeroOptions"));
    options_btn->setToolTip(tr("Options (X)"));
    options_btn->setCursor(Qt::PointingHandCursor);
    options_btn->setFocusPolicy(Qt::StrongFocus);
    options_btn->setFixedSize(52, 52);
    options_btn->installEventFilter(this);
    connect(options_btn, &QPushButton::clicked, this, [this] {
        ShowGameContextMenu();
    });
    hero_actions->addWidget(options_btn);

    hero_actions->addStretch(1);
    side->addLayout(hero_actions);

    hero->addLayout(side, 1);

    cover = new QLabel;
    cover->setObjectName(QStringLiteral("LichiiCover"));
    cover->setFixedSize(CoverWidth, CoverHeight);
    auto* cover_shadow = new QGraphicsDropShadowEffect(cover);
    cover_shadow->setBlurRadius(32);
    cover_shadow->setOffset(0, 10);
    cover_shadow->setColor(QColor(0, 0, 0, 195));
    cover->setGraphicsEffect(cover_shadow);
    hero->addWidget(cover, 0, Qt::AlignBottom | Qt::AlignRight);

    layout->addLayout(hero, 1);
    layout->addSpacing(8);

    // 4. Bottom: Controller & Touch Legend
    layout->addWidget(MakeControllerGuide());
    return page;
}

void Home::SelectGame(int idx, QToolButton* button) {
    if (idx < 0 || idx >= static_cast<int>(current_games.size())) {
        return;
    }
    const auto& game = current_games[idx];
    hero_path = game.path;
    hero_id = game.program_id;
    if (auto* backdrop = dynamic_cast<HeroBackdropWidget*>(page)) {
        QPixmap hero_art = LocalBackdrop(game.path);
        if (hero_art.isNull()) {
            hero_art = LoadCachedAutoBackdrop(game.program_id, game.title);
        }
        if (hero_art.isNull()) {
            QueueBackdropFetch(game.path, game.title, game.program_id);
            if (!game.icon.isNull() && !IsBlank(game.icon)) {
                hero_art = game.icon;
            } else {
                hero_art = GenerateStyledCover(game.title, game.program_id, 512, 512, 0);
            }
        }
        backdrop->SetBackdrop(hero_art);
    }
    if (cover) {
        cover->setPixmap(GetOrGenerateCover(game, CoverWidth, CoverHeight, 18));
        cover->show();
    }
    if (selected_tile_label) {
        selected_tile_label->setText(game.title);
    }
    if (title) {
        title->setText(game.title);
    }
    if (subtitle) {
        subtitle->setText(game.program_id == OcarinaOfTime
            ? tr("Enhanced 60 FPS • Clang Optimized • Handheld Ready")
            : tr("Nintendo Switch • Touch & Controller Supported"));
    }
    if (badges) {
        const QString badge_oot = (game.program_id == OcarinaOfTime)
            ? QStringLiteral("<span style=\"background: rgba(34, 197, 94, 0.24); border: 1.5px solid #22c55e; border-radius: 6px; padding: 4px 10px; color: #4ade80; font-weight: 700; font-size: 11px; letter-spacing: 0.5px;\">60 FPS ENHANCED</span> ")
            : QStringLiteral("");
        badges->setText(QStringLiteral(
            "%1<span style=\"background: rgba(15, 16, 22, 0.72); border: 1px solid rgba(255, 255, 255, 0.16); border-radius: 6px; padding: 4px 10px; color: #e2e8f0; font-weight: 600; font-size: 11px;\">SWITCH</span> "
            "<span style=\"background: rgba(15, 16, 22, 0.72); border: 1px solid rgba(255, 255, 255, 0.16); border-radius: 6px; padding: 4px 10px; color: #e2e8f0; font-weight: 600; font-size: 11px;\">HANDHELD OPTIMIZED</span>"
        ).arg(badge_oot));
    }
    if (play) {
        const bool in_game = hooks.emulation_running && hooks.emulation_running();
        play->setText(in_game ? tr("▶   RESUME GAME") : tr("▶   PLAY GAME"));
        play->setIcon(Glyph(QStringLiteral("play"), 0x021208, 20));
    }
    if (options_btn) {
        options_btn->show();
    }
    for (size_t b = 0; b < tile_buttons.size(); ++b) {
        auto* btn = tile_buttons[b];
        const bool active = (static_cast<int>(b) == idx);
        const int target_size = active ? TileSizeActive : TileSizeSmall;
        const int target_icon = active ? TileIconActive : TileIconSmall;
        if (btn->width() != target_size) {
            btn->setFixedSize(target_size, target_size);
            btn->setIconSize(QSize(target_icon, target_icon));
        }
        if (btn->property("active").toBool() != active) {
            btn->setProperty("active", active);
            btn->style()->unpolish(btn);
            btn->style()->polish(btn);
        }
    }
    if (scroll_area && button) {
        scroll_area->ensureWidgetVisible(button, 160, 0);
    }
}

void Home::Refresh() {
    const std::vector<Game> games = CollectGames(hooks.model, window->windowIcon().pixmap(256));
    current_games = games;

    int default_idx = -1;
    for (size_t i = 0; i < games.size(); ++i) {
        if (!hero_path.isEmpty() && games[i].path == hero_path) {
            default_idx = static_cast<int>(i);
            break;
        }
    }
    if (default_idx < 0) {
        for (size_t i = 0; i < games.size(); ++i) {
            if (games[i].program_id == OcarinaOfTime) {
                default_idx = static_cast<int>(i);
                break;
            }
        }
    }
    if (default_idx < 0 && !games.empty()) {
        default_idx = 0;
    }

    if (shelf_label) {
        shelf_label->setText(tr("ALL GAMES (%1)").arg(games.size()));
    }

    // Clear old shelf cards
    tile_buttons.clear();
    while (QLayoutItem* item = row->takeAt(0)) {
        if (QWidget* widget = item->widget()) {
            widget->hide();
            widget->deleteLater();
        }
        delete item;
    }

    const auto make_tile = [this](const QIcon& icon, const QString& tip, bool is_active,
                                  bool is_action = false) {
        auto* button = new QToolButton(row_box);
        button->setObjectName(QStringLiteral("LichiiTile"));
        button->setToolButtonStyle(Qt::ToolButtonIconOnly);
        button->setIcon(icon);
        const int sz = is_active ? TileSizeActive : TileSizeSmall;
        const int ic = is_active ? TileIconActive : TileIconSmall;
        button->setIconSize(QSize(ic, ic));
        button->setFixedSize(sz, sz);
        button->setCursor(Qt::PointingHandCursor);
        button->setFocusPolicy(Qt::StrongFocus);
        button->installEventFilter(this);
        button->setToolTip(tip);
        row->addWidget(button, 0, Qt::AlignTop);
        if (!is_action) {
            tile_buttons.push_back(button);
        }
        return button;
    };

    // Render every game in library as a PS5-style square cover tile (high-res 128px icon so
    // scaling up when active stays razor sharp)
    for (size_t i = 0; i < games.size(); ++i) {
        const Game& game = games[i];
        const bool is_active = (static_cast<int>(i) == default_idx);
        QPixmap card_pixmap = GetOrGenerateCover(game, TileIconActive, TileIconActive, 16);
        QToolButton* button = make_tile(QIcon(card_pixmap), game.title, is_active, false);
        button->setProperty("active", is_active);
        button->style()->unpolish(button);
        button->style()->polish(button);

        connect(button, &QToolButton::clicked, this, [this, i, button] {
            SelectGame(static_cast<int>(i), button);
            button->setFocus(Qt::TabFocusReason);
        });
    }

    // Add folder card (matching PS5 "Game Library / Add" square tile at end of shelf)
    QToolButton* add_card = make_tile(Icon(QStringLiteral("plus"), 36), tr("Add Game Folder"), false, true);
    add_card->setIconSize(QSize(36, 36));
    connect(add_card, &QToolButton::clicked, this, [this] { hooks.add_folder(); });

    if (default_idx >= 0 && default_idx < static_cast<int>(games.size())) {
        SelectGame(default_idx, tile_buttons.empty() ? nullptr : tile_buttons[default_idx]);
    } else {
        hero_path.clear();
        hero_id = 0;
        if (auto* backdrop = dynamic_cast<HeroBackdropWidget*>(page)) {
            backdrop->ClearBackdrop();
        }
        if (cover) cover->hide();
        if (selected_tile_label) selected_tile_label->setText(QString{});
        if (badges) badges->setText(QString{});
        if (title) title->setText(tr("Welcome to Dekubi Ally"));
        if (subtitle) subtitle->setText(tr("Add a folder containing your Switch game dumps to begin."));
        if (play) {
            play->setText(tr("+   ADD GAME FOLDER"));
            play->setIcon(Glyph(QStringLiteral("plus"), 0x021208, 20));
        }
        if (options_btn) options_btn->hide();
    }

    QueueAutoIconFetches();
}

void Home::QueueAutoIconFetches() {
    if (auto_icon_running) {
        return;
    }
    struct FetchJob {
        QString path;
        QString title;
        u64 program_id;
    };
    std::vector<FetchJob> jobs;
    for (const auto& game : current_games) {
        if (!game.missing_icon || game.path.isEmpty()) {
            continue;
        }
        if (auto_icon_attempted.contains(game.path)) {
            continue;
        }
        auto_icon_attempted.insert(game.path);
        jobs.push_back(FetchJob{game.path, game.title, game.program_id});
    }
    if (jobs.empty()) {
        return;
    }

    auto_icon_running = true;
    auto cancel = auto_icon_cancel;
    (void)QtConcurrent::run([this, jobs = std::move(jobs), cancel = std::move(cancel)]() {
        for (const auto& job : jobs) {
            if (cancel->load()) {
                break;
            }
            const std::vector<u8> png = IconSearch::FetchSilent(job.title, job.program_id, *cancel);
            if (cancel->load()) {
                break;
            }
            if (!png.empty()) {
                const QByteArray bytes(reinterpret_cast<const char*>(png.data()),
                                       static_cast<qsizetype>(png.size()));
                SaveCachedAutoIcon(job.program_id, job.title, bytes);
                LOG_INFO(Frontend, "Auto-fetched icon for '{}' ({:016X}, {} bytes)",
                         job.title.toStdString(), job.program_id, png.size());
                QMetaObject::invokeMethod(
                    this,
                    [this, path = job.path, pid = job.program_id, bytes] {
                        ApplyFetchedIcon(path, pid, bytes);
                    },
                    Qt::QueuedConnection);
            }
        }
        if (!cancel->load()) {
            QMetaObject::invokeMethod(
                this,
                [this] {
                    auto_icon_running = false;
                    QueueAutoIconFetches();
                },
                Qt::QueuedConnection);
        }
    });
}

void Home::ApplyFetchedIcon(const QString& game_path, u64 program_id, const QByteArray& png_bytes) {
    QPixmap pixmap;
    if (!pixmap.loadFromData(png_bytes) || IsBlank(pixmap)) {
        return;
    }

    // Update Library list model silently so the Library view also displays the fetched icon.
    if (hooks.model) {
        const QSignalBlocker blocker(hooks.model);
        const auto update_item = [&](QStandardItem* item) {
            if (!item || item->data(GameListItem::TypeRole).toInt() !=
                             static_cast<int>(GameListItemType::Game)) {
                return;
            }
            if (item->data(GameListItemPath::FullPathRole).toString() == game_path) {
                item->setData(png_bytes, GameListItemPath::IconDataRole);
                item->setData(pixmap.scaled(64, 64, Qt::KeepAspectRatio, Qt::SmoothTransformation),
                              Qt::DecorationRole);
            }
        };
        for (int r = 0; r < hooks.model->rowCount(); ++r) {
            QStandardItem* top = hooks.model->item(r);
            if (!top) {
                continue;
            }
            if (top->hasChildren()) {
                for (int c = 0; c < top->rowCount(); ++c) {
                    update_item(top->child(c));
                }
            } else {
                update_item(top);
            }
        }
    }

    // Update Home carousel tile, floating cover card, and full-bleed hero backdrop live.
    for (size_t i = 0; i < current_games.size(); ++i) {
        if (current_games[i].path != game_path) {
            continue;
        }
        current_games[i].icon = pixmap;
        current_games[i].missing_icon = false;
        if (i < tile_buttons.size() && tile_buttons[i]) {
            QPixmap card_pixmap = GetOrGenerateCover(current_games[i], TileIconActive,
                                                     TileIconActive, 16);
            tile_buttons[i]->setIcon(QIcon(card_pixmap));
        }
        if (game_path == hero_path || (program_id != 0 && program_id == hero_id && hero_path == game_path)) {
            if (cover) {
                cover->setPixmap(GetOrGenerateCover(current_games[i], CoverWidth, CoverHeight, 18));
                cover->show();
            }
            if (auto* backdrop = dynamic_cast<HeroBackdropWidget*>(page)) {
                QPixmap hero_art = LocalBackdrop(game_path);
                if (hero_art.isNull()) {
                    hero_art = LoadCachedAutoBackdrop(current_games[i].program_id,
                                                      current_games[i].title);
                }
                if (hero_art.isNull()) {
                    hero_art = pixmap;
                }
                backdrop->SetBackdrop(hero_art);
            }
        }
        break;
    }
}

void Home::QueueBackdropFetch(const QString& game_path, const QString& game_title, u64 program_id) {
    if (game_path.isEmpty() || auto_backdrop_attempted.contains(game_path)) {
        return;
    }
    auto_backdrop_attempted.insert(game_path);
    auto cancel = auto_icon_cancel;
    (void)QtConcurrent::run([this, game_path, game_title, program_id, cancel = std::move(cancel)]() {
        if (cancel->load()) {
            return;
        }
        const std::vector<u8> raw =
            IconSearch::FetchBackdropSilent(game_title, program_id, *cancel);
        if (cancel->load() || raw.empty()) {
            return;
        }
        const QByteArray bytes(reinterpret_cast<const char*>(raw.data()),
                               static_cast<qsizetype>(raw.size()));
        SaveCachedAutoBackdrop(program_id, game_title, bytes);
        LOG_INFO(Frontend, "Auto-fetched high-res hero backdrop for '{}' ({:016X}, {} bytes)",
                 game_title.toStdString(), program_id, raw.size());
        QMetaObject::invokeMethod(
            this,
            [this, game_path, bytes] {
                if (game_path != hero_path) {
                    return;
                }
                QPixmap pixmap;
                if (pixmap.loadFromData(bytes) && pixmap.width() >= 720) {
                    if (auto* backdrop = dynamic_cast<HeroBackdropWidget*>(page)) {
                        backdrop->SetBackdrop(pixmap);
                    }
                }
            },
            Qt::QueuedConnection);
    });
}

void Home::ShowHome() {
    list_mode = false;
    game_list->hide();
    placeholder->hide();
    if (library_resume_banner) {
        library_resume_banner->hide();
    }
    const bool in_game = hooks.emulation_running && hooks.emulation_running();
    if (resume_top_btn) {
        resume_top_btn->setVisible(in_game);
    }
    if (resume_hero_btn) {
        resume_hero_btn->setVisible(in_game);
    }
    if (in_game && play) {
        play->setText(tr("▶   RESUME GAME"));
    }
    SetRailExpanded(true, true);
    page->show();
    if (home_button) home_button->setChecked(true);
    if (list_button) list_button->setChecked(false);
    Refresh();
    if (in_game && resume_hero_btn && resume_hero_btn->isVisible()) {
        resume_hero_btn->setFocus();
    } else {
        for (auto* btn : tile_buttons) {
            if (btn->property("active").toBool()) {
                btn->setFocus();
                break;
            }
        }
    }
}

void Home::ShowList() {
    list_mode = true;
    page->hide();
    const bool in_game = hooks.emulation_running && hooks.emulation_running();
    if (library_resume_banner) {
        library_resume_banner->setVisible(in_game);
    }
    SetRailExpanded(true, true);
    if (home_button) home_button->setChecked(false);
    if (list_button) list_button->setChecked(true);
    if (hooks.game_list_empty && hooks.game_list_empty()) {
        placeholder->show();
    } else {
        game_list->show();
        if (in_game && library_resume_btn) {
            library_resume_btn->setFocus();
        } else {
            game_list->setFocus();
        }
    }
}

void Home::Restore() {
    if (hooks.emulation_running && hooks.emulation_running()) {
        return;
    }
    if (list_mode) {
        ShowList();
    } else {
        ShowHome();
    }
}

bool Home::IsFullscreen() const {
    if (in_fullscreen) {
        return true;
    }
    if (hooks.is_fullscreen && hooks.is_fullscreen()) {
        return true;
    }
    if (window && (window->isFullScreen() || (window->windowState() & Qt::WindowFullScreen))) {
        return true;
    }
    return false;
}

void Home::UpdateEdgeTogglePosition() {
    if (!edge_toggle_btn || !window) {
        return;
    }
    // In Fullscreen mode: NEVER show edge toggle button!
    if (IsFullscreen()) {
        edge_toggle_btn->hide();
        return;
    }
    const int x = (rail && rail->isVisible() && rail_expanded) ? rail->width() : 0;
    const int btn_w = 16;
    const int btn_h = 46;
    const int y = std::max(20, (window->height() - btn_h) / 2);
    edge_toggle_btn->setGeometry(x, y, btn_w, btn_h);
    edge_toggle_btn->setText(rail_expanded ? QStringLiteral("<") : QStringLiteral(">"));
    edge_toggle_btn->setToolTip(rail_expanded ? tr("Collapse Sidebar") : tr("Expand Sidebar"));
    edge_toggle_btn->raise();
    edge_toggle_btn->show();
}

void Home::OnFullscreenChanged(bool is_fullscreen) {
    in_fullscreen = is_fullscreen;
    if (is_fullscreen) {
        if (edge_toggle_btn) {
            edge_toggle_btn->hide();
        }
        if (hooks.emulation_running && hooks.emulation_running()) {
            if (page->isVisible() || game_list->isVisible()) {
                CloseInGameOverlay();
            } else if (rail_expanded) {
                SetRailExpanded(false, false);
            }
        }
    } else {
        UpdateEdgeTogglePosition();
    }
}

void Home::OnEmulationStarting() {
    page->hide();
    game_list->hide();
    placeholder->hide();
    if (library_resume_banner) {
        library_resume_banner->hide();
    }
    if (home_button) home_button->setChecked(false);
    if (list_button) list_button->setChecked(false);
    SetRailExpanded(false, false);
    UpdateEdgeTogglePosition();
}

void Home::OnEmulationStopping() {
    if (library_resume_banner) {
        library_resume_banner->hide();
    }
    if (resume_top_btn) {
        resume_top_btn->hide();
    }
    if (resume_hero_btn) {
        resume_hero_btn->hide();
    }
    SetRailExpanded(true, true);
    ShowHome();
    UpdateEdgeTogglePosition();
}

void Home::CloseInGameOverlay() {
    page->hide();
    game_list->hide();
    placeholder->hide();
    if (library_resume_banner) {
        library_resume_banner->hide();
    }
    if (resume_top_btn) {
        resume_top_btn->hide();
    }
    if (resume_hero_btn) {
        resume_hero_btn->hide();
    }
    if (home_button) home_button->setChecked(false);
    if (list_button) list_button->setChecked(false);
    SetRailExpanded(false, true);
    if (hooks.return_to_game) {
        hooks.return_to_game();
    }
}

void Home::SetRailExpanded(bool expanded, bool animated) {
    if (rail_anim) {
        rail_anim->stop();
    }
    rail_expanded = expanded;
    const int target_width = expanded ? 84 : 0;
    if (edge_toggle_btn) {
        edge_toggle_btn->setText(expanded ? QStringLiteral("<") : QStringLiteral(">"));
        edge_toggle_btn->setToolTip(expanded ? tr("Collapse Sidebar") : tr("Expand Sidebar"));
    }
    if (!animated) {
        rail->setFixedWidth(target_width);
        rail->setVisible(expanded);
        UpdateEdgeTogglePosition();
        return;
    }
    rail->setMinimumWidth(0);
    rail->show();
    if (!rail_anim) {
        rail_anim = new QPropertyAnimation(rail, "maximumWidth", this);
        rail_anim->setEasingCurve(QEasingCurve::OutCubic);
        connect(rail_anim, &QPropertyAnimation::finished, this, [this] {
            if (!rail_expanded) {
                rail->hide();
                rail->setFixedWidth(0);
            } else {
                rail->setFixedWidth(84);
            }
            UpdateEdgeTogglePosition();
        });
        connect(rail_anim, &QPropertyAnimation::valueChanged, this, [this] {
            UpdateEdgeTogglePosition();
        });
    }
    rail_anim->setDuration(expanded ? 200 : 170);
    rail_anim->setStartValue(rail->width());
    rail_anim->setEndValue(target_width);
    rail_anim->start();
}

void Home::ToggleRail() {
    if (rail_expanded && hooks.emulation_running && hooks.emulation_running() &&
        (page->isVisible() || game_list->isVisible())) {
        CloseInGameOverlay();
        return;
    }
    SetRailExpanded(!rail_expanded, true);
}

bool Home::HandleKeyPress(QKeyEvent* key_event) {
    const int key = key_event->key();

    if (hooks.emulation_running && hooks.emulation_running() &&
        (page->isVisible() || game_list->isVisible())) {
        if (key == Qt::Key_Escape || key == Qt::Key_B) {
            CloseInGameOverlay();
            return true;
        }
    }

    if (key == Qt::Key_Escape) {
        if (list_mode) {
            ShowHome();
            return true;
        }
    }

    if (key == Qt::Key_Menu) {
        ShowGameContextMenu();
        return true;
    }

    if (key == Qt::Key_F2) {
        ShowSavesWindow(window, hooks.emulation_running);
        return true;
    }

    // Bumpers (LB / RB) switch cards by 4
    if (key == Qt::Key_PageUp || key == Qt::Key_PageDown) {
        if (!tile_buttons.empty() && scroll_area) {
            int current_idx = 0;
            for (size_t i = 0; i < tile_buttons.size(); ++i) {
                if (tile_buttons[i]->hasFocus() || tile_buttons[i]->property("active").toBool()) {
                    current_idx = static_cast<int>(i);
                    break;
                }
            }
            const int step = (key == Qt::Key_PageDown) ? 4 : -4;
            const int new_idx = std::clamp(current_idx + step, 0, static_cast<int>(tile_buttons.size()) - 1);
            tile_buttons[new_idx]->setFocus(Qt::TabFocusReason);
            SelectGame(new_idx, tile_buttons[new_idx]);
            return true;
        }
    }

    QWidget* focused = QApplication::focusWidget();

    // Check if focused is in the rail
    int rail_idx = -1;
    for (size_t i = 0; i < rail_buttons.size(); ++i) {
        if (rail_buttons[i] == focused) {
            rail_idx = static_cast<int>(i);
            break;
        }
    }

    if (rail_idx >= 0) {
        if (key == Qt::Key_Up) {
            const int new_idx = (rail_idx > 0) ? (rail_idx - 1) : static_cast<int>(rail_buttons.size() - 1);
            rail_buttons[new_idx]->setFocus(Qt::TabFocusReason);
            return true;
        }
        if (key == Qt::Key_Down) {
            const int new_idx = (rail_idx + 1 < static_cast<int>(rail_buttons.size())) ? (rail_idx + 1) : 0;
            rail_buttons[new_idx]->setFocus(Qt::TabFocusReason);
            return true;
        }
        if (key == Qt::Key_Return || key == Qt::Key_Enter || key == Qt::Key_Space) {
            rail_buttons[rail_idx]->click();
            return true;
        }
        if (key == Qt::Key_Right) {
            if (list_mode && game_list && game_list->isVisible()) {
                game_list->setFocus(Qt::TabFocusReason);
                return true;
            }
            for (size_t i = 0; i < tile_buttons.size(); ++i) {
                if (tile_buttons[i]->property("active").toBool()) {
                    tile_buttons[i]->setFocus(Qt::TabFocusReason);
                    SelectGame(static_cast<int>(i), tile_buttons[i]);
                    return true;
                }
            }
            if (!tile_buttons.empty()) {
                tile_buttons[0]->setFocus(Qt::TabFocusReason);
                SelectGame(0, tile_buttons[0]);
                return true;
            }
            if (play && play->isVisible()) {
                play->setFocus(Qt::TabFocusReason);
                return true;
            }
        }
        return false;
    }

    int tile_idx = -1;
    for (size_t i = 0; i < tile_buttons.size(); ++i) {
        if (tile_buttons[i] == focused) {
            tile_idx = static_cast<int>(i);
            break;
        }
    }

    if (key == Qt::Key_Left) {
        if (list_mode) {
            if (list_button) {
                list_button->setFocus(Qt::TabFocusReason);
                return true;
            }
        }
        if (tile_idx > 0) {
            auto* target = tile_buttons[tile_idx - 1];
            target->setFocus(Qt::TabFocusReason);
            SelectGame(tile_idx - 1, target);
            return true;
        } else if (tile_idx == 0) {
            if (home_button) {
                home_button->setFocus(Qt::TabFocusReason);
            }
            return true;
        } else if (focused == options_btn) {
            if (play) play->setFocus(Qt::TabFocusReason);
            return true;
        } else if (focused == play) {
            if (home_button) {
                home_button->setFocus(Qt::TabFocusReason);
            }
            return true;
        }
    }

    if (key == Qt::Key_Right) {
        if (focused == play) {
            if (options_btn && options_btn->isVisible()) {
                options_btn->setFocus(Qt::TabFocusReason);
                return true;
            }
        } else if (tile_idx >= 0 && tile_idx + 1 < static_cast<int>(tile_buttons.size())) {
            auto* target = tile_buttons[tile_idx + 1];
            target->setFocus(Qt::TabFocusReason);
            SelectGame(tile_idx + 1, target);
            return true;
        }
    }

    if (key == Qt::Key_Up) {
        if (focused == play || focused == options_btn) {
            for (size_t i = 0; i < tile_buttons.size(); ++i) {
                if (tile_buttons[i]->property("active").toBool()) {
                    tile_buttons[i]->setFocus(Qt::TabFocusReason);
                    if (scroll_area) {
                        scroll_area->ensureWidgetVisible(tile_buttons[i], 140, 0);
                    }
                    return true;
                }
            }
            if (!tile_buttons.empty()) {
                tile_buttons[0]->setFocus(Qt::TabFocusReason);
                return true;
            }
        } else if (tile_idx >= 0) {
            if (saves_btn) {
                saves_btn->setFocus(Qt::TabFocusReason);
                return true;
            }
        }
    }

    if (key == Qt::Key_Down) {
        if (tile_idx >= 0) {
            if (play && play->isVisible()) {
                play->setFocus(Qt::TabFocusReason);
                return true;
            }
        } else if (focused == saves_btn) {
            for (size_t i = 0; i < tile_buttons.size(); ++i) {
                if (tile_buttons[i]->property("active").toBool()) {
                    tile_buttons[i]->setFocus(Qt::TabFocusReason);
                    return true;
                }
            }
            if (!tile_buttons.empty()) {
                tile_buttons[0]->setFocus(Qt::TabFocusReason);
                return true;
            }
        }
    }

    if (key == Qt::Key_Return || key == Qt::Key_Enter || key == Qt::Key_Space) {
        if (focused == play) {
            const qint64 now = QDateTime::currentMSecsSinceEpoch();
            if (now - last_tile_nav_ms < 350) {
                // Ignore accidental double-click / joystick spam immediately after selecting a tile
                return true;
            }
            if (hooks.emulation_running && hooks.emulation_running()) {
                CloseInGameOverlay();
                return true;
            }
            if (hero_path.isEmpty()) {
                hooks.add_folder();
            } else {
                hooks.play(hero_path, hero_id);
            }
            return true;
        }
        if (focused == options_btn) {
            ShowGameContextMenu();
            return true;
        }
        if (tile_idx >= 0) {
            last_tile_nav_ms = QDateTime::currentMSecsSinceEpoch();
            if (play && play->isVisible()) {
                play->setFocus(Qt::TabFocusReason);
                return true;
            }
        }
        if (auto* btn = qobject_cast<QAbstractButton*>(focused)) {
            btn->click();
            return true;
        }
    }

    return false;
}

bool Home::eventFilter(QObject* watched, QEvent* event) {
    if (event->type() == QEvent::KeyPress) {
        auto* key_event = static_cast<QKeyEvent*>(event);
        if (HandleKeyPress(key_event)) {
            return true;
        }
    }

    if (event->type() == QEvent::MouseButtonDblClick) {
        for (size_t i = 0; i < tile_buttons.size(); ++i) {
            if (tile_buttons[i] == watched) {
                SelectGame(static_cast<int>(i), tile_buttons[i]);
                return true; // Absorb double-click so it never accidentally launches a game
            }
        }
    }

    if (watched == window) {
        if (event->type() == QEvent::Resize || event->type() == QEvent::WindowStateChange) {
            UpdateEdgeTogglePosition();
        }
    }

    if (event->type() == QEvent::Show && (watched == game_list || watched == placeholder)) {
        if (!hooks.emulation_running || !hooks.emulation_running()) {
            QTimer::singleShot(0, this, &Home::Restore);
        }
    }
    return QObject::eventFilter(watched, event);
}

} // namespace LichiiUi
