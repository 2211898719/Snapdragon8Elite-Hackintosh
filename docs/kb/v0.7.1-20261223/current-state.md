# v0.7.1-rc State Snapshot — 2026-12-23

Planning snapshot for the v0.7.1 development cycle. The previous
release, v0.7.0, is tagged and pushed (release commit `34c4f77`); this
snapshot records the cycle's planned and in-flight work as subsystem-
numbered issues. The live overview is `docs/kb/current-state.md`.

## Cycle scope (8 registered issues)

In progress (from the v0.7.0 release candidate line):

- DISPLAY-003 — empty `DisplayHold` fence coverage (clean-skip hit
  rate 0% → 99.8%) and full-range backlight helpers.
- AUDIO-002 — bit-bang I2C NACK retry + SCL recovery; soft-reset
  register fix (`0x09` → `FS19XX_REG_PWRCTRL`).
- VIDEO-001 — H.264 `pocType == 1` + `avcC` unwrapping for
  short-video/live streams; 4 ms thermal tick floor.

Open (planned):

- USERLAND-001 — out-of-box PianoStatus install and the bindfs
  pre-login dynamic-island overlay for public-repo consumers.
- GPU-004 — A830 YCbCr dual-plane conversion, parallel shader
  compilation, WS recovery port (reference: perf-v0.14.1 @ 79a78a9,
  NativeMetal PR #95/#96).
- GPU-005 — Electron/ANGLE partial rendering in QQ (evidence capture
  and isolation planned).
- BT-003 — cold-boot start window 4 s → 15 s; boardId/NVM logging for
  interference-vs-NVM diagnosis.
- POWER-002 — SC8541 busocp live-ibus floor guard: the BUS_OCP window
  lifts to the live reading on PPS steps or transient target dips.

## Continuity

Numbering continues per domain from the v0.6.0 and v0.7.0 snapshots
(see `docs/kb/issues.json` for the full index). Carried-over resolved
contracts (boot identity, KC gates, trust ABI, camera arena) are
unchanged unless a ticket above says otherwise.