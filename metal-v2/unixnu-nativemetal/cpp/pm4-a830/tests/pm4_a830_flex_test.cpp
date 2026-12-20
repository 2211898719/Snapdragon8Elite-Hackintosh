// SPDX-License-Identifier: BSD-2-Clause-Patent
// fix13 Stage 1 §2A/§2E: A830 FlexRender/GMEM planner host tests.
#include "pm4_a830/pm4_a830_cabi.h"
#include "native_metal/command_batch.h"
#include "nmv2_pm4_a830.h"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unistd.h>
#include <vector>

#include "nmv2_device_caps.h"

namespace {

enum class ExpectMode { Gmem, Sysmem };

struct PassCase {
    const char *name;
    uint32_t width;
    uint32_t height;
    uint16_t colorFmt;
    uint32_t colorBpp;
    uint32_t sampleCount;
    uint16_t loadAction;
    bool hasDepth;
    uint32_t draws;
    bool hasPipeline;
    bool blend;
    bool fbFetch;
    ExpectMode expect;
};

template <typename T>
uint32_t append_payload(std::vector<uint8_t> &payload, const T &v) {
    while ((payload.size() & 7u) != 0u) payload.push_back(0u);
    const uint32_t off = static_cast<uint32_t>(payload.size());
    const uint8_t *p = reinterpret_cast<const uint8_t *>(&v);
    payload.insert(payload.end(), p, p + sizeof(T));
    return off;
}

struct BatchBuilder {
    std::vector<NmCommandRecord> cmds;
    std::vector<NmResourceDescriptor> resources;
    std::vector<uint8_t> payload;

    void add_resource(uint64_t va, uint64_t size, uint16_t fmt, uint32_t w, uint32_t h, uint32_t stride) {
        NmResourceDescriptor rd{};
        rd.token.id = static_cast<uint64_t>(resources.size() + 1u);
        rd.token.generation = 1u;
        rd.token.kind = NM_RES_TEXTURE_2D;
        rd.gpu_addr.va = va;
        rd.gpu_addr.address_space_generation = 1u;
        rd.gpu_addr.size_bytes = size;
        rd.gpu_addr.align_bytes = 4096u;
        rd.layout = NM_LAYOUT_LINEAR;
        rd.pixel_format = fmt;
        rd.width = w;
        rd.height = h;
        rd.stride_bytes = stride;
        resources.push_back(rd);
    }

    void add_cmd(uint16_t opcode, uint32_t pay_off, uint32_t pay_bytes,
                 uint64_t a0 = 0, uint64_t a1 = 0, uint64_t a2 = 0) {
        NmCommandRecord c{};
        c.opcode = opcode;
        c.payload_offset = pay_off;
        c.payload_bytes = pay_bytes;
        c.inline_args[0] = a0;
        c.inline_args[1] = a1;
        c.inline_args[2] = a2;
        cmds.push_back(c);
    }

