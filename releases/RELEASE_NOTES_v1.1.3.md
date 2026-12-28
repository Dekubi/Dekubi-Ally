# Dekubi Ally v1.1.3

## Fixed
- **Blue blocks in the water (Zora River and other water).** Stair-stepped dark blue blocks appeared in the water wherever Link, Navi, an enemy or a glowing rupee was in or near it. Ocarina of Time reads each light's shadow map from a light table, and Dekubi gave it an empty texture, so every light tile turned dark. Dekubi now binds the real shadow maps (a port of zortos293/Lichii #1485, from #354 by jpkto).
- **ROG Ally freezing and crashing on the way to Hyrule Field.** On the Ally, which shares its 16 GB between the system and the GPU, the texture cache could fill all the memory, then freeze and crash (worse with CPU/GPU boost on). The Ally now keeps the texture cache at 3 GB and low-end PCs (8 GB RAM or 4 GB VRAM) at 2.5 GB; bigger PCs are unchanged.
- **First start offering to import Dekubi's own folder.** On a fresh install (Linux especially), Dekubi offered its own data folder as an "old yuzu profile" and could close with "Dekubi startup stopped".

## Improved
- **Logs after a freeze.** The log is saved at least once a second, so a frozen or crashed Dekubi leaves a usable log for bug reports.
- **Log export** names the right program (`dekubi.exe`) when it warns that another copy is still running.

## Auto-update
- **Windows:** Dekubi checks this releases page at start (and from Help > Check for Updates), downloads the new zip, checks its SHA-256, replaces only its own files and restarts. Your saves, settings and shaders are never touched. Help > Roll Back to the Previous Version brings the old version back.
- **Linux (AppImage):** the AppImage now updates itself the same way. The tar.gz is still updated by hand.

## Good to know
- **Shaders are prepared once more** on the first start of v1.1.3: the prepared-shader format changed with the water fix. The shader preparation screen shows the progress; it only happens once.
- No shaders, caches or settings are included in the download. Dekubi prepares its own shaders on your device.

## Downloads
| File | For |
|---|---|
| `Dekubi_Ally_v1.1.3_Windows_x64.zip` | Windows 10/11 (x64). Unzip anywhere you can write to. |
| `Dekubi_Ally-v1.1.3-linux-x86_64.AppImage` | Linux x86_64. Make it executable and run it; updates itself. |
| `Dekubi_Ally-v1.1.3-linux-x86_64.tar.gz` | Linux x86_64, plain binary. |
