/* Phase 1 coherency experiment: graphics accelerator attached in Chipyard.
 *
 * The rasterizer now writes pixels through the CPU's own memory path (SBUS ->
 * L2 -> DRAM) instead of a testbench dictionary. Two variants separate the
 * addressing question from the cache question:
 *
 *   B (cold)   : CPU never touches the framebuffer, then reads it.
 *                Every read misses L1 and reaches L2/DRAM, so this must show
 *                the GPU's pixels. Proves the write path lands in memory.
 *   A (warm)   : CPU pre-fills the same addresses with a sentinel (cached
 *                stores, lines live in L1), then reads without any invalidation.
 *                If this still returns the sentinel, the CPU is reading stale
 *                data - the "no hardware coherence" gap stated in
 *                docs/memory-model.md, now demonstrated rather than assumed.
 *
 * Exit code: 100 + 10*Bmatch + Amatch, where match means the draw left pixels the
 * CPU could read back. The region is 64x64 RGBA = 4096 words = 16 KiB, which fits
 * the 32 KiB L1D, so a stale read in variant A is meaningful rather than an
 * eviction accident. UART prints a summary and, on failure, the pixel-path
 * counters.
 */
#include <stdint.h>

#include "mmio.h"

#define GFX        0x8000L          /* wrapper register block */
#define G_CTRL     0x00
#define G_AWADDR   0x04
#define G_WDATA    0x08
#define G_WSTRB    0x0C
#define G_ARADDR   0x10
#define G_STATUS   0x14
#define G_RDATA    0x18
#define G_ID       0x1C
#define G_PIX      0x20
#define G_IRQ      0x24
#define G_PIXSTATE 0x28   /* [1:0] pixel FSM state, [2] pixBusy, [3] putLegal */
#define G_CNT_REQ  0x2C   /* AXI write requests taken from the accelerator */
#define G_CNT_TLA  0x30   /* PutFullData issued on TileLink */
#define G_CNT_TLD  0x34   /* TileLink responses acknowledged */

#define ST_WR_DONE (1u << 0)
#define ST_RD_DONE (1u << 1)
#define ST_WR_ERR  (1u << 2)
#define ST_RD_ERR  (1u << 3)

/* inner graphics_accel_axi register map */
#define I_VERSION   0x04
#define I_CTRL      0x10
#define I_STATUS    0x14
#define I_IRQ_EN    0x18
#define I_IRQ_ST    0x1C
#define I_FB_BASE   0x20
#define I_FB_STRIDE 0x24
#define I_FB_CFG    0x28
#define I_PIX_COUNT 0x2C
#define I_FB_WRITES 0x50
#define I_FB_DROPPED 0x54
#define I_FB_FAULT  0x58
#define I_START     1u
#define I_DONE      2u
#define I_ERR       4u

#define UART_TX (*(volatile uint32_t *)0x10020000u)
static unsigned tx;
static void uart_init(void) {
    *(volatile uint32_t *)0x10020018 = 4344u;
    *(volatile uint32_t *)0x10020008 = 1u;
}
static void putc_(char c) {
    while (*(volatile uint32_t *)0x10020000u & 0x80000000u) ;
    *(volatile uint32_t *)0x10020000u = (uint8_t)c;
    tx++;
}
static void puts_(const char *s) { while (*s) putc_(*s++); }
static void putu_(uint32_t v) {
    char b[12]; int n = 0;
    do { b[n++] = (char)('0' + (v % 10)); v /= 10; } while (v);
    while (n) putc_(b[--n]);
}
static void puthex_(uint32_t v) {
    static const char h[] = "0123456789abcdef";
    for (int i = 28; i >= 0; i -= 4) putc_(h[(v >> i) & 0xF]);
}

static inline uint32_t rd(uint32_t off) { return reg_read32(GFX + off); }
static inline void wr(uint32_t off, uint32_t v) { reg_write32(GFX + off, v); }

static int wait_bit(uint32_t bit) {
    /* Deliberately tiny. A completed bridge transaction shows up within a few
     * polls; a large budget turns every failure into millions of wasted cycles,
     * and at ~48 us of sim per wall second that costs tens of minutes per run. */
    for (volatile int i = 0; i < 40; i++)
        if (rd(G_STATUS) & bit) return 0;
    return -1;
}

