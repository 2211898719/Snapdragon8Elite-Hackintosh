#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""
patch-trackA-rt-pass-opt.py — 轨道 A：重合成小 RT pass 合并与临时全屏 RT 压缩补丁脚本

运行在 mac-builder 的 ~/x1e-native-metal/src 上（幂等应用，基于 .bak-pre-trackA 干净应用）。
通过 2 秒热切位掩码 /Library/GPUBundles/x1e_ws_trackA_flags 控制全部优化项，支持零重启单变量 A/B 与秒级回退：
  bit 0 (0x01) T1: 精准脏位屏障（消除 dsP=0 / uavP=0 的冗余 CCU_CLEAN_DEPTH / CACHE_FLUSH7 / 重复 flNp 刷盘）
  bit 1 (0x02) T2: 3D RB Clear Draw 替代 SYSMEM 颜色 A2D Clear（消除数十次 RM6_BLIT2DSCALE + CCU_INVALIDATE_COLOR + WFI）
  bit 2 (0x04) T3: 同 RT 相邻 Pass 合并 + 跨小 RT 轻量级 SYSMEM 状态热切换
  bit 3 (0x08) T4: 临时全屏 RT 池化扩容（WindowServer OwnedTexPool 48MiB 单张 / 160MiB 总量 / 128 槽，覆盖 2944x1840 RGBA16F）
  bit 4 (0x10) T5: 额外保留位（用于后续增量测试）
