# Dekubi Ally v2.0.6

A fix update for closing games.

### ⏹️ Faster closing (Windows and Linux)
- **No more 5-second wait when you stop a game:** Dekubi first asks the game to quit and then waits. Games that don't save on exit (like Ocarina of Time) never answer, so every stop waited 5 seconds for nothing. They now close after 1 second. Games that save on exit still get 5 seconds.

### 🐧 Linux: no more crash when closing Ocarina of Time
- **Closing OoT crashed Dekubi on Linux** (ROG Ally on Bazzite, Steam Deck, Linux PCs). A GPU work buffer could write a little past its end, which damaged memory; Linux noticed when Dekubi exited and stopped it. Fixed: the buffer always has room now.
- Because Dekubi now closes cleanly, the shader cache is saved properly: the "previous session ended without a clean stop" warning is gone, and fewer shaders have to compile again on the next start.

### Windows
- The faster closing above. Windows didn't crash from the buffer bug, but the fix applies there too.

## Downloads
| File | For |
|---|---|
| `Dekubi_Ally_v2.0.6_Windows_x64.zip` | Windows 10/11 (x64). Needs the Microsoft Visual C++ Redistributable (x64). |
| `Dekubi_Ally-v2.0.6-linux-x86_64.AppImage` | Linux x86_64. Updates itself. |
| `Dekubi_Ally-v2.0.6-linux-x86_64.tar.gz` | Linux x86_64, as a plain folder (updated by hand). |

The download packages contain no shader caches and no user data.

**Auto-update:** Dekubi 2.0.5 and earlier versions back to 1.1.5 offer this update by themselves.