    std::vector<uint8_t> finalize() {
        const uint32_t header_size = sizeof(NmCommandBatchHeader);
        const uint32_t commands_off = (header_size + 7u) & ~7u;
        const uint32_t commands_bytes = static_cast<uint32_t>(cmds.size() * sizeof(NmCommandRecord));
        const uint32_t resources_off = (commands_off + commands_bytes + 7u) & ~7u;
        const uint32_t resources_bytes = static_cast<uint32_t>(resources.size() * sizeof(NmResourceDescriptor));
        const uint32_t payload_off = (resources_off + resources_bytes + 7u) & ~7u;
        const uint32_t total = (payload_off + static_cast<uint32_t>(payload.size()) + 3u) & ~3u;
        std::vector<uint8_t> out(total, 0u);
        NmCommandBatchHeader h{};
        h.magic = NM_COMMAND_BATCH_MAGIC;
        h.abi_major = NM_COMMAND_BATCH_ABI_MAJOR;
        h.abi_minor = NM_COMMAND_BATCH_ABI_MINOR;
        h.total_bytes = total;
        h.header_bytes = sizeof(NmCommandBatchHeader);
        h.backend_kind = NM_BACKEND_XNU_ADRENO;
        h.address_space_generation = 1u;
        h.batch_id = 1u;
        h.command_count = static_cast<uint32_t>(cmds.size());
        h.resource_count = static_cast<uint32_t>(resources.size());
        h.commands_offset = commands_off;
        h.commands_bytes = commands_bytes;
        h.resources_offset = resources_off;
        h.resources_bytes = resources_bytes;
        h.relocs_offset = resources_off + resources_bytes;
        h.relocs_bytes = 0u;
        h.fences_offset = h.relocs_offset;
        h.fences_bytes = 0u;
        h.payload_offset = payload_off;
        h.payload_bytes = static_cast<uint32_t>(payload.size());
        std::memcpy(out.data(), &h, sizeof(h));
        if (commands_bytes) std::memcpy(out.data() + commands_off, cmds.data(), commands_bytes);
        if (resources_bytes) std::memcpy(out.data() + resources_off, resources.data(), resources_bytes);
        if (!payload.empty()) std::memcpy(out.data() + payload_off, payload.data(), payload.size());
        h.checksum = nm_command_batch_compute_checksum(out.data(), out.size());
        std::memcpy(out.data(), &h, sizeof(h));
        return out;
    }
};

bool run_case(const PassCase &tc) {
    BatchBuilder bb;
    const uint32_t stride = (((tc.width + 15u) & ~15u) * tc.colorBpp);
    const uint64_t size = static_cast<uint64_t>(stride) * ((static_cast<uint64_t>(tc.height) + 3ULL) & ~3ULL);
    bb.add_resource(0x10000000ULL, size, tc.colorFmt, tc.width, tc.height, stride);

    NmRenderPassBeginPayload rp{};
    rp.color_count = 1u;
    rp.has_depth_stencil = tc.hasDepth ? 1u : 0u;
    rp.render_width = tc.width;
    rp.render_height = tc.height;
    rp.sample_count = tc.sampleCount ? tc.sampleCount : 1u;
    rp.render_mode = NM_RENDER_MODE_GMEM;
    rp.colors[0].va = 0x10000000ULL;
    rp.colors[0].size_bytes = size;
    rp.colors[0].width = tc.width;
    rp.colors[0].height = tc.height;
    rp.colors[0].stride_bytes = stride;
    rp.colors[0].pixel_format = tc.colorFmt;
    rp.colors[0].layout = NM_LAYOUT_LINEAR;
    rp.colors[0].load_action = tc.loadAction;
    rp.colors[0].store_action = NM_STORE_ACTION_STORE;
    rp.colors[0].sample_count = tc.sampleCount ? tc.sampleCount : 1u;

    if (tc.hasDepth) {
        const uint32_t dst = 12800u;
        const uint64_t dsize = static_cast<uint64_t>(dst) * ((tc.height + 3ULL) & ~3ULL);
        bb.add_resource(0x20000000ULL, dsize, NM_FMT_DEPTH32_FLOAT, tc.width, tc.height, dst);
        rp.depth_stencil.va = 0x20000000ULL;
        rp.depth_stencil.size_bytes = dsize;
        rp.depth_stencil.width = tc.width;
        rp.depth_stencil.height = tc.height;
        rp.depth_stencil.stride_bytes = dst;
        rp.depth_stencil.pixel_format = NM_FMT_DEPTH32_FLOAT;
        rp.depth_stencil.layout = NM_LAYOUT_LINEAR;
        rp.depth_stencil.load_action = NM_LOAD_ACTION_CLEAR;
        rp.depth_stencil.store_action = NM_STORE_ACTION_STORE;
        rp.depth_stencil.sample_count = 1u;
    }
    const uint32_t rp_off = append_payload(bb.payload, rp);
    bb.add_cmd(NM_CMD_BEGIN_PASS, rp_off, static_cast<uint32_t>(sizeof(rp)));

    if (tc.hasPipeline) {
        NmRenderPipelinePayload pl{};
        pl.vs_va = 0x100000ULL;
        pl.fs_va = 0x200000ULL;
        pl.vs_instrlen = 1u;
        pl.fs_instrlen = 1u;
        pl.vs_full_regs = 16u;
        pl.fs_full_regs = 16u;
        pl.vs_out_count = 1u;
        pl.color_write_mask = 0xFu;
        pl.blend_enable = tc.blend ? 1u : 0u;
        pl.mrt0_format = tc.colorFmt;
        pl.fs_flags = tc.fbFetch ? (1u << 8u) : 0u;
        pl.ps_output_regid = 0u;
        pl.sample_count = tc.sampleCount ? tc.sampleCount : 1u;
        const uint32_t pl_off = append_payload(bb.payload, pl);
        bb.add_cmd(NM_CMD_BIND_RENDER_PIPELINE, pl_off, static_cast<uint32_t>(sizeof(pl)));
    }
    for (uint32_t i = 0u; i < tc.draws; ++i) {
        bb.add_cmd(NM_CMD_DRAW_PRIMITIVES, 0u, 0u, NM_PRIM_TRIANGLE_LIST, (uint64_t)3ULL << 32u, 1ULL);
    }
    bb.add_cmd(NM_CMD_END_PASS, 0u, 0u);

    auto bytes = bb.finalize();
    nm_pm4_a830_reset_pass_emit_stats();
    NmPm4SegmentedResult res{};
    const NmEmitStatus rc = nm_pm4_a830_emit_batch_inprocess(bytes.data(), bytes.size(), 0u, nullptr, &res);
    NmPm4PassEmitStats stats{};
    nm_pm4_a830_get_pass_emit_stats(&stats);
    const bool ok = tc.expect == ExpectMode::Gmem
        ? (stats.gmem_emitted == 1ULL && stats.sysmem_emitted == 0ULL)
        : (stats.sysmem_emitted == 1ULL && stats.gmem_emitted == 0ULL);
    if (!ok) {
        std::fprintf(stderr, "[FAIL] %s: rc=%d gmem=%llu sysmem=%llu detail=%s\n",
                     tc.name, static_cast<int>(rc),
                     static_cast<unsigned long long>(stats.gmem_emitted),
                     static_cast<unsigned long long>(stats.sysmem_emitted),
                     nm_pm4_a830_last_error_detail() ? nm_pm4_a830_last_error_detail() : "");
    } else {
        std::printf("[PASS] %s: gmem=%llu sysmem=%llu (rc=%d)\n", tc.name,
                    static_cast<unsigned long long>(stats.gmem_emitted),
                    static_cast<unsigned long long>(stats.sysmem_emitted), static_cast<int>(rc));
    }
    nm_pm4_a830_result_free(&res);
    return ok;
}

} // namespace

