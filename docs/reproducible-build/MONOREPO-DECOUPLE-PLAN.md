# Monorepo decoupling plan: absorb `UniXNU-xiaomipad8pro`, delete the submodule

Status: plan only (audit date 2026-12-20). No files have been moved,
deleted, or committed under this plan yet. Baseline to absorb:
`fix14-21g` (ws-on) + Round 5d APPROVED.

Goal: `Snapdragon8Elite-Hackintosh` becomes self-contained. All
required pure sources, build scripts and configs move into
first-party directories (`drivers/`, `metal-v2/`, `tooling/`,
`configs/`, `k27/`); `src/UniXNU-xiaomipad8pro/` and every
git/submodule/path tie to `UniXNU-xiaomipad8pro` are then deleted.
MIT / BSD-2-Clause-Patent SPDX headers and `NOTICE` upstream
credits are preserved throughout.

## 1. Dependency audit

Scan: `grep -rln UniXNU-xiaomipad8pro` over the repo excluding
`.git/`, `src/`, `reference/`, `out/`, `local/`,
`.archive-post-fix14-20261219/`. About 250 files match; most are
in `docs/handoff/` (gitignored archive, no action needed beyond
keeping it out of the OSS repo). Actionable non-handoff hits:

| Category | Files | Action |
| --- | --- | --- |
| Build / test scripts | `tools/repro-check.py`, `tools/windows/com6_type.ps1`, `docs/native-metal-v2/{air_to_nir,ir3_gen8,pm4_a830,metal_spi,e2e}/*`, `docs/usb-host-hdmi/{arbiter,dp-hdmi,usb-host,debian-baseline}/*.sh`, `docs/apple-ecosystem/{icloud-keystore/r8-25308/run_host.sh, platform-identity/piano_identity_host.py}` | Rewrite paths to the new first-party tree (§2); re-run `repro-check.py` and host tests |
| Configs | `configs/` (9 files, incl. `k27-native-kexts.txt`, `kc-keep.txt`) | Copy verbatim to `configs/` with SHA-256 recorded in `inventory.json` |
| Docs / README | `README.md`, `README.en.md`, `README.zh-TW.md`, `docs/zh-CN/install.md`, `docs/apple-ecosystem/**`, `docs/usb-host-hdmi/*.md`, `docs/legacy/README-workspace.md`, `TASKS.md`, `AGENTS.md`, `CLAUDE.md`, `NOTICE`, `reviews/TASK-BO-LIFETIME-001.md` | Replace `src/UniXNU-xiaomipad8pro/...` path mentions with first-party paths; keep historical `lenzhang/UniXNU-xiaomipad8pro` upstream attribution where it is provenance, not a build path |
| Inventory | `docs/reproducible-build/INPUT-INVENTORY.md`, `docs/reproducible-build/inventory.json` | Re-point every `src/UniXNU-xiaomipad8pro/...` entry to the new location; keep hashes identical; `repro-check.py` must stay green |
| Archive / handoff | `docs/handoff/**` (~200 files), `reviews/test-evidence/**` | No rewrite; `docs/handoff/` stays gitignored (private branch only). `reviews/test-evidence/**/*.o` host objects are build artifacts — exclude from the public repo |
| Upstream reference copies | `refs/sqlsec-Snapdragon-Hackintosh/**` | Leave untouched; these are third-party reference snapshots, not dependencies |
| Agent harness configs | `.agents/skills/piano-linux-build/SKILL.md`, `.opencode/agents/*.md` | Already gitignored; update locally only |

Source inventory to absorb (from the current `src/` checkout):

| Legacy tree | Files | Content |
| --- | --- | --- |
| `drivers/` | 1,111 | Native kexts (`NativeUfs`, `NativeRamBlock`, `PianoA830`, `PianoAudio`, `PianoBluetooth`, `NativeGopDisplay`, `ARMPlatformStandIn`, …) |
| `tooling/` | 609 | `persist/`, `bootimg/`, `adt/`, `k27/`, `firmware/`, `userland/`, `metal/`, … |
| `configs/` | 9 | Kext order, keep-set, userland manifest |
| `k27/patches/` | 35 | k27 kernel patch series (`patches/k27/`), firmware patches |
| `tooling/firmware/` | 16 | EDK2 / selector / DarwinBoot patches |
| `tooling/scripts/`, `dts/` | 19 | Helpers, board DTB sources |
| top-level `native-metal-v2/` (gitignored) | — | `f1-stage-c-work/` transport + PM4/AIR/IR3 sources |

Note: `src/UniXNU-xiaomipad8pro/` is a plain checkout, not a git
submodule (no `.gitmodules` entry). Deletion is a plain removal
plus path rewrites — no submodule de-registration is needed.

## 2. Target monorepo tree

