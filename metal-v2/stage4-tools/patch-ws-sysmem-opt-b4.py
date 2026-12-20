#!/usr/bin/env python3
"""
Wave B4: Further cut T_gpu + T_cpu on multi-window macOS 27 Liquid Glass (Safari + Maps):
1. ib_writer.cpp (mode >= 8):
   - emit_a740_fb_fetch_barrier(): skip redundant CCU_RESOLVE_CLEAN on pure 3D RB->TPL1
     FB-fetch barriers (93x/frame on Safari+Maps).
   - emit_a740_barrier(): follow Mesa tu6_emit_flushes single trailing WFI (no mid-barrier
     CP_WAIT_MEM_WRITES + CP_WAIT_FOR_IDLE -> cuts remaining 67 WMW + 67 WFI).
2. emitter.cpp (mode >= 8):
   - Accept mode '0'..'9' in x1e_ws_gmem_live_mode_impl().
   - In-pass fb_fetch_only barrier: skip when pstate.draw_idx == 0 && barrier_rb_to_tpl1_satisfied().
3. sysmem_3d.cpp + ib_writer.hpp (mode >= 8 / mode == 9):
   - Track sysmem_mrt_dirty_mask_ on IbWriter so unused MRT slots 1..7 aren't zeroed 128x/frame
     (eliminates ~16,000 dead PM4 dwords / 64 KB per frame on Safari+Maps).
   - In opt-in mode == 9 ONLY: test GRAS_SC_CNTL.single_prim_mode = NO_FLUSH (since explicit
     per-draw emit_a740_fb_fetch_barrier already synchronizes FB-fetch draws) for clean A/B.
"""
import os

SRC_ROOT = os.path.expanduser("~/x1e-native-metal/src")
EMITTER = os.path.join(SRC_ROOT, "cpp/pm4-a740/src/emitter.cpp")
IB_WRITER = os.path.join(SRC_ROOT, "cpp/pm4-a740/src/ib_writer.cpp")
IB_HDR = os.path.join(SRC_ROOT, "cpp/pm4-a740/include/pm4_a740/ib_writer.hpp")
SYSMEM = os.path.join(SRC_ROOT, "cpp/pm4-a740/src/sysmem_3d.cpp")


def patch_ib_hdr():
    with open(IB_HDR, "r") as f:
        s = f.read()
    if "sysmem_mrt_dirty_mask_" in s:
        print("[ib_writer.hpp] already patched (B4)")
        return
    old1 = "    void set_sysmem_ccu_cntl_emitted(bool v) { sysmem_ccu_cntl_emitted_ = v; }"
    new1 = (
        "    void set_sysmem_ccu_cntl_emitted(bool v) { sysmem_ccu_cntl_emitted_ = v; if (!v) sysmem_mrt_dirty_mask_ = 0xFFu; }\n"
        "    [[nodiscard]] uint8_t sysmem_mrt_dirty_mask() const { return sysmem_mrt_dirty_mask_; }\n"
        "    void set_sysmem_mrt_dirty_mask(uint8_t m) { sysmem_mrt_dirty_mask_ = m; }"
    )
    assert old1 in s, "old1 not found in ib_writer.hpp"
    s = s.replace(old1, new1, 1)

    old2 = "    bool sysmem_ccu_cntl_emitted_ = false; // X1E_SYSMEM_TURBO_MEMBER"
    new2 = (
        "    bool sysmem_ccu_cntl_emitted_ = false; // X1E_SYSMEM_TURBO_MEMBER\n"
        "    uint8_t sysmem_mrt_dirty_mask_ = 0xFFu; // X1E_B4_MRT_DIRTY_MASK"
    )
    assert old2 in s, "old2 not found in ib_writer.hpp"
    s = s.replace(old2, new2, 1)
    with open(IB_HDR, "w") as f:
        f.write(s)
    print("[ib_writer.hpp] patched OK (B4)")


