# Dekubi Ally 3.0.6 local QA build (Updates integration complete)

**Core engine — Fritchii v6.5**, branch `compute-stalls`, 2026-12-27.
This local QA archive requires the existing graphics runtime (`d3d12.dll`, Streamline/XeSS/FidelityFX/LSFG DLLs). It contains no games, profiles, keys, saves, or runtime DLLs. Production deployment remains gated on extended gameplay and benchmark qualification.

## Completed Compatible Updates Integration

All compatible source improvements across the `Updates` donors (Eglantine daily/NX2, Fritchii v6.5/NX2, Lichii nightly/NX2, Selevet main/Performance 9, and clean-room MKW-THWOMP 0.3.5 insights) have been audited, integrated, attributed in `credits.md`, and statically reviewed:

### Video Core & Vulkan
- **WIP static-review fixes (`55f77d4c5` & `d917cba55`):** Added `size == 0` / unsigned-overflow guard in `FenceDownloadCursor::Visit`, `new_start >= new_end` guard in `CommitAsyncFlushesHigh`, `vk_image` resolve-shadow invalidation in `Image::ClearToZero`, conditional `alias_load_tick` updates after actual guest uploads in `RefreshContents`, compressed-format and target-size divisibility checks in `AliasOptions`, and MSAA destination pixel-extent validation in `ValidateCopy`.
- **Query Cache (Lichii nightly):** Lock-free append-only `StableSlots` for query banks/slots (eliminates concurrent fencing-thread `std::deque` UAF) and `NonOverlappingQueryCopies` (prevents overlapping `vkCmdCopyBuffer` destination races).
- **Buffer Cache, Rasterizer & Vulkan Driver Policies (Lichii nightly, Eglantine daily, Selevet):** `ObtainIndirectBuffer` (`DoNothing` + `MarkUsage` instead of `DiscardWrite`), `WaitStall` logging (>1000 ms before TDR), `ShouldDisablePushDescriptors` (Mesa ANV & Qualcomm 512.676.53), `DisabledColorAliases` / `DrawColorFormats` (duplicate masked color targets), `Fermi2D` register bounds & empty-surface blit guards, `EvictionAge` (`MinEvictionAge = 150` while memory has room), `EDEN_NX2_TC_GC_BUDGET_US` (300 µs/frame GC budget when not under pressure), AMD Windows Switch 2 serial pipeline compilation (`EDEN_NX2_AMD_PARALLEL_PIPELINES`), and SSE4.1 SIMD BC1/BC3 texture compression (`bcn.cpp`).

### Shader Recompiler
- **Lichii nightly:** `SharedMemoryBoundsPass` (16-byte OOB shared-memory sink), `WarpSharedOrderPass` (subgroup memory barrier ordering), divergence-based `ConditionalBarrierPass` with barrier voting, `RescalingPass` (`ImageAtomic*` pixel-state rescaling), `TexturePass` handle-search cycle/depth cuts, `TypelessReadFormat` fallback, and cooperative matrix HMMA register chaining, 12-word bank-conflict-free LDS padding, and 8x8x8 tile fallback.
- **Eglantine daily:** `EGLANTINE_SSBO_ALIGN_FIX` (`ssbo_align_gate.h`).
- **MKW-THWOMP 0.3.5 (clean-room):** NVIDIA `EmitIAbs32` (`OpSAbs` -> `x * ((x >> 31) | 1)`) workaround (`Profile::has_broken_spirv_sabs = device.IsNvidia()`).

### Audio Core & Core HLE / Kernel / Services
- **Eglantine daily:** Owner-keyed `AudioManager` registration and renderer session leak fix, 30 ms reflected-tail `OutputUnderrun` concealment, `ns` 23.x `qlaunch` stubs (3250/3251/3254), Switch 2 controller icon glyph merging (`font_merge`), and streaming SHA-256 verification for NUP extraction.
- **Lichii nightly:** Dynamic sink queue limit (`PlaybackQueueLimit` / `SysmixQueueLimit`), REV16 `BiquadFilterCrossFade`, NX2 Sysmix 5.1 (6ch) & multi-block refill, audio renderer / Opus bounds hardening, `nvhost_ctrl` shutdown hang & callback UAF fixes (`Nx2ScopedGuestFenceAction`), `HostWaitMargin` adaptive P90 oversleep margin + `GuestNsToHostNs` 128-bit overflow guard, and `KAddressArbiter` 64-bit address-wrap validation.

### Frontend & Diagnostics
- Instrumented F10 (`Change Docked Mode` shortcut), Home+X (`ControllerShortcut`), status bar button/context menu, `ConfigureInput::ApplyConfiguration`, `OnDockedModeChanged`, and `GPU::RequestComposite` resolution/mode transitions.
- Added failed `LoadROM` session preset rollback in `MainWindow::BootGame`.

## Verification

