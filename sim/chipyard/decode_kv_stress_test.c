/* decode_kv stress test: soak + DMA edge cases + KV/attention sweeps.
 * Runs on the Chipyard/Verilator DecodeKvRocketConfig with the real RTL.
 *
 * Scratchpad contents are probed through the GEMM: with all activations = 1
 * and scale = 256 the accumulator equals the sum of the signed INT4 nibbles of
 * the low 32 bits of the selected scratchpad word (8 for 0x11111111).
 */
#include <stdint.h>
#include "mmio.h"

#define BASE 0x7000L

#define REG_DKVT_ID        0x00
#define REG_STATUS         0x08
#define REG_DMA_SRC        0x10
#define REG_DMA_DST        0x14
#define REG_DMA_LEN        0x18
#define REG_DMA_STRIDE     0x1C
#define REG_DMA_CTRL       0x20
#define REG_DMA_BYTES      0x28
#define REG_GEMM_WADDR     0x34
#define REG_GEMM_ACT_LO    0x38
#define REG_GEMM_ACT_HI    0x3C
#define REG_GEMM_SCALE     0x40
#define REG_GEMM_CMD       0x44
#define REG_GEMM_ACC       0x48
#define REG_PT_IDX         0x50
#define REG_PT_PHYS        0x54
#define REG_PT_WE          0x58
#define REG_KV_REQ_HT      0x5C
#define REG_KV_REQ_CTRL    0x60
#define REG_KV_K_BASE      0x64
#define REG_KV_V_BASE      0x68
#define REG_KV_ADDR        0x6C
#define REG_KV_BYTES       0x70
#define REG_ATTN_START     0x74
#define REG_ATTN_CTX_LEN   0x78
#define REG_ATTN_SCALE     0x7C
#define REG_ATTN_QK        0x80
#define REG_ATTN_FEED      0x84
#define REG_ATTN_SCORE     0x88
#define REG_ATTN_STATUS    0x8C

#define STATUS_DMA_DONE    (1u << 2)
#define STATUS_DESC_READY  (1u << 0)

static inline uint32_t rd(uint32_t off) { return reg_read32(BASE + off); }
static inline void wr(uint32_t off, uint32_t v) { reg_write32(BASE + off, v); }

/* SiFive UART0 TX (from the generated device tree) for progress checkpoints. */
#define UART_TX (*(volatile uint32_t *)0x10020000u)
static void puts1(const char *s) { while (*s) UART_TX = (uint8_t)*s++; }

static volatile uint32_t dma_buf[32] __attribute__((aligned(16)));
static uint32_t exp_dma_bytes;

/* ---- DMA helpers ---- */
static void dma_start(uint32_t src, uint32_t dst, uint32_t len, uint32_t stride, uint32_t buf) {
    wr(REG_DMA_SRC, src); wr(REG_DMA_DST, dst); wr(REG_DMA_LEN, len);
    wr(REG_DMA_STRIDE, stride); wr(REG_DMA_CTRL, 1u | (buf << 1));
}

/* Wait for completion. `before` is the cumulative byte count captured before
 * starting the descriptor; requiring the exact delta is race-free (done alone
 * can be stale from the previous descriptor). */
static int dma_wait(uint32_t before, uint32_t inc) {
    for (volatile int i = 0; i < 400000; i++) {
        uint32_t now = rd(REG_DMA_BYTES);
        if (((now - before) == inc) && (rd(REG_STATUS) & STATUS_DMA_DONE))
            return 0;
    }
    return -1;
}

/* ---- GEMM helpers (also used to probe scratchpad words) ---- */
static void gemm_cfg(void) {
    wr(REG_GEMM_ACT_LO, 0x01010101u);
    wr(REG_GEMM_ACT_HI, 0x01010101u);
    wr(REG_GEMM_SCALE, 256);
}
static int32_t gemm_clear(uint32_t waddr) {
    wr(REG_GEMM_WADDR, waddr); wr(REG_GEMM_CMD, 0b011);
    return (int32_t)rd(REG_GEMM_ACC);
}
static int32_t gemm_add(uint32_t waddr) {
    wr(REG_GEMM_WADDR, waddr); wr(REG_GEMM_CMD, 0b101);
    return (int32_t)rd(REG_GEMM_ACC);
}

/* ---- KV helpers ---- */
static void kv_prog(uint32_t idx, uint32_t phys) {
    wr(REG_PT_IDX, idx); wr(REG_PT_PHYS, phys); wr(REG_PT_WE, 1);
}
static void kv_req(uint32_t token, uint32_t head, uint32_t is_v, uint32_t int8) {
    wr(REG_KV_REQ_HT, (token << 8) | head);
    wr(REG_KV_REQ_CTRL, 4u | (int8 ? 2u : 0u) | (is_v ? 1u : 0u));
}