def patch_ib_writer():
    with open(IB_WRITER, "r") as f:
        s = f.read()
    if "X1E_B4_ONE_WFI_FULL_BARRIER" in s:
        print("[ib_writer.cpp] already patched (B4)")
        return

    # 1) Reset sysmem_mrt_dirty_mask_ on open_segment
    old_open = "    sysmem_ccu_cntl_emitted_ = false; // X1E_SYSMEM_TURBO_OPEN"
    new_open = (
        "    sysmem_ccu_cntl_emitted_ = false; // X1E_SYSMEM_TURBO_OPEN\n"
        "    sysmem_mrt_dirty_mask_ = 0xFFu;"
    )
    assert old_open in s, "old_open not found"
    s = s.replace(old_open, new_open, 1)

    # 2) Mesa 1-WFI in emit_a740_barrier when mode >= 8 and need_inv is true
    old_bar = """    // Phase 2: Wait for cleans/flushes to land in RAM before any invalidation (fixes PERF-7).
    const bool need_inv = want_ccu_inv || want_uche_inv;
    if (did_clean) {
        NmEmitStatus st = emit_pkt7(CP_WAIT_MEM_WRITES, nullptr, 0);
        if (st != NM_EMIT_OK) return st;
        st = emit_pkt7(CP_WAIT_FOR_IDLE, nullptr, 0);
        if (st != NM_EMIT_OK) return st;
        if (want_ccu_clean) barrier_ccu_flushed_ = true;
        if (want_uche_clean) barrier_uche_flushed_ = true;
        // Fresh clean superseded any older invalidations prior to this clean.
        barrier_ccu_invalidated_ = false;
        barrier_uche_invalidated_ = false;
        barrier_wfi_done_ = true;
    }

    // Phase 3: Invalidate CCU & UCHE strictly AFTER CP_WAIT_MEM_WRITES + WFI.
    if (need_inv) {
        if (want_ccu_inv) {
            NmEmitStatus st = emit_ev(CCU_INVALIDATE_COLOR);
            if (st != NM_EMIT_OK) return st;
            st = emit_ev(CCU_INVALIDATE_DEPTH);
            if (st != NM_EMIT_OK) return st;
        }
        if (want_uche_inv) {
            NmEmitStatus st = emit_ev(CACHE_INVALIDATE7);
            if (st != NM_EMIT_OK) return st;
        }
        if (!did_clean) {
            NmEmitStatus st = emit_pkt7(CP_WAIT_MEM_WRITES, nullptr, 0);
            if (st != NM_EMIT_OK) return st;
        }
        NmEmitStatus st = emit_pkt7(CP_WAIT_FOR_IDLE, nullptr, 0);"""

    new_bar = """    // X1E_B4_ONE_WFI_FULL_BARRIER: In mode >= 8 follow Mesa tu6_emit_flushes (single trailing WFI).
    const bool b4_one_wfi = (x1e_ws_gmem_live_mode() >= 8u);
    const bool need_inv = want_ccu_inv || want_uche_inv;
    if (did_clean) {
        if (!b4_one_wfi || !need_inv) {
            NmEmitStatus st = emit_pkt7(CP_WAIT_MEM_WRITES, nullptr, 0);
            if (st != NM_EMIT_OK) return st;
            st = emit_pkt7(CP_WAIT_FOR_IDLE, nullptr, 0);
            if (st != NM_EMIT_OK) return st;
        }
        if (want_ccu_clean) barrier_ccu_flushed_ = true;
        if (want_uche_clean) barrier_uche_flushed_ = true;
        // Fresh clean superseded any older invalidations prior to this clean.
        barrier_ccu_invalidated_ = false;
        barrier_uche_invalidated_ = false;
        barrier_wfi_done_ = !need_inv;
    }

    // Phase 3: Invalidate CCU & UCHE (ordered after Phase 1 events in A7XX HW).
    if (need_inv) {
        if (want_ccu_inv) {
            NmEmitStatus st = emit_ev(CCU_INVALIDATE_COLOR);
            if (st != NM_EMIT_OK) return st;
            st = emit_ev(CCU_INVALIDATE_DEPTH);
            if (st != NM_EMIT_OK) return st;
        }
        if (want_uche_inv) {
            NmEmitStatus st = emit_ev(CACHE_INVALIDATE7);
            if (st != NM_EMIT_OK) return st;
        }
        if (!did_clean && !b4_one_wfi) {
            NmEmitStatus st = emit_pkt7(CP_WAIT_MEM_WRITES, nullptr, 0);
            if (st != NM_EMIT_OK) return st;
        }
        NmEmitStatus st = emit_pkt7(CP_WAIT_FOR_IDLE, nullptr, 0);"""

    assert old_bar in s, "old_bar not found in ib_writer.cpp"
    s = s.replace(old_bar, new_bar, 1)

    # 3) Skip redundant CCU_RESOLVE_CLEAN in emit_a740_fb_fetch_barrier when mode >= 8
    old_fbf = """    NmEmitStatus st = emit_ev(CCU_CLEAN_COLOR);
    if (st != NM_EMIT_OK) return st;
    st = emit_ev(CCU_RESOLVE_CLEAN);
    if (st != NM_EMIT_OK) return st;"""

    new_fbf = """    const uint32_t fbf_m = x1e_ws_gmem_live_mode();
    NmEmitStatus st = emit_ev(CCU_CLEAN_COLOR);
    if (st != NM_EMIT_OK) return st;
    if (fbf_m < 8u) {
        st = emit_ev(CCU_RESOLVE_CLEAN);
        if (st != NM_EMIT_OK) return st;
    }"""

    assert old_fbf in s, "old_fbf not found in ib_writer.cpp"
    s = s.replace(old_fbf, new_fbf, 1)

    with open(IB_WRITER, "w") as f:
        f.write(s)
    print("[ib_writer.cpp] patched OK (B4)")


