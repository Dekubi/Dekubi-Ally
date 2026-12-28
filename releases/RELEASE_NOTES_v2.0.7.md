# Dekubi Ally v2.0.7

PS5-style menus, a battery saver for handhelds, and a GPU safety net.

### 🎮 PS5-style Settings
- **Settings is now a screen inside Dekubi**, like on the PS5: a list of categories with icons, then the category's sections on the left and its options on the right. No more separate window or tabs that resize.
- Works the same with a **controller** (A / → opens, B / ← goes back, LB / RB switch sections), **touch** (tap and swipe) and **mouse and keyboard**. The selected row glows green.
- **Saves, Help and Menu** open inside Dekubi too, as the same kind of screen (also from the bar at the top while you play).
- Only Dekubi's main window has minimize / maximize / close; F11 makes the whole window full screen.

### 🔋 Battery saver (ROG Ally, Steam Deck, Legion Go and other handhelds)
- When you unplug, Ocarina of Time switches to **30 FPS** to save battery, and goes back to your mode when you plug in. You can still pick any mode while on battery, or turn the battery saver off in Settings.

### 🛡️ GPU watchdog (handhelds)
- If the GPU stops responding, Dekubi now closes after 45 seconds with a log line, instead of locking up the device until a hard reboot. Ported from Lichii, with thanks to Zortos.

### ⚡ SCSKiller works on its own
- SCSKiller no longer has a button: everything runs automatically when a game starts (bigger NVIDIA shader cache, AMD pipeline cache, re-warming after a driver update, and keeping Windows Disk Cleanup away from the shader caches when Dekubi is allowed to).

### Credits
- GPU thread pinning, JIT block chaining and the shared JIT cache are Fritchii's work (by Fritz); the settings note and earlier notes now say so.

### Known issue
- Some players see the game freeze for 6–18 seconds now and then (and rarely for good). It is being investigated for the next update.

## Downloads
| File | For |
|---|---|
| `Dekubi_Ally_v2.0.7_Windows_x64.zip` | Windows 10/11 (x64). Needs the Microsoft Visual C++ Redistributable (x64). |
| `Dekubi_Ally-v2.0.7-linux-x86_64.AppImage` | Linux x86_64. Updates itself. |
| `Dekubi_Ally-v2.0.7-linux-x86_64.tar.gz` | Linux x86_64, as a plain folder (updated by hand). |

The download packages contain no shader caches and no user data.

**Auto-update:** Dekubi 2.0.6 and earlier versions back to 1.1.5 offer this update by themselves.
