#!/usr/bin/env python3
"""Patch NativeAdrenoMetalV2 on mac-builder:
1. air_to_nir.cpp: implement air.abs_diff.u.* and air.abs_diff.s.* intrinsics
   (fixes VideoProcessing TransitionDetectionSIMD / TransitionDetectionUnorm compile errors).
2. NativeAdrenoMetalV2.mm: in wrapAppleLibrary, skip _newLibraryFromMetallibNSData when
   XPC OpenCL returns a non-MTLB container, avoiding spurious nm_air_metallib_list_functions
   status=-3 error logs before per-function bitcodeData wrapping.
"""
import pathlib, shutil, sys

SRC = pathlib.Path(sys.argv[1]) if len(sys.argv) > 1 else pathlib.Path.home() / "x1e-native-metal/src"

# 1. Patch air_to_nir.cpp
air_cpp = SRC / "cpp/air-to-nir/src/air_to_nir.cpp"
bak_air = air_cpp.with_suffix(".cpp.bak-pre-absdiff")
if not bak_air.exists():
    shutil.copy2(air_cpp, bak_air)

txt = air_cpp.read_text()
anchor = """        if (starts_with(op, "air.abs.u.") && a0()) {
            out.ssa = a0(); return true;
        }"""
addition = anchor + """
        if (starts_with(op, "air.abs_diff.u.") && a0() && a1()) {
            out.ssa = nir_isub(&b_, nir_umax(&b_, a0(), a1()), nir_umin(&b_, a0(), a1()));
            return true;
        }
        if (starts_with(op, "air.abs_diff.s.") && a0() && a1()) {
            out.ssa = nir_isub(&b_, nir_imax(&b_, a0(), a1()), nir_imin(&b_, a0(), a1()));
            return true;
        }"""

if "air.abs_diff.u." in txt:
    print("air_to_nir.cpp already patched")
else:
    assert anchor in txt, "anchor not found in air_to_nir.cpp"
    air_cpp.write_text(txt.replace(anchor, addition, 1))
    print("Patched air_to_nir.cpp (+air.abs_diff.u/s)")

# 2. Patch NativeAdrenoMetalV2.mm
mm = SRC / "objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm"
bak_mm = mm.with_suffix(".mm.bak-pre-absdiff")
if not bak_mm.exists():
    shutil.copy2(mm, bak_mm)

mtxt = mm.read_text()
old_wrap = """    NSError *mtlbErr = nil;
    id<MTLLibrary> wrapped = [self _newLibraryFromMetallibNSData:mtlbData error:&mtlbErr];
    if ([wrapped isKindOfClass:[NMV2Library class]]) {
        ((NMV2Library *)wrapped)->_appleLibrary = mtlLib;
        return wrapped;
    }"""

new_wrap = """    NSError *mtlbErr = nil;
    // OpenCL XPC cl2Metal returns a non-MTLB binary container (magic 01 00 00 00); skip
    // _newLibraryFromMetallibNSData when no MTLB slice exists so we fall straight through to
    // per-function bitcodeData wrapping without logging a spurious nmv2-err.
    NSData *extractedMtlb = nm_v2_extract_air_mtlb_data(
        (const uint8_t *)mtlbData.bytes, mtlbData.length, mtlbData);
    const BOOL hasMtlbHeader =
        (extractedMtlb && extractedMtlb.length >= 4 &&
         memcmp(extractedMtlb.bytes, "MTLB", 4) == 0);
    if (hasMtlbHeader) {
        id<MTLLibrary> wrapped = [self _newLibraryFromMetallibNSData:extractedMtlb error:&mtlbErr];
        if ([wrapped isKindOfClass:[NMV2Library class]]) {
            ((NMV2Library *)wrapped)->_appleLibrary = mtlLib;
            return wrapped;
        }
    }"""

if "hasMtlbHeader" in mtxt:
    print("NativeAdrenoMetalV2.mm already patched")
else:
    assert old_wrap in mtxt, "wrapAppleLibrary anchor not found in NativeAdrenoMetalV2.mm"
    mm.write_text(mtxt.replace(old_wrap, new_wrap, 1))
    print("Patched NativeAdrenoMetalV2.mm (silent non-MTLB OpenCL fallback)")