def patch_emitter():
    with open(EMITTER, "r") as f:
        s = f.read()
    if "X1E_B4_SKIP_DRAW0_FBF" in s:
        print("[emitter.cpp] already patched (B4)")
        return

    # 1) Extend mode check to '0'..'9'
    old_m = "if (ch >= '0' && ch <= '8') m = static_cast<uint32_t>(ch - '0'); // X1E_SYSMEM_TURBO_MODES"
    new_m = "if (ch >= '0' && ch <= '9') m = static_cast<uint32_t>(ch - '0'); // X1E_SYSMEM_TURBO_MODES"
    assert old_m in s, "old_m not found in emitter.cpp"
    s = s.replace(old_m, new_m, 1)

    # 2) Skip draw #0 fb_fetch barrier if RB->TPL1 is already satisfied
    old_in = """                    if (fb_fetch_only) {
                        rs = dst_writer.ensure_budget(32, 0, 0, NM_IB_SEG_HAS_POST_BARRIER);
                        if (rs != NM_EMIT_OK) return rs;
                        return dst_writer.emit_a740_fb_fetch_barrier();
                    }"""
    new_in = """                    if (fb_fetch_only) {
                        // X1E_B4_SKIP_DRAW0_FBF: if no draw in this pass has written RB yet and
                        // prior RB writes are already visible to TPL1, skip redundant FB-fetch barrier.
                        if (x1e_ws_gmem_live_mode() >= 8u && pstate.draw_idx == 0u &&
                            dst_writer.barrier_rb_to_tpl1_satisfied()) {
                            return NM_EMIT_OK;
                        }
                        rs = dst_writer.ensure_budget(32, 0, 0, NM_IB_SEG_HAS_POST_BARRIER);
                        if (rs != NM_EMIT_OK) return rs;
                        return dst_writer.emit_a740_fb_fetch_barrier();
                    }"""
    assert old_in in s, "old_in not found in emitter.cpp"
    s = s.replace(old_in, new_in, 1)

    with open(EMITTER, "w") as f:
        f.write(s)
    print("[emitter.cpp] patched OK (B4)")


