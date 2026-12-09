/* DMA client debug probe: prints the state a failure would actually need.
 * Uses the SimUART fix (txen + div=4344); keep the string short because
 * 115200 baud costs roughly 2 s of wall time per character.
 *
 * Reports: version, configured depth/latency, in-flight count before and after
 * a transfer, bytes moved, and the status word. That distinguishes the three
 * ways the client can stall: registers not landing, requests never issued, or
 * responses arriving but never delivered in order.
 */
#include <stdint.h>
#include "mmio.h"

#define BASE 0x7000L

#define REG_ID        0x00
#define REG_VERSION   0x04
#define REG_STATUS    0x08
#define REG_DMA_SRC   0x10
#define REG_DMA_DST   0x14
#define REG_DMA_LEN   0x18
#define REG_DMA_STRIDE 0x1C
#define REG_DMA_CTRL  0x20
#define REG_DMA_BYTES 0x28
#define REG_DMA_TOTAL 0x2C
#define REG_DMA_STALL 0x30
#define REG_DMA_DEPTH 0x90
#define REG_DMA_LAT   0x94
#define REG_DMA_CLIENT 0x98   /* [23:16] latency, [15:8] depth, [7:0] in flight */
#define REG_CNT_ISSUED 0x9C
#define REG_CNT_RESPIN 0xA0
#define REG_CNT_DELIV  0xA4

#define UART        0x10020000u
#define UART_TXDATA 0x00
#define UART_TXCTRL 0x08
#define UART_DIV    0x18

static inline uint32_t rd(uint32_t off) { return reg_read32(BASE + off); }
static inline void wr(uint32_t off, uint32_t v) { reg_write32(BASE + off, v); }
static inline uint64_t cyc(void) {
    uint64_t v;
    __asm__ volatile("csrr %0, mcycle" : "=r"(v));
    return v;
}

static unsigned tx_chars;
static void putc_u(char c) {
    while (*(volatile uint32_t *)(UART + UART_TXDATA) & 0x80000000u) ;
    *(volatile uint32_t *)(UART + UART_TXDATA) = (uint8_t)c;
    tx_chars++;
}
static void puts1(const char *s) { while (*s) putc_u(*s++); }
static void putu(uint64_t v) {
    char b[24]; int n = 0;
    do { b[n++] = (char)('0' + (int)(v % 10)); v /= 10; } while (v);
    while (n) putc_u(b[--n]);
}
static void drain_uart(void) {
    uint64_t d = cyc() + (uint64_t)tx_chars * 10ull * 4345ull + 20000ull;
    while (cyc() < d) ;
}

static volatile uint32_t buf[64] __attribute__((aligned(16)));

int main(void) {
    *(volatile uint32_t *)(UART + UART_DIV) = 4344u;
    *(volatile uint32_t *)(UART + UART_TXCTRL) = 1u;

    uint32_t id = rd(REG_ID), ver = rd(REG_VERSION);
    puts1("V"); putu(ver); puts1(" ");

    wr(REG_DMA_DEPTH, 8);
    wr(REG_DMA_LAT, 20);
    uint32_t st = rd(REG_DMA_CLIENT);
    /* [7:0] in flight, [15:8] depth, [23:16] latency */
    puts1("d"); putu((st >> 8) & 0xFF);
    puts1(" l"); putu((st >> 16) & 0xFF);
    puts1(" q"); putu(st & 0xFF); puts1(" ");

    for (int i = 0; i < 64; i++) buf[i] = 0x11111111u;
    __asm__ volatile("fence" ::: "memory");

    uint32_t before = rd(REG_DMA_BYTES);
    wr(REG_DMA_SRC, (uint32_t)(uintptr_t)buf);
    wr(REG_DMA_DST, 0);
    wr(REG_DMA_LEN, 16);
    wr(REG_DMA_STRIDE, 1);
    wr(REG_DMA_CTRL, 1);

    int done = 0;
    for (volatile int i = 0; i < 200000; i++) {
        if ((rd(REG_DMA_BYTES) - before) == 256 && (rd(REG_STATUS) & 4)) { done = 1; break; }
    }
    st = rd(REG_DMA_CLIENT);
    puts1("b"); putu(rd(REG_DMA_BYTES) - before);
    puts1(" i"); putu(rd(REG_CNT_ISSUED));   /* tl.a fires */
    puts1(" r"); putu(rd(REG_CNT_RESPIN));   /* tl.d fires */
    puts1(" d"); putu(rd(REG_CNT_DELIV));    /* given to the DMA */
    puts1(" q"); putu(st & 0xFF);
    puts1(done ? " OK\n" : " TO\n");

    puts1("id"); putu(id); puts1("\n");
    drain_uart();
    return done ? 0 : 5;
}
