#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "santoni_gpu_graphics.h"
#include "santoni_gpu_raster_batch.h"
#include "santoni_gpu_raster_rules.h"

static uint32_t parity(uint32_t v)
{
    uint32_t p = 1;
    for (; v; v >>= 1) p ^= v & 1u;
    return p;
}

static uint32_t pkt4(uint32_t reg, uint32_t n)
{
    return 0x40000000u | n | (parity(n) << 7) | (reg << 8) | (parity(reg) << 27);
}

static uint32_t pkt7(uint32_t op, uint32_t n)
{
    return 0x70000000u | n | (parity(n) << 15) | (op << 16) | (parity(op) << 23);
}

struct ib_builder {
    uint32_t *words;
    uint32_t pos;
    uint32_t cap;
};

static void emit(struct ib_builder *b, uint32_t w)
{
    assert(b->pos < b->cap);
    b->words[b->pos++] = w;
}

static void emit_r64(struct ib_builder *b, uint32_t idx, uint32_t lo, uint32_t hi)
{
    emit(b, pkt4(raster_rules[idx].reg, 2));
    emit(b, lo);
    emit(b, hi);
}
#define EMIT_R64(b, name, lo, hi) emit_r64((b), R_##name, (lo), (hi))

static uint64_t ir3_cat0_nop(uint32_t rpt, bool sy, bool ss)
{
    return ((uint64_t)rpt << 40) | ((uint64_t)(ss ? 1 : 0) << 44) | ((uint64_t)(sy ? 1 : 0) << 60);
}

static uint64_t ir3_cat0_end(void)
{
    return UINT64_C(0x0300000000000000);
}

static uint64_t ir3_cat0_br(uint32_t p0_comp, int32_t offset)
{
    return UINT64_C(0x0080000000000000) | ((uint64_t)p0_comp << 53) | (uint32_t)offset;
}

static uint64_t ir3_cat0_kill(uint32_t p0_comp)
{
    return UINT64_C(0x0280000000000000) | ((uint64_t)p0_comp << 53);
}

/* cat1 mov/cov GPR -> GPR */
static uint64_t ir3_cat1_mov_gpr(uint32_t dst, uint32_t src, uint32_t src_type, uint32_t dst_type, uint32_t rpt, bool sr)
{
    return UINT64_C(0x2000000000000000) |
        ((uint64_t)src_type << 50) | ((uint64_t)dst_type << 46) |
        ((uint64_t)(sr ? 1 : 0) << 43) | ((uint64_t)rpt << 40) |
        ((uint64_t)dst << 32) | (src & 0xffu);
}

/* cat1 mov immediate -> GPR */
static uint64_t ir3_cat1_mov_imm(uint32_t dst, uint32_t imm32, uint32_t src_type, uint32_t dst_type)
{
    return UINT64_C(0x2040000000000000) |
        ((uint64_t)src_type << 50) | ((uint64_t)dst_type << 46) |
        ((uint64_t)dst << 32) | imm32;
}

/* cat2: opc relative to 0x40000000<<? In ir3: cat=2 (0x40<<56), opc bits [58:53]? No: bit 53..58 (0x00200000..). */
static uint64_t ir3_cat2(uint64_t base_op, uint32_t dst, uint32_t src1, uint32_t src2, bool full, bool dst_conv, bool ei, bool sy, bool ss)
{
    return base_op |
        ((uint64_t)(sy ? 1 : 0) << 60) |
        ((uint64_t)(full ? 1 : 0) << 52) |
        ((uint64_t)(ei ? 1 : 0) << 47) |
        ((uint64_t)(dst_conv ? 1 : 0) << 46) |
        ((uint64_t)(ss ? 1 : 0) << 44) |
        ((uint64_t)dst << 32) |
        ((uint64_t)(src2 & 0xffffu) << 16) |
        (src1 & 0xffffu);
}

static uint64_t ir3_cat3(uint64_t base_op, uint32_t dst, uint32_t s1, uint32_t s2, uint32_t s3, bool dst_conv, bool ss)
{
    return base_op |
        ((uint64_t)s2 << 47) |
        ((uint64_t)(dst_conv ? 1 : 0) << 46) |
        ((uint64_t)(ss ? 1 : 0) << 44) |
        ((uint64_t)dst << 32) |
        ((uint64_t)(s3 & 0x1fffu) << 16) |
        (s1 & 0x1fffu);
}

static uint64_t ir3_cat4(uint64_t base_op, uint32_t dst, uint32_t src1, bool full, bool dst_conv, bool ss)
{
    return base_op |
        ((uint64_t)(full ? 1 : 0) << 52) |
        ((uint64_t)(dst_conv ? 1 : 0) << 46) |
        ((uint64_t)(ss ? 1 : 0) << 44) |
        ((uint64_t)dst << 32) |
        (src1 & 0xffffu);
}

static uint64_t ir3_cat5_sam(uint32_t dst, uint32_t wrmask, uint32_t type, uint32_t tex, uint32_t samp, uint32_t src1, bool full, bool sy)
{
    return UINT64_C(0xa0c0000000000000) |
        ((uint64_t)(sy ? 1 : 0) << 60) |
        ((uint64_t)type << 44) |
        ((uint64_t)wrmask << 40) |
        ((uint64_t)dst << 32) |
        ((uint64_t)tex << 25) |
        ((uint64_t)samp << 21) |
        ((uint64_t)src1 << 1) |
        (full ? 1u : 0u);
}

static void write_ir3(uint32_t *dst, const uint64_t *insns, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        dst[i * 2 + 0] = (uint32_t)(insns[i] & 0xffffffffu);
        dst[i * 2 + 1] = (uint32_t)(insns[i] >> 32);
    }
}

static void test_v17_flush_only_batch(void)
{
    uint32_t root_words[128] = {0};
    struct ib_builder b = {root_words, 0, 128};

    /* SET_BIN_DATA (0x6c) bypass = 1 */
    emit(&b, pkt7(0x6c, 5));
    emit(&b, 1); emit(&b, 0); emit(&b, 0); emit(&b, 0); emit(&b, 0);

    /* SET_DRAW_STATE reset 2 groups */
    emit(&b, pkt7(0x43, 6));
    emit(&b, 0x20000u); emit(&b, 0); emit(&b, 0);
    emit(&b, 0x40000u); emit(&b, 0); emit(&b, 0);

    /* CP_EVENT_WRITE: CACHE_FLUSH_TS (0x1d) -> RW BO at 0x1400000 */
    emit(&b, pkt7(0x46, 4));
    emit(&b, 0x1du); emit(&b, 0x1400000u); emit(&b, 0); emit(&b, 1);

    /* WAIT_FOR_IDLE */
    emit(&b, pkt7(0x26, 0));

    /* Clean-context emit_mrt(nr_cbufs=0) writes RB_MRT_0_BASE=0 + PC_CCU_INVALIDATE_DEPTH(24) */
    emit(&b, pkt4(0xe155u, 2));
    emit(&b, 0u); emit(&b, 0u);
    emit(&b, pkt7(0x46, 1));
    emit(&b, 24u);

    struct sgpu_graphics_snapshot snap = {
        .source_va = 0x1201000u,
        .gpu_va = 0x1600000u,
        .bytes = b.pos * 4u,
        .words = root_words,
    };
    struct sgpu_graphics_command cmd = {
        .gpu_va = 0x1600000u,
        .bytes = b.pos * 4u,
    };
    struct sgpu_graphics_range ranges[2] = {
        {.handle = 1, .gpu_va = 0x1400000u, .bytes = 4096u, .flags = SGPU_GRAPHICS_RW},
        {.handle = 2, .gpu_va = 0x1500000u, .bytes = 4096u, .flags = SGPU_GRAPHICS_RO},
    };
    struct sgpu_raster_context ctx;
    bool ok = sgpu_raster_prepare_batch(&ctx, SGPU_GRAPHICS_VM_LEGACY, &snap, 1, &cmd, 1, ranges, 2);
    if (!ok) {
        fprintf(stderr, "v17 failed: err=%u fail_reg=0x%x fail_op=0x%x fail_info=0x%x bypass=%u\n",
            ctx.error, ctx.fail_reg, ctx.fail_op, ctx.fail_info, ctx.bypass);
    }
    assert(ok && ctx.error == RASTER_OK && ctx.draws == 0 && ctx.clears == 0);
    assert(sgpu_raster_validate_batch(&ctx, SGPU_GRAPHICS_VM_LEGACY, &snap, 1, &cmd, 1, ranges, 2));

    /* Negative 1: same flush writing into RO BO must fail */
    root_words[15] = 0x1500000u;
    assert(!sgpu_raster_prepare_batch(&ctx, SGPU_GRAPHICS_VM_LEGACY, &snap, 1, &cmd, 1, ranges, 2));

    /* Negative 2: CACHE_FLUSH_TS without bypass mode (remove 0x6c -> replace with CP_NOP) must fail */
    root_words[15] = 0x1400000u;
    root_words[0] = pkt7(0x10, 5);
    assert(!sgpu_raster_prepare_batch(&ctx, SGPU_GRAPHICS_VM_LEGACY, &snap, 1, &cmd, 1, ranges, 2));
    assert(ctx.error == RASTER_CONTROL);

    printf("PASS: test_v17_flush_only_batch\n");
}

