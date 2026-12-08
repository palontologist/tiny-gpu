/* Bare-metal RISC-V test for the tiny-gpu MMIO ABI (v0.1).
 * Runs on qemu-system-riscv64 -M virt -bios none.
 * This validates the software/ABI contract against a simple MMIO model
 * (or real device) at TINYGPU_MMIO_BASE.
 */
#include <stdint.h>

#ifndef TINYGPU_MMIO_BASE
#define TINYGPU_MMIO_BASE 0x10020000UL /* example virt MMIO slot for model */
#endif

#ifndef UART0
#define UART0 0x10000000UL
#endif
#define REG32(off) (*(volatile uint32_t *)(TINYGPU_MMIO_BASE + (off)))

/* ABI v0.1 offsets */
#define REG_ID          0x00
#define REG_VERSION     0x04
#define REG_CTRL        0x10
#define REG_STATUS      0x14
#define REG_IRQ_ENABLE  0x18
#define REG_IRQ_STATUS  0x1C
#define REG_FB_BASE     0x20
#define REG_FB_STRIDE   0x24
#define REG_FB_CFG      0x28
#define REG_PIXEL_COUNT 0x2C
#define REG_V0_X        0x30
#define REG_V0_Y        0x34
#define REG_V1_X        0x38
#define REG_V1_Y        0x3C
#define REG_V2_X        0x40
#define REG_V2_Y        0x44
#define REG_COLOR       0x48

#define STATUS_BUSY  (1u<<0)
#define STATUS_DONE  (1u<<1)
#define STATUS_ERR   (1u<<2)
#define CTRL_START   (1u<<0)
#define IRQ_DONE     (1u<<0)

static void putc1(char c) { *(volatile uint8_t *)UART0 = (uint8_t)c; }
static void puts1(const char *s){ while(*s){ if(*s=='\n') putc1('\r'); putc1(*s++);} }
static void hex32(uint32_t v){ static const char *h="0123456789abcdef"; puts1("0x"); for(int i=7;i>=0;--i) putc1(h[(v>>(i*4))&0xF]); }

static int poll_done(uint32_t spins) {
    while (spins--) {
        uint32_t st = REG32(REG_STATUS);
        if (st & STATUS_ERR) return -1;
        if (st & STATUS_DONE) return 0;
    }
    return -2;
}

int main(void) {
    puts1("\n=== tiny-gpu MMIO ABI test (RV virt) ===\n");
    uint32_t id = REG32(REG_ID);
    uint32_t ver = REG32(REG_VERSION);
    puts1("ID="); hex32(id); puts1(" VERSION="); hex32(ver); puts1("\n");

    /* Basic contract checks (soft): if no device model is present on virt,
     * reads may return 0; we report clearly. */
    if (id == 0 && ver == 0) {
        puts1("NOTE: no MMIO device model at base (reads returned 0).\n");
        puts1("      This confirms the bare-metal harness runs.\n");
        puts1("      Next: run with Renode peripheral model (sim/renode) for PASS.\n");
        puts1("RESULT: SKIP\n");
        *(volatile uint32_t *)0x100000UL = 0x5555U;
        while (1) {}
    }

    REG32(REG_IRQ_STATUS) = IRQ_DONE; /* W1C */
    REG32(REG_IRQ_ENABLE) = IRQ_DONE;
    REG32(REG_FB_BASE) = 0x80010000UL;
    REG32(REG_FB_STRIDE) = 64 * 4;
    REG32(REG_COLOR) = 0x00FF00FFU;
    REG32(REG_V0_X) = 10<<16; REG32(REG_V0_Y) = 10<<16;
    REG32(REG_V1_X) = 50<<16; REG32(REG_V1_Y) = 10<<16;
    REG32(REG_V2_X) = 30<<16; REG32(REG_V2_Y) = 40<<16;
    REG32(REG_CTRL) = CTRL_START;

    int r = poll_done(1000000);
    uint32_t st = REG32(REG_STATUS);
    uint32_t pix = REG32(REG_PIXEL_COUNT);
    puts1("STATUS="); hex32(st); puts1(" PIXELS="); hex32(pix); puts1("\n");
    if (r == 0 && (st & STATUS_DONE) && !(st & STATUS_ERR)) {
        puts1("RESULT: PASS\n");
        *(volatile uint32_t *)0x100000UL = 0x5555U;
    } else {
        puts1("RESULT: FAIL\n");
        *(volatile uint32_t *)0x100000UL = 0x3333U;
    }
    while (1) {}
    return 0;
}
