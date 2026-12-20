#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""R3: clean CCU / blit cache at the end of every top-level IB1 segment.

Root cause (code review of NativeMetal pm4-a740 + X1EAdrenoCp ring, 2026-12-03):
- Every IB1 segment starts with CCU_INVALIDATE_COLOR/DEPTH + CACHE_INVALIDATE7
  (`IbWriter::open_segment` -> `ensure_a740_3d_static_init`).
- But a segment ends with only CP_WAIT_MEM_WRITES + WFI (`close_current_segment(true)`, on a
  split) or with nothing at all (`finish()` -> `close_current_segment(false)`).
- The kernel ring epilogue only does a UCHE CACHE_CLEAN timestamp, never a CCU clean.
- Out-of-pass A2D blits (BLIT_CLEAR_TEXTURE, BLIT_COPY_BUFFER_TO_TEXTURE / TEXTURE_TO_BUFFER,
  BLIT_COPY_TEXTURE) end with a bare CP_BLIT. Their writes stay in the CCU blit/resolve cache.
  If such a blit is the last command of a command buffer, the next segment (any process) starts
  with CCU_INVALIDATE_COLOR and the destination texture can keep stale / half-written content.
  Batch-builder hazard tracking only adds barriers inside one command buffer.

Fix (same as Turnip vkEndCommandBuffer, which always cleans CCU color/depth): when a top-level
IB1 segment is closed, emit CCU_CLEAN_COLOR + CCU_CLEAN_DEPTH + CCU_RESOLVE_CLEAN + CACHE_FLUSH7
+ CP_WAIT_MEM_WRITES + CP_WAIT_FOR_IDLE via `emit_a740_barrier(true, false, true)` (10 dwords),
and raise kPostBarrierReserveDwords 6 -> 16 so the split logic always leaves room for it.
IB2 scratch writers (`emit_ib1_preamble = false`) are unchanged.
"""
import sys
from pathlib import Path

MARK = "X1E R3 segment-end CCU clean"


def replace_once(path: Path, old: str, new: str) -> None:
    txt = path.read_text()
    if MARK in txt and new in txt:
        print(f"Already patched: {path}")
        return
    if txt.count(old) != 1:
        raise SystemExit(f"Target block not found exactly once in {path}")
    path.write_text(txt.replace(old, new, 1))
    print(f"Patched: {path}")


def patch(src_root: Path) -> None:
    pm4 = src_root / "cpp/pm4-a740"

    replace_once(
        pm4 / "include/pm4_a740/ib_writer.hpp",
        "    static constexpr uint32_t kPostBarrierReserveDwords = 6;\n",
        "    // X1E R3 segment-end CCU clean: 10 dwords (4 x CP_EVENT_WRITE7 + WAIT_MEM_WRITES + WFI) + margin.\n"
        "    static constexpr uint32_t kPostBarrierReserveDwords = 16;\n",
    )

    replace_once(
        pm4 / "src/ib_writer.cpp",
        "    if (!segment_open_ || batch_.segments.empty()) {\n"
        "        return NM_EMIT_OK;\n"
        "    }\n"
        "    if (emit_post_barrier && batch_.segments.back().word_count > 0) {\n",
        "    if (!segment_open_ || batch_.segments.empty()) {\n"
        "        return NM_EMIT_OK;\n"
        "    }\n"
        "    // X1E R3 segment-end CCU clean: the next IB1 segment (this or another process) starts with\n"
        "    // CCU_INVALIDATE_COLOR/DEPTH, and the kernel epilogue only cleans UCHE. Out-of-pass A2D\n"
        "    // blits leave their writes in the CCU blit cache, so always clean CCU color/depth/resolve +\n"
        "    // flush UCHE before leaving a top-level segment (Turnip vkEndCommandBuffer does the same).\n"
        "    if (limits_.emit_ib1_preamble && batch_.segments.back().word_count > 0) {\n"
        "        batch_.segments.back().flags |= NM_IB_SEG_HAS_POST_BARRIER;\n"
        "        NmEmitStatus st = emit_a740_barrier(true, false, true);\n"
        "        if (st != NM_EMIT_OK) return st;\n"
        "        segment_open_ = false;\n"
        "        return NM_EMIT_OK;\n"
        "    }\n"
        "    if (emit_post_barrier && batch_.segments.back().word_count > 0) {\n",
    )


if __name__ == "__main__":
    root = Path(sys.argv[1]) if len(sys.argv) > 1 else Path.home() / "x1e-native-metal/src"
    patch(root)
