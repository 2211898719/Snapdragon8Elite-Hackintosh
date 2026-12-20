#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Idempotent patcher adding SYSMEM Turbo modes 5 & 6 to pm4-a740 on mac-builder.

Runtime modes in /Library/GPUBundles/x1e_ws_gmem_mode (2-second cached):
  0 = baseline
  1 = keep FB-fetch in GMEM
  2 = keep ALL 1x & FB-fetch in GMEM
  3 = prefer SYSMEM 1x
  4 = pure SYSMEM 1x (incl. scissored & FB-fetch)
  5 = mode 4 + static RB_CCU_CNTL caching (skip per-pass WFI) +
      lightweight RB->TPL1 end-pass barrier (no CACHE_FLUSH7 / no CCU_INVALIDATE) +
      lightweight FB-fetch & A2D clear barriers
  6 = mode 5 + cross-pass lazy SYSMEM CCU barrier (defer RB->TPL1 clean/invalidate
      until a subsequent pass actually reads/clears a dirty RT or a non-SYSMEM op runs)
"""
import pathlib
import sys

ROOT = pathlib.Path(sys.argv[1]) if len(sys.argv) > 1 else pathlib.Path.home() / "x1e-native-metal" / "src"
IB_HPP = ROOT / "cpp" / "pm4-a740" / "include" / "pm4_a740" / "ib_writer.hpp"
IB_CPP = ROOT / "cpp" / "pm4-a740" / "src" / "ib_writer.cpp"
SYS_CPP = ROOT / "cpp" / "pm4-a740" / "src" / "sysmem_3d.cpp"
EMIT_CPP = ROOT / "cpp" / "pm4-a740" / "src" / "emitter.cpp"


def patch_file(path: pathlib.Path, replacements: list[tuple[str, str, str]]) -> None:
    text = path.read_text(encoding="utf-8")
    changed = False
    for marker, old, new in replacements:
        if marker in text:
            print(f"[skip/idempotent] {path.name}: {marker}")
            continue
        if old not in text:
            raise RuntimeError(f"Pattern not found in {path} for {marker}")
        text = text.replace(old, new, 1)
        changed = True
        print(f"[patched] {path.name}: {marker}")
    if changed:
        path.write_text(text, encoding="utf-8")


# ---------------------------------------------------------------------------
# 1. ib_writer.hpp
# ---------------------------------------------------------------------------
HPP_BARRIER_OLD = """    // Emit A740 barrier sequence (CP_EVENT_WRITE7 + CP_WAIT_MEM_WRITES + CP_WAIT_FOR_IDLE).
    NmEmitStatus emit_a740_barrier(bool flush_writes, bool invalidate_reads, bool clean_ccu);"""

HPP_BARRIER_NEW = """    // Emit A740 barrier sequence (CP_EVENT_WRITE7 + CP_WAIT_MEM_WRITES + CP_WAIT_FOR_IDLE).
    NmEmitStatus emit_a740_barrier(bool flush_writes, bool invalidate_reads, bool clean_ccu);

    // X1E_SYSMEM_TURBO_DECL: lightweight SYSMEM RB->TPL1 barrier keeping 3 MiB CCU hot
    // (CCU_CLEAN_COLOR [+DEPTH/+RESOLVE] + WAIT_MEM_WRITES + WFI + CACHE_INVALIDATE7 + WFI).
    NmEmitStatus emit_a740_sysmem_rb_to_tpl1_barrier(bool clean_depth, bool clean_blit);
    // Lightweight SYSMEM A2D-clear -> 3D-RB barrier (no UCHE flush/invalidate).
    NmEmitStatus emit_a740_sysmem_clear_barrier(bool clean_depth);
    [[nodiscard]] bool sysmem_ccu_cntl_emitted() const { return sysmem_ccu_cntl_emitted_; }
    void set_sysmem_ccu_cntl_emitted(bool v) { sysmem_ccu_cntl_emitted_ = v; }"""

HPP_MEMBER_OLD = """    bool hw_3d_init_emitted_ = false;
    bool in_barrier_emit_ = false;"""

HPP_MEMBER_NEW = """    bool hw_3d_init_emitted_ = false;
    bool sysmem_ccu_cntl_emitted_ = false; // X1E_SYSMEM_TURBO_MEMBER
    bool in_barrier_emit_ = false;"""

HPP_END_OLD = """NmEmitStatus emit_sysmem_render_pass_end(IbWriter &writer);"""

HPP_END_NEW = """// X1E_SYSMEM_TURBO_API
uint32_t x1e_ws_gmem_live_mode();
NmEmitStatus emit_sysmem_render_pass_end(IbWriter &writer);
NmEmitStatus emit_sysmem_render_pass_end_ex(IbWriter &writer, bool lightweight, bool skip_barrier, bool clean_depth);"""

# ---------------------------------------------------------------------------
# 2. ib_writer.cpp
# ---------------------------------------------------------------------------
IB_OPEN_OLD = """    hw_3d_init_emitted_ = false;
    reset_barrier_state();"""

IB_OPEN_NEW = """    hw_3d_init_emitted_ = false;
    sysmem_ccu_cntl_emitted_ = false; // X1E_SYSMEM_TURBO_OPEN
    reset_barrier_state();"""

IB_INIT_OLD = """    hw_3d_init_emitted_ = true;
    return NM_EMIT_OK;
}"""

IB_INIT_NEW = """    hw_3d_init_emitted_ = true;
    sysmem_ccu_cntl_emitted_ = true; // X1E_SYSMEM_TURBO_INIT
    return NM_EMIT_OK;
}"""

IB_FBF_OLD = """    st = emit_ev(CCU_INVALIDATE_COLOR);
    if (st != NM_EMIT_OK) return st;
    st = emit_ev(CACHE_INVALIDATE7);
    if (st != NM_EMIT_OK) return st;

    return emit_pkt7(CP_WAIT_FOR_IDLE, nullptr, 0);
}"""

IB_FBF_NEW = """    // X1E_SYSMEM_TURBO_FBF: in mode >= 5 keep CCU color lines hot (no CCU_INVALIDATE_COLOR).
    if (x1e_ws_gmem_live_mode() < 5u) {
        st = emit_ev(CCU_INVALIDATE_COLOR);
        if (st != NM_EMIT_OK) return st;
    }
    st = emit_ev(CACHE_INVALIDATE7);
    if (st != NM_EMIT_OK) return st;

    return emit_pkt7(CP_WAIT_FOR_IDLE, nullptr, 0);
}

