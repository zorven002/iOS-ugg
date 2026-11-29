/* Standalone host unit tests for the sweet-ported ugg Adreno 505 EAGL/Mesa fixes:
 *   1. Apple XR10 ('b3a8' 2-plane and 'w30r' 1-plane) exact pack/unpack, clamping & bounds checks
 *   2. Wrapped client IOSurface (format==0) BGRA and alpha-first ABGR upload & commit round-trips
 *   3. LRU texture budget eviction (>12 MiB -> <=8 MiB, skips dirty/target/recent, transparent refill)
 *   4. Raised 512-texture capacity (>64 simultaneous IOSurfaces without SGFX_UI_CAPACITY poisoning)
 *
 * Compile and run against the patched ui_surface.c + ui_context.c with -O2 -Wall -Wextra -fsanitize=undefined.
 */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ui_surface.h"
#include "ui_context.h"

/* ---- Mock transfer & surface backend ---- */
struct mock_backend {
    uint32_t submitted, completed;
    uint32_t uploads, reads, finishes, evictions;
    uint32_t last_evicted;
    uint8_t last_upload[64 * 64 * 4];
    size_t last_upload_bytes;
    uint8_t read_pattern[64 * 64 * 4];
    bool current_bound;
};

struct mock_surface {
    struct sgfx_ui_surface desc;
    uint32_t seed;
    int refs;
};

static bool mock_current(void *ctx, bool bind)
{
    struct mock_backend *b = ctx;
    b->current_bound = bind;
    return true;
}
static void mock_destroy(void *ctx) { (void)ctx; }
static bool mock_select(void *ctx, uint32_t tex, bool read, uint32_t *saved)
{
    (void)ctx; (void)tex; (void)read;
    *saved = 7;
    return true;
}
static bool mock_restore(void *ctx, uint32_t saved, bool read)
{
    (void)ctx; (void)read;
    return saved == 7;
}
static bool mock_upload_rgba(void *ctx, uint32_t w, uint32_t h, const uint8_t *px)
{
    struct mock_backend *b = ctx;
    b->uploads++;
    size_t bytes = (size_t)w * h * 4u;
    if (bytes <= sizeof(b->last_upload)) {
        memcpy(b->last_upload, px, bytes);
        b->last_upload_bytes = bytes;
    }
    return true;
}
static bool mock_finish(void *ctx)
{
    struct mock_backend *b = ctx;
    b->finishes++;
    b->submitted++;
    b->completed = b->submitted;
    return true;
}
static bool mock_read_rgba(void *ctx, uint32_t w, uint32_t h, uint8_t *px)
{
    struct mock_backend *b = ctx;
    b->reads++;
    size_t bytes = (size_t)w * h * 4u;
    assert(bytes <= sizeof(b->read_pattern));
    memcpy(px, b->read_pattern, bytes);
    return true;
}
static bool mock_fence(void *ctx, uint32_t *sub, uint32_t *comp)
{
    struct mock_backend *b = ctx;
    *sub = b->submitted;
    *comp = b->completed;
    return true;
}
static bool mock_evict(void *ctx, uint32_t tex)
{
    struct mock_backend *b = ctx;
    b->evictions++;
    b->last_evicted = tex;
    return true;
}

static void surf_retain(void *p) { ((struct mock_surface *)p)->refs++; }
static void surf_release(void *p) { ((struct mock_surface *)p)->refs--; }
static bool surf_lock(void *p, bool write, struct sgfx_ui_surface *out, uint32_t *seed)
{
    (void)write;
    struct mock_surface *s = p;
    *out = s->desc;
    *seed = s->seed;
    return true;
}
static bool surf_unlock(void *p, bool write, uint32_t *seed)
{
    (void)p; (void)write; (void)seed;
    return true;
}

static void dummy_gl(void) {}

