# Dekubi Ally v3.0.2

Less work for Ocarina of Time in busy scenes, logs that show real errors, and a website.

### ⚡ Ocarina of Time: less CPU and upload work
- Some of OoT's GPU buffers reach past memory that holds anything (about 2 MB at a time). Dekubi used to fill that with zeros on the CPU and copy it to the GPU; now the GPU zeroes it itself. The result on screen is the same, with less CPU and upload work in busy scenes.
- If anything looks wrong, set `FRITCHII_UNMAPPED_UPLOAD_SPLIT=0` to go back to the old way.

### 🧾 Logs that show real errors
- Dekubi's own hang reports and self-checks are now warnings, so the errors left in a log are real problems. That makes fixing each game's errors much faster. Nothing changes in play.

### 🌐 Website and log sharing
- New website: **dekubi.github.io**, with compatibility reports, releases and live reports from shared logs (handhelds, desktops and laptops).
- The log-sharing question now also says that an anonymous performance summary (game, GPU, FPS) may appear on the website. Only players who say yes to that question get a public summary. Earlier answers stay private and are not asked again.

### ✅ Everything else stays
- Everything from 3.0.1: logs for every game, the pop-up Settings window with touch and controller support, Fritchii's shader recipe, the battery saver.

### Credits
- Shader precompile recipe by Frizti (Fritchii), shipped with his permission. The recipe has its own license (`recipes/RECIPE-LICENSE.txt`); it is not part of Dekubi's GPL source.
- The shader precompile system itself is also Fritchii's work (by Frizti).
- Dekubi Ally is built on **Fritchii** by Frizti and uses features from **Lichii** by Zortos (such as the GPU watchdog), both with their permission. Thank you both! Help → About now names them too.

### Known issues
- Some handhelds may still see 6–18 second freezes when an area loads; please share your log if you do.
- Mario Kart 8 Deluxe can stay black and white after pausing until the next track.

## Downloads
| File | For |
|---|---|
| `Dekubi_Ally_v3.0.2_Windows_x64.zip` | Windows 10/11 (x64). Needs the Microsoft Visual C++ Redistributable (x64). |
| `Dekubi_Ally-v3.0.2-linux-x86_64.AppImage` | Linux x86_64. Updates itself. |
| `Dekubi_Ally-v3.0.2-linux-x86_64.tar.gz` | Linux x86_64, as a plain folder (updated by hand). |

The download packages contain no shader caches and no user data; the recipe is a list of which shaders to prepare, not the shaders themselves.

**Auto-update:** Dekubi 3.0.1 and earlier versions back to 1.1.5 offer this update by themselves.