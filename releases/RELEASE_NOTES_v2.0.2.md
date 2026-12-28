# Dekubi Ally v2.0.2

A fix update for 2.0.1, mostly for Linux (ROG Ally with Bazzite, Steam Deck and other Linux PCs).

### 🐧 Linux fixes
- **Games crashing or freezing a few seconds after starting:** Dekubi's memory trimming could erase memory a game had just written. Ocarina of Time's worker threads stopped, and Final Fantasy Resonance froze. Fixed: trimming never erases memory now.
- **Less CPU and battery:** memory trimming used to take 8-13 seconds of a CPU core every 10-15 seconds. Now it takes a fraction of a second and runs less often.
- **No more memory growth on PCs without swap:** trimming no longer touches memory a game hasn't used.

These fixes apply to every game on Linux, Switch and Switch 2.

### Windows
No changes in behaviour from 2.0.1. Update if you like; nothing is required.

## Downloads
| File | For |
|---|---|
| `Dekubi_Ally_v2.0.2_Windows_x64.zip` | Windows 10/11 (x64). Needs the Microsoft Visual C++ Redistributable (x64). |
| `Dekubi_Ally-v2.0.2-linux-x86_64.AppImage` | Linux x86_64. Updates itself. |
| `Dekubi_Ally-v2.0.2-linux-x86_64.tar.gz` | Linux x86_64, as a plain folder (updated by hand). |

The download packages contain no shader caches and no user data.

**Auto-update:** Dekubi 2.0.1 and earlier versions back to 1.1.5 offer this update by themselves.
