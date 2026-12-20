# Phase 2 Architecture Specification

## 1. Baseline and scope

The active baseline is v13.20-stagec-0098b-fix14-21g on the Native Metal V2 ws-on path.

- RAM image SHA-256: 7a9253774d7276723ea9d504e09691d196860c5829be9d5eda5497e4dc68444d
- GPU binary SHA-256: b580e735ecee488ded2de383b3da1c3aa3510f2eafe9aa9be6f49fd3f488147e
- ws-off is the translation path and is excluded from this Native V2 phase.
- Performance target: Geekbench 7 GPU Compute / Metal score above 20,000. A reproducible baseline score is pending.
- fix15/fix16 outputs and later audit material remain quarantined in .archive-post-fix14-20261219/.
- Debian build source HEAD is 5ba8df86d8957842d5f6e7a26b22b492b1e2746e.

The BO/fence first-closure L1 contract is locked in `docs/handoff/bo-lifetime-fix14-21g/L1-LOCK.md`. Other Phase 2 surfaces remain planning items.

## 2. Ownership

The GPT Lead owns the cross-module public headers, IOKit and DART page-table lifetime rules, and GPU/NPU asynchronous synchronization state machines. Workers implement L2 code against those locked contracts. Workers cannot edit this file or TASKS.md.

## 3. L1 contract surfaces

### 3.1 Public resource and ownership contract

Every imported or allocated GPU resource has one owner, one explicit lifetime state, and one retirement fence. The public header must expose resource identity, mapped address or IOSurface identity, access mode, cache/coherency mode, submission fence, and retirement state. A resource cannot be destroyed while a command buffer, copy operation, or client IOSurface reference can still observe it.

Imported resources must identify whether the backing object is direct, shadow, staging, or bounce storage. The import path must make read/write permissions explicit and must record the copy-in and copy-out obligations. No L2 implementation may infer ownership from a token value alone.

### 3.2 IOKit and DART lifetime contract

DART mappings are created before GPU submission, remain valid through the last hardware fence, and are unmapped only after retirement has observed completion. Page-table updates and invalidation operations require the barrier callback defined by the L1 header. Failure paths release mappings in reverse acquisition order and preserve the retirement record for diagnostics.

The L1 state machine is unmapped -> mapped -> submitted -> retiring -> retired -> unmapped.

Only the owning queue may advance a resource state. Duplicate retirement, early unmap, and submission after retirement are errors recorded with the resource id and fence id.

### 3.3 GPU asynchronous synchronization contract

A submission carries a monotonically increasing sequence number, an execution fence, and a client-visible completion fence. CPU publication, GPU submission, WindowServer handoff, and retirement are separate events. Memory barriers are attached to the transition that requires them, rather than inferred from logging or polling.

The required order is:

1. Make command and resource writes visible to the GPU.
2. Submit PM4 and record the execution fence.
3. Publish the client-visible surface only after the required GPU fence condition.
4. Retire and release imported or shadow storage only after the completion fence.

Timeout and reset paths must mark the submission failed, wake waiters, and release every object exactly once.

### 3.4 NPU asynchronous synchronization contract

FastRPC, QNN, DMA-BUF, and VTCM operations use the same explicit ownership model. DMA-BUF attachment, map, submit, completion, and detach are separate states. A VTCM lease is held until the remote completion event is acknowledged. Cancellation must drain or invalidate outstanding remote handles before releasing the backing buffer.

## 4. Phase 2 implementation surfaces

- PM4-A830 command encoding and submission in package/PianoA830/adreno830 and the Native Metal V2 support tree.
- IR3 Gen8 shader metadata, compiler bridge, and pipeline cache.
- Hexagon NPU FastRPC/QNN bridge and DMA-BUF/VTCM ownership.
- Existing NativeGopDisplay, PianoA830 SMMU/fence, PianoVideo, and host-test infrastructure.
- CPU scheduling and energy instrumentation remain isolated from GPU/NPU ownership changes.

## 5. Evidence and review gates

Every task must list complete context files and upstream references. Local host tests and static checks run before review. The only external architecture review is the serial web agx Carbon channel, used by metal-graphics after material collection. The raw response is saved verbatim in reviews/TASK-xxx.md with a first line of STATUS: APPROVED or STATUS: CHANGES_REQUESTED.

A worker that fails twice against the same compiler error, panic, deadlock, or test failure stops editing, rolls back its dirty patch, and writes the complete failure to bugs/TASK-xxx.md.

## 6. Inventory questions pending source inspection

The existing inventory identifies fence/SMMU modules and host-test entry points. Their presence does not establish runtime correctness. Source-to-release correspondence must be verified because a clean source tree and a pinned fix14 binary alone cannot establish reproducibility. The initial audit must establish whether those paths share compatible ownership and ordering contracts. The highest-priority unknowns are imported-resource ownership, PM4/IR3 interface boundaries, IOKit/DART teardown ordering, and DMA-BUF/NPU completion synchronization. Existing TODOs are evidence of gaps to inspect, not implementation instructions.



## 7. Observed source inventory and Wave 0 gates

The following paths were read during initialization. They identify existing material, not a claim that it reproduces the pinned release.

