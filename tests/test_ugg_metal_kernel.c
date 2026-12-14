/*
 * Host ASan/UBSan contract tests for ugg Metal kernel patches:
 *   - 0256-ugg-gpu-multiclient-app-dyld.patch (multi-client sgpu_graphics isolation,
 *     concurrent shared SweetSurface import, partial client close)
 *   - 0257-ugg-gpu-a505-compute-admission.patch (Adreno 505 CP_EXEC_CS / CP_EXEC_CS_INDIRECT,
 *     SB4_CS_SHADER / SB4_CS_SSBO / SB4_CS_TEX, CS registers, IR3 compute framing,
 *     and default-closed / negative security checks)
 *
 * Compiles directly against the patched XNU kernel sources (santoni_gpu_graphics.c,
 * santoni_gpu_pm4.c, santoni_gpu_raster.c, santoni_gpu_raster_batch.c,
 * santoni_gpu_ir3.c, santoni_gpu_descriptors.c).
 */
#define _POSIX_C_SOURCE 200112L
#include "santoni_gpu_graphics.h"
#include "santoni_gpu_pm4.h"
#include "santoni_gpu_raster.h"
#include "santoni_gpu_raster_batch.h"
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MODEL_PHYS_MASK 0xfffff000ull
#define MODEL_PTE_RO    0x0060000000000ec7ull
#define MODEL_PTE_RW    0x0060000000000e47ull

/* ----------------------------------------------------------------
 * Part A: 0256 Multi-Client sgpu_graphics Mock & Tests
 * ---------------------------------------------------------------- */
struct mc_alloc {
    uint8_t *va, *dma;
    uint64_t *pa;
    uint32_t pages;
    bool used, private_mem, external;
};

struct mc_model {
    struct sgpu_graphics *client;
    struct mc_alloc mem[96];
    uint64_t ptes[SGPU_RENDER_MAX_PAGES];
    uint64_t clock;
    uint32_t allocated, released, published, inflight;
};

static bool mc_ready(void *p) { (void)p; return true; }

static bool mc_allocate(void *p, uint32_t bytes, bool private_mem, struct sgpu_graphics_memory *out)
{
    struct mc_model *m = p;
    unsigned i = 0;
    while (i < 96 && m->mem[i].used) i++;
    assert(i < 96);
    struct mc_alloc *a = &m->mem[i];
    a->pages = bytes / SGPU_PAGE;
    assert(posix_memalign((void **)&a->va, SGPU_PAGE, bytes) == 0);
    memset(a->va, 0, bytes);
    a->dma = calloc(1, bytes);
    assert(a->dma);
    a->pa = calloc(a->pages, sizeof(*a->pa));
    assert(a->pa);
    a->used = true;
    a->private_mem = private_mem;
    a->external = false;
    for (unsigned j = 0; j < a->pages; j++)
        a->pa[j] = (private_mem ? 0xb0000000ull : 0x99000000ull) + (uint64_t)i * 0x200000ull + (uint64_t)j * 8192ull;
    *out = (struct sgpu_graphics_memory){ a->va, a->pa, (uintptr_t)a, a->pages };
    m->allocated++;
    return true;
}

static void mc_release(void *p, struct sgpu_graphics_memory *out)
{
    struct mc_model *m = p;
    struct mc_alloc *a = (struct mc_alloc *)out->cookie;
    assert(a && a->used && !m->inflight && !m->client->active);
    if (!a->external) {
        free(a->va);
        free(a->dma);
        free(a->pa);
        memset(a, 0, sizeof(*a));
        m->released++;
    }
}

static uint64_t mc_page_pa(void *p, const struct sgpu_graphics_memory *out, uint32_t page)
{
    (void)p;
    struct mc_alloc *a = (struct mc_alloc *)out->cookie;
    assert(a && a->used && page < a->pages);
    return a->pa[page];
}

static bool mc_reserved(void *p, uint64_t pa) { (void)p; return pa == 0x98000000ull; }

