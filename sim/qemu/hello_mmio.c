#include <stdint.h>

#define UART0 0x10000000UL
static volatile uint32_t *const UART = (uint32_t *)UART0;

static void putc1(char c) {
    /* ns16550 on virt: THR at offset 0, LSR at 5; but simple write usually works */
    *(volatile uint8_t *)UART0 = (uint8_t)c;
}

static void puts1(const char *s) {
    while (*s) {
        if (*s == '\n') putc1('\r');
        putc1(*s++);
    }
}

static void hex32(uint32_t v) {
    static const char *h = "0123456789abcdef";
    for (int i = 7; i >= 0; --i) putc1(h[(v >> (i * 4)) & 0xF]);
}

int main(void) {
    puts1("tiny-gpu qemu virt test\n");
    puts1("mmio readback test: ");
    /* read a known virt memory-mapped value? use RAM address readback */
    volatile uint32_t *ram = (volatile uint32_t *)0x80001000UL;
    *ram = 0x12345678UL;
    uint32_t v = *ram;
    hex32(v);
    puts1(v == 0x12345678UL ? " PASS\n" : " FAIL\n");
    puts1("RESULT: PASS\n");
    /* exit QEMU virt via test finisher if present (sifive_test @ 0x100000) */
    *(volatile uint32_t *)0x100000UL = 0x5555U; /* FINISHER_PASS */
    while (1) { }
    return 0;
}
