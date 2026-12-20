#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Idempotent patcher for X1-85 WindowServer GMEM/SYSMEM live A/B & 96 MiB transient BO pool.

1. emitter.cpp: replaces static one-shot env checks for pre_vsc_fb_guard_disabled,
   sPreferGmemTiled1xEarly, sPreferGmemTiled1x, and sPreferSysmem1xA740 with a
   2-second cached file toggle `/Library/GPUBundles/x1e_ws_gmem_mode`:
     0 = baseline (env fallback)
     1 = keep FB-fetch passes in on-chip GMEM (disable pre-VSC FB guard)
     2 = keep ALL 1x & FB-fetch passes in GMEM
     3 = prefer SYSMEM for 1x passes (A/B contrast)
2. NativeAdrenoMetalV2.mm: expands WindowServer transient BO pool from 16 MiB (4 MiB max BO)
   to 96 MiB (16 MiB max BO) to eliminate WindowServer transient BO thrashing, __bzero, and
   SMMU TLB invalidation churn on 3K/4K surfaces.
"""
import pathlib
import sys

ROOT = pathlib.Path(sys.argv[1]) if len(sys.argv) > 1 else pathlib.Path.home() / "x1e-native-metal" / "src"
EMITTER = ROOT / "cpp" / "pm4-a740" / "src" / "emitter.cpp"
OBJC_MM = ROOT / "objc" / "NativeAdrenoMetalV2" / "NativeAdrenoMetalV2.mm"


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


EMITTER_GUARD_OLD = """bool pre_vsc_fb_guard_disabled() {
    static const bool disabled = []() {
        const char *env = std::getenv("NM_DISABLE_PRE_VSC_FB_GUARD");
        return env && env[0] == '1';
    }();
    return disabled;
}"""

EMITTER_GUARD_NEW = """// X1E_WS_GMEM_LIVE_TOGGLE: 2-second cached runtime mode from /Library/GPUBundles/x1e_ws_gmem_mode
// 0 = baseline, 1 = keep FB-fetch in GMEM, 2 = keep ALL 1x & FB-fetch in GMEM, 3 = prefer SYSMEM 1x
uint32_t x1e_ws_gmem_live_mode() {
    static std::atomic<uint64_t> sLastNs{0ULL};
    static std::atomic<uint32_t> sMode{0u};
    struct timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    const uint64_t nowNs = static_cast<uint64_t>(ts.tv_sec) * 1000000000ULL + static_cast<uint64_t>(ts.tv_nsec);
    const uint64_t prev = sLastNs.load(std::memory_order_relaxed);
    if (prev == 0ULL || (nowNs - prev) >= 2000000000ULL) {
        sLastNs.store(nowNs, std::memory_order_relaxed);
        uint32_t m = 0u;
        if (FILE *fp = std::fopen("/Library/GPUBundles/x1e_ws_gmem_mode", "rb")) {
            int ch = std::fgetc(fp);
            std::fclose(fp);
            if (ch >= '0' && ch <= '4') m = static_cast<uint32_t>(ch - '0');
        }
        sMode.store(m, std::memory_order_relaxed);
    }
    return sMode.load(std::memory_order_relaxed);
}