static bool mc_map(void *p, uint32_t va, const uint64_t *pa, uint32_t pages, uint64_t attrs, uint32_t guard)
{
    struct mc_model *m = p;
    assert(!m->inflight && va >= SGPU_RENDER_VA && guard == va + pages * SGPU_PAGE);
    assert(attrs == MODEL_PTE_RO || attrs == MODEL_PTE_RW);
    unsigned first = (va - SGPU_RENDER_VA) / SGPU_PAGE;
    assert(first + pages < SGPU_RENDER_MAX_PAGES);
    for (unsigned i = 0; i < pages; i++) {
        assert(!m->ptes[first + i]);
        m->ptes[first + i] = pa[i] | attrs;
    }
    assert(!m->ptes[first + pages]);
    return true;
}

static bool mc_unmap(void *p, uint32_t va, uint32_t pages, uint32_t guard)
{
    struct mc_model *m = p;
    assert(!m->inflight && guard == va + pages * SGPU_PAGE);
    unsigned first = (va - SGPU_RENDER_VA) / SGPU_PAGE;
    for (unsigned i = 0; i <= pages; i++) m->ptes[first + i] = 0;
    return true;
}

static uint64_t mc_pte(void *p, uint32_t va)
{
    struct mc_model *m = p;
    unsigned slot = (va - SGPU_RENDER_VA) / SGPU_PAGE;
    assert(slot < SGPU_RENDER_MAX_PAGES);
    return m->ptes[slot];
}

static void mc_clean(void *p, const void *va, uint32_t bytes)
{
    struct mc_model *m = p;
    assert(va && bytes && !(bytes & (SGPU_PAGE - 1)));
    for (unsigned i = 0; i < 96; i++) {
        if (m->mem[i].used && m->mem[i].va == va) {
            memcpy(m->mem[i].dma, va, bytes);
            return;
        }
    }
    assert(false && "clean on unknown va");
}

static void mc_invalidate(void *p, const void *va, uint32_t bytes)
{
    (void)p; (void)va; (void)bytes;
}

static bool mc_prepare(void *p, const struct sgpu_graphics_snapshot *snaps, uint32_t ns,
    const struct sgpu_graphics_command *roots, uint32_t nr,
    const struct sgpu_graphics_range *ranges, uint32_t nranges)
{
    (void)p; (void)snaps; (void)roots; (void)ranges;
    return ns > 0 && nr > 0 && nranges > 0;
}

static bool mc_validate(void *p, const uint32_t *words, uint32_t count,
    const struct sgpu_graphics_range *ranges, uint32_t n)
{
    (void)p; (void)words; (void)ranges;
    return count > 0 && n > 0;
}

static bool mc_publish(void *p, const struct sgpu_graphics_command *cmds, uint32_t n, uint32_t seq)
{
    struct mc_model *m = p;
    assert(n > 0 && cmds[0].bytes > 0);
    m->published++;
    m->inflight = seq;
    return true;
}

static void mc_inv_fence(void *p) { (void)p; }

static uint32_t mc_fence(void *p)
{
    struct mc_model *m = p;
    if (!m->inflight) return m->client->completed;
    uint32_t s = m->inflight;
    m->inflight = 0;
    return s;
}

static bool mc_faulted(void *p) { (void)p; return false; }
static bool mc_idle(void *p) { (void)p; return true; }
static uint64_t mc_now(void *p) { return ((struct mc_model *)p)->clock; }
static void mc_wait(void *p, uint32_t us) { ((struct mc_model *)p)->clock += us; }