/* Program one register of the wrapped accelerator (AXI4-Lite over the bridge). */
static int axil_w(uint32_t addr, uint32_t data) {
    wr(G_AWADDR, addr); wr(G_WDATA, data); wr(G_WSTRB, 0xF);
    wr(G_CTRL, 1u);
    if (wait_bit(ST_WR_DONE)) return -1;
    return (rd(G_STATUS) & ST_WR_ERR) ? -2 : 0;
}

static int axil_r(uint32_t addr, uint32_t *out) {
    wr(G_ARADDR, addr);
    wr(G_CTRL, 2u);
    if (wait_bit(ST_RD_DONE)) return -1;
    if (rd(G_STATUS) & ST_RD_ERR) return -2;
    *out = rd(G_RDATA);
    return 0;
}

#define SCREEN   64
#define STRIDE   (SCREEN * 4)
#define FB       ((volatile uint32_t *)0x80100000u)   /* 16 KiB */
#define WORDS    (SCREEN * SCREEN)
#define SENTINEL 0xDEADBEEFu
#define COLOR    0xFF336699u
#define FP(v)    ((uint32_t)((int)(v) * 65536))

/* Called when a draw stalls: shows exactly how far the pixel path got.
 * req=0 means the bridge never accepted an AXI request (putLegal/state);
 * req>0, a=0 means TileLink refused to issue; a>0, d=0 means no response. */
static void dump_pixstate(void) {
    puts_("  st"); putu_(rd(G_PIXSTATE));
    puts_(" req"); putu_(rd(G_CNT_REQ));
    puts_(" a"); putu_(rd(G_CNT_TLA));
    puts_(" d"); putu_(rd(G_CNT_TLD));
    puts_(" px"); putu_(rd(G_PIX));
    puts_("\n");
}

/* Program once; the second draw only needs to re-arm and start. Reprogramming
 * all 14 registers per draw was most of the transaction count. */
static int configure(void) {
    if (axil_w(I_FB_BASE, (uint32_t)(uintptr_t)FB)) return 1;
    if (axil_w(I_FB_STRIDE, STRIDE)) return 2;
    if (axil_w(I_FB_CFG, (SCREEN << 16) | SCREEN)) return 3;
    if (axil_w(0x48, COLOR)) return 5;                 /* COLOR */
    if (axil_w(0x30, FP(10))) return 6;                /* V0_X */
    if (axil_w(0x34, FP(10))) return 7;
    if (axil_w(0x38, FP(30))) return 8;
    if (axil_w(0x3C, FP(10))) return 9;
    if (axil_w(0x40, FP(10))) return 10;
    if (axil_w(0x44, FP(30))) return 11;
    return 0;
}

static int start_and_wait(void) {
    /* W1C first so a latch from a previous draw can't read as done, then arm the
     * completion interrupt. The wrapper mirrors the irq pin, so waiting costs one
     * MMIO read per poll instead of a serialized bridge transaction. */
    if (axil_w(I_IRQ_ST, 1u)) return 18;
    if (axil_w(I_IRQ_EN, 1u)) return 19;
    if (axil_w(I_CTRL, I_START)) return 12;

    for (volatile int i = 0; i < 600; i++)
        if (rd(G_IRQ) & 1u) return 0;
    return 16;                    /* completion never signalled */
}

__attribute__((unused)) static int draw(void) {
    int r = configure();
    if (r) return r;
    return start_and_wait();
}

/* Targeted probes, not a bulk scan. Measured: a 1600-word scan took the run from
 * 7 s past its 300 s cap - roughly 1000 cycles per cold load, because this huge
 * core is built with nMSHRs = 0, so L1 misses serialize at full L2/DRAM latency.
 * The verdict only needs a handful of known pixels.
 *
 * Triangle is (10,10),(30,10),(10,30): inside means x>=10, y>=10, x+y <= ~38.
 * Word index = y*64 + x, since STRIDE = 256 bytes = 64 words. */
static const unsigned IN[6]  = { 12*64+12, 20*64+15, 14*64+20, 11*64+11,
                                 12*64+20, 25*64+12 };
static const unsigned OUT[3] = { 55*64+55, 60*64+10, 5*64+5 };

/* Returns 1 if the CPU can see GPU-written pixels, 2 if every probed interior
 * pixel still holds the value the CPU last wrote (a stale cached view), 3 for
 * anything else. */
