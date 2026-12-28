# Dekubi Ally v2.0.9

Ocarina of Time's shaders prepared ahead of time (Windows).

### ⚡ Shader precompile recipe for Ocarina of Time
- Dekubi now ships with **Fritchii's shader precompile recipe** for Ocarina of Time (v131072). With it, about **120,000 shaders and pipelines** (116,351 graphics, 4,085 compute) are prepared in the background from your own game files, so effects no longer stutter the first time they appear.
- The **first start** after installing takes a while to prepare them (longer on handhelds); later starts reuse what was prepared, until a GPU driver update.
- Nothing to set up: the recipe is in the `recipes` folder next to Dekubi and is used automatically.
- **Which PCs use it:** Windows with NVIDIA, AMD (including the ROG Ally on Windows) or Intel graphics. On Linux (Bazzite, SteamOS, Steam Deck) the Mesa drivers keep no pipeline cache of their own, so the recipe is skipped there, as in Fritchii.
- On handhelds and low-spec PCs the preparation runs gently beside the game (half the threads, and it pauses after a slow frame), so the first start may take longer but plays smoother.

### Credits
- Shader precompile recipe by Frizti (Fritchii), shipped with his permission. The recipe has its own license (`recipes/RECIPE-LICENSE.txt`); it is not part of Dekubi's GPL source.
- The shader precompile system itself is also Fritchii's work (by Frizti).
- Dekubi Ally is built on **Fritchii** by Frizti and uses features from **Lichii** by Zortos (such as the GPU watchdog), both with their permission. Thank you both! Help → About now names them too.

### Also in this build
- Everything from 2.0.8: less GPU memory used on handhelds, and Close / Back buttons on the PS5-style screens.

### Known issues
- Some players still see 6–18 second freezes on handhelds when an area loads; please share your log if you do.
- Mario Kart 8 Deluxe can stay black and white after pausing until the next track. It is being looked at.

## Downloads
| File | For |
|---|---|
| `Dekubi_Ally_v2.0.9_Windows_x64.zip` | Windows 10/11 (x64). Needs the Microsoft Visual C++ Redistributable (x64). |
| `Dekubi_Ally-v2.0.9-linux-x86_64.AppImage` | Linux x86_64. Updates itself. |
| `Dekubi_Ally-v2.0.9-linux-x86_64.tar.gz` | Linux x86_64, as a plain folder (updated by hand). |

The download packages contain no shader caches and no user data; the recipe is a list of which shaders to prepare, not the shaders themselves.

**Auto-update:** Dekubi 2.0.8 and earlier versions back to 1.1.5 offer this update by themselves.