```text
Snapdragon8Elite-Hackintosh/
├── drivers/                  # native kexts (from package/)
│   ├── NativeUfs/ NativeRamBlock/ PianoA830/ PianoAudio/
│   ├── PianoBluetooth/ NativeGopDisplay/ ARMPlatformStandIn/ ...
│   └── firmware/             # GPU firmware pin generation (no blobs)
├── metal-v2/                 # from native-metal-v2/ + docs/native-metal-v2/
│   ├── pm4_a830/ air_to_nir/ ir3_gen8/ metal_spi/
│   └── transport-a830-ffi/
├── k27/                      # kernel patches + ADT/DTB tooling
│   ├── patches/              # from src/patches/k27/
│   └── adt/
├── tooling/                  # from src/tooling/
│   ├── persist/ bootimg/ firmware/ userland/ metal/ kc/ ...
├── configs/                  # from src/configs/ (verbatim)
├── tools/                    # host-side entry points (doctor, gen-identity,
│                             #   install-volatile, repro-check, check-kc-gates)
├── docs/ refs/ reviews/ config/ .github/   # unchanged
└── src/  reference/  out/  local/  docs/handoff/   # DELETED / gitignored
```

Mapping rules: directory names are preserved inside each absorbed
tree (only the root changes); every moved file keeps its SPDX
header and hash; `inventory.json` paths are updated in the same
commit as the move.

## 3. Allowlist vs denylist

**Allowlist (commit):** pure C/C++/ObjC++/Rust/Python/Shell
sources, JSON/TOML configs, Markdown docs, tests, SPDX headers.

**Denylist (`.gitignore`, never commit):** Apple base KC / IPSW /
seed `.img`; Qualcomm firmware blobs (`.bin`, `.fw`, `.mbn`,
`.fsm`); `.o`, `.dylib`, `.macho`, `.img`, `.fd`, `.tar.gz`;
personal sensor packs and ADT/identity files; `local/`,
`docs/handoff/`, `.archive-*`, `out/`, `src/`, `reference/`.

GPU firmware pins: `drivers/firmware/` carries only the
generation scripts and pin tables. Support both OS3.0.303 and
OS4.0.5 by auto-generating a matched `Pins.h` + `Firmware.c`
from user-extracted blobs (see troubleshooting §1); never commit
the blobs themselves.

## 4. Git management & release hygiene SOP

- `main` is protected and clean: every commit is a clean,
  self-contained change; no uncommitted patches, no `.bak`
  files, no proprietary blobs.
- Work on `feature/*` / `fix/*` branches; merge via clean
  commits. Semantic tags; first decoupled release tag:
  `v0.5.0-monorepo-decoupled`.
- Pre-build gate: `git status --porcelain` must be empty before
  any build. Pre-push gate: the zero-leak scan from
  `OSS-AUDIT.md` plus `python3 tools/repro-check.py`.
- Build integration: `tools/check-kc-gates.py` (to be created —
  5 automatic binary hard gates: keep-set closure, NativeUfs
  symbol ABI, store guard, trustcache pairing, window cap)
  runs inside `build.sh` before linking; `gen/` is auto-cleaned
  before every build so stale pins cannot leak across ROMs.
- Debian: retire all parallel trees (`src/UniXNU-*`,
  `local/unixnu-efi-work`, `.archive-*`, `backups/*`) and keep
  exactly one clean clone of this repository.

## 5. Execution checklist

### MacBook side

1. Copy (not move) `package/`, `tooling/`, `configs/`,
   `patches/`, `firmware/`, `scripts/`, `dts/` and
   `native-metal-v2/f1-stage-c-work` into the §2 tree.
2. Rewrite path references in the §1 actionable files
   (scripts, `tools/repro-check.py`, docs, READMEs, `install.md`).
3. Update `inventory.json` paths (hashes unchanged); run
   `python3 tools/repro-check.py --skip-debian` (exit 0).
4. Delete `src/` and the top-level `native-metal-v2/` working
   copy; grep `UniXNU-xiaomipad8pro` to confirm only
   provenance attributions (NOTICE / historical docs) remain.
5. Run the zero-leak scan; commit on a feature branch; do not
   push until Debian verification passes.

### Debian side (once Debian is online)

1. Replace parallel trees with one clean clone; build
   `doctor.sh → build.sh → verify.sh` end to end.
2. Run `tools/check-kc-gates.py` and the host test suite
   (`python3 -m unittest discover -s tools/tests`).
3. Build the 24 g / 16 g / 12 g volatile variants and verify
   with `verify-ram-images.py`; record hashes in `manifest.json`.
4. RAM-boot the 24 g variant on the test device; attach the
   console log as release evidence.
5. Merge to `main`, tag `v0.5.0-monorepo-decoupled`, and push
   the private repo.

Rollback: keep the pre-decoupling tree read-only in the private
`private/workspace-archive` branch until two clean release
cycles pass on the decoupled tree.
