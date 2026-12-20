# bo_lifetime_host — active-F1 BO/fence harness (test-only)

Exercises the real Debian active sources:
- transport-a830-ffi/vendor_nmv2/src/nmv2_transport_iokit.c
- transport-a830-ffi/src/nmv2_transport_a830_ffi.c
- pm4-a830/vendor_nmv2/src/nmv2_pm4_encoder.c (for nmv2_pm4_init / emit_pkt7)

The active vendor tree has no mock backend (nmv2_transport_open_mock is
declared but undefined there), so harness_backend.c implements the
nmv2_transport_ops_t vtable with a controllable fence page and a
harness-only BO table (capacity 1024). No production source or header is
edited; all test-only code lives in this directory.

Build (Debian only): BUILD_DIR=<isolated> bash build_host.sh, then run
<isolated>/bo_lifetime_host. Link uses -Wl,--wrap=calloc and
-Wl,--wrap=malloc for deterministic M3 / overflow-reserve failure
injection (test-only, calloc_wrap.c).

Cases: publication/free race (pthread barrier), pending 129th BO
retention, tag-eviction conservative fallback, failed kernel free
ownership (attempt counted), retryable close with locked CLOSING
contract (hand over first, public free/alloc/submit NOT_READY in
CLOSING, direct close retry), FFI backing retention,
non-page-aligned free, missing-M3, malloc-failure ownership
retention, CPU unmap/remap + CPU-map failure retry, trim zeroes
cached bytes/count, same-fence multi-handle independent reap,
full 16-slot bucket insert after failed trim, and a retired batch
of 145 BOs (9 size classes x 16 + a distinct 2 MiB submit BO) with
BoFree paused, then a direct close retry. Per-handle exactly-once
release is verified through serial counters that live independently
of the transport, so no destroyed pointer is read.

Unresolved seams (need Lead-owned test-only header seams; not waived):
- Kernel ring-issue wrap / retry-fence at wrap: NativeAdrenoRing::seqno_
  is private and attach() resets it; needs a Lead-owned test-only seed.
- Mid-job retirement eventual success: NativeAdrenoMemory::quarantine()
  has no unquarantine seam; needs a Lead-owned test-only release hook.