static void emit_r(struct ib_builder *b, uint32_t idx, uint32_t val)
{
    emit(b, pkt4(raster_rules[idx].reg, 1));
    emit(b, val);
}
#define EMIT_R(b, name, val) emit_r((b), R_##name, (val))

static void build_valid_draw_stream(
    uint32_t *ib_words, uint32_t *out_ib_bytes,
    uint32_t *vs_words, uint32_t *fs_words,
    bool enable_depth, bool enable_stencil,
    uint32_t mrt_va, uint32_t tex_va, uint32_t depth_va, uint32_t stencil_va,
    uint32_t vbo_va, uint32_t ibo_va,
    uint32_t scissor_tl, uint32_t tex_miplvls, uint32_t samp_wrap_s,
    uint32_t vs_offset_va, uint32_t fs_offset_va)
{
    /* VS: reads r0.xy (pos in) + r1.xy (uv in), writes r2.xyzw (pos out) + r3.xy (uv out) */
    uint64_t vs_code[16];
    memset(vs_code, 0, sizeof(vs_code));
    vs_code[0] = ir3_cat2(UINT64_C(0x4000000000000000), 8, 0, 0x1000u, true, false, false, false, false); /* add.f r2.x, r0.x, c0.x */
    vs_code[1] = ir3_cat1_mov_gpr(9, 1, 1, 1, 0, false);   /* mov.f32f32 r2.y, r0.y */
    vs_code[2] = ir3_cat1_mov_imm(10, 0, 1, 1);             /* mov.f32f32 r2.z, 0 */
    vs_code[3] = ir3_cat1_mov_imm(11, 0x3f800000u, 1, 1);   /* mov.f32f32 r2.w, 1.0 */
    vs_code[4] = ir3_cat1_mov_gpr(12, 4, 1, 1, 1, true);    /* (rpt1)mov.f32f32 r3.x, (r)r1.x */
    vs_code[5] = ir3_cat0_nop(3, false, false);
    vs_code[6] = ir3_cat0_end();
    memset(vs_words, 0, 128);
    write_ir3(vs_words, vs_code, 7);

    /* FS: r0.xy is bary ij; bary.f r1.x/y (varyings 0,1), rcp r2.x, sam.f16 hr0.xyzw, (ss)cmps -> p0.x, br p0.x +2, kill, (sy)nop, mad.f16, nop, end */
    uint64_t fs_code[16];
    memset(fs_code, 0, sizeof(fs_code));
    fs_code[0] = ir3_cat2(UINT64_C(0x4720000000000000), 4, 0x2000u, 0u, true, false, false, false, false);
    fs_code[1] = ir3_cat2(UINT64_C(0x4720000000000000), 5, 0x2001u, 0u, true, false, true, false, false);
    fs_code[2] = ir3_cat0_nop(5, false, false);
    fs_code[3] = ir3_cat4(UINT64_C(0x8000000000000000), 8, 4u, true, false, false);
    fs_code[4] = ir3_cat5_sam(0, 0xfu, 0u, 0u, 0u, 4u, true, false);
    fs_code[5] = ir3_cat2(UINT64_C(0x40a0000000000000), 248, 0x2800u, 8u, true, false, false, false, true);
    fs_code[6] = ir3_cat0_br(0, 2);
    fs_code[7] = ir3_cat0_kill(0);
    fs_code[8] = ir3_cat0_nop(0, true, false);
    fs_code[9] = ir3_cat3(UINT64_C(0x6300000000000000), 0, 0, 1, 2, false, false);
    fs_code[10] = ir3_cat0_nop(3, false, false);
    fs_code[11] = ir3_cat0_end();
    memset(fs_words, 0, 128);
    write_ir3(fs_words, fs_code, 12);

    struct ib_builder b = {ib_words, 0, 2048};
    emit(&b, pkt7(0x6c, 5)); emit(&b, 1); emit(&b, 0); emit(&b, 0); emit(&b, 0); emit(&b, 0);
    emit(&b, pkt7(0x1d, 1)); emit(&b, 0);
    emit(&b, pkt7(0x64, 1)); emit(&b, 1);
    emit(&b, pkt7(0x43, 3)); emit(&b, 0x20000u); emit(&b, 0); emit(&b, 0);

    for (size_t i = 0; i < sizeof(raster_needed_draw) / sizeof(raster_needed_draw[0]); i++) {
        uint16_t idx = raster_needed_draw[i];
        if (raster_rules[idx].kind == SG_PM4_VALUE) {
            emit_r(&b, idx, raster_rules[idx].required_value);
        }
    }

    /* Viewport & Scissor (non-zero glScissor TL!) via CP_CONTEXT_REG_BUNCH (0x5c) */
    emit(&b, pkt7(0x5c, 22));
    emit(&b, raster_rules[R_GRAS_CL_CNTL].reg); emit(&b, 0x0101u);
    emit(&b, raster_rules[R_GRAS_VS_CL_CNTL].reg); emit(&b, 0x0u);
    emit(&b, raster_rules[R_GRAS_CNTL].reg); emit(&b, 0x00000001u);
    emit(&b, raster_rules[R_GRAS_CL_VPORT_XOFFSET_0].reg); emit(&b, 0x43b40000u);
    emit(&b, raster_rules[R_GRAS_CL_VPORT_XSCALE_0].reg); emit(&b, 0x43b40000u);
    emit(&b, raster_rules[R_GRAS_CL_VPORT_YOFFSET_0].reg); emit(&b, 0x44200000u);
    emit(&b, raster_rules[R_GRAS_CL_VPORT_YSCALE_0].reg); emit(&b, 0x44200000u);
    emit(&b, raster_rules[R_GRAS_CL_VPORT_ZOFFSET_0].reg); emit(&b, 0x3f000000u);
    emit(&b, raster_rules[R_GRAS_CL_VPORT_ZSCALE_0].reg); emit(&b, 0x3f000000u);
    emit(&b, raster_rules[R_GRAS_SU_CNTL].reg); emit(&b, 0x00000000u);
    emit(&b, raster_rules[R_GRAS_SU_DEPTH_BUFFER_INFO].reg); emit(&b, 0x00000000u);

    EMIT_R(&b, GRAS_SC_CNTL, 0u);
    EMIT_R(&b, GRAS_SC_SCREEN_SCISSOR_CNTL, 0u);
    EMIT_R(&b, GRAS_SC_SCREEN_SCISSOR_TL_0, 0u);
    EMIT_R(&b, GRAS_SC_SCREEN_SCISSOR_BR_0, 0x04ff02cfu);
    EMIT_R(&b, GRAS_SC_VIEWPORT_SCISSOR_TL_0, scissor_tl);
    EMIT_R(&b, GRAS_SC_VIEWPORT_SCISSOR_BR_0, 0x04ff02cfu);
    EMIT_R(&b, GRAS_SC_WINDOW_SCISSOR_TL, 0x00000000u);
    EMIT_R(&b, GRAS_SC_WINDOW_SCISSOR_BR, 0x04ff02cfu);

    /* RB target & blend */
    EMIT_R(&b, RB_CNTL, 0x20000u);
    EMIT_R(&b, RB_RENDER_CNTL, 0x0u);
    EMIT_R(&b, RB_RENDER_CONTROL0, 0x00000001u);
    EMIT_R(&b, RB_RENDER_CONTROL1, 0x0u);
    EMIT_R(&b, RB_FS_OUTPUT_CNTL, 0x1u);
    EMIT_R(&b, RB_RENDER_COMPONENTS, 0xfu);
    EMIT_R(&b, RB_MRT_0_CONTROL, 0x7e4u);
    EMIT_R(&b, RB_MRT_0_BLEND_CONTROL, 0x07060706u);
    EMIT_R(&b, RB_MRT_0_BUF_INFO, 0x00000032u);
    EMIT_R(&b, RB_MRT_0_PITCH, (720u * 4u) >> 6);
    EMIT_R(&b, RB_MRT_0_ARRAY_PITCH, (720u * 4u * 1280u) >> 6);
    EMIT_R(&b, RB_RESOLVE_CNTL_1, 0x00000000u);
    EMIT_R(&b, RB_RESOLVE_CNTL_2, 0x04ff02cfu);
    EMIT_R64(&b, RB_MRT_0_BASE_LO, mrt_va, 0u);
    EMIT_R(&b, RB_BLEND_CNTL, 0xffff0001u);
    EMIT_R(&b, SP_BLEND_CNTL, 0x00000101u);
    EMIT_R(&b, SP_FS_OUTPUT_CNTL, 0x1u);
    EMIT_R(&b, SP_FS_OUTPUT_0_REG, 0x100u);
    EMIT_R(&b, SP_FS_MRT_0_REG, 0x00000032u);

    /* Depth/Stencil */
    EMIT_R(&b, RB_DEPTH_PLANE_CNTL, 0u);
    EMIT_R(&b, RB_DEPTH_CNTL, enable_depth ? 0x0bu : 0x0u);
    EMIT_R(&b, RB_DEPTH_BUFFER_INFO, enable_depth ? 0x2u : 0x0u);
    EMIT_R64(&b, RB_DEPTH_BUFFER_BASE_LO, depth_va, 0u);
    EMIT_R(&b, RB_DEPTH_BUFFER_PITCH, (720u * 4u) >> 6);
    EMIT_R(&b, RB_DEPTH_BUFFER_ARRAY_PITCH, (720u * 4u * 1280u) >> 6);
    EMIT_R(&b, RB_STENCIL_CONTROL, enable_stencil ? 0x1u : 0x0u);
    EMIT_R(&b, RB_STENCIL_INFO, enable_stencil ? 0x1u : 0x0u);
    EMIT_R(&b, RB_STENCIL_BASE_LO, stencil_va);
    EMIT_R(&b, RB_STENCIL_BASE_HI, 0u);
    EMIT_R(&b, RB_STENCIL_PITCH, 768u >> 6);
    EMIT_R(&b, RB_STENCIL_ARRAY_PITCH, (768u * 1280u) >> 6);

    /* VFD 2 attributes */
    EMIT_R(&b, VFD_CONTROL_0, 2u);
    EMIT_R(&b, VFD_CONTROL_1, 0x00fcfcfcu);
    EMIT_R(&b, VFD_INDEX_OFFSET, 0u);
    EMIT_R(&b, VFD_INSTANCE_START_OFFSET, 0u);
    EMIT_R64(&b, VFD_FETCH_0_BASE_LO, vbo_va, 0u);
    EMIT_R(&b, VFD_FETCH_0_SIZE, 128u);
    EMIT_R(&b, VFD_FETCH_0_STRIDE, 16u);
    EMIT_R(&b, VFD_DECODE_0_INSTR, (1u << 30) | (0x67u << 20) | 0u);
    EMIT_R(&b, VFD_DECODE_0_STEP_RATE, 1u);
    EMIT_R(&b, VFD_DEST_CNTL_0_INSTR, (0u << 4) | 0x3u);
    EMIT_R64(&b, VFD_FETCH_1_BASE_LO, vbo_va + 0x202u, 0u);
    EMIT_R(&b, VFD_FETCH_1_SIZE, 128u);
    EMIT_R(&b, VFD_FETCH_1_STRIDE, 8u);
    EMIT_R(&b, VFD_DECODE_1_INSTR, (1u << 30) | (0x67u << 20) | 1u);
    EMIT_R(&b, VFD_DECODE_1_STEP_RATE, 1u);
    EMIT_R(&b, VFD_DEST_CNTL_1_INSTR, (4u << 4) | 0x3u);

    /* Shaders + VPC + PC + HLSQ */
    EMIT_R(&b, SP_PRIMITIVE_CNTL, 2u);
    EMIT_R(&b, SP_VS_OUT_0_REG, (8u | (0xfu << 8)) | ((12u | (0x3u << 8)) << 16));
    EMIT_R(&b, SP_VS_VPC_DST_0_REG, (0u << 8) | 2u);

    uint32_t vs_cfg = 1u;
    uint32_t fs_cfg = 1u | (2u << 1) | (63u << 8);
    EMIT_R(&b, HLSQ_VS_CONSTLEN, 2u);
    EMIT_R(&b, HLSQ_FS_CONSTLEN, 2u);
    EMIT_R(&b, HLSQ_VS_INSTRLEN, 1u);
    EMIT_R(&b, HLSQ_FS_INSTRLEN, 1u);
    EMIT_R(&b, HLSQ_VS_CONFIG, vs_cfg);
    EMIT_R(&b, SP_VS_CONFIG, vs_cfg);
    EMIT_R(&b, HLSQ_FS_CONFIG, fs_cfg);
    EMIT_R(&b, SP_FS_CONFIG, fs_cfg);
    EMIT_R(&b, HLSQ_VS_CNTL, 2u);
    EMIT_R(&b, HLSQ_FS_CNTL, 2u);
    EMIT_R(&b, SP_VS_CTRL_REG0, (4u << 10) | 0x2u);
    EMIT_R(&b, SP_FS_CTRL_REG0, (1u << 16) | (1u << 20) | (3u << 10) | (1u << 4) | 0x2u);

    EMIT_R(&b, HLSQ_CONTROL_0_REG, 0x881u);
    EMIT_R(&b, HLSQ_CONTROL_2_REG, 0xfcfcfcfcu);
    EMIT_R(&b, HLSQ_CONTROL_3_REG, 0xfcfcfc00u);
    EMIT_R(&b, HLSQ_CONTROL_4_REG, 0xfcfcfcfcu);
    EMIT_R(&b, VPC_CNTL_0, 0x10806u);
    EMIT_R(&b, VPC_PACK, 2u);
    EMIT_R(&b, VPC_VAR_0_DISABLE, ~0x3u);
    EMIT_R(&b, VPC_SO_BUF_CNTL, 0u);
    EMIT_R(&b, PC_PRIMITIVE_CNTL, 6u);

    EMIT_R64(&b, SP_VS_OBJ_START_LO, vs_offset_va, 0u);
    EMIT_R64(&b, SP_FS_OBJ_START_LO, fs_offset_va, 0u);
    EMIT_R(&b, TPL1_FS_TEX_COUNT, 1u);

    /* 1) VS constant c0..c3 */
    emit(&b, pkt7(0x30, 7));
    emit(&b, (1u << 22) | (8u << 18) | 0u);
    emit(&b, 1u); emit(&b, 0u);
    emit(&b, 0u); emit(&b, 0u); emit(&b, 0u); emit(&b, 0u);

    /* 2) VS shader load */
    emit(&b, pkt7(0x30, 3));
    emit(&b, (1u << 22) | (8u << 18) | (2u << 16));
    emit(&b, vs_offset_va); emit(&b, 0u);

    /* 3) FS shader load */
    emit(&b, pkt7(0x30, 3));
    emit(&b, (1u << 22) | (12u << 18) | (2u << 16));
    emit(&b, fs_offset_va); emit(&b, 0u);

    /* 4) FS sampler */
    emit(&b, pkt7(0x30, 7));
    emit(&b, (1u << 22) | (4u << 18) | 0u);
    emit(&b, 0u); emit(&b, 0u);
    emit(&b, (samp_wrap_s << 5) | (1u << 8) | (1u << 11));
    emit(&b, (0x3ffu << 8));
    emit(&b, 0u);
    emit(&b, 0u);

    /* 5) FS texture */
    emit(&b, pkt7(0x30, 15));
    emit(&b, (1u << 22) | (4u << 18) | 0u);
    emit(&b, 1u); emit(&b, 0u);
    uint32_t t0 = (0x30u << 22) | (tex_miplvls << 16) | (3u << 13) | (2u << 10) | (1u << 7) | (0u << 4);
    uint32_t t1 = (64u << 15) | 64u;
    uint32_t t2 = (2u << 29) | ((64u * 4u) << 7) | 2u;
    uint32_t t3 = 16u; /* 65536 */
    uint32_t t4 = tex_va;
    uint32_t t5 = (1u << 17);
    emit(&b, t0); emit(&b, t1); emit(&b, t2); emit(&b, t3);
    emit(&b, t4); emit(&b, t5);
    for (int k = 0; k < 6; k++) emit(&b, 0u);

    /* Indexed draw */
    emit(&b, pkt7(0x38, 7));
    emit(&b, (1u << 10) | 4u);
    emit(&b, 1u);
    emit(&b, 6u);
    emit(&b, 0u);
    emit(&b, ibo_va);
    emit(&b, 0u);
    emit(&b, 16u);

    *out_ib_bytes = b.pos * 4u;
}

