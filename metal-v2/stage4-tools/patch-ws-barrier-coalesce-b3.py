#!/usr/bin/env python3
"""
Wave B3: Fix two X-ray-proven barrier bugs in pm4-a740:
1. In-pass NM_CMD_BARRIER bug (emitter.cpp:6056):
   `case NM_CMD_BARRIER:` did not check `if (writer.in_pass())`, so all 15 in-pass
   fb_fetch barriers per WindowServer frame bypassed `emit_a740_fb_fetch_barrier()`
   and fell through to full `emit_a740_barrier(true, true, true)` (wiping the 3 MiB
   CCU cache mid-pass + 15x CCU_CLEAN_DEPTH + 15x CACHE_FLUSH7 + 15x extra WFI/WMW!).
2. Out-of-pass render-to-render NM_CMD_BARRIER CCU-nuke & lazy-flush bug:
   - Right after END_PASS already ran `emit_a740_sysmem_rb_to_tpl1_barrier` (deliberately
     keeping 3 MiB CCU hot with `barrier_ccu_invalidated_ = false`), the next auto-hazard
     `NM_CMD_BARRIER` (27x/frame) saw `!barrier_ccu_invalidated_` and emitted
     `CCU_INVALIDATE_COLOR + CCU_INVALIDATE_DEPTH + WMW + WFI`!
   - And in mode=8 (lazy), those 27 auto-hazard `NM_CMD_BARRIER`s hit the non-pass flush
     check (`flNp=27`) and emitted full `emit_a740_barrier(true, true, true)`!
   Fix (mode >= 7):
   - Route `if (writer.in_pass())` in `case NM_CMD_BARRIER:` to `emit_render_pass_inner_cmd`.
   - For out-of-pass graphics-only auto-hazard `NM_CMD_BARRIER` (src in COLOR/DEPTH only,
     dst in VERTEX/FRAGMENT/COLOR/DEPTH/COMPUTE only, no BLIT/HOST):
       * RB->RB only: coherent in SYSMEM CCU (0 packets; keep sysmem_dirty_ranges intact
         so BEGIN_PASS catches any A2D clear overlap).
       * RB->TPL1/UCHE: use lightweight 1-WFI `emit_a740_sysmem_rb_to_tpl1_barrier`
         (coalesced to 0 packets when END_PASS already flushed CCU + invalidated UCHE!).
"""
import os

SRC_ROOT = os.path.expanduser("~/x1e-native-metal/src")
EMITTER = os.path.join(SRC_ROOT, "cpp/pm4-a740/src/emitter.cpp")
IB_WRITER = os.path.join(SRC_ROOT, "cpp/pm4-a740/src/ib_writer.cpp")
IB_HDR = os.path.join(SRC_ROOT, "cpp/pm4-a740/include/pm4_a740/ib_writer.hpp")


def patch_ib_hdr():
    with open(IB_HDR, "r") as f:
        s = f.read()
    if "barrier_rb_to_tpl1_satisfied" in s:
        print("[ib_writer.hpp] already patched")
        return
    old = "    [[nodiscard]] bool sysmem_ccu_cntl_emitted() const { return sysmem_ccu_cntl_emitted_; }"
    new = (
        "    [[nodiscard]] bool sysmem_ccu_cntl_emitted() const { return sysmem_ccu_cntl_emitted_; }\n"
        "    [[nodiscard]] bool barrier_rb_to_tpl1_satisfied() const { return barrier_ccu_flushed_ && barrier_uche_invalidated_ && barrier_wfi_done_; }"
    )
    assert old in s, "old not found in ib_writer.hpp"
    s = s.replace(old, new, 1)
    with open(IB_HDR, "w") as f:
        f.write(s)
    print("[ib_writer.hpp] patched OK")


def patch_ib_writer():
    with open(IB_WRITER, "r") as f:
        s = f.read()
    if "X1E_B3_COALESCE_RB2TPL1" in s:
        print("[ib_writer.cpp] already patched")
        return
    old = """NmEmitStatus IbWriter::emit_a740_sysmem_rb_to_tpl1_barrier(bool clean_depth, bool clean_blit) {
    struct ScopedBarrierEmit {"""
    new = """NmEmitStatus IbWriter::emit_a740_sysmem_rb_to_tpl1_barrier(bool clean_depth, bool clean_blit) {
    // X1E_B3_COALESCE_RB2TPL1: coalesce back-to-back RB->TPL1 barriers (e.g. END_PASS + auto-hazard)
    if (x1e_ws_gmem_live_mode() >= 7u && !clean_depth && !clean_blit &&
        barrier_ccu_flushed_ && barrier_uche_invalidated_ && barrier_wfi_done_) {
        return NM_EMIT_OK;
    }
    struct ScopedBarrierEmit {"""
    assert old in s, "old not found in ib_writer.cpp"
    s = s.replace(old, new, 1)
    with open(IB_WRITER, "w") as f:
        f.write(s)
    print("[ib_writer.cpp] patched OK")