NmEmitStatus IbWriter::emit_a740_sysmem_rb_to_tpl1_barrier(bool clean_depth, bool clean_blit) {
    struct ScopedBarrierEmit {
        bool &flag;
        explicit ScopedBarrierEmit(bool &f) : flag(f) { flag = true; }
        ~ScopedBarrierEmit() { flag = false; }
    } scoped_guard(in_barrier_emit_);

    const auto emit_ev = [&](enum vgt_event_type ev) -> NmEmitStatus {
        const auto ev0 = CP_EVENT_WRITE7_0(
            .event = ev,
            .write_src = EV_WRITE_USER_32B,
            .write_dst = EV_DST_RAM,
        );
        const uint32_t w0 = static_cast<uint32_t>(ev0.value);
        return emit_pkt7(CP_EVENT_WRITE7, &w0, 1);
    };

    NmEmitStatus st = emit_ev(CCU_CLEAN_COLOR);
    if (st != NM_EMIT_OK) return st;
    if (clean_depth) {
        st = emit_ev(CCU_CLEAN_DEPTH);
        if (st != NM_EMIT_OK) return st;
    }
    if (clean_blit) {
        st = emit_ev(CCU_RESOLVE_CLEAN);
        if (st != NM_EMIT_OK) return st;
    }
    if (is_a750()) {
        st = emit_ev(CACHE_CLEAN);
        if (st != NM_EMIT_OK) return st;
    }
    st = emit_pkt7(CP_WAIT_MEM_WRITES, nullptr, 0);
    if (st != NM_EMIT_OK) return st;
    st = emit_pkt7(CP_WAIT_FOR_IDLE, nullptr, 0);
    if (st != NM_EMIT_OK) return st;
    st = emit_ev(CACHE_INVALIDATE7);
    if (st != NM_EMIT_OK) return st;
    st = emit_pkt7(CP_WAIT_FOR_IDLE, nullptr, 0);
    if (st != NM_EMIT_OK) return st;

    barrier_ccu_flushed_ = clean_depth;
    barrier_uche_flushed_ = false;
    barrier_ccu_invalidated_ = false;
    barrier_uche_invalidated_ = true;
    barrier_wfi_done_ = true;
    return NM_EMIT_OK;
}