static void test_gles_features_and_security(void)
{
    uint32_t ib_bytes = 0;
    uint32_t root_words[2048] = {0};
    uint32_t vs_words[32] = {0}, fs_words[32] = {0};

    /* SGPU_GRAPHICS_WIDE_VA = 0x02000000 .. 0x04000000 (private IBs at end: 0x03800000+) */
    const uint32_t slab_va = SGPU_GRAPHICS_WIDE_VA + 0x00100000u; /* 8MB RW slab */
    const uint32_t depth_bo = SGPU_GRAPHICS_WIDE_VA + 0x00900000u; /* 4MB RW depth */
    const uint32_t stencil_bo = SGPU_GRAPHICS_WIDE_VA + 0x00d00000u; /* 1MB RW stencil */
    const uint32_t ro_bo = SGPU_GRAPHICS_WIDE_VA + 0x00f00000u; /* 64KB RO VBO+IBO */
    const uint32_t priv_va = SGPU_GRAPHICS_WIDE_VA + SGPU_GRAPHICS_WIDE_PUBLIC_PAGES * SGPU_PAGE;

    const uint32_t mrt_va = slab_va;                  /* 720*4*1280 = 0x384000 */
    const uint32_t tex_va = slab_va + 0x00400000u;    /* disjoint inside same slab */
    const uint32_t vbo_va = ro_bo;
    const uint32_t ibo_va = ro_bo + 0x400u;

    struct sgpu_graphics_range ranges[4] = {
        {.handle = 10, .gpu_va = slab_va,    .bytes = 0x00800000u, .flags = SGPU_GRAPHICS_RW},
        {.handle = 11, .gpu_va = depth_bo,   .bytes = 0x00400000u, .flags = SGPU_GRAPHICS_RW},
        {.handle = 12, .gpu_va = stencil_bo, .bytes = 0x00100000u, .flags = SGPU_GRAPHICS_RW},
        {.handle = 13, .gpu_va = ro_bo,      .bytes = 0x00010000u, .flags = SGPU_GRAPHICS_RO},
    };

    build_valid_draw_stream(root_words, &ib_bytes, vs_words, fs_words,
        true, true, mrt_va, tex_va, depth_bo, stencil_bo, vbo_va, ibo_va,
        0x00100020u, 4u, 1u, SGPU_GRAPHICS_WIDE_VA + 0x2000u, SGPU_GRAPHICS_WIDE_VA + 0x3000u);

    struct sgpu_graphics_snapshot snaps[3] = {
        {.source_va = SGPU_GRAPHICS_WIDE_VA + 0x1000u, .gpu_va = priv_va,         .bytes = ib_bytes, .words = root_words},
        {.source_va = SGPU_GRAPHICS_WIDE_VA + 0x2000u, .gpu_va = priv_va + 0x1000u, .bytes = 128u,   .words = vs_words},
        {.source_va = SGPU_GRAPHICS_WIDE_VA + 0x3000u, .gpu_va = priv_va + 0x2000u, .bytes = 128u,   .words = fs_words},
    };
    struct sgpu_graphics_command cmd = {.gpu_va = priv_va, .bytes = ib_bytes};
    struct sgpu_raster_context ctx;
    bool ok = sgpu_raster_prepare_batch(&ctx, SGPU_GRAPHICS_VM_WIDE, snaps, 3, &cmd, 1, ranges, 4);
    if (!ok) {
        fprintf(stderr, "gles positive failed: err=%u fail_reg=0x%x fail_op=0x%x fail_info=0x%x\n",
            ctx.error, ctx.fail_reg, ctx.fail_op, ctx.fail_info);
    }
    assert(ok && ctx.draws == 1 && ctx.error == RASTER_OK);
    assert(sgpu_raster_validate_batch(&ctx, SGPU_GRAPHICS_VM_WIDE, snaps, 3, &cmd, 1, ranges, 4));

    /* Same-BO texture overlapping owned MRT0 is admitted for CoreAnimation backdrop/blur */
    build_valid_draw_stream(root_words, &ib_bytes, vs_words, fs_words,
        true, true, mrt_va, mrt_va + 0x10000u, depth_bo, stencil_bo, vbo_va, ibo_va,
        0x00100020u, 4u, 1u, SGPU_GRAPHICS_WIDE_VA + 0x2000u, SGPU_GRAPHICS_WIDE_VA + 0x3000u);
    assert(sgpu_raster_prepare_batch(&ctx, SGPU_GRAPHICS_VM_WIDE, snaps, 3, &cmd, 1, ranges, 4));
    assert(ctx.error == RASTER_OK);

    /* Negative B: Unowned depth buffer when depth enabled */
    build_valid_draw_stream(root_words, &ib_bytes, vs_words, fs_words,
        true, true, mrt_va, tex_va, SGPU_GRAPHICS_WIDE_VA + 0x01200000u, stencil_bo, vbo_va, ibo_va,
        0x00100020u, 4u, 1u, SGPU_GRAPHICS_WIDE_VA + 0x2000u, SGPU_GRAPHICS_WIDE_VA + 0x3000u);
    assert(!sgpu_raster_prepare_batch(&ctx, SGPU_GRAPHICS_VM_WIDE, snaps, 3, &cmd, 1, ranges, 4));
    assert(ctx.error == RASTER_TARGET);

    /* Negative C: Unowned stencil buffer when stencil enabled */
    build_valid_draw_stream(root_words, &ib_bytes, vs_words, fs_words,
        true, true, mrt_va, tex_va, depth_bo, SGPU_GRAPHICS_WIDE_VA + 0x01200000u, vbo_va, ibo_va,
        0x00100020u, 4u, 1u, SGPU_GRAPHICS_WIDE_VA + 0x2000u, SGPU_GRAPHICS_WIDE_VA + 0x3000u);
    assert(!sgpu_raster_prepare_batch(&ctx, SGPU_GRAPHICS_VM_WIDE, snaps, 3, &cmd, 1, ranges, 4));
    assert(ctx.error == RASTER_TARGET);

    /* Negative D: CLAMP_TO_BORDER (wrap_s = 3) must fail */
    build_valid_draw_stream(root_words, &ib_bytes, vs_words, fs_words,
        true, true, mrt_va, tex_va, depth_bo, stencil_bo, vbo_va, ibo_va,
        0x00100020u, 4u, 3u, SGPU_GRAPHICS_WIDE_VA + 0x2000u, SGPU_GRAPHICS_WIDE_VA + 0x3000u);
    assert(!sgpu_raster_prepare_batch(&ctx, SGPU_GRAPHICS_VM_WIDE, snaps, 3, &cmd, 1, ranges, 4));
    assert(ctx.error == RASTER_DESCRIPTOR);

    /* Negative E: Missing (ss) sync before reading r2.x (rcp dst) must fail */
    build_valid_draw_stream(root_words, &ib_bytes, vs_words, fs_words,
        true, true, mrt_va, tex_va, depth_bo, stencil_bo, vbo_va, ibo_va,
        0x00100020u, 4u, 1u, SGPU_GRAPHICS_WIDE_VA + 0x2000u, SGPU_GRAPHICS_WIDE_VA + 0x3000u);
    fs_words[5 * 2 + 1] &= ~(1u << (44 - 32)); /* strip (ss) on cmps.f */
    assert(!sgpu_raster_prepare_batch(&ctx, SGPU_GRAPHICS_VM_WIDE, snaps, 3, &cmd, 1, ranges, 4));
    assert(ctx.error == RASTER_SHADER);

    /* Negative F: Backward branch must fail */
    build_valid_draw_stream(root_words, &ib_bytes, vs_words, fs_words,
        true, true, mrt_va, tex_va, depth_bo, stencil_bo, vbo_va, ibo_va,
        0x00100020u, 4u, 1u, SGPU_GRAPHICS_WIDE_VA + 0x2000u, SGPU_GRAPHICS_WIDE_VA + 0x3000u);
    fs_words[6 * 2 + 0] = (uint32_t)-1; /* br p0.x, -1 */
    assert(!sgpu_raster_prepare_batch(&ctx, SGPU_GRAPHICS_VM_WIDE, snaps, 3, &cmd, 1, ranges, 4));
    assert(ctx.error == RASTER_SHADER);

    /* Negative G: CP_CONTEXT_REG_BUNCH (0x5c) trying protected register 0x100 */
    build_valid_draw_stream(root_words, &ib_bytes, vs_words, fs_words,
        true, true, mrt_va, tex_va, depth_bo, stencil_bo, vbo_va, ibo_va,
        0x00100020u, 4u, 1u, SGPU_GRAPHICS_WIDE_VA + 0x2000u, SGPU_GRAPHICS_WIDE_VA + 0x3000u);
    for (uint32_t i = 0; i < ib_bytes / 4; i++) {
        if (root_words[i] == raster_rules[R_GRAS_CL_CNTL].reg) { root_words[i] = 0x0100u; break; }
    }
    assert(!sgpu_raster_prepare_batch(&ctx, SGPU_GRAPHICS_VM_WIDE, snaps, 3, &cmd, 1, ranges, 4));

    /* Negative H: S2EN_BINDLESS=1 (bit 51 in sam) must fail */
    build_valid_draw_stream(root_words, &ib_bytes, vs_words, fs_words,
        true, true, mrt_va, tex_va, depth_bo, stencil_bo, vbo_va, ibo_va,
        0x00100020u, 4u, 1u, SGPU_GRAPHICS_WIDE_VA + 0x2000u, SGPU_GRAPHICS_WIDE_VA + 0x3000u);
    fs_words[4 * 2 + 1] |= (1u << (51 - 32));
    assert(!sgpu_raster_prepare_batch(&ctx, SGPU_GRAPHICS_VM_WIDE, snaps, 3, &cmd, 1, ranges, 4));
    assert(ctx.error == RASTER_SHADER);

    /* Negative I: Relative addressing (a0.* = reg 61) or r63 write in cat1 must fail */
    build_valid_draw_stream(root_words, &ib_bytes, vs_words, fs_words,
        true, true, mrt_va, tex_va, depth_bo, stencil_bo, vbo_va, ibo_va,
        0x00100020u, 4u, 1u, SGPU_GRAPHICS_WIDE_VA + 0x2000u, SGPU_GRAPHICS_WIDE_VA + 0x3000u);
    vs_words[1 * 2 + 1] |= (1u << (49 - 32)); /* DST_REL = 1 */
    assert(!sgpu_raster_prepare_batch(&ctx, SGPU_GRAPHICS_VM_WIDE, snaps, 3, &cmd, 1, ranges, 4));
    assert(ctx.error == RASTER_SHADER);

    /* Negative J: OOB indexed DMA (ibo_va + 0x10000) must fail */
    build_valid_draw_stream(root_words, &ib_bytes, vs_words, fs_words,
        true, true, mrt_va, tex_va, depth_bo, stencil_bo, vbo_va, ro_bo + 0x10000u,
        0x00100020u, 4u, 1u, SGPU_GRAPHICS_WIDE_VA + 0x2000u, SGPU_GRAPHICS_WIDE_VA + 0x3000u);
    assert(!sgpu_raster_prepare_batch(&ctx, SGPU_GRAPHICS_VM_WIDE, snaps, 3, &cmd, 1, ranges, 4));

    /* Negative K: Unowned VFD_FETCH_1_BASE_LO must fail */
    build_valid_draw_stream(root_words, &ib_bytes, vs_words, fs_words,
        true, true, mrt_va, tex_va, depth_bo, stencil_bo, SGPU_GRAPHICS_WIDE_VA + 0x01200000u, ibo_va,
        0x00100020u, 4u, 1u, SGPU_GRAPHICS_WIDE_VA + 0x2000u, SGPU_GRAPHICS_WIDE_VA + 0x3000u);
    assert(!sgpu_raster_prepare_batch(&ctx, SGPU_GRAPHICS_VM_WIDE, snaps, 3, &cmd, 1, ranges, 4));
    assert(ctx.fail_op != 0 && ctx.fail_reg != 0);

    /* Negative L: Draw with RB_MRT_0_BASE_LO=0 must fail RASTER_TARGET */
    build_valid_draw_stream(root_words, &ib_bytes, vs_words, fs_words,
        true, true, 0u, tex_va, depth_bo, stencil_bo, vbo_va, ibo_va,
        0x00100020u, 4u, 1u, SGPU_GRAPHICS_WIDE_VA + 0x2000u, SGPU_GRAPHICS_WIDE_VA + 0x3000u);
    assert(!sgpu_raster_prepare_batch(&ctx, SGPU_GRAPHICS_VM_WIDE, snaps, 3, &cmd, 1, ranges, 4));
    assert(ctx.error == RASTER_TARGET && ctx.fail_reg == 0xe155u);

    printf("PASS: test_gles_features_and_security\n");
}