def patch_sysmem():
    with open(SYSMEM, "r") as f:
        s = f.read()
    if "X1E_B4_MRT_SKIP" in s:
        print("[sysmem_3d.cpp] already patched (B4)")
        return

    # 1) Opt-in mode 9 NO_FLUSH A/B for raster_order_feedback
    old_ro = ".single_prim_mode = raster_order_feedback ? FLUSH_PER_OVERLAP_AND_OVERWRITE : NO_FLUSH,"
    new_ro = ".single_prim_mode = (raster_order_feedback && x1eTurboMode < 9u) ? FLUSH_PER_OVERLAP_AND_OVERWRITE : NO_FLUSH,"
    assert old_ro in s, "old_ro not found in sysmem_3d.cpp"
    s = s.replace(old_ro, new_ro, 1)

    # 2) Skip zeroing unused MRT 1..7 when already zeroed in this IB1 segment (mode >= 8)
    old_mrt = """        } else {
            const auto info = RB_MRT_BUF_INFO(A7XX, i, .dword = 0u);
            const auto pitch = A6XX_RB_MRT_PITCH(i, .dword = 0u);
            const auto apitch = A6XX_RB_MRT_ARRAY_PITCH(i, .dword = 0u);
            const auto base = pack_A6XX_RB_MRT_BASE(i, {.qword = 0u});
            const auto gmem = A6XX_RB_MRT_BASE_GMEM(i, .dword = 0u);
            const auto cflag_addr = pack_A6XX_RB_COLOR_FLAG_BUFFER_ADDR(i, {.qword = 0u});
            const auto cflag_pitch = A6XX_RB_COLOR_FLAG_BUFFER_PITCH(i, .dword = 0u);
            bunch.push_back({info.reg, static_cast<uint32_t>(info.value)});
            bunch.push_back({pitch.reg, 0u});
            bunch.push_back({apitch.reg, 0u});
            bunch.push_back({base.reg, 0u});
            bunch.push_back({base.reg + 1, 0u});
            bunch.push_back({gmem.reg, static_cast<uint32_t>(gmem.value)});
            bunch.push_back({cflag_addr.reg, 0u});
            bunch.push_back({cflag_addr.reg + 1, 0u});
            bunch.push_back({cflag_pitch.reg, 0u});
        }
    }"""

    new_mrt = """        } else if (x1eTurboMode < 8u || (writer.sysmem_mrt_dirty_mask() & (1u << i)) != 0u) {
            // X1E_B4_MRT_SKIP: only zero unused MRT slots that were non-zero in a previous pass.
            const auto info = RB_MRT_BUF_INFO(A7XX, i, .dword = 0u);
            const auto pitch = A6XX_RB_MRT_PITCH(i, .dword = 0u);
            const auto apitch = A6XX_RB_MRT_ARRAY_PITCH(i, .dword = 0u);
            const auto base = pack_A6XX_RB_MRT_BASE(i, {.qword = 0u});
            const auto gmem = A6XX_RB_MRT_BASE_GMEM(i, .dword = 0u);
            const auto cflag_addr = pack_A6XX_RB_COLOR_FLAG_BUFFER_ADDR(i, {.qword = 0u});
            const auto cflag_pitch = A6XX_RB_COLOR_FLAG_BUFFER_PITCH(i, .dword = 0u);
            bunch.push_back({info.reg, static_cast<uint32_t>(info.value)});
            bunch.push_back({pitch.reg, 0u});
            bunch.push_back({apitch.reg, 0u});
            bunch.push_back({base.reg, 0u});
            bunch.push_back({base.reg + 1, 0u});
            bunch.push_back({gmem.reg, static_cast<uint32_t>(gmem.value)});
            bunch.push_back({cflag_addr.reg, 0u});
            bunch.push_back({cflag_addr.reg + 1, 0u});
            bunch.push_back({cflag_pitch.reg, 0u});
        }
    }
    if (x1eTurboMode >= 8u) {
        uint8_t active_mrt_mask = 0u;
        for (uint32_t i = 0; i < pl.color_count && i < 8u; ++i) {
            if (pl.colors[i].pixel_format != NM_FMT_NONE) active_mrt_mask |= static_cast<uint8_t>(1u << i);
        }
        writer.set_sysmem_mrt_dirty_mask(active_mrt_mask);
    }"""

    assert old_mrt in s, "old_mrt not found in sysmem_3d.cpp"
    s = s.replace(old_mrt, new_mrt, 1)

    with open(SYSMEM, "w") as f:
        f.write(s)
    print("[sysmem_3d.cpp] patched OK (B4)")


if __name__ == "__main__":
    patch_ib_hdr()
    patch_ib_writer()
    patch_emitter()
    patch_sysmem()