NmEmitStatus IbWriter::emit_a740_sysmem_clear_barrier(bool clean_depth) {
    struct ScopedBarrierEmit {
        bool &flag;
        explicit ScopedBarrierEmit(bool &f) : flag(f) { flag = true; }
        ~ScopedBarrierEmit() { flag = false; }
    } scoped_guard(in_barrier_emit_);

    const auto emit_ev = [&](enum vgt_event_type ev) -> NmEmitStatus {
        const auto ev0 = CP_EVENT_WRITE7_0(
            .event = ev,
            .write_src = EV_WRITE_USER_32B,
            .write_dst = EV_DST_RAM,
        );
        const uint32_t w0 = static_cast<uint32_t>(ev0.value);
        return emit_pkt7(CP_EVENT_WRITE7, &w0, 1);
    };

    NmEmitStatus st = emit_ev(CCU_CLEAN_COLOR);
    if (st != NM_EMIT_OK) return st;
    if (clean_depth) {
        st = emit_ev(CCU_CLEAN_DEPTH);
        if (st != NM_EMIT_OK) return st;
    }
    st = emit_ev(CCU_RESOLVE_CLEAN);
    if (st != NM_EMIT_OK) return st;
    st = emit_pkt7(CP_WAIT_MEM_WRITES, nullptr, 0);
    if (st != NM_EMIT_OK) return st;
    st = emit_pkt7(CP_WAIT_FOR_IDLE, nullptr, 0);
    if (st != NM_EMIT_OK) return st;
    st = emit_ev(CCU_INVALIDATE_COLOR);
    if (st != NM_EMIT_OK) return st;
    if (clean_depth) {
        st = emit_ev(CCU_INVALIDATE_DEPTH);
        if (st != NM_EMIT_OK) return st;
    }
    st = emit_pkt7(CP_WAIT_FOR_IDLE, nullptr, 0);
    if (st != NM_EMIT_OK) return st;

    barrier_ccu_flushed_ = false;
    barrier_uche_flushed_ = false;
    barrier_ccu_invalidated_ = clean_depth;
    barrier_uche_invalidated_ = false;
    barrier_wfi_done_ = true;
    return NM_EMIT_OK;
}"""

# ---------------------------------------------------------------------------
# 3. sysmem_3d.cpp
# ---------------------------------------------------------------------------
SYS_CLEAR_OLD = """    if (emitted_clear) {
        if (emitted_ds_clear) {
            const auto ev_z = CP_EVENT_WRITE7_0(
                .event = CCU_CLEAN_DEPTH, .write_src = EV_WRITE_USER_32B, .write_dst = EV_DST_RAM);
            const uint32_t wz = static_cast<uint32_t>(ev_z.value);
            NmEmitStatus st = writer.emit_pkt7(CP_EVENT_WRITE7, &wz, 1);
            if (st != NM_EMIT_OK) return st;
        }
        NmEmitStatus st = writer.emit_a740_barrier(true, true, true);
        if (st != NM_EMIT_OK) return st;
    }

    // 2. Align Sysmem 3D pass begin 1:1 with Mesa Turnip tu6_sysmem_render_begin (tu_cmd_buffer.cc:3295-3326):
    //    Emit WFI + RB_CCU_CNTL, window/A2D scissor (PKT4), 5 window offsets (CRB), bin size &
    //    SYSMEM buffer/clear/CCU regs (PKT4) BEFORE CP_SET_MARKER(RM6_DIRECT_RENDER).
    const auto ccu_cntl = RB_CCU_CNTL(
        A7XX,
        .concurrent_resolve_mode = CONCURRENT_RESOLVE_MODE_2,
        .concurrent_unresolve_mode = CONCURRENT_UNRESOLVE_MODE_FULL,
    );
    // A7XX RB_CCU_CNTL (0x8e07) is a non-context static reg requiring WFI + PKT4, NEVER CRB
    // (Mesa tu_cmd_buffer.cc:2169-2189, golden sub1.txt:500, #214.1).
    NmEmitStatus st = writer.emit_pkt7(CP_WAIT_FOR_IDLE, nullptr, 0);
    if (st != NM_EMIT_OK) return st;
    st = writer.emit_reg32(ccu_cntl);
    if (st != NM_EMIT_OK) return st;"""

SYS_CLEAR_NEW = """    // X1E_SYSMEM_TURBO_BEGIN: lightweight clear sync & cached static RB_CCU_CNTL (mode >= 5)
    const uint32_t x1eTurboMode = x1e_ws_gmem_live_mode();
    if (emitted_clear) {
        if (x1eTurboMode >= 5u) {
            NmEmitStatus st_clr = writer.emit_a740_sysmem_clear_barrier(emitted_ds_clear);
            if (st_clr != NM_EMIT_OK) return st_clr;
        } else {
            if (emitted_ds_clear) {
                const auto ev_z = CP_EVENT_WRITE7_0(
                    .event = CCU_CLEAN_DEPTH, .write_src = EV_WRITE_USER_32B, .write_dst = EV_DST_RAM);
                const uint32_t wz = static_cast<uint32_t>(ev_z.value);
                NmEmitStatus st_z = writer.emit_pkt7(CP_EVENT_WRITE7, &wz, 1);
                if (st_z != NM_EMIT_OK) return st_z;
            }
            NmEmitStatus st_b = writer.emit_a740_barrier(true, true, true);
            if (st_b != NM_EMIT_OK) return st_b;
        }
    }

    // 2. Align Sysmem 3D pass begin 1:1 with Mesa Turnip tu6_sysmem_render_begin (tu_cmd_buffer.cc:3295-3326):
    //    Emit WFI + RB_CCU_CNTL only when not already configured on this IB1 segment.
    NmEmitStatus st = NM_EMIT_OK;
    if (x1eTurboMode < 5u || !writer.sysmem_ccu_cntl_emitted()) {
        const auto ccu_cntl = RB_CCU_CNTL(
            A7XX,
            .concurrent_resolve_mode = CONCURRENT_RESOLVE_MODE_2,
            .concurrent_unresolve_mode = CONCURRENT_UNRESOLVE_MODE_FULL,
        );
        st = writer.emit_pkt7(CP_WAIT_FOR_IDLE, nullptr, 0);
        if (st != NM_EMIT_OK) return st;
        st = writer.emit_reg32(ccu_cntl);
        if (st != NM_EMIT_OK) return st;
        writer.set_sysmem_ccu_cntl_emitted(true);
    }"""

SYS_END_OLD = """NmEmitStatus emit_sysmem_render_pass_end(IbWriter &writer) {
    // Full CCU color/depth + A7XX blit cache clean + A750 CACHE_CLEAN + WFI + UCHE/CCU invalidate
    // so Sysmem RT writes are 100% visible to subsequent TPL1/compute/A2D/CPU reads.
    // NEVER emit RM6_BIN_END_OF_DRAWS on Sysmem (HW-binning GMEM only)!
    NmEmitStatus st = writer.emit_a740_barrier(true, true, true);
    if (st != NM_EMIT_OK) return st;

    const uint32_t skip_ib2_off = 0u;
    st = writer.emit_pkt7(CP_SKIP_IB2_ENABLE_GLOBAL, &skip_ib2_off, 1);
    if (st != NM_EMIT_OK) return st;

    const uint32_t dis_ds[3] = {
        static_cast<uint32_t>(CP_SET_DRAW_STATE__0(0, .count = 0, .disable_all_groups = true, .group_id = 0).value),
        0u,
        0u,
    };
    return writer.emit_pkt7(CP_SET_DRAW_STATE, dis_ds, 3);
}"""

SYS_END_NEW = """// X1E_SYSMEM_TURBO_END
NmEmitStatus emit_sysmem_render_pass_end_ex(IbWriter &writer, bool lightweight, bool skip_barrier, bool clean_depth) {
    NmEmitStatus st = NM_EMIT_OK;
    if (!skip_barrier) {
        if (lightweight) {
            st = writer.emit_a740_sysmem_rb_to_tpl1_barrier(clean_depth, false);
        } else {
            st = writer.emit_a740_barrier(true, true, true);
        }
        if (st != NM_EMIT_OK) return st;
    }

    const uint32_t skip_ib2_off = 0u;
    st = writer.emit_pkt7(CP_SKIP_IB2_ENABLE_GLOBAL, &skip_ib2_off, 1);
    if (st != NM_EMIT_OK) return st;

    const uint32_t dis_ds[3] = {
        static_cast<uint32_t>(CP_SET_DRAW_STATE__0(0, .count = 0, .disable_all_groups = true, .group_id = 0).value),
        0u,
        0u,
    };
    return writer.emit_pkt7(CP_SET_DRAW_STATE, dis_ds, 3);
}

