#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Restore `rp.sample_count = passSampleCount ? passSampleCount : 1u;` in
# NativeAdrenoMetalV2.mm renderCommandEncoderWithDescriptor: (accidentally
# dropped during an earlier render_height patch, breaking MSAA 2x/4x passes).

from pathlib import Path
import sys

ROOT = Path(sys.argv[1]) if len(sys.argv) > 1 else Path.home() / "x1e-native-metal/src"
TARGET_FILE = ROOT / "objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm"

text = TARGET_FILE.read_text()
marker = "rp.sample_count = passSampleCount ? passSampleCount : 1u;"
if marker in text:
    print("[skip] NativeAdrenoMetalV2.mm already has rp.sample_count assignment")
    raise SystemExit(0)

old = (
    "    rp.render_width = derivedWidth;\n"
    "    rp.render_height = derivedHeight;\n"
)
new = (
    "    rp.render_width = derivedWidth;\n"
    "    rp.render_height = derivedHeight;\n"
    "    rp.sample_count = passSampleCount ? passSampleCount : 1u;\n"
)

if text.count(old) != 1:
    raise SystemExit(f"[ERROR] expected 1 match for render_width/height, got {text.count(old)}")

TARGET_FILE.write_text(text.replace(old, new, 1))
print("[ok]   restored rp.sample_count in NativeAdrenoMetalV2.mm")
