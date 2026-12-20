#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Idempotent patcher for X1-85 6-layer UI smoothness optimizations (Wave B):

1. Layer 1 (Ring 0 isolation for WindowServer):
   - WindowServer queues eagerly advertise Realtime priority (5, 5) -> Ring 0.
   - Non-WindowServer processes (Maps, Photos, Safari, DisplaysExt, WebKit.GPU) clamp
     kernel-facing fg priority {0, 4, 5} -> 1 (Normal -> Ring 1) and bg {0, 4, 5} -> 2
     while preserving exact Metal API getGPUPriority/getBackgroundGPUPriority values.
   - Controlled by 2s-cached toggle `/Library/GPUBundles/x1e_ws_ring0_only` (default=1; 0=legacy).
2. Layer 3 & Layer 5 (Eliminate FlattenNode::retain_surface __bzero & 500ms volatile thrashing):
   - Skip redundant CPU memset(0) + dc cvac in -[NMV2Texture setPurgeableState:] for
     Private/Memoryless RenderTarget textures (matching existing R7 Fix 2 in texture alloc).
   - Raise volatile idle TTL for WindowServer from 500ms -> 15s (non-WS 2s) and owned texture
     pool idle TTL for WindowServer from 1.5s -> 10s (memory pressure force-purge still immediate).
3. Layer 2 (Default SYSMEM turbo mode 5):
   - Promote default x1e_ws_gmem_live_mode from 4 -> 5 (validated 21/21 pixel_regression PASS;
     still live-overridable via `/Library/GPUBundles/x1e_ws_gmem_mode`).
"""
import pathlib
import sys

ROOT = pathlib.Path(sys.argv[1]) if len(sys.argv) > 1 else pathlib.Path.home() / "x1e-native-metal" / "src"
OBJC_MM = ROOT / "objc" / "NativeAdrenoMetalV2" / "NativeAdrenoMetalV2.mm"
EMITTER = ROOT / "cpp" / "pm4-a740" / "src" / "emitter.cpp"


def patch_file(path: pathlib.Path, replacements: list[tuple[str, str, str]]) -> None:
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


# --- 1. Volatile & OwnedTexPool TTL helpers (500ms -> 15s for WindowServer) ---
TTL_OLD = """static constexpr uint64_t kNMV2OwnedTexPoolIdleTtlNs = 1500ULL * 1000ULL * 1000ULL;
static constexpr uint64_t kNMV2VolatileIdleTtlNs = 500ULL * 1000ULL * 1000ULL;"""

TTL_NEW = """// X1E_6LAYER_VOLATILE_TTL: 32 GiB UMA desktop — prevent 500ms FlattenNode volatile thrashing & __bzero
static inline uint64_t nm_v2_owned_tex_pool_idle_ttl_ns(void) {
    return nm_v2_is_window_server_proc() ? (10000ULL * 1000ULL * 1000ULL) : (2000ULL * 1000ULL * 1000ULL);
}
static inline uint64_t nm_v2_volatile_idle_ttl_ns(void) {
    return nm_v2_is_window_server_proc() ? (15000ULL * 1000ULL * 1000ULL) : (2000ULL * 1000ULL * 1000ULL);
}
static inline BOOL nm_v2_ws_ring0_only_enabled(void) {
    static std::atomic<uint64_t> sLastNs{0ULL};
    static std::atomic<uint32_t> sEn{1u};
    const uint64_t nowNs = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    const uint64_t prev = sLastNs.load(std::memory_order_relaxed);
    if (prev == 0ULL || (nowNs - prev) >= 2000000000ULL) {
        sLastNs.store(nowNs, std::memory_order_relaxed);
        uint32_t en = 1u;
        const int fd = open("/Library/GPUBundles/x1e_ws_ring0_only", O_RDONLY);
        if (fd >= 0) {
            char ch = '1';
            if (read(fd, &ch, 1) == 1 && ch == '0') en = 0u;
            close(fd);
        }
        sEn.store(en, std::memory_order_relaxed);
    }
    return sEn.load(std::memory_order_relaxed) != 0u;
}
static inline void nm_v2_apply_kernel_priority(NmV2Device *dev, uint32_t fg, uint32_t bg) {
    if (!dev) return;
    uint32_t kFg = fg;
    uint32_t kBg = bg;
    if (nm_v2_is_window_server_proc()) {
        // WindowServer compositor exclusively owns Ring 0 (Realtime = 5)
        if (kFg != 5u) kFg = 5u;
        if (kBg != 5u) kBg = 5u;
    } else if (nm_v2_ws_ring0_only_enabled()) {
        // Non-WindowServer apps (Maps, Photos, Safari, DisplaysExt) route to Ring 1 so
        // hardware dual-ring preemption can always preempt them for WindowServer.
        if (kFg == 0u || kFg == 4u || kFg == 5u) kFg = 1u;
        if (kBg == 0u || kBg == 4u || kBg == 5u) kBg = 2u;
    }
    nm_v2_device_set_priority(dev, kFg, kBg);
}
#define kNMV2OwnedTexPoolIdleTtlNs nm_v2_owned_tex_pool_idle_ttl_ns()
#define kNMV2VolatileIdleTtlNs     nm_v2_volatile_idle_ttl_ns()"""