- **Toolchain:** Clang 22.1.8 (`clang-cl.exe`) + Ninja 1.13.2 + CMake 4.5.2 in `.cache/merge306` with `-DFETCHCONTENT_FULLY_DISCONNECTED=ON` and offline CPM cache. Build exit code `0`.
- **Binary:** `dekubi.exe` SHA256 `225E7A2DD7BE291CAFA8235A29AC725A966CFDFC1C194465145C0AE894221F6A`.
- **Automated Tests (CTest):** **4/4 suites passed (100%)**, exit code `0` in `27.71 s` (`1,060` passed cases, `2` skipped [portable user directory, host file symlinks], `0` failed, `70,684,987+` assertions).
- **Isolated Launcher & Veto Check:** Fresh isolated profile with `DEKUBI_DISABLE_LOG_SHARING=1`, `DEKUBI_DISABLE_STREAMLINE_OTA=1`, `EDEN_NX2_SCS_AUTO_LAUNCH=0`, and `E:/Games/Nintendo Switch/Games` (`deep_scan=true`) closed cleanly (`exit 0`) with `share_logs=false`, `share_logs_public=false`, `check_for_updates=false`, `share_logs_asked=false`, `share_logs_all_asked=false`.
- **Normal (Non-Vetoed) First-Run Check:** Fresh isolated profile without `DEKUBI_DISABLE_LOG_SHARING` completed recursive discovery of 36 watched directories in `258 ms`, exited cleanly (`exit 0`, `0` critical entries), and kept `share_logs=false` and `check_for_updates=false`.
- **Mario Kart World Cold & Warm Isolated Runs (RTX 3060 8 GiB, Handheld Preset Accepted):**
  - Cold: `CPU 56%`, `WS 6,264 MiB`, `VRAM 4,598 MiB`, `GPU 37%`, `exit 0`, `0` critical entries, `0` device-loss/stall events.
  - Warm: `CPU 55%`, `WS 6,393 MiB`, `VRAM 4,838 MiB`, `GPU 40%`, `exit 0`, `0` critical entries, `0` device-loss/stall events, `0 / 0` across all 45 OneFollower invariant checks.
  - **Handheld-to-Docked Instrumentation Finding:** Confirmed `Settings::IsDockedMode()` stayed `false` (`docked=false, global=false`) across both Cold and Warm passes with zero unexpected hotkey/controller/UI toggles. MKW allocates a `2560x1440` swapchain layout and draws into `crop 1920x1080` while `docked=false` (`nx2:vi2 composite image 1 layout 2560x1440, drawn area 0x437077f, crop 1920x1080, docked=false`).
- **Ocarina of Time Cold & Warm Isolated Runs (RTX 3060 8 GiB, `testing_saves.rar` Starter Save):**
  - Cold: `4,135` frames, `CPU 55%`, `WS 3,867 MiB`, `VRAM 1,591 MiB`, `GPU 82%`, `exit 0`, `0` critical entries, `0 / 0` across all 45 OneFollower invariant checks.
  - Warm: `6,498` frames, `CPU 64%`, `WS 3,726 MiB`, `VRAM 1,586 MiB`, `GPU 95%`, `exit 0`, `0` critical entries, `0` device-loss/stall events, `0 / 0` across all 45 OneFollower invariant checks.
- **Neural Rendering (DLSS 5), Streamline OTA Veto, XeSS, XeLL & ANR-FG Runtime Checks (MKW Isolated):**
  - Verified custom `DLSS 5` selection (`versions/DLSS 5`), `Streamline OTA disabled for this process`, `NVIDIA Streamline 2.14.16` (`DLSS 310.9.16`), `NVIDIA DLSS is available through Streamline`, `Loaded Intel XeSS 2.0.2` (`libxess.dll`), `Intel XeLL 1.3.2` (`libxell.dll`), `frame_gen_type=AnrFg` (`frame_gen_target_rate=120`), `QMD release prediction (EXP13=4)` with `0` violations, cold MKW steady-state `43.23 FPS` (`p95 35.16 ms`), `0` critical entries, clean `exit 0`.
- **Deployment:** Verified binary deployed to `Dekubi_Ally/dekubi.exe` (SHA256 `225E7A2DD7BE291CAFA8235A29AC725A966CFDFC1C194465145C0AE894221F6A`); `Dekubi_Ally/dekubi.exe.v115` untouched (`EB64FCDB808DD6A7A2EFE1632DA3D8AA922AA9286338867F40608D1FEC9B6F75`).
- **Preserved Invariants:** `dekubi.exe.v115` untouched; `nxformat` checksum verification intact; `DEKUBI_PASS_BOUNDARY_SUBMIT` and `DEKUBI_READBACK_LOOKAHEAD` remain OFF by default; Dekubi Ally branding, Fritchii v6.5 credit, and all custom upscaler/Frame Gen/Neural Rendering/overlay/SCSKiller/Mod Menu features preserved.

## Remaining Qualification Before Production Deployment

- Repeated Mario Bros. Circuit Time Trials with active driving input and steady-state frame-time percentiles.
- Ocarina of Time Castle Town cold/warm runs in a fresh isolated profile supplied with test keys + `8000000000000010` profile save + `testing_saves.rar` starter save.
- Runtime verification of PSSR (`amd_fidelityfx_upscaler_vk.dll`), FSR 3.1/4, ANR-FG, LSFG, controller hotkeys, and SCSKiller.