/* ---- attention helpers ---- */
static void attn_begin(uint32_t ctx, int32_t scale) {
    wr(REG_ATTN_CTX_LEN, ctx);
    wr(REG_ATTN_SCALE, (uint32_t)scale);
    wr(REG_ATTN_START, 1);
}
static void attn_feed(int32_t q, int32_t k, int last_dim, int last_tok) {
    wr(REG_ATTN_QK, ((uint32_t)k << 16) & 0xFFFF0000u | ((uint32_t)q & 0xFFFFu));
    wr(REG_ATTN_FEED, 4u | (last_dim ? 1u : 0u) | (last_tok ? 2u : 0u));
}
static int attn_wait_done(void) {
    for (volatile int i = 0; i < 400000; i++)
        if (rd(REG_ATTN_STATUS) & 0x2) return 0;
    return -1;
}

int main(void) {
    if (rd(REG_DKVT_ID) != 0x444B5654u) return 1;

    gemm_cfg();
    kv_prog(1, 0x1000);
    wr(REG_KV_K_BASE, 0);
    wr(REG_KV_V_BASE, 0);

    puts1("soak\n");
    /* ---------- 1. soak: full sequence 100x ---------- */
    for (int it = 0; it < 100; it++) {
        for (int i = 0; i < 32; i++) dma_buf[i] = 0x11111111u;
        asm volatile("fence" ::: "memory");

        dma_start((uint32_t)(uintptr_t)&dma_buf[0], 0, 8, 1, it & 1);
        if (dma_wait(exp_dma_bytes, 128)) return 100;
        exp_dma_bytes += 128;
        if (rd(REG_DMA_BYTES) != exp_dma_bytes) return 101;

        if (gemm_clear(0) != 8)  return 102;
        if (gemm_add(1) != 16)   return 103;
        if (gemm_add(2) != 24)   return 104;
        if (gemm_add(3) != 32)   return 105;

        kv_req(16, 0, 0, 1);
        if (rd(REG_KV_ADDR) != 0x1000u) return 106;

        attn_begin(2, 256);
        for (int tok = 0; tok < 2; tok++)
            for (int d = 0; d < 8; d++)
                attn_feed(1, 1, d == 7, tok == 1 && d == 7);
        if (attn_wait_done()) return 107;
        if ((int32_t)rd(REG_ATTN_SCORE) != 8) return 108;
    }

    puts1("soak-ok\n");
#ifdef STOP_AFTER_SOAK
    return 0;
#endif
    /* ---------- 2. DMA edge cases ---------- */
    /* stride > 1: beat 0 = word 0 (0x11..), beat 1 = word 2 (0x22..) */
    for (int i = 0; i < 32; i++) dma_buf[i] = 0;
    for (int i = 0; i < 4; i++) { dma_buf[i] = 0x11111111u; dma_buf[8 + i] = 0x22222222u; }
    asm volatile("fence" ::: "memory");
    puts1("stride\n");
    dma_start((uint32_t)(uintptr_t)&dma_buf[0], 4, 2, 2, 0);
    if (dma_wait(exp_dma_bytes, 32)) return 200;
    exp_dma_bytes += 32;
    if (gemm_clear(4) != 8) return 201;
    if (gemm_add(5) != 24) return 202;

    puts1("stride-ok\nlen0\n");
    /* len_beats = 0: completes immediately, moves nothing */
    uint32_t bytes_before = rd(REG_DMA_BYTES);
    dma_start((uint32_t)(uintptr_t)&dma_buf[0], 0, 0, 1, 0);
    for (volatile int i = 0; i < 100; i++) ;
    if (!(rd(REG_STATUS) & STATUS_DMA_DONE)) return 210;
    if (rd(REG_DMA_BYTES) != bytes_before) return 211;
    if (!(rd(REG_STATUS) & STATUS_DESC_READY)) return 212;

    puts1("len0-ok\nmaxlen\n");
    /* max length: fill the whole 4096-entry scratchpad (64 KiB) */
    volatile uint32_t *big = (volatile uint32_t *)0x80100000;
    for (int i = 0; i < 4096 * 4; i++) big[i] = 0x11111111u;
    asm volatile("fence" ::: "memory");
    dma_start((uint32_t)(uintptr_t)big, 0, 4096, 1, 0);
    if (dma_wait(exp_dma_bytes, 4096 * 16)) return 220;
    exp_dma_bytes += 4096 * 16;
    if (gemm_clear(0) != 8) return 221;
    if (gemm_add(4095) != 16) return 222;

    puts1("maxlen-ok\npage\n");
    /* page-crossing source (64 B before a 2 MiB boundary, 128 B read) */
    volatile uint32_t *edge = (volatile uint32_t *)(0x80200000u - 64);
    for (int i = 0; i < 32; i++) edge[i] = 0x11111111u;
    asm volatile("fence" ::: "memory");
    dma_start((uint32_t)(uintptr_t)edge, 8, 8, 1, 0);
    if (dma_wait(exp_dma_bytes, 128)) return 230;
    exp_dma_bytes += 128;
    if (gemm_clear(8) != 8) return 231;

    puts1("page-ok\nback2back\n");
    /* back-to-back descriptors, buf_sel toggling, start right after done */
    if (!(rd(REG_STATUS) & STATUS_DESC_READY)) return 240;
    dma_start((uint32_t)(uintptr_t)&dma_buf[0], 0, 4, 1, 0);
    if (dma_wait(exp_dma_bytes, 64)) return 241;
    exp_dma_bytes += 64;
    if (!(rd(REG_STATUS) & STATUS_DESC_READY)) return 242;
    dma_start((uint32_t)(uintptr_t)&dma_buf[0], 0, 2, 1, 1);
    if (dma_wait(exp_dma_bytes, 32)) return 243;
    exp_dma_bytes += 32;
    if (rd(REG_DMA_BYTES) != exp_dma_bytes) return 244;

    puts1("dma-ok\nkvattn\n");
#ifdef STOP_AFTER_DMA
    return 0;
#endif
    /* ---------- 3. KV / attention sweeps ---------- */
    kv_prog(0, 0x1000);
    kv_prog(2, 0x3000);
    kv_prog(3, 0x4000);
    wr(REG_KV_V_BASE, 0x8000);

    struct { uint32_t token, head, is_v, int8, addr, bytes; } kv_cases[] = {
        {  0, 0, 0, 1, 0x00001000u,  8 },
        { 15, 0, 0, 1, 0x00001078u,  8 },
        { 16, 0, 0, 1, 0x00001000u,  8 },
        { 47, 2, 1, 1, 0x0000B178u,  8 },
        { 32, 7, 0, 0, 0x00003700u, 16 },
    };
    for (unsigned i = 0; i < sizeof(kv_cases) / sizeof(kv_cases[0]); i++) {
        kv_req(kv_cases[i].token, kv_cases[i].head, kv_cases[i].is_v, kv_cases[i].int8);
        if (rd(REG_KV_ADDR) != kv_cases[i].addr) return 300 + (int)i;
        if ((rd(REG_KV_BYTES) & 0xFFFF) != kv_cases[i].bytes) return 310 + (int)i;
    }

    /* attention: ctx 1 -> 8; ctx 2 scale 128 -> 4; ctx 4 -> 8; negative q*k */
    attn_begin(1, 256);
    for (int d = 0; d < 8; d++) attn_feed(1, 1, d == 7, d == 7);
    if (attn_wait_done()) return 400;
    if ((int32_t)rd(REG_ATTN_SCORE) != 8) return 401;

    attn_begin(2, 128);
    for (int tok = 0; tok < 2; tok++)
        for (int d = 0; d < 8; d++) attn_feed(1, 1, d == 7, tok == 1 && d == 7);
    if (attn_wait_done()) return 402;
    if ((int32_t)rd(REG_ATTN_SCORE) != 4) return 403;

    attn_begin(4, 256);
    for (int tok = 0; tok < 4; tok++)
        for (int d = 0; d < 8; d++) attn_feed(1, 1, d == 7, tok == 3 && d == 7);
    if (attn_wait_done()) return 404;
    if ((int32_t)rd(REG_ATTN_SCORE) != 8) return 405;

    /* latched status: two reads agree; a new start clears the latches */
    uint32_t s1 = rd(REG_ATTN_STATUS), s2 = rd(REG_ATTN_STATUS);
    if (s1 != s2 || !(s1 & 0x2)) return 406;
    attn_begin(1, 256);
    if (rd(REG_ATTN_STATUS) & 0x2) return 407;

    attn_feed(2, -1, 1, 1);
    if (attn_wait_done()) return 408;
    if ((int32_t)rd(REG_ATTN_SCORE) != -2) return 409;

    puts1("ALL-OK\n");
    return 0;
}
