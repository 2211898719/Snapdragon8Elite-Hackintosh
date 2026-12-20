#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Keep the compiled-shader (AIR -> ir3) disk cache across reboots.

Symptom (user, 4.28, 2026-12-04): after every boot the desktop wallpaper is black for a few seconds,
the first lock shows a black background for a few seconds, and the first launch of each Dock app
stalls for seconds; afterwards everything is smooth, also after lock / unlock.

Cause (target, measured): nm_v2_air_cache_dir() tries NSTemporaryDirectory() first, i.e.
DARWIN_USER_TEMP_DIR (/var/folders/../T/), which macOS empties at every boot (the cache dir there was
recreated at boot time). WindowServer's intended location /private/var/tmp/NativeAdrenoMetal.cache
does not exist on the physical-boot target, so it falls back to its own T/ as well. Every boot
therefore recompiles every shader, in WindowServer and in every app.

Fix: try DARWIN_USER_CACHE_DIR (/var/folders/../C/, kept across reboots) and the NSCachesDirectory
container first, the temp dir last. A cache miss only costs a compile, so this is safe; entries are
keyed by content (air-v3), so stale entries are never used for different shaders.
"""
import sys
from pathlib import Path

MARK = "X1E persistent AIR cache"

OLD = """        NSMutableArray<NSString *> *candidates = [NSMutableArray arrayWithCapacity:4];
        NSString *tmp = NSTemporaryDirectory();
        if (tmp && tmp.length > 0) {
            [candidates addObject:[tmp stringByAppendingPathComponent:@"NativeAdrenoMetalV2-air-cache"]];
        }
        char darwinCacheBuf[1024] = {0};"""

NEW = """        NSMutableArray<NSString *> *candidates = [NSMutableArray arrayWithCapacity:4];
        // X1E persistent AIR cache: temp dir (emptied at every boot) is tried last, see below.
        char darwinCacheBuf[1024] = {0};"""

OLD_TAIL = """        [candidates addObject:[NSString stringWithFormat:@"/var/tmp/NativeAdrenoMetalV2-air-cache-%u",
                                                         (unsigned)getuid()]];
"""

NEW_TAIL = """        [candidates addObject:[NSString stringWithFormat:@"/var/tmp/NativeAdrenoMetalV2-air-cache-%u",
                                                         (unsigned)getuid()]];
        NSString *tmp = NSTemporaryDirectory(); // X1E persistent AIR cache: last resort, lost at reboot
        if (tmp && tmp.length > 0) {
            [candidates addObject:[tmp stringByAppendingPathComponent:@"NativeAdrenoMetalV2-air-cache"]];
        }
"""


def patch(src_root: Path) -> None:
    mm = src_root / "objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm"
    txt = mm.read_text()
    if MARK in txt:
        print(f"Already patched: {mm}")
        return
    for old, new in ((OLD, NEW), (OLD_TAIL, NEW_TAIL)):
        if txt.count(old) != 1:
            raise SystemExit(f"Anchor not found exactly once in {mm}:\n{old}")
        txt = txt.replace(old, new, 1)
    mm.write_text(txt)
    print(f"Patched: {mm}")


if __name__ == "__main__":
    patch(Path(sys.argv[1] if len(sys.argv) > 1 else "."))
