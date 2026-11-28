/*
 * Simulated Goodix GT9xx I2C slave test against the ACTUAL patched
 * santoni_touch_driver.h (reconstructed from xnu/patches/0001..0231).
 */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uintptr_t vm_offset_t;
typedef int wait_result_t;
typedef void *thread_t;
typedef void (*thread_continue_t)(void *, wait_result_t);
#define KERN_SUCCESS 0
#define NSEC_PER_MSEC 1000000ULL
#define __unused __attribute__((unused))
#define panic(...) do { fprintf(stderr, "PANIC\n"); abort(); } while (0)

static uint64_t mock_time;
static uint64_t mach_absolute_time(void) { return ++mock_time; }
static void clock_interval_to_deadline(uint32_t interval, uint32_t scale, uint64_t *res) {
    (void)scale; *res = mock_time + interval;
}
#define NSEC_PER_USEC 1000U
static void delay(int us) { (void)us; }
static void delay_for_interval(uint32_t interval, uint64_t scale) { (void)interval; (void)scale; }
static bool PE_parse_boot_argn(const char *arg, void *val, int max) { (void)arg; (void)val; (void)max; return false; }
static int kernel_thread_start(thread_continue_t f, void *p, thread_t *t) { (void)f; (void)p; (void)t; return 0; }
static void thread_deallocate(thread_t t) { (void)t; }
static bool sweet_hid_buttons_ready(void) { return true; }
static void sweet_hid_key(int k, int d) { (void)k; (void)d; }
static void sweet_hid_touch(int f, int d, int x, int y) { (void)f; (void)d; (void)x; (void)y; }
static void santoni_mock_barrier(const char *fn, const char *b) { (void)fn; (void)b; }
static int mock_l6_votes;

/* Minimal TLMM MMIO backing + software I2C slave state machine */
static uint8_t tlmm_mem[0x60000];
static vm_offset_t ml_io_map(uint64_t pa, size_t sz) { (void)pa; (void)sz; return (vm_offset_t)tlmm_mem; }

/* Simulated Goodix GT9xx device */
static uint8_t gt_addr = 0x5d;
static uint8_t gt_regs[0x100]; /* mapped 0x8140..0x823f */
static int gt_status_clears;
static int i2c_state; /* 0=idle, 1=addr, 2=reg_hi, 3=reg_lo, 4=write_val, 5=read_data */
static int bit_idx;
static uint8_t cur_byte;
static uint16_t cur_reg;
static bool is_read;
static int prev_scl = 1, prev_sda = 1;
static int slave_sda = 1; /* 1=release, 0=drive low */

static void update_pins(void) {
    uint32_t *scl_cfg = (uint32_t *)(tlmm_mem + 11 * 0x1000);
    uint32_t *scl_io  = (uint32_t *)(tlmm_mem + 11 * 0x1000 + 4);
    uint32_t *sda_cfg = (uint32_t *)(tlmm_mem + 10 * 0x1000);
    uint32_t *sda_io  = (uint32_t *)(tlmm_mem + 10 * 0x1000 + 4);

    int host_scl = ((*scl_cfg & (1u << 9)) && !(*scl_io & 2u)) ? 0 : 1;
    int host_sda = ((*sda_cfg & (1u << 9)) && !(*sda_io & 2u)) ? 0 : 1;
    int sda_line = host_sda & slave_sda;

    /* START: SDA falls while SCL high */
    if (prev_scl == 1 && host_scl == 1 && prev_sda == 1 && host_sda == 0) {
        i2c_state = 1; bit_idx = 0; cur_byte = 0; slave_sda = 1;
    }
    /* STOP: SDA rises while SCL high */
    else if (prev_scl == 1 && host_scl == 1 && prev_sda == 0 && host_sda == 1) {
        i2c_state = 0; slave_sda = 1;
    }
    /* Rising SCL: sample host bit */
    else if (prev_scl == 0 && host_scl == 1 && i2c_state != 0) {
        if (i2c_state >= 1 && i2c_state <= 4) {
            if (bit_idx < 8) {
                cur_byte = (uint8_t)((cur_byte << 1) | host_sda);
                bit_idx++;
            } else {
                bit_idx = 9; /* ACK sampled */
            }
        } else if (i2c_state == 5) {
            if (bit_idx == 8) {
                /* Host ACK/NACK sampled */
                if (host_sda == 0) { cur_reg++; bit_idx = 9; }
                else { i2c_state = 0; }
            } else {
                bit_idx++;
            }
        }
    }
    /* Falling SCL: prepare slave SDA for ACK or next read bit */
    else if (prev_scl == 1 && host_scl == 0 && i2c_state != 0) {
        if (i2c_state >= 1 && i2c_state <= 4) {
            if (bit_idx == 8) {
                if (i2c_state == 1) {
                    if ((cur_byte >> 1) == gt_addr) {
                        is_read = (cur_byte & 1) != 0;
                        slave_sda = 0; /* ACK */
                    } else {
                        slave_sda = 1; /* NACK */
                        i2c_state = 0;
                    }
                } else {
                    slave_sda = 0; /* ACK */
                }
            } else if (bit_idx == 9) {
                slave_sda = 1;
                bit_idx = 0;
                if (i2c_state == 1) {
                    if (is_read) {
                        i2c_state = 5;
                        cur_byte = (cur_reg >= 0x8140 && cur_reg < 0x8240) ? gt_regs[cur_reg - 0x8140] : 0;
                        slave_sda = (cur_byte & 0x80) ? 1 : 0;
                    } else {
                        i2c_state = 2; cur_byte = 0;
                    }
                } else if (i2c_state == 2) {
                    cur_reg = (uint16_t)(cur_byte << 8);
                    i2c_state = 3; cur_byte = 0;
                } else if (i2c_state == 3) {
                    cur_reg |= cur_byte;
                    i2c_state = 4; cur_byte = 0;
                } else if (i2c_state == 4) {
                    if (cur_reg >= 0x8140 && cur_reg < 0x8240) {
                        gt_regs[cur_reg - 0x8140] = cur_byte;
                        if (cur_reg == 0x814e && cur_byte == 0) gt_status_clears++;
                    }
                    cur_reg++; cur_byte = 0;
                }
            }
        } else if (i2c_state == 5) {
            if (bit_idx < 8) {
                slave_sda = (cur_byte & (1u << (7 - bit_idx))) ? 1 : 0;
            } else if (bit_idx == 8) {
                slave_sda = 1; /* release for host ACK/NACK */
            } else if (bit_idx == 9) {
                bit_idx = 0;
                cur_byte = (cur_reg >= 0x8140 && cur_reg < 0x8240) ? gt_regs[cur_reg - 0x8140] : 0;
                slave_sda = (cur_byte & 0x80) ? 1 : 0;
            }
        }
    }

    sda_line = host_sda & slave_sda;
    *scl_io = (*scl_io & ~1u) | (uint32_t)host_scl;
    *sda_io = (*sda_io & ~1u) | (uint32_t)sda_line;
    prev_scl = host_scl;
    prev_sda = host_sda;
}

