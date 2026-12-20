#!/usr/bin/env python3
"""
Wave B2: pm4-a740 SYSMEM X-ray profiler (/Library/GPUBundles/x1e_ws_prof)
+ Mesa-spec 1-WFI SYSMEM barriers (mode=7)
+ Enhanced lazy cross-pass SYSMEM flush (mode=8)

Default live mode remains 5 (proven 21/21 pixel_regression PASS).
Modes 7 & 8 are opt-in via /Library/GPUBundles/x1e_ws_gmem_mode (2s hot-toggle).
X-ray profiler has zero overhead when /Library/GPUBundles/x1e_ws_prof is absent.
"""
import os
import sys

SRC_ROOT = os.path.expanduser("~/x1e-native-metal/src")
EMITTER = os.path.join(SRC_ROOT, "cpp/pm4-a740/src/emitter.cpp")
IB_WRITER = os.path.join(SRC_ROOT, "cpp/pm4-a740/src/ib_writer.cpp")


def patch_ib_writer():
    with open(IB_WRITER, "r") as f:
        s = f.read()
    if "X1E_MODE7_ONE_WFI" in s:
        print("[ib_writer.cpp] already patched (X1E_MODE7_ONE_WFI)")
        return

    # 1) emit_a740_fb_fetch_barrier
    old_fbf = """    st = emit_pkt7(CP_WAIT_MEM_WRITES, nullptr, 0);
    if (st != NM_EMIT_OK) return st;
    st = emit_pkt7(CP_WAIT_FOR_IDLE, nullptr, 0);
    if (st != NM_EMIT_OK) return st;

    // X1E_SYSMEM_TURBO_FBF: in mode >= 5 keep CCU color lines hot (no CCU_INVALIDATE_COLOR).
    if (x1e_ws_gmem_live_mode() < 5u) {
        st = emit_ev(CCU_INVALIDATE_COLOR);
        if (st != NM_EMIT_OK) return st;
    }
    st = emit_ev(CACHE_INVALIDATE7);
    if (st != NM_EMIT_OK) return st;

    return emit_pkt7(CP_WAIT_FOR_IDLE, nullptr, 0);"""

    new_fbf = """    // X1E_MODE7_ONE_WFI: Mesa A7XX tu6_emit_flushes orders CP_EVENT_WRITE7 events in HW
    // and only requires a single trailing CP_WAIT_FOR_IDLE (no mid-barrier WMW+WFI).
    const uint32_t fbf_mode = x1e_ws_gmem_live_mode();
    if (fbf_mode < 7u) {
        st = emit_pkt7(CP_WAIT_MEM_WRITES, nullptr, 0);
        if (st != NM_EMIT_OK) return st;
        st = emit_pkt7(CP_WAIT_FOR_IDLE, nullptr, 0);
        if (st != NM_EMIT_OK) return st;
    }

    // X1E_SYSMEM_TURBO_FBF: in mode >= 5 keep CCU color lines hot (no CCU_INVALIDATE_COLOR).
    if (fbf_mode < 5u) {
        st = emit_ev(CCU_INVALIDATE_COLOR);
        if (st != NM_EMIT_OK) return st;
    }
    st = emit_ev(CACHE_INVALIDATE7);
    if (st != NM_EMIT_OK) return st;

    return emit_pkt7(CP_WAIT_FOR_IDLE, nullptr, 0);"""

    assert old_fbf in s, "old_fbf not found in ib_writer.cpp"
    s = s.replace(old_fbf, new_fbf, 1)

    # 2) emit_a740_sysmem_rb_to_tpl1_barrier
    old_rb = """    st = emit_pkt7(CP_WAIT_MEM_WRITES, nullptr, 0);
    if (st != NM_EMIT_OK) return st;
    st = emit_pkt7(CP_WAIT_FOR_IDLE, nullptr, 0);
    if (st != NM_EMIT_OK) return st;
    st = emit_ev(CACHE_INVALIDATE7);
    if (st != NM_EMIT_OK) return st;
    st = emit_pkt7(CP_WAIT_FOR_IDLE, nullptr, 0);
    if (st != NM_EMIT_OK) return st;"""

    new_rb = """    if (x1e_ws_gmem_live_mode() < 7u) {
        st = emit_pkt7(CP_WAIT_MEM_WRITES, nullptr, 0);
        if (st != NM_EMIT_OK) return st;
        st = emit_pkt7(CP_WAIT_FOR_IDLE, nullptr, 0);
        if (st != NM_EMIT_OK) return st;
    }
    st = emit_ev(CACHE_INVALIDATE7);
    if (st != NM_EMIT_OK) return st;
    st = emit_pkt7(CP_WAIT_FOR_IDLE, nullptr, 0);
    if (st != NM_EMIT_OK) return st;"""

    assert old_rb in s, "old_rb not found in ib_writer.cpp"
    s = s.replace(old_rb, new_rb, 1)

    # 3) emit_a740_sysmem_clear_barrier
    old_clr = """    st = emit_pkt7(CP_WAIT_MEM_WRITES, nullptr, 0);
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
    if (st != NM_EMIT_OK) return st;"""

    new_clr = """    if (x1e_ws_gmem_live_mode() < 7u) {
        st = emit_pkt7(CP_WAIT_MEM_WRITES, nullptr, 0);
        if (st != NM_EMIT_OK) return st;
        st = emit_pkt7(CP_WAIT_FOR_IDLE, nullptr, 0);
        if (st != NM_EMIT_OK) return st;
    }
    st = emit_ev(CCU_INVALIDATE_COLOR);
    if (st != NM_EMIT_OK) return st;
    if (clean_depth) {
        st = emit_ev(CCU_INVALIDATE_DEPTH);
        if (st != NM_EMIT_OK) return st;
    }
    st = emit_pkt7(CP_WAIT_FOR_IDLE, nullptr, 0);
    if (st != NM_EMIT_OK) return st;"""

    assert old_clr in s, "old_clr not found in ib_writer.cpp"
    s = s.replace(old_clr, new_clr, 1)

    with open(IB_WRITER, "w") as f:
        f.write(s)
    print("[ib_writer.cpp] patched OK (X1E_MODE7_ONE_WFI)")


