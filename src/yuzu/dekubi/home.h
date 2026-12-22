// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <atomic>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <vector>
#include <QWidget>
#include "common/common_types.h"

class QBoxLayout;
class QHBoxLayout;
class QKeyEvent;
class QLabel;
class QMainWindow;
class QMenu;
class QPushButton;
class QPropertyAnimation;
class QScrollArea;
class QStandardItemModel;
class QTimer;
class QToolButton;

namespace LichiiUi {

struct HomeGame {
    QString title;
    QString path;
    u64 program_id = 0;
    QPixmap icon;
    bool missing_icon = false;
};

/// What the home screen asks the main window to do.
struct HomeHooks {
    std::function<void(const QString& path, u64 program_id)> play;
    std::function<void()> add_folder;
    std::function<void()> open_settings;
    std::function<void()> open_scskiller;
    std::function<void(u64 program_id, const std::string& path)> game_settings;
    std::function<void(u64 program_id)> delete_shader_cache; ///< after a confirmation
    /// Fills a menu with the game list's own right-click entries for the game (mod folders,
    /// dumps, Remove, Verify Integrity, Configure Game...).
    std::function<void(QMenu& menu, u64 program_id, const std::string& path)> game_menu;
    std::function<bool()> game_list_empty;
    std::function<bool()> single_window;
    std::function<bool()> emulation_running;
    std::function<bool()> is_fullscreen;
    std::function<void()> return_to_game;
    QStandardItemModel* model = nullptr;
    QMenu* help_menu = nullptr;
    QList<QMenu*> classic_menus; ///< File, Game, View, Tools, Help behind the rail's menu button
};

/// The Dekubi console/handheld main screen: optimized for touchscreens, controllers (ROG Ally,
/// Steam Deck, Legion Go, Gamepads), and large displays. Features rich cover art, kinetic touch
/// scrolling, prominent action buttons, and gamepad navigation.
class Home : public QObject {
    Q_OBJECT
public:
    Home(QMainWindow* window, QBoxLayout* central, QWidget* game_list, QWidget* placeholder,
         HomeHooks hooks);
    ~Home() override;

    /// A game is starting in the main window: the render view takes the space.
    void OnEmulationStarting();

    /// Emulation has stopped: restore home and sidebar.
    void OnEmulationStopping();

    /// Close in-game Home or Library overlay and return 100% focus to running game.
    void CloseInGameOverlay();

    /// Expand or collapse sidebar with optional smooth slide animation.
    void SetRailExpanded(bool expanded, bool animated = true);

    /// Toggle sidebar between collapsed and expanded.
    void ToggleRail();

    /// Notify fullscreen state changes so edge handle / overlays can immediately hide.
    void OnFullscreenChanged(bool is_fullscreen);

    /// Reposition or hide/show edge toggle overlay handle.
    void UpdateEdgeTogglePosition();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void ShowHome();
    void ShowList();
    void Restore();
    void Refresh();
    void ShowGameContextMenu();
    bool HandleKeyPress(QKeyEvent* key_event);
    void SelectGame(int index, QToolButton* button = nullptr);
    void QueueAutoIconFetches();
    void ApplyFetchedIcon(const QString& game_path, u64 program_id, const QByteArray& png_bytes);
    void QueueBackdropFetch(const QString& game_path, const QString& game_title, u64 program_id);
    bool IsFullscreen() const;

    QWidget* MakeRail();
    QWidget* MakePage();
    QWidget* MakeControllerGuide();
    QToolButton* RailButton(const QString& icon, const QString& text, const QString& tip);

    QMainWindow* window;
    QWidget* game_list;
    QWidget* placeholder;
    HomeHooks hooks;

    QWidget* rail = nullptr;
    QWidget* page = nullptr;
    QToolButton* home_button = nullptr;
    QToolButton* list_button = nullptr;
    QToolButton* settings_rail_btn = nullptr;
    QToolButton* saves_rail_btn = nullptr;
    QToolButton* scskiller_rail_btn = nullptr;
    QToolButton* help_rail_btn = nullptr;
    QToolButton* menu_button = nullptr;

    QLabel* cover = nullptr;
    QLabel* badges = nullptr;
    QLabel* title = nullptr;
    QLabel* subtitle = nullptr;
    QPushButton* play = nullptr;
    QPushButton* options_btn = nullptr;
    QPushButton* saves_btn = nullptr;
    QPushButton* scskiller_btn = nullptr;
    QLabel* shelf_label = nullptr;
    QLabel* selected_tile_label = nullptr;
    QScrollArea* scroll_area = nullptr;
    QHBoxLayout* row = nullptr;
    QWidget* row_box = nullptr;
    QTimer* refresh_timer = nullptr;

    std::vector<QToolButton*> rail_buttons;
    std::vector<QToolButton*> tile_buttons;
    std::vector<HomeGame> current_games;

    QToolButton* edge_toggle_btn = nullptr;
    QToolButton* collapse_rail_btn = nullptr;
    QPushButton* resume_top_btn = nullptr;
    QPushButton* resume_hero_btn = nullptr;
    QWidget* library_resume_banner = nullptr;
    QPushButton* library_resume_btn = nullptr;

    bool rail_expanded = true;
    bool in_fullscreen = false;
    QPropertyAnimation* rail_anim = nullptr;
    qint64 last_tile_nav_ms = 0;

    bool list_mode = false;
    QString hero_path;
    u64 hero_id = 0;

    std::shared_ptr<std::atomic_bool> auto_icon_cancel{std::make_shared<std::atomic_bool>(false)};
    std::set<QString> auto_icon_attempted;
    std::set<QString> auto_backdrop_attempted;
    bool auto_icon_running = false;
};

} // namespace LichiiUi