static int probe(int prefilled) {
    unsigned fresh = 0, stale = 0;
    for (unsigned i = 0; i < 6; i++) {
        uint32_t v = FB[IN[i]];
        if (v == COLOR) fresh++;
        else if (prefilled && v == SENTINEL) stale++;
    }
    /* No pixel outside the triangle may be written: catches stride/offset bugs. */
    for (unsigned i = 0; i < 3; i++)
        if (FB[OUT[i]] == COLOR) return 3;
    if (fresh) return 1;
    if (prefilled && stale == 6) return 2;
    return prefilled ? 3 : 2;
}

/* Stage limiter: run with -DSTAGE=n to stop after stage n. Each run prints
 * "$finish at NNNus; walltime X s", so consecutive stages give a measured cost
 * per phase instead of another guess about where the cycles go. */
#ifndef STAGE
#define STAGE 99
#endif

int main(void) {
    uart_init();
    if (rd(G_ID) != 0x54475055u) { puts_("NOBRIDGE\n"); return 91; }

    uint32_t iv = 0;
    if (axil_r(I_VERSION, &iv) || iv != 2u) { puts_("BADVER\n"); return 92; }
    if (STAGE <= 1) return 711;

    puts_("S\n");

    int rc = configure();
    if (rc) return 200 + rc;
    if (STAGE <= 2) return 712;

    /* --- Variant B: cold read. CPU never touched these addresses. --- */
    int rb = start_and_wait();
    if (rb) {
        /* Exit code carries the diagnosis; printing would need a ~1.7M-cycle
         * UART drain.  200+step = bridge transaction failed (1-3 geometry,
         * 5 colour, 6-11 vertices, 12 START, 18/19 IRQ arm)
         *  300+mask = started but no completion; bit2 pixel requests accepted,
         *              bit1 TileLink issued, bit0 TileLink responded.
         *  500+mask  = irq fired but the accelerator wrote no pixels. */
        unsigned m = (rd(G_CNT_REQ) > 0) * 4 + (rd(G_CNT_TLA) > 0) * 2 +
                     (rd(G_CNT_TLD) > 0);
        if (rb == 16) return (rd(G_PIX) > 0) ? 300 + m : 500 + m;
        return 200 + rb;
    }
    if (STAGE <= 3) return 713;
    int bstate = probe(0);          /* variant B: cold, CPU never touched these */
    if (STAGE <= 4) return 714;

    /* Snapshot the bridge's write counter. Without this, a stale-looking read in
     * variant A cannot be distinguished from a second draw that wrote nothing at
     * all - the counters showed 682 writes total after BOTH draws, so that
     * confound is real, not hypothetical. */
    uint32_t req_b = rd(G_CNT_REQ);

    /* --- Variant A: CPU dirties exactly the probed lines, GPU renders, re-read. ---
     * Only 6 stores: bulk prefill was as expensive as the bulk scan, for the same
     * reason (nMSHRs = 0 serializes every cold access at full memory latency). */
    for (unsigned i = 0; i < 6; i++) FB[IN[i]] = SENTINEL;
    __asm__ volatile("fence" ::: "memory");
    if (STAGE <= 5) return 715;
    int ra = start_and_wait();     /* registers already programmed */
    if (ra) return 400 + ra;                 /* second draw failed at bridge step */
    if (STAGE <= 6) return 716;

    int astate = probe(1);
    uint32_t req_a = rd(G_CNT_REQ);

    /* The verdict is only meaningful if the GPU really rewrote those pixels. */
    if (req_a == req_b) return 1090 + astate;

#ifdef VERBOSE
    uint32_t pix = rd(G_PIX);
    dump_pixstate();
    puts_("P"); putu_(pix); puts_(" B"); putu_(bstate); puts_(" A"); putu_(astate);
    puts_("\n");
    for (volatile int i = 0; i < (int)(tx * 43450u + 20000u); i++) ;
#endif

    /* exit = 1000 + 10*bstate + astate
     *   1 = the CPU can see GPU-written pixels
     *   2 = variant B: nothing visible / variant A: all six probed pixels still
     *       hold the value the CPU wrote there - a stale cached view
     *   3 = unexpected content, including any write outside the triangle
     * So 1012 is measured non-coherence and 1011 means the test did not
     * discriminate. */
    return 1000 + bstate * 10 + astate;
}