| Area | Existing material | Verification gap |
| --- | --- | --- |
| Metal shared ABI | docs/native-metal-v2/include/nmv2_contract.h | Existing revision 3 contract must be reconciled with the release build and backend ABI before locking a new header |
| PM4 and IOKit | docs/native-metal-v2/pm4_a830/src/nmv2_pm4_encoder.c and nmv2_transport_iokit.c | Validate imported BO ownership, async free and timeout teardown against kernel retention |
| IR3 | docs/native-metal-v2/ir3_gen8/src/nmv2_ir3_gen8.c | Matching Mesa revision, generated headers and compiler/link prerequisites must be pinned |
| Metal SPI | docs/native-metal-v2/metal_spi/src/ | Earlier modular implementation exists alongside the reference NativeMetal tree, active build entry point needs provenance evidence |
| Kernel submit/VM/SMMU | package/PianoA830/adreno830/NativeAdrenoSubmit.h and kits/ArmSmmu4K/ArmSmmu4KProgram.c | Existing fence, replay, TLB sync and retain-tables policies require source-grounded review |
| NPU | docs/handoff/hexagon-npu/ | Research and architecture documents are present, a completed production NPU bridge was not established in this scan |
| CPU | docs/handoff/cpu-perf/patches/ | Three header-only draft modules and historical test evidence exist, production integration remains unverified |
| g4-v5 | Worker seat exists | No g4-v5 branch in the two inspected local repositories, exact module/branch is an allocation prerequisite |

TASK-TEST-000 records the original Intel MacBook host limitations. All current compilation and testing was rerun on Debian `piano@piano-debian`, the same tablet in Debian mode. TASK-TEST-001 records 8/8 focused Adreno tests passing in both upstream and `ADRENO830_MACOS` modes, PM4 passing all five checks, and IR3 passing all build and round-trip checks. Its full-suite record keeps the unpublished-register-fixture, Linux format-warning, firmware-kit, and P1 wire-performance failures explicit. These records do not demonstrate driver lifetime bugs.

The initial Carbon attempt returned permission error 1061 with no text. A second attempt was cancelled after a prolonged stream without a complete response. The reviewer had submitted before the local-test and pinned-ref prerequisites passed. Its packet also omitted relevant implementation function bodies. reviews/TASK-REVIEW-000.md is a Lead process-gate record, not a Carbon verdict. Any later submission must pass the original test gate, carry a complete implementation/upstream packet, verify the actual requested model identity, and retain raw output.

The user explicitly requested complete checked-out source trees for sqlsec/Snapdragon-Hackintosh and gdsjzh/SnapMetal. Their remote URLs, commits, licenses and file manifests are part of TASK-REFS-000 acceptance. Independent verification checked all 602 manifest entries: 486 files at sqlsec/Snapdragon-Hackintosh commit `5057ceb07ad04c1c72740349e64fd7367c243d57`, 76 files at gdsjzh/SnapMetal commit `53445e2f3e472af56f0b0c6500beea27c579d9a6`, and 40 pinned Mesa/Linux/XNU source files. All paths exist and recorded byte counts and SHA-256 values match. Canonical trees and provenance are indexed in `refs/INDEX.md` and `docs/handoff/upstream/TASK-REFS-000.json`.

Login recovery was verified by opening Gemini in Google Chrome, waiting 16 seconds, then syncing the browser session. agx reported logged-in status, usable WebChannel signature cookies, Carbon ultra and Neon pro availability. TASK-REVIEW-001 contains the passing Debian focused checks and the full-suite observations. Following the user's scope correction, this entry audit uses the established build loop and selected regression gate. Additional full-suite defects are tracked separately in the existing bug records. The first review network request returned HTTP 502 and an empty body.

## 8. Locked first closure — BO lifetime and fence retirement

The 2026-12-20 source-grounded lock is `docs/handoff/bo-lifetime-fix14-21g/L1-LOCK.md`. It limits the active change to the fix14-21g ws-on kernel submit/VM/fence path and the matching Debian F1 transport/FFI path. The lock preserves NativeAdreno ABI v2, the 3104-byte submit request, and both active `nmv2_contract.h` variants. It requires retryable partial retirement, matching-fence `last_use` clearing, zero-skipping modular fences, conservative transport retirement, ownership retention on free/close failure, and Debian-only verification.

Upstream evidence does not establish a drop-in BO/free implementation for this NativeMetal transport. The pinned OnePlus Adreno830 fork provides a useful source comparison for partial retirement and fence helpers. Snapdragon-Hackintosh's X1 path uses native NativeMetal plus Mesa IR3, but its kernel-side code does not own the same BO job references. SnapMetal has no matching BO-retirement implementation. These are behavioral references only. The comparisons and limitations are recorded in `docs/handoff/upstream/TASK-BO-LIFETIME-REFS-001.md` and `TASK-BO-LIFETIME-NATIVE-REFS-002.md`.

## Monorepo hygiene

## Monorepo Git hygiene (mandatory)

- `main` stays clean and protected: work on `feature/*` / `fix/*`
  branches, merge via clean commits only.
- Before any build: `git status --porcelain` must be empty
  (`--check-git-clean`). Before any device boot: run
  `python3 tools/check-kc-gates.py` — the 5 KC/image binary hard
  gates must all pass.
- Before any push: run the zero-leak scan and
  `python3 tools/repro-check.py`. No uncommitted patches, no
  proprietary blobs/binaries/`.o`/`.bak`, no personal paths.
- First-party monorepo only: drivers in `drivers/`, Metal V2 in
  `metal-v2/`, kernel in `k27/`, toolchain in `tooling/`, configs
  in `configs/`, entry points in `tools/`. No `src/` submodule
  dependency remains; upstream provenance is attribution only.