NmEmitStatus emit_sysmem_render_pass_end(IbWriter &writer) {
    return emit_sysmem_render_pass_end_ex(writer, false, false, true);
}"""

# ---------------------------------------------------------------------------
# 4. emitter.cpp
# ---------------------------------------------------------------------------
EMIT_MODE_OLD = """            if (ch >= '0' && ch <= '4') m = static_cast<uint32_t>(ch - '0');"""
EMIT_MODE_NEW = """            if (ch >= '0' && ch <= '6') m = static_cast<uint32_t>(ch - '0'); // X1E_SYSMEM_TURBO_MODES"""

EMIT_LIVE_OLD = """                        if (x1eLiveEarly == 4u &&"""
EMIT_LIVE_NEW = """                        if (x1eLiveEarly >= 4u && // X1E_SYSMEM_TURBO_ROUTE"""

# Expose x1e_ws_gmem_live_mode in nm::pm4 namespace (move out of anonymous namespace via wrapper)
EMIT_NS_OLD = """namespace nm::pm4 {
namespace {"""
EMIT_NS_NEW = """namespace nm::pm4 {
// X1E_SYSMEM_TURBO_NS_FWD
uint32_t x1e_ws_gmem_live_mode_impl();
uint32_t x1e_ws_gmem_live_mode() { return x1e_ws_gmem_live_mode_impl(); }

namespace {"""

