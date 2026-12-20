# Contributing

Feedback and code contributions are welcome for
Snapdragon8Elite-Hackintosh. This repository is maintained
privately first and becomes public only after reproducible-build
acceptance (`TASK-REPRO-001`). Everything is released under the
MIT License; third-party licenses are in `LICENSES/` and `NOTICE`.

## Submitting issues

- **Test feedback / bugs**: use an Issue template
  (`.github/ISSUE_TEMPLATE/`), stating RAM (12 / 16 / 24 GB), UFS
  capacity, ROM (OS3.0.303.0 or OS4.0.5), image variant and
  SHA-256, whether the desktop loads, Maps / game behaviour,
  frame drops, heat, and logs.
- **Hardware support**: open a `hardware-support` issue first for
  new models or RAM / capacity combinations; do not open a PR
  directly.
- Never paste real serial numbers, MAC addresses, passwords, or
  firmware files into issues.

## Opening a pull request

Every PR must satisfy all of the following:

1. **Full pipeline passes**: `doctor.sh → build.sh → verify.sh`（含 `tools/check-kc-gates.py` 5 項硬門禁） (including the `tools/check-kc-gates.py` 5 hard gates)（含 `tools/check-kc-gates.py` 5 项硬门禁）
   all pass, with an output summary attached.
2. **Inventory updated**: build-input changes update
   `docs/reproducible-build/inventory.json` and pass
   `tools/repro-check.py` (exit code 0 on both local and Debian
   204 runs).
3. **On-device evidence**: device-behaviour changes attach
   RAM-boot evidence (console log, SHA-256, RAM class, ROM
   version). PRs without on-device evidence are accepted only
   for docs / tooling.
4. **Zero closed-source binaries, zero private data**: no Apple
   or Qualcomm binaries (`*.img`, `*.mbn`, `*.bin`, `*.macho`,
   `*.p12`, `*.dylib`, etc.), no real device identities (serial
   numbers, MACs, platform UUIDs), and no passwords or tokens.
   Commit only source generators, patch scripts, and SHA-256
   pins.
5. **License and attribution**: new code under MIT; third-party
   code keeps its original license and copyright, registered in
   `NOTICE`.
6. **Commit style**: `feat(<area>):`, `fix(<area>):`,
   `docs(<area>):`, `chore(<area>):`, with the verified behaviour
   and test scope in the description.

## Code of conduct

Be friendly and stay on topic. Disputes are settled by on-device
evidence and reproducible-build results, not by guesswork or
hearsay.
