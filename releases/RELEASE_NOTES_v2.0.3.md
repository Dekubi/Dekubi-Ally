# Dekubi Ally v2.0.3

A fix update for 2.0.2.

### 🎮 Mod Menu (Ocarina of Time)
- **Cheats did nothing although the F2 menu opened:** the menu's game patch is listed in Add-Ons, and unticking it (for example with "Disable All") switched the cheats off silently. The patch is now always on and is no longer listed in Add-Ons. It does nothing until you tick a cheat.
- If your game version can't use the cheats, the menu now says so and greys them out.

### 🐧 Linux
- **Fewer hitches from memory trimming:** with a lot of memory in use (Ocarina of Time at 4-5 GB), a trim pass read memory nonstop for up to a second. It now pauses briefly between pieces, so it competes less with the GPU on handhelds.
- **Better crash reports:** if Dekubi crashes, the log now names the place in Dekubi's code where it happened, so it can be found and fixed.

### Windows
- Mod Menu fix above. No other changes in behaviour.

**Tip for ROG Ally (Windows):** with 12 GB game memory, set the Windows page file to *System managed* (Settings → System → About → Advanced system settings → Performance → Advanced → Virtual memory). A page file that is too small can make long sessions run out of memory.

## Downloads
| File | For |
|---|---|
| `Dekubi_Ally_v2.0.3_Windows_x64.zip` | Windows 10/11 (x64). Needs the Microsoft Visual C++ Redistributable (x64). |
| `Dekubi_Ally-v2.0.3-linux-x86_64.AppImage` | Linux x86_64. Updates itself. |
| `Dekubi_Ally-v2.0.3-linux-x86_64.tar.gz` | Linux x86_64, as a plain folder (updated by hand). |

The download packages contain no shader caches and no user data.

**Auto-update:** Dekubi 2.0.2 and earlier versions back to 1.1.5 offer this update by themselves.