EMIT_FN_OLD = """uint32_t x1e_ws_gmem_live_mode() {"""
EMIT_FN_NEW = """} // anonymous namespace
uint32_t x1e_ws_gmem_live_mode_impl() {"""

EMIT_FN_END_OLD = """    return sMode.load(std::memory_order_relaxed);
}

bool pre_vsc_fb_guard_disabled() {"""
EMIT_FN_END_NEW = """    return sMode.load(std::memory_order_relaxed);
}
namespace {

bool pre_vsc_fb_guard_disabled() {"""

EMIT_STATE_OLD = """    uint32_t active_sysmem_resolve_mask = 0u;
    NmRenderPassAttachmentDesc active_sysmem_src[8]{};
    NmRenderPassAttachmentDesc active_sysmem_dst[8]{};
    uint32_t active_sysmem_w = 0u;
    uint32_t active_sysmem_h = 0u;
    uint32_t active_sysmem_samples = 1u;"""

EMIT_STATE_NEW = """    uint32_t active_sysmem_resolve_mask = 0u;
    NmRenderPassAttachmentDesc active_sysmem_src[8]{};
    NmRenderPassAttachmentDesc active_sysmem_dst[8]{};
    uint32_t active_sysmem_w = 0u;
    uint32_t active_sysmem_h = 0u;
    uint32_t active_sysmem_samples = 1u;
    // X1E_SYSMEM_TURBO_LAZY_STATE: tracks unwritten/unflushed SYSMEM RB attachments across passes (mode 6)
    std::vector<std::pair<uint64_t, uint64_t>> sysmem_dirty_ranges;
    bool sysmem_dirty_has_depth = false;
    std::vector<std::pair<uint64_t, uint64_t>> cur_sysmem_pass_ranges;
    bool cur_sysmem_pass_has_depth = false;
    bool cur_sysmem_pass_has_uav_write = false;
    auto sysmem_ranges_overlap = [](uint64_t a0, uint64_t a1, const std::vector<std::pair<uint64_t, uint64_t>> &vec) -> bool {
        for (const auto &r : vec) {
            if (a0 < r.second && r.first < a1) return true;
        }
        return false;
    };
    auto flush_sysmem_dirty = [&](bool full_barrier) -> NmEmitStatus {
        if (sysmem_dirty_ranges.empty() && !sysmem_dirty_has_depth) {
            return NM_EMIT_OK;
        }
        NmEmitStatus fs = writer.ensure_budget(36, 0, 0, NM_IB_SEG_HAS_POST_BARRIER);
        if (fs != NM_EMIT_OK) return fs;
        if (full_barrier) {
            fs = writer.emit_a740_barrier(true, true, true);
        } else {
            fs = writer.emit_a740_sysmem_rb_to_tpl1_barrier(sysmem_dirty_has_depth, false);
        }
        if (fs != NM_EMIT_OK) return fs;
        sysmem_dirty_ranges.clear();
        sysmem_dirty_has_depth = false;
        return NM_EMIT_OK;
    };"""

