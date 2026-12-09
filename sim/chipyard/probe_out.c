/* SimUART TX fix verification.
 *
 * The harness UARTAdapter decodes io_uart_txd with a UARTRx instantiated at
 * io_div = 16'h364 = 868, but on the **harness** clock: TestHarness.sv drives it
 * from ClockSourceAtFreqMHz(PERIOD=10.0) = 100 MHz, while the SoC runs on
 * PERIOD=2.0 = 500 MHz. The device prescaler counts SoC cycles, so software must
 * program div = 869*5 - 1 = 4344 to put both sides at 115200 baud.
 *
 * Two bugs combine to make TX silent:
 *   - txen (txctrl bit0) resets to 0, so the transmitter never runs;
 *   - a small div shifts bits far faster than the adapter samples, so the
 *     adapter sees an idle-high line and decodes one 0xFF.
 *
 * Cost: ~86.9 us of sim time per character (real 115200 baud).
 *
 *   exit 20 = txen/div verified and string sent (stdout should show "OK")
 *   exit 21 = txen readback failed
 *   exit 22 = div readback failed
 */
#include <stdint.h>

#define UART        0x10020000u
#define UART_TXDATA 0x00
#define UART_TXCTRL 0x08
#define UART_DIV    0x18
#define DIV_115200  4344u  /* adapter samples at 869 x 100MHz cycles; SoC is 500MHz */

static inline uint32_t rd(uintptr_t a) { return *(volatile uint32_t *)a; }
static inline void wr(uintptr_t a, uint32_t v) { *(volatile uint32_t *)a = v; }
static inline uint64_t cyc(void) {
    uint64_t v;
    __asm__ volatile("csrr %0, mcycle" : "=r"(v));
    return v;
}

static void putc_uart(char c) {
    while (rd(UART + UART_TXDATA) & 0x80000000u) ;   /* TX FIFO full */
    wr(UART + UART_TXDATA, (uint8_t)c);
}

int main(void) {
    wr(UART + UART_DIV, DIV_115200);
    wr(UART + UART_TXCTRL, 1);                        /* txen */

    if ((rd(UART + UART_TXCTRL) & 1u) != 1u) return 21;
    if ((rd(UART + UART_DIV) & 0xFFFFu) != DIV_115200) return 22;

    putc_uart('O');
    putc_uart('K');
    putc_uart('\n');

    /* The transmitter is still shifting when the last write returns; hold the
     * sim alive long enough for the final frames to go out. Generous margin:
     * 8690 cycles/char at 115200 baud, and the device clock domain may not be
     * the same frequency mcycle counts. */
    uint64_t deadline = cyc() + 200000ull;
    while (cyc() < deadline) ;
    return 20;
}
