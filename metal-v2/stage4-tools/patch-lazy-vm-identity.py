#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""X1E patch for UniXNU/NativeMetal (MIT) objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm:
Avoid mach_vm_region_recurse in nm_v2_make_phys_range when iosurfaceId != 0 (fast path),
lazily resolving vmObjectId only on cross-category (IOSurface vs bytesNoCopy) overlap checks.
"""
import sys

path = sys.argv[1]
s = open(path).read()

MARK = "X1E: lazy vmObjectId query for IOSurface phys ranges"
if MARK in s:
    print("already patched:", path)
    sys.exit(0)

old1 = """    if (cpuBaseAddr != 0ULL && byteExtent > 0ULL) {
        (void)nm_v2_query_vm_object_identity(cpuBaseAddr, byteExtent, &pr.vmObjectId, &pr.vmObjectOffset);
    }"""

new1 = """    // """ + MARK + """
    static const BOOL forceVmQuery = (getenv("X1E_FORCE_VM_QUERY") != nullptr);
    if ((iosurfaceId == 0u || forceVmQuery) && cpuBaseAddr != 0ULL && byteExtent > 0ULL) {
        (void)nm_v2_query_vm_object_identity(cpuBaseAddr, byteExtent, &pr.vmObjectId, &pr.vmObjectOffset);
    }"""

assert s.count(old1) == 1, "anchor 1 not found exactly once"
s = s.replace(old1, new1, 1)

old2 = """    if (a.vmObjectId != 0ULL && b.vmObjectId != 0ULL) {
        if (a.vmObjectId == b.vmObjectId) {
            return nm_v2_u64_ranges_overlap(a.vmObjectOffset, a.byteExtent, b.vmObjectOffset, b.byteExtent);
        }
        return NO;
    }"""

new2 = """    uint64_t aVmObj = a.vmObjectId, aVmOff = a.vmObjectOffset;
    uint64_t bVmObj = b.vmObjectId, bVmOff = b.vmObjectOffset;
    if (aVmObj == 0ULL && a.iosurfaceId != 0u && bVmObj != 0ULL && a.cpuBaseAddr != 0ULL) {
        (void)nm_v2_query_vm_object_identity(a.cpuBaseAddr, a.byteExtent, &aVmObj, &aVmOff);
    }
    if (bVmObj == 0ULL && b.iosurfaceId != 0u && aVmObj != 0ULL && b.cpuBaseAddr != 0ULL) {
        (void)nm_v2_query_vm_object_identity(b.cpuBaseAddr, b.byteExtent, &bVmObj, &bVmOff);
    }
    if (aVmObj != 0ULL && bVmObj != 0ULL) {
        if (aVmObj == bVmObj) {
            return nm_v2_u64_ranges_overlap(aVmOff, a.byteExtent, bVmOff, b.byteExtent);
        }
        return NO;
    }"""

assert s.count(old2) == 1, "anchor 2 not found exactly once"
s = s.replace(old2, new2, 1)

open(path, "w").write(s)
print("patched:", path)