EMIT_LOOP_OLD = """        if (gmem_ccu_active && cmd.opcode != NM_CMD_BEGIN_PASS) {
            st = ensure_sysmem_ccu_mode();
            if (st != NM_EMIT_OK) return st;
        }"""

EMIT_LOOP_NEW = """        if (gmem_ccu_active && cmd.opcode != NM_CMD_BEGIN_PASS) {
            st = ensure_sysmem_ccu_mode();
            if (st != NM_EMIT_OK) return st;
        }
        // X1E_SYSMEM_TURBO_NON_PASS_FLUSH: flush deferred SYSMEM CCU before any non-render-pass command.
        if (!writer.in_pass() && cmd.opcode != NM_CMD_BEGIN_PASS && cmd.opcode != NM_CMD_NOP &&
            (!sysmem_dirty_ranges.empty() || sysmem_dirty_has_depth)) {
            st = flush_sysmem_dirty(true);
            if (st != NM_EMIT_OK) return st;
        }"""

EMIT_GMEM_ENTER_OLD = """                    if (rp.render_mode == NM_RENDER_MODE_GMEM) {
                        const uint32_t end_ci = gmem_end_ci;"""

EMIT_GMEM_ENTER_NEW = """                    if (rp.render_mode == NM_RENDER_MODE_GMEM) {
                        // X1E_SYSMEM_TURBO_GMEM_FLUSH
                        if (!sysmem_dirty_ranges.empty() || sysmem_dirty_has_depth) {
                            st = flush_sysmem_dirty(true);
                            if (st != NM_EMIT_OK) return st;
                        }
                        const uint32_t end_ci = gmem_end_ci;"""

EMIT_SYS_ENTER_OLD = """                    st = emit_sysmem_render_pass_begin_mrt(writer, rp, resolve_colors, resolve_mask, sys_fb_raster_order);"""

