# Dekubi Ally v1.1.5

## Faster
- **Busy areas run faster.** In tests that alternated v1.1.4 and v1.1.5 at the same in-game time:
  - Kakariko Village went from 28.2 to 33.5 fps (+19%).
  - Castle Town went from about 30 to about 37 fps.
  - Kokiri Forest stayed about the same.
- **Less work per draw on the GPU thread.** Towns draw thousands of objects a frame, and each now costs less:
  - Empty draws are skipped.
  - Unneeded texture alias copies and geometry upload checks are left out.
  - OoT's per-object occlusion checks and vertex buffer changes no longer force extra setup.

  Ported from zortos293/Lichii #858, #1519, #1521 and #2037, plus Dekubi's own work for OoT.
- **Checked for accuracy.** The new draw path was compared with the full one on 438,917 draws, with no differences.

## Memory (Windows)
- **Segment Heap.** On Windows 10 (version 2004 or later) and Windows 11, Dekubi uses the newer Windows heap, which fragments memory less (Lichii #1242).
- **Gentler out-of-memory recovery.** When an upload buffer can't be made, Dekubi now waits for work already sent to the GPU and tries again, instead of flushing everything (Lichii #1997).

## Auto-update
- **Windows and Linux (AppImage):** v1.1.2 and later update to v1.1.5 by themselves.
- **v1.1.1 or older:** download this release once by hand.
- Your saves, settings and shaders are never touched by an update.

## Good to know
- No shaders, caches or settings are included in the download. Dekubi prepares its own shaders on your device.

## Downloads
| File | For |
|---|---|
| `Dekubi_Ally_v1.1.5_Windows_x64.zip` | Windows 10/11 (x64). Unzip anywhere you can write to. |
| `Dekubi_Ally-v1.1.5-linux-x86_64.AppImage` | Linux x86_64. Make it executable and run it; updates itself. |
| `Dekubi_Ally-v1.1.5-linux-x86_64.tar.gz` | Linux x86_64, plain binary. |
