#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Optimize NativeAdrenoMetalV2 user-space commit hotspots identified in WindowServer scroll profile:
#   1. pm4-a740 IbWriter: O(1) open-addressing hash table for per-segment BO ref deduplication
#      (has_bo_ref / add_bo_ref), eliminating O(N) linear scans per draw.
#   2. pm4-a740 IbWriter: batch capacity check + memcpy in emit_pkt4 / emit_pkt7 / emit_raw_words.
#   3. metal-plan batch_builder: zero-copy fast path in fuse_legal_intra_cb_gmem_passes when no
#      adjacent EndPass+BeginPass exists, plus boxing the oversized BindRenderPipeline variant so
#      Vec<PlannedOp> stops moving/copying kilobytes per draw op.
#   4. metal-plan ResourceLeaseSet::add: single BTreeMap lookup + early return when access_mask
#      is already covered (avoids double lookup & redundant tx_undo pushes).

from pathlib import Path
import sys

ROOT = Path(sys.argv[1]) if len(sys.argv) > 1 else Path.home() / "x1e-native-metal/src"


def patch_file(rel: str, marker: str, replacements: list[tuple[str, str]]) -> None:
    p = ROOT / rel
    text = p.read_text()
    if marker in text:
        print(f"[skip] {rel} already patched")
        return
    for old, new in replacements:
        if old not in text:
            raise SystemExit(f"[ERROR] target snippet not found in {rel}:\n{old[:200]}")
        if text.count(old) != 1:
            raise SystemExit(f"[ERROR] target snippet matched {text.count(old)} times in {rel}")
        text = text.replace(old, new, 1)
    p.write_text(text)
    print(f"[ok]   {rel}")


# 1. ib_writer.hpp
patch_file(
    "cpp/pm4-a740/include/pm4_a740/ib_writer.hpp",
    "kBoRefHashSize",
    [
        (
            "    bool pass_unsplittable_ = false;\n"
            "    PersistentComputeState compute_state_{};\n"
            "};",
            "    bool pass_unsplittable_ = false;\n"
            "    PersistentComputeState compute_state_{};\n"
            "    // X1E perf opt: O(1) open-addressing BO ref dedup per segment (epoch-cleared, zero alloc).\n"
            "    static constexpr uint32_t kBoRefHashSize = 512u;\n"
            "    struct BoRefHashSlot {\n"
            "        uint64_t id = 0;\n"
            "        uint32_t generation = 0;\n"
            "        uint32_t epoch = 0;\n"
            "    };\n"
            "    BoRefHashSlot bo_ref_hash_[kBoRefHashSize]{};\n"
            "    uint32_t bo_ref_hash_epoch_ = 0;\n"
            "    bool bo_ref_hash_overflow_ = false;\n"
            "};",
        )
    ],
)