/* fix14 R3 P0 (4 Carbon diff review): `validate_surface` must size a block-compressed surface by
 * BLOCK ROWS. A page-tight ASTC BO used to be rejected because the end offset multiplied the TEXEL
 * height instead of ceil(height / block_h) - a 4x..12x overshoot. */
static bool run_astc_surface_case(const char *name, uint32_t fmt,
                                  uint32_t w, uint32_t h,
                                  uint32_t stride, uint64_t boSize, bool expectOk) {
    nmv2_bo_t bo{};
    bo.handle = 1ULL;
    bo.iova = 0x20000000ULL;
    bo.size = boSize;
    nmv2_surface_desc_t surf{};
    surf.bo = &bo;
    surf.offset = 0ULL;
    surf.width = w;
    surf.height = h;
    surf.depth = 1u;
    surf.stride_bytes = stride;
    surf.format = (nmv2_pixel_format_t)fmt;
    surf.sample_count = 1u;
    surf.mip_levels = 1u;
    surf.array_layers = 1u;
    surf.tiled = 0u;
    uint32_t desc[NMV2_A830_TEX_DESC_DWORDS]{};
    const nmv2_status_t st = nmv2_pm4_pack_tex_desc_a830(&surf, desc);
    const bool ok = (st == NMV2_OK) == expectOk;
    std::printf("[%s] %s: pack rc=%d (%ux%u stride=%u bo=%llu expect_ok=%d)\n",
                ok ? "PASS" : "FAIL", name, (int)st, w, h, stride,
                (unsigned long long)boSize, (int)expectOk);
    return ok;
}

