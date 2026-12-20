#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
# X1E patch for UniXNU/NativeMetal (MIT) objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm:
# view '&BGA' (Apple lossless-compressed BGRA) IOSurfaces as linear BGRA with pitch = plane bpr / 16.
# Run on mac-builder: python3 patch-bga-linear.py ~/x1e-native-metal/src/objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm
import sys

path = sys.argv[1]
s = open(path).read()
MARK = "X1E: '&BGA' (Apple lossless-compressed BGRA)"
if MARK in s:   # v1 required the plane's bytes per element to be 4; WebKit's surfaces report 1: drop v1, apply v2
    start = s.index("    // " + MARK)
    end = s.index("    uint64_t nextPlaneRel = (uint64_t)allocSize;", start)
    s = s[:start] + s[end:]
old = """    uint64_t nextPlaneRel = (uint64_t)allocSize;
    uint64_t p1NextPlaneRel = (uint64_t)allocSize;"""
assert s.count(old) == 1, "anchor not found exactly once"
new = """    // X1E: '&BGA' (Apple lossless-compressed BGRA) describes AGX's tiled layout: plane 0's bytes-per-row covers one 16-line
    // tile row (16 x the 16-pixel-aligned width x 4) plus a header at the end. No AGX here: every reader and writer of these
    // surfaces is this driver, so view them as linear BGRA with pitch = bpr / 16 (always within the allocation). CPU readers of
    // '&BGA' surfaces must use the same pitch (X1EGopDisplay). Measured on WebKit's GPU process (2026-12-03): 446x367 bpr 28672,
    // 484x128 bpr 31744, 512x367 bpr 32768.
    // The surface reports 1 byte per element (its compressed accounting), so the 4 bytes come from the BGRA8 view asked for.
    if (surfFourCC == 0x26424741u /* '&BGA' */ && planeCount == 1 && plane == 0 && bpr >= 16u && (bpr % 16u) == 0u &&
        (rawMtlFmt == (uint64_t)MTLPixelFormatBGRA8Unorm || rawMtlFmt == (uint64_t)MTLPixelFormatBGRA8Unorm_sRGB)) {
        const size_t pw = IOSurfaceGetWidth(iosurface);
        const size_t linear = bpr / 16u;
        const uint64_t planeRel0 = (planeBase && surfBase && (uintptr_t)planeBase >= (uintptr_t)surfBase)
            ? (uint64_t)((uintptr_t)planeBase - (uintptr_t)surfBase) : UINT64_MAX;
        if (pw > 0 && linear >= pw * 4u && linear < ((pw + 15u) & ~(size_t)15u) * 4u + 64u && planeRel0 < (uint64_t)allocSize &&
            (uint64_t)linear * (uint64_t)planeHeight <= (uint64_t)allocSize - planeRel0) {
            bpr = linear;
        }
    }
""" + old
open(path, "w").write(s.replace(old, new))
print("patched (v2)")