#define MODEL_PTE_FLAGS (3ull|(1ull<<2)|(2ull<<8)|(1ull<<10)|(1ull<<11)|(3ull<<53))
#define MODEL_PTE_RW (MODEL_PTE_FLAGS|(1ull<<6))

struct ugg_model_mem {
    uint8_t *va;
    uint64_t *pa;
    uint32_t pages;
    bool used;
};

struct ugg_model {
    struct sgpu_raster_context raster;
    uint64_t ptes[SGPU_GRAPHICS_WIDE_PAGES];
    struct ugg_model_mem mem[64];
    uint64_t next_pa;
    uint32_t fence_val;
    uint32_t published;
    uint32_t last_ns;
};

static bool ugg_ready(void *p) { (void)p; return true; }
static bool ugg_allocate(void *p, uint32_t bytes, bool priv, struct sgpu_graphics_memory *out) {
    (void)priv;
    struct ugg_model *m = p;
    uint32_t pages = bytes / SGPU_PAGE;
    for (unsigned i = 0; i < 64; i++) if (!m->mem[i].used) {
        m->mem[i].used = true;
        m->mem[i].pages = pages;
        m->mem[i].va = aligned_alloc(SGPU_PAGE, (size_t)pages * SGPU_PAGE);
        m->mem[i].pa = calloc(pages, sizeof(uint64_t));
        assert(m->mem[i].va && m->mem[i].pa);
        memset(m->mem[i].va, 0, (size_t)pages * SGPU_PAGE);
        for (uint32_t k = 0; k < pages; k++) {
            m->mem[i].pa[k] = m->next_pa;
            m->next_pa += SGPU_PAGE;
        }
        *out = (struct sgpu_graphics_memory){m->mem[i].va, m->mem[i].pa, (uintptr_t)&m->mem[i], pages};
        return true;
    }
    return false;
}
static void ugg_release(void *p, struct sgpu_graphics_memory *mem) {
    (void)p;
    struct ugg_model_mem *mm = (struct ugg_model_mem *)(uintptr_t)mem->cookie;
    free(mm->va);
    free(mm->pa);
    memset(mm, 0, sizeof(*mm));
}
static uint64_t ugg_page_pa(void *p, const struct sgpu_graphics_memory *mem, uint32_t idx) {
    (void)p;
    return mem->pa[idx];
}
static bool ugg_reserved_pa(void *p, uint64_t pa) { (void)p; return pa == 0x98000000ull; }
static bool ugg_map(void *p, uint32_t va, const uint64_t *pa, uint32_t pages, uint64_t attr, uint32_t guard) {
    struct ugg_model *m = p;
    assert(guard == va + pages * SGPU_PAGE);
    uint32_t idx = (va - SGPU_GRAPHICS_WIDE_VA) / SGPU_PAGE;
    for (uint32_t i = 0; i < pages; i++) m->ptes[idx + i] = pa[i] | attr;
    return true;
}
static bool ugg_unmap(void *p, uint32_t va, uint32_t pages, uint32_t guard) {
    struct ugg_model *m = p;
    assert(guard == va + pages * SGPU_PAGE);
    uint32_t idx = (va - SGPU_GRAPHICS_WIDE_VA) / SGPU_PAGE;
    for (uint32_t i = 0; i < pages; i++) m->ptes[idx + i] = 0;
    return true;
}
static uint64_t ugg_pte(void *p, uint32_t va) {
    struct ugg_model *m = p;
    return m->ptes[(va - SGPU_GRAPHICS_WIDE_VA) / SGPU_PAGE];
}
static void ugg_clean(void *p, const void *a, uint32_t b) { (void)p; (void)a; (void)b; }
static void ugg_inv(void *p, const void *a, uint32_t b) { (void)p; (void)a; (void)b; }
static bool ugg_prepare(void *p, const struct sgpu_graphics_snapshot *s, uint32_t ns,
    const struct sgpu_graphics_command *r, uint32_t nr, const struct sgpu_graphics_range *ranges, uint32_t count) {
    struct ugg_model *m = p;
    m->last_ns = ns;
    return sgpu_raster_prepare_batch(&m->raster, SGPU_GRAPHICS_VM_WIDE, s, ns, r, nr, ranges, count);
}
static bool ugg_validate(void *p, const struct sgpu_graphics_snapshot *s, uint32_t ns,
    const struct sgpu_graphics_command *r, uint32_t nr, const struct sgpu_graphics_range *ranges, uint32_t count) {
    struct ugg_model *m = p;
    return sgpu_raster_validate_batch(&m->raster, SGPU_GRAPHICS_VM_WIDE, s, ns, r, nr, ranges, count);
}
static bool ugg_publish(void *p, const struct sgpu_graphics_command *c, uint32_t count, uint32_t seq) {
    (void)c; (void)count;
    struct ugg_model *m = p;
    m->published++;
    m->fence_val = seq;
    return true;
}
static void ugg_inv_fence(void *p) { (void)p; }
static uint32_t ugg_fence(void *p) { return ((struct ugg_model *)p)->fence_val; }
static bool ugg_faulted(void *p) { (void)p; return false; }
static bool ugg_idle(void *p) { (void)p; return true; }
static uint64_t ugg_now(void *p) { (void)p; return 1000; }
static void ugg_wait(void *p, uint32_t us) { (void)p; (void)us; }