# --- 2. Skip redundant memset(0) in -[NMV2Texture setPurgeableState:] for Private/Memoryless RT ---
PURGE_ZERO_OLD = """                    } else if (info.cpu_ptr) {
                        const uint64_t zb = std::min<uint64_t>(info.size_bytes ? info.size_bytes : allocBytes, allocBytes);
                        memset(info.cpu_ptr, 0, (size_t)zb);
                        nm_v2_resource_mark_cpu_written(dev, info.token_id, info.token_generation,
                                                        info.token_kind, info.token_flags);
                    }"""

PURGE_ZERO_NEW = """                    } else if (info.cpu_ptr) {
                        // X1E_6LAYER_SKIP_PURGE_ZERO: Private/Memoryless RenderTargets (e.g. CA FlattenNode)
                        // are cleared/overwritten by GPU render pass; skip multi-MB CPU __bzero on ws_main_thread.
                        const BOOL skipZero =
                            (_desc.storageMode == MTLStorageModePrivate || _desc.storageMode == MTLStorageModeMemoryless) &&
                            ((_desc.usage & MTLTextureUsageRenderTarget) != 0);
                        if (!skipZero) {
                            const uint64_t zb = std::min<uint64_t>(info.size_bytes ? info.size_bytes : allocBytes, allocBytes);
                            memset(info.cpu_ptr, 0, (size_t)zb);
                            nm_v2_resource_mark_cpu_written(dev, info.token_id, info.token_generation,
                                                            info.token_kind, info.token_flags);
                        }
                    }"""


# --- 3. Route setGPUPriority / setBackgroundGPUPriority / _setGPUPriority through nm_v2_apply_kernel_priority ---
PRIO_OLD = """- (BOOL)setGPUPriority:(NSUInteger)priority offset:(unsigned short)offset {
    (void)offset;
    if (priority == 3 || priority > 5) return NO;
    _gpuPriority = priority;
    NMV2DeviceState *st = nm_v2_state(_device);
    if (st && st->_dev) {
        nm_v2_device_set_priority(st->_dev, (uint32_t)_gpuPriority, (uint32_t)_bgPriority);
    }
    return YES;
}
- (NSUInteger)getGPUPriority { return _gpuPriority; }
- (BOOL)setBackgroundGPUPriority:(NSUInteger)priority {
    return [self setBackgroundGPUPriority:priority offset:0];
}
- (BOOL)setBackgroundGPUPriority:(NSUInteger)priority offset:(unsigned short)offset {
    (void)offset;
    if (priority > 5) return NO;
    _bgPriority = priority;
    NMV2DeviceState *st = nm_v2_state(_device);
    if (st && st->_dev) {
        nm_v2_device_set_priority(st->_dev, (uint32_t)_gpuPriority, (uint32_t)_bgPriority);
    }
    return YES;
}
- (NSUInteger)getBackgroundGPUPriority { return _bgPriority; }
- (BOOL)_setGPUPriority:(NSUInteger)priority backgroundPriority:(NSUInteger)bgPriority {
    if (priority == 3 || priority > 5 || bgPriority > 5) return NO;
    _gpuPriority = priority;
    _bgPriority = bgPriority;
    NMV2DeviceState *st = nm_v2_state(_device);
    if (st && st->_dev) {
        nm_v2_device_set_priority(st->_dev, (uint32_t)_gpuPriority, (uint32_t)_bgPriority);
    }
    return YES;
}"""