def patch_emitter():
    with open(EMITTER, "r") as f:
        s = f.read()
    if "X1E_WS_XRAY_PROF" in s:
        print("[emitter.cpp] already patched (X1E_WS_XRAY_PROF)")
        return

    # 1) Include <os/log.h> on Apple
    old_inc = "#include <vector>\n"
    new_inc = """#include <vector>
#ifdef __APPLE__
#include <os/log.h>
#endif
"""
    assert old_inc in s, "old_inc not found"
    s = s.replace(old_inc, new_inc, 1)

    # 2) Extend mode check to 0..8 and poll /Library/GPUBundles/x1e_ws_prof once per 2s
    old_mode = """        uint32_t m = 5u; // Default to SYSMEM 1x turbo + lightweight barrier
        if (FILE *fp = std::fopen("/Library/GPUBundles/x1e_ws_gmem_mode", "rb")) {
            int ch = std::fgetc(fp);
            std::fclose(fp);
            if (ch >= '0' && ch <= '6') m = static_cast<uint32_t>(ch - '0'); // X1E_SYSMEM_TURBO_MODES
        }
        sMode.store(m, std::memory_order_relaxed);
    }
    return sMode.load(std::memory_order_relaxed);
}"""

    new_mode = """        uint32_t m = 5u; // Default to SYSMEM 1x turbo + lightweight barrier
        if (FILE *fp = std::fopen("/Library/GPUBundles/x1e_ws_gmem_mode", "rb")) {
            int ch = std::fgetc(fp);
            std::fclose(fp);
            if (ch >= '0' && ch <= '8') m = static_cast<uint32_t>(ch - '0'); // X1E_SYSMEM_TURBO_MODES
        }
        sMode.store(m, std::memory_order_relaxed);
        // X1E_WS_XRAY_PROF: one-shot gated profiler (zero overhead when file absent)
        if (FILE *pfp = std::fopen("/Library/GPUBundles/x1e_ws_prof", "rb")) {
            int tok = 0;
            if (std::fscanf(pfp, "%d", &tok) == 1 && tok > 0) {
                extern std::atomic<int> g_x1e_ws_prof_last_tok;
                extern std::atomic<int> g_x1e_ws_prof_rem;
                int prevTok = g_x1e_ws_prof_last_tok.load(std::memory_order_relaxed);
                if (tok != prevTok && g_x1e_ws_prof_last_tok.compare_exchange_strong(prevTok, tok)) {
                    g_x1e_ws_prof_rem.store(2, std::memory_order_relaxed);
                }
            }
            std::fclose(pfp);
        }
    }
    return sMode.load(std::memory_order_relaxed);
}
std::atomic<int> g_x1e_ws_prof_last_tok{0};
std::atomic<int> g_x1e_ws_prof_rem{0};"""

    assert old_mode in s, "old_mode not found"
    s = s.replace(old_mode, new_mode, 1)

    # 3) Add per-batch X-ray structs right after sysmem_dirty_ranges declaration
    old_lazy_state = """    bool cur_sysmem_pass_has_depth = false;
    bool cur_sysmem_pass_has_uav_write = false;"""

    new_lazy_state = """    bool cur_sysmem_pass_has_depth = false;
    bool cur_sysmem_pass_has_uav_write = false;
    // X1E_WS_XRAY_PROF per-batch telemetry (only populated when armed!)
    const bool x1e_prof_armed = (g_x1e_ws_prof_rem.load(std::memory_order_relaxed) > 0);
    struct X1eProfPass {
        uint16_t w, h;
        uint8_t fmt, lay, load_c, has_ds, ro, fbf, uav, lazy_ok, fl_why, rt_id;
        uint16_t draws;
    };
    std::vector<X1eProfPass> x1e_prof_passes;
    std::vector<uint64_t> x1e_prof_rts;
    uint32_t x1e_prof_fl_ovl = 0, x1e_prof_fl_clr = 0, x1e_prof_fl_ds = 0, x1e_prof_fl_np = 0;
    uint32_t x1e_prof_lazy_yes = 0, x1e_prof_no_uav = 0, x1e_prof_no_ds = 0, x1e_prof_no_48 = 0;
    uint32_t x1e_prof_fbf_b = 0, x1e_prof_oth_b = 0, x1e_prof_cs = 0, x1e_prof_blt = 0;
    if (x1e_prof_armed) {
        x1e_prof_passes.reserve(128);
        x1e_prof_rts.reserve(64);
    }"""

    assert old_lazy_state in s, "old_lazy_state not found"
    s = s.replace(old_lazy_state, new_lazy_state, 1)

    # 4) Track non-pass flushes
    old_np_flush = """        if (!writer.in_pass() && cmd.opcode != NM_CMD_BEGIN_PASS && cmd.opcode != NM_CMD_NOP &&
            (!sysmem_dirty_ranges.empty() || sysmem_dirty_has_depth)) {
            st = flush_sysmem_dirty(true);
            if (st != NM_EMIT_OK) return st;
        }"""

    new_np_flush = """        if (!writer.in_pass() && cmd.opcode != NM_CMD_BEGIN_PASS && cmd.opcode != NM_CMD_NOP &&
            (!sysmem_dirty_ranges.empty() || sysmem_dirty_has_depth)) {
            if (x1e_prof_armed) x1e_prof_fl_np++;
            st = flush_sysmem_dirty(true);
            if (st != NM_EMIT_OK) return st;
        }"""

    assert old_np_flush in s, "old_np_flush not found"
    s = s.replace(old_np_flush, new_np_flush, 1)

    # 5) Enhance mode 8 lazy check & record X-ray pass info at SYSMEM pass begin
    old_begin_chk = """                        bool need_lazy_flush = false;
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
                        }"""

    new_begin_chk = """                        const uint32_t x1eBegMode = x1e_ws_gmem_live_mode();
                        bool need_lazy_flush = false;
                        bool need_full_flush = false;
                        uint8_t fl_why = 0; // 1=clr, 2=ds/ro, 3=ovl_body, 4=ovl_beg, 5=unclosed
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
                                        fl_why = 1;
                                    }
                                }
                            }
                            if (rp.has_depth_stencil && rp.depth_stencil.va != 0ULL &&
                                rp.depth_stencil.load_action == NM_LOAD_ACTION_CLEAR && sysmem_dirty_has_depth) {
                                need_lazy_flush = true;
                                if (!fl_why) fl_why = 1;
                            }
                            const bool ds_blocks = (x1eBegMode >= 8u)
                                ? (rp.has_depth_stencil && sysmem_dirty_has_depth)
                                : rp.has_depth_stencil;
                            if (sys_fb_raster_order || need_msaa_gmem_clear_prepass || ds_blocks) {
                                need_lazy_flush = true;
                                if (!fl_why) fl_why = 2;
                            }
                        }
                        // 2. Scan pass body for UAV/timestamp writes and any texture/buffer read overlapping dirty ranges.
                        uint16_t prof_draws = 0u;
                        uint8_t prof_fbf = 0u;
                        if (s_end < hdr.command_count) {
                            for (uint32_t j = ci + 1u; j < s_end; ++j) {
                                const auto &ic = commands[j];
                                if (x1e_prof_armed) {
                                    if (ic.opcode == NM_CMD_DRAW_PRIMITIVES || ic.opcode == NM_CMD_DRAW_INDEXED_PRIMITIVES ||
                                        ic.opcode == NM_CMD_DRAW_PRIMITIVES_INDIRECT || ic.opcode == NM_CMD_DRAW_INDEXED_PRIMITIVES_INDIRECT) {
                                        prof_draws++;
                                    } else if (ic.opcode == NM_CMD_BARRIER) {
                                        if (ic.inline_args[0] == 1ULL) { prof_fbf++; x1e_prof_fbf_b++; }
                                        else { x1e_prof_oth_b++; }
                                    }
                                }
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
                                            fl_why = 3;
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
                                        fl_why = 4;
                                        break;
                                    }
                                }
                            }
                        } else {
                            need_full_flush = true;
                            fl_why = 5;
                        }
                        if (need_full_flush || need_lazy_flush) {
                            if (x1e_prof_armed) {
                                if (fl_why == 1) x1e_prof_fl_clr++;
                                else if (fl_why == 2) x1e_prof_fl_ds++;
                                else x1e_prof_fl_ovl++;
                            }
                            st = flush_sysmem_dirty(need_full_flush);
                            if (st != NM_EMIT_OK) return st;
                        }
                        if (x1e_prof_armed && x1e_prof_passes.size() < 120u) {
                            uint64_t rt0_va = (rp.color_count > 0u) ? rp.colors[0].va : 0ULL;
                            uint8_t rt_id = 0xFFu;
                            for (size_t ri = 0; ri < x1e_prof_rts.size(); ++ri) {
                                if (x1e_prof_rts[ri] == rt0_va) { rt_id = static_cast<uint8_t>(ri); break; }
                            }
                            if (rt_id == 0xFFu && x1e_prof_rts.size() < 250u) {
                                rt_id = static_cast<uint8_t>(x1e_prof_rts.size());
                                x1e_prof_rts.push_back(rt0_va);
                            }
                            X1eProfPass pp{};
                            pp.w = static_cast<uint16_t>(rp.render_width);
                            pp.h = static_cast<uint16_t>(rp.render_height);
                            pp.fmt = (rp.color_count > 0u) ? static_cast<uint8_t>(rp.colors[0].pixel_format) : 0u;
                            pp.lay = (rp.color_count > 0u) ? static_cast<uint8_t>(rp.colors[0].layout) : 0u;
                            pp.load_c = (rp.color_count > 0u) ? static_cast<uint8_t>(rp.colors[0].load_action) : 0u;
                            pp.has_ds = cur_sysmem_pass_has_depth ? 1u : 0u;
                            pp.ro = sys_fb_raster_order ? 1u : 0u;
                            pp.fbf = prof_fbf;
                            pp.uav = cur_sysmem_pass_has_uav_write ? 1u : 0u;
                            pp.fl_why = fl_why;
                            pp.rt_id = rt_id;
                            pp.draws = prof_draws;
                            x1e_prof_passes.push_back(pp);
                        }"""

    assert old_begin_chk in s, "old_begin_chk not found"
    s = s.replace(old_begin_chk, new_begin_chk, 1)

    # 6) Enhance END_PASS lazy logic (mode=6 original, mode=8 enhanced cap=256 + depth-capable)
    old_end = """                // X1E_SYSMEM_TURBO_END_CALL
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

    new_end = """                // X1E_SYSMEM_TURBO_END_CALL
                {
                    const uint32_t x1eEndMode = x1e_ws_gmem_live_mode();
                    const bool lazy_mode = (x1eEndMode == 6u || x1eEndMode >= 8u);
                    const size_t dirty_cap = (x1eEndMode >= 8u) ? 256u : 48u;
                    const bool depth_ok = (x1eEndMode >= 8u) ? true : !cur_sysmem_pass_has_depth;
                    const bool can_lazy = lazy_mode &&
                                          !cur_sysmem_pass_has_uav_write &&
                                          depth_ok &&
                                          cur_pass_oq.slots.empty() &&
                                          active_sysmem_resolve_mask == 0u &&
                                          !cur_sysmem_pass_ranges.empty() &&
                                          sysmem_dirty_ranges.size() < dirty_cap;
                    if (x1e_prof_armed) {
                        if (can_lazy) x1e_prof_lazy_yes++;
                        else if (lazy_mode) {
                            if (cur_sysmem_pass_has_uav_write) x1e_prof_no_uav++;
                            else if (!depth_ok) x1e_prof_no_ds++;
                            else if (sysmem_dirty_ranges.size() >= dirty_cap) x1e_prof_no_48++;
                        }
                        if (!x1e_prof_passes.empty()) x1e_prof_passes.back().lazy_ok = can_lazy ? 1u : 0u;
                    }
                    if (can_lazy) {
                        st = emit_sysmem_render_pass_end_ex(writer, false, true, false);
                        if (st == NM_EMIT_OK) {
                            for (const auto &pr : cur_sysmem_pass_ranges) {
                                sysmem_dirty_ranges.push_back(pr);
                            }
                            if (cur_sysmem_pass_has_depth) sysmem_dirty_has_depth = true;
                        }
                    } else if (x1eEndMode >= 5u && !cur_sysmem_pass_has_uav_write &&
                               cur_pass_oq.slots.empty() && active_sysmem_resolve_mask == 0u) {
                        st = emit_sysmem_render_pass_end_ex(writer, true, false, cur_sysmem_pass_has_depth);
                    } else {
                        st = emit_sysmem_render_pass_end(writer);
                    }
                }"""

    assert old_end in s, "old_end not found"
    s = s.replace(old_end, new_end, 1)

    # 7) Flush remaining lazy dirty ranges right before writer.finish(out) + emit X-ray PM4 histogram
    old_fin = """    st = ensure_sysmem_ccu_mode();
    if (st != NM_EMIT_OK) return st;
    st = writer.finish(out);
    if (st == NM_EMIT_OK) {"""

    new_fin = """    st = ensure_sysmem_ccu_mode();
    if (st != NM_EMIT_OK) return st;
    if (!sysmem_dirty_ranges.empty() || sysmem_dirty_has_depth) {
        st = flush_sysmem_dirty(true);
        if (st != NM_EMIT_OK) return st;
    }
    st = writer.finish(out);
    if (st == NM_EMIT_OK) {
#ifdef __APPLE__
        if (x1e_prof_armed && batch_sysmem_emitted >= 8ULL) {
            int rem = g_x1e_ws_prof_rem.fetch_sub(1, std::memory_order_relaxed);
            if (rem > 0) {
                uint32_t c_wfi = 0, c_wmw = 0, c_ccu_cl_c = 0, c_ccu_cl_d = 0, c_ccu_res = 0;
                uint32_t c_ccu_inv_c = 0, c_cache_inv = 0, c_cache_fl = 0, c_blit = 0, c_draw = 0, c_mkr = 0, c_sds = 0;
                for (const auto &seg : out.segments) {
                    uint32_t p = seg.word_offset;
                    const uint32_t end = seg.word_offset + seg.word_count;
                    while (p < end) {
                        const uint32_t hdrw = out.words[p];
                        const uint32_t ptype = hdrw >> 28u;
                        if (ptype == 7u) {
                            const uint32_t op = (hdrw >> 16u) & 0x7Fu;
                            const uint32_t cnt = hdrw & 0x7FFFu;
                            if (op == CP_WAIT_FOR_IDLE) c_wfi++;
                            else if (op == CP_WAIT_MEM_WRITES) c_wmw++;
                            else if (op == CP_BLIT) c_blit++;
                            else if (op == CP_DRAW_INDX_OFFSET || op == CP_DRAW_INDIRECT || op == CP_DRAW_INDX) c_draw++;
                            else if (op == CP_SET_MARKER) c_mkr++;
                            else if (op == CP_SET_DRAW_STATE) c_sds++;
                            else if (op == CP_EVENT_WRITE7 && cnt >= 1u && (p + 1u) < end) {
                                const uint32_t ev = out.words[p + 1u] & 0xFFu;
                                if (ev == CCU_CLEAN_COLOR) c_ccu_cl_c++;
                                else if (ev == CCU_CLEAN_DEPTH) c_ccu_cl_d++;
                                else if (ev == CCU_RESOLVE_CLEAN) c_ccu_res++;
                                else if (ev == CCU_INVALIDATE_COLOR) c_ccu_inv_c++;
                                else if (ev == CACHE_INVALIDATE7) c_cache_inv++;
                                else if (ev == CACHE_FLUSH7 || ev == CACHE_CLEAN) c_cache_fl++;
                            }
                            p += 1u + cnt;
                        } else if (ptype == 4u) {
                            const uint32_t cnt = hdrw & 0x7Fu;
                            p += 1u + cnt;
                        } else {
                            break;
                        }
                    }
                }
                uint32_t c_clr_p = 0, c_ds_p = 0, c_zero_d = 0, c_uav_p = 0;
                for (const auto &pp : x1e_prof_passes) {
                    if (pp.load_c == NM_LOAD_ACTION_CLEAR) c_clr_p++;
                    if (pp.has_ds) c_ds_p++;
                    if (pp.draws == 0) c_zero_d++;
                    if (pp.uav) c_uav_p++;
                }
                os_log(OS_LOG_DEFAULT,
                       "x1e-ws-xray HDR mode=%u cmds=%u segs=%zu words=%zu sys=%llu clrP=%u dsP=%u zeroD=%u uavP=%u rts=%zu "
                       "PM4: wfi=%u wmw=%u ccuClC=%u ccuClD=%u ccuRes=%u ccuInvC=%u ucheInv=%u ucheFl=%u blit=%u draw=%u mkr=%u sds=%u "
                       "LAZY: yes=%u noUav=%u noDs=%u noCap=%u flOvl=%u flClr=%u flDs=%u flNp=%u fbfB=%u othB=%u",
                       x1e_ws_gmem_live_mode(), hdr.command_count, out.segments.size(), out.words.size(),
                       (unsigned long long)batch_sysmem_emitted, c_clr_p, c_ds_p, c_zero_d, c_uav_p, x1e_prof_rts.size(),
                       c_wfi, c_wmw, c_ccu_cl_c, c_ccu_cl_d, c_ccu_res, c_ccu_inv_c, c_cache_inv, c_cache_fl, c_blit, c_draw, c_mkr, c_sds,
                       x1e_prof_lazy_yes, x1e_prof_no_uav, x1e_prof_no_ds, x1e_prof_no_48,
                       x1e_prof_fl_ovl, x1e_prof_fl_clr, x1e_prof_fl_ds, x1e_prof_fl_np, x1e_prof_fbf_b, x1e_prof_oth_b);
                char line[512];
                for (size_t idx = 0; idx < x1e_prof_passes.size(); idx += 6u) {
                    int off = std::snprintf(line, sizeof(line), "x1e-ws-xray P[%zu]:", idx);
                    for (size_t k = idx; k < x1e_prof_passes.size() && k < idx + 6u && off < (int)sizeof(line) - 64; ++k) {
                        const auto &pp = x1e_prof_passes[k];
                        off += std::snprintf(line + off, sizeof(line) - off,
                            " %ux%u(f%u/l%u/L%u/d%u/r%u/F%u/u%u/D%u/R%u/z%u/w%u)",
                            pp.w, pp.h, pp.fmt, pp.lay, pp.load_c, pp.has_ds, pp.ro,
                            pp.fbf, pp.uav, pp.draws, pp.rt_id, pp.lazy_ok, pp.fl_why);
                    }
                    os_log(OS_LOG_DEFAULT, "%{public}s", line);
                }
            }
        }
#endif"""

    assert old_fin in s, "old_fin not found"
    s = s.replace(old_fin, new_fin, 1)

    with open(EMITTER, "w") as f:
        f.write(s)
    print("[emitter.cpp] patched OK (X1E_WS_XRAY_PROF + modes 7/8)")


if __name__ == "__main__":
    patch_ib_writer()
    patch_emitter()