static void test_companion_snapshots_and_unaligned_bo(void)
{
    struct sgpu_graphics *c = calloc(1, sizeof(*c));
    struct ugg_model *m = calloc(1, sizeof(*m));
    assert(c && m);
    m->next_pa = 0x99000000ull;
    m->ptes[0] = 0x98000000ull | MODEL_PTE_RW;

    struct sgpu_graphics_ops ops = {
        .ctx = m, .vm_profile = SGPU_GRAPHICS_VM_WIDE, .fence_pa = 0x98000000ull,
        .ready = ugg_ready, .allocate = ugg_allocate, .release = ugg_release,
        .page_pa = ugg_page_pa, .reserved_pa = ugg_reserved_pa, .map = ugg_map, .unmap = ugg_unmap,
        .pte = ugg_pte, .clean = ugg_clean, .invalidate = ugg_inv,
        .prepare_ibs = ugg_prepare, .validate_ibs = ugg_validate, .publish = ugg_publish,
        .invalidate_fence = ugg_inv_fence, .fence = ugg_fence, .faulted = ugg_faulted,
        .idle = ugg_idle, .now_us = ugg_now, .wait_us = ugg_wait,
    };
    uint64_t owner = 0xdeadbeef1234ull;
    assert(sgpu_graphics_init(c, owner, &ops));

    uint32_t h_sub = sgpu_graphics_new(c, owner, 129u, SGPU_GRAPHICS_RW);
    uint32_t h_big = sgpu_graphics_new(c, owner, 128u * 1024u, SGPU_GRAPHICS_RW);
    uint32_t h_ib  = sgpu_graphics_new(c, owner, 1357u, SGPU_GRAPHICS_RW);
    assert(h_sub && h_big && h_ib);

    struct sgpu_graphics_range r_sub, r_big;
    assert(sgpu_graphics_info(c, owner, h_sub, &r_sub));
    assert(sgpu_graphics_info(c, owner, h_big, &r_big));

    uint8_t *p_sub = NULL, *p_ib = NULL;
    assert(sgpu_graphics_cpu(c, owner, h_sub, 0, 129u, &p_sub));
    assert(sgpu_graphics_cpu(c, owner, h_ib, 0, 1357u, &p_ib));

    uint32_t sub_words[8] = {0};
    sub_words[0] = pkt7(0x46, 4);
    sub_words[1] = 0x1du;
    sub_words[2] = r_big.gpu_va;
    sub_words[3] = 0u;
    sub_words[4] = 1u;
    memcpy(p_sub, sub_words, 20u);

    uint32_t root_words[32] = {0};
    struct ib_builder b = {root_words, 0, 32};
    emit(&b, pkt7(0x6c, 5)); emit(&b, 1); emit(&b, 0); emit(&b, 0); emit(&b, 0); emit(&b, 0);
    emit(&b, pkt7(0x43, 3)); emit(&b, 0x20000u); emit(&b, 0); emit(&b, 0);
    emit(&b, pkt7(0x3f, 3)); emit(&b, r_sub.gpu_va); emit(&b, 0); emit(&b, 5);
    emit(&b, pkt7(0x26, 0));
    memcpy(p_ib, root_words, b.pos * 4u);

    struct sgpu_graphics_ib ib = {h_ib, 0, b.pos * 4u};
    uint32_t handles[3] = {h_sub, h_big, h_ib};
    uint32_t seq = sgpu_graphics_submit(c, owner, &ib, 1, handles, 3);
    assert(seq == 1 && m->last_ns == 2 && m->published == 1);
    assert(sgpu_graphics_wait(c, owner, seq));
    assert(sgpu_graphics_close(c, owner));
    free(m);
    free(c);
    printf("PASS: test_companion_snapshots_and_unaligned_bo\n");
}