/* fix15a 变更1 host seams (declared in pm4_a830_cabi.h / nmv2_pm4_a830.h under NM_V2_HOST_TEST). */
extern "C" void nmv2_a830_test_reset_env_caches(void);
extern "C" int nmv2_a830_test_barrier_wfi_kept(void);
extern "C" int nmv2_a830_test_force_1x_ds_sysmem(void);
extern "C" int nmv2_a830_test_barrier_wfi_kept_from(const char *keep, const char *drop);
extern "C" int nmv2_a830_test_force_1x_ds_sysmem_from(const char *force);
extern "C" void nmv2_pm4_test_reset_env_caches(void);
extern "C" bool nmv2_pm4_test_post_blit_wfi_enabled(void);

static void set_or_unset(const char *name, const char *value) {
    if (value) setenv(name, value, 1);
    else unsetenv(name);
}

static void reset_switch_caches(void) {
    nmv2_a830_test_reset_env_caches();
    nmv2_pm4_test_reset_env_caches();
}

/* fix15a 单测 1 (`bo_align_and_uav_wfi_defaults`, WFI half - the BO-align half lives in
 * rust/native-metal-v2-ffi/src/lib.rs::fix15a_bo_alloc_defaults_to_4kib_and_env_parity):
 * a pure UAV barrier keeps `CP_WAIT_FOR_IDLE` (and therefore `barrier_wfi_done`) by default, and
 * only `NM_V2_A830_BARRIER_DROP_WFI=1` omits it; KEEP always wins over DROP. */
static int run_case_uav_wfi_defaults() {
    int failures = 0;
    auto check = [&](const char *what, int got, int want) {
        if (got != want) {
            std::fprintf(stderr, "[FAIL] bo_align_and_uav_wfi_defaults: %s = %d (want %d)\n",
                         what, got, want);
            ++failures;
        }
    };
    check("table default(keep=NULL,drop=NULL)", nmv2_a830_test_barrier_wfi_kept_from(nullptr, nullptr), 1);
    check("table keep=1", nmv2_a830_test_barrier_wfi_kept_from("1", nullptr), 1);
    check("table drop=1", nmv2_a830_test_barrier_wfi_kept_from(nullptr, "1"), 0);
    check("table keep=1+drop=1 (KEEP wins)", nmv2_a830_test_barrier_wfi_kept_from("1", "1"), 1);
    check("table keep=0+drop=0", nmv2_a830_test_barrier_wfi_kept_from("0", "0"), 1);

    set_or_unset("NM_V2_A830_BARRIER_KEEP_WFI", nullptr);
    set_or_unset("NM_V2_A830_BARRIER_DROP_WFI", nullptr);
    reset_switch_caches();
    check("cached default", nmv2_a830_test_barrier_wfi_kept(), 1);
    set_or_unset("NM_V2_A830_BARRIER_DROP_WFI", "1");
    reset_switch_caches();
    check("cached DROP=1", nmv2_a830_test_barrier_wfi_kept(), 0);
    set_or_unset("NM_V2_A830_BARRIER_KEEP_WFI", "1");
    reset_switch_caches();
    check("cached KEEP=1 + DROP=1", nmv2_a830_test_barrier_wfi_kept(), 1);

    /* fix15a R2 [P1-1]: emission-level proof. A bare buffer-only UAV barrier
     * (src_stages = 0, dst_stages = 0, res_hints = NM_BUFFER bit 4) lands exactly in the
     * `pure_uche_sp` branch of pm4_a830_cabi.cpp (legacy_pure_buf form), which emits
     * EV_CACHE_CLEAN + EV_CACHE_INVALIDATE7 + CP_WAIT_MEM_WRITES and, only by default, the
     * `CP_WAIT_FOR_IDLE`. Assert the strict delta instead of the old `0/0` false positive. */
    auto wfis_with_env = [](const char *drop) -> int {
        set_or_unset("NM_V2_A830_BARRIER_KEEP_WFI", nullptr);
        set_or_unset("NM_V2_A830_BARRIER_DROP_WFI", drop);
        reset_switch_caches();
        BatchBuilder bb;
        bb.add_cmd(NM_CMD_BARRIER, 0u, 0u, 0ULL /*src_stages*/, 0ULL /*dst_stages*/,
                   4ULL /*res_hints: buffers*/);
        auto bytes = bb.finalize();
        NmPm4SegmentedResult res{};
        const NmEmitStatus rc = nm_pm4_a830_emit_batch_inprocess(bytes.data(), bytes.size(), 0u, nullptr, &res);
        int wfis = 0;
        int waitMemWrites = 0;
        if (rc == NM_EMIT_OK) {
            /* PM4 header decode per nmv2_pm4_type7_header()/type-4 layout: type-7 = 0x70000000 |
             * count | parity<<15 | opcode<<16 | parity<<23 (opcode 7 bits, count = payload dwords). */
            for (uint32_t i = 0u; i < res.word_count; ++i) {
                const uint32_t hdr = res.words[i];
                const uint32_t type = (hdr >> 28u) & 0xFu;
                if (type == 7u) {
                    const uint32_t opcode = (hdr >> 16u) & 0x7Fu;
                    const uint32_t payload = hdr & 0x3FFFu;
                    if (opcode == NMV2_CP_WAIT_FOR_IDLE) ++wfis;
                    if (opcode == NMV2_CP_WAIT_MEM_WRITES) ++waitMemWrites;
                    i += payload;
                } else if (type == 4u) {
                    i += ((hdr >> 23u) & 0x1Fu);   /* (dwords including header) - 1 */
                }
            }
        } else {
            std::fprintf(stderr, "[FAIL] bo_align_and_uav_wfi_defaults: barrier batch rc=%d detail=%s\n",
                         static_cast<int>(rc),
                         nm_pm4_a830_last_error_detail() ? nm_pm4_a830_last_error_detail() : "");
        }
        nm_pm4_a830_result_free(&res);
        /* The branch marker: exactly one CP_WAIT_MEM_WRITES in both modes proves we are inside
         * `pure_uche_sp`; without it the WFI delta would be meaningless. */
        if (waitMemWrites != 1) {
            std::fprintf(stderr, "[FAIL] bo_align_and_uav_wfi_defaults: pure_uche_sp not hit "
                                 "(CP_WAIT_MEM_WRITES=%d)\n", waitMemWrites);
            wfis = -1000;
        }
        return wfis;
    };
    const int wfiDefault = wfis_with_env(nullptr);
    const int wfiDrop = wfis_with_env("1");
    if (wfiDefault != wfiDrop + 1) {
        std::fprintf(stderr, "[FAIL] bo_align_and_uav_wfi_defaults: WFI default=%d, drop=%d "
                             "(want default == drop + 1)\n", wfiDefault, wfiDrop);
        ++failures;
    } else {
        std::printf("[PASS] bo_align_and_uav_wfi_defaults: pure_uche_sp WFI default=%d drop=%d "
                    "(env table green)\n", wfiDefault, wfiDrop);
    }
    set_or_unset("NM_V2_A830_BARRIER_KEEP_WFI", nullptr);
    set_or_unset("NM_V2_A830_BARRIER_DROP_WFI", nullptr);
    reset_switch_caches();
    return failures;
}