EMIT_SYS_ENTER_NEW = """                    // X1E_SYSMEM_TURBO_PASS_TRACK: check dirty overlap before SYSMEM pass & record outputs
                    cur_sysmem_pass_ranges.clear();
                    cur_sysmem_pass_has_depth = rp.has_depth_stencil && (rp.depth_stencil.va != 0ULL);
                    cur_sysmem_pass_has_uav_write = false;
                    {
                        auto add_rp_range = [&](const NmRenderPassAttachmentDesc &att) {
                            if (att.va == 0ULL) return;
                            uint64_t sz = att.size_bytes;
                            if (sz == 0ULL) {
                                uint64_t est = static_cast<uint64_t>(att.stride_bytes) * static_cast<uint64_t>(att.height);
                                sz = est > 4096ULL ? est : 4096ULL;
                            }
                            uint64_t end = (UINT64_MAX - att.va < sz) ? UINT64_MAX : (att.va + sz);
                            cur_sysmem_pass_ranges.push_back({att.va, end});
                        };
                        for (uint32_t k = 0; k < rp.color_count; ++k) {
                            if (rp.colors[k].pixel_format != NM_FMT_NONE) add_rp_range(rp.colors[k]);
                        }
                        if (cur_sysmem_pass_has_depth) add_rp_range(rp.depth_stencil);

                        uint32_t s_end = hdr.command_count;
                        for (uint32_t j = ci + 1u; j < hdr.command_count; ++j) {
                            if (commands[j].opcode == NM_CMD_BEGIN_PASS) break;
                            if (commands[j].opcode == NM_CMD_END_PASS &&
                                static_cast<uint32_t>(commands[j].inline_args[0]) == pass_id) {
                                s_end = j;
                                break;
                            }
                        }
                        bool need_lazy_flush = false;
                        bool need_full_flush = false;
                        if (!sysmem_dirty_ranges.empty() || sysmem_dirty_has_depth) {
                            // 1. Check if this pass clears any dirty attachment via A2D clear (needs clean first).
                            for (uint32_t k = 0; k < rp.color_count; ++k) {
                                const auto &att = rp.colors[k];
                                if (att.pixel_format == NM_FMT_NONE || att.va == 0ULL) continue;
                                if (att.load_action == NM_LOAD_ACTION_CLEAR) {
                                    uint64_t sz = att.size_bytes ? att.size_bytes : 4096ULL;
                                    uint64_t end = (UINT64_MAX - att.va < sz) ? UINT64_MAX : (att.va + sz);
                                    if (sysmem_ranges_overlap(att.va, end, sysmem_dirty_ranges)) {
                                        need_lazy_flush = true;
                                    }
                                }
                            }
                            if (rp.has_depth_stencil && rp.depth_stencil.va != 0ULL &&
                                rp.depth_stencil.load_action == NM_LOAD_ACTION_CLEAR && sysmem_dirty_has_depth) {
                                need_lazy_flush = true;
                            }
                            if (sys_fb_raster_order || need_msaa_gmem_clear_prepass || rp.has_depth_stencil) {
                                need_lazy_flush = true;
                            }
                        }
                        // 2. Scan pass body for UAV/timestamp writes and any texture/buffer read overlapping dirty ranges.
                        if (s_end < hdr.command_count) {
                            for (uint32_t j = ci + 1u; j < s_end; ++j) {
                                const auto &ic = commands[j];
                                if (ic.opcode == NM_CMD_WRITE_TIMESTAMP) {
                                    cur_sysmem_pass_has_uav_write = true;
                                }
                                if (ic.opcode != NM_CMD_BIND_RENDER_PIPELINE) {
                                    for (const auto &rel : relocs_by_cmd[j]) {
                                        if ((rel.access_flags & 2u) != 0u) cur_sysmem_pass_has_uav_write = true;
                                    }
                                }
                                if (!need_lazy_flush && !sysmem_dirty_ranges.empty()) {
                                    for (uint32_t r = 0u; r < ic.resource_count; ++r) {
                                        const auto &rd = resources[ic.resource_start + r];
                                        if (rd.gpu_addr.va == 0ULL) continue;
                                        uint64_t sz = rd.gpu_addr.size_bytes ? rd.gpu_addr.size_bytes : 4096ULL;
                                        uint64_t end = (UINT64_MAX - rd.gpu_addr.va < sz) ? UINT64_MAX : (rd.gpu_addr.va + sz);
                                        if (sysmem_ranges_overlap(rd.gpu_addr.va, end, sysmem_dirty_ranges)) {
                                            need_lazy_flush = true;
                                            break;
                                        }
                                    }
                                }
                            }
                            // Also check non-RT resources attached directly on NM_CMD_BEGIN_PASS
                            if (!need_lazy_flush && !sysmem_dirty_ranges.empty()) {
                                for (uint32_t r = 0u; r < cmd.resource_count; ++r) {
                                    const auto &rd = resources[cmd.resource_start + r];
                                    if (rd.gpu_addr.va == 0ULL) continue;
                                    bool is_rt = false;
                                    for (const auto &pr : cur_sysmem_pass_ranges) {
                                        if (rd.gpu_addr.va == pr.first) { is_rt = true; break; }
                                    }
                                    if (is_rt) continue;
                                    uint64_t sz = rd.gpu_addr.size_bytes ? rd.gpu_addr.size_bytes : 4096ULL;
                                    uint64_t end = (UINT64_MAX - rd.gpu_addr.va < sz) ? UINT64_MAX : (rd.gpu_addr.va + sz);
                                    if (sysmem_ranges_overlap(rd.gpu_addr.va, end, sysmem_dirty_ranges)) {
                                        need_lazy_flush = true;
                                        break;
                                    }
                                }
                            }
                        } else {
                            need_full_flush = true;
                        }
                        if (need_full_flush || need_lazy_flush) {
                            st = flush_sysmem_dirty(need_full_flush);
                            if (st != NM_EMIT_OK) return st;
                        }
                    }
                    st = emit_sysmem_render_pass_begin_mrt(writer, rp, resolve_colors, resolve_mask, sys_fb_raster_order);"""

