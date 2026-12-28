# Dekubi Ally 3.0.6 local QA build

Fritchii v6.5 core, source `fa9d09cf7217902f4883c7414dd26f3d47aa18dd`, 2026-12-27.
This test archive needs the existing graphics runtime. It contains no games, profiles or runtime DLLs.
Release qualification remains open.

## Changes

- A waiting CPU read can rely on pending GPU fences only when their union covers every dirty byte. Partial coverage uses the normal flush.
- Read-back reporting separates time waiting for the GPU callback to start from total time through its completion.
- A Lichii-inspired experiment remembers up to 512 recently expired page numbers and requests one ordinary fence copy on reuse. It accepts at most 32 predictions a frame. Read traps, invalidations and completion waits remain in force. Both `DEKUBI_READBACK_LOOKAHEAD` and `DEKUBI_PASS_BOUNDARY_SUBMIT` default to off. Leave them off for ordinary use.
- Session presets now apply after profile selection and loose RomFS preparation. A diagnostic records the Mario Kart World console mode after core loading. Mode changes during play still need investigation.
- `DEKUBI_DISABLE_STREAMLINE_OTA=1` omits the SDK's two plugin update and loading flags for offline tests. Existing signature checks stay enabled. This flag alone does not isolate the whole process from the network.

## Verification

Windows, GeForce RTX 3060 8 GiB, Clang 22.1.8 and Ninja, disconnected dependencies. Four CTest suites passed with 1,056 passing cases and two skips. New tests include byte-wise comparison of 1,024 synthetic fence histories, holes, overlaps, prediction collisions, expiry and budgets. Clang-Tidy found no actionable issue in the changed helper tests or GPU callback. Separate reviewer sign-off is pending.

The following samples used isolated profiles. For Mario Bros. Circuit Time Trials, each row covers the central 20 seconds of a 24-second interval. The first interval was on the starting grid and the second used continuous acceleration. The course, driver and setup matched. The title sequence, route and console mode history varied. The handheld recommendation was accepted, but the game reported docked output by the timed runs. No passing result is claimed for a full race.

| Game and cache | Lookahead | Scene | Mean FPS | 1% low FPS | p95 ms | p99 ms |
|---|---|---|---:|---:|---:|---:|
| Mario Kart World cold | On | Grid | 12.54 | 8.87 | 93.24 | 100.90 |
| Mario Kart World cold | On | Driving | 15.80 | 8.76 | 94.05 | 102.37 |
| Mario Kart World warm | Off | Grid | 42.06 | 18.93 | 28.95 | 40.06 |
| Mario Kart World warm | Off | Driving | 48.07 | 17.09 | 27.62 | 37.17 |
| Mario Kart World warm | On | Grid | 43.01 | 15.39 | 30.44 | 49.89 |
| Mario Kart World warm | On | Driving | 43.53 | 21.06 | 29.83 | 39.89 |
| Ocarina of Time cold | Off | Castle Town, stationary, 120 s | 40.67 | 17.41 | 32.81 | 40.94 |
| Ocarina of Time warm | On | Castle Town, movement, 60 s | 41.10 | 21.65 | 31.80 | 37.35 |

Mean FPS uses total frame time. The low uses the reciprocal of the mean of the slowest 1% of frames. The Ocarina warm sample included extra validation and a fullscreen change. These samples cannot establish a speedup. GPU memory averaged 5,997–6,081 MiB across Mario Kart World intervals, including other applications. Working sets averaged 8,111–8,756 MiB.

In the slow Mario Kart World run, 501.7 of 515.5 ms/s of request-to-flush time elapsed before the callback began. In the warm runs this was 75.6 of 96.0 ms/s with lookahead off and 97.4 of 119.4 ms/s with it on. The last 600-frame intervals had 454,388 and 1,123,351 committed copies respectively. More aggressive read-back needs stronger evidence before activation.

The Ocarina verification run reported 183,864 checked fence landings without a detected guest overwrite and 2,258 side-copy comparisons with no differences. Fourteen side submissions failed and used the ordinary path. These counters cover logged intervals and exclude skipped regions. They do not verify every predicted copy.

All five runs of this source closed with exit code 0. No critical entries, device loss, assertion failures or watchdog timeouts were found in the checked logs. Endurance, stable console mode, matched repeated driving, launcher, controller, frame generation, upscaler and target handheld testing remain outstanding.