static void test_multiclient_0256(void)
{
    struct sgpu_graphics *g = calloc(1, sizeof(*g));
    assert(g);
    struct mc_model m = { .client = g, .clock = 1000 };
    m.ptes[0] = 0x98000000ull | MODEL_PTE_RW;
    struct sgpu_graphics_ops ops = {
        .ctx = &m, .fence_pa = 0x98000000ull,
        .ready = mc_ready, .allocate = mc_allocate, .release = mc_release,
        .page_pa = mc_page_pa, .reserved_pa = mc_reserved,
        .map = mc_map, .unmap = mc_unmap, .pte = mc_pte,
        .clean = mc_clean, .invalidate = mc_invalidate,
        .prepare_ibs = mc_prepare, .validate_ib = mc_validate,
        .publish = mc_publish, .invalidate_fence = mc_inv_fence,
        .fence = mc_fence, .faulted = mc_faulted, .idle = mc_idle,
        .now_us = mc_now, .wait_us = mc_wait,
    };

    const uint64_t owner_a = 0x100000001ull;
    const uint64_t owner_b = 0x200000002ull;
    const uint64_t owner_c = 0x300000003ull;

    assert(sgpu_graphics_init(g, owner_a, &ops));
    assert(g->client_count == 1u);
    assert(sgpu_graphics_add_client(g, owner_b));
    assert(g->client_count == 2u);
    /* Re-adding existing client is idempotent */
    assert(sgpu_graphics_add_client(g, owner_b));
    assert(g->client_count == 2u);

    /* Allocate private BOs for A and B */
    uint32_t hA = sgpu_graphics_new(g, owner_a, SGPU_PAGE, SGPU_GRAPHICS_RW);
    uint32_t ibA = sgpu_graphics_new(g, owner_a, SGPU_PAGE, SGPU_GRAPHICS_RO);
    uint32_t hB = sgpu_graphics_new(g, owner_b, SGPU_PAGE, SGPU_GRAPHICS_RW);
    uint32_t ibB = sgpu_graphics_new(g, owner_b, SGPU_PAGE, SGPU_GRAPHICS_RO);
    assert(hA && ibA && hB && ibB);
    assert(hA != hB && ibA != ibB);

    /* Unregistered client C cannot allocate */
    assert(sgpu_graphics_new(g, owner_c, SGPU_PAGE, SGPU_GRAPHICS_RW) == 0u);

    /* Strict owner_tag isolation on info / cpu / free */
    struct sgpu_graphics_range info = {0};
    uint8_t *cpu_ptr = NULL;
    assert(sgpu_graphics_info(g, owner_a, hA, &info));
    assert(!sgpu_graphics_info(g, owner_b, hA, &info));
    assert(sgpu_graphics_info(g, owner_b, hB, &info));
    assert(!sgpu_graphics_info(g, owner_a, hB, &info));
    assert(!sgpu_graphics_cpu(g, owner_b, hA, 0, 16, &cpu_ptr));
    assert(sgpu_graphics_cpu(g, owner_a, hA, 0, 16, &cpu_ptr) && cpu_ptr != NULL);
    cpu_ptr[0] = 0x42;
    assert(!sgpu_graphics_free(g, owner_b, hA));
    assert(!sgpu_graphics_free(g, owner_a, hB));

    /* Shared SweetSurface concurrent import by A and B (same kernel VA + PA) */
    unsigned ext_idx = 90;
    struct mc_alloc *ext = &m.mem[ext_idx];
    ext->pages = 1;
    assert(posix_memalign((void **)&ext->va, SGPU_PAGE, SGPU_PAGE) == 0);
    memset(ext->va, 0, SGPU_PAGE);
    ext->dma = calloc(1, SGPU_PAGE);
    ext->pa = calloc(1, sizeof(*ext->pa));
    assert(ext->dma && ext->pa);
    ext->pa[0] = 0xa8000000ull;
    ext->used = true;
    ext->external = true;

    struct sgpu_graphics_memory shared_mem = { ext->va, ext->pa, (uintptr_t)ext, 1 };
    uint32_t impA = sgpu_graphics_import(g, owner_a, SGPU_PAGE, SGPU_GRAPHICS_RW, &shared_mem);
    uint32_t impB = sgpu_graphics_import(g, owner_b, SGPU_PAGE, SGPU_GRAPHICS_RW, &shared_mem);
    assert(impA && impB && impA != impB);
    struct sgpu_graphics_range infoImpA = {0}, infoImpB = {0};
    assert(sgpu_graphics_info(g, owner_a, impA, &infoImpA));
    assert(sgpu_graphics_info(g, owner_b, impB, &infoImpB));
    assert(infoImpA.gpu_va != infoImpB.gpu_va);
    assert(!sgpu_graphics_info(g, owner_b, impA, &info));
    assert(!sgpu_graphics_info(g, owner_a, impB, &info));

    /* Populate IBs with non-zero words */
    uint32_t ib_words[2] = { 0x70100000u, 0x0u };
    uint8_t *ibA_cpu = NULL, *ibB_cpu = NULL;
    assert(sgpu_graphics_cpu(g, owner_a, ibA, 0, sizeof(ib_words), &ibA_cpu) && ibA_cpu);
    memcpy(ibA_cpu, ib_words, sizeof(ib_words));
    assert(sgpu_graphics_cpu(g, owner_b, ibB, 0, sizeof(ib_words), &ibB_cpu) && ibB_cpu);
    memcpy(ibB_cpu, ib_words, sizeof(ib_words));

    /* Cross-client submit MUST fail */
    struct sgpu_graphics_ib refB = { .handle = ibB, .offset = 0, .bytes = sizeof(ib_words) };
    uint32_t bad_handles[2] = { ibB, hA };
    assert(sgpu_graphics_submit(g, owner_b, &refB, 1, bad_handles, 2) == 0u);

    /* Same-client submits succeed for both A and B */
    struct sgpu_graphics_ib refA = { .handle = ibA, .offset = 0, .bytes = sizeof(ib_words) };
    uint32_t handlesA[2] = { ibA, hA };
    uint32_t handlesB[2] = { ibB, hB };
    uint32_t seq1 = sgpu_graphics_submit(g, owner_a, &refA, 1, handlesA, 2);
    assert(seq1 == 1u && sgpu_graphics_wait(g, owner_a, seq1));
    uint32_t seq2 = sgpu_graphics_submit(g, owner_b, &refB, 1, handlesB, 2);
    assert(seq2 == 2u && sgpu_graphics_wait(g, owner_b, seq2));

    /* Closing client B retires only B's BOs while client A stays live */
    assert(sgpu_graphics_close_client(g, owner_b));
    assert(!g->closed && g->client_count == 1u);
    assert(!sgpu_graphics_info(g, owner_b, hB, &info));
    assert(!sgpu_graphics_info(g, owner_b, impB, &info));
    assert(sgpu_graphics_info(g, owner_a, hA, &info));
    assert(sgpu_graphics_info(g, owner_a, impA, &info));
    /* Client A can still submit after B exited */
    uint32_t seq3 = sgpu_graphics_submit(g, owner_a, &refA, 1, handlesA, 2);
    assert(seq3 == 3u && sgpu_graphics_wait(g, owner_a, seq3));

    /* Closing final client A cleanly shuts down the core */
    assert(sgpu_graphics_close_client(g, owner_a));
    assert(g->closed && g->client_count == 0u);
    assert(m.allocated == m.released);

    free(ext->va);
    free(ext->dma);
    free(ext->pa);
    free(g);
    printf("PASS: 0256 multi-client isolation, shared surface import, and partial close\n");
}