#define santoni_mock_barrier(fn, b) update_pins()

/* Stub unused symbols pulled by header */
#define lck_mtx_t int
#define lck_grp_t int
#define LCK_GRP_DECLARE(name, str) int name
#define LCK_MTX_DECLARE(name, grp) int name
#define __builtin_arm_yield() ((void)0)
#define lck_mtx_init(a,b,c) ((void)0)
#define lck_mtx_lock(a) ((void)0)
#define lck_mtx_unlock(a) ((void)0)
#define lck_grp_alloc_init(a,b) NULL
#define LCK_ATTR_NULL 0
#define LCK_GRP_ATTR_NULL 0
#define OSCompareAndSwap(a,b,c) 1
#define IOLog printf

#include "santoni_touch_driver.h"

int main(void) {
    vm_offset_t tlmm = (vm_offset_t)tlmm_mem;
    memset(tlmm_mem, 0, sizeof(tlmm_mem));
    memset(gt_regs, 0, sizeof(gt_regs));
    /* Product ID "917D" at 0x8140 */
    gt_regs[0] = '9'; gt_regs[1] = '1'; gt_regs[2] = '7'; gt_regs[3] = 'D';
    update_pins();

    /* 1. Probe Goodix at 0x5d */
    santoni_gt9xx_addr = 0;
    assert(santoni_gt9xx_probe_addr(tlmm, 0x5d) == true);
    assert(santoni_gt9xx_addr == 0x5d);
    assert(gt_status_clears == 1);

    /* 2. Buffer not ready (0x814E bit 7 == 0) -> returns GT9XX_NO_DATA (-3) */
    gt_regs[0x0e] = 0x00;
    struct santoni_touch_point pts[10];
    assert(santoni_gt9xx_read_points(tlmm, pts, 10) == GT9XX_NO_DATA);

    /* 3. Two simultaneous fingers (0x814E = 0x82): id=0 (360,640), id=2 (120,900) */
    gt_regs[0x0e] = 0x82;
    gt_regs[0x0f + 0] = 0; gt_regs[0x0f + 1] = (uint8_t)(360 & 0xff); gt_regs[0x0f + 2] = (uint8_t)(360 >> 8);
    gt_regs[0x0f + 3] = (uint8_t)(640 & 0xff); gt_regs[0x0f + 4] = (uint8_t)(640 >> 8);
    gt_regs[0x0f + 8] = 2; gt_regs[0x0f + 9] = (uint8_t)(120 & 0xff); gt_regs[0x0f + 10] = (uint8_t)(120 >> 8);
    gt_regs[0x0f + 11] = (uint8_t)(900 & 0xff); gt_regs[0x0f + 12] = (uint8_t)(900 >> 8);
    int n = santoni_gt9xx_read_points(tlmm, pts, 10);
    assert(n == 2);
    assert(pts[0].id == 0 && pts[0].x == 360 && pts[0].y == 640 && pts[0].down == true);
    assert(pts[1].id == 2 && pts[1].x == 120 && pts[1].y == 900 && pts[1].down == true);
    assert(gt_regs[0x0e] == 0x00); /* cleared by driver! */

    /* 4. All fingers lifted (0x814E = 0x80) -> returns 0 and clears status */
    gt_regs[0x0e] = 0x80;
    assert(santoni_gt9xx_read_points(tlmm, pts, 10) == 0);
    assert(gt_regs[0x0e] == 0x00);

    /* 5. Alternate address 0x14 */
    gt_addr = 0x14;
    santoni_gt9xx_addr = 0;
    assert(santoni_gt9xx_probe_addr(tlmm, 0x5d) == false);
    assert(santoni_gt9xx_probe_addr(tlmm, 0x14) == true);
    assert(santoni_gt9xx_addr == 0x14);

    printf("ALL GOODIX GT9XX SIMULATED-I2C CONTRACT TESTS PASSED (5/5)!\n");
    return 0;
}