EMIT_SYS_END_OLD = """                st = emit_sysmem_render_pass_end(writer);"""

EMIT_SYS_END_NEW = """                // X1E_SYSMEM_TURBO_END_CALL
                {
                    const uint32_t x1eEndMode = x1e_ws_gmem_live_mode();
                    const bool can_lazy = (x1eEndMode == 6u) &&
                                          !cur_sysmem_pass_has_uav_write &&
                                          !cur_sysmem_pass_has_depth &&
                                          cur_pass_oq.slots.empty() &&
                                          active_sysmem_resolve_mask == 0u &&
                                          !cur_sysmem_pass_ranges.empty() &&
                                          sysmem_dirty_ranges.size() < 48u;
                    if (can_lazy) {
                        st = emit_sysmem_render_pass_end_ex(writer, false, true, false);
                        if (st == NM_EMIT_OK) {
                            for (const auto &pr : cur_sysmem_pass_ranges) {
                                sysmem_dirty_ranges.push_back(pr);
                            }
                        }
                    } else if (x1eEndMode >= 5u && !cur_sysmem_pass_has_uav_write &&
                               cur_pass_oq.slots.empty() && active_sysmem_resolve_mask == 0u) {
                        st = emit_sysmem_render_pass_end_ex(writer, true, false, cur_sysmem_pass_has_depth);
                    } else {
                        st = emit_sysmem_render_pass_end(writer);
                    }
                }"""


def main() -> None:
    patch_file(
        IB_HPP,
        [
            ("X1E_SYSMEM_TURBO_DECL", HPP_BARRIER_OLD, HPP_BARRIER_NEW),
            ("X1E_SYSMEM_TURBO_MEMBER", HPP_MEMBER_OLD, HPP_MEMBER_NEW),
            ("X1E_SYSMEM_TURBO_API", HPP_END_OLD, HPP_END_NEW),
        ],
    )
    patch_file(
        IB_CPP,
        [
            ("X1E_SYSMEM_TURBO_OPEN", IB_OPEN_OLD, IB_OPEN_NEW),
            ("X1E_SYSMEM_TURBO_INIT", IB_INIT_OLD, IB_INIT_NEW),
            ("X1E_SYSMEM_TURBO_FBF", IB_FBF_OLD, IB_FBF_NEW),
        ],
    )
    patch_file(
        SYS_CPP,
        [
            ("X1E_SYSMEM_TURBO_BEGIN", SYS_CLEAR_OLD, SYS_CLEAR_NEW),
            ("X1E_SYSMEM_TURBO_END", SYS_END_OLD, SYS_END_NEW),
        ],
    )
    patch_file(
        EMIT_CPP,
        [
            ("X1E_SYSMEM_TURBO_NS_FWD", EMIT_NS_OLD, EMIT_NS_NEW),
            ("x1e_ws_gmem_live_mode_impl()", EMIT_FN_OLD, EMIT_FN_NEW),
            ("namespace {\n\nbool pre_vsc_fb_guard_disabled()", EMIT_FN_END_OLD, EMIT_FN_END_NEW),
            ("X1E_SYSMEM_TURBO_MODES", EMIT_MODE_OLD, EMIT_MODE_NEW),
            ("X1E_SYSMEM_TURBO_ROUTE", EMIT_LIVE_OLD, EMIT_LIVE_NEW),
            ("X1E_SYSMEM_TURBO_LAZY_STATE", EMIT_STATE_OLD, EMIT_STATE_NEW),
            ("X1E_SYSMEM_TURBO_NON_PASS_FLUSH", EMIT_LOOP_OLD, EMIT_LOOP_NEW),
            ("X1E_SYSMEM_TURBO_GMEM_FLUSH", EMIT_GMEM_ENTER_OLD, EMIT_GMEM_ENTER_NEW),
            ("X1E_SYSMEM_TURBO_PASS_TRACK", EMIT_SYS_ENTER_OLD, EMIT_SYS_ENTER_NEW),
            ("X1E_SYSMEM_TURBO_END_CALL", EMIT_SYS_END_OLD, EMIT_SYS_END_NEW),
        ],
    )
    print("OK: patch-ws-sysmem-turbo.py completed cleanly.")


if __name__ == "__main__":
    main()