static void test_nonzero_pm4_input_and_walk_fail_codes(void)
{
    struct sgpu_raster_context ctx;
    uint32_t ib[8] = {pkt7(0x26, 0)};
    struct sgpu_graphics_snapshot snap = {
        .source_va = SGPU_GRAPHICS_WIDE_VA + 0x1000u,
        .gpu_va = SGPU_GRAPHICS_WIDE_VA + 0x800000u,
        .bytes = 4u,
        .words = ib,
    };
    struct sgpu_graphics_command cmd = {.gpu_va = snap.gpu_va, .bytes = 4u};
    struct sgpu_graphics_range r = {.handle = 1, .gpu_va = SGPU_GRAPHICS_WIDE_VA + 0x2000u, .bytes = 4096u, .flags = SGPU_GRAPHICS_RW};

    assert(!sgpu_raster_prepare_batch(&ctx, 99u, &snap, 1, &cmd, 1, &r, 1));
    assert(ctx.error == 99u && ctx.fail_op == 22u && ctx.fail_reg == 99u);

    assert(!sgpu_raster_prepare_batch(&ctx, SGPU_GRAPHICS_VM_WIDE, &snap, 1, &cmd, 1, &r, 0));
    assert(ctx.error == 99u && ctx.fail_op == 22u);

    assert(!sgpu_raster_prepare_batch(&ctx, SGPU_GRAPHICS_VM_WIDE, &snap, 0, &cmd, 1, &r, 1));
    assert(ctx.fail_op == 10u);

    snap.bytes = 5u;
    assert(!sgpu_raster_prepare_batch(&ctx, SGPU_GRAPHICS_VM_WIDE, &snap, 1, &cmd, 1, &r, 1));
    assert(ctx.fail_op == 11u);
    snap.bytes = 4u;

    snap.source_va = SGPU_GRAPHICS_WIDE_VA;
    assert(!sgpu_raster_prepare_batch(&ctx, SGPU_GRAPHICS_VM_WIDE, &snap, 1, &cmd, 1, &r, 1));
    assert(ctx.fail_op == 12u);
    snap.source_va = SGPU_GRAPHICS_WIDE_VA + 0x1000u;

    snap.source_va = snap.gpu_va;
    assert(!sgpu_raster_prepare_batch(&ctx, SGPU_GRAPHICS_VM_WIDE, &snap, 1, &cmd, 1, &r, 1));
    assert(ctx.fail_op == 13u);
    snap.source_va = SGPU_GRAPHICS_WIDE_VA + 0x1000u;

    r.gpu_va = snap.gpu_va;
    assert(!sgpu_raster_prepare_batch(&ctx, SGPU_GRAPHICS_VM_WIDE, &snap, 1, &cmd, 1, &r, 1));
    assert(ctx.fail_op == 16u);
    r.gpu_va = SGPU_GRAPHICS_WIDE_VA + 0x2000u;

    cmd.bytes = 5u;
    assert(!sgpu_raster_prepare_batch(&ctx, SGPU_GRAPHICS_VM_WIDE, &snap, 1, &cmd, 1, &r, 1));
    assert(ctx.fail_op == 17u);
    cmd.bytes = 4u;

    cmd.gpu_va = SGPU_GRAPHICS_WIDE_VA + 0x900000u;
    assert(!sgpu_raster_prepare_batch(&ctx, SGPU_GRAPHICS_VM_WIDE, &snap, 1, &cmd, 1, &r, 1));
    assert(ctx.fail_op == 18u);

    printf("PASS: test_nonzero_pm4_input_and_walk_fail_codes\n");
}

