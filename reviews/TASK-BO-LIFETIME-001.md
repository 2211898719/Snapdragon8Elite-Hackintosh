STATUS: CHANGES_REQUESTED

## Proven Failures

### 1. Zero-Sentinel Wrap and Sequence Arithmetic

1. **`NativeAdrenoSubmit::rangesInFlight` mixes raw `issued - completed` count with zero-skipping `NativeAdrenoNextFence` (`IMPL_DIFF_U25: diff-submit-U25.txt`, `NativeAdrenoSubmit.cpp:365-374`; violates `CONTRACT: L1-LOCK.md` Invariant 1)**
   - Line 365 computes `const uint32_t count = issued - completed;` (raw mod-$2^{32}$ arithmetic, which counts `0` as a step) instead of zero-skipped distance (`NativeAdrenoFenceDistance` in `HEADER: NativeAdrenoFenceSeq.h:26-29`), while line 370 steps `fence = NativeAdrenoNextFence(fence);` (skipping `0`).
   - Across every `UINT32_MAX -> 1` wrap (`completed != 0`, `1 <= issued < completed`), `count` is 1 greater than the actual number of issued fences in `(completed, issued]`. For `completed = UINT32_MAX` and `issued = 1` (1 job in flight), `count == 2`: iteration `i = 1` inspects fence `1`, and iteration `i = 2` inspects fence `2` (not yet issued), causing line 372 (`!(entry>>63) || uint32_t(entry)!=fence`) to fail and `rangesInFlight` to spuriously return `kIOReturnUnsupported`.
   - For 64 jobs in flight across wrap (`completed = UINT32_MAX - 62`, `issued = 1`), `count == 65 > NativeAdrenoSubmitHistory` (line 366), also spuriously returning `kIOReturnUnsupported`.
   - Neither `completed == 0 && issued == 0` vs `issued == 0 && completed != 0` is explicitly guarded for sentinel `0`: `(completed = UINT32_MAX, issued = 0)` yields `count == 1` and probes `fence = 1`.

2. **`NativeAdrenoSubmit::plan` uses raw `p.issued - p.done != n` across zero-skipped wrap (`IMPL_DIFF_U25: diff-submit-U25.txt`, `NativeAdrenoSubmit.cpp:477`; violates `CONTRACT: L1-LOCK.md` Invariant 1)**
   - When active jobs span `UINT32_MAX -> 1` (for example `p.done = UINT32_MAX`, `p.issued = 1`, `n = 1` active job at fence `1`), raw `p.issued - p.done` evaluates to `2 != 1`.
   - Line 477 falsely triggers `NativeAdrenoSubmitFallbackGap`, forcing `NativeAdrenoSubmitPlanFailAll` (faulting all in-flight client ranges and dropping innocent jobs) whenever recovery occurs across wrap.

3. **Transport `fence_after` omits zero-sentinel checks (and 64-bit bounds checks), corrupting `eff_fence` and `last_submitted_fence` across half of the 32-bit fence space (`IMPL_DIFF_ARCHIVED: nmv2_transport_iokit.diff:184-186, 1153-1158, 1321-1323`; violates `CONTRACT: L1-LOCK.md` Invariants 1 & 5)**
   - `fence_after(uint64_t a, uint64_t b)` at `nmv2_transport_iokit.diff:184-186` evaluates `(int32_t)((uint32_t)a - (uint32_t)b) > 0` without returning `false` when `a == 0` or `b == 0` (and silently truncates `a > UINT32_MAX` to 32 bits).
   - **Caller fence clobbered to `0` on free**: In `nmv2_transport_bo_free_async` (`nmv2_transport_iokit.diff:1153-1158`), when `tagged == 0` (always true for FFI raw submits per `nmv2_transport_a830_ffi.diff:360`, or after tag eviction) and `last_use_fence` is in `[0x80000001, UINT32_MAX]`, `fence_after(0, eff_fence)` computes `(int32_t)(0u - (uint32_t)eff_fence) > 0` (`+1` at `UINT32_MAX`), which is `true`, **overwriting `eff_fence` with `0`**. On FFI raw-submit transports where `m3->last_submitted_fence` is `0` (or stuck at `0` below), `eff_fence` remains `0`, immediately freeing/reusing BOs while fences `[0x80000001, UINT32_MAX]` are still executing on the GPU.
   - **Initial watermark stuck at `0`**: When a client opens a transport while the shared kernel ring's sequence is in `[0x80000000, UINT32_MAX]`, `m3->last_submitted_fence` starts at `0`, and `fence_after(rep.fence, 0)` at `nmv2_transport_iokit.diff:1321` evaluates `(int32_t)(rep.fence - 0u) <= 0` (`false`), leaving `m3->last_submitted_fence` permanently `0` across up to $2^{31}$ submissions. The same bug makes `fence_after(tagged, 0)` return `false` at `nmv2_transport_iokit.diff:1154` when `last_use_fence == 0` and `tagged` is in `[0x80000000, UINT32_MAX]`.

4. **`NativeAdrenoSubmit.cpp` retains unguarded `atOrAfter(a, b)` and `NativeAdrenoRing::noteCompleted` retains unguarded `(int32_t)(value - seen) > 0` (`IMPL_DIFF_U25: diff-submit-U25.txt`, `NativeAdrenoSubmit.cpp:23, 108, 349, 443, 462, 539`; `IMPL_DIFF_U25: diff-ring-U25.txt`, `NativeAdrenoRing.cpp:378-383`; violates `CONTRACT: L1-LOCK.md` Invariant 1)**
   - `NativeAdrenoSubmit.cpp:23` defines `atOrAfter(uint32_t a, uint32_t b) { return a - b < 0x80000000u; }` rather than using `NativeAdrenoFenceAtOrAfter` (`HEADER: NativeAdrenoFenceSeq.h:20-23`). Whenever `a == 0` and `b` is in `[0x80000001, UINT32_MAX]`, `0u - b` lies in `[1, 0x7FFFFFFF]`, returning `true`.
   - On a freshly attached ring (`ring_->lastSubmitted() == 0`), `NativeAdrenoSubmit::issued(fence)` (`NativeAdrenoSubmit.cpp:349`) evaluates `atOrAfter(0, (uint32_t)fence)` and returns `true` for every unissued fence in `[0x80000001, UINT32_MAX]`.
   - If `completedValue()` is `0` while active jobs hold fences in `[0x80000001, UINT32_MAX]` (or `p.restart == 0` in `replay` when `p.done == 0` and `charge == false`), `retireCompletedLocked` (line 108), `orderLocked` (line 443), `plan` (line 462), and `replay` (line 539) treat those in-flight jobs as completed.
   - In `NativeAdrenoRing::noteCompleted` (`NativeAdrenoRing.cpp:378-383`), `(int32_t)(value - seen) > 0` allows `value == 0` to overwrite `completed_ == UINT32_MAX` back to `0` (`0u - 0xFFFFFFFFu == 1 > 0`) and prevents `completed_ == 0` from advancing directly to any `value` in `[0x80000000, UINT32_MAX]`.

### 2. Reference Ownership After Partial Errors and Recovery/Replay Retryability

