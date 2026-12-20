#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Idempotent patch: invalidate pstate.last_pf_valid on NM_CMD_BIND_RENDER_PIPELINE.

emit_render_pipeline_state[_dynamic] writes SP_PS_INITIAL_TEX_LOAD_CNTL (sp_init_tex),
which clears hardware initial texture prefetch. Resetting last_pf_valid prevents
NM_CMD_SET_FS_PREFETCH from skipping re-emission after switching away to another PSO
and back to the original PSO within the same render pass.
"""

from pathlib import Path
import sys

TARGET = Path("src/cpp/pm4-a740/src/emitter.cpp")

OLD = """                // emit_render_pipeline_state[_dynamic] overwrites GRAS_SU_CNTL (cull/winding/poly-offset).
                pstate.last_dbias_valid = false;
                return NM_EMIT_OK;"""

NEW = """                // emit_render_pipeline_state[_dynamic] overwrites GRAS_SU_CNTL (cull/winding/poly-offset)
                // and SP_PS_INITIAL_TEX_LOAD_CNTL (sp_init_tex), so invalidate both dedup caches.
                pstate.last_dbias_valid = false;
                pstate.last_pf_valid = false;
                return NM_EMIT_OK;"""


def main() -> int:
    root = Path(sys.argv[1]) if len(sys.argv) > 1 else Path.cwd()
    path = root / TARGET
    src = path.read_text(encoding="utf-8")
    if NEW in src:
        print(f"ALREADY_APPLIED: {path}")
        return 0
    if OLD not in src:
        print(f"ERROR: anchor not found in {path}", file=sys.stderr)
        return 1
    out = src.replace(OLD, NEW, 1)
    path.write_text(out, encoding="utf-8")
    print(f"PATCHED_OK: {path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