static void test_ir3_inline_nops_and_diag(void)
{
    uint32_t words[32] = {0};
    uint64_t code[4] = {0};
    struct sgpu_ir3_limits lim = {.constant_scalars = 16, .samplers = 0, .textures = 0, .varying_scalars = 0, .inputs = {15, 0, 0, 0}};
    struct sgpu_ir3_result res = {0};
    struct sgpu_ir3_diag diag = {0};

    /* add.f r1.x (4), r0.x (0), c0.x (0x1000) */
    code[0] = ir3_cat2(UINT64_C(0x4000000000000000), 4u, 0u, 0x1000u, true, false, false, false, false);
    /* (nop3) add.f r2.x (8), r1.x (4), c0.x (0x1000) -> src1_r=1 (bit43), src2_r=1 (bit51) => nops=3 BEFORE operand read */
    code[1] = ir3_cat2(UINT64_C(0x4000000000000000), 8u, 4u, 0x1000u, true, false, false, false, false) |
        (UINT64_C(1) << 43) | (UINT64_C(1) << 51);
    code[2] = ir3_cat0_end();
    write_ir3(words, code, 3);
    assert(sgpu_ir3_subset_diag(words, 128u, &lim, &res, &diag));
    assert(res.steps == 6u && diag.reason == 0u);

    /* (nop2) -> insufficient delay (steps=3 < 4), must fail with reason=17 (src1) and reg_err=8 (alu_ready) */
    code[1] = ir3_cat2(UINT64_C(0x4000000000000000), 8u, 4u, 0x1000u, true, false, false, false, false) |
        (UINT64_C(1) << 51);
    write_ir3(words, code, 3);
    assert(!sgpu_ir3_subset_diag(words, 128u, &lim, &res, &diag));
    assert(diag.reason == 17u && diag.pc == 1u && ((diag.detail0 >> 24) == 8u));

    /* 4-byte-aligned available_bytes (e.g. 132B / 0x4004B from Mesa BO tail) must pass when extent <= available */
    uint32_t words_4b[33] = {0};
    code[1] = ir3_cat2(UINT64_C(0x4000000000000000), 8u, 4u, 0x1000u, true, false, false, false, false) |
        (UINT64_C(1) << 43) | (UINT64_C(1) << 51);
    write_ir3(words_4b, code, 3);
    assert(sgpu_ir3_subset_diag(words_4b, 132u, &lim, &res, &diag));
    assert(res.extent == 128u && diag.reason == 0u);
    assert(!sgpu_ir3_subset_diag(words_4b, 124u, &lim, &res, &diag));
    assert(diag.reason == 6u);

    /* (sy) mad.f32 reading src3 after 1 nop (steps=2 == alu_ready - 2) must use READ_ALU_LATE even with (sy) bit 60 set */
    uint64_t mad_code[5] = {0};
    uint32_t mad_words[32] = {0};
    mad_code[0] = ir3_cat2(UINT64_C(0x4000000000000000), 4u, 0u, 0x1000u, true, false, false, false, false);
    mad_code[1] = ir3_cat0_nop(0, false, false);
    mad_code[2] = ir3_cat3(UINT64_C(0x6380000000000000), 8u, 0x1000u, 1u, 4u, false, false) | (UINT64_C(1) << 60);
    mad_code[3] = ir3_cat0_end();
    write_ir3(mad_words, mad_code, 4);
    assert(sgpu_ir3_subset_diag(mad_words, 128u, &lim, &res, &diag));
    assert(diag.reason == 0u);

    /* sel.f32 (opc >= 8) does NOT get READ_ALU_LATE on src3 */
    mad_code[2] = ir3_cat3(UINT64_C(0x6680000000000000), 8u, 0x1000u, 1u, 4u, false, false);
    write_ir3(mad_words, mad_code, 4);
    assert(!sgpu_ir3_subset_diag(mad_words, 128u, &lim, &res, &diag));
    assert(diag.reason == 21u && diag.pc == 2u && ((diag.detail0 >> 24) == 8u));

    /* Branch-local (ss) sync inside forward br must allow reading SFU result inside branch,
     * while pre-branch pending SFU still requires post-branch (ss) if skipped. */
    uint64_t br_code[8] = {0};
    uint32_t br_words[32] = {0};
    struct sgpu_ir3_limits br_lim = {.constant_scalars = 16, .samplers = 1, .textures = 1, .varying_scalars = 0, .inputs = {15, 0, 0, 0}};
    br_code[0] = ir3_cat2(UINT64_C(0x40a0000000000000), 248, 0x2800u, 0u, true, false, false, false, false); /* cmps -> p0.x */
    br_code[1] = ir3_cat0_br(0, 4); /* br p0.x, +4 -> pc 5 */
    br_code[2] = ir3_cat4(UINT64_C(0x8000000000000000), 4u, 0u, true, false, false); /* rcp r1.x, r0.x */
    br_code[3] = ir3_cat2(UINT64_C(0x4000000000000000), 8u, 4u, 0x1000u, true, false, false, false, true); /* (ss) add.f r2.x, r1.x, c0.x */
    br_code[4] = ir3_cat0_nop(0, false, false);
    br_code[5] = ir3_cat0_end();
    write_ir3(br_words, br_code, 6);
    assert(sgpu_ir3_subset_diag(br_words, 128u, &br_lim, &res, &diag));
    assert(diag.reason == 0u);

    /* Pre-branch SFU + (ss) only inside branch: Adreno A5xx drains pending SAM/SFU on end (v32) */
    br_code[0] = ir3_cat4(UINT64_C(0x8000000000000000), 4u, 0u, true, false, false); /* rcp r1.x, r0.x */
    br_code[1] = ir3_cat2(UINT64_C(0x40a0000000000000), 248, 0x2800u, 0u, true, false, false, false, false); /* cmps -> p0.x */
    br_code[2] = ir3_cat0_br(0, 2); /* br p0.x, +2 -> pc 4 */
    br_code[3] = ir3_cat2(UINT64_C(0x4000000000000000), 8u, 4u, 0x1000u, true, false, false, false, true); /* (ss) add.f inside branch */
    br_code[4] = ir3_cat0_end();
    memset(br_words, 0, sizeof(br_words));
    write_ir3(br_words, br_code, 5);
    assert(sgpu_ir3_subset_diag(br_words, 128u, &br_lim, &res, &diag));
    assert(diag.reason == 0u);

    printf("PASS: test_ir3_inline_nops_and_diag\n");
}

