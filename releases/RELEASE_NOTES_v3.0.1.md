# Dekubi Ally v3.0.1

Log sharing for every game, and a Settings window that's easier on touch screens and controllers.

### 📨 Log sharing for every game
- Log sharing now covers **every game**, not only Ocarina of Time.
- Dekubi **asks you once more** (also if you said yes before): "When you stop a game or it hits an error, may Dekubi send its log and a short system summary?" Nothing is sent without a yes.
- Until you answer, an earlier yes still covers **Ocarina of Time only**.
- The shared log names the game and includes that game's own settings. Your Windows user name and PC name are removed.

### 🎮 Settings on touch screens and controllers
- **Swipe to scroll** the options on a touch screen.
- With a controller, **Right / A** from the category list goes straight to the first option, and the page scrolls to follow the controller.

### ✅ Everything else stays
- The pop-up windows from 3.0.0 (Settings with tabs, Help and Menu pop-ups), Fritchii's Ocarina of Time shader recipe, the battery saver and less GPU memory on handhelds.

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
| `Dekubi_Ally_v3.0.1_Windows_x64.zip` | Windows 10/11 (x64). Needs the Microsoft Visual C++ Redistributable (x64). |
| `Dekubi_Ally-v3.0.1-linux-x86_64.AppImage` | Linux x86_64. Updates itself. |
| `Dekubi_Ally-v3.0.1-linux-x86_64.tar.gz` | Linux x86_64, as a plain folder (updated by hand). |

The download packages contain no shader caches and no user data; the recipe is a list of which shaders to prepare, not the shaders themselves.

**Auto-update:** Dekubi 3.0.0 and earlier versions back to 1.1.5 offer this update by themselves.