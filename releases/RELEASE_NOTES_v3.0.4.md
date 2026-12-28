# Dekubi Ally v3.0.4

A quick patch so that a sudden close leaves a complete log, and so that shared logs fill the website.

### 📝 Logs survive a sudden close
- On the ROG Ally with Bazzite, Dekubi could close suddenly with no crash message, and the log stopped at its first few lines: the rest was still waiting in memory when the system ended the program.
- Dekubi now writes its log to disk every second, so even if the system kills it (for example when memory runs out), the log shows what happened up to the last second.
- If this happens to you, please share the log (Help → Export Log) so we can find the cause.

### 🌐 Shared logs fill the website
- When you agreed to the public summary, Dekubi now sends the run summary (game, GPU, FPS) together with the shared log, so your run appears on dekubi.github.io straight away.

### ℹ️ About "Cannot decrypt ... keys for gen 0x17+ required"
- These log errors mean the installed firmware is newer than your keys. They appear while a game starts, not while you play, and they do not slow the game down. Updating your keys to match the firmware removes them.

### ✅ Everything else stays
- Everything from 3.0.3: frames always presented on the GPU thread, less work for Ocarina of Time in busy scenes, clearer logs, the website and consent-gated log summaries.

### Credits
- Shader precompile recipe by Frizti (Fritchii), shipped with his permission. The recipe has its own license (`recipes/RECIPE-LICENSE.txt`); it is not part of Dekubi's GPL source.
- The shader precompile system itself is also Fritchii's work (by Frizti).
- Dekubi Ally is built on **Fritchii** by Frizti and uses features from **Lichii** by Zortos (such as the GPU watchdog), both with their permission. Thank you both! Help → About names them too.

### Known issues
- On the ROG Ally with Linux, Ocarina of Time can run at 10–12 FPS with long pauses; we are looking into it with the logs you share.
- Some handhelds may still see 6–18 second freezes when an area loads; please share your log if you do.
- Mario Kart 8 Deluxe can stay black and white after pausing until the next track.

## Downloads
| File | For |
|---|---|
| `Dekubi_Ally_v3.0.4_Windows_x64.zip` | Windows 10/11 (x64). Needs the Microsoft Visual C++ Redistributable (x64). |
| `Dekubi_Ally-v3.0.4-linux-x86_64.AppImage` | Linux x86_64. Updates itself. |
| `Dekubi_Ally-v3.0.4-linux-x86_64.tar.gz` | Linux x86_64, as a plain folder (updated by hand). |

The download packages contain no shader caches and no user data; the recipe is a list of which shaders to prepare, not the shaders themselves.

**Auto-update:** Dekubi 3.0.3 and earlier versions back to 1.1.5 offer this update by themselves.
