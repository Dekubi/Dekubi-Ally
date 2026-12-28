# Dekubi Ally v2.0.8

Less GPU memory on handhelds, and easier PS5-style screens.

### 🧊 Less GPU memory on handhelds (ROG Ally, Steam Deck, Legion Go)
- Some players saw the game freeze for 6–18 seconds (and rarely for good) when Ocarina of Time loaded a new area. The cause: GPU memory grew from 0.5 to 6 GB in about 25 seconds, the handheld's shared RAM filled up, and every new texture then took up to 1.4 seconds to make.
- Dekubi now packs the GPU's buffers tighter on handhelds (smaller memory blocks, best-fit placement) and cleans up old textures more efficiently, which saves memory without deleting textures the game still uses. This uses Fritchii's memory packing for small graphics cards (by Fritz), now also on handhelds.
- Desktop PCs are unchanged.

### 🎮 PS5-style screens
- **Close** (top right) and **Back** buttons on Settings, Help and Menu for touch and mouse; B / Escape still work.
- Help and Menu have a **Close** row you can reach with the D-pad, and **Enter** works on every row.
- The screens **scale with the window**, so they fit smaller screens like the ROG Ally at 1080p / 150%.
- **Linux:** the screens open inside Dekubi's main window, so they show up correctly under Wayland (Bazzite, SteamOS).
- SCSKiller is no longer listed in the Help and Tools menus (it runs by itself).

### Known issue
- This should make the freezes rarer, but it may not fix them fully yet. If you still see long freezes, please share your log.

## Downloads
| File | For |
|---|---|
| `Dekubi_Ally_v2.0.8_Windows_x64.zip` | Windows 10/11 (x64). Needs the Microsoft Visual C++ Redistributable (x64). |
| `Dekubi_Ally-v2.0.8-linux-x86_64.AppImage` | Linux x86_64. Updates itself. |
| `Dekubi_Ally-v2.0.8-linux-x86_64.tar.gz` | Linux x86_64, as a plain folder (updated by hand). |

The download packages contain no shader caches and no user data.

**Auto-update:** Dekubi 2.0.7 and earlier versions back to 1.1.5 offer this update by themselves.