/* ----------------------------------------------------------------
 * Part B: 0257 Adreno 505 Compute PM4 / Register / State / IR3 Tests
 * ---------------------------------------------------------------- */
static uint32_t pm4_parity(uint32_t v)
{
    return (0x9669u >> ((v ^ (v >> 4) ^ (v >> 8) ^ (v >> 12) ^ (v >> 16) ^ (v >> 20) ^ (v >> 24) ^ (v >> 28)) & 15u)) & 1u;
}
static uint32_t pkt7(uint32_t op, uint32_t n)
{
    return 0x70000000u | n | (pm4_parity(n) << 15) | (op << 16) | (pm4_parity(op) << 23);
}
static uint32_t pkt4(uint32_t reg, uint32_t n)
{
    return 0x40000000u | n | (pm4_parity(n) << 7) | (reg << 8) | (pm4_parity(reg) << 27);
}

struct ib_buf {
    uint32_t *w;
    uint32_t n;
};
static void emit(struct ib_buf *b, uint32_t v) { b->w[b->n++] = v; }
static void emit_reg(struct ib_buf *b, uint32_t reg, uint32_t val)
{
    emit(b, pkt4(reg, 1));
    emit(b, val);
}
static void emit_reg64(struct ib_buf *b, uint32_t reg, uint64_t val)
{
    emit(b, pkt4(reg, 2));
    emit(b, (uint32_t)val);
    emit(b, (uint32_t)(val >> 32));
}

