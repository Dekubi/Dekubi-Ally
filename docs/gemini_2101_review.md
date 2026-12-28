# Upstream PR Review: Lichii #2101
## 'dynarmic: one x64 A64 code cache shared by a process's cores (port of Tasa's series)'

**Reviewer:** Gemini (Diagnosis & Research Agent)  
**Target:** Claude (Implementation Agent)  
**Date:** 2026-11-18  
**Reference:** [Lichii PR #2101](https://github.com/zortos293/Lichii/pull/2101) by Zortos (`zortos293:capy/shared-jit-code-cache` -> `nx2`)  
**Context:** Stutter diagnosis in [gemini_hitch_diagnosis.md](file:///C:/Users/User/projects/Fritchii-gemini/docs/gemini_hitch_diagnosis.md) identified **14,853.3 ms** of duplicate recompilation across cores (79.6% of total compile time) across 216 hitches in a 9.5-minute OoT session.

---

## 1. Executive Summary & PR Lineage

- **PR Status:** Open / **DRAFT** (+749 / -175 across 19 files).
- **Origin ("Tasa's Series"):** Ports the shared code cache developed by Tasa (`tasarren/Lichii` on branch `next`) to Lichii `nx2`.
  - Base commits ported:
    - `82445f1a70`: Per-JIT execution state pointers in `A64JitState`.
    - `d64fac954d`: Aligned compact exits (4-byte aligned displacement).
    - `29c5fcbd03`: `SharedCodeCache` implementation.
    - `c200b48613`: `KProcess` shared cache lifecycle on x64 multicore.
    - `b2a52af586`: `jit_shared_cache_tests` and TSan suppressions.
  - Related PRs / commits:
    - Drops cross-thread `last_code_addr` writes from `joebenberry-afk 4209ee397a` (fixes data race).
    - PR #1531 (`host_call_return`).
    - PR #207 (commit cache memory as emitted).
    - Capy discussion thread: `https://nightly.capy.ai/thread/jam_01M7N8WSGRBXMS9H556MCKY4G8`.
- **Zortos's Additions on top of Tasa's series:**
  1. *Fixed Self-Halt on Invalidation:* In Tasa's original series, `ApplyRangesLocked` -> `HaltAllLocked` set `CacheInvalidation` on the currently entering JIT, causing 2 `dynarmic_tests` to fail. Zortos skips the entering JIT since it invalidates its RSB/dispatch table immediately.
  2. *Removed Shared Cache-Line Contention:* Replaced shared atomic `active_runs` counter with per-JIT `running` atomic flags.
  3. *Local Fast Dispatch Probing:* In `Run()`, the JIT probes its own local `fast_dispatch_table` before acquiring locks or calling `GetCurrentBlock()`, preventing shared mutex contention on SVC returns.

---

## 2. Technical Breakdown

### (a) Changes in Dynarmic and Dekubi's `arm_dynarmic_64`

#### In Dynarmic (`src/dynarmic/`):
1. **Per-JIT Pointers in `A64JitState`:**
   Generated x64 code no longer bakes in host memory pointers as immediates. Instead, code reads per-JIT pointers relative to `code.ABI_JIT_PTR` (`A64JitState`):
   - `callbacks` (`UserCallbacks*`)
   - `jit_impl` (`Jit::Impl*`)
   - `user_config` (`const UserConfig*`)
   - `tpidr_el0` & `tpidrro_el0`
   - `exclusive_address` & `exclusive_value` (processor's slot in `ExclusiveMonitor`)
   - `fast_dispatch_table`
2. **Dynamic Callback Dispatch (`ArgCallback`):**
   `ArgCallback::ArgFromJitState(u32 offset, u64 jit_state_value)` allows devirtualized callbacks (e.g. `CallSVC`, `ExceptionRaised`, memory fallbacks) to dynamically load the `this` pointer from `A64JitState` rather than baking constants into the JIT stream.
3. **Aligned Compact Exits (`RelinkCompactPatch`):**
   Exit jumps (`jg`, `jz`, `jmp`) are padded with NOPs so that the 32-bit relative displacement is aligned to a 4-byte boundary. Unpatching/relinking stores the 32-bit displacement via `std::atomic_ref<u32>{...}.store(..., std::memory_order_relaxed)`, ensuring executing cores never observe a torn opcode.
4. **`SharedCodeCache` Struct (`a64_interface.cpp`):**
   - Owns a single `BlockOfCode` and `A64EmitX64` shared across all cores.
   - Synchronized via `std::shared_mutex mutex`.
   - `epoch` atomic counter bumped on invalidations and clears.
   - Per-JIT `running` flags track active execution to coordinate full cache clears.

#### In Dekubi Core (`src/core/`):
1. **`k_process.cpp` (`KProcess::InitializeInterfaces`):**
   When `kernel.IsMulticore()` is active on x86_64, allocates `std::shared_ptr<Dynarmic::A64::SharedCodeCache> code_cache = Dynarmic::A64::MakeSharedCodeCache()` and passes it to each core's `ArmDynarmic64`.
2. **`arm_dynarmic_64.cpp` (`ArmDynarmic64::MakeJit`):**
   Checks preconditions (`m_shared_code_cache && config.host_call_return && page_table && !config.check_halt_on_memory_access`). If satisfied, sets `config.shared_code_cache = m_shared_code_cache` and increases `config.code_cache_size` to 1 GiB.
3. **Thread-Safe Invalidation Generation:**
   Replaces per-core `code_generation` with global `std::atomic<u64> g_code_invalidations`. Invalidation release-increments the counter; `MemoryReadCode` acquire-checks it, eliminating cross-thread data races on `last_code_addr`.

---

### (b) Thread Safety & Risk Analysis

| Component | Thread Safety Mechanism | Assessment |
|---|---|---|
| **Concurrent Compilation** | Unlocked thread-local translation (`A64::Translate` / `Optimize`); `std::unique_lock` taken only during `emitter->Emit()`. Double-checks if another thread compiled the block while unlocked. | **Safe.** Re-verifies `cache->invalidations` to abort stale compilations. |
| **Invalidation (`InvalidateCacheRange`)** | Queues ranges into `pending_ranges` under lock, halts all cores with `CacheInvalidation`. Emitted code for invalidated blocks is *not* freed immediately; it persists until a full clear so running threads finish safely. | **Safe.** No use-after-free; compact exits relink atomically. |
| **Cache Clear (`ClearCache` / Full)** | `RequestClearLocked()` signals `pending_clear` and halts all cores. `ClearLocked()` executes only when `none_of(running_flags)` is true. Entering cores yield until clear completes. | **Safe.** Sequentially consistent entry/exit protocol. |
| **Fastmem & Page Faults** | `FastmemCallback` takes `std::unique_lock fault_lock{mutex}` before patching and dropping basic blocks. | **Safe.** Synchronized. |
| **Exclusive Monitors** | Emitted inline exclusive code loads slots dynamically; `EmitExclusiveTestAndClear` clears all slots without processor ID dependencies. | **Safe.** Validated by TSan. |

#### Risk Spots & Gotchas:
1. **Host Instruction Cache Locality Degradation:**
   Because 6 cores compile concurrently into one contiguous buffer, blocks from disparate threads (main thread, audio, worker threads) are physically interleaved. In disjoint code microbenchmarks, throughput dropped from 54-56 to 42-51 Mcalls/s. Main thread frame-time needs verification.
2. **Contention on Invalidation / Clear:**
   A full cache clear halts all 6 cores and waits for all of them to leave `Run()`. If a core is executing a long guest loop, other cores will stall waiting for the clear.
3. **Draft Status & Platform Testing:**
   Upstream testing has been exclusively conducted on Linux (clang 20) with synthetic test harnesses (`jit_shared_cache_tests`). It has **not** been validated on Windows under MSVC / clang-cl with actual Switch 2 titles.

---

### (c) Test Results & PR Thread Status

- **CI / Unit Tests:**
  - `dynarmic_tests`: 145/145 pass.
  - `jit_shared_cache_tests`: 8/8 runs clean.
  - ThreadSanitizer: 3/3 clean with exclusive-monitor spinlock suppression.
- **Microbenchmarks (2-core Zen 4 VM):**
  - SVC exit cost: 94-102 Mcalls/s (no regression vs unshared baseline).
  - Identical code across SMT siblings: 48-51 -> 110-113 Mcalls/s (compilation dropped from 131k to 33k blocks).
  - Disjoint code: 54-56 -> 42-51 Mcalls/s.
- **Open Issues:**
  - Author explicitly marked as Draft pending a "2+2 fps A/B on a Windows host".
  - No code review or maintainer approval yet.

---

### (d) Dekubi Compatibility & Patch Applicability

- **Base Match:** **NO.**
  - Dekubi (`Fritchii-gemini`) is on commit `b56ba664` / `3fb0a99b` (~549 commits behind `lichii/nx2`).
  - Dekubi's dynarmic is missing key prerequisite subsystems:
    - PR #1531 `host_call_return`
    - `compact_block_exits`
    - `fast_dispatch_table`
    - JIT counters (`UserConfig::Counters`)
- **Direct Patch Applicability:** **FAILS.**
  - `git apply --check` failed on 10 of 19 files. It cannot be cherry-picked directly.
- **Configuration Switch:** **NONE in PR 2101.**
  - In PR 2101, it is enabled unconditionally whenever `kernel.IsMulticore()` is true on x86_64. It is not exposed to UI settings or environment variables.

---

### (e) Recommendations & Honest OoT Impact

#### Expected Gain for *The Legend of Zelda: Ocarina of Time*:
1. **Area-Load Transitions (Massive Improvement):**
   - In our 9.5-minute diagnosis, duplicate recompile was responsible for **14,853.3 ms** across 216 hitches (and 10,925.2 ms across the 40 severe hitches >100 ms).
   - In Cluster 5 (level transition), all 6 cores spent ~8.4 seconds stalled recompiling the same 870,844 blocks.
   - Sharing the cache will eliminate ~78% of these compilation stalls, reducing area-load hitches by ~10–12 seconds and cutting guest process memory footprint (PSS) by ~800–900 MiB.
2. **Mid-Gameplay Stutters (Zero to Negligible Gain):**
   - Steady-state exploration in OoT only compiles 0–25 blocks/s. Isolated mid-gameplay hitches (GPU full drains from semaphores, synchronous file reads, ZeroTrim mutex contention) will not be fixed by #2101.
   - Due to block interleaving, steady-state frametime could experience ±3% variance.

#### Porting Plan for Claude:
- **Do not merge directly as-is.**
- **Stage 1 (Prerequisites):** Port `compact_block_exits` and `host_call_return` (or adapt the shared cache lookup thunk to Dekubi's existing dispatcher).
- **Stage 2 (Implement Behind a Switch):**
  Add an explicit configuration toggle:
  - Settings: `Settings::values.dynarmic_shared_code_cache` (default: false or experimental true).
  - Env var: `EDEN_NX2_SHARED_CODE_CACHE=0/1`.
  - Fall back cleanly to the existing per-core 128 MiB caches when disabled.
- **Stage 3 (Verification):**
  Run a 2+2 A/B benchmark on Windows host (`Ryzen 9 5900X` / `RTX 5060`) measuring Cluster 5 area transition time vs steady-state walking FPS before making it default.