# 2. ib_writer.cpp
patch_file(
    "cpp/pm4-a740/src/ib_writer.cpp",
    "bo_ref_hash_epoch_",
    [
        (
            "    segment_open_ = true;\n"
            "    hw_3d_init_emitted_ = false;\n"
            "    current_segment_ib2_dwords_ = 0;",
            "    segment_open_ = true;\n"
            "    hw_3d_init_emitted_ = false;\n"
            "    current_segment_ib2_dwords_ = 0;\n"
            "    bo_ref_hash_epoch_ += 1u;\n"
            "    if (bo_ref_hash_epoch_ == 0u) {\n"
            "        std::memset(bo_ref_hash_, 0, sizeof(bo_ref_hash_));\n"
            "        bo_ref_hash_epoch_ = 1u;\n"
            "    }\n"
            "    bo_ref_hash_overflow_ = false;",
        ),
        (
            "bool IbWriter::has_bo_ref(const NmResourceToken &token) const {\n"
            "    if (!segment_open_ || batch_.segments.empty() || token.id == 0) {\n"
            "        return false;\n"
            "    }\n"
            "    const auto &seg = batch_.segments.back();\n"
            "    const uint32_t begin = seg.bo_ref_start;\n"
            "    const uint32_t end = seg.bo_ref_start + seg.bo_ref_count;\n"
            "    for (uint32_t i = begin; i < end; ++i) {\n"
            "        if (batch_.bo_refs[i].id == token.id && batch_.bo_refs[i].generation == token.generation) {\n"
            "            return true;\n"
            "        }\n"
            "    }\n"
            "    return false;\n"
            "}\n"
            "\n"
            "NmEmitStatus IbWriter::add_bo_ref(const NmResourceToken &token) {\n"
            "    if (!segment_open_ || batch_.segments.empty() || token.id == 0) {\n"
            "        return NM_EMIT_ERR_INVALID_ARGUMENT;\n"
            "    }\n"
            "    auto &seg = batch_.segments.back();\n"
            "    const uint32_t begin = seg.bo_ref_start;\n"
            "    const uint32_t end = seg.bo_ref_start + seg.bo_ref_count;\n"
            "    for (uint32_t i = begin; i < end; ++i) {\n"
            "        if (batch_.bo_refs[i].id == token.id && batch_.bo_refs[i].generation == token.generation) {\n"
            "            return NM_EMIT_OK;\n"
            "        }\n"
            "    }\n"
            "    if (seg.bo_ref_count >= limits_.max_bo_refs_per_ib) {\n"
            "        return in_pass() ? NM_EMIT_ERR_UNSPLITTABLE_PASS : NM_EMIT_ERR_OUT_OF_CAPACITY;\n"
            "    }\n"
            "    batch_.bo_refs.push_back(token);\n"
            "    seg.bo_ref_count += 1;\n"
            "    return NM_EMIT_OK;\n"
            "}",
            "static inline uint32_t bo_ref_hash_slot(const NmResourceToken &token, uint32_t mask) {\n"
            "    uint64_t h = (token.id * 0x9E3779B97F4A7C15ULL) ^\n"
            "                 (static_cast<uint64_t>(token.generation) * 0xBF58476D1CE4E5B9ULL);\n"
            "    h ^= h >> 32;\n"
            "    return static_cast<uint32_t>(h) & mask;\n"
            "}\n"
            "\n"
            "bool IbWriter::has_bo_ref(const NmResourceToken &token) const {\n"
            "    if (!segment_open_ || batch_.segments.empty() || token.id == 0) {\n"
            "        return false;\n"
            "    }\n"
            "    if (!bo_ref_hash_overflow_) {\n"
            "        const uint32_t mask = kBoRefHashSize - 1u;\n"
            "        uint32_t idx = bo_ref_hash_slot(token, mask);\n"
            "        for (uint32_t probe = 0; probe < kBoRefHashSize; ++probe) {\n"
            "            const auto &slot = bo_ref_hash_[idx];\n"
            "            if (slot.epoch != bo_ref_hash_epoch_) {\n"
            "                return false;\n"
            "            }\n"
            "            if (slot.id == token.id && slot.generation == token.generation) {\n"
            "                return true;\n"
            "            }\n"
            "            idx = (idx + 1u) & mask;\n"
            "        }\n"
            "        return false;\n"
            "    }\n"
            "    const auto &seg = batch_.segments.back();\n"
            "    const uint32_t begin = seg.bo_ref_start;\n"
            "    const uint32_t end = seg.bo_ref_start + seg.bo_ref_count;\n"
            "    for (uint32_t i = begin; i < end; ++i) {\n"
            "        if (batch_.bo_refs[i].id == token.id && batch_.bo_refs[i].generation == token.generation) {\n"
            "            return true;\n"
            "        }\n"
            "    }\n"
            "    return false;\n"
            "}\n"
            "\n"
            "NmEmitStatus IbWriter::add_bo_ref(const NmResourceToken &token) {\n"
            "    if (!segment_open_ || batch_.segments.empty() || token.id == 0) {\n"
            "        return NM_EMIT_ERR_INVALID_ARGUMENT;\n"
            "    }\n"
            "    auto &seg = batch_.segments.back();\n"
            "    if (!bo_ref_hash_overflow_) {\n"
            "        const uint32_t mask = kBoRefHashSize - 1u;\n"
            "        uint32_t idx = bo_ref_hash_slot(token, mask);\n"
            "        for (uint32_t probe = 0; probe < kBoRefHashSize; ++probe) {\n"
            "            auto &slot = bo_ref_hash_[idx];\n"
            "            if (slot.epoch != bo_ref_hash_epoch_) {\n"
            "                if (seg.bo_ref_count >= limits_.max_bo_refs_per_ib) {\n"
            "                    return in_pass() ? NM_EMIT_ERR_UNSPLITTABLE_PASS : NM_EMIT_ERR_OUT_OF_CAPACITY;\n"
            "                }\n"
            "                slot.id = token.id;\n"
            "                slot.generation = token.generation;\n"
            "                slot.epoch = bo_ref_hash_epoch_;\n"
            "                batch_.bo_refs.push_back(token);\n"
            "                seg.bo_ref_count += 1;\n"
            "                if (seg.bo_ref_count >= (kBoRefHashSize / 2u)) {\n"
            "                    bo_ref_hash_overflow_ = true;\n"
            "                }\n"
            "                return NM_EMIT_OK;\n"
            "            }\n"
            "            if (slot.id == token.id && slot.generation == token.generation) {\n"
            "                return NM_EMIT_OK;\n"
            "            }\n"
            "            idx = (idx + 1u) & mask;\n"
            "        }\n"
            "        bo_ref_hash_overflow_ = true;\n"
            "    }\n"
            "    const uint32_t begin = seg.bo_ref_start;\n"
            "    const uint32_t end = seg.bo_ref_start + seg.bo_ref_count;\n"
            "    for (uint32_t i = begin; i < end; ++i) {\n"
            "        if (batch_.bo_refs[i].id == token.id && batch_.bo_refs[i].generation == token.generation) {\n"
            "            return NM_EMIT_OK;\n"
            "        }\n"
            "    }\n"
            "    if (seg.bo_ref_count >= limits_.max_bo_refs_per_ib) {\n"
            "        return in_pass() ? NM_EMIT_ERR_UNSPLITTABLE_PASS : NM_EMIT_ERR_OUT_OF_CAPACITY;\n"
            "    }\n"
            "    batch_.bo_refs.push_back(token);\n"
            "    seg.bo_ref_count += 1;\n"
            "    return NM_EMIT_OK;\n"
            "}",
        ),
        (
            "NmEmitStatus IbWriter::emit_pkt4(uint32_t reg, const uint32_t *values, uint32_t count) {\n"
            "    // pm4_pkt4_hdr takes uint16_t reg offset; reject reg > 0xFFFFu instead of silently truncating.\n"
            "    if (reg == 0 || reg > 0xFFFFu || count == 0 || count >= 0x7Fu || !values) {\n"
            "        return NM_EMIT_ERR_INVALID_ARGUMENT;\n"
            "    }\n"
            "    const uint32_t hdr = pm4_pkt4_hdr(static_cast<uint16_t>(reg), static_cast<uint16_t>(count));\n"
            "    NmEmitStatus st = push_word(hdr);\n"
            "    if (st != NM_EMIT_OK) return st;\n"
            "    for (uint32_t i = 0; i < count; ++i) {\n"
            "        st = push_word(values[i]);\n"
            "        if (st != NM_EMIT_OK) return st;\n"
            "    }\n"
            "    return NM_EMIT_OK;\n"
            "}",
            "NmEmitStatus IbWriter::emit_pkt4(uint32_t reg, const uint32_t *values, uint32_t count) {\n"
            "    // pm4_pkt4_hdr takes uint16_t reg offset; reject reg > 0xFFFFu instead of silently truncating.\n"
            "    if (reg == 0 || reg > 0xFFFFu || count == 0 || count >= 0x7Fu || !values) {\n"
            "        return NM_EMIT_ERR_INVALID_ARGUMENT;\n"
            "    }\n"
            "    if (!segment_open_ || batch_.segments.empty()) {\n"
            "        return NM_EMIT_ERR_INVALID_ARGUMENT;\n"
            "    }\n"
            "    auto &seg = batch_.segments.back();\n"
            "    const uint32_t total = 1u + count;\n"
            "    if (segment_bo_dwords(static_cast<uint64_t>(seg.word_count) + total,\n"
            "                          current_segment_ib2_dwords_) > limits_.max_dwords_per_ib) {\n"
            "        return NM_EMIT_ERR_OUT_OF_CAPACITY;\n"
            "    }\n"
            "    const uint32_t hdr = pm4_pkt4_hdr(static_cast<uint16_t>(reg), static_cast<uint16_t>(count));\n"
            "    const size_t old_sz = batch_.words.size();\n"
            "    batch_.words.resize(old_sz + total);\n"
            "    uint32_t *dst = batch_.words.data() + old_sz;\n"
            "    dst[0] = hdr;\n"
            "    std::memcpy(dst + 1, values, static_cast<size_t>(count) * sizeof(uint32_t));\n"
            "    seg.word_count += total;\n"
            "    return NM_EMIT_OK;\n"
            "}",
        ),
        (
            "NmEmitStatus IbWriter::emit_pkt7(enum adreno_pm4_type3_packets opcode,\n"
            "                                 const uint32_t *payload, uint32_t count) {\n"
            "    if (count > 0x3FFFu || (count > 0 && !payload)) {\n"
            "        return NM_EMIT_ERR_INVALID_ARGUMENT;\n"
            "    }\n"
            "    const uint32_t hdr = pm4_pkt7_hdr(static_cast<uint8_t>(opcode), static_cast<uint16_t>(count));\n"
            "    NmEmitStatus st = push_word(hdr);\n"
            "    if (st != NM_EMIT_OK) return st;\n"
            "    for (uint32_t i = 0; i < count; ++i) {\n"
            "        st = push_word(payload[i]);\n"
            "        if (st != NM_EMIT_OK) return st;\n"
            "    }\n"
            "    return NM_EMIT_OK;\n"
            "}",
            "NmEmitStatus IbWriter::emit_pkt7(enum adreno_pm4_type3_packets opcode,\n"
            "                                 const uint32_t *payload, uint32_t count) {\n"
            "    if (count > 0x3FFFu || (count > 0 && !payload)) {\n"
            "        return NM_EMIT_ERR_INVALID_ARGUMENT;\n"
            "    }\n"
            "    if (!segment_open_ || batch_.segments.empty()) {\n"
            "        return NM_EMIT_ERR_INVALID_ARGUMENT;\n"
            "    }\n"
            "    auto &seg = batch_.segments.back();\n"
            "    const uint32_t total = 1u + count;\n"
            "    if (segment_bo_dwords(static_cast<uint64_t>(seg.word_count) + total,\n"
            "                          current_segment_ib2_dwords_) > limits_.max_dwords_per_ib) {\n"
            "        return NM_EMIT_ERR_OUT_OF_CAPACITY;\n"
            "    }\n"
            "    const uint32_t hdr = pm4_pkt7_hdr(static_cast<uint8_t>(opcode), static_cast<uint16_t>(count));\n"
            "    const size_t old_sz = batch_.words.size();\n"
            "    batch_.words.resize(old_sz + total);\n"
            "    uint32_t *dst = batch_.words.data() + old_sz;\n"
            "    dst[0] = hdr;\n"
            "    if (count > 0) {\n"
            "        std::memcpy(dst + 1, payload, static_cast<size_t>(count) * sizeof(uint32_t));\n"
            "    }\n"
            "    seg.word_count += total;\n"
            "    return NM_EMIT_OK;\n"
            "}",
        ),
        (
            "NmEmitStatus IbWriter::emit_raw_words(const uint32_t *words, uint32_t count) {\n"
            "    if (count == 0) {\n"
            "        return NM_EMIT_OK;\n"
            "    }\n"
            "    if (!words) {\n"
            "        return NM_EMIT_ERR_INVALID_ARGUMENT;\n"
            "    }\n"
            "    for (uint32_t i = 0; i < count; ++i) {\n"
            "        NmEmitStatus st = push_word(words[i]);\n"
            "        if (st != NM_EMIT_OK) {\n"
            "            return st;\n"
            "        }\n"
            "    }\n"
            "    return NM_EMIT_OK;\n"
            "}",
            "NmEmitStatus IbWriter::emit_raw_words(const uint32_t *words, uint32_t count) {\n"
            "    if (count == 0) {\n"
            "        return NM_EMIT_OK;\n"
            "    }\n"
            "    if (!words || !segment_open_ || batch_.segments.empty()) {\n"
            "        return NM_EMIT_ERR_INVALID_ARGUMENT;\n"
            "    }\n"
            "    auto &seg = batch_.segments.back();\n"
            "    if (segment_bo_dwords(static_cast<uint64_t>(seg.word_count) + count,\n"
            "                          current_segment_ib2_dwords_) > limits_.max_dwords_per_ib) {\n"
            "        return NM_EMIT_ERR_OUT_OF_CAPACITY;\n"
            "    }\n"
            "    const size_t old_sz = batch_.words.size();\n"
            "    batch_.words.resize(old_sz + count);\n"
            "    std::memcpy(batch_.words.data() + old_sz, words, static_cast<size_t>(count) * sizeof(uint32_t));\n"
            "    seg.word_count += count;\n"
            "    return NM_EMIT_OK;\n"
            "}",
        ),
    ],
)

