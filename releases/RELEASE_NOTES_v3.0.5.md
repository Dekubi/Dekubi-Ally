# Dekubi Ally v3.0.5

Stability, idle memory trimming, low-commit VRAM protection, and crash-logging fixes based on v3.0.4 handheld and desktop logs.

### 🛠️ Idle Memory Trimming Fix (Linux / ROG Ally / Steam Deck)
- Fixed a bug where `TrimZeroPages` on Linux (`MADV_PAGEOUT`) kept re-scanning the exact same resident zero pages every 5 seconds while a game sat idle/AFK instead of backing off to 5 minutes.
- `TrimZeroPages` now only counts successful `MADV_PAGEOUT` calls and backs off exponentially whenever resident memory does not actually drop.

### 🧠 Better Low-Memory Protection (8 GB GPUs & 16 GB PCs)
- Fixed a blind spot in `HostCriticalMemory` where non-texture VRAM usage inflated the texture cache's host-commit limit, letting 8 GB GPUs (e.g. RX 580) run out of device memory (`VK_ERROR_OUT_OF_DEVICE_MEMORY`) when Windows commit dropped below 1 GiB.
- The texture cache now scales its critical threshold against its own usage and allows shrinking to 1.5 GiB under < 1 GiB host commit pressure so textures evict before allocations fail.

### 📝 Crash, Pause & Log Cleanup
- Expanded the Linux/FreeBSD POSIX signal handler to log `SIGBUS`, `SIGABRT`, `SIGILL`, and `SIGFPE` (in addition to `SIGSEGV`) with module + offset (`dladdr`) and flush logs immediately before exit.
- Logged emulation pause/resume transitions so AFK/auto-pause states are distinguishable from freezes in logs.
- Silenced harmless `texture format=0 components={0 0 0 0}` `<Critical>` log spam seen in *Pokémon Legends Z-A* and *Pokémon Legends: Arceus*, avoiding unnecessary synchronous log flushes on the GPU thread.

### Credits
- Shader precompile recipe by Frizti (Fritchii), shipped with his permission. The recipe has its own license (`recipes/RECIPE-LICENSE.txt`); it is not part of Dekubi's GPL source.
- The shader precompile system itself is also Fritchii's work (by Frizti).
- Dekubi Ally is built on **Fritchii** by Frizti and uses features from **Lichii** by Zortos (such as the GPU watchdog), both with their permission. Thank you both! Help → About names them too.

## Downloads
| File | For |
|---|---|
| `Dekubi_Ally_v3.0.5_Windows_x64.zip` | Windows 10/11 (x64). Needs the Microsoft Visual C++ Redistributable (x64). |
| `Dekubi_Ally-v3.0.5-linux-x86_64.AppImage` | Linux x86_64. Updates itself. |
| `Dekubi_Ally-v3.0.5-linux-x86_64.tar.gz` | Linux x86_64, as a plain folder (updated by hand). |

The download packages contain no shader caches and no user data; the recipe is a list of which shaders to prepare, not the shaders themselves.

**Auto-update:** Dekubi 3.0.4 and earlier versions back to 1.1.5 offer this update by themselves.