/* fix15a 单测 2 (`b3a_1x_ds_gmem_preserved_and_b2_no_per_blit_wfi`): a `1x` depth/stencil pass keeps
 * GMEM by default (no extra DDR DS BO), and the per-blit post `CP_WAIT_FOR_IDLE` is off by default;
 * both fix14 behaviours stay reachable through their explicit env switches. */
static int run_case_b3a_b2_defaults() {
    int failures = 0;
    /* B2: default OFF (fix13 parity), opt-in through the env, and the pure table. */
    set_or_unset("NM_V2_POST_BLIT_WFI", nullptr);
    reset_switch_caches();
    if (nmv2_pm4_test_post_blit_wfi_enabled()) {
        std::fprintf(stderr, "[FAIL] b3a_1x_ds_gmem_preserved_and_b2_no_per_blit_wfi: "
                             "post-blit WFI must default OFF\n");
        ++failures;
    }
    set_or_unset("NM_V2_POST_BLIT_WFI", "1");
    reset_switch_caches();
    if (!nmv2_pm4_test_post_blit_wfi_enabled()) {
        std::fprintf(stderr, "[FAIL] b3a_1x_ds_gmem_preserved_and_b2_no_per_blit_wfi: "
                             "NM_V2_POST_BLIT_WFI=1 must re-arm the fence\n");
        ++failures;
    }
    set_or_unset("NM_V2_POST_BLIT_WFI", nullptr);
    reset_switch_caches();

    /* B3a: 1x persistent DS at 1280x720 (12 bins, 2 draws - no bin/replay cap) stays GMEM. */
    PassCase ds1x{"b3a_1x_ds_persist_default_gmem", 1280, 720, NM_FMT_BGRA8_UNORM, 4, 1,
                  NM_LOAD_ACTION_CLEAR, true, 2, false, false, false, ExpectMode::Gmem};
    if (!run_case(ds1x)) ++failures;
    if (nmv2_a830_test_force_1x_ds_sysmem() != 0) {
        std::fprintf(stderr, "[FAIL] b3a_1x_ds_gmem_preserved_and_b2_no_per_blit_wfi: "
                             "1x DS SYSMEM demotion must default OFF\n");
        ++failures;
    }
    /* Opt-in restores the fix14 rule (persistent 1x DS -> SYSMEM). */
    setenv("NM_V2_FORCE_1X_DS_SYSMEM", "1", 1);
    reset_switch_caches();
    if (nmv2_a830_test_force_1x_ds_sysmem() != 1) {
        std::fprintf(stderr, "[FAIL] b3a_1x_ds_gmem_preserved_and_b2_no_per_blit_wfi: "
                             "NM_V2_FORCE_1X_DS_SYSMEM=1 must arm the demotion\n");
        ++failures;
    }
    PassCase ds1xForced{"b3a_1x_ds_persist_forced_sysmem", 1280, 720, NM_FMT_BGRA8_UNORM, 4, 1,
                        NM_LOAD_ACTION_CLEAR, true, 2, false, false, false, ExpectMode::Sysmem};
    if (!run_case(ds1xForced)) ++failures;
    unsetenv("NM_V2_FORCE_1X_DS_SYSMEM");
    reset_switch_caches();
    if (nmv2_a830_test_force_1x_ds_sysmem_from(nullptr) != 0 ||
        nmv2_a830_test_force_1x_ds_sysmem_from("1") != 1 ||
        nmv2_a830_test_force_1x_ds_sysmem_from("0") != 0) {
        std::fprintf(stderr, "[FAIL] b3a_1x_ds_gmem_preserved_and_b2_no_per_blit_wfi: env table\n");
        ++failures;
    }
    if (failures == 0) {
        std::printf("[PASS] b3a_1x_ds_gmem_preserved_and_b2_no_per_blit_wfi: "
                    "1x DS stays GMEM by default, per-blit WFI off by default\n");
    }
    return failures;
}