/* Build a complete, realistic Adreno 505 compute dispatch IB matching Mesa fd5_compute.c */
enum cs_mutation {
    CS_VALID_DIRECT = 0,
    CS_VALID_INDIRECT,
    CS_DISABLED_GATE,
    CS_UNOWNED_SSBO,
    CS_ZERO_GRID_X,
    CS_OVERSIZED_GRID_X,
    CS_UNOWNED_INDIRECT,
    CS_BAD_IR3_NO_END,
    CS_BAD_IR3_NONZERO_PAD,
    CS_CONFIG_MISMATCH,
};

static bool run_compute_case(enum cs_mutation mut, uint32_t *out_dispatches, uint32_t *out_written_mask, uint32_t *out_err)
{
    uint32_t *ib_mem = calloc(1, SGPU_PAGE);
    uint32_t *cs_mem = calloc(1, SGPU_PAGE);
    assert(ib_mem && cs_mem);

    /* Real A505 IR3 compute instructions: mov + (sy)end + zero 128-byte pad */
    cs_mem[0] = 0x00000000u; cs_mem[1] = 0x204cc002u;
    cs_mem[2] = 0x00000000u; cs_mem[3] = 0x13000000u; /* (sy)end */
    if (mut == CS_BAD_IR3_NO_END) {
        cs_mem[2] = 0xdeadbeefu; cs_mem[3] = 0x204cc003u;
    } else if (mut == CS_BAD_IR3_NONZERO_PAD) {
        cs_mem[10] = 0x1u; /* non-zero byte inside 128-byte aligned tail */
    }

    const uint32_t ib_src_va   = SGPU_RENDER_VA + 0x10000u;
    const uint32_t ib_priv_va  = SGPU_RENDER_VA + 0x400000u;
    const uint32_t cs_src_va   = SGPU_RENDER_VA + 0x20000u;
    const uint32_t cs_priv_va  = SGPU_RENDER_VA + 0x410000u;
    const uint32_t ssbo_va     = SGPU_RENDER_VA + 0x30000u;
    const uint32_t ind_va      = SGPU_RENDER_VA + 0x40000u;

    struct ib_buf b = { .w = ib_mem, .n = 0 };

    /* 1. Compute stage configuration registers (from fd5_compute.c) */
    emit_reg(&b, 0xe784, 0x880u);      /* HLSQ_CONTROL_0_REG */
    emit_reg(&b, 0xe78a, 0x1f00000u);  /* HLSQ_UPDATE_CNTL */
    emit_reg(&b, 0xe589, 0x101u);      /* SP_CS_CONFIG (ENABLED | NCONST=1) */
    emit_reg(&b, 0xe790, (mut == CS_CONFIG_MISMATCH) ? 0x103u : 0x101u); /* HLSQ_CS_CONFIG */
    emit_reg(&b, 0xe5f0, 0x100000u);   /* SP_CS_CTRL_REG0 */
    emit_reg64(&b, 0xe5f3, cs_src_va); /* SP_CS_OBJ_START_LO / HI */
    emit_reg(&b, 0xe796, 0x0u);        /* HLSQ_CS_CNTL */
    emit_reg(&b, 0xe7dc, 2u);          /* HLSQ_CS_CONSTLEN */
    emit_reg(&b, 0xe7dd, 1u);          /* HLSQ_CS_INSTRLEN (1 unit = 128 bytes) */
    emit_reg(&b, 0xe751, 0u);          /* TPL1_CS_TEX_COUNT */
    emit_reg(&b, 0xe7b0, 0x00000003u); /* HLSQ_CS_NDRANGE_0 (3D, local 1x1x1) */
    emit_reg(&b, 0xe7b1, 4u);          /* HLSQ_CS_NDRANGE_1 */
    emit_reg(&b, 0xe7b2, 0u);          /* HLSQ_CS_NDRANGE_2 */
    emit_reg(&b, 0xe7b3, 2u);          /* HLSQ_CS_NDRANGE_3 */
    emit_reg(&b, 0xe7b4, 0u);          /* HLSQ_CS_NDRANGE_4 */
    emit_reg(&b, 0xe7b5, 1u);          /* HLSQ_CS_NDRANGE_5 */
    emit_reg(&b, 0xe7b6, 0u);          /* HLSQ_CS_NDRANGE_6 */
    emit_reg(&b, 0xe7b7, 0xfcfcu);     /* HLSQ_CS_CNTL_0 */
    emit_reg(&b, 0xe7b8, 0xfcfcu);     /* HLSQ_CS_CNTL_1 */
    emit_reg(&b, 0xe7b9, 4u);          /* HLSQ_CS_KERNEL_GROUP_X */
    emit_reg(&b, 0xe7ba, 2u);          /* HLSQ_CS_KERNEL_GROUP_Y */
    emit_reg(&b, 0xe7bb, 1u);          /* HLSQ_CS_KERNEL_GROUP_Z */

    /* 2. CP_LOAD_STATE4 (0x30): SB4_CS_SHADER (13), indirect (source=2), ST4_SHADER (0), 1 unit */
    uint32_t load_cs_hdr = (0u) | (2u << 16) | (13u << 18) | (1u << 22);
    emit(&b, pkt7(0x30u, 3u));
    emit(&b, load_cs_hdr);
    emit(&b, cs_src_va | 0u); /* ST4_SHADER = 0 */
    emit(&b, 0u);

    /* 3. CP_LOAD_STATE4 (0x30): SB4_CS_SSBO (15), direct (source=0), ST4_CONSTANTS (1), 1 unit (2 dwords) */
    uint32_t load_ssbo_desc = (0u) | (0u << 16) | (15u << 18) | (1u << 22);
    emit(&b, pkt7(0x30u, 5u));
    emit(&b, load_ssbo_desc);
    emit(&b, 1u); /* ST4_CONSTANTS = 1 */
    emit(&b, 0u);
    emit(&b, 0x00000100u); /* format/width */
    emit(&b, 0x00000001u); /* height/depth */

    /* 4. CP_LOAD_STATE4 (0x30): SB4_CS_SSBO (15), direct (source=0), ST4_UBO (2), 1 unit (64-bit BO VA) */
    uint32_t ssbo_target_va = (mut == CS_UNOWNED_SSBO) ? (SGPU_RENDER_VA + 0x99000u) : ssbo_va;
    emit(&b, pkt7(0x30u, 5u));
    emit(&b, load_ssbo_desc);
    emit(&b, 2u); /* ST4_UBO = 2 */
    emit(&b, 0u);
    emit(&b, ssbo_target_va);
    emit(&b, 0u);

    /* 5. Dispatch: CP_EXEC_CS (0x33) or CP_EXEC_CS_INDIRECT (0x41) */
    if (mut == CS_VALID_INDIRECT || mut == CS_UNOWNED_INDIRECT) {
        uint32_t ind_target_va = (mut == CS_UNOWNED_INDIRECT) ? (SGPU_RENDER_VA + 0xaa000u) : ind_va;
        emit(&b, pkt7(0x41u, 4u));
        emit(&b, 0u);
        emit(&b, ind_target_va);
        emit(&b, 0u);
        emit(&b, 0u);
    } else {
        uint32_t gx = (mut == CS_ZERO_GRID_X) ? 0u : (mut == CS_OVERSIZED_GRID_X ? 70000u : 4u);
        emit(&b, pkt7(0x33u, 4u));
        emit(&b, 0u);
        emit(&b, gx);
        emit(&b, 2u);
        emit(&b, 1u);
    }

    struct sgpu_graphics_snapshot snaps[2] = {
        { ib_src_va, ib_priv_va, SGPU_PAGE, ib_mem },
        { cs_src_va, cs_priv_va, SGPU_PAGE, cs_mem },
    };
    struct sgpu_graphics_command roots[1] = {
        { ib_priv_va, b.n * 4u },
    };
    struct sgpu_graphics_range ranges[4] = {
        { 1u, ib_src_va, SGPU_PAGE, SGPU_GRAPHICS_RO },
        { 2u, cs_src_va, SGPU_PAGE, SGPU_GRAPHICS_RO },
        { 3u, ssbo_va,   SGPU_PAGE, SGPU_GRAPHICS_RW },
        { 4u, ind_va,    SGPU_PAGE, SGPU_GRAPHICS_RO },
    };

    struct sgpu_raster_context *ctx = calloc(1, sizeof(*ctx));
    assert(ctx);
    ctx->compute_enabled = (mut != CS_DISABLED_GATE);
    bool ok = sgpu_raster_prepare_batch(ctx, SGPU_GRAPHICS_VM_LEGACY, snaps, 2, roots, 1, ranges, 4);
    if (!ok && (mut == CS_VALID_DIRECT || mut == CS_VALID_INDIRECT)) {
        fprintf(stderr, "DIAG mut=%d err=%u fail_op=%u fail_reg=%#x fail_info=%#x disp=%u cs_obj=%u cs_load=%u\n",
                (int)mut, ctx->error, ctx->fail_op, ctx->fail_reg, ctx->fail_info,
                ctx->dispatches, ctx->stage[2].object_ready, ctx->stage[2].load_ready);
    }
    if (out_dispatches) *out_dispatches = ctx->dispatches;
    if (out_written_mask) {
        uint32_t mask = 0;
        for (uint32_t i = 0; i < ctx->written_count; i++) {
            if (ctx->written_handles[i] < 32u) mask |= (1u << ctx->written_handles[i]);
        }
        *out_written_mask = mask;
    }
    if (out_err) *out_err = ctx->error;

    free(ctx);
    free(ib_mem);
    free(cs_mem);
    return ok;
}

