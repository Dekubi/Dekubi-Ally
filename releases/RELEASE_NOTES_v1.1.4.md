# Dekubi Ally v1.1.4

## New
- **Mod menu for Ocarina of Time.** Press **F2** in game, or click **Mods** in the status bar, to open or close it. The game keeps running and keeps the focus.
  - **Invincibility.** Link takes no damage; enemies still do, and hearts still refill.
  - **Infinite items.** Rupees, Deku Seeds, Deku Sticks, Deku Nuts, bombs and arrows stay full, up to your wallet, bag or quiver size. Bombchus stay at 50 and Magic Beans at 10.
  - **Fullscreen.** The menu opens over the game without leaving fullscreen.
  - **Your save.** Each toggle changes only your current game. Turn it off and things go back to normal.
  - **Game version.** It works on OoT 1.1.1 with "Mod Menu (built-in)" on in Add-Ons, which is the default.

## Fixed
- **ROG Ally crash with a small VRAM setting.** A render target that got no memory is now left out instead of crashing (zortos293/Lichii #1766).
- **Running out of video memory on 8 GB AMD cards.** AMD drivers may now use more memory than the card reports (Lichii #1335).
- **Castle Town device loss at 1.5x/2x resolution on AMD.** Images are no longer scaled past what the GPU supports (Lichii #1890).

## Improved
- **Faster with High GPU accuracy.** Dekubi's second GPU thread now runs with OoT's default High accuracy too, and buffers that haven't changed are no longer checked again on every draw.
- **Fewer out-of-memory crashes on 8 GB PCs and 4 GB cards.** When memory runs short, Dekubi frees idle upload buffers and tries again, and big texture uploads go in smaller pieces.
- **No freeze at Zora River** while a compute shader rebuilt.
- **Kakariko Village about 9% faster at night.** OoT checks which objects are hidden about 38,000 times a second; those checks no longer make the GPU threads wait for each other.
- **Lighter screen clears.** Clearing one render target no longer marks every bound target as changed.
- **Fewer stutters while shaders build** (from Frizti/Fritchii PRs #72 and #62):
  - In Hyrule Field and on the first hit on a new enemy, the game no longer waits for each new shader.
  - A draw waiting for a shader that no background worker has started now builds that shader itself.
  - Waits for shaders are capped at 16 ms, then retried next frame.

## Auto-update
- **Windows and Linux (AppImage):** v1.1.2 and v1.1.3 update to v1.1.4 by themselves.
- **v1.1.1 or older:** download this release once by hand.
- Your saves, settings and shaders are never touched by an update.

## Good to know
- No shaders, caches or settings are included in the download. Dekubi prepares its own shaders on your device.

## Downloads
| File | For |
|---|---|
| `Dekubi_Ally_v1.1.4_Windows_x64.zip` | Windows 10/11 (x64). Unzip anywhere you can write to. |
| `Dekubi_Ally-v1.1.4-linux-x86_64.AppImage` | Linux x86_64. Make it executable and run it; updates itself. |
| `Dekubi_Ally-v1.1.4-linux-x86_64.tar.gz` | Linux x86_64, plain binary. |