# 3. metal-plan/src/batch_builder.rs
patch_file(
    "rust/metal-plan/src/batch_builder.rs",
    "struct BindRenderPipelineOp",
    [
        (
            "#[derive(Debug, Clone)]\n"
            "enum PlannedOp {\n"
            "    BeginPass {\n"
            "        pass_id: u32,\n"
            "        unsplittable: bool,\n"
            "        desc: Option<RenderPassDescriptor>,\n"
            "        array_len: u32,\n"
            "    },\n"
            "    EndPass {\n"
            "        pass_id: u32,\n"
            "    },\n"
            "    BindRenderPipeline {\n"
            "        pso: RenderPipelineState,\n"
            "        mrt_ext: Option<RenderPipelineMrtExt>,\n"
            "        linkage_ext: Option<NmRenderPipelineLinkageExtPayload>,\n"
            "        ext2: Option<NmRenderPipelineExt2Payload>,\n"
            "        ext2_bos: Vec<NmResourceToken>,\n"
            "        fill_mode: u32,\n"
            "        sds_va: u64,\n"
            "        sds_dwords: u32,\n"
            "        sds_bo: Option<NmResourceToken>,\n"
            "    },",
            "#[derive(Debug, Clone)]\n"
            "struct BindRenderPipelineOp {\n"
            "    pso: RenderPipelineState,\n"
            "    mrt_ext: Option<RenderPipelineMrtExt>,\n"
            "    linkage_ext: Option<NmRenderPipelineLinkageExtPayload>,\n"
            "    ext2: Option<NmRenderPipelineExt2Payload>,\n"
            "    ext2_bos: Vec<NmResourceToken>,\n"
            "    fill_mode: u32,\n"
            "    sds_va: u64,\n"
            "    sds_dwords: u32,\n"
            "    sds_bo: Option<NmResourceToken>,\n"
            "}\n"
            "\n"
            "#[derive(Debug, Clone)]\n"
            "enum PlannedOp {\n"
            "    BeginPass {\n"
            "        pass_id: u32,\n"
            "        unsplittable: bool,\n"
            "        desc: Option<RenderPassDescriptor>,\n"
            "        array_len: u32,\n"
            "    },\n"
            "    EndPass {\n"
            "        pass_id: u32,\n"
            "    },\n"
            "    BindRenderPipeline(Box<BindRenderPipelineOp>),",
        ),
        (
            "        self.ops.push(PlannedOp::BindRenderPipeline {\n"
            "            pso,\n"
            "            mrt_ext,\n"
            "            linkage_ext,\n"
            "            ext2,\n"
            "            ext2_bos,\n"
            "            fill_mode,\n"
            "            sds_va,\n"
            "            sds_dwords,\n"
            "            sds_bo,\n"
            "        });",
            "        self.ops.push(PlannedOp::BindRenderPipeline(Box::new(BindRenderPipelineOp {\n"
            "            pso,\n"
            "            mrt_ext,\n"
            "            linkage_ext,\n"
            "            ext2,\n"
            "            ext2_bos,\n"
            "            fill_mode,\n"
            "            sds_va,\n"
            "            sds_dwords,\n"
            "            sds_bo,\n"
            "        })));",
        ),
        (
            "                    PlannedOp::BindRenderPipeline { pso, .. } if scan_pid != 0 => {",
            "                    PlannedOp::BindRenderPipeline(b) if scan_pid != 0 => {\n"
            "                        let pso = &b.pso;",
        ),
        (
            "                PlannedOp::BindRenderPipeline {\n"
            "                    pso,\n"
            "                    mrt_ext,\n"
            "                    linkage_ext,\n"
            "                    ext2,\n"
            "                    ext2_bos,\n"
            "                    fill_mode,\n"
            "                    sds_va,\n"
            "                    sds_dwords,\n"
            "                    sds_bo,\n"
            "                } => {",
            "                PlannedOp::BindRenderPipeline(b) => {\n"
            "                    let BindRenderPipelineOp {\n"
            "                        pso,\n"
            "                        mrt_ext,\n"
            "                        linkage_ext,\n"
            "                        ext2,\n"
            "                        ext2_bos,\n"
            "                        fill_mode,\n"
            "                        sds_va,\n"
            "                        sds_dwords,\n"
            "                        sds_bo,\n"
            "                    } = *b;",
        ),
        (
            "            PlannedOp::BindRenderPipeline { pso, ext2_bos, .. } => {",
            "            PlannedOp::BindRenderPipeline(b) => {\n"
            "                let pso = &b.pso;\n"
            "                let ext2_bos = &b.ext2_bos;",
        ),
        (
            "    // Keep fused GMEM tile-replay bodies strictly within safe op/draw AND tile-multiplied IB budgets.\n"
            "    const MAX_FUSED_PASS_OPS: usize = 192;\n"
            "    const MAX_FUSED_PASS_DRAWS: usize = 48;\n"
            "\n"
            "    let orig = core::mem::take(ops);",
            "    // Keep fused GMEM tile-replay bodies strictly within safe op/draw AND tile-multiplied IB budgets.\n"
            "    const MAX_FUSED_PASS_OPS: usize = 192;\n"
            "    const MAX_FUSED_PASS_DRAWS: usize = 48;\n"
            "\n"
            "    // X1E perf opt: zero-alloc fast path when no adjacent EndPass + BeginPass exists.\n"
            "    let mut has_adjacent_passes = false;\n"
            "    for w in ops.windows(2) {\n"
            "        if matches!(\n"
            "            (&w[0], &w[1]),\n"
            "            (PlannedOp::EndPass { .. }, PlannedOp::BeginPass { desc: Some(_), .. })\n"
            "        ) {\n"
            "            has_adjacent_passes = true;\n"
            "            break;\n"
            "        }\n"
            "    }\n"
            "    if !has_adjacent_passes {\n"
            "        return 0;\n"
            "    }\n"
            "\n"
            "    let orig = core::mem::take(ops);",
        ),
        (
            "        let mut merged_desc = d1.clone();\n"
            "        let mut merged_unspl = unspl1;\n"
            "        let mut merged_body: Vec<PlannedOp> = p1_body.to_vec();",
            "        // X1E perf opt: if the immediately following op is not another BeginPass, skip cloning p1_body.\n"
            "        if !matches!(orig.get(end1 + 1), Some(PlannedOp::BeginPass { desc: Some(_), .. })) {\n"
            "            out.extend_from_slice(&orig[idx..=end1]);\n"
            "            idx = end1 + 1;\n"
            "            continue;\n"
            "        }\n"
            "        let mut merged_desc = d1.clone();\n"
            "        let mut merged_unspl = unspl1;\n"
            "        let mut merged_body: Vec<PlannedOp> = p1_body.to_vec();",
        ),
    ],
)