PRIO_NEW = """// X1E_6LAYER_RING0_ISOLATION
- (BOOL)setGPUPriority:(NSUInteger)priority offset:(unsigned short)offset {
    (void)offset;
    if (priority == 3 || priority > 5) return NO;
    _gpuPriority = priority;
    NMV2DeviceState *st = nm_v2_state(_device);
    if (st && st->_dev) {
        nm_v2_apply_kernel_priority(st->_dev, (uint32_t)_gpuPriority, (uint32_t)_bgPriority);
    }
    return YES;
}
- (NSUInteger)getGPUPriority { return _gpuPriority; }
- (BOOL)setBackgroundGPUPriority:(NSUInteger)priority {
    return [self setBackgroundGPUPriority:priority offset:0];
}
- (BOOL)setBackgroundGPUPriority:(NSUInteger)priority offset:(unsigned short)offset {
    (void)offset;
    if (priority > 5) return NO;
    _bgPriority = priority;
    NMV2DeviceState *st = nm_v2_state(_device);
    if (st && st->_dev) {
        nm_v2_apply_kernel_priority(st->_dev, (uint32_t)_gpuPriority, (uint32_t)_bgPriority);
    }
    return YES;
}
- (NSUInteger)getBackgroundGPUPriority { return _bgPriority; }
- (BOOL)_setGPUPriority:(NSUInteger)priority backgroundPriority:(NSUInteger)bgPriority {
    if (priority == 3 || priority > 5 || bgPriority > 5) return NO;
    _gpuPriority = priority;
    _bgPriority = bgPriority;
    NMV2DeviceState *st = nm_v2_state(_device);
    if (st && st->_dev) {
        nm_v2_apply_kernel_priority(st->_dev, (uint32_t)_gpuPriority, (uint32_t)_bgPriority);
    }
    return YES;
}"""


# --- 4. Eagerly initialize WindowServer queue to Realtime (5,5) and normal clients to (1,2) ---
QINIT_OLD = """    q->_maxCommandBufferCount = 64;
    q->_gpuPriority = 1;
    q->_bgPriority = 2;
    return q;"""

QINIT_NEW = """    q->_maxCommandBufferCount = 64;
    // X1E_6LAYER_QUEUE_INIT_PRIO
    if (nm_v2_is_window_server_proc()) {
        q->_gpuPriority = 5;
        q->_bgPriority = 5;
    } else {
        q->_gpuPriority = 1;
        q->_bgPriority = 2;
    }
    if (st && st->_dev) {
        nm_v2_apply_kernel_priority(st->_dev, (uint32_t)q->_gpuPriority, (uint32_t)q->_bgPriority);
    }
    return q;"""


# --- 5. Promote default x1e_ws_gmem_live_mode from 4 -> 5 in emitter.cpp ---
EMITTER_M5_OLD = """    static std::atomic<uint32_t> sMode{4u};
    struct timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    const uint64_t nowNs = static_cast<uint64_t>(ts.tv_sec) * 1000000000ULL + static_cast<uint64_t>(ts.tv_nsec);
    const uint64_t prev = sLastNs.load(std::memory_order_relaxed);
    if (prev == 0ULL || (nowNs - prev) >= 2000000000ULL) {
        sLastNs.store(nowNs, std::memory_order_relaxed);
        uint32_t m = 4u; // Default to SYSMEM 1x turbo (89.8 FPS / 99.4% 1:1)"""

EMITTER_M5_NEW = """    // X1E_6LAYER_DEFAULT_MODE5: SYSMEM 1x turbo + lightweight barriers (validated 21/21 pixel_regression PASS)
    static std::atomic<uint32_t> sMode{5u};
    struct timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    const uint64_t nowNs = static_cast<uint64_t>(ts.tv_sec) * 1000000000ULL + static_cast<uint64_t>(ts.tv_nsec);
    const uint64_t prev = sLastNs.load(std::memory_order_relaxed);
    if (prev == 0ULL || (nowNs - prev) >= 2000000000ULL) {
        sLastNs.store(nowNs, std::memory_order_relaxed);
        uint32_t m = 5u; // Default to SYSMEM 1x turbo + lightweight barrier"""


def main() -> None:
    patch_file(
        OBJC_MM,
        [
            ("X1E_6LAYER_VOLATILE_TTL", TTL_OLD, TTL_NEW),
            ("X1E_6LAYER_SKIP_PURGE_ZERO", PURGE_ZERO_OLD, PURGE_ZERO_NEW),
            ("X1E_6LAYER_RING0_ISOLATION", PRIO_OLD, PRIO_NEW),
            ("X1E_6LAYER_QUEUE_INIT_PRIO", QINIT_OLD, QINIT_NEW),
        ],
    )
    patch_file(
        EMITTER,
        [
            ("X1E_6LAYER_DEFAULT_MODE5", EMITTER_M5_OLD, EMITTER_M5_NEW),
        ],
    )
    print("OK: patch-ui-smoothness-6layer.py completed cleanly.")


if __name__ == "__main__":
    main()
