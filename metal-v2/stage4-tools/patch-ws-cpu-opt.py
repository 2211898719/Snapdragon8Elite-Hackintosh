#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Idempotent patcher for 90 Hz WindowServer CPU & real-window-drag optimization in NativeMetal.

Applies two targeted, low-risk optimizations in NativeAdrenoMetalV2.mm:
  1. nm_v2_alloc_transient_bo_ex: avoids zeroing unrequested tail bytes
     [clampedAlloc..prevHighWater) when initBytes is provided (while preserving
     highWaterBytes for subsequent zero-init reuse). Directly reduces the #1 pure-CPU
     leaf (`__bzero`) on `ws_main_thread`.
  2. -[NMV2CommandBuffer commit]: adds runtime-togglable WindowServer async commit
     offload to `_rtSubmitExecutor` (default OFF = 0; 1 = smart offload for heavy
     non-primary-scanout CBs such as blur/shadow/offscreen; 2 = full offload for
     all heavy WindowServer CBs), switchable live without restarting WindowServer
     via `/Library/GPUBundles/x1e_ws_async_commit` or env `X1E_WS_ASYNC_COMMIT`.

Note: `pm4-a740/src/ib_writer.cpp` is intentionally untouched — Linux ARM64 microbenchmark
proved upstream `push_back` (848.3 Mwords/s) outperforms `vector::resize` + `memcpy`
(761.7 Mwords/s) because `resize()` zero-initializes before overwrite.
"""
import pathlib
import sys

ROOT = pathlib.Path(sys.argv[1]) if len(sys.argv) > 1 else pathlib.Path.home() / "x1e-native-metal" / "src"
OBJC_MM = ROOT / "objc" / "NativeAdrenoMetalV2" / "NativeAdrenoMetalV2.mm"


def patch_file(path: pathlib.Path, replacements: list[tuple[str, str, str]]) -> None:
    if not path.exists():
        raise FileNotFoundError(f"Missing target file: {path}")
    text = path.read_text(encoding="utf-8")
    changed = False
    for marker, old, new in replacements:
        if marker in text:
            print(f"[skip/idempotent] {path.name}: {marker}")
            continue
        if old not in text:
            raise RuntimeError(f"Pattern not found in {path} for {marker}")
        text = text.replace(old, new, 1)
        changed = True
        print(f"[patched] {path.name}: {marker}")
    if changed:
        path.write_text(text, encoding="utf-8")


TBO_OLD = """    const size_t zeroEnd = (prevHighWater > clampedAlloc)
        ? ((prevHighWater < boCap) ? prevHighWater : boCap)
        : clampedAlloc;
    if (initBytes && byteLen > 0) {
        const size_t n = (byteLen < clampedAlloc) ? byteLen : clampedAlloc;
        memcpy(bo->_res.cpu_ptr, initBytes, n);
        if (n < zeroEnd) {
            memset((uint8_t *)bo->_res.cpu_ptr + n, 0, zeroEnd - n);
        }
        nm_v2_resource_mark_cpu_written(st->_dev, bo->_res.token_id, bo->_res.token_generation,
                                        bo->_res.token_kind, bo->_res.token_flags);
    } else {
        if (zeroEnd > 0) {
            memset(bo->_res.cpu_ptr, 0, zeroEnd);
        }
        if (prevHighWater > 0) {
            nm_v2_resource_mark_cpu_written(st->_dev, bo->_res.token_id, bo->_res.token_generation,
                                            bo->_res.token_kind, bo->_res.token_flags);
        }
    }
    bo->_highWaterBytes = clampedAlloc;"""

TBO_NEW = """    // X1E_WS_CPU_OPT_TBO_ZERO: when initBytes is provided, only zero [n, clampedAlloc)
    // and retain max(prevHighWater, clampedAlloc) so later zero-init reuse still clears tail bytes.
    const size_t zeroEnd = (prevHighWater > clampedAlloc)
        ? ((prevHighWater < boCap) ? prevHighWater : boCap)
        : clampedAlloc;
    if (initBytes && byteLen > 0) {
        const size_t n = (byteLen < clampedAlloc) ? byteLen : clampedAlloc;
        memcpy(bo->_res.cpu_ptr, initBytes, n);
        if (n < clampedAlloc) {
            memset((uint8_t *)bo->_res.cpu_ptr + n, 0, clampedAlloc - n);
        }
        nm_v2_resource_mark_cpu_written(st->_dev, bo->_res.token_id, bo->_res.token_generation,
                                        bo->_res.token_kind, bo->_res.token_flags);
        bo->_highWaterBytes = zeroEnd;
    } else {
        if (zeroEnd > 0) {
            memset(bo->_res.cpu_ptr, 0, zeroEnd);
        }
        if (prevHighWater > 0) {
            nm_v2_resource_mark_cpu_written(st->_dev, bo->_res.token_id, bo->_res.token_generation,
                                            bo->_res.token_kind, bo->_res.token_flags);
        }
        bo->_highWaterBytes = clampedAlloc;
    }"""

COMMIT_OLD = """        const BOOL preferInline =
            inlineCommitEnabled &&
            !(_hasGpuCommands && !nm_v2_is_window_server_proc() && isHeavyOrGl);
        [_queue _commitBuffer:self preferInline:preferInline];"""

COMMIT_NEW = """        // X1E_WS_CPU_OPT_ASYNC_COMMIT: runtime-togglable WindowServer offload to _rtSubmitExecutor.
        // Mode 0 (default): keep WindowServer inline (baseline).
        // Mode 1 (smart): offload heavy non-primary-scanout WindowServer CBs (blur/shadow/offscreen).
        // Mode 2 (full): offload all heavy WindowServer CBs to _rtSubmitExecutor for A/B testing.
        BOOL allowWsAsync = NO;
        if (_hasGpuCommands && nm_v2_is_window_server_proc() && isHeavyOrGl &&
            _queue->_rtSubmitExecutor) {
            static std::atomic<uint64_t> sWsAsyncLastCheckNs{0ULL};
            static std::atomic<uint32_t> sWsAsyncMode{0u};
            const uint64_t nowNs = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
            const uint64_t lastNs = sWsAsyncLastCheckNs.load(std::memory_order_relaxed);
            if (lastNs == 0ULL || (nowNs - lastNs) >= 2000000000ULL) {
                sWsAsyncLastCheckNs.store(nowNs, std::memory_order_relaxed);
                uint32_t m = 0u;
                if (const char *env = getenv("X1E_WS_ASYNC_COMMIT")) {
                    if (env[0] == '1') m = 1u;
                    else if (env[0] == '2') m = 2u;
                } else {
                    const int fd = open("/Library/GPUBundles/x1e_ws_async_commit", O_RDONLY);
                    if (fd >= 0) {
                        char ch = '0';
                        if (read(fd, &ch, 1) == 1) {
                            if (ch == '1') m = 1u;
                            else if (ch == '2') m = 2u;
                        }
                        close(fd);
                    }
                }
                sWsAsyncMode.store(m, std::memory_order_relaxed);
            }
            const uint32_t mode = sWsAsyncMode.load(std::memory_order_relaxed);
            if (mode == 2u) {
                allowWsAsync = YES;
            } else if (mode == 1u) {
                const BOOL isFullScreenPrimary = (_diagLastRpW >= 2560u && _diagLastRpH >= 1600u);
                allowWsAsync = !isFullScreenPrimary;
            }
        }
        const BOOL preferInline =
            inlineCommitEnabled &&
            !allowWsAsync &&
            !(_hasGpuCommands && !nm_v2_is_window_server_proc() && isHeavyOrGl);
        [_queue _commitBuffer:self preferInline:preferInline];"""


def main() -> None:
    patch_file(
        OBJC_MM,
        [
            ("X1E_WS_CPU_OPT_TBO_ZERO", TBO_OLD, TBO_NEW),
            ("X1E_WS_CPU_OPT_ASYNC_COMMIT", COMMIT_OLD, COMMIT_NEW),
        ],
    )
    print("OK: patch-ws-cpu-opt.py completed cleanly.")


if __name__ == "__main__":
    main()