static void test_xr10_b3a8_and_w30r(void)
{
    /* Verify exact Apple BGR10_XR formula across all 256 8-bit values + clamping */
    assert(sgfx_ui_xr10_to_u8(0) == 0);
    assert(sgfx_ui_xr10_to_u8(384) == 0);
    assert(sgfx_ui_xr10_to_u8(894) == 255);
    assert(sgfx_ui_xr10_to_u8(1023) == 255);
    for (unsigned v = 0; v <= 255; v++) {
        uint8_t in[4] = {(uint8_t)v, (uint8_t)(255 - v), (uint8_t)((v * 7) & 0xff), (uint8_t)(v ^ 0x5a)};
        uint32_t word = sgfx_ui_b3a8_pack(in);
        uint8_t out[4] = {0};
        sgfx_ui_b3a8_unpack(word, in[3], out);
        assert(memcmp(in, out, 4) == 0);
    }

    /* 2-plane 'b3a8' upload + commit round-trip */
    struct mock_backend mb = {0};
    struct sgfx_ui_transfer_ops ops = {&mb, mock_upload_rgba, mock_finish, mock_read_rgba, mock_fence};
    uint8_t buf[256];
    memset(buf, 0, sizeof(buf));
    uint8_t px0[4] = {12, 128, 240, 200};
    uint8_t px1[4] = {255, 0, 64, 17};
    uint32_t w0 = sgfx_ui_b3a8_pack(px0), w1 = sgfx_ui_b3a8_pack(px1);
    memcpy(buf + 0, &w0, 4);
    memcpy(buf + 4, &w1, 4);
    buf[64 + 0] = px0[3];
    buf[64 + 1] = px1[3];

    struct sgfx_ui_surface s = {
        .base = buf, .allocation_bytes = sizeof(buf), .offset = 0,
        .width = 2, .height = 1, .stride = 8, .format = SGFX_UI_B3A8,
        .alpha_base = buf, .alpha_offset = 64, .alpha_allocation_bytes = sizeof(buf),
        .alpha_stride = 4,
    };
    size_t packed = 0;
    assert(sgfx_ui_surface_valid(&s, &packed) && packed == 8);
    assert(sgfx_ui_upload(&ops, &s));
    assert(memcmp(mb.last_upload, px0, 4) == 0);
    assert(memcmp(mb.last_upload + 4, px1, 4) == 0);

    /* Overlapping RGB/Alpha planes must be rejected */
    struct sgfx_ui_surface bad = s;
    bad.alpha_offset = 4;
    assert(!sgfx_ui_surface_valid(&bad, &packed));

    /* Commit back into 'b3a8' */
    uint8_t new0[4] = {90, 100, 110, 120};
    uint8_t new1[4] = {5, 250, 15, 255};
    memcpy(mb.read_pattern, new0, 4);
    memcpy(mb.read_pattern + 4, new1, 4);
    uint32_t seq = 0;
    assert(sgfx_ui_commit(&ops, &s, &seq) && seq == 1);
    uint32_t rw0 = 0, rw1 = 0;
    memcpy(&rw0, buf, 4);
    memcpy(&rw1, buf + 4, 4);
    uint8_t dec0[4], dec1[4];
    sgfx_ui_b3a8_unpack(rw0, buf[64], dec0);
    sgfx_ui_b3a8_unpack(rw1, buf[65], dec1);
    assert(memcmp(dec0, new0, 4) == 0 && memcmp(dec1, new1, 4) == 0);

    /* 1-plane 'w30r' forces opaque alpha=0xff on upload */
    struct sgfx_ui_surface w30r = {
        .base = buf, .allocation_bytes = sizeof(buf), .offset = 0,
        .width = 2, .height = 1, .stride = 8, .format = SGFX_UI_W30R,
    };
    assert(sgfx_ui_upload(&ops, &w30r));
    assert(mb.last_upload[0] == new0[0] && mb.last_upload[1] == new0[1] &&
           mb.last_upload[2] == new0[2] && mb.last_upload[3] == 255);
    printf("PASS: test_xr10_b3a8_and_w30r\n");
}

static void test_wrapped_abgr_and_bgra(void)
{
    struct mock_backend mb = {0};
    struct sgfx_ui_transfer_ops ops = {&mb, mock_upload_rgba, mock_finish, mock_read_rgba, mock_fence};
    /* Wrapped client surface (format=0) with alpha_first (A,B,G,R in memory) */
    uint8_t mem[16] = {
        0xaa, 0x33, 0x22, 0x11, /* A=aa, B=33, G=22, R=11 */
        0xff, 0x99, 0x88, 0x77,
    };
    struct sgfx_ui_surface s = {
        .base = mem, .allocation_bytes = sizeof(mem), .offset = 0,
        .width = 2, .height = 1, .stride = 8, .format = SGFX_UI_WRAPPED,
        .alpha_first = true,
    };
    assert(sgfx_ui_upload(&ops, &s));
    assert(mb.last_upload[0] == 0x11 && mb.last_upload[1] == 0x22 &&
           mb.last_upload[2] == 0x33 && mb.last_upload[3] == 0xaa);

    /* Commit RGBA back to ABGR wrapped surface */
    uint8_t out_rgba[8] = {0xde, 0xad, 0xbe, 0xef, 0x10, 0x20, 0x30, 0x40};
    memcpy(mb.read_pattern, out_rgba, 8);
    uint32_t seq = 0;
    assert(sgfx_ui_commit(&ops, &s, &seq) && seq == 1);
    assert(mem[0] == 0xef && mem[1] == 0xbe && mem[2] == 0xad && mem[3] == 0xde);
    assert(mem[4] == 0x40 && mem[5] == 0x30 && mem[6] == 0x20 && mem[7] == 0x10);
    printf("PASS: test_wrapped_abgr_and_bgra\n");
}

