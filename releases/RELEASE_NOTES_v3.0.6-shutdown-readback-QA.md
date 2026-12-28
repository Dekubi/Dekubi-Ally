# Dekubi Ally 3.0.6 shutdown readback QA

Core engine credit goes to Fritchii v6.5. Branch `compute-stalls`, source `b6569004500dd2638aa2cdf3fe93574b783f1a08` based on `48655fce7b51777682367e9edeba66ad4b049f4c`.

**Deployment held.** Local QA only. Requires separate graphics runtimes. No runtime DLLs, games, credentials, profiles or save files are distributed.

## Shutdown

On the 48655fce7 build, one outdoor Castle Town shutdown with DLSS 5 selected stopped making progress. The emulation thread timed out. Side timeline 1831 remained at 1830 for 80 seconds despite the main timeline having passed the requested value. Only the hung isolated process was terminated. A repeat with the normal side queue and one with main-queue copies both exited cleanly. The fault was intermittent.

The candidate routes new eligible readbacks through the main queue once shutdown is requested. Existing side copies must still finish. All three DLSS 5 repeats initialized the side queue, logged the shutdown fallback and exited with code 0. The frontend still requested its normal delayed emulation stop. This is a mitigation. A driver-level cause has not been established.

## Verification

Offline Clang 22.1.8 clang-cl and Ninja build exited 0. Four project suites passed, 1,061 passed and two skipped. Extended CTest passed 19/19 with a separate offline zlib 1.3.2 test install and LLVM coverage library. The project build does not install the zlib test package.

### Mario Bros. Circuit handheld Time Trials

Ryzen 5600G and RTX 3060 8 GiB. Fresh profiles, copies of the same warm shader and JIT caches, solo Mario, 46 seconds at rest then 46 seconds of acceleration with timed steering. Frame times cover the middle 36 seconds of driving, aligned to logged frame numbers. Callback estimates use complete telemetry intervals inside the driving phase and rounded read rates.

| Build | FPS | p95 ms | p99 ms | Before callback, ms per async read |
|---|---:|---:|---:|---:|
| 3851a4dc3 A1 | 38.98 | 38.31 | 50.46 | 1.274 |
| 48655fce7 B1 | 34.24 | 41.60 | 47.10 | 0.045 |
| 3851a4dc3 A2 | 39.42 | 34.59 | 50.25 | 1.253 |
| 48655fce7 B2 | 30.79 | 42.24 | 57.03 | 0.046 |
| b65690045 run 1 | 40.93 | 33.44 | 43.57 | 0.041 |
| b65690045 run 2 | 36.69 | 39.36 | 48.97 | 0.046 |

The callback delay dropped consistently. Driving trajectories, collisions and recovery differed. These runs cannot establish an FPS gain. A process-only FRITCHII_LAGGED_DEFER=1 experiment yielded 34.15 and 44.22 FPS. One startup triggered a two-second watchdog alert and recovered. Leave defaults unchanged.

## Feature checks

- 48655fce7 Castle Town PSSR 4.1.1 INT8 output check and native LSFG passed. At least 75,600 generated submissions, 28,284 game frames in 1,025 seconds, 27.6 average FPS, 102 clean OneFollower windows. These are submission counts. Displayed frame timing was not measured.
- On 48655fce7 the launcher opened Settings, F2 opened and closed Mods, Invincibility toggled on and off in the test UI, the performance overlay updated, and keyboard Home+X and F10 changed modes. SCSKiller auto-launch remained disabled. No global driver cache changes were tested.
- FSR 3.1 and XeSS evaluated. Official AMD FSR 4 used the 3.1 fallback on NVIDIA. ANR-FG selection generated optical flow frames. No separate neural backend was confirmed.
- Both DLSS selections used 310.9.16 in Quality preset K with local signed 2.14.16 Streamline plugins. The two super-resolution DLLs have identical hashes. No separate DLSS NR module was observed in the process. Streamline also logged a low-latency DLL load failure. No additional plugins were deployed.
- b65690045 repeated the PSSR 4.1.1 and LSFG test in outdoor Castle Town. 29,510 frames in 1,062 seconds, 27.8 FPS, 1% low 23.0, 0.1% low 21.4, four frames over 100 ms, at least 79,200 generated submissions and 106 clean OneFollower windows. During 15 minutes of scene dwell, 31 samples showed 8,820–8,944 MiB working set, 7,349–7,617 MiB private and 4,588–4,880 MiB device-wide VRAM. Exit 0. A connected SDL controller was mapped but no physical Home+X event was observed.
- All eight b65690045 sessions hit the shutdown guard and exited cleanly. Keep deployment on hold for independent review, longer shutdown stress, controller verification, hardware coverage and repeatable driving comparisons.