/* fix15b §二/§三 unit 2 (`caps_remain_honest_apple_families_false`).
 *
 * fix15b Q2 adds a WindowServer-only Apple3 opt-in at the **ObjC** layer. That is allowed only as long as
 * the shared caps layer stays honest, so this pins it directly against `nmv2_caps_supports_family()`:
 * Apple1..9 (1001..1009) - including the 1003 value the ObjC gate may relax - and every unknown family
 * answer NO regardless of the Metal3 flag, the real Common/Mac families keep answering YES, and Metal3
 * strictly follows its flag. Nothing here grants a family, and `nmv2_device_caps.c` is unmodified. */
static int run_case_caps_honest_apple_families(void) {
    int fails = 0;

    bool apple_all_no = true;
    for (uint64_t fam = 1001; fam <= 1009; ++fam) {
        if (nmv2_caps_supports_family(fam, true) || nmv2_caps_supports_family(fam, false)) {
            apple_all_no = false;
        }
    }
    if (!apple_all_no) {
        std::printf("caps apple1..9 must stay unsupported\n");
        ++fails;
    }
    /* Unknown / out-of-range families are never promoted to supported. */
    if (nmv2_caps_supports_family(1010, true) || nmv2_caps_supports_family(0, true) ||
        nmv2_caps_supports_family(9001, true) || nmv2_caps_supports_family(0xFFFFFFFFull, true)) {
        std::printf("caps unknown family must be unsupported\n");
        ++fails;
    }
    /* The families Adreno really emulates keep answering YES. */
    if (!(nmv2_caps_supports_family(3001, true) && nmv2_caps_supports_family(3002, true) &&
          nmv2_caps_supports_family(3003, true) && nmv2_caps_supports_family(2001, true) &&
          nmv2_caps_supports_family(2002, true))) {
        std::printf("caps common/mac families must stay supported\n");
        ++fails;
    }
    /* Metal3 follows its own flag only. */
    if (!nmv2_caps_supports_family(5001, true) || nmv2_caps_supports_family(5001, false)) {
        std::printf("caps Metal3 family must follow enable_metal3\n");
        ++fails;
    }
    /* Report the staging gates the shipped build compiles with, without asserting a value the Stage C
     * merge is allowed to flip: the framebuffer-fetch bit is a Stage C macro gate, and Apple3 is refused
     * because of the missing TBDR/MSAA raster path, not because of this bit. */
    nmv2_caps_features_t feat{};
    nmv2_caps_get_features(&feat);
    std::printf("caps_remain_honest_apple_families_false: apple1_9_no=%d unknown_no=1 common_yes=1 "
                "metal3_follows_flag=1 fb_fetch_gate=%d programmable_blending_gate=%d\n",
                apple_all_no ? 1 : 0, feat.framebuffer_read ? 1 : 0, feat.programmable_blending ? 1 : 0);
    return fails;
}

