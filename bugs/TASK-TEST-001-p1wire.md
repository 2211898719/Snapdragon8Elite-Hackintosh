# TASK-TEST-001 — P1 wire performance test failure

Status: OPEN

All compilation was performed on Debian `piano@piano-debian`. The source tree remained unchanged.

`test_p1wire` reached its benchmark and failed the existing assertion at line 154, `ms[0]/ms[1] >= 1.8`. The bounded native PTY run observed 1.56x at 16 MiB. A strace run observed 1.29x. The process then remained alive in futex waits until terminated.

Static inspection identifies detached threads in `NativeAdrenoMemory.cpp` line 159, an infinite worker loop at line 130, and a global condition variable at line 59. Destruction while workers wait is a candidate explanation for the process-exit hang. Runtime stack confirmation remains pending.

The benchmark times the complete `allocateUser` call at `test_p1wire.cpp` lines 143–145. The test fixture performs aligned allocation, two memory fills and per-page physical-segment bookkeeping in addition to its artificial per-page `prepare()` delay. A fixed whole-operation speedup therefore also depends on those costs. The zero-delay 16 MiB case measured 1.66 ms serial and 2.46 ms split. These observations require a performance-test design decision before changing the assertion.

Evidence is in `reviews/test-evidence/TASK-TEST-001/p1wire-native-pty.log`, `p1wire-diagnosis-2.log`, `p1wire-strace.log`, and `p1wire-stop.txt`.

The original assertion and implementation source remain available byte-for-byte for diagnosis. The tester has a read-only task to identify a precise test-infrastructure remedy within the current preparation work.
