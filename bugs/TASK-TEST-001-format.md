# TASK-TEST-001 Linux format-check failures

Status: OPEN

`test_a830trace` and `test_start` fail compilation under Debian clang 23 with `-Werror,-Wformat`. Both compile `package/PianoA830/adreno830/Adreno830Start.cpp`.

The helper `nowUs()` at line 413 returns `uint64_t`. On Debian AArch64 this aliases `unsigned long`. Qualification logs use `%llu`, which requires `unsigned long long`. The compiler also flags expressions derived from the `uint64_t` residency counters. The archived compiler tail identifies examples at lines 2864 and 2867 and reaches Clang's 20-error limit. Earlier offending calls may be omitted from that tail.

A scoped repair must audit the complete `qualLog` call set and give each `%llu`/`%llx` argument the exact expected type, or use a portable format definition supported by both compilation targets. Preserve every message's numeric semantics and keep `-Wformat` active. Then compile and run both affected tests on Debian in upstream and ADRENO830_MACOS modes.

The candidate task's implementation write scope is this single `.cpp` file. Public headers and GPU lifecycle changes require their own L1 review. The current baseline source remains clean, with the complete failure log in `reviews/test-evidence/TASK-TEST-001/adreno-strict-full.log`.
