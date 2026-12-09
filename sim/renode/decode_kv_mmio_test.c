/* Bare-metal RISC-V board test for the decode_kv MMIO ABI.
 * Runs on Renode riscv_virt with the decode_kv PythonPeripheral model
 * (see sim/renode/decode_kv_accel.py), mirroring the Chipyard test in
 * sim/chipyard/decode_kv_mmio_test.c.
 */
#include <stdint.h>

#ifndef DECODEKV_MMIO_BASE
#define DECODEKV_MMIO_BASE 0x10040000UL
#endif

#ifndef UART0
#define UART0 0x10000000UL
#endif

#define REG32(off) (*(volatile uint32_t *)(DECODEKV_MMIO_BASE + (off)))

/* register map (DecodeKvPeripheral.scala) */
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

static volatile uint32_t dma_buf[32] __attribute__((aligned(16)));

static void putc1(char c) { *(volatile uint8_t *)UART0 = (uint8_t)c; }
static void puts1(const char *s) { while (*s) { if (*s == '\n') putc1('\r'); putc1(*s++); } }
static void hex32(uint32_t v) {
    static const char *h = "0123456789abcdef";
    puts1("0x");
    for (int i = 7; i >= 0; --i) putc1(h[(v >> (i * 4)) & 0xF]);
}
static void dec(int v) {
    char b[12]; int n = 0;
    if (v < 0) { putc1('-'); v = -v; }
    do { b[n++] = '0' + (v % 10); v /= 10; } while (v);
    while (n) putc1(b[--n]);
}
static int fail(int code) { puts1("RESULT: FAIL code="); dec(code); puts1("\n"); for (;;) ; }

int main(void) {
    puts1("\n=== decode_kv MMIO ABI test (Renode) ===\n");

    uint32_t id = REG32(REG_DKVT_ID);
    puts1("ID="); hex32(id); puts1("\n");
    if (id != 0x444B5654u) return fail(1);

    /* ---- DMA: 8 beats x 16B from dma_buf into scratchpad ---- */
    for (int i = 0; i < 32; i++) dma_buf[i] = 0x11111111u;
    asm volatile("fence" ::: "memory");

    REG32(REG_DMA_SRC) = (uint32_t)(uintptr_t)&dma_buf[0];
    REG32(REG_DMA_DST) = 0;
    REG32(REG_DMA_LEN) = 8;
    REG32(REG_DMA_STRIDE) = 1;
    REG32(REG_DMA_CTRL) = 1;

    int ok = 0;
    for (volatile int i = 0; i < 200000; i++) {
        if (REG32(REG_STATUS) & (1u << 2)) { ok = 1; break; }
    }
    if (!ok) return fail(2);
    uint32_t bytes = REG32(REG_DMA_BYTES);
    puts1("DMA bytes="); dec(bytes); puts1("\n");
    if (bytes != 128) return fail(3);

    /* ---- GEMM: clear + 3 adds, 8 lanes of (w=1,a=1) => 32 ---- */
    REG32(REG_GEMM_WADDR) = 0;
    REG32(REG_GEMM_ACT_LO) = 0x01010101u;
    REG32(REG_GEMM_ACT_HI) = 0x01010101u;
    REG32(REG_GEMM_SCALE) = 256;
    REG32(REG_GEMM_CMD) = 0b011;               /* valid + clear */
    REG32(REG_GEMM_WADDR) = 1; REG32(REG_GEMM_CMD) = 0b101;
    REG32(REG_GEMM_WADDR) = 2; REG32(REG_GEMM_CMD) = 0b101;
    REG32(REG_GEMM_WADDR) = 3; REG32(REG_GEMM_CMD) = 0b101;
    int32_t acc = (int32_t)REG32(REG_GEMM_ACC);
    puts1("GEMM acc="); dec(acc); puts1("\n");
    if (acc != 32) return fail(4);

    /* ---- KV pager: token 16 -> page 1 -> phys 0x1000 ---- */
    REG32(REG_PT_IDX) = 1;
    REG32(REG_PT_PHYS) = 0x1000;
    REG32(REG_PT_WE) = 1;
    REG32(REG_KV_K_BASE) = 0;
    REG32(REG_KV_V_BASE) = 0;
    REG32(REG_KV_REQ_HT) = (16u << 8) | 0u;    /* token=16, head=0 */
    REG32(REG_KV_REQ_CTRL) = 0b110;            /* valid, K, int8 */
    uint32_t kv_addr = REG32(REG_KV_ADDR);
    uint32_t kv_bytes = REG32(REG_KV_BYTES) & 0xFFFF;
    puts1("KV addr="); hex32(kv_addr); puts1(" bytes="); dec(kv_bytes); puts1("\n");
    if (kv_addr != 0x00001000u) return fail(5);
    if (kv_bytes != 8u) return fail(6);

    /* ---- attention: 2 tokens x 8 dims, q=k=1, scale=256 => score 8 ---- */
    REG32(REG_ATTN_CTX_LEN) = 2;
    REG32(REG_ATTN_SCALE) = 256;
    REG32(REG_ATTN_START) = 1;
    for (int tok = 0; tok < 2; tok++) {
        for (int d = 0; d < 8; d++) {
            REG32(REG_ATTN_QK) = (1u << 16) | 1u; /* k_hi:q_lo */
            uint32_t feed = (1u << 2);            /* in_valid */
            if (d == 7) feed |= (1u << 0);        /* last_dim */
            if (tok == 1 && d == 7) feed |= (1u << 1); /* last_tok */
            REG32(REG_ATTN_FEED) = feed;
        }
    }
    ok = 0;
    for (volatile int i = 0; i < 200000; i++) {
        if (REG32(REG_ATTN_STATUS) & 0x2) { ok = 1; break; }
    }
    if (!ok) return fail(7);
    int32_t score = (int32_t)REG32(REG_ATTN_SCORE);
    puts1("ATTN score="); dec(score); puts1("\n");
    if (score != 8) return fail(8);

    puts1("RESULT: PASS\n");
    for (;;) ;
}