def patch_emitter():
    with open(EMITTER, "r") as f:
        s = f.read()
    if "X1E_B3_INPASS_AND_R2T_BARRIER" in s:
        print("[emitter.cpp] already patched")
        return

    # 1) Do NOT force full flush_sysmem_dirty(true) on graphics-only out-of-pass NM_CMD_BARRIER in mode >= 8
    old_np = """        // X1E_SYSMEM_TURBO_NON_PASS_FLUSH: flush deferred SYSMEM CCU before any non-render-pass command.
        if (!writer.in_pass() && cmd.opcode != NM_CMD_BEGIN_PASS && cmd.opcode != NM_CMD_NOP &&
            (!sysmem_dirty_ranges.empty() || sysmem_dirty_has_depth)) {
            if (x1e_prof_armed) x1e_prof_fl_np++;
            st = flush_sysmem_dirty(true);
            if (st != NM_EMIT_OK) return st;
        }"""

    new_np = """        // X1E_SYSMEM_TURBO_NON_PASS_FLUSH: flush deferred SYSMEM CCU before any non-render-pass command,
        // EXCEPT graphics-only auto-hazard NM_CMD_BARRIER in mode >= 8 (handled precisely in case NM_CMD_BARRIER).
        {
            bool defer_gfx_barrier = false;
            if (cmd.opcode == NM_CMD_BARRIER && cmd.pass_id == 0u && x1e_ws_gmem_live_mode() >= 8u) {
                const uint64_t src_s = cmd.inline_args[0];
                const uint64_t dst_s = cmd.inline_args[1];
                constexpr uint64_t kRbSrc = static_cast<uint64_t>(NM_STAGE_COLOR_OUTPUT | NM_STAGE_DEPTH_STENCIL);
                constexpr uint64_t kGfxDst = static_cast<uint64_t>(
                    NM_STAGE_VERTEX | NM_STAGE_FRAGMENT | NM_STAGE_COLOR_OUTPUT | NM_STAGE_DEPTH_STENCIL | NM_STAGE_COMPUTE);
                if (src_s != 0ULL && dst_s != 0ULL && (src_s & ~kRbSrc) == 0ULL && (dst_s & ~kGfxDst) == 0ULL) {
                    defer_gfx_barrier = true;
                }
            }
            if (!writer.in_pass() && cmd.opcode != NM_CMD_BEGIN_PASS && cmd.opcode != NM_CMD_NOP &&
                !defer_gfx_barrier &&
                (!sysmem_dirty_ranges.empty() || sysmem_dirty_has_depth)) {
                if (x1e_prof_armed) x1e_prof_fl_np++;
                st = flush_sysmem_dirty(true);
                if (st != NM_EMIT_OK) return st;
            }
        }"""

    assert old_np in s, "old_np not found in emitter.cpp"
    s = s.replace(old_np, new_np, 1)

    # 2) Fix case NM_CMD_BARRIER: handle writer.in_pass() AND graphics-only out-of-pass barriers in mode >= 7
    old_bar = """            case NM_CMD_BARRIER: {
                const bool flush = (cmd.flags & NM_CMD_FLAG_REQUIRES_CACHE_FLUSH) != 0;
                const bool inv = (cmd.flags & NM_CMD_FLAG_REQUIRES_CACHE_INVALIDATE) != 0;
                // Auto hazard barriers strictly between TOP_OF_PIPE / COMPUTE / HOST never touch
                // CCU color/depth targets; keep clean_ccu for render/blit/explicit barriers.
                constexpr uint64_t kUcheOnlyStages =
                    static_cast<uint64_t>(NM_STAGE_TOP_OF_PIPE | NM_STAGE_COMPUTE | NM_STAGE_HOST);
                const bool uche_only_hazard =
                    (cmd.pass_id == 0u) &&
                    (cmd.inline_args[0] != 0ULL) && (cmd.inline_args[1] != 0ULL) &&
                    ((cmd.inline_args[0] & ~kUcheOnlyStages) == 0ULL) &&
                    ((cmd.inline_args[1] & ~kUcheOnlyStages) == 0ULL);
                const bool clean_ccu = (flush || inv) && !uche_only_hazard;
                st = writer.ensure_budget(32, 0, 0, NM_IB_SEG_HAS_POST_BARRIER);
                if (st != NM_EMIT_OK) return st;
                st = writer.emit_a740_barrier(flush, inv, clean_ccu);
                if (st != NM_EMIT_OK) return st;
                break;
            }"""

    new_bar = """            case NM_CMD_BARRIER: {
                // X1E_B3_INPASS_AND_R2T_BARRIER
                const uint32_t bMode = x1e_ws_gmem_live_mode();
                if (writer.in_pass()) {
                    if (bMode >= 7u) {
                        st = emit_render_pass_inner_cmd(writer, ci, false, cur_pass_state);
                        if (st != NM_EMIT_OK) return st;
                        break;
                    }
                }
                const bool flush = (cmd.flags & NM_CMD_FLAG_REQUIRES_CACHE_FLUSH) != 0;
                const bool inv = (cmd.flags & NM_CMD_FLAG_REQUIRES_CACHE_INVALIDATE) != 0;
                if (bMode >= 7u && !writer.in_pass() && cmd.pass_id == 0u) {
                    const uint64_t src_s = cmd.inline_args[0];
                    const uint64_t dst_s = cmd.inline_args[1];
                    constexpr uint64_t kRbSrc = static_cast<uint64_t>(NM_STAGE_COLOR_OUTPUT | NM_STAGE_DEPTH_STENCIL);
                    constexpr uint64_t kRbDst = static_cast<uint64_t>(NM_STAGE_COLOR_OUTPUT | NM_STAGE_DEPTH_STENCIL);
                    constexpr uint64_t kGfxDst = static_cast<uint64_t>(
                        NM_STAGE_VERTEX | NM_STAGE_FRAGMENT | NM_STAGE_COLOR_OUTPUT | NM_STAGE_DEPTH_STENCIL | NM_STAGE_COMPUTE);
                    if (src_s != 0ULL && dst_s != 0ULL && (src_s & ~kRbSrc) == 0ULL) {
                        if ((dst_s & ~kRbDst) == 0ULL) {
                            // Pure SYSMEM RB->RB dependency: coherent in on-chip CCU; BEGIN_PASS
                            // handles any subsequent A2D clear overlap via sysmem_dirty_ranges.
                            break;
                        }
                        if ((dst_s & ~kGfxDst) == 0ULL) {
                            // Pure SYSMEM RB -> TPL1/UCHE dependency: lightweight 1-WFI RB->TPL1
                            // barrier keeping 3 MiB CCU hot (0 CCU_INVALIDATE_COLOR, 0 CACHE_FLUSH7, 0 WMW).
                            const bool clean_d = ((src_s & NM_STAGE_DEPTH_STENCIL) != 0ULL) || sysmem_dirty_has_depth;
                            if (bMode >= 8u) {
                                if (!sysmem_dirty_ranges.empty() || sysmem_dirty_has_depth) {
                                    sysmem_dirty_has_depth = clean_d;
                                    st = flush_sysmem_dirty(false);
                                    if (st != NM_EMIT_OK) return st;
                                } else if (!writer.barrier_rb_to_tpl1_satisfied() || clean_d) {
                                    st = writer.ensure_budget(24, 0, 0, NM_IB_SEG_HAS_POST_BARRIER);
                                    if (st != NM_EMIT_OK) return st;
                                    st = writer.emit_a740_sysmem_rb_to_tpl1_barrier(clean_d, false);
                                    if (st != NM_EMIT_OK) return st;
                                }
                            } else {
                                if (!writer.barrier_rb_to_tpl1_satisfied() || clean_d) {
                                    st = writer.ensure_budget(24, 0, 0, NM_IB_SEG_HAS_POST_BARRIER);
                                    if (st != NM_EMIT_OK) return st;
                                    st = writer.emit_a740_sysmem_rb_to_tpl1_barrier(clean_d, false);
                                    if (st != NM_EMIT_OK) return st;
                                }
                            }
                            break;
                        }
                    }
                }
                // Auto hazard barriers strictly between TOP_OF_PIPE / COMPUTE / HOST never touch
                // CCU color/depth targets; keep clean_ccu for render/blit/explicit barriers.
                constexpr uint64_t kUcheOnlyStages =
                    static_cast<uint64_t>(NM_STAGE_TOP_OF_PIPE | NM_STAGE_COMPUTE | NM_STAGE_HOST);
                const bool uche_only_hazard =
                    (cmd.pass_id == 0u) &&
                    (cmd.inline_args[0] != 0ULL) && (cmd.inline_args[1] != 0ULL) &&
                    ((cmd.inline_args[0] & ~kUcheOnlyStages) == 0ULL) &&
                    ((cmd.inline_args[1] & ~kUcheOnlyStages) == 0ULL);
                const bool clean_ccu = (flush || inv) && !uche_only_hazard;
                st = writer.ensure_budget(32, 0, 0, NM_IB_SEG_HAS_POST_BARRIER);
                if (st != NM_EMIT_OK) return st;
                st = writer.emit_a740_barrier(flush, inv, clean_ccu);
                if (st != NM_EMIT_OK) return st;
                break;
            }"""

    assert old_bar in s, "old_bar not found in emitter.cpp"
    s = s.replace(old_bar, new_bar, 1)

    with open(EMITTER, "w") as f:
        f.write(s)
    print("[emitter.cpp] patched OK (X1E_B3_INPASS_AND_R2T_BARRIER)")


if __name__ == "__main__":
    patch_ib_hdr()
    patch_ib_writer()
    patch_emitter()