static void test_a505_compute_0257(void)
{
    uint32_t disp = 0, wmask = 0, err = 0;

    /* 1. Valid direct CP_EXEC_CS dispatch */
    bool ok = run_compute_case(CS_VALID_DIRECT, &disp, &wmask, &err);
    if (!ok) fprintf(stderr, "FAIL CS_VALID_DIRECT: err=%u\n", err);
    assert(ok && disp == 1u);
    /* SSBO handle 3 must be marked written */
    assert((wmask & (1u << 3)) != 0u);

    /* 2. Valid indirect CP_EXEC_CS_INDIRECT dispatch */
    ok = run_compute_case(CS_VALID_INDIRECT, &disp, &wmask, &err);
    if (!ok) fprintf(stderr, "FAIL CS_VALID_INDIRECT: err=%u\n", err);
    assert(ok && disp == 1u);

    /* 3. Default-closed gate (compute_enabled == false) MUST reject */
    assert(!run_compute_case(CS_DISABLED_GATE, &disp, &wmask, &err));

    /* 4. Negative security cases MUST all reject */
    assert(!run_compute_case(CS_UNOWNED_SSBO, &disp, &wmask, &err));
    assert(!run_compute_case(CS_ZERO_GRID_X, &disp, &wmask, &err));
    assert(!run_compute_case(CS_OVERSIZED_GRID_X, &disp, &wmask, &err));
    assert(!run_compute_case(CS_UNOWNED_INDIRECT, &disp, &wmask, &err));
    assert(!run_compute_case(CS_BAD_IR3_NO_END, &disp, &wmask, &err));
    assert(!run_compute_case(CS_BAD_IR3_NONZERO_PAD, &disp, &wmask, &err));
    assert(!run_compute_case(CS_CONFIG_MISMATCH, &disp, &wmask, &err));

    printf("PASS: 0257 A505 compute PM4/register/state/IR3 admission (2 valid + 8 negative tests)\n");
}

int main(void)
{
    test_multiclient_0256();
    test_a505_compute_0257();
    printf("ALL UGG METAL KERNEL CONTRACT TESTS PASSED\n");
    return 0;
}
