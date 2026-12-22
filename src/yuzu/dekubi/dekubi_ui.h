// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <functional>
#include <string>
#include <utility>
#include <vector>
#include <QPixmap>
#include <QList>
#include <QString>
#include <QStringList>

class QAction;
class QDialog;
class QIcon;
class QMainWindow;
class QPushButton;
class QWidget;

namespace Ui {
class MainWindow;
}

// The Dekubi look ("Graphite"): dark, one violet accent, Inter, a home screen for Ocarina of
// Time and plain menus. Everything here is switched on only for Dekubi builds, so a Dekubi build
// keeps the upstream UI and merges from Dekubi stay clean. Shared files only call in here.
namespace LichiiUi {

/// Dekubi builds (g_build_name "Dekubi"). Dekubi_CLASSIC_UI=1 shows the upstream UI.
[[nodiscard]] bool Enabled();

/// Fusion style, the Graphite palette, Inter and the stylesheet. Does nothing (and returns false)
/// when the Dekubi UI is off.
bool ApplyTheme();

/// Settings the Dekubi settings pages leave out (frame generation and its dev options).
[[nodiscard]] bool HidesSetting(const std::string& label);

/// A bundled line icon (dekubi/icons/<name>.svg): grey, and violet when checked.
[[nodiscard]] QIcon Icon(const QString& name, int px = 22);
/// The same icon in one fixed colour (e.g. the dark play glyph on the violet button).
[[nodiscard]] QIcon Glyph(const QString& name, unsigned rgb, int px);

struct MenuHooks {
    std::function<void()> export_log;
    std::function<void()> whats_new;
    std::function<void()> delete_shader_cache; ///< OoT's, after a confirmation
    std::function<void()> switches;            ///< live switches editor
};
/// Plain names and Dekubi's grouping for the classic menus (File, Game, View, Tools, Help).
void RestructureMenus(Ui::MainWindow& ui, QMainWindow& window, const MenuHooks& hooks);

struct GraphicsHooks {
    std::function<void()> refresh;          ///< after a change: update the status bar state
    std::function<bool()> renderer_locked;  ///< the renderer can't change while a game runs
    std::function<void()> open_settings;
    std::function<void()> open_effects;     ///< empty without ReShade-style effects
};
/// The status bar's one "Graphics" button: renderer, accuracy, filter, anti-aliasing, effects.
[[nodiscard]] QPushButton* MakeGraphicsButton(QWidget* parent, GraphicsHooks hooks);

/// A settings page as the settings dialog shows it: inside a scroll area in Dekubi builds, so
/// the window keeps a normal size with the larger type; the page itself otherwise.
[[nodiscard]] QWidget* SettingsPage(QWidget* page);
/// PS5-style settings (2.0.7): a category with several pages gets a sub-section list
/// (LichiiSubList) next to the selected page; built once per key, owned by `owner`.
[[nodiscard]] QWidget* SettingsCategory(QWidget* owner, const QString& key,
                                        const QList<QWidget*>& pages);
/// PS5-style rows and green focus glow for the Settings dialog.
[[nodiscard]] QString SettingsStyle(const QWidget* reference);
/// PS5-style screen (2.0.7): the dialog loses its own frame and covers the inside of its parent's
/// main window, following it when that window moves, resizes, maximises or goes full screen.
void ShowInsideMainWindow(QDialog* dialog);
/// PS5 screens are part of the main window (a child widget) instead of a frameless window over
/// it: always on Linux (Wayland can't place windows), on Windows only with DEKUBI_EMBED_SCREENS=1.
[[nodiscard]] bool EmbedScreens();
/// PS5-style menu screen (2.0.7) inside the main window, built from existing QActions: rows for
/// the actions, sub-menus open their own screen; B goes back, then closes. A chosen action runs
/// after the screen closes (it may open a dialog of its own).
void ShowMenuScreen(QWidget* parent, const QString& title, const QList<QAction*>& actions);

/// Loading screen bar in the Graphite colours.
[[nodiscard]] const char* LoadingBarStyle();

/// The Dekubi Discord server and the owner's donation page, opened in the browser.
inline constexpr const char* DiscordInvite = "https://discord.gg/Xp5AnuaG8C";
inline constexpr const char* DonateLink = "https://www.paypal.com/paypalme/dekubi";
void OpenDiscord();
void OpenDonate();
/// Help > Copy Data from Eden or Dekubi (v5.8.1): asks, then restarts into the import.
void CopyDataFromOldFolder(QMainWindow& window);

/// Settings backups in config/backups/<yyyy-MM-dd HHmmss>: qt-config.ini, frizti.ini and the
/// per-game configs (custom/). Copies the current ones and keeps the newest 10; returns the
/// folder, empty when nothing could be saved.
QString BackupSettings();
/// The backups, newest first: {folder, label like "9 Nov 2026, 21:14"}.
[[nodiscard]] std::vector<std::pair<QString, QString>> SettingsBackups();
/// Puts a backup's files in place of the current ones (custom/ replaced as a whole).
bool RestoreSettingsFiles(const QString& backup);
/// The backup the settings dialog asked to restore; the main window reads and clears it.
[[nodiscard]] QString& PendingSettingsRestore();

/// Ocarina of Time's game-specific settings (Configure Game): the setting names whose value
/// beats the global one, read from config/custom/0400486024DEC000.ini.
[[nodiscard]] QStringList OcarinaGameOverrides();
/// Puts all of them back on the global settings (use_global=true in that file).
bool ClearOcarinaGameOverrides();

/// Procedural console-grade cover art generator for games without an embedded icon.
[[nodiscard]] QPixmap GenerateStyledCover(const QString& title, unsigned long long program_id, int width, int height, int radius = 16);

} // namespace LichiiUi



