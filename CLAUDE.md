# `CLAUDE.md` — Universal Agent Entry Point (`piano-macos`)

Welcome. Before running commands or planning changes in this repository, read these required files in order:

1. [`AGENTS.md`](AGENTS.md) — governance, non-negotiable tablet safety rules, verification gates, and parallel subagent protocol.
2. [`docs/handoff/HANDOFF-v13.20-erhai-r7.md`](docs/handoff/HANDOFF-v13.20-erhai-r7.md) — latest verified release baseline (`v13.20-erhai-r7-120hz`), verified `r7` Geekbench 7.1.0 / UFS / Home.app / Asphalt8 evidence, exact Debian/Windows build recipes, and next Debian golden-baseline -> `v13.21`/`r8` plan.
3. [`docs/handoff/COORDINATION-BOARD.md`](docs/handoff/COORDINATION-BOARD.md) — cross-session hardware lock, 4-workstream isolation map, and multi-session delivery bus (for ready-to-paste session prompts see `docs/handoff/prompts/01..04*.md`).
4. Both Linux build & device ops skills:
   - [`.agents/skills/piano-linux-build/SKILL.md`](.agents/skills/piano-linux-build/SKILL.md)
   - [`.agents/skills/sheng-linux-build/SKILL.md`](.agents/skills/sheng-linux-build/SKILL.md)

## Quick Non-Negotiables
- NEVER `fastboot flash` `boot_a`/`boot_b` (always `fastboot -s <serial> boot <img_path>`).
- NEVER restage `scratch-data.img` (`PIANO_DATA_PERSIST=2`, seed `8ce07faaa6b6f7c5345dbca91708f6748a06d1fad0f068b6080dd36945c8f967`).
- NEVER rewrite `PianoTouch.o`, remove `NativeUfs::hostDmaCachePhys`, or fake `op=oskc2 -> 0` (must keep `0xe00002c7`).
- NEVER inspect, pull, cherry-pick, or merge newer upstream commits from the Xiaomi Pad 8 Pro (`UniXNU-xiaomipad8pro`) author's repo; freely reference local smooth Debian Linux on this same hardware, the full public GitHub OSS ecosystem, and `https://github.com/yzddmr6/onepluspad-2pro-macos` as one reference among many (never wholesale-copied; keep only net-positive changes).
- NEVER run CLT stubs (`/usr/bin/python3`, `clang`, `swift`, `lipo`) or wildcard `/usr/sbin/sysctl machdep` on tablet macOS; pace `COM5` writes with `tools/windows/com5_run.ps1`.
- ALWAYS execute independent tasks with parallel subagents (`Agent` / `spawn_agent` / `invoke_subagent`) using disjoint file ownership and `JOBS=2` on Debian (`piano-debian`).

## Monorepo Git hygiene (mandatory)

- `main` stays clean and protected: work on `feature/*` / `fix/*`
  branches, merge via clean commits only.
- Before any build: `git status --porcelain` must be empty
  (`--check-git-clean`). Before any device boot: run
  `python3 tools/check-kc-gates.py` — the 6 KC/image binary hard
  gates must all pass. Every newly packed RAM boot image must pass
  `python3 tools/check-kc-gates.py --ram-img <new.img>
  --baseline-img <last-booted.img>` 6/6 before the user runs
  `fastboot boot`: Gate 6A checks the 27.3 required boot properties
  (text-fixups, no-effaceable-storage, root-matching,
  piano-boot-args-ram, CRC-verified NVV3 nvram bank + nvram-raw = 0),
  Gate 6B diffs the FAT32 file list and every ADT property against
  the last booted golden image and fails on any drift outside the
  `--allow-adt-diff` allowlist (per-machine identity, boot-args tail,
  SoC name).
- Before any push: run the zero-leak scan and
  `python3 tools/repro-check.py`. No uncommitted patches, no
  proprietary blobs/binaries/`.o`/`.bak`, no personal paths.
- First-party monorepo only: drivers in `drivers/`, Metal V2 in
  `metal-v2/`, kernel in `k27/`, toolchain in `tooling/`, configs
  in `configs/`, entry points in `tools/`. No `src/` submodule
  dependency remains; upstream provenance is attribution only.
