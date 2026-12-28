# Dekubi Ally v3.0.6 local test build

This build uses the Fritchii v6.5 core. It is an executable update for an existing local Dekubi Ally runtime. Keep it separate from the live installation until release testing is complete.

## Changes since the previous preview

- Closing a game and exiting Dekubi no longer lets first-run prompts open during shutdown. Hardware recommendations and the log-sharing question still appear during a normal first launch.
- Recursive library scans can report unreadable package metadata without asking an uninitialized reader for a title ID. Automatic selection prefers a usable application in mixed packages.
- Shader address tracking shares enclosing conditions instead of copying them for every block. This reduces memory used by the compiler on deeply nested shaders.
- An optional Vulkan submission experiment can flush between passes after half the draw budget. It is off by default. Explicit draw budgets retain their existing behavior.

For isolated tests, set `DEKUBI_DISABLE_LOG_SHARING=1` in the child process to block automatic log uploads regardless of the saved preference. The Vulkan experiment uses `DEKUBI_PASS_BOUNDARY_SUBMIT=1`. Both overrides end with the process.

## Verification and limitations

Clang 22.1.8 and Ninja built the Release executable offline. All four test suites passed with 1,052 successful cases. Two cases were skipped because the tests used a portable directory and the host could not create file symlinks.

The bundled NX reader remains enabled. The optional converter awaits a verified nxformat package matching the pinned checksum. The test archive excludes graphics libraries, settings, keys, logs, and saves. Keep the existing runtime libraries. See credits.md for upstream contributions.

## Local gameplay samples

Seven launches exited cleanly on the RTX 3060. Tests used separate portable profiles, the installed runtime switches and no concurrent compilation. Each sample covers the last 15 seconds of recorded system frames, rounded down to whole frames. Cold means a new portable shader cache. The driver cache was left intact. The 1% low is the reciprocal of the mean duration of the slowest 1% of frames.

| Stationary scene | Cache and policy | FPS | 1% low | p95 ms | p99 ms |
|---|---|---:|---:|---:|---:|
| Castle Town entrance, 1440p | Cold, default | 44.93 | 26.35 | 27.98 | 35.04 |
| Castle Town entrance | Warm, default | 44.95 | 28.19 | 27.77 | 32.76 |
| Castle Town entrance | Warm, experimental | 44.87 | 28.69 | 27.71 | 31.98 |
| Mario Bros. Circuit starting grid, 720p | Cold, default | 17.82 | 13.71 | 67.33 | 70.91 |
| Mario Bros. Circuit | Warm, default | 36.50 | 18.49 | 34.82 | 40.95 |
| Mario Bros. Circuit | Warm, experimental | 23.86 | 17.03 | 50.91 | 56.65 |
| Mario Bros. Circuit | Warm, default repeat | 13.33 | 9.39 | 87.95 | 99.98 |

The Mario Kart World runs used the recommended handheld preset and a loose game dump missing control metadata. The starting location before entering Time Trials varied. Warm results varied too much to attribute a speedup to either policy. Leave the experiment disabled. Full races, extended stability, upscaler and frame-generation combinations, and AMD handheld performance still require testing.
