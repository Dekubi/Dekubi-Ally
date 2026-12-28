# CLAUDE.md - Dekubi Ally source tree

Dekubi Ally (Switch / Switch 2 emulator for handhelds and low-spec PCs) on the Fritchii 6.5 core. Version: see `VERSION`; release notes in `releases/`, player-facing changes in `src/yuzu/dekubi/whats-new.md`.

Read on demand (not loaded at start):
- `.claude/ARCHITECTURE_MAP.md`: frame rate modes (30 / 60 / uncapped, `SetFrameRateMode`), resolution and upscaler settings, DLSS / FSR / frame gen, the in-game strip and sidebar, Fritchii memory tuning, log sharing, SCSKiller.
- `.claude/sessions/archive/`: dated status snapshots.

## Build
- Clang-cl 22.1.8 + Ninja in `test-ninja`; one command does build, secret scan, deploy, OoT boot test and (with `--package`) the release zip: `python tools/dekubi_auto.py [--package] [--no-boot] [--no-build]`.
- Manual: `cmd /c 'call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" && cd /d C:\Users\User\projects\Fritchii\test-ninja && ninja dekubi'`
- Linux (WSL Ubuntu 24.04, builds the committed tree): `wsl -d Ubuntu-24.04 --cd /mnt/c/Users/User/projects/Fritchii bash -lc 'bash scripts/build_linux_wsl.sh build'`
- Deploy targets: `Dekubi_Ally\dekubi.exe` and `C:\Users\User\Games\Dekubi_Ally\dekubi.exe`.

## 8. Strict Development Rules for AI Agents
1. **Never Touch `dekubi.exe.v115`:** Baseline backup must remain intact at 76,499,968 bytes.
2. **Compiler Rule:** Use Clang-cl 22.1.8 + Ninja only. Never use MSVC `cl.exe`.
3. **No-Credits Policy:** Do not insert developer handles or external fork credits into user-facing UI or dialogs. Keep branding consistently as **Dekubi Ally**. (Owner, 2026-11-24, later: credit Fritchii / Lichii for features they made.)
4. **Preserve Multi-Vendor Suite:** Do not break or remove XeSS-FG, FSR 3.1 / Redstone, DLSS-G, or LSFG integration.
5. **Color Palette:** Maintain the PS5 Emerald Green console aesthetic (`#22c55e`, `#4ade80`, `#121217`, `#181820`).

## Subagent & Model Routing Rules
- **Small tasks, symbol discovery & log scanning:** Always delegate file searches, grep lookups, and log parsing to Explore (haiku). Never read large C++ files directly in the main thread just to locate symbols.
- **Routine C++ implementation:** Delegate single-file or well-scoped C++ edits, settings plumbing, and UI options to cpp-worker (sonnet).
- **Build & runtime verification:** Delegate compilation checks, test runs, and before/after log metric comparisons to tester (sonnet).
- **Heavy architectural & GPU/memory bugs:** Use Plan Mode (opusplan) or delegate to gpu-architect (opus) for Vulkan barrier/syncpoint stalls, texture cache eviction, ROG Ally 12 GB UMA limits, and HLE/kernel panics.

## Source credits (owner, 2026-11-23)
- **Keep upstream copyright headers.** Every `SPDX-FileCopyrightText` line in `src/` names the original authors (yuzu, Citra, Eden, Fritchii, Lichii ...). GPL requires it, so never rebrand them to Dekubi. Only genuinely new Dekubi files say "Dekubi Ally Project". 313 yuzu headers were restored on 2026-11-23.
- **No secrets in the source or exe.** Never put a Discord webhook or any token in code. OoT log sharing is opt-in (`share_logs`) and goes through the relay in `docs/log_relay/`.

## Verification Rules (Gemini & Claude)
- **Done means proven:** never mark work complete from inspection alone; prove it with real `ninja dekubi` / `python tools/dekubi_auto.py` / WSL build and boot-test output.
- **Use built artifacts like a real user:** exercise the deployed `dekubi.exe` (and packaged Windows/Linux archives) end-to-end for GPU, VRAM, upscaler, Frame Gen, overlay, or packaging changes.
- **Separate builder from grader:** never self-grade non-trivial changes; the reviewer is a fresh Claude session or Gemini 4 Neon medium (read-only), never the one that wrote the change.
- **One-way doors go to the owner:** handle reversible edits autonomously with backups; escalate irreversible/high-stakes changes (data sharing, license/credit boundaries, destructive deletes, major architectural pivots) to the owner.
- **Turn corrections into deterministic checks:** encode recurring mistakes into tests, `tools/dekubi_auto.py` checks, or CI gates rather than relying only on prose rules.
