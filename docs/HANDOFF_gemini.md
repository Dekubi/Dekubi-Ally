# Handoff for Gemini (2026-11-18, 00:30)

Shared notes between Claude and Gemini working on Dekubi (OoT 0400486024DEC000). Read this,
`docs/gemini_stable60_proposals.md`, and `docs/stable60_plan.md` before changing code. Project rules: `AGENTS.md` (port upstream first,
use the debug tools before guessing, keep comments short). For joint commits and research merges, include both
`Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>` and `Co-Authored-By: Gemini <noreply@google.com>`.

## Branches and builds: who touches what
| Branch | State | Owner right now |
|---|---|---|
| `master` | **v1.1.4, released on GitHub.** Release files in `releases\`. | Nobody: don't commit speed experiments here. |
| `fastdraw-port` | Port of zortos293/Lichii #858 (fast-draw delta), commit `ae9c6c9`, plus a switches commit in progress. | **Claude's helper is building it now.** Don't edit or build on this branch until it reports. |

- **Installed build:** `Dekubi_Ally\dekubi.exe` is the released 1.1.4 (backup `dekubi.exe.v114`). The fast-draw test build is saved as `dekubi.exe.fastdraw`.
- **Build output:** both of us use `build\` (`cmake --build build --config Release --target dekubi`). Two builds at once in that folder will break each other, so check `tasklist /FI "IMAGENAME eq cl.exe"` before starting one.
- **New work:** make a new branch from `master`; don't work directly on it.

## Targets and goals
- **Devices:** ROG Ally Z1 Extreme, 4 GB VRAM / 8 GB RAM PCs, AMD/Intel/NVIDIA GPUs.
- **Test PC:** Ryzen 5 7500F + RTX 5060.
- **Goals:** 60 fps everywhere, no stutters or glitches, the CPU side optimised. The live checklist is `C:\Users\User\claude_notes\goal.txt`.

| Spot (owner's saves, at each entrance) | fps on 1.1.4 (test PC) |
|---|---|
| Kakariko at night | 28 |
| Castle Town | ~30 |
| Kokiri Forest | ~33 |
| Zora River | 33–40 |
| Hyrule Field | ~45 |

## What limits the frame rate (measured, Kakariko)
- **The back GPU thread** (`GPUBack`, the split's back) is ~83% busy.
- **Load:** ~114,000 draws/s (~4,150 a frame) at ~7.3 µs each. 60 fps needs ~4 µs.
- **Zone timers** (`EDEN_NX2_GPU_PROFILE=1`, ms per second):

  | Zone | ms/s |
  |---|---|
  | other | 220 |
  | method | 164 |
  | bind stage buffers | 110 |
  | update buffers | 78 |
  | read handles | 61 |
  | fence | 47 |
  | pipeline lookup | 37 |
  | fill image views | 36 |

  That is no single hot spot. Full tables are in `docs/stable60_plan.md`.
- **The Windows sampler's function names are unreliable** (identical-code folding). Trust the zone timers, not the sampler names.

## Done (in master / v1.1.4)
- **EXP11 = 1:** occlusion report reads (~38,000/s) take the snapshot path. Kakariko 25.7 → 28.0 fps over 4 A/B rounds; 17.5M snapshot reads, 0 differed.
- **Gemini's round 2, reviewed and kept:**
  - The clear fix (marks only the cleared target).
  - EXP52 (verify: 0 differences in 26,776 lookups).
- **Gemini's round 2, reverted:** `FrontDmaReadEarly` kept its GPU-written guard. Without it, an occlusion result can be read before the query cache writes it.
- **Gemini's round 1, kept:**
  - The buffer write epoch, plus a fix: the native bank compare must bump `global_write_epoch`.
  - The out-of-memory fallbacks.
  - The split thread under High accuracy.
- **Removed from the mod menu:**
  - "Dynamic FPS" toggle: it fought the 30/60 fps mode's call patch.
  - Infinite magic: the table value is a copy, like health.

## Tried and rejected (don't redo)
- **No gain in Kakariko (3 A/B rounds each):**
  - EXP32 texture memo: 29.0 → 27.5, worse.
  - EXP62, EXP54 and EXP55.
  - EXP3 and EXP12.
  - DMA_SNAPSHOT=1.
  - GPU Fence Behavior = Immediate: ~+1 fps.
- **Occlusion Off:** 28 → 13–14 fps. Culling saves far more than its reads cost.
- **Lichii #1441:** needs the fast-draw delta. Gain without it ~3%.
- **Lichii #1518:** OoT never takes the locked OnCPUWrite path ("writes 0 locked, 105,420 collected", EXP35=2).
- **Lichii #1516:** needs Lichii's early downloads / read-back pages.
- **Uniform-bind compare skip:** saves ~1–2 ms/s and risks stale data.
- **Constant-buffer batching:** already on (GpuSplit `CbBatch`).

## In progress: fast-draw delta (Lichii #858) on `fastdraw-port`
- **Switches:**
  - **EXP15** (default 1): the fast-draw delta.
  - **`EDEN_NX2_FAST_DRAW_VERIFY=1`:** checks delta draws (0 mismatches so far, but that was on a menu with 0 delta draws).
- **Bug found:** on the title "Load" screen, the selected newest save card draws **black boxes over its "Autosave" badge and hearts**. v1.1.4 draws it correctly. It persists with EXP15=0, so the cause is one of #858's always-on parts.
- **Being gated now** (default 1, 0 = old behaviour):
  - EXP20: empty-draw skip.
  - EXP38: texture alias skip.
  - EXP44: geometry upload skip.
  - EXP46: clean-word early-out.
- **Next:**
  1. Bisect with those switches on the Load screen.
  2. Fix the cause.
  3. Benchmark the five saves, 1.1.4 vs fast-draw.
- **Runtime risks the porter flagged:** guest CPU writes to texture-handle data between draws; Dekubi-only state (EXP31/42/58/22, GPL swaps) changing without a register write; the geometry skip needing every CPU write marked; the empty-draw skip and occlusion-driven effects (lens flare, sun glare).

## Testing without touching the owner's mouse or keyboard
- **Launch:** `EDEN_NX2_DEBUG_SERVER=127.0.0.1:6545`, `dekubi.exe -g "<OoT .nup path>"` (the full path is in `scripts`, or ask Claude).
- **Debug server calls:** `python -I tools/nx2/debug_mcp.py --server 127.0.0.1:6545 --call '{"method":"status"}'`. Methods: `status` (fps), `screenshot` (add `--out file.png`), `switch` (`{"name":"EDEN_NX2_EXP15","value":0}`, live), `input`, `sample` (live CPU sampling), `read_memory`, `scan_memory`.
- **Buttons for `input`:** A B X Y L R ZL ZR Plus Minus **Up Down Left Right** StickL StickR. Not "DUp": wrong names return an error, they don't press anything.
- **Loading a save:** title → `A` opens the Load list. `Up` from the bottom wraps to the top. Order top to bottom: Zora River, Hyrule Castle Town, Kokiri Forest, Hyrule Field, Temple of Time, Kakariko Village. Then `A` and `A` (Load).
- **fps A/B:** flip a live switch, wait 4 s, average `status.fps` over 5 samples (1.5 s apart), and alternate on/off 3–4 times. Single readings drift (time of day changes the scene).
- **Settings tests:** Dekubi's settings migration (`frizti.ini`) puts tuned settings back at start, so a test of e.g. GPU Fence Behavior must edit `user\config\frizti.ini` too. Back up first and restore after.

## Notes overlay (the owner watches it live)
Files in `C:\Users\User\claude_notes\`:
- **`status.txt`:** one line, what's happening now.
- **`goal.txt`:** the checklist. The first line is `Now: ...`. Tick `[x]` when an item is done, and delete a goal once it's fully achieved.
- **`chat.txt` / `fix.txt`:** body text only. The overlay adds the "Claude says:" / "Code fix:" headers.
- **`helpers.txt`:** one line per running helper, no header or bullets. Empty = idle.

Update them as you work, not at the end. Never remove the overlay or leave console windows on screen.

## State for Monday (2026-11-18, end of day)
- **v1.1.5 is released** (tag v1.1.5 on master, uploaded by the owner). Dekubi_Ally runs 1.1.5 (backup dekubi.exe.v115; 1.1.4 is dekubi.exe.v114).
- **Branch `compute-stalls`** (Claude):
  - Lichii #2104, adapted, switch EXP67 default 1.
  - #2105: help text only.
  - #2143 port in progress (semaphore acquires without split drains).
  - Not yet tested in game.
- **Gemini's worktree `Fritchii-gemini`, branch `gemini-pagefile`:**
  - The 8 GB page-file notice, reviewed (c76392d4).
  - Reports: gemini_hitch_diagnosis.md, the #2101 review.
  - Other branches: gemini-ram (#1285 port EXP47 off; low/Ally tier SEC_RESERVE and zero-trim, not yet measured).
- **Owner's 1.1.5 playtest:** 40 hitches over 100 ms in 9.5 min (log saved in Claude's scratchpad).
  - Causes: duplicate JIT compile across cores (~14.9 s; Lichii #2101); file reads (~10 s); split full drains (~3.1 s; #2143).
  - #2104/#2105 fix none of these.
- **Monday plan:**
  1. A/B #2143 in game.
  2. Merge the page-file notice.
  3. Decide on #2101 from Gemini's review.
  4. Measure the tier memory switches.
  5. Then v1.1.6.
- **Build rule:** delete video_core (and core) .obj files after header changes. Never kill a running build.

## 2026-11-23 17:25 - Claude out of usage: Linux v2 black screen (open)
- Symptom: Linux v2 (Bazzite ROG Ally + WSL) black screen in all games; Ally logs show guest
  threads jumping to PC 0x4. Windows v2 is fine. 1.1.5 Linux is fine.
- Proven in WSL (Xvfb, scripts in Claude's scratchpad wsl_try.sh): v2 reaches the OoT title when
  these are 0: FRITCHII_JIT_INDIRECT_CACHE NO_FRAME_POINTER FLAG_BRANCH FAR_CODE CHAIN BLOCK_LIST
  INLINE_CNTPCT STATE_REFS SHARED PIN, EDEN_NX2_JIT_WARM, FRITCHII_HOST_ZSTD. Defaults: src/yuzu/main.cpp ~225-300.
- Running: test with only INDIRECT_CACHE/NO_FRAME_POINTER/FLAG_BRANCH/FAR_CODE/CHAIN = 0.
- Next: bisect to the one switch, then default it to 0 on Linux (#ifndef _WIN32 in main.cpp)
  or fix its codegen for the System V ABI; rebuild (scripts/build_linux_wsl.sh), retest,
  ask the owner to test on the Ally. Quick workaround for the owner now: launch the AppImage
  with those switches set to 0.
- Done today, all committed on compute-stalls (not pushed): v2.0.0 (updater version 2, tag v2),
  data folder back to dekubi, updater on + Linux CA fix, relay, GCC build fixes. Packages in releases/.
- Result 17:30: with only INDIRECT_CACHE/NO_FRAME_POINTER/FLAG_BRANCH/FAR_CODE/CHAIN = 0, v2 is NOT black in WSL (picture, 3532 frames). Culprit is in that group of 5: test each alone next.

## 2026-11-23 20:45 - Linux black screen: cause found (next update)
- GCC 13.3 builds break JIT chaining on Linux (games jump to 0x4). A clang 20 build of the
  same source runs OoT to the title with FRITCHII_JIT_CHAIN=6 (test build in WSL
  ~/dekubi-clang, script in Claude's scratchpad wsl_clang_build.sh). Fritchii 6.5's Linux
  build also uses clang (21).
- 2.0.1 ships with GCC + FRITCHII_JIT_CHAIN=0 on Linux (src/yuzu/main.cpp). Next update: build
  Linux with clang-20 in scripts/build_linux_wsl.sh and drop the Linux-only CHAIN=0.
- Still open: 2-4 OoT worker threads stop at PC 0x4 on Linux (with GCC and clang); the game keeps
  running. FRITCHII_JIT_INDIRECT_CACHE=0 does not fix it (tested).
