# Dekubi Ally v3.0.3

A fix for games that play videos: frames are now always presented on the GPU thread.

### 🛡️ Safer video and frame presenting
- In games that play videos, such as Ocarina of Time's title screen, the video decoder could present a frame at the same moment as the GPU thread. Both then wrote GPU commands at once, which could corrupt them or crash the game.
- Frames are now always presented on the GPU thread.
- Found by analysing real logs (Gemini) after 3.0.2.

### ✅ Everything else stays
- Everything from 3.0.2: less work for Ocarina of Time in busy scenes, clearer logs, the website and consent-gated log summaries.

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
| `Dekubi_Ally_v3.0.3_Windows_x64.zip` | Windows 10/11 (x64). Needs the Microsoft Visual C++ Redistributable (x64). |
| `Dekubi_Ally-v3.0.3-linux-x86_64.AppImage` | Linux x86_64. Updates itself. |
| `Dekubi_Ally-v3.0.3-linux-x86_64.tar.gz` | Linux x86_64, as a plain folder (updated by hand). |

The download packages contain no shader caches and no user data; the recipe is a list of which shaders to prepare, not the shaders themselves.

**Auto-update:** Dekubi 3.0.2 and earlier versions back to 1.1.5 offer this update by themselves.