5. **`NativeAdrenoSubmit::plan` and `NativeAdrenoSubmit::replay` assume `releaseLocked` always poisons on failure and are non-retryable on partial retirement errors (`IMPL_DIFF_U25: diff-submit-U25.txt`, `NativeAdrenoSubmit.cpp:87-102, 460-480, 523-544`; violates `CONTRACT: L1-LOCK.md` Invariant 2)**
   - `releaseLocked(job)` (`NativeAdrenoSubmit.cpp:91-97`) now returns non-poisoning errors with `poisoned_ == false` and `job.active == true` (`job.retired_count` holding the retired prefix).
   - `plan()` line 463 (`if(releaseLocked(job))break; /* poisons: the fallback below */`) relies on the old behavior where `releaseLocked` always set `poisoned_ = true`. When `releaseLocked` fails without poisoning the VM, `poisoned_` stays `false`, `orderLocked(p.done, order)` excludes the passed job (since `atOrAfter(p.done, job.fence)` is true), `p.issued - p.done == n` still holds, and `plan()` emits `NativeAdrenoSubmitPlanReplay` with a pre-`p.done` job still active in its slot (or, if another fallback triggers, includes that completed job's range in `fault_ranges`).
   - `replay()` clears `plan_ = NativeAdrenoSubmitPlan{};` unconditionally at line 524 *before* calling `releaseLocked(job)` at lines 538–542. If `releaseLocked` returns a non-poisoning error at line 541:
     1. `replay()` aborts before `replayFramed` resubmits any innocent job in `order[]`, even though the caller already restarted the CP at `p.restart` (`HEADER: NativeAdrenoSubmit.h:202-205`).
     2. Retrying `replay()` finds `plan_.mode == NativeAdrenoSubmitPlanNone` at line 525 and executes the `FailAll` `dropAllLocked` branch instead—dropping all innocent jobs in `(p.restart, p.issued]` without replaying them while the hardware ring remains restarted at `p.restart` rather than `p.issued`.

6. **`NativeAdrenoSubmit::recover` drops previously abandoned ranges from `*abandoned_ranges` on retry after a partial `releaseLocked` failure (`IMPL_DIFF_U25: diff-submit-U25.txt`, `NativeAdrenoSubmit.cpp:409-435`; violates `CONTRACT: L1-LOCK.md` Invariant 2)**
   - If `dropAllLocked` succeeds on slot A (`jobA.active = false`) and fails partway on slot B (`jobB.active = true`), `recover()` returns the error. When the caller retries `recover(&abandoned_ranges)`, line 421 resets `*abandoned_ranges = 0` and line 411 skips `!jobA.active`, returning `kIOReturnSuccess` with `*abandoned_ranges` missing slot A's range.

### 3. Retryable Close and FFI Host Backing

7. **`nmv2_a830_ffi_free` frees `rep->host_va` immediately while the imported BO is still unretired in `m3->pending` (`IMPL_DIFF_ARCHIVED: nmv2_transport_a830_ffi.diff:358-364`, `nmv2_transport_iokit.diff:1197-1204`; violates `SPEC_SECTIONS: SPEC.md:##3.1, ##3.3` and `CONTRACT: L1-LOCK.md` Invariants 6 & 7)**
   - `nmv2_transport_bo_free_async` returns `NMV2_OK` whenever an in-flight BO is enqueued into `m3->pending` (`pending_count < NMV2_BO_PENDING_MAX`); it only returns `NMV2_ERR_NOT_READY` on pending saturation (line 1200) or `closing` (line 1141). It also discards `(void)evict_victims_unlocked(...)` errors at line 1204 and returns `NMV2_OK`.
   - `nmv2_a830_ffi_free` (`nmv2_transport_a830_ffi.diff:361-363`) checks only `if (st == NMV2_OK && (rep->bo_flags & 0x80000000u) != 0u && rep->host_va != 0ULL)` and immediately calls `free((void *)(uintptr_t)rep->host_va)`, returning imported DMA backing memory to libc `malloc` while in-flight GPU work is still reading or writing those pages.

8. **`nmv2_a830_ffi_close_ex` frees `ctx->slab_backing` early on non-owned transports, performs zero wait on FFI raw-submit fences, and strands caller-owned BOs once `closing` is set (`IMPL_DIFF_ARCHIVED: nmv2_transport_a830_ffi.diff:170-190`, `nmv2_transport_iokit.diff:747-766, 1140`, `a830_ffi.diff:240-245`; violates `CONTRACT: L1-LOCK.md` Invariants 6, 7 & 8)**
   - **Early free when `owns_transport == false`**: For contexts created via `nmv2_a830_ffi_open_with_transport(transport, false, &ctx)` (`HEADER: nmv2_transport_a830_ffi.h:118-120`), `nmv2_transport_bo_free_async` queues `slab` into `transport->m3->pending` and returns `NMV2_OK` before fence completion; lines 179–185 skip `nmv2_transport_close_ex` and line 185 immediately calls `free(ctx->slab_backing)` while the 16 MiB ring slab is still mapped and live on the GPU.
   - **Zero wait on FFI close / `Drop`**: Because FFI submits use raw calls (`nmv2_transport_a830_ffi.diff:360`), `transport->m3->last_submitted_fence` remains `0`. In `nmv2_transport_close_ex` (`nmv2_transport_iokit.diff:750-755`), `last_fence` reads `0u`, skipping `nmv2_transport_wait_fence` completely (`timeout_ns` is unused; `pending[i].retire_fence` and `deferred.retire_fence` are never waited on). If `ctx->last_submitted_fence` has not already retired before `close_ex` enters, `reap_pending_async_bos` fails immediately at 0 ns and `A830TransportBridge::drop` (`a830_ffi.diff:244`) leaks `ctx`, `transport`, and the 16 MiB slab instead of waiting up to 2 s.
   - **Caller-owned BOs stranded in `CLOSING`**: Once a failed `nmv2_transport_close_ex` latches `m3->closing = true` (`nmv2_transport_iokit.diff:749`), `nmv2_transport_bo_free_async` rejects all subsequent frees with `NMV2_ERR_NOT_READY` (line 1141). Any caller-owned BO whose prior free failed with `NOT_READY` (pending saturation) can never be handed off or freed before retrying close, leaking its kernel handle and FFI `host_va`.

### 4. Deferred and Cache Victim Ownership

9. **`nmv2_transport_close_ex` destroys the transport and drops BO records when `evict_victims_unlocked` requeues failed victims into `m3->buckets` (`IMPL_DIFF_ARCHIVED: nmv2_transport_iokit.diff:347-368, 757-778`; violates `CONTRACT: L1-LOCK.md` Invariants 6 & 7)**
   - When kernel `BoFree` fails inside `evict_victims_unlocked`, lines 348–366 first reinsert cacheable victims into `m3->buckets[cls][s]` before trying `m3->pending` or `m3->deferred`.
   - In `nmv2_transport_close_ex`, `nmv2_transport_trim_bo_cache(transport, 0u)` (line 762) empties `m3->buckets` and calls `evict_victims_unlocked`; if kernel `BoFree` fails, the victim is placed straight back into the freshly emptied `m3->buckets[cls][0]`, leaving `pending_count == 0u` and `deferred_valid == false`.
   - Line 764 checks only `drained = transport->m3->pending_count == 0u && !transport->m3->deferred_valid;` (ignoring `m3->buckets` / `cached_count`), concludes `drained == true`, frees `m3` (dropping the live BO record), destroys `transport`, and returns `NMV2_OK`.

10. **`m3->deferred` duplicate-ownership / double-free bug and multi-victim drop (`IMPL_DIFF_ARCHIVED: nmv2_transport_iokit.diff:375-380, 501-513`; violates `CONTRACT: L1-LOCK.md` Invariant 6)**
    - **Duplicate record & double free**: `reap_pending_async_bos` (`nmv2_transport_iokit.diff:501-502`) copies `deferred_copy = m3->deferred` without clearing `m3->deferred_valid` under `cache_lock`. If `evict_victims_unlocked(t, &deferred_copy, 1u)` at line 507 fails kernel `BoFree` after a slot opened in `m3->buckets` or `m3->pending` (such as from reaping `pending` in the same call), `evict_victims_unlocked` inserts `deferred_copy` into `buckets`/`pending` and returns non-`NMV2_OK`, leaving `m3->deferred_valid = true`. The same BO handle and IOVA now exist in both `buckets`/`pending` and `m3->deferred`, causing double `BoFree` and double `nmv2_iova_free` on subsequent reaps.
    - **Concurrent double free**: Two threads entering `reap_pending_async_bos` concurrently can both read `have_deferred == true` before either reaches line 509 (`m3->deferred_valid = false`) and both call `evict_victims_unlocked` on the same BO/IOVA.
    - **Silent victim drop when `count > 1`**: `m3->deferred` holds at most 1 entry (`nmv2_transport_iokit.diff:73, 375`). If `evict_victims_unlocked` encounters 2+ failing victims that cannot enter `m3->buckets` (e.g. `NMV2_BO_FLAG_IMPORTED` or budget-exceeding BOs) while `m3->pending` is full (or `m3->deferred_valid` is already `true`), victims past the first are silently dropped and leaked.

### 5. Submit/Free Publication, Closing Gate, and M3 Initialization

11. **`nmv2_transport_raw_call` and `nmv2_a830_ffi_submit_ibs` bypass `cache_lock` publication and the `m3->closing` gate (`IMPL_DIFF_ARCHIVED: nmv2_transport_iokit.diff:748-750, 1301-1327`; `nmv2_transport_a830_ffi.diff`; violates `CONTRACT: L1-LOCK.md` Invariants 4, 7 & 8)**
    - Only `nmv2_transport_bo_alloc`, `bo_import`, `bo_free_async`, and `nmv2_transport_submit` check `m3->closing`. Neither `nmv2_transport_raw_call` nor `nmv2_a830_ffi_submit_ibs` checks `m3->closing` or publishes `m3->last_submitted_fence` under `m3->cache_lock`. During `CLOSING` (after a timed-out `close_ex`), FFI `nmv2_a830_ffi_submit_ibs` and direct `nmv2_transport_raw_call(NativeAdrenoMethodSubmit)` calls continue submitting new GPU work, and concurrent transport frees cannot observe raw-submit fence publication under `cache_lock`.

12. **Unsynchronized double-checked read of `t->m3` in `ensure_m3` (`IMPL_DIFF_ARCHIVED: nmv2_transport_iokit.diff:181-196`, `HEADER: nmv2_transport.h:345`; violates `CONTRACT: L1-LOCK.md` Invariant 8)**
    - `t->m3` is a non-atomic pointer (`struct nmv2_transport_m3 *m3`). Reading `if (t->m3) return t->m3;` at line 189 outside `m3_init_lock` without acquire/release atomics is a C11 data race on ARM64 whenever two threads hit lazy initialization on a transport with `t->m3 == NULL`.

### 6. Test Invariant Coverage and Closure Gate Compliance

13. **Kernel tests do not exercise their named/required invariants (`TEST_DIFF: TASK-BO-LIFETIME-001-tests.diff`, `test_submit.cpp:297-329`, `test_vm.cpp:766-777`; violates `CONTRACT: L1-LOCK.md` Required regression evidence)**
    - `test_submit.cpp:297-319` ("Partial retirement by fence ... L1 lock invariant 2") never injects a failure into `retireAfterQuiescence()` / `retireJobAfterCompletion()`. It only completes fence 1 of 2 separate jobs, leaving `job.retired_count` suffix retry on mid-job failure completely untested.
    - `test_submit.cpp:320-329` ("Fence zero is the not-issued sentinel everywhere ... L1 lock invariant 1") explicitly does not test `UINT32_MAX -> 1` in ring issue or `retry_fence` calculation (comment at lines 321–322), only evaluating `constexpr` helpers on literals and `issued(0)`/`completed(0)`/`wait(0)`.
    - `test_vm.cpp:773-775` clears `last_use` to `0` via `retireJobAfterCompletion(handle, 1)` *before* binding `setFenceSource(&done)` and calling `w.vm.idle(handle)` and `w.vm.unmap(handle)`, so `idle()` and `unmap()` are never tested against a live nonzero wrapped `last_use` watermark.

14. **Missing transport/FFI regression tests, unrun Debian build/test gate, and locked-header SHA-256 drift (`TEST_DIFF: TASK-BO-LIFETIME-001-tests.diff`, Packet Preamble lines 8–10, `CONTRACT: L1-LOCK.md` Target and provenance & Required regression evidence)**
    - None of the 7 required transport/FFI regression tests in `L1-LOCK.md` (raw-submit publication racing with free; 129th pending saturation retry; tag eviction conservative fallback; failed kernel free retaining cache/pending ownership; transport close retry; FFI close failure retaining host backing; missing-M3 / non-page-aligned free) are present (`test_userclient.cpp:1712-1729` only exercises kernel `NativeAdrenoUserClient`).
    - Implementation and test workers stopped before compiling or running any test on `piano-debian` (Packet Preamble line 8).
    - On-disk `NativeAdrenoFenceSeq.h` SHA-256 differs from `HEADER-SHA256SUMS` (Packet Preamble line 9).

## Hypotheses (Require Verification Outside Elided Diff Context)

1. **`nmv2_a830_ffi_submit_ibs` watermark update across `UINT32_MAX -> 1` (`nmv2_transport_a830_ffi.c` lines ~366–423, omitted from `IMPL_DIFF_ARCHIVED: nmv2_transport_a830_ffi.diff`)**: Hunks at lines 67 and 429 show pre-change FFI code used raw 64-bit `<=`/`>=` comparisons, and `nmv2_a830_ffi_submit_ibs` was untouched. If `ctx->last_submitted_fence` is updated via raw `uint64_t` `>`, it will freeze at `UINT32_MAX` after wrap.
2. **`probe_fence_nonblocking`, cache-hit retirement check, and mock fence completion in `nmv2_transport_iokit.c` (lines omitted from `IMPL_DIFF_ARCHIVED: nmv2_transport_iokit.diff`)**: `fence_after` was introduced at line 184 and applied only to `record_fence_tag_locked`, `bo_free_async`, and `submit`. If `probe_fence_nonblocking` (called at line 506), cache bucket reuse, or mock `WaitFence` still use raw `>` / `>=` or fail to reject `retired == 0`, retirement probing will fail across `UINT32_MAX -> 1` or when `retired == 0`.
3. **`NativeAdrenoVm::noteUse` and `NativeAdrenoVm::completed` zero-sentinel behavior (`NativeAdrenoVm.cpp` lines < 993, omitted from `IMPL_DIFF_U25: diff-vm-U25.txt`)**: `diff-vm-U25.txt` did not include `NativeAdrenoFenceSeq.h` or touch `noteUse`/`completed`. If `NativeAdrenoVm::completed` uses `(int32_t)(*fence_ - uint32_t(fence)) >= 0` without checking `*fence_ != 0`, an initial `*fence_ == 0` will falsely treat watermarks in `[0x80000000, UINT32_MAX]` as completed for `idle()`/`unmap()`.
4. **Mock `raw_call` leaf-lock discipline (`nmv2_transport_iokit.c`, omitted from `IMPL_DIFF_ARCHIVED: nmv2_transport_iokit.diff`)**: `nmv2_transport_submit` holds `m3->cache_lock` across `t->ops->raw_call` (`nmv2_transport_iokit.diff:1305-1327`); verify `mock_raw_call` does not call any helper acquiring `m3->cache_lock` or violate `cache_lock` vs `iova_lock` ordering.

## Round 2

STATUS: CHANGES_REQUESTED

## Round-1 Findings Re-Audit (Findings 1–14)

1. **Finding 1 (`NativeAdrenoSubmit::rangesInFlight` raw count vs. zero-skipping) — PARTIALLY FIXED**
   - **What is fixed**: `CHANGED_FUNCTION: NativeAdrenoSubmit.cpp@current::NativeAdrenoSubmit::rangesInFlight` (line 7) replaces raw `issued - completed` with `NativeAdrenoFenceDistance(completed, issued)` (`HEADER: NativeAdrenoFenceSeq.h:26-29`), fixing off-by-one counts across normal `UINT32_MAX -> 1` wrap (such as `(UINT32_MAX, 1)` -> `count = 1` and `(UINT32_MAX - 62, 1)` -> `count = 64`).
   - **What remains broken (Proven Failure)**: `NativeAdrenoFenceDistance(from, to)` (`HEADER: NativeAdrenoFenceSeq.h:26-29`) evaluates `to - from - uint32_t(to < from)` without guarding sentinel `0`. For the invalid input `(completed = UINT32_MAX, issued = 0)` specifically called out in Round-1 Finding 1 bullet 4, `to < from` (`0 < 0xFFFFFFFF`) is `1`, so `0u - 0xFFFFFFFFu - 1u` evaluates to `0u`. `rangesInFlight(UINT32_MAX, 0, &ranges)` treats an unissued/backward `(UINT32_MAX, 0)` pair as an empty in-flight interval and returns `kIOReturnSuccess` with `*ranges = 0` instead of `kIOReturnUnsupported`. In addition, if `completed == 0` while issued fences have wrapped past `UINT32_MAX` to `1` (e.g., a quiescent fixture seeded at `seqno_ = UINT32_MAX - 1, completed_ = 0`), `NativeAdrenoFenceDistance(0, 1)` evaluates to `1` and skips fence `UINT32_MAX`.

2. **Finding 2 (`NativeAdrenoSubmit::plan` raw `p.issued - p.done != n` across wrap) — PARTIALLY FIXED**
   - **What is fixed**: `CHANGED_FUNCTION: NativeAdrenoSubmit.cpp@current::NativeAdrenoSubmit::plan` (line 28) uses `NativeAdrenoFenceDistance(p.done, p.issued) != n`, eliminating the false `NativeAdrenoSubmitFallbackGap` across `UINT32_MAX -> 1`.
   - **What remains broken**: `plan()` still invokes `atOrAfter(p.done, job.fence)` (line 13; see Finding 4), inherits `NativeAdrenoFenceDistance(UINT32_MAX, 0) == 0` if `p.done == UINT32_MAX` and `p.issued == 0`, and remains non-retryable on partial `releaseLocked` errors (see Finding 5).

3. **Finding 3 (Transport `fence_after` zero-sentinel and 64-bit truncation) — PARTIALLY FIXED**
   - **What is fixed**: `CHANGED_FUNCTION: nmv2_transport_iokit.c@3eaeddb0::fence_after` (lines 1–4) explicitly returns `false` when `a == 0u || b == 0u || a > 0xFFFFFFFFULL || b > 0xFFFFFFFFULL`.
   - **What remains unverified**: `nmv2_transport_bo_free_async` (line 31), `nmv2_transport_submit` (line 67), and `nmv2_transport_close_ex` (lines 20, 22) all call a new helper `fence_max(...)`, which is omitted from the packet. If `fence_max` short-circuits `a == 0u ? b : ...` without validating `b <= 0xFFFFFFFFULL`, an out-of-range 64-bit `last_use_fence` in `nmv2_transport_bo_free_async` still enters `eff_fence` unchecked (and `fence_max(x, y)` becomes order-dependent when one operand exceeds `UINT32_MAX`).

4. **Finding 4 (Unguarded `atOrAfter` in `NativeAdrenoSubmit.cpp` and `NativeAdrenoRing::noteCompleted`) — PARTIALLY FIXED**
   - **What is fixed**: `CHANGED_FUNCTION: NativeAdrenoRing.cpp@current::NativeAdrenoRing::noteCompleted` (lines 3–6), `::waitForSpace` (lines 15–16), and `::submitWords` (lines 13–14) guard `value == 0` and use `NativeAdrenoFenceAfter` / `NativeAdrenoNextFence`.
   - **What remains broken / unverified**: `CHANGED_FUNCTION: NativeAdrenoSubmit.cpp@current::NativeAdrenoSubmit::plan` (line 13) and `::replay` (line 23) still call `atOrAfter(...)` rather than `NativeAdrenoFenceAtOrAfter`. The `Fix-location index` entry for Finding 4 (`packet.part01.txt`) lists only `NativeAdrenoRing` methods, and `atOrAfter`, `NativeAdrenoSubmit::issued`, `::retireCompletedLocked`, and `::orderLocked` are absent from the packet. Either `atOrAfter` in `NativeAdrenoSubmit.cpp` still returns `true` for `(a = 0, b in [0x80000001, UINT32_MAX])` (leaving Round-1 Finding 4 active across `issued`, `retireCompletedLocked`, `orderLocked`, `plan`, and `replay`), or modified `NativeAdrenoSubmit.cpp` functions were omitted from the packet.

5. **Finding 5 (`NativeAdrenoSubmit::plan` and `::replay` partial retirement and retryability) — PARTIALLY FIXED**
   - **What is fixed**: In `CHANGED_FUNCTION: NativeAdrenoSubmit.cpp@current::NativeAdrenoSubmit::replay` (lines 22–28), the `NativeAdrenoSubmitPlanReplay` branch now preserves `plan_` until every job with `atOrAfter(p.restart, job.fence)` succeeds in `releaseLocked(job)`, so retrying `replay()` resumes suffix retirement from `job.retired_count` instead of falling into `FailAll`.
   - **What remains broken (Proven Failures)**:
     - **False client fault attribution and forced `FailAll` in `plan()`**: In `CHANGED_FUNCTION: NativeAdrenoSubmit.cpp@current::NativeAdrenoSubmit::plan` (lines 10–16, 28, 44–49), if `releaseLocked(job)` returns a non-poisoning error on a job that **already completed on the GPU** (`atOrAfter(p.done, job.fence)` is true), `plan()` does not propagate the error for retry. Instead, it sets `release_failed = true`, forces `NativeAdrenoSubmitFallbackGap` / `NativeAdrenoSubmitPlanFailAll` (dropping all innocent in-flight jobs), and at lines 47–48 iterates all `job.active` slots—**including the already-completed pre-`p.done` job still active in `retiring` state**—adding that innocent client's range to `p.fault_ranges` (`plan_.fault_ranges`) and counting the GPU-completed job in `p.failed`.
     - **Lost `abandoned_ranges` after partial failure in `replay()`'s `FailAll` branch**: In `CHANGED_FUNCTION: NativeAdrenoSubmit.cpp@current::NativeAdrenoSubmit::replay` (lines 7–18), when `p.mode != NativeAdrenoSubmitPlanReplay`, line 8 clears `plan_ = NativeAdrenoSubmitPlan{};` before calling `dropAllLocked(&ranges, &result)` (line 12). If `dropAllLocked` retires slot A (`jobA.active = false`) and fails partway on slot B with a non-poisoning error, lines 13–15 return `result` without saving `ranges` into `plan_.fault_ranges`. A subsequent `recover(&abandoned_ranges)` call reads `plan_.fault_ranges == 0` and skips `!jobA.active`, omitting slot A's range from `*abandoned_ranges`.

6. **Finding 6 (`NativeAdrenoSubmit::recover` drops abandoned ranges on retry) — FIXED (with cross-method caveat in Finding 5)**
   - `CHANGED_FUNCTION: NativeAdrenoSubmit.cpp@current::NativeAdrenoSubmit::recover` (lines 7–16) seeds `ranges = plan_.fault_ranges` and persists `plan_.fault_ranges = ranges` whenever `dropAllLocked` returns a non-poisoning error, preserving cumulative abandoned ranges across direct `recover()` retries (subject to the two `plan_.fault_ranges` hazards noted under Finding 5 if `plan()` or `replay()` ran first).

7. **Finding 7 (`nmv2_a830_ffi_free` frees `rep->host_va` while imported BO is unretired) — PARTIALLY FIXED (PROVEN UAF STILL PRESENT)**
   - **What is fixed**: `CHANGED_FUNCTION: nmv2_transport_a830_ffi.c@941d462a::nmv2_a830_ffi_free` (lines 16–20, 27) checks `nmv2_a830_ffi_wait_fence(ctx, ctx->last_submitted_fence, 0ULL)` before calling `nmv2_transport_bo_free_async(ctx->transport, &bo, ctx->last_submitted_fence)`.
   - **What remains broken (Proven Failures)**:
     - **Immediate `free(rep->host_va)` while BO is enqueued in `m3->pending`**: In `CHANGED_FUNCTION: nmv2_transport_iokit.c@3eaeddb0::nmv2_transport_bo_free_async` (lines 40–45, 84–95), imported BOs are freed synchronously only when `is_imported && retired` (line 40). Whenever `retired == false` (for instance, on a shared transport via `nmv2_a830_ffi_open_with_transport` where `m3->last_submitted_fence` or `m3->fence_tags` holds an unretired `nmv2_transport_submit` fence while `ctx->last_submitted_fence` is `0` or older; when another submit lands between `nmv2_a830_ffi_free` lines 18 and 27; or when `probe_fence_nonblocking` disagrees with `nmv2_a830_ffi_wait_fence` across a fence-page epoch change), `nmv2_transport_bo_free_async` places the imported BO into `m3->pending` (line 85) and returns `NMV2_OK`. `nmv2_a830_ffi_free` (lines 28–30) sees `st == NMV2_OK` and immediately calls `free((void *)(uintptr_t)rep->host_va)` while the BO remains mapped and live in the kernel/GPU.
     - **Fabricated `retire_fence = 1ULL` and missing `CLOSING` check on slab route**: In `nmv2_a830_ffi_free` (lines 4–14), freeing a `NMV2_A830_ROUTE_HOST_IMPORT_SLAB` allocation when `ctx->last_submitted_fence == 0ULL` assigns `sl->retire_fence = 1ULL`. In `CHANGED_FUNCTION: nmv2_transport_a830_ffi.c@941d462a::reclaim_retired_slab_slots` (lines 6–7), `retired32 != 0u && (int32_t)(retired32 - 1u) >= 0` is `false` both when no GPU work has ever retired (`retired32 == 0`, pinning up to all 512 slab slots before first submit) and whenever a shared ring's `retired32` lies in `[0x80000002, UINT32_MAX]`. This path also ignores `transport->m3->closing` (`CONTRACT: L1-LOCK.md` Invariant 7).

8. **Finding 8 (`nmv2_a830_ffi_close_ex` early `slab_backing` free, zero wait, and `CLOSING` stranding) — PARTIALLY FIXED (MULTIPLE PROVEN FAILURES STILL PRESENT)**
   - **What is fixed**: `CHANGED_FUNCTION: nmv2_transport_iokit.c@3eaeddb0::nmv2_transport_close_ex` (lines 19–23) folds `pending` and `overflow` `retire_fence` values into `last_fence` with `fence_max`, and `CHANGED_FUNCTION: nmv2_transport_a830_ffi.c@941d462a::nmv2_a830_ffi_close_ex` (lines 3–7) waits on `ctx->last_submitted_fence` for `timeout_ns`.
   - **What remains broken (Proven Failures)**:
     - **Early `free(ctx->slab_backing)` UAF when `owns_transport == false`**: In `nmv2_a830_ffi_close_ex` (lines 9–25), `nmv2_transport_bo_free_async(ctx->transport, &slab, ctx->last_submitted_fence)` returns `NMV2_OK` even when `slab` is queued into `transport->m3->pending` (e.g., `ctx->last_submitted_fence == 0` while `transport->m3->last_submitted_fence` or `fence_tags[slab.handle]` is still unretired on the shared transport, or `probe_fence_nonblocking` returns `false`). When `ctx->owns_transport == false`, lines 17–22 are skipped and line 23 immediately runs `free(ctx->slab_backing)` while the 16 MiB ring slab is still mapped and unretired in `transport->m3->pending`.
     - **`nmv2_a830_ffi_close_ex` fails to enter `CLOSING` on timeout, and permanently deadlocks if `m3->closing` is already set**: When `nmv2_a830_ffi_wait_fence` times out at line 5 (the normal timeout path for in-flight FFI work), `nmv2_a830_ffi_close_ex` returns `NMV2_ERR_TIMEOUT` without latching `transport->m3->closing = true`; new allocations, imports, submissions, and frees remain completely unblocked (`CONTRACT: L1-LOCK.md` Invariants 7 & 8). Conversely, if `transport->m3->closing` is already `true` while `ctx->slab_initialized == true` (e.g., an external transport owner called `nmv2_transport_close_ex` first), line 11 calls `nmv2_transport_bo_free_async`, which unconditionally returns `NMV2_ERR_NOT_READY` once `m3->closing == true` (`nmv2_transport_bo_free_async` lines 18–21, `DIFF_B5_TO_3EAE: close-claim-fix.diff:1377-1382`), making `ctx` permanently unclosable.
     - **Non-atomic slab teardown and `2 * timeout_ns` wait**: When `owns_transport == true`, `nmv2_a830_ffi_close_ex` can block up to `timeout_ns` at line 5 plus another `timeout_ns` at line 18, and destroys `ctx->slab_bo` in the kernel (`ctx->slab_initialized = false`) at lines 11–15 before `nmv2_transport_close_ex` at line 18 succeeds.
     - **Caller-owned saturated BOs remain unfreeable after `CLOSING` latches**: Because `DIFF_B5_TO_3EAE: close-claim-fix.diff` (lines 1352–1382) rejects all `nmv2_transport_bo_free_async` calls once `m3->closing == true`, any caller-owned BO whose prior `bo_free_async` / `ffi_free` failed with `NMV2_ERR_NOT_READY` (129th pending saturation) cannot be handed off once a timed-out `nmv2_transport_close_ex` has latched `m3->closing`; retrying `nmv2_transport_close_ex` drains the 128 pending BOs and destroys the transport while the 129th BO handle and any FFI `host_va` remain stranded.

9. **Finding 9 (`nmv2_transport_close_ex` drops BO records when failed victims requeue into `m3->buckets`) — FIXED (subject to omitted helper verification)**
   - `CHANGED_FUNCTION: nmv2_transport_iokit.c@3eaeddb0::nmv2_transport_trim_bo_cache` (lines 31–76) keeps cached entries in `m3->buckets` with `evicting = true` until `direct_bo_free_unlocked` returns `NMV2_OK`, and `CHANGED_FUNCTION: nmv2_transport_iokit.c@3eaeddb0::nmv2_transport_close_ex` (lines 30–39) runs `reap -> trim(0) -> reap` and requires `pending_count == 0u && overflow_count == 0u && cached_count == 0u && overflow_reserved == 0u` with no `claimed` or `evicting` slots before destroying `m3` and `transport` (assuming `requeue_failed_locked`, omitted from the packet, preserves counts accurately).

10. **Finding 10 (`m3->deferred` duplicate-ownership / double-free and multi-victim drop) — FIXED (subject to omitted helper verification)**
    - Single-slot `m3->deferred` has been replaced by dynamically grown `m3->overflow` with pre-reservation (`CHANGED_FUNCTION: nmv2_transport_iokit.c@3eaeddb0::overflow_reserve_locked`, `::evict_victims_unlocked`, `::reap_pending_async_bos`). Overflow drain pops each entry under `cache_lock` while holding an earmarked reservation token before calling `evict_victims_unlocked(..., true)`, and `pending` / `buckets` entries are serialized across lock drops via `claimed` and `evicting` flags (assuming `requeue_failed_locked`, `overflow_push_locked`, and `overflow_release_locked`, omitted from the packet, maintain token parity).

11. **Finding 11 (`nmv2_transport_raw_call` and `nmv2_a830_ffi_submit_ibs` bypass `cache_lock` publication and `closing` gate) — STILL PRESENT**
    - **Unverified `closing` gate in `nmv2_transport_raw_call`**: `CHANGED_FUNCTION: nmv2_transport_iokit.c@3eaeddb0::nmv2_transport_submit` (lines 55–58) calls `raw_call_unlocked`, indicating `nmv2_transport_raw_call` now acquires `cache_lock` and checks `closing`, **but both `nmv2_transport_raw_call` and `raw_call_unlocked` are omitted from the packet**.
    - **Proven violation of `L1-LOCK.md` Invariant 4 (raw-submit publication)**: `CONTRACT: L1-LOCK.md` Invariant 4 requires: *"Transport submission and retirement publication are ordered under `cache_lock`. A successful raw submit, the latest-submitted watermark, and all stream-handle tags become visible atomically to free operations."* Comments in `nmv2_transport_close_ex` (lines 17–18), `nmv2_a830_ffi_close_ex` (line 4), and `nmv2_a830_ffi_free` (line 26) explicitly confirm that raw submits still do **not** publish `m3->last_submitted_fence` or handle tags under `cache_lock`.
    - **Proven race and unvalidated overwrite in `nmv2_a830_ffi_submit_ibs`**: In `CHANGED_FUNCTION: nmv2_transport_a830_ffi.c@941d462a::nmv2_a830_ffi_submit_ibs` (lines 40–46), `ctx->last_submitted_fence = last_fence;` is a non-atomic, unsynchronized plain assignment executed **outside `cache_lock`** after `nmv2_transport_raw_call` returns:
      1. A concurrent `nmv2_a830_ffi_free` (or `nmv2_transport_bo_free` on a shared transport) executing after `raw_call` commits to the kernel and before `ctx->last_submitted_fence = last_fence` observes the stale/zero fence and frees live BOs/host memory immediately.
      2. Unlike `nmv2_transport_submit` (line 63), `nmv2_a830_ffi_submit_ibs` does not reject `rep.fence == 0u || rep.fence > 0xFFFFFFFFULL`; a zero reply clobbers `ctx->last_submitted_fence` back to `0`, disabling fence waits on subsequent `ffi_free` and `ffi_close_ex`.
      3. Unlike `fence_max`, unconditional assignment allows two concurrent `nmv2_a830_ffi_submit_ibs` callers returning out of order in user space to regress `ctx->last_submitted_fence` to an older fence (in addition to a C11 data race).

12. **Finding 12 (`ensure_m3` unsynchronized double-checked read) — PARTIALLY FIXED**
    - **What is fixed**: `CHANGED_FUNCTION: nmv2_transport_iokit.c@3eaeddb0::ensure_m3` uses `__atomic_load_n(&t->m3, __ATOMIC_ACQUIRE)` before and inside `m3_init_lock`.
    - **What remains broken / unverified**:
      1. `nmv2_transport_init_m3_state(t)` is omitted from the packet, so a paired `__atomic_store_n(&t->m3, m3, __ATOMIC_RELEASE)` after all `m3` fields and mutexes are initialized (and serialization if public `nmv2_transport_init_m3_state` in `HEADER: nmv2_transport.h:351` is called directly) cannot be verified.
      2. `reap_pending_async_bos` (line 2), `nmv2_transport_trim_bo_cache` (line 2), and `evict_victims_unlocked` (lines 10, 12) still perform non-atomic loads of `t->m3`, which is a C11 data race if called concurrently with lazy initialization in `ensure_m3`.

13. **Finding 13 (Kernel tests do not exercise their named invariants) — STILL PRESENT / UNVERIFIED IN PACKET**
    - The `Fix-location index` (`packet.part01.txt`) explicitly excludes `tests/TASK-BO-LIFETIME-001-tests-v2.diff` and `REVALIDATION-REPORT.md` from the packet, and `TEST_EVIDENCE: VALIDATION-REPORT.md` (lines 71–73) states: *"Not covered (unchanged): kernel ring-issue wrap and mid-job quarantine release need Lead-owned test-only header seams"*. Because `CONTRACT: L1-LOCK.md` (Required regression evidence) mandates packaging full original source and test diffs for Carbon review (and requires exercising `UINT32_MAX -> 1` through ring issue/retry-fence and partial multi-handle retirement suffix retry), Finding 13 is not satisfied by the packet evidence.

14. **Finding 14 (Missing transport/FFI regression tests, Debian run gate, locked-header SHA drift) — PARTIALLY FIXED**
    - **What is fixed**: `TEST_EVIDENCE: VALIDATION-REPORT.md` and `run.log` record a clean Debian compilation (`-Wall -Wextra -Werror`, `BUILD_EXIT=0`) and execution (`14/14` cases passing).
    - **What remains broken**:
      1. **Omitted test source and `HEADER-SHA256SUMS`**: None of the test sources or diffs (`bo_lifetime_host.c`, `close-claim/*.diff`) or `HEADER-SHA256SUMS` are included in the packet, violating `L1-LOCK.md` (*"packages full original source and test diffs"*) and `Packet Preamble` line 5 (*"Do not summarize code as a substitute for source text"*).
      2. **Tests demonstrably miss named `L1-LOCK.md` invariants**: Surviving production defects prove that `publication_race` does not enforce `L1-LOCK.md`'s *"raw-submit publication racing with free"* invariant (production raw submits still do not publish the transport watermark), `nonaligned` does not test freeing an already-retired non-page-aligned BO (`retired == true`), and `ffi_backing` does not test `nmv2_a830_ffi_free` or `nmv2_a830_ffi_close_ex` (`owns_transport == false`) when `nmv2_transport_bo_free_async` pends an imported BO and returns `NMV2_OK`, nor `nmv2_a830_ffi_close_ex` failing to latch `CLOSING` on wait timeout.

## New Findings

### Proven Failures

1. **`nmv2_transport_bo_free_async` inserts already-retired non-page-aligned (and zero-sized) BOs into `m3->buckets` instead of freeing them (`CHANGED_FUNCTION: nmv2_transport_iokit.c@3eaeddb0::nmv2_transport_bo_free_async`, lines 40–45, 73–83 vs. `::reap_pending_async_bos`, lines 96–99; violates `CONTRACT: L1-LOCK.md` Invariant 6 & Required regression evidence)**
   - `reap_pending_async_bos` (lines 96–98) explicitly bypasses cache insertion for `(ent.bo.flags & NMV2_BO_FLAG_IMPORTED) != 0u || ent.bo.size == 0u || (ent.bo.size & 4095u) != 0u` and calls `direct_bo_free_unlocked`.
   - In `nmv2_transport_bo_free_async`, line 40 checks only `if (is_imported && retired)`. Any non-imported BO with `(bo->size & 4095u) != 0u` (or `bo->size == 0u`) freed when `retired == true` (including `eff_fence == 0u` or an already-completed fence) takes the `if (retired)` branch at line 73 and is inserted by `cache_insert_or_collect_locked` into `m3->buckets[bo_size_class(sz)]`—polluting page-sized cache buckets with sub-page/unaligned BOs (risking undersized BO reuse on subsequent allocations) and returning `NMV2_OK` without ever executing `direct_bo_free_unlocked`.

2. **`NativeAdrenoVm::noteUse` and `NativeAdrenoVm::completed` truncate 64-bit fences `> UINT32_MAX` to 32 bits without range/zero validation (`CHANGED_FUNCTION: NativeAdrenoVm.cpp@current::NativeAdrenoVm::noteUse`, lines 6–7; `::completed`, lines 3–7; violates `CONTRACT: L1-LOCK.md` Invariant 1)**
   - Both methods accept `uint64_t fence`, check only `!fence`, and cast `uint32_t(fence)` into signed wrap arithmetic (`int32_t(...)`) instead of validating `fence <= UINT32_MAX` and calling `NativeAdrenoFenceAfter` / `NativeAdrenoFenceAtOrAfter`.
   - Any input with `fence > UINT32_MAX` and `(uint32_t)fence == 0` (e.g., `0x100000000ULL`) passes `!fence` and evaluates wrap arithmetic on sentinel `0`: in `noteUse`, `int32_t(0u - uint32_t(record->last_use)) > 0` is `true` for every live `last_use` in `[0x80000001, UINT32_MAX]`, clobbering the low 32 bits of `record->last_use` to `0` (so `retireJobAfterCompletion`'s `uint32_t(record->last_use) == fence` check at `NativeAdrenoVm::retireJobAfterCompletion` line 10 can never clear `last_use`); in `completed`, `done != 0 && int32_t(done - 0u) >= 0` returns `true` for every `done` in `[1, 0x7FFFFFFF]`. Nonzero upper-bit inputs (e.g., `0x100000005ULL`) silently alias to their low 32 bits.

3. **`cache_insert_or_collect_locked` drops already-popped cache victims on its post-`while` `UINT32_MAX` error exits (`CHANGED_FUNCTION: nmv2_transport_iokit.c@3eaeddb0::cache_insert_or_collect_locked`, lines 14–21, 41, 43; `::nmv2_transport_bo_free_async`, lines 75–81; `::reap_pending_async_bos`, lines 146–157; violates `CONTRACT: L1-LOCK.md` Invariant 6)**
   - Lines 14–21 pop entries out of `m3->buckets` into `victims[0..vcount-1]` via `pop_oldest_cache_entry_locked` (mutating `m3->buckets`, `cached_count`, and `cached_bytes`). Despite the comment on line 43 (`/* no mutation: counts stay paired */`), returning `UINT32_MAX` at line 41 or line 43 after `vcount > 0` causes both callers to release all overflow reservations and discard `victims[]` without calling `evict_victims_unlocked`, permanently leaking every popped BO handle and IOVA. (Currently masked only because `victim_cap >= 256` exceeds `256 - 16 = 240` while `cached_count <= 256`, making the `UINT32_MAX` guard itself broken whenever `vcount > 0`.)

4. **`nmv2_transport_bo_free_async` increments `m3->stats.bo_free_count` before error paths that retain caller ownership (`CHANGED_FUNCTION: nmv2_transport_iokit.c@3eaeddb0::nmv2_transport_bo_free_async`, lines 42, 72, 75–81, 86–90)**
   - `m3->stats.bo_free_count++` is executed before `direct_bo_free_unlocked` (line 44), before `vcount == UINT32_MAX` refusal (line 75), and before `pending_count == NMV2_BO_PENDING_MAX` returns `NMV2_ERR_NOT_READY` (line 86), overcounting `bo_free_count` across retries.

5. **Incomplete review packet omits modified production functions and all test diffs (`Packet Preamble` lines 5–10; `CONTRACT: L1-LOCK.md` Required regression evidence)**
   - `Packet Preamble` claims *"full current text of the functions changed since round 1"*, and `L1-LOCK.md` requires *"full original source and test diffs"*. However, the packet omits changed/new helpers directly called by the included code (`nmv2_transport_raw_call`, `raw_call_unlocked`, `fence_max`, `probe_fence_nonblocking`, `requeue_failed_locked`, `overflow_push_locked`, `overflow_release_locked`, `pop_oldest_cache_entry_locked`, `record_fence_tag`, `record_fence_tag_locked`, `direct_bo_free_unlocked`, `nmv2_transport_init_m3_state`, `nmv2_transport_bo_alloc`, `nmv2_transport_bo_import`, `mock_raw_call`, plus `NativeAdrenoSubmit.cpp`'s `atOrAfter`, `issued`, `retireCompletedLocked`, `orderLocked`), as well as `TASK-BO-LIFETIME-001-tests-v2.diff`, `REVALIDATION-REPORT.md`, `bo_lifetime_host.c` / `close-claim/*.diff`, and `HEADER-SHA256SUMS`.

### Hypotheses (Require Verification in Omitted Source)

1. **`probe_fence_nonblocking`, `nmv2_transport_bo_alloc` cache-hit check, and `mock_raw_call` (`NativeAdrenoMethodWaitFence`) wrap/zero-sentinel handling (`nmv2_transport_iokit.c`, omitted from packet)**: Still absent from Round 2; verify that `probe_fence_nonblocking(t, 0)` returns `true` for retired overflow/pending victims with `retire_fence == 0` while `probe_fence_nonblocking(t, f)` with `f != 0` returns `false` when `fence_page->retired == 0` and handles `UINT32_MAX -> 1` wrap via `NativeAdrenoFenceAtOrAfter`-equivalent logic.
2. **Leaf-lock discipline in `raw_call_unlocked` / `mock_raw_call` and reservation parity in `requeue_failed_locked` (`nmv2_transport_iokit.c`, omitted from packet)**: Verify `mock_raw_call` never re-enters `cache_lock` or violates `cache_lock` -> `iova_lock` ordering while `nmv2_transport_submit` (and `nmv2_transport_raw_call`) holds `cache_lock`, and verify `requeue_failed_locked(..., pre_reserved=true)` releases `1` `overflow_reserved` token whenever it places a failed victim into `m3->buckets` or `m3->pending` rather than `m3->overflow` (otherwise `m3->overflow_reserved` leaks and permanently blocks `nmv2_transport_close_ex` line 33 `overflow_reserved == 0u`).

## Round 3

STATUS: CHANGES_REQUESTED

## Summary Table (Round-1 Findings 1–14, Round-2 New Findings 1–5, Round-2 Hypotheses 1–2)

| Item | Subject | Round 3 Status | Key Verification / Remaining Defect Anchor |
|---|---|---|---|
| **R1-1** | `NativeAdrenoSubmit::rangesInFlight` zero-sentinel & wrap distance | **FIXED** | `FUNCTION_SEED: Submit::rangesInFlight` (`NativeAdrenoSubmit.cpp:359-379`); `TEST_DIFF_ROUND2: test_submit.cpp.diff` (`rangesInFlight(UINT32_MAX, 0)` & `(1, 0)` -> `kIOReturnUnsupported`) |
| **R1-2** | `NativeAdrenoSubmit::plan` wrap distance & backward sentinel guard | **FIXED** | `FUNCTION_SEED: Submit::plan` (`NativeAdrenoSubmit.cpp:464, 485`) guards `(p.issued == 0 && p.done != 0)` and uses `NativeAdrenoFenceDistance(p.done, p.issued) != n` |
| **R1-3** | Transport `fence_after` & `fence_max` zero-sentinel and 64-bit bounds | **FIXED** | `FUNCTION_SEED: transport::fence_after` (`nmv2_transport_iokit.c:193-196`) & `transport::fence_max` (`198-204`) clamp `> 0xFFFFFFFFULL` to `0u` order-independently |
| **R1-4** | `NativeAdrenoSubmit::atOrAfter` & `NativeAdrenoRing` zero-guarded wrap | **FIXED** | `FUNCTION_SEED: Submit::atOrAfter` (`NativeAdrenoSubmit.cpp:23`), `::issued` (`347`), `::retireCompletedLocked` (`103`), `::orderLocked` (`442`); `Ring::noteCompleted` (`378`), `::waitForSpace` (`436`), `::submitWords` (`323`) |
| **R1-5** | `NativeAdrenoSubmit::plan` & `::replay` partial-release retryability | **PARTIALLY FIXED** | `plan()` partial-release retryability fixed (`NativeAdrenoSubmit.cpp:466-473`); `replay()` `FailAll`/`PlanNone` branch (`NativeAdrenoSubmit.cpp:535`) initializes `ranges = 0` instead of `p.fault_ranges`, losing prior slot ranges across a 2nd failed `replay()` retry |
| **R1-6** | `NativeAdrenoSubmit::recover` cumulative `abandoned_ranges` on retry | **FIXED** | `FUNCTION_SEED: Submit::recover` (`NativeAdrenoSubmit.cpp:427, 435`) preserves `plan_.fault_ranges` across direct `recover()` retries (subject only to the `replay()` 2nd-retry caveat in R1-5) |
| **R1-7** | `nmv2_a830_ffi_free` UAF on pended imported BO & slab free behavior | **PARTIALLY FIXED** | Fabricated `retire_fence = 1ULL` removed, **but** direct HostImport `free(rep->host_va)` UAF when `bo_free_async` pends into `m3->pending` (`nmv2_transport_a830_ffi.c:387-390`) is untouched; pre-submit slab frees leak slots permanently (`368`); slab alloc/free bypasses `CLOSING` |
| **R1-8** | `nmv2_a830_ffi_close_ex` UAF, retryability, and `CLOSING` contract | **PARTIALLY FIXED** | `pend_after > pend_before` (`nmv2_transport_a830_ffi.c:184-199`) has immediate 16 MiB `free(ctx->slab_backing)` UAF when `bo_free_async` reaps >=1 older pending BO, AND double-free / permanent `NOT_READY` livelock on retry because `slab_initialized` stays `true` after handoff; `bo_free_async` `closing && retired` relaxation violates `L1-LOCK.md` Invariants 7–8 & `nmv2_transport.h:355` |
| **R1-9** | `nmv2_transport_close_ex` & `trim_bo_cache` failed-victim retention | **FIXED** | Verified across `nmv2_transport_trim_bo_cache` (`1512`), `requeue_failed_locked` (`410`), and `nmv2_transport_close_ex` (`953`) |
| **R1-10** | `m3->overflow` dynamic queue & pre-reservation token parity | **FIXED** | Verified across `overflow_reserve_locked` (`360`), `overflow_push_locked` (`390`), `overflow_release_locked` (`384`), `requeue_failed_locked` (`410`), `evict_victims_unlocked` (`452`), `reap_pending_async_bos` (`609`) |
| **R1-11** | `nmv2_transport_raw_call` & `nmv2_a830_ffi_submit_ibs` publication/gate | **PARTIALLY FIXED** | `nmv2_transport_raw_call` (`nmv2_transport_iokit.c:1034-1067`) now enforces `m3->closing` and publishes watermark+tags under `cache_lock`; `nmv2_a830_ffi_submit_ibs` (`nmv2_transport_a830_ffi.c:442-448`) still mutates non-atomic `ctx->last_submitted_fence` outside `cache_lock` (C11 data race & concurrent slab-free UAF) |
| **R1-12** | `init_m3_state` / `ensure_m3` serialization and atomic `t->m3` loads | **PARTIALLY FIXED** | `init_m3_state_locked` (`161`) publishes `t->m3` with `__ATOMIC_RELEASE` under `m3_init_lock`, **but** `evict_victims_unlocked` (`461-491`), `nmv2_iova_alloc` (`842, 881`), `nmv2_iova_free` (`894, 943`), and `nmv2_transport_get_m3_stats` (`1827`) remain non-atomic (with `iova_lock` mismatched unlock hazard) |
| **R1-13** | Kernel regression tests for named `L1-LOCK.md` invariants | **FIXED** | `test_submit.cpp` (`324-386` + `round2/test_submit.cpp.diff`) and `test_vm.cpp` (`round2/test_vm.cpp.diff`) verify quarantine suffix retry, `UINT32_MAX -> 1` ring issue & `retry_fence == 1`, `plan()` retry, and wrapped `last_use` |
| **R1-14** | Transport/FFI test diffs, Debian gate, `HEADER-SHA256SUMS` parity | **PARTIALLY FIXED** | All 7 headers match `HEADER-SHA256SUMS`, Debian green (`21/21` harness, `3/3` dual-mode kernel) + red gates verified, **but** tests still omit `ffi_free` / `ffi_close_ex` when `bo_free_async` pends an imported BO (`NMV2_OK`) and `ffi_close_ex` retry after `pend_after > pend_before` |
| **R2-New-1 (A1)** | `nmv2_transport_bo_free_async` retired non-page-aligned / zero-sized BO | **FIXED** | `FUNCTION_SEED: transport::nmv2_transport_bo_free_async` (`nmv2_transport_iokit.c:1464-1472`); `test_retired_nonaligned_direct_free` |
| **R2-New-2 (A2)** | `NativeAdrenoVm::noteUse` & `::completed` 64-bit fence truncation | **FIXED** | `FUNCTION_SEED: Vm::completed` (`NativeAdrenoVm.cpp:664-671`) & `Vm::noteUse` (`827-835`); `round2/test_vm.cpp.diff` |
| **R2-New-3 (A3)** | `cache_insert_or_collect_locked` `-1` refusal dropping popped victims | **PARTIALLY FIXED** | `FUNCTION_SEED: transport::cache_insert_or_collect_locked` (`nmv2_transport_iokit.c:581, 583`) returns `-1` **without** setting `*out_vcount = vcount;`, leaving caller `vcount == 0u` so `evict_victims_unlocked(..., 0u, true)` still drops all popped victims if `-1` is reached |
| **R2-New-4 (A4)** | `bo_free_count` incremented before error paths retaining ownership | **FIXED** | `FUNCTION_SEED: transport::nmv2_transport_bo_free_async` (`nmv2_transport_iokit.c:1437-1440, 1467-1470, 1501`); `test_bo_free_count_only_on_success` |
| **R2-New-5** | Complete deterministic review packet (`review-r3/build_packet.py`) | **FIXED** | Packet `fe482a84207ff4da5df22932e045ceebb7c039b09048ccc41095995911c3d586` includes all 98 functions (63 seeds + 35 callees), 7 full headers, all production & test diffs, and `COVERAGE.md` (`50/50` self-check PASS) |
| **R2-Hyp-1 (H1)** | `probe_fence_nonblocking`, `bo_alloc` cache-hit check, `WaitFence` wrap | **FIXED** | Verified in `probe_fence_nonblocking` (`598`), `m3_fence_page_poll` (`230`), `nmv2_transport_bo_alloc` (`1235`), and `round2/harness_backend.c.diff` + `test_waitfence_wrap` |
| **R2-Hyp-2 (H2)** | Leaf-lock discipline in `raw_call_unlocked`/`mock` & `requeue` parity | **FIXED** | Verified in `raw_call_unlocked` (`1022`), `mock_raw_call` (`462`), `mock_kernel_dispatch` (`95`), `requeue_failed_locked` (`410`), and `evict_victims_unlocked` (`452`) |

---

## Detailed Item-by-Item Audit

### 1. Round-1 Findings Re-Audit (1–14)

1. **R1-1 (`NativeAdrenoSubmit::rangesInFlight` zero-sentinel & wrap distance) — FIXED**
   - `FUNCTION_SEED: Submit::rangesInFlight` (`NativeAdrenoSubmit.cpp:365-367`) explicitly guards `if (issued == 0 && completed != 0) return kIOReturnUnsupported;` before evaluating `NativeAdrenoFenceDistance(completed, issued)`. `(0, 0)` returns `*ranges = 0` (`kIOReturnSuccess`), `(UINT32_MAX, 0)` and `(1, 0)` return `kIOReturnUnsupported`, and `UINT32_MAX -> 1` wrap counts `1` fence cleanly (`TEST_DIFF_ROUND2: test_submit.cpp.diff:354-364`).

2. **R1-2 (`NativeAdrenoSubmit::plan` wrap distance & backward sentinel guard) — FIXED**
   - `FUNCTION_SEED: Submit::plan` (`NativeAdrenoSubmit.cpp:464, 485`) guards `if (p.issued == 0 && p.done != 0) { *out = p; return kIOReturnUnsupported; }` and uses `NativeAdrenoFenceDistance(p.done, p.issued) != n`.

3. **R1-3 (Transport `fence_after` & `fence_max` zero-sentinel and 64-bit bounds) — FIXED**
   - `FUNCTION_SEED: transport::fence_after` (`nmv2_transport_iokit.c:193-196`) rejects `0u` and `> 0xFFFFFFFFULL`, and `FUNCTION_SEED: transport::fence_max` (`nmv2_transport_iokit.c:198-204`) normalizes `a > 0xFFFFFFFFULL` and `b > 0xFFFFFFFFULL` to `0u` up front, eliminating order dependence and out-of-range 64-bit leakage into `eff_fence`.

4. **R1-4 (`NativeAdrenoSubmit::atOrAfter` & `NativeAdrenoRing` zero-guarded wrap) — FIXED**
   - Full source verification of `FUNCTION_SEED: Submit::atOrAfter` (`NativeAdrenoSubmit.cpp:23`), `::issued` (`347`), `::retireCompletedLocked` (`103`), `::orderLocked` (`442`), and `Ring::submitWords` (`323`), `::noteCompleted` (`378`), `::poll` (`386`), `::wait` (`406`), `::observeFence` (`423`), and `::waitForSpace` (`436`) confirms consistent delegation to `NativeAdrenoFenceAtOrAfter` / `NativeAdrenoFenceAfter` / `NativeAdrenoNextFence`.

5. **R1-5 (`NativeAdrenoSubmit::plan` & `::replay` partial retirement retryability) — PARTIALLY FIXED**
   - **What is fixed**: `FUNCTION_SEED: Submit::plan` (`NativeAdrenoSubmit.cpp:466-473`) now returns non-poisoning `release_error` without committing a `FailAll` plan or faulting already-completed pre-`p.done` jobs; retrying `plan()` after clearing the failure resumes from `job.retired_count` (`TEST_DIFF_ROUND2: test_submit.cpp.diff:365-389`).
   - **What remains broken (Proven Failure)**: In `FUNCTION_SEED: Submit::replay` (`NativeAdrenoSubmit.cpp:531-545`), the `p.mode != NativeAdrenoSubmitPlanReplay` branch saves `const NativeAdrenoSubmitPlan p = plan_;`, clears `plan_ = NativeAdrenoSubmitPlan{};` (line 533), and initializes **`NativeAdrenoRangeMask ranges = 0;`** (line 535) instead of `NativeAdrenoRangeMask ranges = p.fault_ranges;` (compare `Submit::recover` line 427). If attempt 1 of `replay()` in `FailAll` mode retires slot A (`jobA.active = false`) and fails partway on slot B (`plan_.fault_ranges` saves `range(A) | range(B)`), and attempt 2 of `replay()` also fails on slot B (`p.mode == NativeAdrenoSubmitPlanNone`, `p.fault_ranges == range(A) | range(B)`), line 535 discards `p.fault_ranges`, `dropAllLocked` skips `!jobA.active`, and line 540 overwrites `plan_.fault_ranges` with `range(B)` alone—permanently dropping slot A's range from a subsequent `recover(&abandoned_ranges)`.

6. **R1-6 (`NativeAdrenoSubmit::recover` cumulative `abandoned_ranges` on retry) — FIXED**
   - `FUNCTION_SEED: Submit::recover` (`NativeAdrenoSubmit.cpp:427, 435`) seeds `NativeAdrenoRangeMask ranges = plan_.fault_ranges;` and persists `plan_.fault_ranges = ranges;` on partial non-poisoning errors (subject only to the 2nd-retry `replay()` overwrite in R1-5).

7. **R1-7 (`nmv2_a830_ffi_free` UAF on pended imported BO & slab free behavior) — PARTIALLY FIXED (PROVEN UAF & SLAB LEAK STILL PRESENT)**
   - **What is fixed**: `FUNCTION_SEED: ffi::nmv2_a830_ffi_free` (`nmv2_transport_a830_ffi.c:368`) and `::reclaim_retired_slab_slots` (`66`) no longer fabricate `retire_fence = 1ULL` or truncate `retire_fence > 0xFFFFFFFFULL`.
   - **What remains broken (Proven Failures)**:
     1. **Immediate `free(rep->host_va)` UAF when `nmv2_transport_bo_free_async` pends the imported BO**: Lines 375–392 of `nmv2_transport_a830_ffi.c` were untouched in Round 2 (`PROD_DIFF_941D462A_TO_ACTIVE`). Because `nmv2_transport_bo_free_async` returns `NMV2_OK` both when it synchronously frees an imported BO and when it enqueues an unretired imported BO into `m3->pending` (`nmv2_transport_iokit.c:1494-1505`), any scenario where `retired == false` inside `bo_free_async` causes line 389 (`if (st == NMV2_OK && ...) free((void *)(uintptr_t)rep->host_va);`) to return live DMA-mapped host pages to libc `malloc` while the kernel `importTask` pin and SMMU mapping remain active in `m3->pending`:
        - On a shared transport (`nmv2_a830_ffi_open_with_transport(t, false, &ctx)`), `ctx->last_submitted_fence` is `0` (or already retired), so line 377 is skipped (or returns `NMV2_OK`), while `t->m3->fence_tags[rep->handle]` or `t->m3->last_submitted_fence` holds an unretired transport/raw submit fence `F`; `bo_free_async` pends `bo` at `retire_fence = F` and returns `NMV2_OK`, and `nmv2_a830_ffi_free` immediately frees `rep->host_va`.
        - Even on an owned transport, `nmv2_a830_ffi_wait_fence` (`463-471`) short-circuits via `nmv2_a830_ffi_fast_poll_fence` -> `read_retired_fence_fast` (`54-59`), which ignores `fp->flags != 0` and `fp->epoch != t->last_fence_epoch` (see New Finding 3 below), whereas `probe_fence_nonblocking` -> `m3_fence_page_poll` (`nmv2_transport_iokit.c:275`) rejects `flags != 0 || epoch != t->last_fence_epoch` and falls back to kernel `WaitFence(0)`; whenever kernel `WaitFence(0)` returns `TIMEOUT`, `bo_free_async` pends `bo` and returns `NMV2_OK`, and `nmv2_a830_ffi_free` immediately frees `rep->host_va` (the same also occurs if a concurrent `nmv2_a830_ffi_submit_ibs` lands between lines 377 and 387).
     2. **Permanent slab slot and byte leak on pre-submit `nmv2_a830_ffi_free`**: See New Finding 2 below.
     3. **Slab route bypasses `CLOSING`**: Once `ctx->slab_initialized == true`, neither `nmv2_a830_ffi_alloc` (`nmv2_transport_a830_ffi.c:318-357`, because `ensure_host_import_slab` returns `NMV2_OK` at line 83 without calling `bo_import`) nor `nmv2_a830_ffi_free` (`363-373`) checks `ctx->transport->m3->closing`, violating `CONTRACT: L1-LOCK.md` Invariant 7 (*"Closing blocks new allocations, imports, submissions, and frees"*).

8. **R1-8 (`nmv2_a830_ffi_close_ex` UAF, retryability, and `CLOSING` contract) — PARTIALLY FIXED (PROVEN UAF, RETRY LIVELOCK & CONTRACT CONFLICT)**
   - **What is fixed**: `FUNCTION_SEED: ffi::nmv2_a830_ffi_close_ex` (`nmv2_transport_a830_ffi.c:172-182, 200-203`) splits `timeout_ns` into `half = timeout_ns / 2u` across FFI wait and transport close, and latches `CLOSING` via `nmv2_transport_close_ex(ctx->transport, 0u)` when an owned transport's FFI wait times out.
   - **What remains broken (Proven Failures)**:
     1. **Immediate 16 MiB `free(ctx->slab_backing)` UAF & retry double-free / permanent `NOT_READY` livelock in `pend_after > pend_before`**: See New Finding 1 below.
     2. **Non-owned `nmv2_a830_ffi_close_ex` timeout does not block subsequent FFI calls**: When `ctx->owns_transport == false`, timing out at line 175 returns `NMV2_ERR_TIMEOUT` without latching any `ctx->closing` flag on the FFI context, leaving `nmv2_a830_ffi_alloc` / `submit_ibs` / `free` unblocked.
     3. **Public `nmv2_transport_bo_free_async` `CLOSING` relaxation violates `L1-LOCK.md` Invariants 7–8 and `nmv2_transport.h:355`, re-populates `m3->buckets` during `CLOSING`, and races across lock drop**:
        - `CONTRACT: L1-LOCK.md` Invariants 7 & 8 (*"Closing blocks new allocations, imports, submissions, and frees"*; *"marks the transport closing, then rejects new allocation/import/submit/free calls"*) and locked header `HEADER: nmv2_transport.h:355` (*"While CLOSING, new alloc/import/submit/free operations return NOT_READY"*) mandate rejecting public frees once `CLOSING` is latched. Changing `nmv2_transport_bo_free_async` (`nmv2_transport_iokit.c:1405-1430`) to only reject `if (closing && !retired)` allows public `nmv2_transport_bo_free` / `bo_free_async` calls to succeed during `CLOSING` whenever `eff_fence` has retired.
        - Worse, when `closing == true && retired == true`, any page-aligned non-imported BO takes line 1483 (`cache_insert_or_collect_locked`), **inserting new entries into `m3->buckets` while `m3->closing == true`** (unlike `requeue_failed_locked` line 419 which explicitly checks `!m3->closing`).
        - Additionally, `closing = m3->closing` is snapshotted at line 1406 before dropping `cache_lock` at line 1423 (across `probe_fence_nonblocking` and `reap_pending_async_bos`) and is **never re-checked when `cache_lock` is re-acquired at line 1474**: a concurrent `bo_free_async` that passed line 1406 before `nmv2_transport_close_ex` latched `m3->closing = true` can enqueue a new unretired BO into `m3->pending` at line 1495 *after* `close_ex` already computed `last_fence` (`nmv2_transport_iokit.c:967-976`). (`nmv2_a830_ffi_close_ex` only hit `m3->closing` on its own internal `ctx->slab_bo` because it latched `nmv2_transport_close_ex(ctx->transport, 0u)` at line 178 *before* handing off `ctx->slab_bo` to the transport!)

9. **R1-9 (`nmv2_transport_close_ex` & `nmv2_transport_trim_bo_cache` failed-victim retention) — FIXED**
   - Verified with `requeue_failed_locked` (`410`), `nmv2_transport_trim_bo_cache` (`1512`), and `nmv2_transport_close_ex` (`953`) in full: bucket entries remain in place marked `evicting = true` across `direct_bo_free_unlocked`, `requeue_failed_locked` refuses bucket re-insertion when `m3->closing == true`, and `close_ex` requires `pending_count == 0 && overflow_count == 0 && cached_count == 0 && overflow_reserved == 0` with no `claimed` or `evicting` slots before destroying `m3` and `transport`.

10. **R1-10 (`m3->overflow` dynamic queue & reservation token parity) — FIXED**
    - Verified across `overflow_reserve_locked` (`360`), `overflow_release_locked` (`384`), `overflow_push_locked` (`390`), `requeue_failed_locked` (`410`), `evict_victims_unlocked` (`452`), and `reap_pending_async_bos` (`609`).

11. **R1-11 (`nmv2_transport_raw_call` & `nmv2_a830_ffi_submit_ibs` publication and `closing` gate) — PARTIALLY FIXED**
    - **What is fixed**: `FUNCTION_SEED: transport::nmv2_transport_raw_call` (`nmv2_transport_iokit.c:1034-1067`) now acquires `m3->cache_lock` on `NativeAdrenoMethodSubmit`, rejects when `m3->closing` is set, dispatches via `raw_call_unlocked`, and publishes `m3->last_submitted_fence` + `record_fence_tag_locked` for all `sub->buffers[i].handle` before unlocking `cache_lock`. `FUNCTION_SEED: ffi::nmv2_a830_ffi_submit_ibs` (`nmv2_transport_a830_ffi.c:442-448`) rejects `rep.fence == 0u || rep.fence > 0xFFFFFFFFULL` and uses wrap-safe sequence max.
    - **What remains broken (Proven Failure)**:
      1. In `nmv2_a830_ffi_submit_ibs` (`nmv2_transport_a830_ffi.c:445-448`), `ctx->last_submitted_fence` is still a plain non-atomic `uint64_t` read and written **outside `cache_lock`** while `nmv2_a830_ffi_free` (`368, 375, 377, 387`) and `nmv2_a830_ffi_close_ex` (`173, 175, 187`) read it unsynchronized—a C11 data race. For `NMV2_A830_ROUTE_HOST_IMPORT_SLAB` frees (`nmv2_a830_ffi_free:363-372`), which never consult `m3->last_submitted_fence` or `m3->fence_tags` under `cache_lock`, a concurrent `nmv2_a830_ffi_free` executing after `nmv2_transport_raw_call(Submit)` unlocks `cache_lock` and before line 447 updates `ctx->last_submitted_fence` stamps `sl->retire_fence` with the stale already-retired fence, immediately reclaims the slab slot in `reclaim_retired_slab_slots` (line 369), and allows reuse of in-flight GPU command/data slab memory.
      2. Unlike `nmv2_transport_submit` (`nmv2_transport_iokit.c:1650-1653`), `nmv2_transport_raw_call` (`1054-1062`) returns `NMV2_OK` (with unpublished watermark/tags) instead of `NMV2_ERR_TRANSPORT` if a backend returns `NMV2_OK` with `rep->fence == 0u || rep->fence > 0xFFFFFFFFULL`.

12. **R1-12 (`init_m3_state` / `ensure_m3` serialization and atomic `t->m3` loads) — PARTIALLY FIXED**
    - **What is fixed**: `FUNCTION_SEED: transport::init_m3_state_locked` (`nmv2_transport_iokit.c:161-190`), `::nmv2_transport_init_m3_state` (`205-211`), and `::ensure_m3` (`213-227`) serialize M3 allocation under `m3_init_lock` and publish `t->m3` via `__atomic_store_n(&t->m3, m3, __ATOMIC_RELEASE)` after initializing all fields and mutexes; `set_ws_process`, `m3_fence_page_poll`, `reap_pending_async_bos`, `trim_bo_cache`, and `m3_pooled_count` now load `t->m3` with `__ATOMIC_ACQUIRE`.
    - **What remains broken (Proven Failure)**: Contrary to `FIX_MAP: round2-fix-map.md` B12 (*"all `t->m3` loads atomic"*), `FUNCTION_SEED: transport::evict_victims_unlocked` (`nmv2_transport_iokit.c:461, 463, 473, 481, 485, 491`—explicitly cited in Round 2 Finding 12 bullet 2), `FUNCTION_CALLEE_CLOSURE: transport::nmv2_iova_alloc` (`842, 881`), `::nmv2_iova_free` (`894, 943`), and `nmv2_transport_get_m3_stats` (`1827`) still perform non-atomic reads of `t->m3` (and `evict_victims_unlocked:461` reads `t->m3->ws_process` without `cache_lock`). Worse, `nmv2_iova_alloc` and `nmv2_iova_free` re-read `t->m3` at unlock without caching the pointer locked at entry (see New Finding 4 below).

13. **R1-13 (Kernel regression tests for named `L1-LOCK.md` invariants) — FIXED**
    - Verified in `test_submit.cpp` (`324-386` + `TEST_DIFF_ROUND2: test_submit.cpp.diff`) and `test_vm.cpp` (`TEST_DIFF: TASK-BO-LIFETIME-001-tests-v2.diff` + `TEST_DIFF_ROUND2: test_vm.cpp.diff`): partial multi-handle quarantine failure + `clearQuarantine` suffix retry, `UINT32_MAX -> 1` ring wrap via `NativeAdrenoRingTestAccess::seedSeqno` and `retry_fence == 1`, `(UINT32_MAX, 0)` backward sentinel rejection, `plan()` partial-release retryability, 64-bit `> UINT32_MAX` fence rejection, and live wrapped `last_use == 1` blocking `idle()` / `unmap()`.

14. **R1-14 (Transport/FFI test diffs, Debian run gate, `HEADER-SHA256SUMS` parity, and remaining FFI test gaps) — PARTIALLY FIXED**
    - **What is fixed**: All 7 locked headers match `HEADER_SHA256SUMS` byte-for-byte; full test diffs (`TASK-BO-LIFETIME-001-tests-v2.diff`, `close-claim/*.diff`, `tests/round2/*.diff`) and `EVIDENCE_EXCERPT_ROUND2: COVERAGE.md` / `source-sha256.txt` are packaged and verified (`21/21` harness GREEN, `3/3` dual-mode kernel GREEN, pre-round2 RED failures confirmed).
    - **What remains broken**: `bo_lifetime_host.c` still lacks regression cases for (a) `nmv2_a830_ffi_free` and non-owned `nmv2_a830_ffi_close_ex` when `nmv2_transport_bo_free_async` pends an imported BO into `m3->pending` and returns `NMV2_OK` (including when an older retired pending entry is reaped in the same call), (b) retrying `nmv2_a830_ffi_close_ex` after `pend_after > pend_before` returned `NOT_READY`/`TIMEOUT`, and (c) reclaiming a pre-submit freed slab slot (`retire_fence == 0` at free time) so 512+ pre-submit alloc/free cycles do not exhaust `NMV2_A830_RING_SLAB_MAX_SLOTS`.

---

### 2. Round-2 New Findings (1–5) & Hypotheses (1–2) Re-Audit

1. **R2-New-1 / A1 (`nmv2_transport_bo_free_async` retired non-page-aligned & zero-sized BO direct free) — FIXED**
   - `FUNCTION_SEED: transport::nmv2_transport_bo_free_async` (`nmv2_transport_iokit.c:1464-1472`) routes `retired && (bo->size == 0u || (bo->size & 4095u) != 0u)` straight to `direct_bo_free_unlocked(t, bo)` without touching `m3->buckets`, verified by `test_retired_nonaligned_direct_free` (`TEST_DIFF_ROUND2: bo_lifetime_host.c.diff:498-518`).

2. **R2-New-2 / A2 (`NativeAdrenoVm::noteUse` & `::completed` 64-bit fence truncation) — FIXED**
   - `FUNCTION_SEED: Vm::completed` (`NativeAdrenoVm.cpp:664-671`) returns `false` for `fence > UINT32_MAX` and calls `NativeAdrenoFenceAtOrAfter(done, (uint32_t)fence)` after checking `done != 0`; `FUNCTION_SEED: Vm::noteUse` (`827-835`) rejects `fence > UINT32_MAX` with `kIOReturnBadArgument` and uses `NativeAdrenoFenceAfter`, verified by `TEST_DIFF_ROUND2: test_vm.cpp.diff:132-144, 784-791`.

3. **R2-New-3 / A3 (`cache_insert_or_collect_locked` `-1` refusal dropping popped victims) & Judgment on `COVERAGE.md` Indirect Coverage — PARTIALLY FIXED**
   - **Code defect remaining in the `-1` branch (Proven Bug)**: In `FUNCTION_SEED: transport::cache_insert_or_collect_locked` (`nmv2_transport_iokit.c:530-596`), both callers (`reap_pending_async_bos:743` and `nmv2_transport_bo_free_async:1462`) initialize `uint32_t vcount = 0u;` and pass `&vcount` as `out_vcount`. However, after the `while` loop (`546-553`) pops `vcount` entries out of `m3->buckets` into `victims[0..vcount-1]`, **neither `return -1;` exit (`line 581` and `line 583`) assigns `*out_vcount = vcount;`**! Consequently, on a `-1` return, caller `vcount` stays `0u`, `overflow_release_locked(m3, cap - 0u)` releases the entire reservation, and `evict_victims_unlocked(t, victims, 0u, true)` is a no-op—still leaking every popped BO handle and IOVA.
   - **Judgment on `COVERAGE.md` indirect coverage**: Under the current constants (`victim_cap` = `256` in `bo_free_async` and `384` in `reap_pending_async_bos`, `max_entries <= 256`), entering `if (free_slot < 0)` requires all 16 slots of `buckets[cls]` to be occupied (and for `oldest_slot < 0`, all 16 must be `evicting`, which `pop_oldest_cache_entry_locked` skips), bounding `vcount <= 256 - 16 = 240 < victim_cap`. Thus `-1` is unreachable through the public API today—which is why the missing `*out_vcount = vcount;` escaped the test suite. Once `*out_vcount = vcount;` is written before both `return -1;` exits (or `*out_vcount` is updated incrementally on every pop), indirect public coverage via `full_bucket_insert_after_failed_trim` + `trim_close_batch_failure` **is acceptable** and requires no production test-only seam.

4. **R2-New-4 / A4 (`nmv2_transport_bo_free_async` incrementing `bo_free_count` before error paths) — FIXED**
   - `m3->stats.bo_free_count++` now executes only after `direct_bo_free_unlocked` returns `NMV2_OK` (`nmv2_transport_iokit.c:1437-1440, 1467-1470`) or after cache/pending handoff succeeds (`1501`), verified by `test_bo_free_count_only_on_success` (`TEST_DIFF_ROUND2: bo_lifetime_host.c.diff:520-540`).

5. **R2-New-5 (Incomplete review packet) — FIXED**
   - `docs/handoff/bo-lifetime-fix14-21g/review-r3/build_packet.py` deterministically assembled `packet.txt` (`fe482a84207ff4da5df22932e045ceebb7c039b09048ccc41095995911c3d586`) with all 98 verbatim functions, all 7 locked headers verified against `HEADER-SHA256SUMS`, all production and test diffs including `tests/round2/`, and `COVERAGE.md`, passing the `50/50` self-check.

6. **R2-Hypothesis-1 (`probe_fence_nonblocking`, `bo_alloc` cache-hit check, mock/harness `WaitFence` wrap) — FIXED**
   - Verified in `FUNCTION_SEED: transport::probe_fence_nonblocking` (`598`), `::m3_fence_page_poll` (`230`), `::nmv2_transport_bo_alloc` (`1235`), and `TEST_DIFF_ROUND2: harness_backend.c.diff:156-165` + `test_waitfence_wrap`. (`refs/.../nmv2_transport_mock.c` is frozen reference material not compiled into `f1-stage-c-work`.)

7. **R2-Hypothesis-2 (Leaf-lock discipline in `raw_call_unlocked`/`mock_raw_call` and token parity in `requeue_failed_locked`) — FIXED**
   - Verified in `FUNCTION_SEED: transport::raw_call_unlocked` (`1022`), `mock::mock_raw_call` (`462`), `mock::mock_kernel_dispatch` (`95`), `transport::requeue_failed_locked` (`410`), and `transport::evict_victims_unlocked` (`452`).

---

## New Findings (Round 3)

### Proven Failures

1. **`nmv2_a830_ffi_close_ex` `pend_after > pend_before` heuristic causes both immediate 16 MiB `free(ctx->slab_backing)` UAF and retry double-free / permanent `NMV2_ERR_NOT_READY` livelock (`FUNCTION_SEED: ffi::nmv2_a830_ffi_close_ex`, `nmv2_transport_a830_ffi.c:183-208`; violates `CONTRACT: L1-LOCK.md` Invariants 6 & 7)**
   - **False-negative `pend_after <= pend_before` -> immediate 16 MiB slab UAF (`owns_transport == false`)**: Line 185 samples `pend_before`, line 187 calls `nmv2_transport_bo_free_async(ctx->transport, &slab, ctx->last_submitted_fence)`, and line 189 samples `pend_after`. Inside `nmv2_transport_bo_free_async`, line 1433 runs `reap_pending_async_bos(t, false)` *before* line 1495 pends an unretired `slab`. Whenever `m3->pending` holds `>= 1` older retired BO at entry (`pend_before == K >= 1`) while `slab` is unretired on the shared transport (`retired == false`), `reap_pending_async_bos` reaps `R >= 1` older entries and `bo_free_async` pends `slab`, yielding `pend_after = K - R + 1 <= pend_before` (the same occurs if another thread reaps an entry concurrently). `pend_after > pend_before` evaluates to `false`, lines 196–197 clear `ctx->slab_initialized`, and line 207 executes `free(ctx->slab_backing)` while `slab_bo` is still queued in `m3->pending` and mapped in the kernel/SMMU.
   - **Retry double-handoff / double-free / permanent `NMV2_ERR_NOT_READY` livelock**: Whenever `pend_after > pend_before` *is* `true` (`pend_before == 0, pend_after == 1`), `nmv2_transport_bo_free_async` has already returned `NMV2_OK` and transferred ownership of `ctx->slab_bo.handle` into `transport->m3->pending` (`L1-LOCK.md` Invariant 6). Yet lines 191–195 leave `ctx->slab_initialized = true` and `ctx->slab_bo.handle` non-zero before returning `NMV2_ERR_NOT_READY` (for `!owns_transport`, line 194) or `NMV2_ERR_TIMEOUT` (for `owns_transport` when `nmv2_transport_close_ex` times out at line 201). On retry after fence retirement, line 187 calls `nmv2_transport_bo_free_async` a **second** time on the already-transferred `ctx->slab_bo.handle`: `reap_pending_async_bos` (line 1433) frees the handle in the kernel (`BoFree` #1 -> `NMV2_OK`), and `direct_bo_free_unlocked` (line 1436) immediately issues `BoFree` #2 on the dead (or recycled!) handle (`NMV2_ERR_INVALID_ARG`), causing line 190 (`if (fst != NMV2_OK) return NMV2_ERR_NOT_READY;`) to fail permanently on every retry (or, if retried before retirement, pushing a duplicate `slab_bo` entry into `m3->pending` and double-freeing handle + IOVA on reap).

2. **`nmv2_a830_ffi_free` permanently leaks pre-submit freed slab slots and byte budget (`FUNCTION_SEED: ffi::nmv2_a830_ffi_free`, `nmv2_transport_a830_ffi.c:363-373` vs. `::reclaim_retired_slab_slots`, `line 66` and `::nmv2_a830_ffi_alloc`, `lines 341-346`)**
   - Live unfreed slab allocations are initialized with `{active = true, retire_fence = 0ULL}` (`nmv2_a830_ffi_alloc:341-344`). When a caller frees a slab allocation while `ctx->last_submitted_fence == 0ULL` (before the context's first submit), `nmv2_a830_ffi_free` (line 368) sets `sl->retire_fence = ctx->last_submitted_fence` (`0ULL`) while leaving `sl->active = true` and `ctx->slab_used` unchanged, and `reclaim_retired_slab_slots` (line 66) skips `sl->retire_fence == 0ULL`. The freed slot is permanently indistinguishable from an unfreed caller allocation (confirmed by `TEST_DIFF_ROUND2: bo_lifetime_host.c.diff:113-115`), leaking `sl->size` bytes and 1 of `NMV2_A830_RING_SLAB_MAX_SLOTS` (512) forever; 512 pre-submit alloc/free pairs exhaust the slab with `NMV2_ERR_CAPACITY`.

3. **`read_retired_fence_fast` / `nmv2_a830_ffi_fast_poll_fence` omits `__ATOMIC_ACQUIRE`, `fence_page_mapped`/`version` checks, and Turnip 0050 `flags`/`epoch` seqlock validation (`FUNCTION_CALLEE_CLOSURE: ffi::read_retired_fence_fast`, `nmv2_transport_a830_ffi.c:54-59`; `FUNCTION_SEED: ffi::nmv2_a830_ffi_fast_poll_fence`, `lines 457-461`; violates `CONTRACT: L1-LOCK.md` Invariants 1, 6 & 7)**
   - Unlike `m3_fence_page_poll` (`nmv2_transport_iokit.c:230-282`), `read_retired_fence_fast` reads `fp->magic` and `fp->retired` via plain non-atomic `volatile` loads (no ARM64 acquire barrier before freeing/reusing DMA-written host memory) and never checks `t->fence_page_mapped`, `fp->version == NMV2_FENCE_PAGE_VERSION`, `fp->flags == 0u` (`NativeAdrenoFenceFlagLost` / `Polling` / `Recovering`), or `fp->epoch == t->last_fence_epoch`. Because `nmv2_a830_ffi_wait_fence` (`463-471`) short-circuits on `nmv2_a830_ffi_fast_poll_fence`, `nmv2_a830_ffi_free`, `nmv2_a830_ffi_close_ex`, and `reclaim_retired_slab_slots` bypass kernel `WaitFence` during recovery/epoch transitions and disagree with `probe_fence_nonblocking`.

4. **`nmv2_iova_alloc` and `nmv2_iova_free` re-read non-atomic `t->m3` separately at lock and unlock, unlocking an unheld `iova_lock` across lazy `ensure_m3` (`FUNCTION_CALLEE_CLOSURE: transport::nmv2_iova_alloc`, `nmv2_transport_iokit.c:842, 881`; `::nmv2_iova_free`, `lines 894, 943`; violates `CONTRACT: L1-LOCK.md` Invariants 8 & 9)**
   - Both functions execute `if (t->m3) pthread_mutex_lock(&t->m3->iova_lock);` at entry and `if (t->m3) pthread_mutex_unlock(&t->m3->iova_lock);` at exit without atomic loads or caching the locked `m3` pointer. If Thread A enters `nmv2_iova_alloc` / `nmv2_iova_free` while `t->m3 == NULL` and Thread B concurrently initializes `t->m3` via `ensure_m3(t)`, Thread A mutates `t->iova_alloc` without holding `iova_lock` (racing with Thread B) and then calls `pthread_mutex_unlock(&t->m3->iova_lock)` on a mutex Thread A never locked (POSIX undefined behavior).

### Hypotheses

None — all relevant production, helper, header, mock/harness, and test sources are now present verbatim in `review-r3/packet.txt` (`fe482a84207ff4da5df22932e045ceebb7c039b09048ccc41095995911c3d586`). (Test-harness hygiene note: `harness_backend.c:158-163` should also reject `r->fence > 0xFFFFFFFFULL` with `NMV2_ERR_INVALID_ARG` to match kernel `NativeAdrenoUserClient::waitFence` line 1082 rather than truncating 64-bit `retired - r->fence`.)

## Round 4

STATUS: CHANGES_REQUESTED

## Summary Table — Round 3 Open Items Re-Audit (`R1-*`, `R2-A3`, `R3-New-1..4`)

| Item | Subject | Round 3 Status | Round 4 Status | Verification / Remaining Defect Anchor |
|---|---|---|---|---|
| **R1-5** | `NativeAdrenoSubmit::plan` & `::replay` partial-release retryability | PARTIALLY FIXED | **FIXED** | `FUNCTION_SEED: Submit::replay` (`NativeAdrenoSubmit.cpp:535`) seeds `ranges = p.fault_ranges;` and preserves `plan_.fault_ranges = ranges;` across 2nd+ failed `replay()` retries; `test_submit.cpp:390-419` PASS (`3/3` dual-mode GREEN, RED exit 1) |
| **R1-7** | `nmv2_a830_ffi_free` UAF on pended imported BO, slab free, & `CLOSING` | PARTIALLY FIXED | **PARTIALLY FIXED** | Direct HostImport `host_va` UAF fixed via synchronous kernel-gated `raw_call(NativeAdrenoMethodBoFree)` (`nmv2_transport_a830_ffi.c:418-424`), **but**: (1) `raw_call(BoFree)` never calls `nmv2_iova_free(ctx->transport, rep->iova, rep->size_bytes)`, deterministically leaking every direct-HostImport IOVA (**R4-New-1**); (2) slab free (`393-404`) checks only `ffi_fence_load(ctx)` (`0` or stale when submitted via shared `nmv2_transport_t`), reclaiming in-flight slab slots (**R4-New-2**); (3) transport-level `t->m3->closing` (`ctx->closing == false`) is still bypassed by slab `ffi_alloc` (`340-374`) and both `ffi_free` routes (`390-425`), and `ctx->closing` (`44`) is non-atomic |
| **R1-8** | `nmv2_a830_ffi_close_ex` UAF, retryability, & uniform `CLOSING` contract | PARTIALLY FIXED | **PARTIALLY FIXED** | `nmv2_transport_bo_free_async` (`nmv2_transport_iokit.c:1415-1418, 1437-1443, 1487-1491`) uniformly rejects `m3->closing` at all 3 lock points (`test_closing_free_uniform` PASS), and `nmv2_a830_ffi_close_ex` (`nmv2_transport_a830_ffi.c:202, 214-224`) latches `ctx->closing` and eliminates `slab_backing` UAF + retry livelock via `raw_call(BoFree)`, **but** omits `nmv2_iova_free(ctx->transport, slab_iova, slab_size)` after `raw_call(BoFree)` (`217-223`), leaking 16 MiB IOVA on every closed non-owned FFI context (**R4-New-1**), and writes non-atomic `ctx->closing` (`202`) |
| **R1-11** | `nmv2_transport_raw_call` & `nmv2_a830_ffi_submit_ibs` publication/gate | PARTIALLY FIXED | **FIXED** | `nmv2_transport_raw_call` (`nmv2_transport_iokit.c:1061-1064`) rejects `rep->fence == 0u \|\| rep->fence > 0xFFFFFFFFULL` with `NMV2_ERR_TRANSPORT`; `nmv2_a830_ffi_submit_ibs` (`nmv2_transport_a830_ffi.c:47-57, 477`) publishes `ctx->last_submitted_fence` atomically via half-range CAS `ffi_fence_store_max` (shared-transport slab-free consultation of `m3` watermark/tag tracked under **R1-7** / **R4-New-2**) |
| **R1-12** | `init_m3_state` / `ensure_m3` serialization and atomic `t->m3` loads | PARTIALLY FIXED | **PARTIALLY FIXED** | `nmv2_iova_alloc` (`843`), `nmv2_iova_free` (`896`), and `nmv2_transport_get_m3_stats` (`1844`) now use `__atomic_load_n(&t->m3, __ATOMIC_ACQUIRE)`, **but** `evict_victims_unlocked` (`nmv2_transport_iokit.c:461, 463, 473, 481, 485, 491`, plus unsynchronized `t->m3->ws_process` read outside `cache_lock`), `init_m3_state_locked` (`179-188`), `m3_fence_page_poll` (`239-241, 279-281`), and `nmv2_transport_close_ex` (`958-1006`) still dereference `t->m3` non-atomically |
| **R1-14** | Transport/FFI test diffs, Debian gate, `HEADER-SHA256SUMS` & coverage | PARTIALLY FIXED | **PARTIALLY FIXED** | All 7 headers match `HEADER-SHA256SUMS`; `27/27` `bo_lifetime_host` + `3/3` dual-mode kernel GREEN and per-case RED proofs verified, **but** harness lacks client-IOVA reclamation assertions (missing the 100% deterministic `ffi_free`/`ffi_close_ex` IOVA leak), shared-transport unretired slab-free + transport-`CLOSING` FFI cases, and lazy-`m3` (`t->m3 == NULL`) `concurrent_iova_churn` |
| **R2-A3** | `cache_insert_or_collect_locked` `-1` refusal dropping popped victims | PARTIALLY FIXED | **FIXED** | `FUNCTION_SEED: transport::cache_insert_or_collect_locked` (`nmv2_transport_iokit.c:578, 581`) sets `*out_vcount = vcount;` on both `return -1;` exits so callers release `cap - vcount` tokens and evict/requeue all `vcount` popped victims |
| **R3-New-1** | `nmv2_a830_ffi_close_ex` `pend_after > pend_before` 16 MiB UAF & retry livelock | NEW (OPEN) | **FIXED** | `pend_after > pend_before` heuristic removed (`nmv2_transport_a830_ffi.c:214-224`); kernel-gated `raw_call(BoFree)` keeps `slab_initialized` & `slab_backing` live on refusal and retries cleanly (`test_ffi_close_reaped_pending_slab` PASS; newly introduced IOVA leak tracked as **R4-New-1**) |
| **R3-New-2** | `nmv2_a830_ffi_free` pre-submit slab slot & byte-budget leak | NEW (OPEN) | **PARTIALLY FIXED** | Isolated pre-submit frees (`ffi_fence_load(ctx) == 0u`, `nmv2_transport_a830_ffi.c:393-401`) reclaim slot & `slab_used` (`test_ffi_slab_presubmit_cycles` 600 cycles PASS), **but** checking only `ffi_fence_load(ctx)` without `t->m3` tag/watermark reclaims in-flight slab slots submitted via a shared `nmv2_transport_t` (**R4-New-2**) |
| **R3-New-3** | `read_retired_fence_fast` missing `__ATOMIC_ACQUIRE`, `version`, `flags`/`epoch` seqlock | NEW (OPEN) | **FIXED** | `FUNCTION_CALLEE_CLOSURE: ffi::read_retired_fence_fast` (`nmv2_transport_a830_ffi.c:67-88`) validates `fence_page_mapped`, `magic`, `version == 2`, 4-attempt Turnip 0050 seqlock with `__ATOMIC_ACQUIRE` fences, `flags == 0`, and `epoch == last_fence_epoch`; `reclaim_retired_slab_slots` (`96-97`) adds `< 0x40000000u` quarter-ring guard (`test_ffi_wait_flags_epoch` PASS) |
| **R3-New-4** | `nmv2_iova_alloc` / `nmv2_iova_free` vs concurrent `ensure_m3` race | NEW (OPEN) | **PARTIALLY FIXED** | Caching `m3 = __atomic_load_n(&t->m3, __ATOMIC_ACQUIRE)` (`nmv2_transport_iokit.c:843, 882, 896, 945`) fixes the mismatched `pthread_mutex_unlock` POSIX UB, **but** when `t->m3 == NULL` at entry Thread A still mutates `t->iova_alloc` **unlocked** while Thread B runs `ensure_m3(t)` and mutates `t->iova_alloc` under `m3->iova_lock` |

## Regression Check — Previously FIXED Items (`R1-*`, `R2-*`)

| Item | Subject | Round 4 Regression Check |
|---|---|---|
| **R1-1** | `NativeAdrenoSubmit::rangesInFlight` zero-sentinel & wrap distance | **NO REGRESSION (FIXED)** — unchanged (`NativeAdrenoSubmit.cpp:359-379`, `sha256=5aa9012f…`) |
| **R1-2** | `NativeAdrenoSubmit::plan` wrap distance & backward sentinel guard | **NO REGRESSION (FIXED)** — unchanged (`NativeAdrenoSubmit.cpp:458-524`, `sha256=f352eb4a…`) |
| **R1-3** | Transport `fence_after` & `fence_max` zero-sentinel and 64-bit bounds | **NO REGRESSION (FIXED)** — unchanged (`nmv2_transport_iokit.c:193-204`) |
| **R1-4** | `NativeAdrenoSubmit::atOrAfter` & `NativeAdrenoRing` zero-guarded wrap | **NO REGRESSION (FIXED)** — `NativeAdrenoRing.cpp` unchanged (`9808c73c…`); `Submit` helpers unchanged |
| **R1-6** | `NativeAdrenoSubmit::recover` cumulative `abandoned_ranges` on retry | **NO REGRESSION (FIXED)** — unchanged (`NativeAdrenoSubmit.cpp:422-440`) and now consistent with `replay()` (`R1-5`) |
| **R1-9** | `nmv2_transport_close_ex` & `trim_bo_cache` failed-victim retention | **NO REGRESSION (FIXED)** — unchanged (`nmv2_transport_iokit.c:953-1019, 1529-1636`) |
| **R1-10** | `m3->overflow` dynamic queue & pre-reservation token parity | **NO REGRESSION (FIXED)** — unchanged (`nmv2_transport_iokit.c:360-432, 452-498, 609-793`) |
| **R1-13** | Kernel regression tests for named `L1-LOCK.md` invariants | **NO REGRESSION (FIXED)** — `test_submit` (`19` cases), `test_vm`, `test_userclient` `3/3` PASS in `upstream` and `ADRENO830_MACOS` |
| **R2-A1** | `nmv2_transport_bo_free_async` retired non-page-aligned / zero-sized BO | **NO REGRESSION (FIXED)** — preserved at `nmv2_transport_iokit.c:1475-1483` |
| **R2-A2** | `NativeAdrenoVm::noteUse` & `::completed` 64-bit fence truncation | **NO REGRESSION (FIXED)** — `NativeAdrenoVm.cpp` unchanged (`d5674046…`) |
| **R2-A4** | `bo_free_count` incremented only on ownership handoff/free success | **NO REGRESSION (FIXED)** — preserved across all 3 `CLOSING` early-return paths (`nmv2_transport_iokit.c:1415-1518`) |
| **R2-New-5** | Complete deterministic review packet (`review-r4/build_packet.py`) | **NO REGRESSION (FIXED)** — `review-r4/packet.txt` (`3e0e1aef60ba9e39feacb839c251391b689208b7877275f6b24b3953f64271da`) packs 99 verbatim functions, 7 locked headers, 3 prod diffs, 4 test diffs, 13 evidence logs, and 2 inventory sections (`52/52` self-check PASS) |
| **R2-Hyp-1** | `probe_fence_nonblocking`, `bo_alloc` cache-hit check, `WaitFence` wrap | **NO REGRESSION (FIXED)** — preserved, and `harness_backend.c:173` now also rejects `r->fence > 0xFFFFFFFFULL` |
| **R2-Hyp-2** | Leaf-lock discipline in `raw_call_unlocked`/`mock` & `requeue` parity | **NO REGRESSION (FIXED)** — unchanged (`nmv2_transport_iokit.c:410-498, 1022-1030`) |

---

## Detailed Re-Audit of Round 3 Open Items

1. **R1-5 (`NativeAdrenoSubmit::plan` & `::replay` partial-release retryability) — FIXED**
   - `PROD_DIFF_ROUND3_SUBMIT` (`NativeAdrenoSubmit.cpp:531-545`) changes line 535 from `NativeAdrenoRangeMask ranges = 0;` to `NativeAdrenoRangeMask ranges = p.fault_ranges;` before `dropAllLocked(&ranges, &result)` and stores `plan_.fault_ranges = ranges;` on partial non-poisoning errors. All cumulative abandoned ranges now survive an arbitrary number of failed `replay()` / `recover()` retries, verified by `TEST_DIFF_ROUND3: kernel-tests.diff` (`test_submit.cpp:390-419`).

2. **R1-7 (`nmv2_a830_ffi_free` UAF on pended imported BO, slab free behavior, & `CLOSING` gate) — PARTIALLY FIXED**
   - **What is fixed**: For direct HostImport allocations, `nmv2_a830_ffi_free` (`nmv2_transport_a830_ffi.c:413-425`) waits on `ffi_fence_load(ctx)` when non-zero and calls `nmv2_transport_raw_call(ctx->transport, NativeAdrenoMethodBoFree, &freq, sizeof(freq), NULL, 0u)`. Because real kernel `NativeAdrenoUserClient::freeBo` (`NativeAdrenoUserClient.cpp:676-680`) retires completed jobs and refuses `vm_->unmap(entry->mapped)` with `kIOReturnBusy` (`NMV2_ERR_TIMEOUT` after 64 retries in `iokit_raw_call:2010-2026`, `NMV2_ERR_NOT_READY` in `harness_backend.c:141-145`) while any job holds the mapping or `last_use` is unretired, `free((void *)(uintptr_t)rep->host_va)` cannot execute until the kernel has unmapped the SMMU entry and unwired the task pages (`test_ffi_free_pended_imported` PASS).
   - **What remains broken (Proven Failures)**:
     1. **100% deterministic client IOVA leak on every direct HostImport `nmv2_a830_ffi_free`** (`nmv2_transport_a830_ffi.c:418-425`): `nmv2_transport_bo_import` (`nmv2_transport_iokit.c:1372`) allocates `[rep->iova, rep->iova + align_up(rep->size_bytes, 4096))` from userspace `ctx->transport->iova_alloc`, and `direct_bo_free_unlocked` (`nmv2_transport_iokit.c:344-346`) was previously the sole path returning that range via `nmv2_iova_free`. Calling `raw_call(NativeAdrenoMethodBoFree)` directly never calls `nmv2_iova_free(ctx->transport, rep->iova, rep->size_bytes)` (and never clears `m3->fence_tags` or increments `m3->stats.bo_free_count`). See **R4-New-1**.
     2. **Shared-transport in-flight slab slot UAF in `nmv2_a830_ffi_free`** (`nmv2_transport_a830_ffi.c:393-404`): For `NMV2_A830_ROUTE_HOST_IMPORT_SLAB`, `nmv2_a830_ffi_free` checks only `uint64_t fence = ffi_fence_load(ctx);` and ignores `ctx->transport->m3->fence_tags[ctx->slab_bo.handle]` and `ctx->transport->m3->last_submitted_fence`. When `ctx->slab_bo` is submitted through the shared transport (`nmv2_transport_submit` / `nmv2_transport_raw_call`), `ffi_fence_load(ctx)` is `0u` (or an older already-retired FFI fence), so `nmv2_a830_ffi_free` takes `if (fence == 0u)` (or stamps the older fence) and immediately marks `sl->active = false` for reuse while the GPU job is in flight. See **R4-New-2**.
     3. **Transport-level `CLOSING` (`t->m3->closing`) bypassed by FFI slab `alloc` and both FFI `free` routes, plus non-atomic `ctx->closing`**: `ctx->closing` (`nmv2_transport_a830_ffi.c:44, 202, 276, 340, 389, 436`) is only set by `nmv2_a830_ffi_close_ex`. When `nmv2_transport_close_ex(t, 0)` latches `t->m3->closing = true` on a shared transport (`ctx->closing == false`), `nmv2_a830_ffi_alloc` (slab route once `ctx->slab_initialized == true`, `340-374`) and `nmv2_a830_ffi_free` (both slab route `390-409` and direct HostImport `raw_call(BoFree)` `413-425`, since `nmv2_transport_raw_call` checks `m3->closing` only for `NativeAdrenoMethodSubmit`) continue returning `NMV2_OK`, violating `L1-LOCK.md` Invariant 7. In addition, `ctx->closing` should use `__atomic_load_n` / `__atomic_store_n` rather than plain `bool` reads/writes.

3. **R1-8 (`nmv2_a830_ffi_close_ex` UAF, retryability, & uniform `CLOSING`) and R3-New-1 — R3-New-1 FIXED; R1-8 PARTIALLY FIXED**
   - **What is fixed**:
     - `nmv2_transport_bo_free_async` (`nmv2_transport_iokit.c:1415-1418, 1437-1443, 1487-1491`) uniformly rejects `m3->closing` with `NMV2_ERR_NOT_READY` at entry, post-probe, and post-reap lock re-acquisition, restoring `record_fence_tag(t, bo->handle, eff_fence)` and never inserting into `m3->buckets` or `m3->pending` (`test_closing_free_uniform` PASS).
     - `nmv2_a830_ffi_close_ex` (`nmv2_transport_a830_ffi.c:200-238`) latches `ctx->closing = true` on entry (including non-owned contexts) and replaces `pend_after > pend_before` with synchronous `raw_call(NativeAdrenoMethodBoFree)`, keeping `ctx`, `slab_initialized`, and `slab_backing` intact on refusal and freeing `slab_backing` only after `BoFree` (and owned `nmv2_transport_close_ex`) succeeds (`test_ffi_close_reaped_pending_slab` PASS). This resolves **R3-New-1**.
   - **What remains broken**: After `raw_call(NativeAdrenoMethodBoFree) == NMV2_OK` (`nmv2_transport_a830_ffi.c:218-223`), `nmv2_a830_ffi_close_ex` clears `ctx->slab_initialized = false; ctx->slab_bo.handle = 0;` **without calling `nmv2_iova_free(ctx->transport, ctx->slab_bo.iova, ctx->slab_bo.size)`** — permanently leaking 16 MiB of client IOVA from `ctx->transport->iova_alloc` whenever a non-owned FFI context (`ctx->owns_transport == false`) is closed (**R4-New-1**). Also make `ctx->closing` atomic.

4. **R1-11 (`nmv2_transport_raw_call` & `nmv2_a830_ffi_submit_ibs` publication/gate) — FIXED**
   - `nmv2_transport_raw_call` (`nmv2_transport_iokit.c:1061-1064`) now rejects `rep->fence == 0u || rep->fence > 0xFFFFFFFFULL` with `NMV2_ERR_TRANSPORT` instead of returning `NMV2_OK` unpublished, and `nmv2_a830_ffi_submit_ibs` (`nmv2_transport_a830_ffi.c:47-57, 477`) updates `ctx->last_submitted_fence` atomically via `ffi_fence_store_max` (eliminating the C11 data race on `ctx->last_submitted_fence`; remaining slab-free consultation of `m3` watermark/tags is tracked under **R1-7** / **R4-New-2**).

5. **R1-12 (`t->m3` atomic loads) and R3-New-4 (`nmv2_iova_alloc` / `nmv2_iova_free` vs `ensure_m3`) — PARTIALLY FIXED**
   - **R1-12 remaining non-atomic `t->m3` loads**: `evict_victims_unlocked` (`nmv2_transport_iokit.c:461, 463, 473, 481, 485, 491`, explicitly listed in Round 2 B12 and Round 3 R1-12) was left untouched and still performs 13 plain reads of `t->m3` (plus `t->m3->ws_process` at line 461 outside `cache_lock`, racing with `nmv2_transport_set_ws_process:153`). Likewise `init_m3_state_locked` (`179-188`), `m3_fence_page_poll` (`239-241, 279-281`), and `nmv2_transport_close_ex` (`958-1006`) still dereference `t->m3` directly instead of caching `__atomic_load_n(&t->m3, __ATOMIC_ACQUIRE)`.
   - **R3-New-4 remaining unlocked `t->iova_alloc` race**: See Section "Explicit Engineering Judgments on Tester Limits" item 1 below.

6. **R1-14 (Transport/FFI regression tests & coverage) — PARTIALLY FIXED**
   - All 6 new host cases and the kernel `R1-5` double-replay case pass GREEN (`27/27`, `3/3` dual-mode) and fail RED on pre-Round-3 sources as expected (`COVERAGE.md`). Remaining test additions required with the Round 4 fixes: (a) assert client IOVA reclamation (`t->iova_alloc.free_count == 1 && t->iova_alloc.free_ranges[0].size == va_size`, or full-window re-alloc) after `nmv2_a830_ffi_free` and non-owned `nmv2_a830_ffi_close_ex`; (b) test `nmv2_a830_ffi_free` on a slab slot submitted via shared `nmv2_transport_raw_call` (`ctx->last_submitted_fence == 0`, transport fence unretired) and FFI slab `alloc`/`free` rejection when `nmv2_transport_close_ex(t, 0)` latches `t->m3->closing`; (c) test lazy-`m3` (`t->m3 == NULL`) `concurrent_iova_churn` via a test-only `harness_open_lazy_m3` helper in `harness_backend.c`.

7. **R2-A3 (`cache_insert_or_collect_locked` `-1` refusal victim accounting) — FIXED**
   - Both `return -1;` paths (`nmv2_transport_iokit.c:578, 581`) now write `*out_vcount = vcount;`, preserving exact overflow token release (`cap - vcount`) and victim eviction/requeue across `reap_pending_async_bos` and `nmv2_transport_bo_free_async`. Indirect coverage via `full_bucket_insert_after_failed_trim` + `trim_close_batch_failure` remains acceptable.

8. **R3-New-2 (`nmv2_a830_ffi_free` pre-submit slab slot leak) — PARTIALLY FIXED**
   - Pre-submit slab slot reclamation works on isolated FFI contexts (`nmv2_transport_a830_ffi.c:393-401`, `test_ffi_slab_presubmit_cycles` 600 cycles PASS), but must compute the effective fence across both `ffi_fence_load(ctx)` and the shared transport's `m3` tag/watermark for `ctx->slab_bo.handle` so `fence == 0u` holds **only** when neither `ctx` nor `ctx->transport` has submitted work referencing `ctx->slab_bo` (**R4-New-2**).

9. **R3-New-3 (`read_retired_fence_fast` Turnip 0050 seqlock, `__ATOMIC_ACQUIRE`, `flags`/`epoch`) — FIXED**
   - `read_retired_fence_fast` (`nmv2_transport_a830_ffi.c:67-88`) and `reclaim_retired_slab_slots` (`96-97`) now enforce `fence_page_mapped`, `magic == FNC1`, `version == 2`, 4-attempt `__ATOMIC_ACQUIRE` seqlock stability, `flags == 0`, `epoch == last_fence_epoch`, and `< 0x40000000u` quarter-ring distance (`test_ffi_wait_flags_epoch` PASS). *(Optional polish: add `&& (uint32_t)(retired - (uint32_t)fence_val) < 0x40000000u` to `nmv2_a830_ffi_fast_poll_fence:493` to match line 97 and `m3_fence_page_poll:284`.)*

---

## Explicit Engineering Judgments on Tester's Stated Limits

| # | Stated Limit / Expectation Change | Judgment | Technical Basis & Action |
|---|---|---|---|
| **1** | `concurrent_iova_churn` cannot prove `ensure_m3` race because `harness_open` pre-initializes `m3`: is **R3-New-4** fixed in code, and is a test seam needed? | **Code: PARTIALLY FIXED (race still present); Seam: NO production seam needed** | Caching `m3 = __atomic_load_n(&t->m3, __ATOMIC_ACQUIRE)` in `nmv2_iova_alloc` (`843`) and `nmv2_iova_free` (`896`) fixes only the mismatched `pthread_mutex_unlock` UB. When `t->m3 == NULL` at entry, Thread A skips `pthread_mutex_lock` and mutates `t->iova_alloc.free_ranges[]` / `free_count` **unlocked** while Thread B runs `ensure_m3(t)` (e.g. via `bo_alloc`) and mutates `t->iova_alloc` under `m3->iova_lock`. Fix `nmv2_iova_alloc` and `nmv2_iova_free` to call `nmv2_transport_m3_t *m3 = ensure_m3(t); if (!m3) return NMV2_ERR_OOM;` and lock `&m3->iova_lock` unconditionally (all internal callers invoke `iova_alloc`/`free` outside `cache_lock` after `ensure_m3`, so lock hierarchy `m3_init_lock -> cache_lock -> iova_lock` is strictly preserved). **No production seam is needed**: `nmv2_transport_t` is a public struct in `nmv2_transport.h`, and test-only `harness_backend.c:171-193` constructs `t` directly — add a 5-line test-only `harness_open_lazy_m3` in `harness_backend.c` omitting line 188's `nmv2_transport_init_m3_state(t)` and race `iova_alloc`/`free` threads against `bo_alloc`/`free` threads under TSan. |
| **2** | Kernel RED check (`kernel-red.log`) only reports failure at runner level (`test_submit` failed in both modes) without individual assert line | **ACCEPTABLE** | Between pre-Round-3 (`fa2c8184`) and Round 3 (`580fce31`), `NativeAdrenoSubmit.cpp:535` (`ranges = p.fault_ranges;`) and the single new `test_submit.cpp:390-419` block are the sole changes; `test_submit` failing (`exit 1`) in both `upstream` and `ADRENO830_MACOS` on `fa2c8184` and passing `19/19` (`exit 0`) on `580fce31` deterministically isolates the `abandoned` mask assertion. |
| **3** | Two Round 2 expectations updated to Round 3 semantics: (a) `ffi_backing` `CLOSING` latch (`bo_lifetime_host.c:222`), and (b) `ffi_slab_no_fabricated_fence` pre-submit slab reclaim (`609-620`) | **BOTH REASONABLE (clean up leaked `rep`/`t` at tail of `test_ffi_backing_retention`)** | **(a)** Rejecting `nmv2_a830_ffi_free` with `NMV2_ERR_NOT_READY` once `nmv2_a830_ffi_close_ex(ctx, 0u)` has latched `ctx->closing` is directly required by `L1-LOCK.md` Invariants 7–8 (and `ffi_free` retry before close is now covered separately by `test_ffi_free_pended_imported`); note that `test_ffi_backing_retention` (`bo_lifetime_host.c:218-224`) currently leaves `rep` unfreed and `t` unclosed after `ffi_close_ex` — split or close `t` so ASan/LSan stays clean. **(b)** Immediately reclaiming a pre-submit freed slab slot when **neither `ctx` nor `ctx->transport`** has submitted any GPU work avoids both fabricating `retire_fence = 1` and leaking 512 pre-submit slots (`R3-New-2`), once paired with the shared-transport `m3` watermark/tag check (**R4-New-2**). |

---

## Reproducible-Build Inventory & MacBook Sync Audit (`AGENTS.md` & `PLAN.md` §7)

`tools/repro-check.py` passes (`exit 0`) against the 79 entries currently listed in `docs/reproducible-build/inventory.json` (`a06d5334dccc57d4edfeb7c3bed006e138eedc777ffde81cb9d7ca48e8536777`), and the 5 modified C/C++ source hashes (`today.NativeAdrenoSubmit.cpp` `580fce31…`, `today.NativeAdrenoVm.cpp` `d5674046…`, `kernel.src.NativeAdrenoRing.cpp` `9808c73c…`, `today.nmv2_transport_iokit.c` `41035eaa…`, `today.nmv2_transport_a830_ffi.c` `1e86f290…`) plus all 10 `test.*` hashes match `tests/round3/source-sha256.txt`. However, auditing `inventory.json` and the MacBook tree against `AGENTS.md` (*"Every change made on Debian during a task must be synced back to the MacBook repo in the same delivery — source, headers, tests, build scripts, and configs — and registered in `docs/reproducible-build/inventory.json` if untracked"*) and `docs/reproducible-build/PLAN.md` §7 reveals three concrete gaps that must be closed with the Round 4 delivery:

| Gap ID | Rule Reference | Discrepancy Verified | Required Action |
|---|---|---|---|
| **INV-1** | `AGENTS.md` Debian sync rule & `PLAN.md` §7.2 | **8 modified/new `TASK-BO-LIFETIME-001` build inputs are completely absent from `inventory.json`**: (1) new untracked header `package/PianoA830/adreno830/NativeAdrenoFenceSeq.h` (`641bf0da…`); (2–5) uncommitted modified kernel headers `NativeAdrenoRing.h` (`1c5f2bf3…`), `NativeAdrenoMemory.h` (`b86754ee…`), `NativeAdrenoSubmit.h` (`af24d2ec…`), `NativeAdrenoVm.h` (`9950799a…`); (6–7) modified untracked F1 headers `nmv2_transport.h` (`d1d59f23…`) and `nmv2_transport_a830_ffi.h` (`b400afe5…`); (8) modified untracked Rust FFI source `a830_ffi.rs` (`fd5298f3…`, still listed as *"Rust FFI source revision unknown"* in `INPUT-INVENTORY.md` §9 Gap 3). | Register all 8 files in `docs/reproducible-build/inventory.json` (and update `INPUT-INVENTORY.md`) with full 64-char `sha256`, `previous_sha256` / `old_sha256`, `owner`, and recovery path. |
| **INV-2** | `AGENTS.md` Debian->MacBook sync rule | **MacBook kernel test files drifted behind Debian Round 3**: MacBook `drivers/PianoA830/adreno830/tests/test_submit.cpp` (`cf55323c…`) and `run-host-tests.py` (`b68a24a6…`) were never synced from Debian's Round 3 `3e857a10…` and `4de83ed9…` (and `inventory.json` checks them only via `"check": "debian"`). | Sync Debian `test_submit.cpp`, `test_vm.cpp`, `test_userclient.cpp`, and `run-host-tests.py` back to the MacBook repo in the same delivery (and mirror `bo_lifetime_host` sources or archive snapshot). |
| **INV-3** | `PLAN.md` §7.2 (`owner` + recovery path + full digests) | `today.NativeAdrenoSubmit.cpp`, `today.NativeAdrenoVm.cpp`, `today.nmv2_transport_iokit.c`, and `today.nmv2_transport_a830_ffi.c` (`status: "untracked"`) omit `owner` and recovery path fields (and record only fix14 `old_sha256` rather than pre-round `previous_sha256`); `previous_sha256` on the 5 modified `test.*` items uses truncated 16-hex prefixes instead of full 64-hex SHA-256 digests; `profiles.bo-lifetime-r2-candidate` notes Round 2 binaries while `today.*` moved to Round 3 sources. | Add `owner` + recovery path to all `today.*` untracked items, record full 64-char `previous_sha256`, and keep profile source pins explicit. |

---

## Round 4 New Findings

### Proven Failures

1. **R4-New-1 — Deterministic client IOVA leak on every direct-HostImport `nmv2_a830_ffi_free` and every non-owned `nmv2_a830_ffi_close_ex` (`FUNCTION_SEED: ffi::nmv2_a830_ffi_free`, `nmv2_transport_a830_ffi.c:418-425`; `FUNCTION_SEED: ffi::nmv2_a830_ffi_close_ex`, `lines 214-224`; violates `CONTRACT: L1-LOCK.md` Invariants 6 & 7)**
   - Both `nmv2_a830_ffi_alloc` (direct HostImport route, `nmv2_transport_a830_ffi.c:327`) and `ensure_host_import_slab` (16 MiB slab route, `line 125`) import memory via `nmv2_transport_bo_import` (`nmv2_transport_iokit.c:1337-1396`), which allocates `[iova, iova + align_up(size_bytes, 4096))` out of userspace `t->iova_alloc` via `nmv2_iova_alloc` (line 1372).
   - Kernel `NativeAdrenoMethodBoFree` unmaps only the kernel `NativeAdrenoVm` SMMU entry (`NativeAdrenoUserClient.cpp:678`); userspace `t->iova_alloc` is freed exclusively by `nmv2_iova_free`. Replacing `nmv2_transport_bo_free_async` with raw `nmv2_transport_raw_call(ctx->transport, NativeAdrenoMethodBoFree, ...)` in `nmv2_a830_ffi_free` (`lines 419-420`) and `nmv2_a830_ffi_close_ex` (`lines 218-219`) omitted `nmv2_iova_free(ctx->transport, rep->iova, rep->size_bytes)` and `nmv2_iova_free(ctx->transport, ctx->slab_bo.iova, ctx->slab_bo.size)` (as well as leaving stale `in_use = true` slots in `t->m3->fence_tags` for freed handles).
   - **Impact**: 100% of direct-HostImport `nmv2_a830_ffi_free` calls (`>= 512 KiB`, caller-backed `IOSurface` / `newBufferWithBytesNoCopy`, `StorageModePrivate`, or slab-full fallback) permanently leak `rep->size_bytes` of GPU VA, and every closed non-owned FFI context permanently leaks 16 MiB of GPU VA from the shared transport's 4 GiB client window until `nmv2_iova_alloc` fails with `NMV2_ERR_OOM`.
   - **Fix**: After `raw_call(NativeAdrenoMethodBoFree) == NMV2_OK`, return `[iova, size)` via `nmv2_iova_free(ctx->transport, ...)` and clear any matching `m3->fence_tags` entry (or route both calls through a synchronous transport helper `nmv2_transport_bo_free_sync` that checks `m3->closing` when requested, invokes `raw_call(BoFree)`, calls `nmv2_iova_free`, clears `fence_tags`, and updates `stats.bo_free_count`).

2. **R4-New-2 — Shared-transport in-flight slab slot UAF in `nmv2_a830_ffi_free` (`FUNCTION_SEED: ffi::nmv2_a830_ffi_free`, `nmv2_transport_a830_ffi.c:390-409`; violates `CONTRACT: L1-LOCK.md` Invariants 6 & 7)**
   - In `nmv2_a830_ffi_free` (`lines 393-404`), slab suballocations (`NMV2_A830_ROUTE_HOST_IMPORT_SLAB`) determine retirement solely from `uint64_t fence = ffi_fence_load(ctx);`: when `fence == 0u`, lines 395–400 immediately mark `sl->active = false`, decrement `ctx->slab_used`, and reset `ctx->slab_head = 0u`; when `fence != 0u`, line 402 stamps `sl->retire_fence = fence;` and runs `reclaim_retired_slab_slots(ctx)`.
   - On a shared transport (`nmv2_a830_ffi_open_with_transport(t, false, &ctx)`), `ctx->slab_bo.handle` can be submitted through `nmv2_transport_submit` or `nmv2_transport_raw_call(Submit)` (the exact usage tested by `test_ffi_close_reaped_pending_slab`, `bo_lifetime_host.c:697-706`), which publishes the fence into `t->m3->fence_tags[ctx->slab_bo.handle]` and `t->m3->last_submitted_fence` while `ctx->last_submitted_fence` remains `0u` (or at an older already-retired FFI fence). Calling `nmv2_a830_ffi_free(ctx, &rep)` on that slab suballocation sees `fence == 0u` (or retired `f_old`) and immediately hands the live DMA-mapped slab range `[slab_offset, slab_offset + size)` to the next `nmv2_a830_ffi_alloc` while the shared-transport GPU job is still executing (the same window also exists concurrently between `raw_call(Submit)` unlocking `m3->cache_lock` at `nmv2_transport_a830_ffi.c:471` and `ffi_fence_store_max` at line 477).
   - **Fix**: Query a transport helper (under `m3->cache_lock`) for the effective transport fence of `ctx->slab_bo.handle` (its `fence_tags` entry if present, or `m3->last_submitted_fence` conservatively when tags evicted, plus `m3->closing`), take `eff = fence_max(ffi_fence_load(ctx), transport_slab_fence)`, treat `eff == 0u` as pre-submit reclaim, and stamp `sl->retire_fence = eff` otherwise.

### Hypotheses

None — all relevant production functions, first-level callees, locked headers, Round 3 production/test diffs, run logs, and reproducible-build inventory files were verified directly from verbatim source in `review-r4/packet.txt` (`3e0e1aef60ba9e39feacb839c251391b689208b7877275f6b24b3953f64271da`).

## Round 5

STATUS: APPROVED

## Summary Table — Round 4 Open Items Re-Audit (`R1-*`, `R3-New-*`, `R4-New-*`, `INV-*`)

| Item | Subject | Round 4 Status | Round 5 Status | Verification Anchor |
|---|---|---|---|---|
| **R1-7** | `nmv2_a830_ffi_free` pended UAF, slab free, & `CLOSING` gate | PARTIALLY FIXED | **FIXED** | `FUNCTION_SEED: ffi::nmv2_a830_ffi_free` (`nmv2_transport_a830_ffi.c:402-456`): atomic `ffi_closing_load`, shared-transport `nmv2_transport_handle_fence` (`tfence` + `tclosing`), synchronous kernel-gated `raw_call(BoFree)`, `nmv2_iova_free`, and `nmv2_transport_clear_fence_tag` before `free(rep->host_va)` |
| **R1-8** | `nmv2_a830_ffi_close_ex` UAF, retryability, & uniform `CLOSING` | PARTIALLY FIXED | **FIXED** | `FUNCTION_SEED: ffi::nmv2_a830_ffi_close_ex` (`nmv2_transport_a830_ffi.c:208-245`): atomic `ffi_closing_store(ctx, true)`, kernel-gated `raw_call(BoFree)` followed by `nmv2_iova_free` and `nmv2_transport_clear_fence_tag` before clearing `slab_initialized`, preserving `ctx` & `slab_backing` on timeout/refusal |
| **R1-12** | `init_m3_state` / `ensure_m3` serialization & atomic `t->m3` accesses | PARTIALLY FIXED | **FIXED** | Full-file audit of `nmv2_transport_iokit.c` (`57d5f084`): all 15 loads of `t->m3` use `__atomic_load_n(..., __ATOMIC_ACQUIRE)` and both stores (`177, 1016`) use `__ATOMIC_RELEASE`; `evict_victims_unlocked` (`463-469`) caches `m3` and reads `m3->ws_process` under `m3->cache_lock` |
| **R1-14** | Transport/FFI regression suite, Debian gate, & `HEADER-SHA256SUMS` | PARTIALLY FIXED | **FIXED** | All 7 headers match `HEADER-SHA256SUMS` (incl. `nmv2_transport.h` `bb4dc641`); `bo_lifetime_host` `30/30` PASS (`-Werror`), kernel `3/3` PASS (`upstream` + `ADRENO830_MACOS`), `concurrent_lazy_m3` clang TSan clean, RED tree fails only on `R4-New-1`/`R4-New-2` (`5` checks) |
| **R3-New-2** | `nmv2_a830_ffi_free` pre-submit slab slot reclaim vs shared transport | PARTIALLY FIXED | **FIXED** | `nmv2_a830_ffi_free` (`418-431`) reclaims pre-submit slab slots directly iff `fence == 0u` across **both** `ffi_fence_load(ctx)` and `nmv2_transport_handle_fence(ctx->transport, ctx->slab_bo.handle, ...)` (`test_ffi_slab_presubmit_cycles` + `test_slab_shared_transport_unretired` PASS) |
| **R3-New-4** | `nmv2_iova_alloc` / `nmv2_iova_free` vs concurrent `ensure_m3` race | PARTIALLY FIXED | **FIXED** | `nmv2_iova_alloc` (`nmv2_transport_iokit.c:851-853, 892`) and `nmv2_iova_free` (`905-907, 956`) call `ensure_m3(t)` (returning `NMV2_ERR_OOM` on failure) and lock/unlock `&m3->iova_lock` unconditionally; proven race- and deadlock-free by code audit + `concurrent_lazy_m3` TSan PASS |
| **R4-New-1** | Client IOVA leak on direct-HostImport `ffi_free` & unowned `ffi_close_ex` | NEW (OPEN) | **FIXED** | `nmv2_a830_ffi_close_ex` (`229-230`) and `nmv2_a830_ffi_free` (`450-451`) return `[iova, size)` via `nmv2_iova_free` and clear/count tags via `nmv2_transport_clear_fence_tag` after `raw_call(BoFree) == NMV2_OK` (`test_ffi_free_iova_reclaim` PASS; RED 2 FAILs) |
| **R4-New-2** | Shared-transport in-flight slab slot UAF in `nmv2_a830_ffi_free` | NEW (OPEN) | **FIXED** | `nmv2_a830_ffi_free` (`407-432`) & `nmv2_a830_ffi_alloc` (`352-357`) query `nmv2_transport_handle_fence` (`nmv2_transport_iokit.c:1049-1066`), enforcing `tclosing` and taking the zero-guarded half-range max of `ffi_fence_load(ctx)` and `tfence` (`test_slab_shared_transport_unretired` PASS; RED 3 FAILs) |
| **FFI `closing`** | `ctx->closing` C11 atomic load/store discipline | NEW (OPEN) | **FIXED** | `ffi_closing_load` (`__ATOMIC_ACQUIRE`, `line 48`) and `ffi_closing_store` (`__ATOMIC_RELEASE`, `line 51`) used at all 6 access sites (`210, 286, 350, 405, 465`); zero plain `ctx->closing` accesses remain |
| **INV-1** | Register 8 modified/new headers & `a830_ffi.rs` in `inventory.json` | OPEN | **FIXED** | All 7 headers (`header.kernel.NativeAdreno{FenceSeq,Ring,Memory,Submit,Vm}.h`, `header.f1.nmv2_transport{,_a830_ffi}.h`, incl. Amendment A1 `bb4dc641…`) and `source.rust.a830_ffi.rs` (`fd5298f3…`) registered in `inventory.json` (`7bed2013…`); `tools/repro-check.py` exit 0 |
| **INV-2** | Sync Debian Round 3/4 kernel test files back to MacBook repo | OPEN | **FIXED** | MacBook `test_submit.cpp` (`3e857a10…`), `test_vm.cpp` (`328c408a…`), `test_userclient.cpp` (`fcba45f1…`), and `run-host-tests.py` (`4de83ed9…`) verified byte-identical to Debian; `tests/round4/*.diff` archived |
| **INV-3** | `owner` + recovery path on `today.*` & full 64-hex `previous_sha256` | OPEN | **FIXED** | `today.NativeAdreno{Submit,Vm}.cpp`, `today.nmv2_transport_{iokit,a830_ffi}.c`, and all modified `test.*` entries carry explicit `owner`, recovery paths, and full 64-char `previous_sha256` digests |

## Regression Check — Previously FIXED Items (`R1-*`, `R2-*`, `R3-*`)

| Item Group | Items Checked | Round 5 Regression Status |
|---|---|---|
| **Kernel `Submit` / `Ring` / `Vm`** | `R1-1`, `R1-2`, `R1-4`, `R1-5`, `R1-6`, `R1-13`, `R2-A2` | **NO REGRESSION (FIXED)** — `NativeAdrenoSubmit.cpp` (`580fce31…`), `NativeAdrenoVm.cpp` (`d5674046…`), `NativeAdrenoRing.cpp` (`9808c73c…`), and all 5 kernel headers are byte-unchanged; dual-mode kernel tests `3/3` PASS |
| **Transport fence math, cache, & overflow** | `R1-3`, `R1-9`, `R1-10`, `R1-11`, `R2-A1`, `R2-A3`, `R2-A4`, `R2-Hyp-1`, `R2-Hyp-2` | **NO REGRESSION (FIXED)** — `fence_after`/`fence_max`, `overflow_*`, `requeue_failed_locked`, `cache_insert_or_collect_locked`, `reap_pending_async_bos`, `nmv2_transport_raw_call`, `nmv2_transport_bo_free_async`, and `nmv2_transport_trim_bo_cache` verified verbatim |
| **FFI close & fast fence seqlock** | `R3-New-1`, `R3-New-3`, `R2-New-5` | **NO REGRESSION (FIXED)** — `read_retired_fence_fast` seqlock (`75-96`), retryable `nmv2_a830_ffi_close_ex` (`208-245`), and deterministic packet `review-r5/packet.txt` (`58ed929a…`, `57/57` self-check PASS) verified |

---

## Detailed Judgments on L1 Amendment A1 and Code-Proved `ensure_m3` Serialization

### 1. L1 Contract Amendment A1 (`nmv2_transport.h`: `d1d59f23` -> `bb4dc641`; `L1-LOCK.md#Amendment-A1`) — ACCEPTABLE

| Criterion | Finding |
|---|---|
| **Wire ABI & Struct Layout Impact** | **Zero impact.** `HEADER_DIFF_AMENDMENT_A1` adds only two C function prototypes (`nmv2_transport_handle_fence` and `nmv2_transport_clear_fence_tag`) after `nmv2_transport_raw_call` (`nmv2_transport.h:405-407`). `NativeAdrenoAbiVersion` (`2`), all 21 `_Static_assert` wire struct sizes (including 3104-byte `NativeAdrenoAbiSubmit` and 24-byte `NativeAdrenoAbiFencePage`), `struct nmv2_transport`, `nmv2_transport_ops_t`, `nmv2_iova_allocator_t`, and both `nmv2_contract.h` variants are completely untouched. |
| **Cross-TU Type Safety** | **Improved.** Removing the local `extern` declarations from `nmv2_transport_a830_ffi.c` (`b98192950019 -> a58b10cc`) subjects both defining (`nmv2_transport_iokit.c`) and calling (`nmv2_transport_a830_ffi.c`) translation units to single-header compiler prototype verification under `-Werror`. |
| **Contract Comment Accuracy** | **Accurate and conservative.** `nmv2_transport_clear_fence_tag`'s comment matches `nmv2_transport_iokit.c:1069-1084` word-for-word (no-op on `NULL`, `handle == 0`, or uninitialized `m3`; clears matching `fence_tags` slot and increments `m3->stats.bo_free_count` under `cache_lock`). `nmv2_transport_handle_fence` matches all error contracts (`NMV2_ERR_INVALID_ARG` on `NULL` or `handle == 0`; `NMV2_ERR_OOM` if `ensure_m3` fails) and reports `*out_closing = m3->closing` under `cache_lock`. Note that `nmv2_transport_iokit.c:1055-1060` computes `fence_max(m3->fence_tags[i].fence, m3->last_submitted_fence)` (conservative upper bound `max(tag, last_submitted_fence)`), which is strictly safer for multi-slot 16 MiB ring-slab suballocations than returning an older per-handle tag when later command streams reference slab IOVAs indirectly (`L1-LOCK.md` Invariant 5). |

### 2. Code-Level Proof of `ensure_m3` Serialization in `nmv2_iova_alloc` / `nmv2_iova_free` (`R3-New-4` & `R1-12`) — SOUND

Because `harness_raw_call` serializes mock syscalls in `concurrent_lazy_m3`, TSan alone cannot force a schedule collision inside `ensure_m3`; direct verification from `nmv2_transport_iokit.c` (`57d5f084`) establishes correctness across all three concurrency properties:
1. **Single-instance initialization & happens-before publication**: `ensure_m3` (`lines 214-228`) performs an `__ATOMIC_ACQUIRE` load of `t->m3`; on `NULL`, it acquires static `m3_init_lock`, re-checks `t->m3`, runs `init_m3_state_locked` (`161-191`) which initializes `cache_lock`, `iova_lock`, and `ws_process` *before* publishing `t->m3` via `__atomic_store_n(&t->m3, m3, __ATOMIC_RELEASE)`, and returns that non-NULL `m3`.
2. **Unconditional mutual exclusion on `t->iova_alloc`**: Both `nmv2_iova_alloc` (`lines 851-853, 892`) and `nmv2_iova_free` (`lines 905-907, 956`) materialize `nmv2_transport_m3_t *m3 = ensure_m3(t); if (!m3) return NMV2_ERR_OOM;` before acquiring `pthread_mutex_lock(&m3->iova_lock)` and releasing `pthread_mutex_unlock(&m3->iova_lock)`. Every concurrent caller on a lazy-`m3` transport (`t->m3 == NULL` initially) converges on the identical `m3->iova_lock` instance before reading or mutating `t->iova_alloc.free_ranges[]` or `free_count`; on `ensure_m3` OOM failure, neither function touches `t->iova_alloc`.
3. **Strict lock hierarchy (deadlock-free)**: `ensure_m3` acquires `m3_init_lock -> m3->cache_lock` and releases both before returning. Every caller of `nmv2_iova_alloc` and `nmv2_iova_free` (`direct_bo_free_unlocked:346`, `nmv2_transport_bo_alloc:1350, 1365`, `nmv2_transport_bo_import:1415, 1430`, `nmv2_a830_ffi_close_ex:229`, `nmv2_a830_ffi_free:450`) invokes them **outside `m3->cache_lock`** and outside `m3_init_lock`. The global partial order `m3_init_lock -> m3->cache_lock -> m3->iova_lock` is acyclic and `iova_lock` remains a pure leaf lock.

---

## Round 5 New Findings

### Proven Failures

None.

### Hypotheses

None.

### Non-Blocking Housekeeping Notes (Optional Future Polish)

1. `docs/reproducible-build/INPUT-INVENTORY.md` §10 (`line 478`) still displays the pre-Amendment-A1 intermediate digest `b98192950019…` for `nmv2_transport_a830_ffi.c`, whereas machine-readable `docs/reproducible-build/inventory.json` (`7bed2013…`) and `HEADER-SHA256SUMS` already record the final post-A1 digests (`a58b10cc…` and `bb4dc641…`).
2. In C-only non-owned shared-transport tests (`nmv2_a830_ffi_open_with_transport(t, false, &ctx)`, not bound or used by Rust `A830TransportBridge`), if `t->m3->closing` is latched directly on `t` without calling `nmv2_a830_ffi_close_ex(ctx, ...)`, the non-slab `nmv2_a830_ffi_free` branch (`nmv2_transport_a830_ffi.c:438-455`) gates on `ffi_closing_load(ctx)` rather than `tclosing` before `raw_call(BoFree)` (memory-safe and touches no `m3` queues).

## Round 5b (Rebase onto fix14-21g)

STATUS: CHANGES_REQUESTED

## Scope & Inputs Verified (Read-Only)

- Rebase diff audited: `docs/handoff/bo-lifetime-fix14-21g/candidate-r5/r5-rebased-on-fix14.diff` (`644` lines, `11` files, SHA-256 `e20d9a8325323a76457c6337bf85ac4d31d87e8644ce48dc10f6ec7475c800a2`).
- Cross-checked against Round 5 APPROVED kernel sources (`NativeAdrenoSubmit.cpp` `580fce31…`, `NativeAdrenoVm.cpp` `d5674046…`, `NativeAdrenoRing.cpp` `9808c73c…`, `NativeAdrenoFenceSeq.h` `641bf0da…`), `L1-LOCK.md` Invariants 1–3 & 7, `fix14` `PianoA830` baseline, and `metal-phase2` report `jd0xfwrzp6ykhtl7a7aywtd3`.
- Userspace `native-metal-v2/` (`nmv2_transport_iokit.c` `57d5f084…`, `nmv2_transport_a830_ffi.c` `a58b10cc…`, `nmv2_transport.h` `bb4dc641…`) is untouched and remains **APPROVED**.

---

## Per-File Rebase Verification Matrix (Checklist Items 1 & 2)

| File | Rebased SHA-256 (`fix14` + R5) | Status | Verification Summary |
|---|---|---|---|
| `NativeAdrenoFenceSeq.h` | `641bf0da…` | **PASS** | Exact Round 5 APPROVED header; preserves `fix14` `NextFence`/`FenceDistance`/`FenceBack` and adds zero-guarded `FenceAfter`/`FenceAtOrAfter`. |
| `NativeAdrenoVm.h` / `NativeAdrenoVm.cpp` | `ead18060…` / `0e07a9e3…` | **PASS** | `fix14` already had `retireJobAfterCompletion(handle, fence=0)` with clear-on-matching-nonzero-fence; rebase cleanly applies `fence > UINT32_MAX` rejection, `done != 0`, and `FenceAtOrAfter`/`FenceAfter` in `completed()` and `noteUse()` (`R2-A2`). Zero conflict with `fix14` `displayLease`/`requestDisplayRetire`/paged VM. |
| `NativeAdrenoMemory.h` | `763e6e2b…` | **PASS** | Adds `#ifdef ADRENO830_HOST_TEST friend struct NativeAdrenoMemoryTestAccess; #endif` only; preserves `fix14` `wireParts` cancel and layout. |
| `NativeAdrenoRing.h` | `c939fea9…` | **PASS** | Adds `#ifdef ADRENO830_HOST_TEST friend struct NativeAdrenoRingTestAccess; #endif` only; preserves `fix14` 64-bit `issued_` / `issuedFence()` and `FrameTrace` hooks. |
| `NativeAdrenoABI.h` | `b1c1c513…` | **PASS** | Untouched (`fix14-21g` ABI preserved). |
| `NativeAdrenoRing.cpp` | `2e533bd0…` | **NEEDS MINOR GUARD** | `noteCompleted()`, `poll()`, and `wait()` cleanly converted to zero-guarded `FenceAfter`/`FenceAtOrAfter`; see Checklist Item 3 below for lines ~335 / ~461 / ~479 at the `seqno_ == 0` (`!issued_`) boundary. |
| `NativeAdrenoSubmit.h` / `NativeAdrenoSubmit.cpp` | `6b6d401c…` / `4d25fc8a…` | **CHANGES_REQUESTED** | `fix14` `ClientBurstJobs`, `rangeActiveCountLocked`, `cancelFaultedContext`, and in-place `pending` compaction in `releaseLocked` are preserved, **but 3 blocking regressions (`RB-1`, `RB-2`, `RB-3`) lost Round 2/3 `R1-1`/`R1-2`/`R1-5` invariants and broke `completed == 0` call sites when `atOrAfter` became zero-rejecting** (will fail `test_submit` and `fix14` fault/recovery paths). |
| `tests/{test_submit,test_vm,test_userclient}.cpp`, `run-host-tests.py` | `3e857a10…` / `328c408a…` / `6ae89ec7…` / `18232a77…` | **NEEDS `seedSeqno` SYNC** | `NativeAdrenoRingTestAccess::seedSeqno` (`test_submit.cpp:8-11`) must also seed `fix14`'s 64-bit `ring.issued_` alongside `ring.seqno_` (**RB-4**). |

---

## Blocking Findings & Required Fixes

### 1. RB-1 (CRITICAL — Lost `R1-5` in `NativeAdrenoSubmit::replay`, breaks `test_submit.cpp:409-415`)
- **Anchor**: `r5-rebased-on-fix14.diff:192-203` (`NativeAdrenoSubmit.cpp:~581-615`).
- **Defect**:
  1. In the `p.mode != NativeAdrenoSubmitPlanReplay` (`FailAll` / `PlanNone`) branch, line ~590 kept `fix14`'s **`if (result) return poison();`** after clearing `plan_ = NativeAdrenoSubmitPlan{};` on line ~582, instead of Round 5 APPROVED (`580fce31:539-543`):
     ```cpp
     if(result) {
         if(vm_->poisoned())return poison();
         plan_.fault_ranges=ranges; /* preserve cumulative abandoned ranges for retry */
         return result;
     }
     ```
     Any retryable partial-release error immediately poisons `Submit` and discards `ranges`, failing `L1-LOCK.md` Invariant 2 and deterministically failing `test_submit.cpp:409-415` (`Round 3 (Carbon R1-5)` double-failed `replay()`).
  2. Clearing `plan_ = NativeAdrenoSubmitPlan{};` *before* `if (p.mode != NativeAdrenoSubmitPlanReplay)` (instead of *after* the `PlanReplay` culprit-release loop as in `580fce31:556`) causes a retryable `releaseLocked` failure on the culprit job to lose the `PlanReplay` plan and degrade into `FailAll` on retry. (Also in `fix14`'s `job.cancelled` replay branch at line ~612, if `releaseLocked(job)` fails before `ring_->replayFramed` runs, only `if (vm_->poisoned())` should call `poison()`.)

### 2. RB-2 (CRITICAL — Lost `R1-5` & `R1-2` in `NativeAdrenoSubmit::plan`, breaks `test_submit.cpp:365-388` and M10 replay when `p.done == 0`)
- **Anchor**: `r5-rebased-on-fix14.diff:185-191` (`NativeAdrenoSubmit.cpp:~503-530`).
- **Defect**:
  1. `if (releaseLocked(job)) { if (poisoned_) break; continue; }` swallows non-poisoning `releaseLocked` errors without returning an error, falling through to commit a `FailAll` plan that faults still-active pre-`p.done` completed jobs — deterministically failing `test_submit.cpp:379` (`CHECK(p.submit.plan(false, &plan) != kIOReturnSuccess)`). Capture `IOReturn release_error` and execute `if (release_error && !poisoned_) return release_error;` before `orderLocked`.
  2. Omitted `R1-2`'s backward-sentinel guard `if (p.issued == 0 && p.done != 0) { *out = p; return kIOReturnUnsupported; }` at the top of `plan()`.
  3. Kept `fix14`'s `else if (!atOrAfter(p.issued, p.done) || NativeAdrenoFenceDistance(p.done, p.issued) != n) p.fallback = NativeAdrenoSubmitFallbackGap;` after changing `atOrAfter` to `NativeAdrenoFenceAtOrAfter` (which returns `false` whenever either argument is `0`!). Whenever **`p.done == 0`** (any GPU hang/recovery before fence 1 completes, e.g. `p.done = 0, p.issued = 2`), `atOrAfter(p.issued, 0)` is **`false`**, forcing `NativeAdrenoSubmitFallbackGap` (`FailAll`) and refusing to replay innocent jobs! Use `else if (NativeAdrenoFenceDistance(p.done, p.issued) != n)` (matching R5 `580fce31:485`, once `(p.issued == 0 && p.done != 0)` is guarded above).

### 3. RB-3 (CRITICAL — Changing `atOrAfter` to reject `0` broke `rangesInFlight(0, issued)` and `fix14` `querySurfaceGen()` at `completed == 0`)
- **Anchor**: `r5-rebased-on-fix14.diff:165-171` (`NativeAdrenoSubmit.cpp:~395-400` `rangesInFlight`, and `NativeAdrenoSubmit.cpp:~170` `querySurfaceGen`).
- **Defect**:
  1. **`rangesInFlight(completed, issued, ranges)`**: Adding `if (!issued && !completed) return kIOReturnSuccess;` while keeping `if (!atOrAfter(issued, completed)) return kIOReturnUnsupported;` rejects **every `(completed == 0, issued > 0)` call** with `kIOReturnUnsupported` because `NativeAdrenoFenceAtOrAfter(issued, 0)` is `false`! Every SMMU FAR page-fault / stall attribution before fence 1 completes has `completed == 0, issued >= 1`. Replace `if (!issued && !completed) ...; if (!atOrAfter(issued, completed)) ...;` with R5 `580fce31:366-368`:
     ```cpp
     if(issued==0 && completed!=0)return kIOReturnUnsupported;
     const uint32_t count=NativeAdrenoFenceDistance(completed,issued);
     if(count>NativeAdrenoSubmitHistory)return kIOReturnUnsupported;
     ```
     (which handles `(0, 0) -> count = 0 -> Success`, `(c != 0, 0) -> Unsupported`, and `(0, k) -> count = k -> walks 1..k -> Success`).
  2. **`querySurfaceGen()` (`fix14` feature regression)**: `if (... || !atOrAfter(completedValue(), ring_->lastSubmitted())) return 0;` previously returned `uint64_t(surface_epoch_) << 32` when idle at `(0, 0)` (`0 - 0 < 0x80000000u`), but now `!NativeAdrenoFenceAtOrAfter(0, 0)` evaluates to `true` and returns `0`. Change to `(ring_->lastSubmitted() && !atOrAfter(completedValue(), ring_->lastSubmitted()))`.

### 4. RB-4 (MEDIUM — `test_submit.cpp` `seedSeqno` vs `fix14` `ring.issued_`, `NativeAdrenoRing.cpp` lines ~335/~461/~479, and dead fields/duplicate include)
1. **`test_submit.cpp:8-11` (`NativeAdrenoRingTestAccess::seedSeqno`)**: `fix14`'s `NativeAdrenoRing` validates `issuedFence(fence)` against 64-bit `issued_`, so `seedSeqno` setting only `ring.seqno_ = seqno; ring.completed_ = completed;` leaves `ring.issued_ == 0` desynchronized from `seqno_ == UINT32_MAX` (breaking `p.submit.issued(1)` / `p.submit.wait(1, ...)` or wrap semantics). Seed `ring.issued_ = seqno;` inside `seedSeqno` as well.
2. **Checklist Item 3 — Explicit Verification of `NativeAdrenoRing.cpp` `(int32_t)` Comparisons at Lines ~335 / ~461 / ~479**:
   - Across `UINT32_MAX -> 1` rollover when `seqno_ != 0`, `(int32_t)(1 - UINT32_MAX) == +2 > 0` preserves ordering within `< 2^31 - 1` active fences.
   - **Zero-sentinel edge cases to harden while editing**:
     - **Line ~335 (`submitWords` replay check)** and **Line ~479 (`Ring::recover` restart clamp)**: when `seqno_ == 0` (`!issued_`, empty ring before first submit), raw `(int32_t)(0 - UINT32_MAX) == +1 >= 0` treats `seqno_ == 0` as *after* `UINT32_MAX`, accepting an unissued `UINT32_MAX` replay/restart fence on an empty ring. Gate with `issuedFence(...)` (e.g., in `submitWords`: `!issuedFence(replay) || (after ? (!issuedFence(after) || !NativeAdrenoFenceAfter(replay, after)) : (int32_t)(replay - after) <= 0)`, and in `Ring::recover`: `restart && (*restart ? issuedFence(*restart) : !issued_)`).
     - **Line ~460–461 (`waitForSpace`)**: ensure `next` uses `NativeAdrenoNextFence(completedFence())` (never `completedFence() + 1`, which wraps `UINT32_MAX -> 0`) and guard line ~461 with `lastSubmitted() && !NativeAdrenoFenceAfter(next, lastSubmitted())` (matching R5 `9808c73c:452-453`).
3. **Hygiene**: Remove the duplicate `#include "NativeAdrenoFenceSeq.h"` at `NativeAdrenoSubmit.cpp:4` (`r5-rebased-on-fix14.diff:102`) and drop the unused `retired_count`/`retiring` fields added in `NativeAdrenoSubmit.h:144,146` + `NativeAdrenoSubmit.cpp:285` (superseded by `fix14`'s in-place `pending` handle compaction in `releaseLocked`).

## Round 5c (Rebase RB-1..RB-4 Re-review)

STATUS: CHANGES_REQUESTED

## Scope & Inputs Verified (Read-Only)

- Updated rebase diff audited: `docs/handoff/bo-lifetime-fix14-21g/candidate-r5/r5-rebased-on-fix14.diff` (`703` lines, `46,300` bytes, SHA-256 `b574a9d09c37f48a7b633b6c62066449e9679fbbcae17e2249c01d9d57474fcb`).
- Updated file hashes verified against `metal-phase2` report `fh9n3u2wbq8nvs6zd6dwt7cf` and `docs/reproducible-build/inventory.json`:
  - `NativeAdrenoSubmit.cpp`: `c11e061902340a02eb9c15e7acc178d81be199c8d2ebfa24efa514a3527cf8f9`
  - `NativeAdrenoSubmit.h`: `9bf9bd2e2bc2446ec7dbed090771294ed37c540164abf8a1fe3b9619d716c6b8`
  - `NativeAdrenoRing.cpp`: `e0a75f0e57bd75eb455332affeadcb846f3bfc83319687601de164c4b3cb4eec`
  - `tests/test_submit.cpp`: `450ce1b2055cfa80907153339b945355fb6ebed2f7de318a8ddab00785e0e7d5`
  - Unchanged from Round 5b PASS set: `NativeAdrenoFenceSeq.h` `641bf0da…`, `NativeAdrenoVm.{h,cpp}` `ead18060…` / `0e07a9e3…`, `NativeAdrenoRing.h` `c939fea9…`, `NativeAdrenoMemory.h` `763e6e2b…`, `NativeAdrenoABI.h` `b1c1c513…`.

---

## Round 5b Findings (`RB-1` .. `RB-4`) Re-Audit Matrix

| Item | Component | Round 5c Status | Verification Evidence |
|---|---|---|---|
| **RB-1** | `NativeAdrenoSubmit::replay` (`Submit.cpp:580-622`) | **FIXED** | `FailAll`/`PlanNone` branch seeds `ranges = p.fault_ranges`, only calls `poison()` when `vm_->poisoned()`, and preserves `plan_.fault_ranges = ranges` across retryable failures (`L1-LOCK.md` Invariant 2; `test_submit.cpp:409-415`). `plan_ = {}` moved after the `PlanReplay` culprit-release loop; `job.cancelled` branch only calls `poison()` when `vm_->poisoned()`. `Submit::recover` (`Submit.cpp:454-472`) likewise preserves `plan_.fault_ranges`. |
| **RB-2** | `NativeAdrenoSubmit::plan` (`Submit.cpp:502-535`) | **FIXED** | Added `if (p.issued == 0 && p.done != 0)` backward-sentinel guard; pre-`p.done` release loop captures `release_error` and returns `if (release_error && !poisoned_) return release_error;` before `orderLocked` (resolving the `test_submit.cpp:379` failure); `FallbackGap` reduced to `NativeAdrenoFenceDistance(p.done, p.issued) != n` (fixing `p.done == 0` M10 replay). All remaining `atOrAfter` call sites in `NativeAdrenoSubmit.cpp` (`state`, `retireCompletedLocked`, `submit` `retry_fence`, `halt`, `cancelFaultedContext`, `orderLocked`) verified across `done == 0` and `UINT32_MAX -> 1` rollover with 0 regressions. |
| **RB-3.1** | `NativeAdrenoSubmit::rangesInFlight` (`Submit.cpp:394-400`) | **FIXED** | Replaced `!atOrAfter(issued, completed)` with `if (issued == 0 && completed != 0) return kIOReturnUnsupported;` + `NativeAdrenoFenceDistance(completed, issued) > NativeAdrenoSubmitHistory` — handles `(0, 0) -> Success`, `(c != 0, 0) -> Unsupported`, `(0, k) -> Success`, and `(UINT32_MAX, k) -> Success`. |
| **RB-3.2** | `querySurfaceGen` check (`Submit.cpp`) | **VERIFIED N/A (CLOSED)** | Directly verified against the diff and line offsets (`412 -> 390`, exact 22-line delta): `enableSurfaceGeneration`/`querySurfaceGen`/`surface_epoch_` are absent from this `fix14-a830-base` `NativeAdrenoSubmit.cpp`. |
| **RB-4.1** | `test_submit.cpp` `seedSeqno` (`test_submit.cpp:10-11`) | **FIXED** | Directly verified in `r5-rebased-on-fix14.diff:311-312`: `ring.issued_ = (uint64_t)seqno; ring.completed_ = completed;` (`fix14` `NativeAdrenoRing.h:134` uses 64-bit `issued_` with no `seqno_` member). |
| **RB-4.3** | `NativeAdrenoSubmit.{h,cpp}` hygiene | **FIXED** | Duplicate `#include "NativeAdrenoFenceSeq.h"` and unused `retired_count`/`retiring` fields cleanly removed. |
| **RB-4.2** | `NativeAdrenoRing.cpp` lines 335 / 461 / 479 (`e0a75f0e…`) | **PARTIALLY FIXED (`RB5c-1`, `RB5c-2`)** | Line 461 (`waitForSpace`) is **FIXED**, **but line 479 (`Ring::recover`) breaks `*restart == 0` whenever `issued_ != 0` (`RB5c-1`, CRITICAL), and line 335 (`submitWords`) rejects valid `replay >= 0x80000000u` when `after == 0` (`RB5c-2`)**. |

---

## Blocking Findings in `NativeAdrenoRing.cpp` (2-Line Fix Only)

### 1. RB5c-1 (CRITICAL — `NativeAdrenoRing::recover` line 479 forces `to = issued` instead of `0` when `*restart == 0` and `issued_ > 0`)
- **Anchor**: `r5-rebased-on-fix14.diff:75` (`NativeAdrenoRing.cpp:479`):
  ```cpp
  const uint32_t to=restart && (*restart?issuedFence(*restart):!issued_)?*restart:issued;
  ```
- **Defect & Proven Live/Test Failure**:
  Whenever one or more jobs have been submitted (`issued_ > 0`) and no fence has completed yet (`completedValue() == 0`), any driver-cause replay recovery (`A830FaultGmu`, `A830FaultHfi`, `A830FaultSlumber`, `A830FaultWake` -> `Submit::plan(false, &p)`) produces `p.mode = NativeAdrenoSubmitPlanReplay` with **`p.restart = 0`**, and `A830PowerState::bringUp` (`A830PowerState.cpp:520`) passes `fence = 0` (`&fence` -> `*restart == 0`) to `ring.recover(..., &fence)`. This exact path is exercised by **`tests/test_replay.cpp:674-682`** (13 WindowServer jobs `f = 1..13` submitted with `fencemem[1] == 0`, followed by `gRecovery.recover(A830FaultGmu, 1)`).
  Because `issued_ == 13`, `!issued_` evaluates to **`false`**, so `to` becomes **`13` (`issued`) instead of `0` (`*restart`)**:
  1. `Ring::recover` writes `13` into `fence_[A830_MEMPTRS_FENCE/4]` (`memptrs+4`), `fence_[bv]` (`memptrs+12`), and `completed_ = 13` **before** `Submit::replay()` replays fences `1..13`, causing `NativeAdrenoVm::completed(1..13)` and `Ring::wait(1..13)` to falsely report all un-replayed jobs complete (allowing premature BO unmap / live GPU SMMU use-after-free while replayed IBs execute).
  2. When replayed fence `1` finishes on the CP, `emitFramedFence` writes `1` to `memptrs+4`, driving `memptrs+4` backwards (`13 -> 1`) while `completed_` stays stuck at `13`.
- **Required Fix (`NativeAdrenoRing.cpp:479`)**:
  `*restart == 0` is always the valid pre-first-completion origin (`to = 0`); `*restart != 0` is valid iff `issuedFence(*restart)`:
  ```cpp
  const uint32_t to=restart && (!*restart || issuedFence(*restart))?*restart:issued;
  ```

### 2. RB5c-2 (MEDIUM — `NativeAdrenoRing::submitWords` line 335 rejects valid `replay >= 0x80000000u` when `after == 0`)
- **Anchor**: `r5-rebased-on-fix14.diff:50` (`NativeAdrenoRing.cpp:335`):
  ```cpp
  if(replay && (!issuedFence(replay) || (after?(!issuedFence(after) || !NativeAdrenoFenceAfter(replay,after)):(int32_t)(replay-after)<=0))) {status=kIOReturnBadArgument;break;}
  ```
- **Defect**:
  When `after == 0` (the first replayed job after `p.restart == 0`) and `replay` is an issued fence in `[0x80000000u, 0xFFFFFFFFu]` (e.g. seeded high fence before first completion), `(int32_t)(replay - 0) <= 0` evaluates to `true`, spuriously failing `replayFramed` with `kIOReturnBadArgument` and poisoning `Submit`. Because `!issuedFence(replay)` already guarantees `replay != 0` and was issued by this ring, no signed check is needed when `after == 0`.
- **Required Fix (`NativeAdrenoRing.cpp:335`)**:
  ```cpp
  if(replay && (!issuedFence(replay) || (after && (!issuedFence(after) || !NativeAdrenoFenceAfter(replay,after))))) {status=kIOReturnBadArgument;break;}
  ```

---

## Reproducible-Build `inventory.json` Sync Note (`AGENTS.md` Rule)

Before running `tools/repro-check.py` against Debian, sync `docs/reproducible-build/inventory.json` for all Debian-checked rebased kernel files:
- `today.NativeAdrenoRing.cpp` (add/sync to the post-`RB5c-1`/`RB5c-2` `NativeAdrenoRing.cpp` SHA-256);
- `header.kernel.NativeAdrenoRing.h` -> `c939fea90bde9645d152d1a96b3126eec923be7a6d9f31fd12e3aba7e1cddf2e` (currently `1c5f2bf3…`);
- `header.kernel.NativeAdrenoMemory.h` -> `763e6e2b3bef68a7cb193a77f73691cfd1a1dda752eed8d4772728f686d3ca23` (currently `b86754ee…`);
- `header.kernel.NativeAdrenoSubmit.h` -> `9bf9bd2e2bc2446ec7dbed090771294ed37c540164abf8a1fe3b9619d716c6b8` (currently `af24d2ec…`);
- `header.kernel.NativeAdrenoVm.h` -> `ead18060b91dc840d8abd2744e03f17c3f6b6f7c49082f3b2681ec15e9ba8e09` (currently `9950799a…`).

## Round 5d (Final Fix14 Rebase Sign-off)

STATUS: APPROVED

## Scope & Inputs Verified (Read-Only)

- Final rebase diff audited: `docs/handoff/bo-lifetime-fix14-21g/candidate-r5/r5-rebased-on-fix14.diff` (`773` lines, `51,779` bytes, SHA-256 `475aef3845c132120fb1769515623d9aee43e546eecfcb6b4269cfc01ad81bf4`).
- Reproducible-build manifest audited: `docs/reproducible-build/inventory.json` (`71,804` bytes, SHA-256 `38030b464f73aaa2a647f26325fa88f7d997841d8a61c1774bb228deef9e84da`, valid JSON).
- Userspace `native-metal-v2/` (`nmv2_transport_iokit.c` `57d5f084…`, `nmv2_transport_a830_ffi.c` `a58b10cc…`, `nmv2_transport.h` `bb4dc641…`) remains untouched at Round 5 **APPROVED** hashes.

---

## Round 5c Open Items & Final Rebase Sign-off Matrix

| Item | Component / Anchor | Round 5d Verdict | Verification Evidence |
|---|---|---|---|
| **RB5c-1** | `NativeAdrenoRing::recover` (`NativeAdrenoRing.cpp:479`, `7df60a12…`) | **FIXED** | Updated to `const uint32_t to=restart && (!*restart \|\| issuedFence(*restart))?*restart:issued;`. `*restart == 0` now unconditionally preserves `to = 0` even when `issued_ > 0` (fixing non-blaming `A830FaultGmu` replay before first completion / `tests/test_replay.cpp:674-682`), while nonzero `*restart` is accepted iff `issuedFence(*restart)` (clamping unissued, empty-ring, or future fences to `issued`). |
| **RB5c-2** | `NativeAdrenoRing::submitWords` (`NativeAdrenoRing.cpp:335`, `7df60a12…`) | **FIXED** | Updated to `if(replay && (!issuedFence(replay) \|\| (after && (!issuedFence(after) \|\| !NativeAdrenoFenceAfter(replay,after))))) {status=kIOReturnBadArgument;break;}`. Drops the signed `(int32_t)(replay - after) <= 0` check on `after == 0`, accepting all valid issued `replay` fences across `1..UINT32_MAX` (including `[0x80000000u, 0xFFFFFFFFu]`) and enforcing `issuedFence(after) && NativeAdrenoFenceAfter(replay, after)` when `after != 0`. |
| **Stage B.2 Test Sync** | `tests/test_submit.cpp` (`e9e8816a…`, diff lines `332-550`) | **PASS** | Adapts only the existing `fix14` job-slot admission block in place for `NativeAdrenoSubmitClientBurstJobs` / `NativeAdrenoSubmitClientMaxJobs` inside its own isolated `{ Path p; ... }` scope; all 7 BO-lifetime, partial-retirement, `rangesInFlight`, `plan`/`replay` retry, zero-sentinel, and `UINT32_MAX -> 1` wrap test blocks (`seedSeqno` with `ring.issued_`) remain byte-for-byte intact (`19` total cases matching `run-host-tests.py`). |
| **Inventory Sync** | `docs/reproducible-build/inventory.json` (`38030b46…`) | **PASS** | `today.NativeAdrenoRing.cpp` (`7df60a12…`, `prev=e0a75f0e…`), `today.NativeAdrenoSubmit.cpp` (`c11e0619…`), `today.NativeAdrenoVm.cpp` (`0e07a9e3…`), and all 5 `"check": "debian"` `header.kernel.{NativeAdrenoFenceSeq,NativeAdrenoRing,NativeAdrenoMemory,NativeAdrenoSubmit,NativeAdrenoVm}.h` entries (`641bf0da…`, `c939fea9…`, `763e6e2b…`, `9bf9bd2e…`, `ead18060…`) match the exact rebased `fix14-21g` + Round 5d tree. |
| **All Prior Invariants** | `NativeAdrenoFenceSeq.h`, `Submit.{h,cpp}`, `Vm.{h,cpp}`, `Ring.{h,cpp}`, `Memory.h`, `ABI.h`, `test_{vm,userclient}.cpp` | **PASS (NO REGRESSION)** | All `L1-LOCK.md` Invariants 1–7, Round 5 APPROVED kernel BO/fence semantics, and `fix14-21g` baseline features (`ClientBurstJobs`, `rangeActiveCountLocked`, `cancelFaultedContext`, `issued_` 64-bit wrap-skip-zero, `displayLease`, `FrameTrace`, untouched `NativeAdrenoABI.h`) are preserved with zero conflicts. |

---

## New Findings

- **Proven Failures**: None.
- **Hypotheses**: None.
- **Non-Blocking Post-Build Note**: When the new KC and 120 Hz RAM image are rebuilt from these Round 5d APPROVED `fix14-21g` sources, update the output artifact hashes under `releases["bo-lifetime-r5-approved"]` in `docs/reproducible-build/inventory.json`.
