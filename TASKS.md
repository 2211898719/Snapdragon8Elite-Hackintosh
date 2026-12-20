# Phase 2 Task Plan

Status: active. The user authorized autonomous work on the BO/fence first closure. Its L1 contract is locked in `docs/handoff/bo-lifetime-fix14-21g/L1-LOCK.md`. Unrelated Phase 2 cards remain inactive until their scope and file locks are set.

## Global rules

- Baseline: v13.20-stagec-0098b-fix14-21g, Native Metal V2 ws-on.
- ws-off is the translation path and is outside the current target.
- Workers use Pi qwen4-35b-a3b. Only metal-graphics may call agx for the authorized serial review.
- Workers cannot modify SPEC.md or TASKS.md.
- Every implementation task must read the complete files listed in Read Context Files before editing.
- Every implementation task must obey its Allowed Write Files whitelist.
- At most five Workers may be running globally, including research, review and testing. One of eight hard slots remains free.
- After two failures against the same failure, stop, roll back, and write bugs/TASK-xxx.md.

## Wave 0 - inventory and review preparation

### TASK-REFS-000 - complete upstream source inventory

- Owner: metal-refs
- Mode: read-only source retrieval and indexing. No code changes.
- Read Context Files: /Volumes/project/piano-macos/SPEC.md, /Volumes/project/piano-macos/AGENTS.md, /Volumes/project/piano-macos/refs/INDEX.md, and existing files under /Volumes/project/piano-macos/refs/.
- Upstream Reference: Mesa freedreno, turnip, ir3, adreno_pm4.xml, Linux mainline drm/msm and drivers/misc/fastrpc.c, Asahi agx, Apple xnu/IOKit, Snapdragon 8 Elite open-source repositories and a complete checked-out file tree of https://github.com/sqlsec/Snapdragon-Hackintosh and https://github.com/gdsjzh/SnapMetal, each pinned to a commit. Trace Snapdragon-Hackintosh direct upstream repositories through README, .gitmodules, notices and source comments, and record the source chain for GPU/CDSP/IOKit/display references.
- Allowed Write Files: /Volumes/project/piano-macos/refs/** and /Volumes/project/piano-macos/docs/handoff/upstream/**
- Deliverable: complete-file manifest with source URL/revision, local path, byte count, and SHA-256. Record unavailable sources explicitly. Do not use agx.

### TASK-REVIEW-000 - deterministic Carbon entry audit

- Owner: metal-graphics
- Mode: collect source text, run existing local checks, then make one serial agx Carbon review request after applicable local tests pass and refs are pinned. An authentication error stops submission retries. No code changes.
- Read Context Files: /Volumes/project/piano-macos/SPEC.md, /Volumes/project/piano-macos/AGENTS.md, relevant complete public headers under drivers/NativeGopDisplay and package/PianoA830, and the pinned complete source trees under refs/mesa/, refs/linux/, refs/xnu/, refs/sqlsec-Snapdragon-Hackintosh/, and refs/gdsjzh-SnapMetal/.
- Upstream Reference: use the complete matching files from refs/ and cite their revision in the packet.
- Allowed Write Files: /Volumes/project/piano-macos/reviews/TASK-REVIEW-000.md and /Volumes/project/piano-macos/docs/handoff/review-material/TASK-REVIEW-000/**
- Deterministic packet: SPEC contract, complete associated headers, complete relevant upstream functions, and git diff -U25. Keep the raw packet within 15K-40K tokens. Do not summarize code in place of source text. Save agx output verbatim, with the required STATUS first line. Verify Carbon, webchannel, max effort, and no concurrent agx request.
- Review focus: memory barriers, IOKit/DART and AGX lifetimes, PM4-A830 command flow, IR3 Gen8 interfaces, imported-resource ownership, and async deadlocks.

### TASK-TEST-000 - existing test inventory

- Owner: metal-cpu-tester
- Mode: execute existing host tests against unchanged source, with all generated outputs under the allowed evidence directory.
- Read Context Files: /Volumes/project/piano-macos/SPEC.md, /Volumes/project/piano-macos/AGENTS.md, existing host test entry points under drivers/**/tests and docs/native-metal-v2/**/build_host.sh.
- Allowed Write Files: /Volumes/project/piano-macos/reviews/test-evidence/TASK-TEST-000/**
- Deliverable: exact commands, exit status, logs, tested source hashes and explicit missing prerequisites. No agx calls.

### TASK-TEST-001 - Debian project-entry verification

- Owner: Lead-controlled Debian run.
- Mode: execute the normal `tooling/k27/run-a830-host-tests.py` entry point on `piano@piano-debian` with the pinned AdrenoFirmware checkout and strict native compiler wrapper.
- Result: 8 focused tests passed in upstream mode and 8 passed in `ADRENO830_MACOS` mode. PM4 and IR3 component checks also passed.
- Evidence: `reviews/test-evidence/TASK-TEST-001/result.md`, with exact logs and environment manifests in the same directory.
- Full-suite limitations: the unpublished register export, two Linux format warnings, the absent firmware overlay in the unsupplemented run, and the existing P1 wire performance assertion remain recorded. No source was changed.

### TASK-TEST-001 follow-up repair cards

- Format-check scope is `package/PianoA830/adreno830/Adreno830Start.cpp`. Read Context Files are this complete translation unit, `tests/test_a830trace.cpp`, `tests/test_start.cpp`, `bugs/TASK-TEST-001-format.md`, and the complete strict full-suite compiler log. The repair must preserve format checking in both Debian host modes. Public headers remain Lead-owned.
- P1 wire scope requires the read-only diagnosis of `tests/test_p1wire.cpp`, `tests/XnuMemoryFixture.h`, and the complete wire-worker portion of `NativeAdrenoMemory.cpp`. The raw performance assertion, process exit behavior, and mocked parallelism must each have explicit acceptance criteria. A production worker-state-machine change requires a Lead-owned L1 contract. The pending task has no source write whitelist yet.
- These additional full-suite investigations remain defect follow-ups. The user corrected the preparation scope to the established Debian build loop, and the selected core regressions, PM4 and IR3 have passed. The entry Carbon review can proceed on that evidence.

### TASK-REVIEW-001 - bounded entry audit

- Owner: metal-graphics, Pi qwen4-35b-a3b.
- Mode: one serial Carbon request against the deterministic original-source packet.
- Read Context Files: AGENTS.md, SPEC.md, docs/handoff/review-material/TASK-REVIEW-001/readiness.md, manifest.json, packet.part01.txt, packet.part02.txt, and reviews/test-evidence/TASK-TEST-001/result.md. Both packet parts contain complete included headers and functions.
- Upstream Reference: the pinned Linux submission-retirement and cache-synchronization functions identified in the packet manifest. Full Mesa/Linux/XNU and requested GitHub trees remain indexed in docs/handoff/upstream/TASK-REFS-000.json.
- Allowed Write Files: reviews/TASK-REVIEW-001.md and docs/handoff/review-material/TASK-REVIEW-001/agx-*.
- Local gate: the selected Debian project regressions passed 8/8 in both modes, and PM4/IR3 component checks passed. The user's latest scope correction keeps additional baseline full-suite issues as recorded defect follow-ups.
- Packet coverage: PM4/IOKit transport, IR3 compiler/ABI, and kernel submit-retirement boundaries. Deep VM/SMMU internals and a production NPU bridge require later focused tasks.
- Deliverable: raw agx JSON, original verdict text, identity/status validation, and exact failure evidence if the external service fails.

## Wave 1 - BO/fence L1 lock and implementation (active)

The Lead locked the BO/fence contract in `docs/handoff/bo-lifetime-fix14-21g/L1-LOCK.md`. The lock preserves NativeAdreno ABI v2 and both active `nmv2_contract.h` variants. Workers may implement only their assigned L2 files and tests. They may not edit the locked public headers, `SPEC.md`, or `TASKS.md`.

### TASK-BO-LIFETIME-001 — BO ownership and fence retirement closure

- Owner: `metal-phase2` for implementation, `metal-cpu-tester` for independent regression tests, `metal-refs` for missing test-source archival, and `metal-graphics` for post-implementation review.
- Baseline: fix14-21g Native Metal V2 `ws-on`. Do not use `ws-off`, later fix15/fix16 output, or the mismatched `docs/native-metal-v2` transport source.
- Read Context Files: `SPEC.md`, `TASKS.md`, `AGENTS.md`, `docs/handoff/bo-lifetime-fix14-21g/L1-LOCK.md`, the three provenance/upstream reports listed there, the complete kernel `NativeAdrenoSubmit.{h,cpp}`, `NativeAdrenoVm.{h,cpp}`, `NativeAdrenoRing.{h,cpp}` and assigned tests, the locked transport headers under `docs/handoff/bo-lifetime-fix14-21g/locked-headers/`, the complete active transport source mirrored at `docs/handoff/r916-prep/w2-metal-v2/work/B6-3a/source-snapshot/pm4_a830/src/nmv2_transport_iokit.c`, and the pinned OnePlus comparison files under `refs/onepluspad-2pro-macos/drivers/soc/gpu/Sm8750Gpu/adreno830/`. Read each assigned file in full before editing.
- Upstream Reference: OnePlus Adreno830 commit `9cf8c02e…` for retire-prefix and fence helper comparison. Linux DRM/MSM and NativeMetal/X1 sources are behavioral references only as described in `TASK-BO-LIFETIME-REFS-001.md` and `TASK-BO-LIFETIME-NATIVE-REFS-002.md`. Do not transplant a different ABI or translation path.
- Implementation Allowed Write Files: kernel `NativeAdrenoSubmit.cpp`, `NativeAdrenoVm.cpp`, `NativeAdrenoRing.cpp`; Debian active `.../vendor_nmv2/src/nmv2_transport_iokit.c`, `.../transport-a830-ffi/src/nmv2_transport_a830_ffi.c`, and `.../rust/backend-xnu-adreno/src/a830_ffi.rs`; plus `docs/handoff/bo-lifetime-fix14-21g/implementation/` for patch, hashes, and integration notes. The exact absolute Debian paths are in the provenance report. Do not write headers, `nmv2_contract.h`, tests, immutable source snapshots, `SPEC.md`, or `TASKS.md`. Do not compile, test, invoke agx, or operate the tablet.
- Regression Allowed Write Files: kernel `tests/test_submit.cpp`, `tests/test_vm.cpp`, and `tests/test_userclient.cpp`; Debian test-only harness under `~/piano-macos-build/native-metal-v2/f1-stage-c-work/unixnu-nativemetal/cpp/transport-a830-ffi/tests/bo_lifetime_host/`; and `docs/handoff/bo-lifetime-fix14-21g/tests/` for test plans, patches, hashes, and evidence. The separate Debian staging `native-metal-v2/src/pm4_a830/tests/test_pm4_a830.c` fixture may still run as a component test, but does not establish coverage for the active F1 transport sources. Do not change production source or headers.
- Lead-owned host-test seam: only `NativeAdrenoRing.h` and `NativeAdrenoMemory.h` may carry `ADRENO830_HOST_TEST`-guarded friend declarations (`NativeAdrenoRingTestAccess` and `NativeAdrenoMemoryTestAccess`). These declarations add no fields and are absent from production builds. Tester may define the friend helpers in test files but may not edit headers.
- Reference archival Allowed Write Files: `refs/piano-fix14-21g-active/` and `docs/handoff/bo-lifetime-fix14-21g/`. Archive and SHA-verify the Debian staging PM4 test source and any FFI caller source needed for review. No code changes, builds, or tests.
- Validation/review sequence follows the user's workflow: after implementation and test diffs are ready, run the applicable build and regression tests on Debian. If a test fails, send the fix back to the owning developer/tester and preserve the exact logs. Submit no AGX request until the local gate is green. Then `metal-graphics` prepares the deterministic original-source packet and performs one serial AGX Carbon final review. Qwen does not issue the final review decision; archive the AGX response verbatim.
- Review outcome: `reviews/TASK-BO-LIFETIME-001.md` is `STATUS: CHANGES_REQUESTED` from the actual Carbon web response. The full AGX text is archived verbatim. Track fixes against that artifact; do not treat the earlier empty CLI JSON as a final review.
- Production correction report: `metal-phase2` reports Carbon findings 1–12 fixed or disproved in its allowed sources (report `x38tuqacst44bgeqcqte201g`); no compile/test has run. Lead synchronized the three active transport/FFI headers and three kernel headers from the locked copies to Debian, with exact before/after hashes in `docs/handoff/bo-lifetime-fix14-21g/header-sync-2026-12-20.md`. Tester’s correction patch and active transport harness are still pending.
- Follow-up ownership and write locks remain within the original Wave 1 assignment. `metal-phase2` owns all production corrections from Carbon findings 1–12. It may edit only the three kernel `.cpp` files, the three active Debian transport/FFI files listed under Implementation Allowed Write Files above, and the existing `docs/handoff/bo-lifetime-fix14-21g/implementation/` archive. Do not edit headers, source snapshots, tests, SPEC, TASKS, or device state.
- `metal-cpu-tester` owns test-only corrections from Carbon findings 13–14 and the linked production invariants. It must apply its kernel test patch to the real kernel test files and add active-F1 transport/FFI host tests under the new harness directory above. The older PM4 staging fixture cannot be presented as proof for the active transport. Do not edit production source or locked headers.
- Both follow-ups remain read-only with respect to locked headers, SPEC, TASKS, source snapshots, and device state, except for the Lead-owned conditional host-test friend declarations documented in `L1-LOCK.md`. The Lead updates `HEADER-SHA256SUMS` and syncs those exact headers to Debian before tests.
- Build/test host: Debian `piano-debian` (`piano-debian`) only. The MacBook is for orchestration, source review, and evidence archival. Later device acceptance is RAM boot only with no `fastboot flash`.
- Acceptance: satisfy all invariants and regressions in `docs/handoff/bo-lifetime-fix14-21g/L1-LOCK.md`. Archive exact patches, source hashes, commands, logs, exit status, and generated artifact hashes inside this project. Preserve unrelated worktree state.

#### TASK-BO-LIFETIME-001 · Debian regression handoff, 2026-12-20

This handoff supersedes the pending-work notes above for active F1. The older green harness used transport d3518be1 and main test 7a4c2bde. The input below has no test verdict. Preserve it separately from both the old run and the next revision.

- Read Context Files and Upstream Reference are the full files and revisions listed for this task above, plus the Debian active F1 files below, the locked headers, and the validation report under tests/validation-2026-12-20/REVALIDATION-REPORT.md. The Debian inputs take precedence over historical copies.
- The following narrower Allowed Write Files supersede the broad task scopes for this pass. Paths under cpp refer to ~/piano-macos-build/native-metal-v2/f1-stage-c-work/unixnu-nativemetal/cpp on piano-debian. Evidence paths are relative to docs/handoff/bo-lifetime-fix14-21g on the MacBook.
- metal-refs retains exclusive writes to tests/validation-2026-12-20/post-review-candidate/ and its adjacent matching archive and manifest. Verify all eleven inputs against the frozen hashes below. Preserve existing evidence.
- metal-phase2 owns only cpp/transport-a830-ffi/vendor_nmv2/src/nmv2_transport_iokit.c, a byte-identical before-image in ~/bo-lifetime-validation/pre-review-b5/production/, and implementation/close-claim-* evidence. Reject stale trim selections, protect fully claimed buckets, match pending claims by handle and fence, bound growth, and enforce the locked CLOSING contract. Close drains transport-owned cached BOs before the final empty check. Preserve retry state and retirement proof.
- metal-cpu-tester owns only the six listed files in cpp/transport-a830-ffi/tests/bo_lifetime_host/, before-images in ~/bo-lifetime-validation/pre-review-b5/harness/, new Debian output under ~/bo-lifetime-validation/close-claim/, and tests/validation-2026-12-20/close-claim/ evidence. Exercise reservation OOM, claimed-bucket concurrency, CPU remapping, exact free counts and zero cached bytes, close without manual trim, and a retired batch exceeding 129 BOs. The submit BO counts toward the 16-entry limit of its 4 KiB bucket.
- Save and verify each before-image prior to the first edit. Archive changes as reproducible diffs. Preserve both original GREEN logs and source snapshots. Keep builds on Debian and wait for the corrected source hash before validation. Only metal-graphics may submit one Carbon review after the applicable Debian gates pass. No reboot, ESP changes or flash in this pass.

**Debian input hashes before this pass**

| File relative to cpp | Bytes | SHA-256 |
|---|---:|---|
| `transport-a830-ffi/vendor_nmv2/src/nmv2_transport_iokit.c` | 90352 | `b5b892041efefe22d66b17af28f16a08469f6a8259387a89b19d227a19f757e9` |
| `transport-a830-ffi/src/nmv2_transport_a830_ffi.c` | 18143 | `941d462a8e1a0079e6ffd0e460751d30de4cca8e71ac30f464d9fff438f0b1a3` |
| `transport-a830-ffi/vendor_nmv2/include/nmv2_transport.h` | 17616 | `d1d59f23460398b94f625618ccabe7619924941b640b394837499c9c438aba97` |
| `transport-a830-ffi/include/nmv2_transport_a830_ffi.h` | 6042 | `b400afe5380ac862aebc2837110be9d57cd24c33d58202015b7dfe99c761c74b` |
| `pm4-a830/vendor_nmv2/src/nmv2_pm4_encoder.c` | 299876 | `6d894f8a46c308b820da3e8e3f4c864f5c9d464dd8f19dff94c10e8a1f3350c5` |
| `transport-a830-ffi/tests/bo_lifetime_host/README.md` | 1654 | `f9dc80cb7a2e599198ebf6f4c239b9b435f90fda9825fb4fcdc4147cd07dcfb2` |
| `transport-a830-ffi/tests/bo_lifetime_host/bo_lifetime_host.c` | 14367 | `8b109dba269319f59b9965ba577787ba08bcfaf1429bed8268dd75225068e134` |
| `transport-a830-ffi/tests/bo_lifetime_host/build_host.sh` | 1598 | `574f377983ad56244bed0c9c0f0ae55ad5dadf721158e2ff5c9ce0aa90ad2b2f` |
| `transport-a830-ffi/tests/bo_lifetime_host/calloc_wrap.c` | 525 | `8abf1fdcddb335c1dd63153b5d072ef1a92d6f3864c17f3854ad0f4ce15bec82` |
| `transport-a830-ffi/tests/bo_lifetime_host/harness_backend.c` | 10725 | `75afa9718ce9e02a36148a0fd51617cdee942270b4b9c8fb428850614e80635c` |
| `transport-a830-ffi/tests/bo_lifetime_host/harness_backend.h` | 900 | `1eee0b5f31c12647f2a331ea209437cb0eae23a9f6ebba750b3bd41d7360a87b` |

**Revision for Debian regression**

The 11 archived files in `post-review-candidate.tar.gz` match the frozen inputs above. The archive SHA-256 is `1a5ffd40546edadb240889182b0e6b74ed7b7cc4380f5020fccba131065d9c8c`. Applying `implementation/close-claim-fix.diff` to the archived transport reproduces the active Debian SHA-256 `3eaeddb04f74806574aac7269dacaa5b0ae6d2b223fcf50696b2c2eee4ae23a4`. The tester may build and run this revision after the harness changes are ready. Preserve the before-images and record the exact tested hashes and exit codes in the separate close-claim evidence directory. The frozen snapshot itself remains untested. Carbon remains on hold pending successful regression.

**Close-claim regression result (2026-12-20, Lead-checked)**

Debian `bo_lifetime_host` against production `3eaeddb0…` reports BUILD_EXIT=0 and RUN_EXIT=0, with all 14 cases passing under `-Wall -Wextra -Werror`. The binary SHA-256 is `28e40213…`. Evidence is in `tests/validation-2026-12-20/close-claim/` (report `t29l47jgqd7wzuemlcs1lylq`). Kernel dual-mode GREEN is reused from `REVALIDATION-REPORT.md` with matching pins and was not re-executed. Kernel ring-issue wrap and mid-job quarantine release remain uncovered and are recorded as follow-ups. The local gate is green. `metal-graphics` may now submit exactly one serial AGX Carbon re-review covering transport `3eaeddb0…`, the current kernel `.cpp` files, the close-claim harness and the L1 lock. Archive the verdict verbatim in `reviews/TASK-BO-LIFETIME-001.md` as a new round, and keep the earlier CHANGES_REQUESTED round intact.

**Carbon Round 2 (2026-12-20 07:00): `STATUS: CHANGES_REQUESTED`**

The verdict comes from Carbon High on webchannel (conversation `c_9096146c745a16b2`). The CLI returned an empty body, so the full text was pulled read-only with `/export` and archived verbatim as Round 2 (reviewer report `p2mgyacul0i01o4r67e3jrnz`).

- Round 1 findings 6, 9 and 10 are fixed. The others are partially fixed or still present.
- New proven failures 1–4 are production defects.
- New failure 5 says the packet omitted changed helpers and the test diffs.

Ownership:

| Owner | Work | Notes |
|---|---|---|
| `metal-phase2` | All production items | Uses the existing implementation write lock. Fixes for the sentinel and wrap in `NativeAdrenoFenceSeq.h` are guarded at the call sites in `.cpp`. Locked headers do not change. |
| `metal-cpu-tester` | Findings 13 and 14 test coverage and the new invariants | Starts after the prebuild finishes. |
| `metal-graphics` | A packet generator for Round 3 | The generator emits every changed function and its callees, the full test diffs and the evidence hashes. Round 3 is submitted only after the Debian gate is green again. |

The prebuilt image is now a pipeline dry run only. It is not a boot candidate.

**KC drift root cause (2026-12-20, metal-refs `fxp54m8l9ica2g6cvjstp8i9`, `docs/handoff/kc-drift/ROOT-CAUSE.md`)**

The KC link failed because the keep closure gained `AppleSEPManager`. The working-tree `ARMPlatformStandIn.json` lost its SEPManager `stands_in_for` entry. SEPManager references `_gIOPlatformRootUnmountActionKey`, which the fix13 kernel does not define. The Lead approved restoring that one line, which returns the build to the fix14 keep set of 60 kexts.

The baseline seed `8ce07faa…` is recoverable on Debian through `tooling/persist/base-seed.py`. Seed staging must use this Debian-native path. The prebuild seed `7ebfe238…` from the MacBook run is void.

The live GitHub search was not completed because the plugin authorization failed. Re-run it when the plugin is available.

`metal-cpu-tester` owns the KC repair and the 120Hz candidate image, which start after the Round 2 tests. That work runs only on Debian. The candidate is not booted until review passes.

**Round 2 regression (2026-12-20 07:43, Lead-checked; tester report `mrpe81f7e01iq3cw9jkpvnmk`; evidence in `tests/round2/`)**

All builds and runs were on Debian.

| Run | Result |
|---|---|
| `bo_lifetime_host` GREEN | 21/21 pass, BUILD and RUN exit 0 |
| Kernel focused tests GREEN | 3/3 pass in both upstream and ADRENO830_MACOS |
| Red check on pre-round2 sources | Fails as expected |

The tested hashes are Submit `fa2c8184…`, Vm `d5674046…`, Ring `9808c73c…`, transport `3dc0a731…` and FFI `38ab9744…`. The A3 `cache_insert -1` path is covered only indirectly. The Lead authorized the Carbon Round 3 review by `metal-graphics` (Gemini Carbon runtime).

**Carbon Round 3 (2026-12-20 07:57): `STATUS: CHANGES_REQUESTED`** (reviewer report `j8w9dpi3ovnedgyqnyobf1tr`)

Most kernel items are fixed. The remaining work is R1-5 (replay), R1-7/8/11/12, R2-A3 (`out_vcount`) and New-1–4, which cover FFI close and free retirement proof, CLOSING gates and atomic `m3` loads. `metal-phase2` fixes them directly on Debian. `metal-cpu-tester` adds the Round 3 tests after the candidate image is done.

**User decision (07:58):** after the Round 2 candidate image is built and verified, run a RAM-boot smoke test on the device before Carbon approval. The purpose is to check the black windows in Maps and Torchlight early. Round 3 fixes continue in parallel. The reboot to fastboot happens only after the Debian-side edits are saved, because Debian runs on the same tablet. RAM boot only, no flash. Fall back to fix14-21g if needed.

**Carbon Round 5 (2026-12-20 09:35): `STATUS: APPROVED`** (reviewer `metal-graphics` · Gemini Carbon, report `ebr1ixsrj7uzl4vv510m5yq0`)

- All 12 remaining Round 4 items (`R1-7`, `R1-8`, `R1-12`, `R1-14`, `R3-New-2`, `R3-New-4`, `R4-New-1`, `R4-New-2`, atomic `ctx->closing`, `INV-1/2/3`) are **FIXED**, with **0 regressions** across all prior FIXED items.
- L1 Amendment A1 (`nmv2_transport.h` `d1d59f23 → bb4dc641`) is **ACCEPTABLE** (zero ABI/layout impact); `ensure_m3` concurrency/lock-order fix is **SOUND** by static proof.
- Approved source hashes (Debian & MacBook verified, `tools/repro-check.py` exit 0):
  - `NativeAdrenoSubmit.cpp`: `580fce313b1c9e55a4e3f452cb42de799247c81aa89c6f45b12c66010f03940e`
  - `NativeAdrenoVm.cpp`: `d5674046bc0424a38c2da57c55c173d7ae114d5d6fa832180ae79251c1a27fd6`
  - `NativeAdrenoRing.cpp`: `9808c73c026ab11b173790d83ad7be310d9fd35edbea3816533305cf642713cb`
  - `nmv2_transport_iokit.c`: `57d5f084fa956fd1d7a5fc5b34ec81ad767ca68bcd20c71c75a6bca52519770e`
  - `nmv2_transport_a830_ffi.c`: `a58b10cc4b9d437c523fea9d98a8e2c5b0725a1f061e6781fea485f5a0beb84e`
  - `nmv2_transport.h` (locked, Amendment A1): `bb4dc641af9f144dc9b13bdec03b9730a030e21e892aeab6e93e48ffdf735b39`
- Verdict archived verbatim in `reviews/TASK-BO-LIFETIME-001.md` (`## Round 5`) and `docs/handoff/bo-lifetime-fix14-21g/review-r5/round5-verdict.md`.
- Local builds remain **paused** per user instruction until explicitly resumed.

## Later Phase 2 Wave — inactive

### TASK-TESTKIT-001 — generic test image for the user's own teammates (user decision 2026-12-20)

- **Audience:** the user's internal teammates, for testing only. Their Xiaomi Pad 8 Pro tablets **have never had macOS installed**.
- **Build:** one generic test build. It uses a virtual serial number, MLB and Wi-Fi/BT MAC, and never the user's real identity. The identity comes from a port of the X1 author's `reference/Snapdragon-Hackintosh/tools/gen-identity.py` (MIT, with attribution kept). Following its principle, each copy gets its own random identity written to an uncommitted `config/machine.env`. 120Hz only. RAM boot only, never flashed.
- **Prerequisite:** the generic build is released only after the user's own on-device smoke test passes.
- **Step 1:** `metal-refs` runs a read-only feasibility study, delivered in `docs/testkit/FEASIBILITY.md`. It answers three questions:
  - Can a fresh device boot to the desktop by RAM boot alone, without writing to UFS?
  - Where is the virtual identity injected, and how does it affect iCloud and networking?
  - What do testers need beforehand (bootloader unlock, ROM version)? The user says the stock ROM can be **OS3.0.303.0 or OS4.0.5**. The study checks the boot dependencies for both versions. **The user's own tablet currently runs OS4.0.5, and fix14-21g RAM-boots and runs on it (user confirmation 2026-12-20).** OS4.0.5 therefore counts as verified on a real device. The OS3.0.303.0 pins only record where the firmware files were extracted from.
- **Tester device facts (user-provided 2026-12-20):** the user's own tablet was on **OS4.0.5** when Ubuntu was installed, so the yzddmr6 Ubuntu installer works on OS4.0.5. Teammates' **storage capacity is not fixed** (various UFS sizes), and **RAM comes in three versions: 12 / 16 / 24 GB**. The test package and persistent-disk path must therefore detect each device's partition layout and RAM size. The current layout and LBA computation are only for the 512 GB reference unit (upstream G10). Whether separate profiles are needed per RAM size depends on `docs/testkit/PERSISTENT-DISK.md` (TASK-TESTKIT-002). **Correction (Lead, Debian read-only check, 09:10):** the user's device has **24 GB RAM and a 1 TB UFS** (sda 983.4G). **It boots through UniXNU (user correction: not SunUEFI; only the partition names contain sunuefi)**. Partitions: userdata 128G / sunuefi_esp 2G / sunuefi_root 128G (Debian root on UFS) / windows 150G (**reserved for a fourth system, Windows, not installed yet**) / macos 561.5G (#38, 4K LBA 110586880–257780730). It has no linux_rootfs or linux_data. The `docs/persistent-boot.md` Ubuntu/linux_* steps describe upstream's 512 GB reference unit and do not apply to the user's device. The fix14 macos branch `store_first(257780730, …)` hard-codes this device's macos partition end LBA and must be generalized for other devices. Whether a single package can auto-adapt to RAM and capacity is assessed in TASK-TESTKIT-002.
- **Local distribution folder (user decision 2026-12-20):** internal test packages are collected only in `/Volumes/project/piano-macos/local/internal-testkit/` on the MacBook. `local/` is already excluded by `.gitignore` (verified with `git check-ignore`), so these packages **never go to GitHub** and the user hands them out personally.
  - Layout: `local/internal-testkit/<version>/` holds everything kept off GitHub in **one local folder**:
    - `images/` (RAM images + build json + `manifest.json` + `SHA256SUMS`);
    - `kc/` (`kc.bin` + linked kext/driver objects such as `PianoA830/`, `NativeAdrenoMetalV2.bundle`, `trustcache`);
    - `seed/` (staged/base `scratch-data.img` + seed identity record);
    - `scripts/` (private/internal seed staging, packaging, and helper scripts kept out of GitHub, plus `install-volatile.py`);
    - `<tester-id>/` (per-tester copy with its own `gen-identity` `identity.txt`, `TEST-GUIDE.md`, `FEEDBACK.md`, and `LICENSES/` — never mixed with the user's real identity).
  - Images, identity injection and signing are built **only on Debian** (only when explicitly requested; no builds run now). The MacBook only pulls them back, checks the hashes on both sides, and organizes them into this gitignored folder; nothing is built on the MacBook.
  - Each version records its source version, image SHA and the matching `releases/<profile>/SHA256SUMS` in the inventory. The images themselves are not committed.
- **Package contents:** the RAM image, a test guide, the feedback checklist (desktop, Maps, Torchlight, frame drops, heat), and the GPU bundle open-source license files. It never contains the user's identity, and never writes to the tester's Android or user data.
- **Method-only scope (user decision 2026-12-20 09:29):** write the complete, universal method/guide for all users (not just internal teammates) covering 12/16/24 GB RAM adaptation, capacity/partition safety, per-device `gen-identity` identity generation, volatile RAM boot, and later persistent/three-system switching. **Do NOT build testkit/distribution images locally on the user's machine (neither MacBook nor Debian).** No builds run until the user explicitly requests one.

### TASK-REPRO-001 — reproducible build from scratch (Lead decision as delegated by the user, 2026-12-20; precedes TASK-OSS-001)

- The full plan is in `docs/reproducible-build/PLAN.md`. The repository plus `build.lock.json` become the source of truth. The build uses a pinned container, three input classes, no prebuilt objects, one command, a doctor pre-check, non-destructive output and verification against published hashes.
- Acceptance requires all of these:
  - a clean-room reproduction of fix14-21g, component by component;
  - matching results on arm64 and amd64;
  - two different agents each succeeding on the first try;
  - **three-system switching (Android / macOS / Debian) reproducible on a second device** (PLAN.md §8);
  - CI green twice in a row;
  - an on-device smoke test with the Data store resuming.
- Phase 0 is the read-only input inventory, which `metal-refs` starts now. Phases 1–4 begin after this round of GPU BO/fence fixes passes review.
- **Checkpoint (2026-12-20 10:18):**
  - Done: Phase 0 inventory (116 items, `tools/repro-check.py` exit 0), 3 zero-build tools (`tools/gen-identity.py`, `tools/install-volatile.py`, `tools/doctor.sh`, 11/11 unit tests PASS), universal guide `docs/zh-CN/install.md`, and private repo `https://github.com/mccding/Snapdragon8Elite-Hackintosh` pushed cleanly (`main` @ `e402bd5`, 0 leaks).
  - Remaining 4 items for next update: (1) fork submodule `mccding/UniXNU-xiaomipad8pro` with approved BO/fence fixes + KC restore + NativeUfs v9/kits + k27-tree + F1/FD pins; (2) IPSW → input seed automation script; (3) `container/Containerfile` + `tools/fetch/` + `tools/build.sh` + `tools/verify.sh`; (4) three-system `detect-layout.py` / `plan.py` / `apply.sh` (dynamically computing `macos` partition LBA and strictly excluding Android & `windows` #37).
- TASK-OSS-001 is published only after TASK-REPRO-001 passes acceptance.

### TASK-OSS-001 — turn the project into the user's own open-source project (user decision 2026-12-20, scheduled after BO/fence review approval)

- **Structure:** `piano-macos` is the main repository and holds docs, tooling, task and review records, and evidence. The public project name is **`Snapdragon8Elite-Hackintosh`** (user decision 2026-12-20).
- **Format:** follow the open-source layout of `sqlsec/Snapdragon-Hackintosh` one to one. The local reference is `reference/Snapdragon-Hackintosh@a28483e`.
  - Top level: `README.md` (Simplified Chinese), `README.en.md`, `README.zh-TW.md`, `CONTRIBUTING.md`, `CONTRIBUTING.en.md`, `CONTRIBUTING.zh-TW.md`, `AGENTS.md`, `LICENSE`, `NOTICE`, `config/`, `docs/`, `patches/` and `tools/`.
  - README section order: what it is → benchmarks (Geekbench 7, same device) → hardware support → quick start → repository layout → contributing → credits → license.
  - Content describes Xiaomi Pad 8 Pro (SM8750) only. It contains no copied text or data from the X1 project.
- **Donations:** add a donation section at the end of the README with **only the user's own WeChat QR code**. No Alipay or other channels, and no other author's QR codes, including the Xiaohongshu QR code in lenzhang's README. The image comes from the user. The section is a gap in the reference README snapshot and is newly added. The device source is the user's fork `mccding/UniXNU-xiaomipad8pro`, added as a git submodule at `Snapdragon8Elite-Hackintosh` with its full history kept. `lenzhang/UniXNU-xiaomipad8pro` is only the `upstream` remote, used for comparison. The author's new commits are not merged without the user's approval.
- **License (user decision 2026-12-20):** the main repository `Snapdragon8Elite-Hackintosh` uses **MIT**, as the X1 author does. Copyright line: `Copyright (c) 2026 mccding and the Snapdragon8Elite-Hackintosh contributors`. This covers only our own code and docs in the main repository. Third-party code keeps its original license, listed in NOTICE: the device source submodule (lenzhang base, BSD-2-Clause-Patent; modifications in our fork also stay under that license, with no relicensing), UniXNU NativeMetal (BSD-2-Clause-Patent), Mesa (MIT and others), and the gen-identity port (MIT, sqlsec). The upstream license is BSD-2-Clause-Patent, Copyright (c) 2026 Leo Zhang. Keep the original LICENSE, SPDX headers and UPSTREAM files. Add attribution in the main README.
- **Never committed:** Apple binaries, dyld caches, ipsw files, Qualcomm `*.mbn` firmware, certificates and private Wi-Fi/BT MAC addresses. A secret and binary scan runs before any push.
- **Steps:**
  1. On Debian, switch the remotes: `origin` → `mccding`, `upstream` → `lenzhang`. Do not pull or reset.
  2. Organize the reviewed GPU BO/fence changes, the KC `ARMPlatformStandIn` fix, and the frozen fix14 build-environment inputs (k27-tree scripts, kc-keep, descriptors, seed and pin records) into commits on a fork branch.
  3. Add the submodule to the main repository. Add a remote and README/LICENSE/NOTICE files.
  4. Publish only after the user confirms.
- **Owner:** assigned when the task becomes active. The Lead coordinates only.
- No push or public release happens without the user's explicit confirmation.
- **Collaboration (user decision 2026-12-20):** test feedback goes through **GitHub Issues** and community contributions come in as **Pull Requests**. In the private phase, teammates are invited as collaborators and the user decides who gets invited.
  - The repository provides Issue templates: (a) test feedback, built on the TESTKIT feedback checklist: device, ROM version (OS3.0.303.0 / OS4.0.5), image version and hash, desktop, Maps, Torchlight, frame drops, heat, logs; (b) bug report; (c) hardware support update.
  - The PR template requires the PR to pass `doctor.sh → build.sh → verify.sh` in the container, to update `inventory.json` / profiles (PLAN.md §7), and to pass `tools/repro-check.py`. Device-related changes attach RAM-boot test evidence. A PR must never contain Apple or Qualcomm binaries or personal identity data.
  - `main` has branch protection: CI must be green and at least one review must approve before merging. The user holds merge rights.
- **Visibility (user decision 2026-12-20):** the repository stays **private** and becomes public only after TASK-REPRO-001 passes acceptance. The hardware support list follows the verified state recorded in memory and repo evidence. **User confirmation 2026-12-20:** every item marked passing in the upstream lenzhang README hardware support table (`Snapdragon8Elite-Hackintosh/README.zh-CN.md` §硬件支持, status as of 2026-11-27) also passes on the user's own device. The README table therefore starts from the upstream ✅/🟡/❌ statuses, records the source as 'owner confirmation 2026-12-20', and adds this project's own items with evidence: native zero-translation Metal V2, AirDrop/AWDL, the macos partition plus persistent Data, OS4.0.5, and so on. Each row is rechecked on the final release version before publication. Further owner confirmations on 2026-12-20, which upgrade items that are not yet passing upstream: **Bluetooth works**, so upstream ❌ becomes ✅ (owner-tested in full: **Bluetooth keyboard, Bluetooth mouse/trackpad, Bluetooth headphones/speakers audio, phone pairing, AirDrop/Handoff and other Apple ecosystem features**; owner confirmation 2026-12-20). **Charging with the original Xiaomi 67W charger works at about 22.5W (9V)**, which exceeds upstream's PD 9V/1.6A ≈ 14W, so add a fast-charging row. **Refresh rate (user decision 2026-12-20):** only **120Hz** is supported. 144Hz is not planned; drop the upstream '120 Hz / 144 Hz' row or mark 144Hz as not planned. Build, test and release use 120Hz only. **Table format (user decision 2026-12-20):** follow the X1 author's README hardware support table one to one. The table has three columns: `功能 | 状态 | 说明`. Status is centered with three icons only: `✅ 已在实机验证 · 🔧 调试中 · ⏳ 待验证`. The legend and a device-scope sentence go in one line below the table: 'verified only on the Xiaomi Pad 8 Pro; stock ROM OS3.0.303.0 / OS4.0.5'. The X1 project has no separate to-do document; its to-dos are the 🔧/⏳ rows of the table. Follow the same approach. Items not planned or not possible (144Hz, fingerprint, NPU/Core ML) do not go in the table; mention them in one sentence below the legend. Native zero-translation is the project's headline: it appears in the subtitle under the README title, in the boot-chain and driver description under '这是什么', in the GPU column header of the benchmark table, and as separate rows in the support table. The rows are 'Adreno 830 native Metal (zero translation)' ✅ (desktop compositing and the system run directly on the native V2 driver, with no Turnip/Vulkan translation layer) and 'Third-party Metal app compatibility' 🔧 (Maps, Torchlight and similar apps are still being fixed). **Owner confirmation 2026-12-20: three-system switching works.** The support table row is 'Multi-system switching (Android / macOS / Debian)' ✅. Sleep and wake, FaceTime, hardware video encoding, USB host/OTG, external display and auto-rotation keep their upstream status (🔧/⏳). The detailed evidence (version, date, logs) moves to `docs/zh-CN/benchmarks.md` and the status docs, keeping the README short. The benchmark table uses the highest measured scores on record, not target values.

The four implementation lanes remain available for their separate domains after the BO/fence closure. No NPU, CPU-performance, IR3, or g4-v5 task is active in this wave.



## Later Phase 2 task cards — inactive until separately scoped

Paths below are relative to /Volumes/project/piano-macos. All header files are read-only for Workers. An empty Allowed Write Files list is a scheduling hold pending the Wave 1 contract and exact file allocation.

### TASK-L1-001 — superseded by TASK-BO-LIFETIME-001

- Owner is GPT Lead.
- Read Context Files include SPEC.md, refs/INDEX.md, the pinned upstream manifest and the complete existing headers docs/native-metal-v2/include/nmv2_contract.h, docs/native-metal-v2/pm4_a830/include/nmv2_transport.h, docs/native-metal-v2/pm4_a830/include/nmv2_pm4_a830.h, docs/native-metal-v2/ir3_gen8/include/nmv2_ir3_gen8.h and docs/native-metal-v2/ir3_gen8/include/nmv2_backend_abi.h.
- Upstream Reference is the pinned Mesa/Linux manifest produced by TASK-REFS-000.
- Allowed Write Files include SPEC.md, TASKS.md and only the public headers enumerated in the final Wave 1 lock manifest.
- Deliver a source-grounded ownership/lifetime/error contract, fence wrap/reset rules, cancellation semantics and a header hash manifest before L2 work. Current draft state names are subject to evidence.

### TASK-METAL-002 — inactive

- Owner is metal-phase2.
- Read Context Files include SPEC.md, the complete Wave 1 locked headers, refs/mesa/src/freedreno/registers/adreno/adreno_pm4.xml, refs/mesa/src/freedreno/vulkan/tu_cmd_buffer.cc, refs/mesa/src/freedreno/vulkan/tu_queue.cc, refs/mesa/src/freedreno/ir3/ir3_compiler.c, refs/mesa/src/freedreno/ir3/ir3_compiler.h, and refs/mesa/src/freedreno/ir3/ir3_shader.h in full.
- Upstream Reference is the pinned Mesa files under refs/mesa/src/freedreno/vulkan/, refs/mesa/src/freedreno/ir3/, and refs/mesa/src/freedreno/registers/adreno/, at the revisions in docs/handoff/upstream/TASK-REFS-000.json.
- Candidate Allowed Write Files are docs/native-metal-v2/pm4_a830/src/nmv2_pm4_encoder.c, docs/native-metal-v2/pm4_a830/src/nmv2_transport_iokit.c and docs/native-metal-v2/ir3_gen8/src/nmv2_ir3_gen8.c. These are candidates pending Wave 0 findings and an approved per-task whitelist.
- Local gate is the corresponding existing host regression suite and full compiler prerequisites.

### TASK-NPU-002 — inactive

- Owner is hexagon-npu.
- Read Context Files include SPEC.md, the complete Lead-owned NPU header once created, docs/handoff/hexagon-npu/HEXAGON-NPU-RAW-EVIDENCE.md and refs/linux/drivers/misc/fastrpc.c, refs/linux/drivers/dma-buf/dma-buf.c, and the corresponding pinned FastRPC/DMA-BUF headers listed in docs/handoff/upstream/TASK-REFS-000.json.
- Upstream Reference is the pinned Linux FastRPC/DMA-BUF revision. QNN and VTCM interfaces require explicit documented evidence.
- Allowed Write Files is empty until Wave 1 establishes the implementation directory and shared ABI.
- Wave 0 inventory found research/architecture documents in the NPU handoff directory, so this plan does not count that directory as a completed driver.

### TASK-CPU-002 — inactive

- Owner is cpu-perf.
- Read Context Files include SPEC.md, the complete Wave 1 locked headers, docs/handoff/cpu-perf/G4-CPU-B-PATCH-SPECS.md, docs/handoff/cpu-perf/patches/piano_gov3_pd.h, piano_ddr_dynvote.h and piano_memlat_probe_ext.h, plus the exact pinned upstream CPU/SCMI source files after refs/ inventory confirms their availability.
- Upstream Reference is the source/revision ledger from metal-refs. The current pinned set does not yet establish a CPU/SCMI source set. Existing draft frequency numbers require source/live evidence before integration.
- Allowed Write Files is empty pending the existing module-to-production integration audit.
- Local gate is the existing CPU host suite with isolated output. Device benchmarks require their own explicit task authorization.

### TASK-G4-002 — inactive

- Owner is g4-v5.
- Read Context Files include SPEC.md, TASKS.md, the complete assigned module headers and refs files after the branch/module inventory.
- Upstream Reference is pending the exact module selection.
- Allowed Write Files is empty. No local branch named g4-v5 was observed in either repository during initialization, so the Worker label alone cannot select a source branch. The Lead must identify the actual module and allocate a non-overlapping implementation whitelist before dispatch.

### Wave scheduling

Wave 0 provenance is complete for this closure. Wave 1 is the locked BO/fence L1 and its bounded L2 implementation/test/review. All compilation and test work is on Debian. Later unrelated Phase 2 cards remain inactive. The reviewer consumes a slot within the global five-running-Worker limit. The seven persistent seats retain one free hard slot.

## Monorepo Git hygiene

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