# 4. metal-plan/src/resource.rs
patch_file(
    "rust/metal-plan/src/resource.rs",
    "prev_mask & access_mask",
    [
        (
            "    pub fn add(&mut self, token: NmResourceToken, access_mask: u32) {\n"
            "        let key = (token.id, token.generation);\n"
            "        if self.tx_active {\n"
            "            let prev = self.leases.get(&key).copied();\n"
            "            self.tx_undo.push((key, prev));\n"
            "        }\n"
            "        self.leases\n"
            "            .entry(key)\n"
            "            .and_modify(|(_, mask)| *mask |= access_mask)\n"
            "            .or_insert((token, access_mask));\n"
            "    }",
            "    pub fn add(&mut self, token: NmResourceToken, access_mask: u32) {\n"
            "        let key = (token.id, token.generation);\n"
            "        if let Some((_, mask)) = self.leases.get_mut(&key) {\n"
            "            let prev_mask = *mask;\n"
            "            if (prev_mask & access_mask) == access_mask {\n"
            "                return;\n"
            "            }\n"
            "            if self.tx_active {\n"
            "                self.tx_undo.push((key, Some((token, prev_mask))));\n"
            "            }\n"
            "            *mask = prev_mask | access_mask;\n"
            "        } else {\n"
            "            if self.tx_active {\n"
            "                self.tx_undo.push((key, None));\n"
            "            }\n"
            "            self.leases.insert(key, (token, access_mask));\n"
            "        }\n"
            "    }",
        )
    ],
)