struct test_pm4_fail_info {
    uint32_t kind;
    uint32_t op;
    uint32_t info;
};

static void record_pm4_fail(void *opaque, uint32_t kind, uint32_t op, uint32_t info)
{
    struct test_pm4_fail_info *f = opaque;
    if (f && !f->kind) {
        f->kind = kind;
        f->op = op;
        f->info = info;
    }
}

static void test_indexed_draw_suballoc_and_bounds(void)
{
    const uint32_t ib_va = SGPU_GRAPHICS_WIDE_VA + 0x100000u;
    const uint32_t idx_va = SGPU_GRAPHICS_WIDE_VA + 0x200000u;
    const uint32_t idx_bytes = 16384u;
    uint32_t ib_words[16] = {0};
    struct sgpu_graphics_snapshot snap = {
        .source_va = ib_va,
        .gpu_va = ib_va + 0x400000u,
        .bytes = 9u * 4u,
        .words = ib_words,
    };
    struct sgpu_graphics_command cmd = {.gpu_va = snap.gpu_va, .bytes = snap.bytes};
    struct sgpu_graphics_range r = {.handle = 1u, .gpu_va = idx_va, .bytes = idx_bytes, .flags = SGPU_GRAPHICS_RO};
    struct test_pm4_fail_info fail = {0};
    struct sgpu_pm4_policy policy = {
        .vm_profile = SGPU_GRAPHICS_VM_WIDE,
        .draw = true,
        .state_context = &fail,
        .fail_check = record_pm4_fail,
    };

    /* 1. Suballocated INDEX16 (Mesa fd5_draw.h: INDX_BASE=bo+0x100, MAX_INDICES=bo_bytes/2). */
    ib_words[0] = pkt7(0x38, 7);
    ib_words[1] = 0x404u;
    ib_words[2] = 1u;
    ib_words[3] = 6u;
    ib_words[4] = 0u;
    ib_words[5] = idx_va + 0x100u;
    ib_words[6] = 0u;
    ib_words[7] = idx_bytes / 2u;
    ib_words[8] = pkt7(0x26, 0);
    fail = (struct test_pm4_fail_info){0};
    {
        bool ok = sgpu_pm4_validate(&policy, &snap, 1, &cmd, 1, &r, 1);
        if (!ok) {
            fprintf(stderr, "pm4 suballoc fail: kind=%u op=0x%x info=0x%x\n", fail.kind, fail.op, fail.info);
        }
        assert(ok);
    }

    /* 2. 2-byte aligned INDEX16. */
    ib_words[5] = idx_va + 2u;
    ib_words[3] = 3u;
    fail = (struct test_pm4_fail_info){0};
    {
        bool ok = sgpu_pm4_validate(&policy, &snap, 1, &cmd, 1, &r, 1);
        if (!ok) {
            fprintf(stderr, "pm4 suballoc fail: kind=%u op=0x%x info=0x%x\n", fail.kind, fail.op, fail.info);
        }
        assert(ok);
    }

    /* 3. 1-byte aligned INDEX8. */
    ib_words[1] = 0x004u;
    ib_words[5] = idx_va + 1u;
    ib_words[7] = idx_bytes;
    fail = (struct test_pm4_fail_info){0};
    {
        bool ok = sgpu_pm4_validate(&policy, &snap, 1, &cmd, 1, &r, 1);
        if (!ok) {
            fprintf(stderr, "pm4 suballoc fail: kind=%u op=0x%x info=0x%x\n", fail.kind, fail.op, fail.info);
        }
        assert(ok);
    }

    /* 4. Non-zero FIRST_INDX within BO bounds. */
    ib_words[1] = 0x404u;
    ib_words[4] = 3u;
    ib_words[5] = idx_va + 0x100u;
    ib_words[3] = 6u;
    ib_words[7] = idx_bytes / 2u;
    fail = (struct test_pm4_fail_info){0};
    {
        bool ok = sgpu_pm4_validate(&policy, &snap, 1, &cmd, 1, &r, 1);
        if (!ok) {
            fprintf(stderr, "pm4 suballoc fail: kind=%u op=0x%x info=0x%x\n", fail.kind, fail.op, fail.info);
        }
        assert(ok);
    }

    /* 5. Out-of-bounds NUM_INDICES past BO end must fail with kind 28. */
    ib_words[4] = 0u;
    ib_words[5] = idx_va + idx_bytes - 4u;
    ib_words[3] = 3u;
    fail = (struct test_pm4_fail_info){0};
    assert(!sgpu_pm4_validate(&policy, &snap, 1, &cmd, 1, &r, 1));
    assert(fail.kind == 28u);

    /* 6. FIRST_INDX + NUM_INDICES > MAX_INDICES must fail with kind 26. */
    ib_words[4] = 4u;
    ib_words[5] = idx_va;
    ib_words[3] = 6u;
    ib_words[7] = 8u;
    fail = (struct test_pm4_fail_info){0};
    assert(!sgpu_pm4_validate(&policy, &snap, 1, &cmd, 1, &r, 1));
    assert(fail.kind == 26u);

    /* 7. Misaligned INDEX32 (2-byte aligned) must fail with kind 28. */
    ib_words[1] = 0x804u;
    ib_words[4] = 0u;
    ib_words[5] = idx_va + 2u;
    ib_words[3] = 3u;
    ib_words[7] = idx_bytes / 4u;
    fail = (struct test_pm4_fail_info){0};
    assert(!sgpu_pm4_validate(&policy, &snap, 1, &cmd, 1, &r, 1));
    assert(fail.kind == 28u);

    printf("PASS: test_indexed_draw_suballoc_and_bounds\n");
}

int main(void)
{
    test_v17_flush_only_batch();
    test_gles_features_and_security();
    test_companion_snapshots_and_unaligned_bo();
    test_nonzero_pm4_input_and_walk_fail_codes();
    test_ir3_inline_nops_and_diag();
    test_indexed_draw_suballoc_and_bounds();
    printf("ALL 0239 KERNEL TESTS PASSED!\n");
    return 0;
}
