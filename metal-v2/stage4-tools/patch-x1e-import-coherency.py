#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""X1E patch for UniXNU/NativeMetal (MIT) rust/backend-xnu-adreno/src/lib.rs:
X1E80100 Adreno X1-85 has bidirectional hardware IO-coherency (X1EAdrenoService maps
both owned and imported BOs as WB + InnerShareable). Skip redundant software
dc cvac / dc civac on imported IOSurfaces unless X1E_FORCE_IMPORT_CACHE_OP is set.
"""
import sys

path = sys.argv[1]
s = open(path).read()

MARK = "X1E: bidirectional IO-coherency on imported BOs"
if MARK in s:
    print("already patched:", path)
    sys.exit(0)

old1 = """                let is_compressed = metal_plan::is_compressed_format(req.pixel_format);
                let mut imp_flags = visibility_flags::REQUIRES_CPU_CLEAN_BEFORE_GPU
                    | visibility_flags::REQUIRES_CPU_INVALIDATE_AFTER_GPU
                    | visibility_flags::EXTERNAL_SHARED;
                if !is_compressed {
                    imp_flags |= visibility_flags::SCANOUT_COMPATIBLE;
                }"""

new1 = """                let is_compressed = metal_plan::is_compressed_format(req.pixel_format);
                // """ + MARK + """
                static FORCE_IMPORT_CACHE_OP: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
                let force_cache_op = *FORCE_IMPORT_CACHE_OP
                    .get_or_init(|| std::env::var_os("X1E_FORCE_IMPORT_CACHE_OP").is_some());
                let mut imp_flags = visibility_flags::EXTERNAL_SHARED;
                if !is_compressed {
                    imp_flags |= visibility_flags::SCANOUT_COMPATIBLE;
                }
                if !self.owned_is_coherent() || force_cache_op {
                    imp_flags |= visibility_flags::REQUIRES_CPU_CLEAN_BEFORE_GPU
                        | visibility_flags::REQUIRES_CPU_INVALIDATE_AFTER_GPU;
                }"""

assert s.count(old1) == 1, "anchor 1 not found exactly once"
s = s.replace(old1, new1, 1)

old2 = "        let writeback = u32::from(!is_imported && self.owned_is_coherent());"
new2 = """        static FORCE_IMPORT_NC: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
        let force_import_nc = *FORCE_IMPORT_NC
            .get_or_init(|| std::env::var_os("X1E_FORCE_IMPORT_CACHE_OP").is_some());
        let writeback = u32::from((!is_imported || !force_import_nc) && self.owned_is_coherent());"""

assert s.count(old2) == 1, "anchor 2 not found exactly once"
s = s.replace(old2, new2, 1)

open(path, "w").write(s)
print("patched:", path)