默认初始值由 DEFAULT_TRACKA_FLAGS 指定（A/B 阶段先设为 0x0，验收后再固化为实测最优值）。
"""

import os
import shutil
import sys

SRC = os.path.expanduser("~/x1e-native-metal/src")
DEFAULT_FLAGS = int(os.environ.get("TRACKA_DEFAULT_FLAGS", "0"), 0)

FILES = [
    "cpp/pm4-a740/include/pm4_a740/ib_writer.hpp",
    "cpp/pm4-a740/src/ib_writer.cpp",
    "cpp/pm4-a740/src/sysmem_3d.cpp",
    "cpp/pm4-a740/src/emitter.cpp",
    "objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm",
]


def restore_from_backup():
    for rel in FILES:
        p = os.path.join(SRC, rel)
        bak = p + ".bak-pre-trackA"
        if not os.path.exists(bak):
            raise FileNotFoundError(f"Missing backup {bak}")
        shutil.copy2(bak, p)


def patch_one(rel: str, replacements: list[tuple[str, str]]):
    p = os.path.join(SRC, rel)
    with open(p, "r", encoding="utf-8") as f:
        text = f.read()
    for idx, (old, new) in enumerate(replacements):
        cnt = text.count(old)
        if cnt != 1:
            raise RuntimeError(f"[{rel}] hunk #{idx} matched {cnt} times (expected 1):\n{old[:200]}")
        text = text.replace(old, new, 1)
    with open(p, "w", encoding="utf-8") as f:
        f.write(text)
    print(f"  patched {rel} ({len(replacements)} hunks)")


def main():
    print(f"==> Restoring from .bak-pre-trackA and applying Track A patch (default flags=0x{DEFAULT_FLAGS:x})...")
    restore_from_backup()

    # ------------------------------------------------------------------
    # 1. ib_writer.hpp: add dirty-domain & fast-chain tracking + extern trackA flags
    # ------------------------------------------------------------------
    patch_one(
        "cpp/pm4-a740/include/pm4_a740/ib_writer.hpp",
        [
            (
                "namespace nm::pm4 {\n",
                "extern \"C\" uint32_t x1e_ws_trackA_flags(void);\n\nnamespace nm::pm4 {\n",
            ),
            (
                "    [[nodiscard]] uint8_t sysmem_mrt_dirty_mask() const { return sysmem_mrt_dirty_mask_; }\n"
                "    void set_sysmem_mrt_dirty_mask(uint8_t m) { sysmem_mrt_dirty_mask_ = m; }\n",
                "    [[nodiscard]] uint8_t sysmem_mrt_dirty_mask() const { return sysmem_mrt_dirty_mask_; }\n"
                "    void set_sysmem_mrt_dirty_mask(uint8_t m) { sysmem_mrt_dirty_mask_ = m; }\n"
                "    // X1E_TRACKA_STATE: fine-grained dirty domains & lightweight SYSMEM chain state\n"
                "    void mark_ccu_depth_dirty() { dirty_ccu_depth_ = true; }\n"
                "    void mark_uche_write_dirty() { dirty_uche_writes_ = true; }\n"
                "    void mark_blit_dirty() { dirty_blit_ = true; }\n"
                "    [[nodiscard]] bool dirty_ccu_depth() const { return dirty_ccu_depth_; }\n"
                "    [[nodiscard]] bool dirty_uche_writes() const { return dirty_uche_writes_; }\n"
                "    [[nodiscard]] bool dirty_blit() const { return dirty_blit_; }\n"
                "    [[nodiscard]] bool sysmem_fast_chain() const { return sysmem_fast_chain_; }\n"
                "    void set_sysmem_fast_chain(bool v, uint32_t gras_sc_val = 0u) {\n"
                "        sysmem_fast_chain_ = v;\n"
                "        if (v) sysmem_fast_gras_sc_ = gras_sc_val;\n"
                "    }\n"
                "    [[nodiscard]] uint32_t sysmem_fast_gras_sc() const { return sysmem_fast_gras_sc_; }\n"
                "    void invalidate_sysmem_fast_chain() { sysmem_fast_chain_ = false; }\n"
                "    // Force active pass ID swap when coalescing adjacent identical-RT passes\n"
                "    void coalesce_pass_id(uint32_t new_pass_id) { active_pass_id_ = new_pass_id; }\n",
            ),
            (
                "    uint8_t sysmem_mrt_dirty_mask_ = 0xFFu; // X1E_B4_MRT_DIRTY_MASK\n",
                "    uint8_t sysmem_mrt_dirty_mask_ = 0xFFu; // X1E_B4_MRT_DIRTY_MASK\n"
                "    bool dirty_ccu_depth_ = false;\n"
                "    bool dirty_uche_writes_ = false;\n"
                "    bool dirty_blit_ = false;\n"
                "    bool sysmem_fast_chain_ = false;\n"
                "    uint32_t sysmem_fast_gras_sc_ = 0u;\n",
            ),
        ],
    )

    # ------------------------------------------------------------------
    # 2. ib_writer.cpp: precise dirty-domain barrier, reset fast chain
    # ------------------------------------------------------------------
    patch_one(
        "cpp/pm4-a740/src/ib_writer.cpp",
        [
            (
                "    sysmem_ccu_cntl_emitted_ = false; // X1E_SYSMEM_TURBO_OPEN\n"
                "    sysmem_mrt_dirty_mask_ = 0xFFu;\n",
                "    sysmem_ccu_cntl_emitted_ = false; // X1E_SYSMEM_TURBO_OPEN\n"
                "    sysmem_mrt_dirty_mask_ = 0xFFu;\n"
                "    dirty_ccu_depth_ = false;\n"
                "    dirty_uche_writes_ = false;\n"
                "    dirty_blit_ = false;\n"
                "    sysmem_fast_chain_ = false;\n"
                "    sysmem_fast_gras_sc_ = 0u;\n",
            ),
            (
                "    if (want_ccu_clean) {\n"
                "        NmEmitStatus st = emit_ev(CCU_CLEAN_COLOR);\n"
                "        if (st != NM_EMIT_OK) return st;\n"
                "        // Also flush depth CCU so UBWC/Sysmem Depth32F writes land before TPL1/A2D reads (#225).\n"
                "        st = emit_ev(CCU_CLEAN_DEPTH);\n"
                "        if (st != NM_EMIT_OK) return st;\n"
                "        // On A7XX, clean blit/resolve cache (FD_CCU_CLEAN_BLIT_CACHE) so A2D clear/copy/resolve\n"
                "        // writes are visible via UCHE/TPL1.\n"
                "        st = emit_ev(CCU_RESOLVE_CLEAN);\n"
                "        if (st != NM_EMIT_OK) return st;\n"
                "    }\n"
                "    if (want_uche_clean) {\n"
                "        if (!want_ccu_clean) {\n"
                "            NmEmitStatus st = emit_ev(CCU_RESOLVE_CLEAN);\n"
                "            if (st != NM_EMIT_OK) return st;\n"
                "        }\n"
                "        if (is_a750()) {\n"
                "            // Adreno 750 ubwc_coherency_quirk (Mesa tu_cmd_buffer.cc:10298):\n"
                "            // emit CACHE_CLEAN before WFI + CACHE_INVALIDATE7.\n"
                "            NmEmitStatus st = emit_ev(CACHE_CLEAN);\n"
                "            if (st != NM_EMIT_OK) return st;\n"
                "        } else {\n"
                "            NmEmitStatus st = emit_ev(CACHE_FLUSH7);\n"
                "            if (st != NM_EMIT_OK) return st;\n"
                "        }\n"
                "    }\n",
                "    const bool t1_precise = (x1e_ws_trackA_flags() & 0x01u) != 0u;\n"
                "    const bool emit_depth_clean = !t1_precise || dirty_ccu_depth_;\n"
                "    const bool emit_blit_clean = !t1_precise || dirty_blit_;\n"
                "    const bool emit_uche_clean = !t1_precise || dirty_uche_writes_;\n"
                "    if (want_ccu_clean) {\n"
                "        NmEmitStatus st = emit_ev(CCU_CLEAN_COLOR);\n"
                "        if (st != NM_EMIT_OK) return st;\n"
                "        if (emit_depth_clean) {\n"
                "            st = emit_ev(CCU_CLEAN_DEPTH);\n"
                "            if (st != NM_EMIT_OK) return st;\n"
                "        }\n"
                "        if (emit_blit_clean) {\n"
                "            st = emit_ev(CCU_RESOLVE_CLEAN);\n"
                "            if (st != NM_EMIT_OK) return st;\n"
                "        }\n"
                "    }\n"
                "    if (want_uche_clean && emit_uche_clean) {\n"
                "        if (!want_ccu_clean && emit_blit_clean) {\n"
                "            NmEmitStatus st = emit_ev(CCU_RESOLVE_CLEAN);\n"
                "            if (st != NM_EMIT_OK) return st;\n"
                "        }\n"
                "        if (is_a750()) {\n"
                "            NmEmitStatus st = emit_ev(CACHE_CLEAN);\n"
                "            if (st != NM_EMIT_OK) return st;\n"
                "        } else {\n"
                "            NmEmitStatus st = emit_ev(CACHE_FLUSH7);\n"
                "            if (st != NM_EMIT_OK) return st;\n"
                "        }\n"
                "    }\n"
                "    if (t1_precise) {\n"
                "        if (want_ccu_clean && emit_depth_clean) dirty_ccu_depth_ = false;\n"
                "        if ((want_ccu_clean || want_uche_clean) && emit_blit_clean) dirty_blit_ = false;\n"
                "        if (want_uche_clean && emit_uche_clean) dirty_uche_writes_ = false;\n"
                "    }\n",
            ),
            (
                "        if (want_ccu_inv) {\n"
                "            NmEmitStatus st = emit_ev(CCU_INVALIDATE_COLOR);\n"
                "            if (st != NM_EMIT_OK) return st;\n"
                "            st = emit_ev(CCU_INVALIDATE_DEPTH);\n"
                "            if (st != NM_EMIT_OK) return st;\n"
                "        }\n",
                "        if (want_ccu_inv) {\n"
                "            NmEmitStatus st = emit_ev(CCU_INVALIDATE_COLOR);\n"
                "            if (st != NM_EMIT_OK) return st;\n"
                "            if (emit_depth_clean) {\n"
                "                st = emit_ev(CCU_INVALIDATE_DEPTH);\n"
                "                if (st != NM_EMIT_OK) return st;\n"
                "            }\n"
                "        }\n",
            ),
        ],
    )

    # ------------------------------------------------------------------
    # 3. sysmem_3d.cpp: lightweight SYSMEM fast-chain pass switch (T3) + dirty_ccu_depth/blit tracking
    # ------------------------------------------------------------------
    patch_one(
        "cpp/pm4-a740/src/sysmem_3d.cpp",
        [
            (
                "    // X1E_SYSMEM_TURBO_BEGIN: lightweight clear sync & cached static RB_CCU_CNTL (mode >= 5)\n"
                "    const uint32_t x1eTurboMode = x1e_ws_gmem_live_mode();\n"
                "    if (emitted_clear) {\n",
                "    // X1E_SYSMEM_TURBO_BEGIN: lightweight clear sync & cached static RB_CCU_CNTL (mode >= 5)\n"
                "    const uint32_t x1eTurboMode = x1e_ws_gmem_live_mode();\n"
                "    const uint32_t x1eTrackA = x1e_ws_trackA_flags();\n"
                "    if (pl.has_depth_stencil) writer.mark_ccu_depth_dirty();\n"
                "    if (emitted_clear) {\n"
                "        writer.mark_blit_dirty();\n"
                "        writer.invalidate_sysmem_fast_chain();\n",
            ),
            (
                "    // 2. Align Sysmem 3D pass begin 1:1 with Mesa Turnip tu6_sysmem_render_begin (tu_cmd_buffer.cc:3295-3326):\n",
                "    // X1E_TRACKA_FAST_CHAIN: when T3 (0x04) is active and we are already in 1x color-only\n"
                "    // single-MRT SYSMEM DIRECT_RENDER state (no intervening A2D clear / GMEM / compute / split),\n"
                "    // skip ~45 unchanged static registers + CP_SET_MARKER + LRZ_Q_CACHE_INVALIDATE.\n"
                "    const bool fast_chain_eligible =\n"
                "        ((x1eTrackA & 0x04u) != 0u) && (x1eTurboMode >= 8u) &&\n"
                "        !emitted_clear && !pl.has_depth_stencil && (samples == 1u) &&\n"
                "        (pl.color_count == 1u) && (pl.colors[0].pixel_format != NM_FMT_NONE) &&\n"
                "        (writer.sysmem_mrt_dirty_mask() == 1u);\n"
                "    const bool use_fast_chain = fast_chain_eligible && writer.sysmem_fast_chain();\n"
                "    if (use_fast_chain) {\n"
                "        const auto gras_sc_fc = GRAS_SC_CNTL(\n"
                "            A7XX,\n"
                "            .single_prim_mode = (raster_order_feedback && x1eTurboMode < 9u) ? FLUSH_PER_OVERLAP_AND_OVERWRITE : NO_FLUSH,\n"
                "            .raster_mode = TYPE_TILED,\n"
                "            .raster_direction = LR_TB,\n"
                "            .sequenced_thread_distribution = DIST_SCREEN_COORD,\n"
                "            .ccusinglecachelinesize = 2,\n"
                "        );\n"
                "        if (static_cast<uint32_t>(gras_sc_fc.value) != writer.sysmem_fast_gras_sc()) {\n"
                "            NmEmitStatus fst = writer.emit_reg32(gras_sc_fc);\n"
                "            if (fst != NM_EMIT_OK) return fst;\n"
                "            writer.set_sysmem_fast_chain(true, static_cast<uint32_t>(gras_sc_fc.value));\n"
                "        }\n"
                "        const auto win_tl_fc = GRAS_SC_WINDOW_SCISSOR_TL(A7XX, .x = 0, .y = 0);\n"
                "        const auto win_br_fc = GRAS_SC_WINDOW_SCISSOR_BR(A7XX, .x = pl.render_width - 1, .y = pl.render_height - 1);\n"
                "        const auto &att0 = pl.colors[0];\n"
                "        enum a3xx_color_swap sw0{};\n"
                "        enum a6xx_2d_ifmt ifmt0{};\n"
                "        bool srgb0 = false;\n"
                "        const auto hw_fmt0 = map_color_format(att0.pixel_format, sw0, ifmt0, srgb0);\n"
                "        const bool ubwc0 = color_is_ubwc[0];\n"
                "        const auto tile0 = (ubwc0 || att0.layout == NM_LAYOUT_TILED_6_3) ? TILE6_3 : TILE6_LINEAR;\n"
                "        const enum a3xx_color_swap eff_sw0 = (tile0 != TILE6_LINEAR) ? WZYX : sw0;\n"
                "        const uint64_t pixel_va0 = ubwc0 ? (att0.va + color_ubwc[0].pixel_offset) : att0.va;\n"
                "        const auto info0 = RB_MRT_BUF_INFO(A7XX, 0, .color_format = hw_fmt0, .color_tile_mode = tile0,\n"
                "                                           .color_swap = eff_sw0, .losslesscompen = ubwc0);\n"
                "        const auto pitch0 = A6XX_RB_MRT_PITCH(0, .rb_mrt_pitch = att0.stride_bytes);\n"
                "        const uint32_t arr_pitch0 = ubwc0\n"
                "            ? color_ubwc[0].pixel_layer_size\n"
                "            : (att0.layout == NM_LAYOUT_TILED_6_3\n"
                "                ? (att0.array_pitch_bytes ? att0.array_pitch_bytes : color_tiled[0].layer_size)\n"
                "                : (att0.array_pitch_bytes ? att0.array_pitch_bytes : (att0.stride_bytes * att0.height)));\n"
                "        const auto apitch0 = A6XX_RB_MRT_ARRAY_PITCH(0, .rb_mrt_array_pitch = arr_pitch0);\n"
                "        const auto base0 = pack_A6XX_RB_MRT_BASE(0, {.qword = pixel_va0});\n"
                "        const auto gmem0 = A6XX_RB_MRT_BASE_GMEM(0, .dword = 0);\n"
                "        const auto cflag_addr0 = pack_A6XX_RB_COLOR_FLAG_BUFFER_ADDR(0, {.qword = ubwc0 ? att0.va : 0u});\n"
                "        const auto cflag_pitch0 = A6XX_RB_COLOR_FLAG_BUFFER_PITCH(0, .dword = ubwc0 ? color_ubwc[0].flag_pitch_reg_val : 0u);\n"
                "        const auto lrz_mrt0_fc = GRAS_LRZ_MRT_BUFFER_INFO_0(A7XX, .color_format = hw_fmt0);\n"
                "        const std::pair<uint32_t, uint32_t> fc_bunch[] = {\n"
                "            {win_tl_fc.reg, static_cast<uint32_t>(win_tl_fc.value)},\n"
                "            {win_br_fc.reg, static_cast<uint32_t>(win_br_fc.value)},\n"
                "            {info0.reg, static_cast<uint32_t>(info0.value)},\n"
                "            {pitch0.reg, static_cast<uint32_t>(pitch0.value)},\n"
                "            {apitch0.reg, static_cast<uint32_t>(apitch0.value)},\n"
                "            {base0.reg, static_cast<uint32_t>(base0.value & 0xFFFFFFFFu)},\n"
                "            {base0.reg + 1, static_cast<uint32_t>((base0.value >> 32) & 0xFFFFFFFFu)},\n"
                "            {gmem0.reg, static_cast<uint32_t>(gmem0.value)},\n"
                "            {cflag_addr0.reg, static_cast<uint32_t>(cflag_addr0.value & 0xFFFFFFFFu)},\n"
                "            {cflag_addr0.reg + 1, static_cast<uint32_t>((cflag_addr0.value >> 32) & 0xFFFFFFFFu)},\n"
                "            {cflag_pitch0.reg, static_cast<uint32_t>(cflag_pitch0.value)},\n"
                "            {lrz_mrt0_fc.reg, static_cast<uint32_t>(lrz_mrt0_fc.value)},\n"
                "        };\n"
                "        NmEmitStatus fst = writer.emit_context_reg_bunch(fc_bunch, sizeof(fc_bunch) / sizeof(fc_bunch[0]));\n"
                "        if (fst != NM_EMIT_OK) return fst;\n"
                "        return emit_metal_default_dynamic_state(writer, pl.render_width, pl.render_height);\n"
                "    }\n"
                "    writer.invalidate_sysmem_fast_chain();\n"
                "    // 2. Align Sysmem 3D pass begin 1:1 with Mesa Turnip tu6_sysmem_render_begin (tu_cmd_buffer.cc:3295-3326):\n",
            ),
            (
                "    st = writer.emit_context_reg_bunch(bunch);\n"
                "    if (st != NM_EMIT_OK) return st;\n"
                "\n"
                "    // Reset full Metal default dynamic render-encoder state at every Sysmem pass begin\n",
                "    st = writer.emit_context_reg_bunch(bunch);\n"
                "    if (st != NM_EMIT_OK) return st;\n"
                "    if (((x1eTrackA & 0x04u) != 0u) && (x1eTurboMode >= 8u) &&\n"
                "        !pl.has_depth_stencil && (samples == 1u) &&\n"
                "        (pl.color_count == 1u) && (pl.colors[0].pixel_format != NM_FMT_NONE)) {\n"
                "        writer.set_sysmem_fast_chain(true, static_cast<uint32_t>(gras_sc.value));\n"
                "    }\n"
                "\n"
                "    // Reset full Metal default dynamic render-encoder state at every Sysmem pass begin\n",
            ),
            (
                "    const uint32_t skip_ib2_off = 0u;\n"
                "    st = writer.emit_pkt7(CP_SKIP_IB2_ENABLE_GLOBAL, &skip_ib2_off, 1);\n"
                "    if (st != NM_EMIT_OK) return st;\n"
                "\n"
                "    const uint32_t dis_ds[3] = {\n",
                "    if (!(skip_barrier && writer.sysmem_fast_chain() && ((x1e_ws_trackA_flags() & 0x04u) != 0u))) {\n"
                "        const uint32_t skip_ib2_off = 0u;\n"
                "        st = writer.emit_pkt7(CP_SKIP_IB2_ENABLE_GLOBAL, &skip_ib2_off, 1);\n"
                "        if (st != NM_EMIT_OK) return st;\n"
                "    }\n"
                "\n"
                "    const uint32_t dis_ds[3] = {\n",
            ),
        ],
    )

    # ------------------------------------------------------------------
    # 4. emitter.cpp: x1e_ws_trackA_flags, enhanced X-ray, T1 flNp precise flush, T3 adjacent same-RT pass coalescing
    # ------------------------------------------------------------------
    patch_one(
        "cpp/pm4-a740/src/emitter.cpp",
        [
            (
                "uint32_t x1e_ws_gmem_live_mode_impl() {\n",
                "static std::atomic<uint32_t> g_x1e_trackA_flags{" + f"{DEFAULT_FLAGS}u" + "};\n"
                "uint32_t x1e_ws_gmem_live_mode_impl() {\n",
            ),
            (
                "std::atomic<int> g_x1e_ws_prof_last_tok{0};\n"
                "std::atomic<int> g_x1e_ws_prof_rem{0};\n",
                "std::atomic<int> g_x1e_ws_prof_last_tok{0};\n"
                "std::atomic<int> g_x1e_ws_prof_rem{0};\n"
                "extern \"C\" uint32_t x1e_ws_trackA_flags(void) {\n"
                "    (void)x1e_ws_gmem_live_mode_impl();\n"
                "    return g_x1e_trackA_flags.load(std::memory_order_relaxed);\n"
                "}\n",
            ),
            (
                "        sMode.store(m, std::memory_order_relaxed);\n"
                "        // X1E_WS_XRAY_PROF: one-shot gated profiler (zero overhead when file absent)\n",
                "        sMode.store(m, std::memory_order_relaxed);\n"
                "        // X1E_TRACKA_FLAGS: 2s hot-toggleable bitmask from /Library/GPUBundles/x1e_ws_trackA_flags\n"
                "        uint32_t tf = " + f"{DEFAULT_FLAGS}u" + ";\n"
                "        if (FILE *tfp = std::fopen(\"/Library/GPUBundles/x1e_ws_trackA_flags\", \"rb\")) {\n"
                "            char buf[32] = {};\n"
                "            if (std::fgets(buf, sizeof(buf), tfp)) {\n"
                "                tf = static_cast<uint32_t>(std::strtoul(buf, nullptr, 0));\n"
                "            }\n"
                "            std::fclose(tfp);\n"
                "        }\n"
                "        g_x1e_trackA_flags.store(tf, std::memory_order_relaxed);\n"
                "        // X1E_WS_XRAY_PROF: one-shot gated profiler (zero overhead when file absent)\n",
            ),
            (
                "    uint32_t x1e_prof_fbf_b = 0, x1e_prof_oth_b = 0, x1e_prof_cs = 0, x1e_prof_blt = 0;\n",
                "    uint32_t x1e_prof_fbf_b = 0, x1e_prof_oth_b = 0, x1e_prof_cs = 0, x1e_prof_blt = 0;\n"
                "    uint32_t x1e_prof_coal_p = 0, x1e_prof_fast_p = 0;\n"
                "    uint32_t x1e_prof_flnp_ops[16] = {};\n"
                "    uint32_t x1e_prof_flnp_cnt = 0;\n"
                "    uint64_t x1e_prof_px_lin = 0, x1e_prof_px_til = 0, x1e_prof_px_ubw = 0;\n"
                "    bool cur_sysmem_coalesce_skip_begin = false;\n"
                "    NmRenderPassBeginPayload cur_sysmem_active_rp{};\n"
                "    bool cur_sysmem_active_rp_valid = false;\n",
            ),
            (
                "            if (!writer.in_pass() && cmd.opcode != NM_CMD_BEGIN_PASS && cmd.opcode != NM_CMD_NOP &&\n"
                "                !defer_gfx_barrier &&\n"
                "                (!sysmem_dirty_ranges.empty() || sysmem_dirty_has_depth)) {\n"
                "                if (x1e_prof_armed) x1e_prof_fl_np++;\n"
                "                st = flush_sysmem_dirty(true);\n"
                "                if (st != NM_EMIT_OK) return st;\n"
                "            }\n",
                "            const uint32_t x1eTrackA_np = x1e_ws_trackA_flags();\n"
                "            if ((x1eTrackA_np & 0x10u) != 0u && cmd.opcode == NM_CMD_BARRIER && !writer.in_pass()) {\n"
                "                defer_gfx_barrier = true;\n"
                "            }\n"
                "            const bool non_3d_cmd = !writer.in_pass() && cmd.opcode != NM_CMD_BEGIN_PASS &&\n"
                "                                    cmd.opcode != NM_CMD_NOP && cmd.opcode != NM_CMD_BARRIER &&\n"
                "                                    cmd.opcode != NM_CMD_WRITE_TIMESTAMP &&\n"
                "                                    cmd.opcode != NM_CMD_SIGNAL_FENCE && cmd.opcode != NM_CMD_WAIT_FENCE &&\n"
                "                                    cmd.opcode != NM_CMD_PRESENT_SCANOUT;\n"
                "            if (non_3d_cmd) {\n"
                "                writer.invalidate_sysmem_fast_chain();\n"
                "                if (cmd.opcode == NM_CMD_DISPATCH_COMPUTE || cmd.opcode == NM_CMD_DISPATCH_COMPUTE_INDIRECT) {\n"
                "                    writer.mark_uche_write_dirty();\n"
                "                } else {\n"
                "                    writer.mark_blit_dirty();\n"
                "                }\n"
                "            }\n"
                "            if (!writer.in_pass() && cmd.opcode != NM_CMD_BEGIN_PASS && cmd.opcode != NM_CMD_NOP &&\n"
                "                !defer_gfx_barrier &&\n"
                "                (!sysmem_dirty_ranges.empty() || sysmem_dirty_has_depth)) {\n"
                "                if (x1e_prof_armed) {\n"
                "                    x1e_prof_fl_np++;\n"
                "                    if (x1e_prof_flnp_cnt < 16u) x1e_prof_flnp_ops[x1e_prof_flnp_cnt++] = cmd.opcode;\n"
                "                }\n"
                "                const bool t1_light_np = ((x1eTrackA_np & 0x01u) != 0u) &&\n"
                "                    (cmd.opcode == NM_CMD_SIGNAL_FENCE || cmd.opcode == NM_CMD_WAIT_FENCE ||\n"
                "                     cmd.opcode == NM_CMD_PRESENT_SCANOUT);\n"
                "                const bool t1_skip_ts = ((x1eTrackA_np & 0x01u) != 0u) &&\n"
                "                    (cmd.opcode == NM_CMD_WRITE_TIMESTAMP);\n"
                "                if (!t1_skip_ts) {\n"
                "                    st = flush_sysmem_dirty(!t1_light_np);\n"
                "                    if (st != NM_EMIT_OK) return st;\n"
                "                }\n"
                "            }\n",
            ),
            (
                "                    if (rp.render_mode == NM_RENDER_MODE_GMEM) {\n"
                "                        // X1E_SYSMEM_TURBO_GMEM_FLUSH\n"
                "                        if (!sysmem_dirty_ranges.empty() || sysmem_dirty_has_depth) {\n",
                "                    if (rp.render_mode == NM_RENDER_MODE_GMEM) {\n"
                "                        writer.invalidate_sysmem_fast_chain();\n"
                "                        // X1E_SYSMEM_TURBO_GMEM_FLUSH\n"
                "                        if (!sysmem_dirty_ranges.empty() || sysmem_dirty_has_depth) {\n",
            ),
            (
                "                            x1e_prof_passes.push_back(pp);\n"
                "                        }\n"
                "                    }\n"
                "                    st = emit_sysmem_render_pass_begin_mrt(writer, rp, resolve_colors, resolve_mask, sys_fb_raster_order);\n",
                "                            x1e_prof_passes.push_back(pp);\n"
                "                            const uint64_t ppx = static_cast<uint64_t>(rp.render_width) * static_cast<uint64_t>(rp.render_height);\n"
                "                            if (pp.lay == NM_LAYOUT_UBWC_4) x1e_prof_px_ubw += ppx;\n"
                "                            else if (pp.lay == NM_LAYOUT_TILED_6_3) x1e_prof_px_til += ppx;\n"
                "                            else x1e_prof_px_lin += ppx;\n"
                "                        }\n"
                "                    }\n"
                "                    if (cur_sysmem_coalesce_skip_begin) {\n"
                "                        // X1E_TRACKA_COALESCE: continuing previous identical-RT SYSMEM pass without HW re-begin!\n"
                "                        cur_sysmem_coalesce_skip_begin = false;\n"
                "                        st = emit_metal_default_dynamic_state(writer, rp.render_width, rp.render_height);\n"
                "                        if (st != NM_EMIT_OK) return st;\n"
                "                        if (x1e_prof_armed) x1e_prof_coal_p++;\n"
                "                    } else {\n"
                "                        const bool was_fast_chain = writer.sysmem_fast_chain();\n"
                "                        st = emit_sysmem_render_pass_begin_mrt(writer, rp, resolve_colors, resolve_mask, sys_fb_raster_order);\n"
                "                        if (st != NM_EMIT_OK) return st;\n"
                "                        if (was_fast_chain && writer.sysmem_fast_chain() && x1e_prof_armed) {\n"
                "                            x1e_prof_fast_p++;\n"
                "                        }\n"
                "                    }\n"
                "                    cur_sysmem_active_rp = rp;\n"
                "                    cur_sysmem_active_rp_valid = (!rp.has_depth_stencil &&\n"
                "                                                  (rp.sample_count <= 1u) && (rp.color_count == 1u) &&\n"
                "                                                  (active_sysmem_resolve_mask == 0u));\n",
            ),
            (
                "                    if (can_lazy) {\n"
                "                        st = emit_sysmem_render_pass_end_ex(writer, false, true, false);\n",
                "                    // X1E_TRACKA_COALESCE: if T3 (0x04) is enabled and the next render pass\n"
                "                    // targets the exact same single-MRT SYSMEM color attachment without CLEAR\n"
                "                    // or intervening non-RB->RB work, coalesce them into one HW render pass!\n"
                "                    bool coalesce_with_next = false;\n"
                "                    if (can_lazy && ((x1e_ws_trackA_flags() & 0x04u) != 0u) && cur_sysmem_active_rp_valid &&\n"
                "                        !cur_sysmem_pass_has_depth && !cur_pass_state.lrz.active) {\n"
                "                        uint32_t nci = ci + 1u;\n"
                "                        bool ok_gap = true;\n"
                "                        while (nci < hdr.command_count) {\n"
                "                            const auto &nc = commands[nci];\n"
                "                            if (nc.opcode == NM_CMD_NOP) { ++nci; continue; }\n"
                "                            if (nc.opcode == NM_CMD_BARRIER && nc.pass_id == 0u) {\n"
                "                                const uint64_t ss = nc.inline_args[0];\n"
                "                                const uint64_t ds = nc.inline_args[1];\n"
                "                                constexpr uint64_t kRbOnly = static_cast<uint64_t>(NM_STAGE_COLOR_OUTPUT | NM_STAGE_DEPTH_STENCIL);\n"
                "                                if (ss != 0ULL && ds != 0ULL && (ss & ~kRbOnly) == 0ULL && (ds & ~kRbOnly) == 0ULL) {\n"
                "                                    ++nci; continue;\n"
                "                                }\n"
                "                            }\n"
                "                            break;\n"
                "                        }\n"
                "                        if (ok_gap && nci < hdr.command_count && commands[nci].opcode == NM_CMD_BEGIN_PASS) {\n"
                "                            const auto &nb = commands[nci];\n"
                "                            if (nb.inline_args[3] == 0ULL &&\n"
                "                                nb.payload_bytes >= sizeof(NmRenderPassBeginPayload) &&\n"
                "                                hdr.payload_offset + nb.payload_offset + sizeof(NmRenderPassBeginPayload) <= batch_len) {\n"
                "                                NmRenderPassBeginPayload nrp{};\n"
                "                                std::memcpy(&nrp, batch_bytes + hdr.payload_offset + nb.payload_offset, sizeof(nrp));\n"
                "                                const auto &ca = cur_sysmem_active_rp.colors[0];\n"
                "                                const auto &na = nrp.colors[0];\n"
                "                                if (!nrp.has_depth_stencil && nrp.color_count == 1u && nrp.sample_count <= 1u &&\n"
                "                                    nrp.render_width == cur_sysmem_active_rp.render_width &&\n"
                "                                    nrp.render_height == cur_sysmem_active_rp.render_height &&\n"
                "                                    na.va == ca.va && na.pixel_format == ca.pixel_format &&\n"
                "                                    na.layout == ca.layout && na.stride_bytes == ca.stride_bytes &&\n"
                "                                    na.load_action != NM_LOAD_ACTION_CLEAR &&\n"
                "                                    (na.flags & NM_ATT_FLAG_HAS_RESOLVE_TARGET) == 0u &&\n"
                "                                    !writer.would_exceed_current_segment(1024u, 32u, 32u, 0u)) {\n"
                "                                    coalesce_with_next = true;\n"
                "                                }\n"
                "                            }\n"
                "                        }\n"
                "                    }\n"
                "                    if (coalesce_with_next) {\n"
                "                        cur_sysmem_coalesce_skip_begin = true;\n"
                "                        for (const auto &pr : cur_sysmem_pass_ranges) {\n"
                "                            sysmem_dirty_ranges.push_back(pr);\n"
                "                        }\n"
                "                        st = writer.end_pass(pass_id);\n"
                "                        if (st != NM_EMIT_OK) return st;\n"
                "                        cur_pass_oq = PassOqState{};\n"
                "                        cur_pass_state = PassInnerState{};\n"
                "                        break;\n"
                "                    }\n"
                "                    cur_sysmem_active_rp_valid = false;\n"
                "                    if (can_lazy) {\n"
                "                        st = emit_sysmem_render_pass_end_ex(writer, false, true, false);\n",
            ),
            (
                "                st = writer.emit_a740_barrier(true, true, true);\n"
                "                if (st != NM_EMIT_OK) return st;\n"
                "                if (event_va != 0ULL) {\n",
                "                if ((x1e_ws_trackA_flags() & 0x01u) != 0u && !writer.dirty_uche_writes() && !writer.dirty_blit()) {\n"
                "                    st = writer.emit_a740_sysmem_rb_to_tpl1_barrier(writer.dirty_ccu_depth(), false);\n"
                "                } else {\n"
                "                    st = writer.emit_a740_barrier(true, true, true);\n"
                "                }\n"
                "                if (st != NM_EMIT_OK) return st;\n"
                "                if (event_va != 0ULL) {\n",
            ),
            (
                "                const bool clean_ccu = (flush || inv) && !uche_only_hazard;\n"
                "                st = writer.ensure_budget(32, 0, 0, NM_IB_SEG_HAS_POST_BARRIER);\n"
                "                if (st != NM_EMIT_OK) return st;\n"
                "                st = writer.emit_a740_barrier(flush, inv, clean_ccu);\n"
                "                if (st != NM_EMIT_OK) return st;\n"
                "                break;\n",
                "                const bool clean_ccu = (flush || inv) && !uche_only_hazard;\n"
                "                st = writer.ensure_budget(32, 0, 0, NM_IB_SEG_HAS_POST_BARRIER);\n"
                "                if (st != NM_EMIT_OK) return st;\n"
                "                if (((x1e_ws_trackA_flags() & 0x10u) != 0u) && !writer.in_pass() &&\n"
                "                    !writer.dirty_uche_writes() && !writer.dirty_blit() && clean_ccu) {\n"
                "                    st = writer.emit_a740_sysmem_rb_to_tpl1_barrier(writer.dirty_ccu_depth() || sysmem_dirty_has_depth, false);\n"
                "                    if (st != NM_EMIT_OK) return st;\n"
                "                    sysmem_dirty_ranges.clear();\n"
                "                    sysmem_dirty_has_depth = false;\n"
                "                } else {\n"
                "                    if (!sysmem_dirty_ranges.empty() || sysmem_dirty_has_depth) {\n"
                "                        sysmem_dirty_ranges.clear();\n"
                "                        sysmem_dirty_has_depth = false;\n"
                "                    }\n"
                "                    st = writer.emit_a740_barrier(flush, inv, clean_ccu);\n"
                "                    if (st != NM_EMIT_OK) return st;\n"
                "                }\n"
                "                break;\n",
            ),
            (
                "                st = writer.emit_a740_barrier(true, false, true);\n"
                "                if (st != NM_EMIT_OK) return st;\n"
                "                break;\n",
                "                if ((x1e_ws_trackA_flags() & 0x01u) != 0u && !writer.dirty_uche_writes() && !writer.dirty_blit()) {\n"
                "                    st = writer.emit_a740_sysmem_rb_to_tpl1_barrier(writer.dirty_ccu_depth(), false);\n"
                "                } else {\n"
                "                    st = writer.emit_a740_barrier(true, false, true);\n"
                "                }\n"
                "                if (st != NM_EMIT_OK) return st;\n"
                "                break;\n",
            ),
            (
                "                os_log(OS_LOG_DEFAULT,\n"
                "                       \"x1e-ws-xray HDR mode=%u cmds=%u segs=%zu words=%zu sys=%llu clrP=%u dsP=%u zeroD=%u uavP=%u rts=%zu \"\n"
                "                       \"PM4: wfi=%u wmw=%u ccuClC=%u ccuClD=%u ccuRes=%u ccuInvC=%u ucheInv=%u ucheFl=%u blit=%u draw=%u mkr=%u sds=%u \"\n"
                "                       \"LAZY: yes=%u noUav=%u noDs=%u noCap=%u flOvl=%u flClr=%u flDs=%u flNp=%u fbfB=%u othB=%u\",\n"
                "                       x1e_ws_gmem_live_mode(), hdr.command_count, out.segments.size(), out.words.size(),\n"
                "                       (unsigned long long)batch_sysmem_emitted, c_clr_p, c_ds_p, c_zero_d, c_uav_p, x1e_prof_rts.size(),\n"
                "                       c_wfi, c_wmw, c_ccu_cl_c, c_ccu_cl_d, c_ccu_res, c_ccu_inv_c, c_cache_inv, c_cache_fl, c_blit, c_draw, c_mkr, c_sds,\n"
                "                       x1e_prof_lazy_yes, x1e_prof_no_uav, x1e_prof_no_ds, x1e_prof_no_48,\n"
                "                       x1e_prof_fl_ovl, x1e_prof_fl_clr, x1e_prof_fl_ds, x1e_prof_fl_np, x1e_prof_fbf_b, x1e_prof_oth_b);\n",
                "                char flnp_str[128] = \"\";\n"
                "                int foff = 0;\n"
                "                for (uint32_t fi = 0; fi < x1e_prof_flnp_cnt && foff < (int)sizeof(flnp_str) - 8; ++fi) {\n"
                "                    foff += std::snprintf(flnp_str + foff, sizeof(flnp_str) - foff, \"%s%u\", fi ? \",\" : \"\", x1e_prof_flnp_ops[fi]);\n"
                "                }\n"
                "                os_log(OS_LOG_DEFAULT,\n"
                "                       \"x1e-ws-xray HDR mode=%u trackA=0x%x cmds=%u segs=%zu words=%zu sys=%llu clrP=%u dsP=%u zeroD=%u uavP=%u rts=%zu coalP=%u fastP=%u \"\n"
                "                       \"PM4: wfi=%u wmw=%u ccuClC=%u ccuClD=%u ccuRes=%u ccuInvC=%u ucheInv=%u ucheFl=%u blit=%u draw=%u mkr=%u sds=%u \"\n"
                "                       \"LAZY: yes=%u noUav=%u noDs=%u noCap=%u flOvl=%u flClr=%u flDs=%u flNp=%u(%{public}s) fbfB=%u othB=%u Mpx(L=%.2f,T=%.2f,U=%.2f)\",\n"
                "                       x1e_ws_gmem_live_mode(), x1e_ws_trackA_flags(), hdr.command_count, out.segments.size(), out.words.size(),\n"
                "                       (unsigned long long)batch_sysmem_emitted, c_clr_p, c_ds_p, c_zero_d, c_uav_p, x1e_prof_rts.size(), x1e_prof_coal_p, x1e_prof_fast_p,\n"
                "                       c_wfi, c_wmw, c_ccu_cl_c, c_ccu_cl_d, c_ccu_res, c_ccu_inv_c, c_cache_inv, c_cache_fl, c_blit, c_draw, c_mkr, c_sds,\n"
                "                       x1e_prof_lazy_yes, x1e_prof_no_uav, x1e_prof_no_ds, x1e_prof_no_48,\n"
                "                       x1e_prof_fl_ovl, x1e_prof_fl_clr, x1e_prof_fl_ds, x1e_prof_fl_np, flnp_str, x1e_prof_fbf_b, x1e_prof_oth_b,\n"
                "                       (double)x1e_prof_px_lin / 1e6, (double)x1e_prof_px_til / 1e6, (double)x1e_prof_px_ubw / 1e6);\n",
            ),
        ],
    )

    # ------------------------------------------------------------------
    # 5. NativeAdrenoMetalV2.mm: T2 3D RB Clear Draw + T4 OwnedTexPool + Per-Pass GPU TS Profiler
    # ------------------------------------------------------------------
    patch_one(
        "objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm",
        [
            (
                "#include \"../../cpp/pm4-a740/include/pm4_a740/pm4_a740_cabi.h\"\n",
                "#include \"../../cpp/pm4-a740/include/pm4_a740/pm4_a740_cabi.h\"\n"
                "#include <os/log.h>\n"
                "extern \"C\" uint32_t x1e_ws_trackA_flags(void);\n",
            ),
            (
                "static constexpr uint64_t kNMV2OwnedTexPoolMaxSingleBytes = 32ULL * 1024ULL * 1024ULL;\n"
                "static inline uint64_t nm_v2_owned_tex_pool_max_bytes(void) {\n"
                "    return 64ULL * 1024ULL * 1024ULL;\n"
                "}\n"
                "static inline uint64_t nm_v2_owned_tex_pool_max_single_bytes(void) {\n"
                "    const uint64_t maxPool = nm_v2_owned_tex_pool_max_bytes();\n"
                "    return (kNMV2OwnedTexPoolMaxSingleBytes < maxPool) ? kNMV2OwnedTexPoolMaxSingleBytes : maxPool;\n"
                "}\n"
                "static constexpr size_t kNMV2OwnedTexPoolMaxCount = 64u;\n",
                "static inline BOOL nm_v2_x1e_pass_ts_take_shot(void) {\n"
                "    if (!nm_v2_is_window_server_proc()) return NO;\n"
                "    static std::atomic<uint64_t> sLastNs{0ULL};\n"
                "    static std::atomic<int> sLastTok{0};\n"
                "    const uint64_t nowNs = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);\n"
                "    const uint64_t prev = sLastNs.load(std::memory_order_relaxed);\n"
                "    if (prev != 0ULL && (nowNs - prev) < 1000000000ULL) return NO;\n"
                "    sLastNs.store(nowNs, std::memory_order_relaxed);\n"
                "    FILE *fp = std::fopen(\"/Library/GPUBundles/x1e_ws_ts_prof\", \"rb\");\n"
                "    if (!fp) return NO;\n"
                "    int tok = 0;\n"
                "    const bool ok = (std::fscanf(fp, \"%d\", &tok) == 1 && tok > 0);\n"
                "    std::fclose(fp);\n"
                "    if (!ok) return NO;\n"
                "    int prevTok = sLastTok.load(std::memory_order_relaxed);\n"
                "    if (tok != prevTok && sLastTok.compare_exchange_strong(prevTok, tok)) return YES;\n"
                "    return NO;\n"
                "}\n"
                "static constexpr uint64_t kNMV2OwnedTexPoolMaxSingleBytes = 32ULL * 1024ULL * 1024ULL;\n"
                "// X1E_TRACKA_T4_TEXPOOL: expand WindowServer OwnedTexPool when T4 (0x08) is active\n"
                "// so 2944x1840 RGBA16Float (43.3 MiB) temporary fullscreen RTs stay pooled with zero SMMU churn.\n"
                "static inline uint64_t nm_v2_owned_tex_pool_max_bytes(void) {\n"
                "    if (nm_v2_is_window_server_proc() && ((x1e_ws_trackA_flags() & 0x08u) != 0u)) {\n"
                "        return 160ULL * 1024ULL * 1024ULL;\n"
                "    }\n"
                "    return 64ULL * 1024ULL * 1024ULL;\n"
                "}\n"
                "static inline uint64_t nm_v2_owned_tex_pool_max_single_bytes(void) {\n"
                "    const uint64_t single =\n"
                "        (nm_v2_is_window_server_proc() && ((x1e_ws_trackA_flags() & 0x08u) != 0u))\n"
                "            ? (48ULL * 1024ULL * 1024ULL)\n"
                "            : kNMV2OwnedTexPoolMaxSingleBytes;\n"
                "    const uint64_t maxPool = nm_v2_owned_tex_pool_max_bytes();\n"
                "    return (single < maxPool) ? single : maxPool;\n"
                "}\n"
                "static inline size_t nm_v2_owned_tex_pool_max_count(void) {\n"
                "    if (nm_v2_is_window_server_proc() && ((x1e_ws_trackA_flags() & 0x08u) != 0u)) {\n"
                "        return 128u;\n"
                "    }\n"
                "    return 64u;\n"
                "}\n"
                "#define kNMV2OwnedTexPoolMaxCount nm_v2_owned_tex_pool_max_count()\n",
            ),
            (
                "    NMV2Lock _scanoutUbwcLock;\n",
                "    NMV2Lock _scanoutUbwcLock;\n"
                "    // X1E_TRACKA_T2_3DCLEAR: lock-free 10-slot cached fullscreen-triangle 3D clear PSOs\n"
                "    NMV2Lock _x1eClearPsoLock;\n"
                "    id<MTLRenderPipelineState> _x1eClearPsos[10];\n"
                "    uint8_t _x1eClearPsoReady[10];\n"
                "    id<MTLLibrary> _x1eClearLib;\n"
                "    BOOL _x1eClearLibFailed;\n"
                "    // X1E_TRACKA_PASS_TS_PROF: one-shot gated per-pass 19.2MHz GPU timestamp buffer\n"
                "    NMV2Buffer *_x1ePassTsBuf;\n",
            ),
            (
                "    uint8_t _gpuTsState;\n",
                "    uint8_t _gpuTsState;\n"
                "    BOOL _x1ePassTsArmed;\n"
                "    uint32_t _x1ePassTsCount;\n"
                "    struct { uint16_t w, h; uint8_t fmt, lay, load, srcKind; } _x1ePassTsMeta[128];\n",
            ),
            (
                "    BOOL _hasDrawnInPass;\n"
                "    BOOL _ended;\n",
                "    BOOL _hasDrawnInPass;\n"
                "    BOOL _ended;\n"
                "    // X1E_TRACKA_T6_SCISSOR_FBF: deferred scissor-disjoint FB-fetch barrier elision\n"
                "    BOOL _x1ePendingFbf;\n"
                "    BOOL _x1eFbfEverEmitted;\n"
                "    uint32_t _x1eDirtyRectCount;\n"
                "    MTLScissorRect _x1eDirtyRects[8];\n",
            ),
            (
                "    const int32_t rc = hasVisDesc\n"
                "        ? nm_v2_batch_begin_render_pass_mrt_with_visibility(\n"
                "              _batch, &rp, resolveMask ? resolveColors : nullptr, resolveMask, renderArrayLen,\n"
                "              &visDesc)\n"
                "        : nm_v2_batch_begin_render_pass_mrt_ex(\n"
                "              _batch, &rp, resolveMask ? resolveColors : nullptr, resolveMask, renderArrayLen);\n",
                "    // X1E_TRACKA_PASS_TS_PROF: arm on first render pass when x1e_ws_ts_prof token changes\n"
                "    if (!_x1ePassTsArmed && _x1ePassTsCount == 0u && nm_v2_x1e_pass_ts_take_shot()) {\n"
                "        NMV2DeviceState *tsSt = nm_v2_state(_device);\n"
                "        if (tsSt) {\n"
                "            if (!tsSt->_x1ePassTsBuf) {\n"
                "                tsSt->_x1ePassTsBuf = (NMV2Buffer *)[(id<MTLDevice>)_device newBufferWithLength:4096u options:MTLResourceStorageModeShared];\n"
                "            }\n"
                "            if (tsSt->_x1ePassTsBuf && tsSt->_x1ePassTsBuf.contents) {\n"
                "                memset(tsSt->_x1ePassTsBuf.contents, 0, 4096u);\n"
                "                _x1ePassTsArmed = YES;\n"
                "                NMV2Buffer *tsBufCap = tsSt->_x1ePassTsBuf;\n"
                "                [self addCompletedHandler:^(id<MTLCommandBuffer> cb) {\n"
                "                    NMV2CommandBuffer *ncb = (NMV2CommandBuffer *)cb;\n"
                "                    const uint32_t n = ncb->_x1ePassTsCount;\n"
                "                    if (!n || !tsBufCap.contents) return;\n"
                "                    const uint64_t *ts = (const uint64_t *)tsBufCap.contents;\n"
                "                    double sumAll = 0.0, sumFull = 0.0, sumMid = 0.0, sumSmall = 0.0, sumGap = 0.0;\n"
                "                    uint32_t cntFull = 0, cntMid = 0, cntSmall = 0, cntClr = 0;\n"
                "                    for (uint32_t i = 0; i < n; ++i) {\n"
                "                        const uint64_t t0 = ts[i * 2u], t1 = ts[i * 2u + 1u];\n"
                "                        const double us = (t1 >= t0) ? ((double)(t1 - t0) / 19.2) : 0.0;\n"
                "                        const auto &m = ncb->_x1ePassTsMeta[i];\n"
                "                        const uint64_t px = (uint64_t)m.w * (uint64_t)m.h;\n"
                "                        sumAll += us;\n"
                "                        if (m.load == NM_LOAD_ACTION_CLEAR) cntClr++;\n"
                "                        if (px >= 2000000ULL) { sumFull += us; cntFull++; }\n"
                "                        else if (px >= 65536ULL) { sumMid += us; cntMid++; }\n"
                "                        else { sumSmall += us; cntSmall++; }\n"
                "                        if (i > 0) {\n"
                "                            const uint64_t pt1 = ts[(i - 1u) * 2u + 1u];\n"
                "                            if (t0 >= pt1) sumGap += (double)(t0 - pt1) / 19.2;\n"
                "                        }\n"
                "                    }\n"
                "                    const double spanUs = (n > 0 && ts[(n - 1u) * 2u + 1u] >= ts[0])\n"
                "                        ? ((double)(ts[(n - 1u) * 2u + 1u] - ts[0]) / 19.2) : 0.0;\n"
                "                    os_log(OS_LOG_DEFAULT,\n"
                "                           \"x1e-ws-ts SUM trackA=0x%x passes=%u clr=%u span=%.2fms sumP=%.2fms gap=%.2fms | Full(%u)=%.2fms Mid(%u)=%.2fms Small(%u)=%.2fms\",\n"
                "                           x1e_ws_trackA_flags(), n, cntClr, spanUs / 1000.0, sumAll / 1000.0, sumGap / 1000.0,\n"
                "                           cntFull, sumFull / 1000.0, cntMid, sumMid / 1000.0, cntSmall, sumSmall / 1000.0);\n"
                "                    char line[512];\n"
                "                    for (uint32_t i = 0; i < n; i += 6u) {\n"
                "                        int off = std::snprintf(line, sizeof(line), \"x1e-ws-ts P[%u]:\", i);\n"
                "                        for (uint32_t k = i; k < n && k < i + 6u && off < (int)sizeof(line) - 64; ++k) {\n"
                "                            const uint64_t t0 = ts[k * 2u], t1 = ts[k * 2u + 1u];\n"
                "                            const double us = (t1 >= t0) ? ((double)(t1 - t0) / 19.2) : 0.0;\n"
                "                            const auto &m = ncb->_x1ePassTsMeta[k];\n"
                "                            off += std::snprintf(line + off, sizeof(line) - off, \" %ux%u(f%u/l%u/L%u/s%u)=%.0fus\",\n"
                "                                                 m.w, m.h, m.fmt, m.lay, m.load, m.srcKind, us);\n"
                "                        }\n"
                "                        os_log(OS_LOG_DEFAULT, \"%{public}s\", line);\n"
                "                    }\n"
                "                }];\n"
                "            }\n"
                "        }\n"
                "    }\n"
                "    if (_x1ePassTsArmed && _x1ePassTsCount < 128u) {\n"
                "        NMV2DeviceState *tsSt = nm_v2_state(_device);\n"
                "        if (tsSt && tsSt->_x1ePassTsBuf) {\n"
                "            const NmV2ResourceInfo tres = tsSt->_x1ePassTsBuf->_res;\n"
                "            const uint32_t pidx = _x1ePassTsCount;\n"
                "            auto &pm = _x1ePassTsMeta[pidx];\n"
                "            pm.w = (uint16_t)rp.render_width;\n"
                "            pm.h = (uint16_t)rp.render_height;\n"
                "            pm.fmt = colorTextures[0] ? (uint8_t)colorTextures[0]->_nmPixelFormat : 0u;\n"
                "            pm.lay = colorTextures[0] ? (uint8_t)colorTextures[0]->_layout : 0u;\n"
                "            pm.load = (rp.color_count > 0u) ? (uint8_t)rp.colors[0].load_action : 0u;\n"
                "            pm.srcKind = colorTextures[0] ? (colorTextures[0]->_iosurface ? 3u : (colorTextures[0]->_heap ? 2u : 1u)) : 0u;\n"
                "            nm_v2_batch_barrier(_batch, 1u, 0u);\n"
                "            nm_v2_batch_write_timestamp(_batch, tres.token_id, tres.token_generation,\n"
                "                                        tres.token_kind, tres.token_flags, (uint64_t)pidx * 16u);\n"
                "        }\n"
                "    }\n"
                "    // X1E_TRACKA_T2_3DCLEAR: convert WindowServer 1x color-only single-MRT CLEAR passes\n"
                "    // into DONT_CARE + 1 fullscreen-triangle 3D RB draw (zero-buffer fast path for transparent black!).\n"
                "    id<MTLRenderPipelineState> x1e3dClearPso = nil;\n"
                "    BOOL x1e3dClearIsZero = NO;\n"
                "    float x1e3dClearRgba[4] = {0.0f, 0.0f, 0.0f, 0.0f};\n"
                "    if (((x1e_ws_trackA_flags() & 0x02u) != 0u) && nm_v2_is_window_server_proc() &&\n"
                "        !hasVisDesc && !rp.has_depth_stencil && resolveMask == 0u &&\n"
                "        rp.sample_count == 1u && rp.color_count == 1u &&\n"
                "        rp.colors[0].load_action == NM_LOAD_ACTION_CLEAR && colorTextures[0] != nil &&\n"
                "        renderArrayLen <= 1u) {\n"
                "        const MTLPixelFormat c0Fmt = colorTextures[0]->_desc ? colorTextures[0]->_desc.pixelFormat : MTLPixelFormatInvalid;\n"
                "        int fmtSlot = -1;\n"
                "        if (c0Fmt == MTLPixelFormatBGRA8Unorm) fmtSlot = 0;\n"
                "        else if (c0Fmt == MTLPixelFormatBGRA8Unorm_sRGB) fmtSlot = 1;\n"
                "        else if (c0Fmt == MTLPixelFormatRGBA8Unorm) fmtSlot = 2;\n"
                "        else if (c0Fmt == MTLPixelFormatRGBA8Unorm_sRGB) fmtSlot = 3;\n"
                "        else if (c0Fmt == MTLPixelFormatRGBA16Float) fmtSlot = 4;\n"
                "        if (fmtSlot >= 0) {\n"
                "            MTLRenderPassColorAttachmentDescriptor *c0d = desc.colorAttachments[0];\n"
                "            x1e3dClearRgba[0] = (float)c0d.clearColor.red;\n"
                "            x1e3dClearRgba[1] = (float)c0d.clearColor.green;\n"
                "            x1e3dClearRgba[2] = (float)c0d.clearColor.blue;\n"
                "            x1e3dClearRgba[3] = (float)c0d.clearColor.alpha;\n"
                "            x1e3dClearIsZero = (x1e3dClearRgba[0] == 0.0f && x1e3dClearRgba[1] == 0.0f &&\n"
                "                                x1e3dClearRgba[2] == 0.0f && x1e3dClearRgba[3] == 0.0f);\n"
                "            const int slot = fmtSlot + (x1e3dClearIsZero ? 0 : 5);\n"
                "            NMV2DeviceState *devSt = nm_v2_state(_device);\n"
                "            if (devSt) {\n"
                "                if (__atomic_load_n(&devSt->_x1eClearPsoReady[slot], __ATOMIC_ACQUIRE) != 0u) {\n"
                "                    x1e3dClearPso = devSt->_x1eClearPsos[slot];\n"
                "                } else {\n"
                "                    BOOL needCompile = NO;\n"
                "                    NMV2_LOCK_RAW(devSt->_x1eClearPsoLock) {\n"
                "                        if (!devSt->_x1eClearLibFailed) {\n"
                "                            x1e3dClearPso = devSt->_x1eClearPsos[slot];\n"
                "                            if (!x1e3dClearPso) needCompile = YES;\n"
                "                        }\n"
                "                    }\n"
                "                    if (needCompile) {\n"
                "                        id<MTLLibrary> lib = nil;\n"
                "                        NMV2_LOCK_RAW(devSt->_x1eClearPsoLock) { lib = devSt->_x1eClearLib; }\n"
                "                        if (!lib) {\n"
                "                            static NSString *const kClearSrc = @\"#include <metal_stdlib>\\n\"\n"
                "                                \"using namespace metal;\\n\"\n"
                "                                \"vertex float4 nm_x1e_clr_vs(uint vid [[vertex_id]]) {\\n\"\n"
                "                                \"  float2 p = float2((vid == 1) ? 3.0f : -1.0f, (vid == 2) ? 3.0f : -1.0f);\\n\"\n"
                "                                \"  return float4(p, 0.0f, 1.0f);\\n\"\n"
                "                                \"}\\n\"\n"
                "                                \"fragment float4 nm_x1e_clr_zero_fs() { return float4(0.0f); }\\n\"\n"
                "                                \"fragment float4 nm_x1e_clr_fs(constant float4 &c [[buffer(0)]]) { return c; }\\n\";\n"
                "                            NSError *lerr = nil;\n"
                "                            lib = [(id<MTLDevice>)_device newLibraryWithSource:kClearSrc options:nil error:&lerr];\n"
                "                            NMV2_LOCK_RAW(devSt->_x1eClearPsoLock) {\n"
                "                                if (lib) devSt->_x1eClearLib = lib;\n"
                "                                else devSt->_x1eClearLibFailed = YES;\n"
                "                            }\n"
                "                        }\n"
                "                        if (lib) {\n"
                "                            id<MTLFunction> vfn = [lib newFunctionWithName:@\"nm_x1e_clr_vs\"];\n"
                "                            id<MTLFunction> ffn = [lib newFunctionWithName:(x1e3dClearIsZero ? @\"nm_x1e_clr_zero_fs\" : @\"nm_x1e_clr_fs\")];\n"
                "                            if (vfn && ffn) {\n"
                "                                MTLRenderPipelineDescriptor *rpd = [[MTLRenderPipelineDescriptor alloc] init];\n"
                "                                rpd.vertexFunction = vfn;\n"
                "                                rpd.fragmentFunction = ffn;\n"
                "                                rpd.colorAttachments[0].pixelFormat = c0Fmt;\n"
                "                                rpd.colorAttachments[0].blendingEnabled = NO;\n"
                "                                rpd.colorAttachments[0].writeMask = MTLColorWriteMaskAll;\n"
                "                                NSError *perr = nil;\n"
                "                                id<MTLRenderPipelineState> built = [(id<MTLDevice>)_device newRenderPipelineStateWithDescriptor:rpd error:&perr];\n"
                "                                NMV2_LOCK_RAW(devSt->_x1eClearPsoLock) {\n"
                "                                    if (built) {\n"
                "                                        devSt->_x1eClearPsos[slot] = built;\n"
                "                                        __atomic_store_n(&devSt->_x1eClearPsoReady[slot], 1u, __ATOMIC_RELEASE);\n"
                "                                        x1e3dClearPso = built;\n"
                "                                    }\n"
                "                                }\n"
                "                            }\n"
                "                        }\n"
                "                    }\n"
                "                }\n"
                "            }\n"
                "            if (x1e3dClearPso != nil) {\n"
                "                rp.colors[0].load_action = NM_LOAD_ACTION_DONT_CARE;\n"
                "            }\n"
                "        }\n"
                "    }\n"
                "    const int32_t rc = hasVisDesc\n"
                "        ? nm_v2_batch_begin_render_pass_mrt_with_visibility(\n"
                "              _batch, &rp, resolveMask ? resolveColors : nullptr, resolveMask, renderArrayLen,\n"
                "              &visDesc)\n"
                "        : nm_v2_batch_begin_render_pass_mrt_ex(\n"
                "              _batch, &rp, resolveMask ? resolveColors : nullptr, resolveMask, renderArrayLen);\n",
            ),
            (
                "    _diagLastRpLay = (enc->_colorAttachments[0]) ? enc->_colorAttachments[0]->_layout : 0u;\n"
                "    return enc;\n",
                "    _diagLastRpLay = (enc->_colorAttachments[0]) ? enc->_colorAttachments[0]->_layout : 0u;\n"
                "    if (x1e3dClearPso != nil) {\n"
                "        [enc setRenderPipelineState:x1e3dClearPso];\n"
                "        if (!x1e3dClearIsZero) {\n"
                "            [enc setFragmentBytes:x1e3dClearRgba length:sizeof(x1e3dClearRgba) atIndex:0];\n"
                "        }\n"
                "        [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];\n"
                "        enc->_pipeline = nil;\n"
                "        enc->_pipelineStateDirty = YES;\n"
                "        if (!x1e3dClearIsZero) {\n"
                "            enc->_slots->fragmentBuffers[0] = nil;\n"
                "            enc->_slots->fragmentTransientBuffers[0] = nil;\n"
                "            enc->_slots->fragmentOffsets[0] = 0;\n"
                "            enc->_slots->fragmentSizes[0] = 0;\n"
                "            enc->_fsBufMask &= ~1u;\n"
                "            enc->_fsDirtyBufMask |= 1u;\n"
                "            enc->_hasEmittedFsBindless = NO;\n"
                "            enc->_lastFsBindlessPso = nil;\n"
                "            enc->_fsBindlessDirty = YES;\n"
                "        }\n"
                "    }\n"
                "    return enc;\n",
            ),
            (
                "        if (![self _flushPendingIndexedDraws]) return;\n"
                "        const int32_t rc = nm_v2_batch_barrier(_cmdBuf->_batch, fbFetchOnly ? 2u : 1u, 1u);\n"
                "        if (rc != NM_V2_OK) {\n"
                "            [self _recordError:rc message:@\"render memoryBarrier failed\"];\n"
                "            return;\n"
                "        }\n",
                "        if (![self _flushPendingIndexedDraws]) return;\n"
                "        if (fbFetchOnly && ((x1e_ws_trackA_flags() & 0x20u) != 0u) && nm_v2_is_window_server_proc()) {\n"
                "            if (_x1eFbfEverEmitted) {\n"
                "                _x1ePendingFbf = YES;\n"
                "                return;\n"
                "            }\n"
                "            _x1eFbfEverEmitted = YES;\n"
                "            _x1eDirtyRectCount = 0u;\n"
                "            _x1ePendingFbf = NO;\n"
                "        } else if (!fbFetchOnly) {\n"
                "            _x1ePendingFbf = NO;\n"
                "            _x1eDirtyRectCount = 0u;\n"
                "        }\n"
                "        const int32_t rc = nm_v2_batch_barrier(_cmdBuf->_batch, fbFetchOnly ? 2u : 1u, 1u);\n"
                "        if (rc != NM_V2_OK) {\n"
                "            [self _recordError:rc message:@\"render memoryBarrier failed\"];\n"
                "            return;\n"
                "        }\n",
            ),
            (
                "- (BOOL)_flushDrawStateAndCommitDraw:(const NmV2DrawBundle *)drawTail {\n"
                "    if (_ended || !_slots || !_cmdBuf || !_cmdBuf->_batch) return NO;\n"
                "    if (_pendingIndexedDrawCount > 0u && ![self _flushPendingIndexedDraws]) return NO;\n",
                "- (BOOL)_flushDrawStateAndCommitDraw:(const NmV2DrawBundle *)drawTail {\n"
                "    if (_ended || !_slots || !_cmdBuf || !_cmdBuf->_batch) return NO;\n"
                "    if (_pendingIndexedDrawCount > 0u && ![self _flushPendingIndexedDraws]) return NO;\n"
                "    if (((x1e_ws_trackA_flags() & 0x20u) != 0u) && nm_v2_is_window_server_proc()) {\n"
                "        const MTLScissorRect curSc = (_scissorCount == 1u)\n"
                "            ? _slots->scissors[0]\n"
                "            : MTLScissorRect{0u, 0u, (NSUInteger)_renderWidth, (NSUInteger)_renderHeight};\n"
                "        if (_x1ePendingFbf) {\n"
                "            BOOL overlaps = (_scissorCount != 1u);\n"
                "            if (!overlaps) {\n"
                "                const NSUInteger ax0 = curSc.x, ay0 = curSc.y;\n"
                "                const NSUInteger ax1 = ax0 + curSc.width, ay1 = ay0 + curSc.height;\n"
                "                for (uint32_t ri = 0u; ri < _x1eDirtyRectCount; ++ri) {\n"
                "                    const MTLScissorRect &dr = _x1eDirtyRects[ri];\n"
                "                    if (ax0 < dr.x + dr.width && dr.x < ax1 && ay0 < dr.y + dr.height && dr.y < ay1) {\n"
                "                        overlaps = YES;\n"
                "                        break;\n"
                "                    }\n"
                "                }\n"
                "            }\n"
                "            _x1ePendingFbf = NO;\n"
                "            if (overlaps) {\n"
                "                const int32_t brc = nm_v2_batch_barrier(_cmdBuf->_batch, 2u, 1u);\n"
                "                if (brc != NM_V2_OK) {\n"
                "                    [self _recordError:brc message:@\"deferred fb-fetch barrier failed\"];\n"
                "                    return NO;\n"
                "                }\n"
                "                _x1eDirtyRectCount = 0u;\n"
                "            }\n"
                "        }\n"
                "        if (_x1eDirtyRectCount < 8u) {\n"
                "            _x1eDirtyRects[_x1eDirtyRectCount++] = curSc;\n"
                "        } else {\n"
                "            MTLScissorRect &u = _x1eDirtyRects[7];\n"
                "            const NSUInteger x0 = (curSc.x < u.x) ? curSc.x : u.x;\n"
                "            const NSUInteger y0 = (curSc.y < u.y) ? curSc.y : u.y;\n"
                "            const NSUInteger x1 = ((curSc.x + curSc.width) > (u.x + u.width)) ? (curSc.x + curSc.width) : (u.x + u.width);\n"
                "            const NSUInteger y1 = ((curSc.y + curSc.height) > (u.y + u.height)) ? (curSc.y + curSc.height) : (u.y + u.height);\n"
                "            u = MTLScissorRect{x0, y0, x1 - x0, y1 - y0};\n"
                "        }\n"
                "    }\n",
            ),
            (
                "    if (_cmdBuf && _cmdBuf->_batch) {\n"
                "        const int32_t rc = nm_v2_batch_end_render_pass(_cmdBuf->_batch);\n"
                "        if (rc != NM_V2_OK) {\n"
                "            [self _recordError:rc message:@\"nm_v2_batch_end_render_pass failed\"];\n"
                "        }\n"
                "    }\n",
                "    if (_cmdBuf && _cmdBuf->_batch) {\n"
                "        const int32_t rc = nm_v2_batch_end_render_pass(_cmdBuf->_batch);\n"
                "        if (rc != NM_V2_OK) {\n"
                "            [self _recordError:rc message:@\"nm_v2_batch_end_render_pass failed\"];\n"
                "        }\n"
                "        if (_cmdBuf->_x1ePassTsArmed && _cmdBuf->_x1ePassTsCount < 128u) {\n"
                "            NMV2DeviceState *tsSt = nm_v2_state(_cmdBuf->_device);\n"
                "            if (tsSt && tsSt->_x1ePassTsBuf) {\n"
                "                const NmV2ResourceInfo tres = tsSt->_x1ePassTsBuf->_res;\n"
                "                const uint32_t pidx = _cmdBuf->_x1ePassTsCount++;\n"
                "                nm_v2_batch_barrier(_cmdBuf->_batch, 1u, 0u);\n"
                "                nm_v2_batch_write_timestamp(_cmdBuf->_batch, tres.token_id, tres.token_generation,\n"
                "                                            tres.token_kind, tres.token_flags, (uint64_t)pidx * 16u + 8u);\n"
                "            }\n"
                "        }\n"
                "    }\n",
            ),
        ],
    )

    print("==> All Track A patches applied cleanly!")


if __name__ == "__main__":
    main()