bool pre_vsc_fb_guard_disabled() {
    const uint32_t m = x1e_ws_gmem_live_mode();
    if (m == 1u || m == 2u) return true;
    static const bool disabled = []() {
        const char *env = std::getenv("NM_DISABLE_PRE_VSC_FB_GUARD");
        return env && env[0] == '1';
    }();
    return disabled;
}"""

EMITTER_EARLY_OLD = """                        static const bool sPreferGmemTiled1xEarly = []() {
                            const char *e = getenv("NATIVE_METAL_PREFER_GMEM_1X");
                            return e && e[0] != '\\0' && e[0] != '0';
                        }();
                        static const bool sPreferSysmem1xA740 = []() {
                            const char *e = getenv("NATIVE_METAL_PREFER_SYSMEM_1X");
                            return e && e[0] != '\\0' && e[0] != '0';
                        }();"""

EMITTER_EARLY_NEW = """                        // X1E_WS_GMEM_LIVE_EARLY
                        static const bool sEnvPreferGmemEarly = []() {
                            const char *e = getenv("NATIVE_METAL_PREFER_GMEM_1X");
                            return e && e[0] != '\\0' && e[0] != '0';
                        }();
                        static const bool sEnvPreferSysmemEarly = []() {
                            const char *e = getenv("NATIVE_METAL_PREFER_SYSMEM_1X");
                            return e && e[0] != '\\0' && e[0] != '0';
                        }();
                        const uint32_t x1eLiveEarly = x1e_ws_gmem_live_mode();
                        const bool sPreferGmemTiled1xEarly = (x1eLiveEarly == 2u) || sEnvPreferGmemEarly;
                        const bool sPreferSysmem1xA740 = (x1eLiveEarly == 3u) || sEnvPreferSysmemEarly;
                        // X1E_WS_PURE_SYSMEM_MODE4: route all legal 1x passes (incl. scissored & FB-fetch)
                        // straight to SYSMEM + 3 MiB CCU, eliminating GMEM<->SYSMEM CCU mode flushes and
                        // GMEM scratch-IB CPU encoding overhead on multi-window 3K/4K Liquid Glass.
                        if (x1eLiveEarly == 4u &&
                            (rp.sample_count ? rp.sample_count : 1u) == 1u &&
                            !raster_order_feedback &&
                            can_fallback_to_sysmem(rp)) {
                            bool hasMemlessDs = rp.has_depth_stencil && (rp.depth_stencil.va == 0ULL);
                            if (!hasMemlessDs) {
                                rp.render_mode = NM_RENDER_MODE_SYSMEM;
                            }
                        }"""

EMITTER_LATE_OLD = """                        static const bool sPreferGmemTiled1x = []() {
                            const char *e = getenv("NATIVE_METAL_PREFER_GMEM_1X");
                            return e && e[0] != '\\0' && e[0] != '0';
                        }();"""

EMITTER_LATE_NEW = """                        // X1E_WS_GMEM_LIVE_LATE
                        static const bool sEnvPreferGmemLate = []() {
                            const char *e = getenv("NATIVE_METAL_PREFER_GMEM_1X");
                            return e && e[0] != '\\0' && e[0] != '0';
                        }();
                        const bool sPreferGmemTiled1x = (x1e_ws_gmem_live_mode() == 2u) || sEnvPreferGmemLate;"""

POOL_OLD = """static constexpr uint64_t kNMV2TransientPoolMaxBoBytes = 4ULL * 1024ULL * 1024ULL;
static constexpr NSUInteger kNMV2TransientPoolMaxCount = 256u;
static constexpr size_t kNMV2PendingSharedTransientMax = 64u;
static constexpr uint64_t kNMV2TransientPoolMaxTotalBytesWs = 16ULL * 1024ULL * 1024ULL;"""

POOL_NEW = """// X1E_WS_POOL_96M: 3K/4K Liquid Glass WindowServer surfaces exceed 4 MiB / 16 MiB pool caps.
static constexpr uint64_t kNMV2TransientPoolMaxBoBytes = 16ULL * 1024ULL * 1024ULL;
static constexpr NSUInteger kNMV2TransientPoolMaxCount = 256u;
static constexpr size_t kNMV2PendingSharedTransientMax = 64u;
static constexpr uint64_t kNMV2TransientPoolMaxTotalBytesWs = 96ULL * 1024ULL * 1024ULL;"""


def main() -> None:
    patch_file(
        EMITTER,
        [
            ("X1E_WS_GMEM_LIVE_TOGGLE", EMITTER_GUARD_OLD, EMITTER_GUARD_NEW),
            ("X1E_WS_GMEM_LIVE_EARLY", EMITTER_EARLY_OLD, EMITTER_EARLY_NEW),
            ("X1E_WS_GMEM_LIVE_LATE", EMITTER_LATE_OLD, EMITTER_LATE_NEW),
        ],
    )
    patch_file(
        OBJC_MM,
        [
            ("X1E_WS_POOL_96M", POOL_OLD, POOL_NEW),
        ],
    )
    print("OK: patch-ws-gmem-ab.py completed cleanly.")


if __name__ == "__main__":
    main()
