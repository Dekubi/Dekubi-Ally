# Dekubi Ally v2.0.5

A memory fix for handhelds, mostly the ROG Ally.

### 🎮 Handhelds (ROG Ally, Steam Deck, Legion Go)
- **No more out-of-memory closes on the ROG Ally:** on a handheld the GPU shares the RAM with the game. With "Aggressive" VRAM use Dekubi let the GPU take 6 GB of it, and together with the game that was more than the Ally has. On handhelds the GPU now gets at most 4 GB, whatever the VRAM setting says.
- **ROG Ally: smaller texture cache** (2 GB instead of 3 GB) and less spare GPU memory kept around. This is the setting that already fixed the out-of-memory errors on Windows.

### 🐧 Linux
- If you added `FRITCHII_HOST_ZSTD=0` to `nx2_switches.txt` while testing 2.0.3, Dekubi turns that line off by itself: the crash it worked around is fixed since 2.0.4, and games load faster without it.

### Windows
- The ROG Ally memory changes above. No other changes.

## Downloads
| File | For |
|---|---|
| `Dekubi_Ally_v2.0.5_Windows_x64.zip` | Windows 10/11 (x64). Needs the Microsoft Visual C++ Redistributable (x64). |
| `Dekubi_Ally-v2.0.5-linux-x86_64.AppImage` | Linux x86_64. Updates itself. |
| `Dekubi_Ally-v2.0.5-linux-x86_64.tar.gz` | Linux x86_64, as a plain folder (updated by hand). |

The download packages contain no shader caches and no user data.

**Auto-update:** Dekubi 2.0.4 and earlier versions back to 1.1.5 offer this update by themselves.
