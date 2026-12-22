# BT-003: Cold-boot start window and NVM observability

| Field | Value |
|---|---|
| ID | BT-003 |
| Subsystem | PianoBluetooth (controller bring-up) |
| Status | open |
| Target | 26C5035r on SM8750, WCN-class controller over HCI |
| Affected Files | piano-bluetooth-start (launch script), drivers/PianoBluetooth (boardId/NVM logging) |

## Symptom

Two bring-up problems: (1) on a cold boot the Bluetooth start helper
exits with code 1 on the first run — the controller is not ready within
the original wait window, so the daemon starts against a dead transport
until the next retry; (2) when range or reliability is poor, there is no
way to tell whether the cause is RF interference or a bad NVM image —
the driver logs neither the board identity nor the NVM file it loaded.

## Root Cause

1. The cold-boot window was 4 seconds: the controller's power-up and
   firmware handshake regularly exceed that on a cold start (disk-cold,
   no cached state), so the start helper's readiness check failed and
   exited 1 before the controller came up.
2. Observability gap: `PianoBluetooth` never reported which `boardId`
   it detected or which NVM file it loaded, and the platform carries a
   USB 3.2 5G PHY whose 2.4 GHz coexistence interference looks exactly
   like NVM corruption from the outside — with no boardId/NVM logging,
   the two causes are indistinguishable in the field.

## Fix / Decision

- Widen the cold-boot start window from 4 s to 15 s in
  `piano-bluetooth-start` — measured margin for the cold handshake; the
  first-run exit-1 disappears.
- Expose in `PianoBluetooth` logs: the actual detected `boardId` and
  the NVM filename loaded at bring-up, so field reports can separate
  USB 3.2 5G PHY 2.4 GHz interference (range-dependent, board healthy)
  from NVM fallback (board/NVM mismatch at any range).
- Decision: observability first — the interference-vs-NVM distinction is
  a measurement problem, and logging the identity resolves it without
  guessing.

## Verification & Guardrails

- Cold boot (fully powered off, then on): the start helper succeeds on
  the first run, exit code 0; Bluetooth usable without a retry cycle.
- Logs show boardId + NVM filename on every bring-up; a range test with
  the USB 3.2 link active distinguishes interference (recovers when the
  link idles) from NVM issues (persistent).
- Guardrail: the 15 s window is measured, not guessed — shortening it
  requires re-running the cold-boot check at the new value.