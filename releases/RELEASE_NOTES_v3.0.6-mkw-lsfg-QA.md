# Dekubi Ally 3.0.6 local QA candidate (MKW latency & native LSFG fixes)

**Core engine — Fritchii v6.5**, branch `compute-stalls`, built above HEAD `fac104b0dd531cca07fafba22635b48ec1031485` (tested base `3851a4dc3b9d850ab79ebfe228f088f3b9f11280`).
**Deployment on hold.** This local QA archive contains only `dekubi.exe`, `credits.md`, `LICENSE.txt`, `LICENSES/*`, release notes, and `SHA256SUMS.txt`. Vendor libraries, game files, and user profiles are excluded.

## Changes

- **Out-of-Band `GpuSplit::RequestTick()` (`gpu_split.h/.cpp`, `gpu.cpp`):** Mirrors `RequestIdleHook()` so `OnCPURead` wakes `GPUBack` (`E`) to service `GPU::TickWork()` at the next ring-entry boundary or immediately when idle, avoiding head-of-line queuing behind `SubmitList`/ring batches. Runs strictly on `E` at entry boundaries (never mid-QMD or on `F`/`R`).
- **OneFollower `SignalSyncPoint` Ordering Without Lend Cascade (`one_follower.h/.cpp`, `vk_rasterizer.cpp`):** Added `NoteLandingAtLastPush()` so `SignalSyncPoint` posts kind-0 in stream order on `R` when `LandingOutstanding()` is true instead of parking `E`, while keeping `Check::SignalAheadOfLanding` at `0`.
- **Narrowed `ZPassPixelCount64` Samples Sync Check Lend (`vk_rasterizer.cpp`):** Only parks `E` for `"Query (samples sync check)"` when reserving a sync target in `onef_sync_samples` or when `SyncMirrorOn()` is enabled, and aligns the lent-fallback mirror check (`!samples_started || samples_checked`) per independent review.
- **Native LSFG on RTX 3060 / Ampere+ (`vulkan_device.h/.cpp`, `lsfg_shaders.cpp`):** Added `Device::IsDeviceFloat16Enabled()` for `LsfgShaders` while keeping `Device::IsFloat16Supported()` (`float16_math`) `false` on Ampere+ / AMD 2026+ / Intel Windows (preserving all guest float16 safety guards). Also fixed `extensions.robustness2` chaining when `VK_KHR_robustness2` is active.

## Verification

- **Independent Static Review:** Passed on `gpu_split`, `one_follower`/`SignalSyncPoint`, and `vulkan_device`/`lsfg_shaders`; caught and resolved 1 lent-fallback `Check::SyncMirror` edge case in `vk_rasterizer.cpp:6925` and tightened `tick_requested` clears to atomic `exchange(false, seq_cst)`.
- **Offline Build & CTest:** Clang 22.1.8 (`clang-cl.exe`) + Ninja 1.13.2 in `.cache/merge306` (`-DFETCHCONTENT_FULLY_DISCONNECTED=ON`), `ninja exit 0`. Binary `dekubi.exe` SHA256 `7E211DDD121A56D9DACEC3EC4C3516068CB31871EFFB68ABC2F3A300337545B4`. All **4/4 CTest suites passed (100%)** in `28.06 s` (`CTEST_EXIT=0`, `1,061` passed, `2` skipped, `0` failed).
- **Alternating A/B/A/B MKW Warm Benchmark (RTX 3060 8 GiB, Identical Warm Cache Copies, Handheld Preset Accepted, `0` criticals, `0/3` OneFollower violations, `exit 0`):**
  - `A1 (3851a4dc3)`: `59.84 FPS`, `1% low 27.07 FPS`, `p95 17.78 ms`, `p99 27.19 ms`
  - `B1 (new)`: **`60.00 FPS`**, **`1% low 55.16 FPS`**, **`p95 16.97 ms`**, **`p99 17.16 ms`**
  - `A2 (3851a4dc3)`: `52.68 FPS`, `1% low 4.36 FPS`
  - `B2 (new)`: **`53.16 FPS`**, **`1% low 13.93 FPS`**
- **Native LSFG Verification on OoT (RTX 3060 8 GiB, `testing_saves.rar` starter save):**
  - Confirmed `Ampere and newer have broken float16 math` (guest guard intact) AND **`Frame generation pipeline: LSFG`** (native LSFG active, NOT optical flow fallback), `exit 0`, `CRITICAL=0`, `OF_BAD=0/2`.
- **DLSS 4 / 5 Investigation:** Confirmed `slInit` error `8` is `eErrorNoPlugins` when `sl.common.dll`/`sl.dlss.dll` are absent locally under `DEKUBI_DISABLE_STREAMLINE_OTA=1`; Streamline SDK v2.14.16 ships no public `sl_dlss_nr.h` or `sl.dlss_nr.dll`, so `nvngx_dlssnr.dll` is not yet wired into `sl::kFeatureDLSS`.
- **Preserved Invariants:** `Dekubi_Ally/dekubi.exe.v115` untouched (`EB64FCDB808DD6A7A2EFE1632DA3D8AA922AA9286338867F40608D1FEC9B6F75`); `DEKUBI_PASS_BOUNDARY_SUBMIT` and `DEKUBI_READBACK_LOOKAHEAD` remain OFF by default; `EXP81` unchanged; `nxformat` checksum pinned.
