# Dekubi Ally v3.0.6

Picture, shader and logging fixes found in v3.0.4 and v3.0.5 logs.

### 🖼️ Sharper picture with the Auto window filter
- With the window filter on **Auto**, the small image that is captured for the system menus and the game window overwrote each other's filter choice every frame. The window then used the softer Area filter where FSR 1 was meant to run.
- The window now makes its own choice, so FSR 1 runs as intended. It costs a little more than Area (about 0.3 ms per frame at 1440p on an RTX 5060, and about 150 MB of video memory); you can still pick another filter in the settings.

### ⚡ Faster shader building
- Shader translation (the step before the graphics driver compiles a shader) takes 11 to 23% less time in the six games tested with large shader sets. The output was identical for about 26,000 shaders from those games.
- This does not change the time the graphics driver itself needs.
- The prepared shaders from 3.0.5 stay valid: this update does not start the preparation again.

### 📝 Smaller logs
- The filter bug wrote two lines per frame, enough to reach the 100 MiB log limit in about an hour and lose the rest of the session. Repeated polygon and tessellation warnings are now written once.
- Debugger output is only sent when a debugger is attached.

### Known issues
- On some AMD handhelds, the first compile of a large compute shader can still pause a game for several seconds.

### Credits
- Shader precompile recipe by Frizti (Fritchii), shipped with his permission. The recipe has its own license (`recipes/RECIPE-LICENSE.txt`); it is not part of Dekubi's GPL source.
- The shader precompile system itself is also Fritchii's work (by Frizti).
- Dekubi Ally is built on **Fritchii** by Frizti and uses features from **Lichii** by Zortos (such as the GPU watchdog), both with their permission. Thank you both! Help → About names them too.

## Downloads
| File | For |
|---|---|
| `Dekubi_Ally_v3.0.6_Windows_x64.zip` | Windows 10/11 (x64). Needs the Microsoft Visual C++ Redistributable (x64). |
| `Dekubi_Ally-v3.0.6-linux-x86_64.AppImage` | Linux x86_64. Updates itself. |
| `Dekubi_Ally-v3.0.6-linux-x86_64.tar.gz` | Linux x86_64, as a plain folder (updated by hand). |

The download packages contain no shader caches and no user data; the recipe is a list of which shaders to prepare, not the shaders themselves.

**Auto-update:** Dekubi 3.0.5 and earlier versions back to 1.1.5 offer this update by themselves.
