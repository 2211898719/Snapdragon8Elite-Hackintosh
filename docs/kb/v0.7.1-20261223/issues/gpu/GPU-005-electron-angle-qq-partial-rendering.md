# GPU-005: Electron/ANGLE partial rendering in QQ on Metal V2

| Field | Value |
|---|---|
| ID | GPU-005 |
| Subsystem | NativeAdrenoMetalV2 (ANGLE compatibility) |
| Status | open |
| Target | QQ 7.0.6 / Electron 40 on 26C5035r |
| Affected Files | metal-v2 (ANGLE-facing surface), evidence capture on device |

## Symptom

On real hardware, QQ 7.0.6 (Electron 40) renders incompletely: the GPU
process (`QQ Helper --type=gpu-process`) draws the interface partially —
regions missing or stale — while the same build renders correctly under
a software or reference GPU path.

## Root Cause

Captured evidence: the QQ GPU process goes through ANGLE
(`libGLESv2.dylib`) which lands on `NativeAdrenoMetalV2` as the Metal
backend. The partial-rendering pattern points at one of the ANGLE-heavy
paths in the stack: scissor/viewport state handling, read-write buffer
coherence between the GL-style command stream and Metal execution, or
open-pass commit ordering (ANGLE opens passes per draw and expects
strict commit semantics). Not yet narrowed to a single mechanism — the
ticket exists to drive the isolation.

## Fix / Decision

Plan: capture on-device traces of the ANGLE→Metal path during a
reproducing session, then isolate among the three suspects (scissor,
RW coherence, open-pass commit) with minimal reproducing draws; fix in
the Metal V2 surface with the narrowest change. Decision: investigate
before changing — the stack serves multiple consumers, and a scissor
fix that breaks another client's viewport handling would be a larger
regression than the gap itself.

## Verification & Guardrails

- Real-machine check: QQ 7.0.6 renders fully (chat list, media, and
  overlay regions all present) with the GPU process on the Metal V2
  backend; a second Electron app spot-checked for no regression.
- Existing GPU gates stay green (GPU-002 scans; `check-kc-gates.py` for
  image changes).
- Guardrail: the evidence capture (trace of the reproducing session) is
  part of the ticket record — conclusions cite the capture, not
  impression.