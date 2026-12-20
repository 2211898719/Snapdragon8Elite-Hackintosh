#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Fix Sysmem framebuffer-fetch texture descriptor packing for single-layer TILE6_3 attachments.

Root cause (verified on Yoga Slim 7x macOS 27 WindowServer):
When a multi-tile framebuffer-fetch render pass (e.g. CoreAnimation backdrop blur / window
compositing) is demoted from GMEM to SYSMEM, `pack_fb_fetch_descriptors()` sets
`tp.depth_or_layers = 1u` (single-layer 2D/2D_MS) but copied `att.array_pitch_bytes`
(which holds unaligned `stride * height`, e.g. 5888 * 814 = 4792832 = 0x492200).
For `NM_LAYOUT_TILED_6_3`, `nm_a740_pack_texture_descriptor()` strictly rejects any
non-zero `array_pitch_bytes` not aligned to 4096 bytes (`NM_EMIT_ERR_INVALID_ALIGNMENT`),
causing `pack_fb_fetch_descriptors()` to return false and `emitter.cpp` to abort the
entire WindowServer MTLCommandBuffer with `NM_EMIT_ERR_UNSUPPORTED_FEATURE` (-12).

Fix: pass `tp.array_pitch_bytes = 0u` for single-layer SYSMEM FB-fetch descriptors
(matching the GMEM branch on line 91), letting `nm_a740_pack_texture_descriptor()`
compute the 4096-byte aligned layer pitch from `stride_bytes * height` / UBWC layout.
"""
import sys
from pathlib import Path


def patch(src_root: Path) -> None:
    emitter = src_root / "cpp/pm4-a740/src/emitter.cpp"
    txt = emitter.read_text()
    old = (
        "            tp.depth_or_layers = 1u;\n"
        "            tp.stride_bytes = att.stride_bytes;\n"
        "            tp.array_pitch_bytes = att.array_pitch_bytes;\n"
    )
    new = (
        "            tp.depth_or_layers = 1u;\n"
        "            tp.stride_bytes = att.stride_bytes;\n"
        "            tp.array_pitch_bytes = 0u; /* single-layer 2D/2D_MS: let descriptor packer align layer pitch to 4 KiB */\n"
    )
    if new in txt:
        print(f"Already patched: {emitter}")
        return
    if old not in txt:
        raise SystemExit(f"Target block not found in {emitter}")
    emitter.write_text(txt.replace(old, new, 1))
    print(f"Patched: {emitter}")


if __name__ == "__main__":
    root = Path(sys.argv[1]) if len(sys.argv) > 1 else Path.home() / "x1e-native-metal/src"
    patch(root)
