# Isolated Metal comparisons

Run `bash tooling/linux/build-metal-comparison.sh <hash-a> <hash-b>` in the Linux
cross-build environment. Supply two distinct CDHashes from verified bundles.
The build writes signed arm64e programs to `out/device-checks`. Standard binaries
use the normal system Metal device. Pinned binaries accept a verified absolute
bundle path in `PIANO_QA_BUNDLE` and must run as a non-root user, in a fresh process.

* `pinned-frame --verify-pixels --offscreen --seconds 20 --width 1920 --height 1080 --draws 96`
  checks rendering and replay, then records callback timestamps. These intervals
  measure an offscreen workload. A display can have a different refresh period.
  Add `--pace-hz 60` or `--pace-hz 120` to schedule one frame per time slot.
  The test uses a strict one-shot timer and skips missed slots. Capture standard
  output as CSV and standard error as the render log. With pixel verification
  enabled, run `python3 tooling/native/piano-metal-sustain/grade_paced.py render.log frames.csv --cdhash "$expected"`.
  Omit the pin for the standard binary. The report separates missed submissions
  from late completions. The deadline is one slot after the planned start time.
  Callback latency includes CPU encoding, queueing and scheduling. The regular
  installed-system grader and the onscreen mode remain separate.
* `pinned-heap --resident` exercises fourteen private automatic heaps in forward
  and reverse order, using the full logical capacity for each allocation. It
  checks both ends of each allocation with a GPU fill and copy, then compares
  all returned bytes after completion. Per pass, expect 114688 verified bytes,
  no live children and 292 MiB of logical heap capacity. The optional
  `--require-retired` check also requires the empty heaps to report zero
  allocated backing. Omit it when comparing drivers with different policies.
  Without `--resident` the check only needs the Metal API. With this option,
  the kernel must expose exactly one live GPU client matching the test process
  in `machdep.piano_gpu_refusals`. Compare forward and reverse snapshots with
  the reading after closing all heaps. The kernel counters include other
  allocations in this client, including reusable buffers.
* `pinned-check` validates private heap reuse and temporary matrices, then checks
  32 MPSGraph matrix multiplies with ReLU. Some OS versions enumerate system
  plug-ins during graph setup. Reject a run that loads another copy of the driver,
  including a copy of the same binary from a second location.
* `pinned-matrix` executes MPSMatrixMultiplication directly on the selected queue,
  without a graph or ReLU. Each of 32 iterations writes inputs, poisons the shared
  result, waits for completion and checks every FP32 value. The 24 measured
  command-buffer intervals omit host-side input generation and result checks.
  Average, median and nearest-rank P95 are in microseconds. Use the same program
  for both devices and compare several runs at similar starting temperatures.

Verify each test binary on both machines after transfer. Pin the bundle's full
executable digest and verify its strict signature before running. For a valid
pinned measurement require zero exit status, no GPU resets or new job failures,
and every `plugin_verified` line reporting the intended CDHash with exactly one
image. Expect two such lines for the frame test, four for the heap test
and three for the matrix and graph tests.
Keep offscreen, matrix, graph and system application results separate.