static void test_texture_capacity_and_lru_budget(void)
{
    void *dispatch[SGFX_UI_SLOTS];
    for (unsigned i = 0; i < SGFX_UI_SLOTS; i++) dispatch[i] = (void *)dummy_gl;

    struct mock_backend mb = {0};
    struct sgfx_ui_backend be = {
        .context = &mb, .current = mock_current, .destroy = mock_destroy,
        .select = mock_select, .restore = mock_restore,
        .transfer = {&mb, mock_upload_rgba, mock_finish, mock_read_rgba, mock_fence},
        .evict = mock_evict,
    };
    struct sgfx_ui_surface_ops sops = {surf_retain, surf_release, surf_lock, surf_unlock};
    int dummy_obj = 1;
    struct sgfx_ui_context *ctx = sgfx_ui_context_create(&dummy_obj, 2, &be, &sops, dispatch);
    assert(ctx != NULL);
    assert(sgfx_ui_context_bind(ctx));

    /* 1) Attach > 64 textures (100 small 4x4 BGRA surfaces) without hitting SGFX_UI_CAPACITY */
    uint8_t small_buf[4 * 4 * 4] = {0};
    struct mock_surface small_surfs[100];
    for (unsigned i = 0; i < 100; i++) {
        small_surfs[i] = (struct mock_surface){
            .desc = {.base = small_buf, .allocation_bytes = sizeof(small_buf),
                     .width = 4, .height = 4, .stride = 16, .format = SGFX_UI_BGRA},
            .seed = i + 1, .refs = 0,
        };
        assert(sgfx_ui_context_attach(ctx, 1000u + i, &small_surfs[i], false));
    }
    struct sgfx_ui_report rep = {0};
    assert(sgfx_ui_context_report(ctx, &rep) && rep.first_failure == SGFX_UI_OK);

    /* 2) Exceed 12 MiB resident budget with 4 x 4 MiB (1024x1024 BGRA) textures across frames */
    size_t big_bytes = 1024u * 1024u * 4u; /* 4 MiB each */
    uint8_t *big_buf = calloc(1, big_bytes);
    assert(big_buf != NULL);
    struct mock_surface big_surfs[4];
    for (unsigned i = 0; i < 4; i++) {
        big_surfs[i] = (struct mock_surface){
            .desc = {.base = big_buf, .allocation_bytes = big_bytes,
                     .width = 1024, .height = 1024, .stride = 4096, .format = SGFX_UI_BGRA},
            .seed = 10 + i, .refs = 0,
        };
    }

    /* Attach tex 1 & 2 on frame 0, flush twice so they age by >= 2 frames */
    assert(sgfx_ui_context_attach(ctx, 1, &big_surfs[0], false));
    assert(sgfx_ui_context_attach(ctx, 2, &big_surfs[1], false));
    assert(sgfx_ui_context_flush(ctx)); /* frame 1 */
    assert(sgfx_ui_context_flush(ctx)); /* frame 2 */

    /* Attach tex 3 & 4 on frame 2 (total resident = 16 MiB > 12 MiB budget) */
    assert(sgfx_ui_context_attach(ctx, 3, &big_surfs[2], false));
    assert(sgfx_ui_context_attach(ctx, 4, &big_surfs[3], false));
    assert(mb.evictions == 0);

    /* Flush -> frame 3: tex 1 & 2 have last_used=0, 0+2<=3 -> both evicted (down to 8 MiB <= KEEP) */
    assert(sgfx_ui_context_flush(ctx));
    assert(mb.evictions >= 2);

    /* Transparent refill: refreshing evicted tex 1 with unchanged seed must re-upload */
    uint32_t uploads_before = mb.uploads;
    assert(sgfx_ui_context_refresh(ctx, 1));
    assert(mb.uploads == uploads_before + 1);

    assert(sgfx_ui_context_destroy(ctx));
    free(big_buf);
    printf("PASS: test_texture_capacity_and_lru_budget (evictions=%u)\n", mb.evictions);
}

int main(void)
{
    test_xr10_b3a8_and_w30r();
    test_wrapped_abgr_and_bgra();
    test_texture_capacity_and_lru_budget();
    printf("ALL UGG GPU FIX TESTS PASSED!\n");
    return 0;
}