int main() {
    int astcFailures = 0;
    /* ASTC 4x4 @256x256: 64 blocks/row * 16B = 1024B pitch, 64 block rows -> exactly 64 KiB. */
    if (!run_astc_surface_case("astc_4x4_page_tight_256x256", NMV2_FMT_ASTC_4X4_LDR,
                               256u, 256u, 1024u, 64ULL * 1024ULL, true)) ++astcFailures;
    /* ASTC 8x8 @256x128: 32 blocks/row * 16B = 512B pitch, 16 block rows -> exactly 8 KiB. */
    if (!run_astc_surface_case("astc_8x8_page_tight_256x128", NMV2_FMT_ASTC_8X8_LDR,
                               256u, 128u, 512u, 8ULL * 1024ULL, true)) ++astcFailures;
    /* Sub-block-row pitch is still a genuine rejection. */
    if (!run_astc_surface_case("astc_4x4_pitch_too_small", NMV2_FMT_ASTC_4X4_LDR,
                               256u, 256u, 1008u, 64ULL * 1024ULL, false)) ++astcFailures;
    if (astcFailures != 0) {
        std::printf("pm4_a830_flex_test: astc failures=%d\n", astcFailures);
        return 1;
    }
    const PassCase cases[] = {
        {"flex_clear_2draws_3200x2136_bgra8", 3200, 2136, NM_FMT_BGRA8_UNORM, 4, 1,
         NM_LOAD_ACTION_CLEAR, false, 2, false, false, false, ExpectMode::Gmem},
        {"flex_load_fbfetch_1draw_3200x2136", 3200, 2136, NM_FMT_BGRA8_UNORM, 4, 1,
         NM_LOAD_ACTION_LOAD, false, 1, true, false, true, ExpectMode::Gmem},
        {"flex_load_5blend_3200x2136", 3200, 2136, NM_FMT_BGRA8_UNORM, 4, 1,
         NM_LOAD_ACTION_LOAD, false, 5, true, true, false, ExpectMode::Gmem},
        {"flex_load_1opaque_3200x2136", 3200, 2136, NM_FMT_BGRA8_UNORM, 4, 1,
         NM_LOAD_ACTION_LOAD, false, 1, false, false, false, ExpectMode::Sysmem},
        {"flex_replay_cap_20bins_x200_ds", 3200, 2136, NM_FMT_BGRA8_UNORM, 4, 1,
         NM_LOAD_ACTION_CLEAR, true, 200, false, false, false, ExpectMode::Sysmem},
        {"flex_msaa4_rgba16f_30bins", 3200, 2136, NM_FMT_RGBA16_FLOAT, 8, 4,
         NM_LOAD_ACTION_CLEAR, false, 1, false, false, false, ExpectMode::Gmem},
    };
    int failures = 0;
    for (const auto &c : cases) {
        if (!run_case(c)) ++failures;
    }
    failures += run_case_uav_wfi_defaults();
    failures += run_case_b3a_b2_defaults();
    failures += run_case_caps_honest_apple_families();
    std::printf("pm4_a830_flex_test: failures=%d\n", failures);
    return failures == 0 ? 0 : 1;
}
