/* decode_kv submission-path performance baseline (T0 control plane, T1 amortization).
 * Runs on the Chipyard/Verilator DecodeKvRocketConfig with the real RTL.
 *
 * Methodology
 * -----------
 * The DMA engine counts cycles only in its RUN state, so `dma_total_cycles` is
 * accelerator data-plane time and excludes CPU submission. That splits the wall
 * time the CPU spends around a job into three terms:
 *
 *   cpu_cycles                 measured window (doorbell -> done observed)
 *   - polls * read_cost        artifacts of poll-loop granularity
 *   - dma_total_cycles         data-plane time
 *   = submission overhead      pure control-plane cost of the job
 *
 * Everything is reported in *cycles*, not nanoseconds: cycle counts carry across
 * Verilator, the FPGA and the Sky130 macro; nanoseconds need a stated clock.
 * Completion is detected by a byte-count delta captured *before* the doorbell:
 * a short transfer can finish before a later read, and the latched done bit can
 * be stale from the previous descriptor.
 *
 * Output channel
 * --------------
 * This harness's SimUART never emits TX bytes (txen and div land on read-back,
 * but nothing reaches stdout or +uartlog), so results travel in the htif exit
 * code, which the harness prints as "(exit code = N)". Each run reports one
 * metric as `(TAG << 24) | value`, so the driver script can verify it decoded
 * the run it asked for. Define CASE and FIELD to select a measurement:
 *
 *   FIELD: 0=cpu 1=accel 2=stall 3=polls 4=overhead
 *   CASE : 0..NSIZES-1 = DMA transfer of sizes[CASE] beats
 *          100+        = T0 control-plane items (see t0_tags)
 *
 * With CASE undefined the test prints the whole sweep to the UART, for the FPGA
 * or once the SimUART TX path is fixed.
 */
#include <stdint.h>
#include "mmio.h"

#define BASE 0x7000L

#define REG_DKVT_ID       0x00
#define REG_STATUS        0x08
#define REG_DMA_SRC       0x10
#define REG_DMA_DST       0x14
#define REG_DMA_LEN       0x18
#define REG_DMA_STRIDE    0x1C
#define REG_DMA_CTRL      0x20
#define REG_DMA_BYTES     0x28
#define REG_DMA_TOTAL_CYC 0x2C
#define REG_DMA_STALL_CYC 0x30
#define REG_DMA_DEPTH     0x90  /* RW: outstanding Gets allowed (1..32) */
#define REG_DMA_LAT       0x94  /* RW: injected response latency, cycles */
#define REG_DMA_CLIENT    0x98  /* RO: [23:16] latency, [15:8] depth, [7:0] in flight */

#define STATUS_DESC_READY (1u << 0)
#define STATUS_DMA_BUSY   (1u << 1)
#define STATUS_DMA_DONE   (1u << 2)

/* Perf gates (see docs/submission-perf-baseline.md). */
#define GATE_DATA_PLANE_PCT  90u  /* accel_cycles share of job latency at large N */
#define GATE_SUBMIT_CYCLES   500u /* control-plane overhead per job, cycles       */

/* Sweep: 16 B .. 16 KiB. Kept small because the simulator runs at ~48 us of
 * sim time per wall second, so a stuck loop costs hours. */
#define NSIZES 6
__attribute__((unused)) static const uint32_t sizes[NSIZES] = { 1, 4, 16, 64, 256, 1024 };

/* Tags, so the driver can reject a mis-decoded run. */
#define TAG_T0_READ      1
#define TAG_T0_WRISSUE   2
#define TAG_T0_WRPAIR    3
#define TAG_T0_PROGRAM   4
#define TAG_T0_EMPTYRT   5
#define TAG_T1_CPU       10   /* + size index */
#define TAG_T1_ACCEL     20
#define TAG_T1_STALL     30
#define TAG_T1_POLLS     40
#define TAG_T1_OVERHEAD  50

/* T0 case numbers (CASE >= 100). */
#define CASE_T0_READ     100
#define CASE_T0_WRISSUE  101
#define CASE_T0_WRPAIR   102
#define CASE_T0_PROGRAM  103
#define CASE_T0_EMPTYRT  104

/* Tuning cases (require -DDEPTH= and -DLAT=). */
#define CASE_TUNE        200   /* measure a 1024-beat job at this depth/latency */
#define CASE_INTEGRITY   201   /* verify multi-outstanding assembly is correct  */

#ifndef DEPTH
#define DEPTH 1
#endif
#ifndef LAT
#define LAT 0
#endif

#define TAG_CLIENT       60
#define TAG_INTEG_OK     61

#define MAXVAL 0x00FFFFFFu

/* FIELD is only meaningful for T1 cases; default so T0 runs need one define. */
#ifndef FIELD
#define FIELD 0
#endif

static inline uint32_t rd(uint32_t off) { return reg_read32(BASE + off); }
static inline void wr(uint32_t off, uint32_t v) { reg_write32(BASE + off, v); }

/* Rocket implements mcycle in machine mode; Chipyard's own crt0 reads it. */
static inline uint64_t cyc(void) {
    uint64_t v;
    __asm__ volatile("csrr %0, mcycle" : "=r"(v));
    return v;
}

/* MMIO writes are posted: order prior stores ahead of a timestamp read and
 * force one bus round trip so the last write has actually been answered. */
static inline void drain(void) {
    __asm__ volatile("fence" ::: "memory");
    (void)rd(REG_STATUS);
}

/* ---- SimUART (0x10020000): txdata/txctrl/div, TX disabled out of reset ----
 *
 * Two things are needed, and neither is obvious from the device tree:
 *   1. txen (txctrl bit0) resets to 0, so TX is silent until it is set.
 *   2. The harness UARTAdapter samples io_uart_txd with a hardcoded
 *      io_div = 16'h364 = 868 **on its own clock**, which TestHarness.sv drives
 *      from ClockSourceAtFreqMHz(PERIOD=10.0) = 100 MHz, while the SoC runs on
 *      ClockSourceAtFreqMHz(PERIOD=2.0) = 500 MHz. The device prescaler counts
 *      SoC cycles, so div must be 869*5 - 1 = 4344. A small div shifts bits far
 *      faster than the adapter samples: it sees only the idle-high line and
 *      decodes a single 0xFF.
 *
 * Throughput is a real 115200 baud: ~86.9 us of sim time per character, which at
 * ~48 us-sim per wall second is ~1.8 s of wall time per character. Fine for
 * markers and one-line summaries, not for result tables.
 */
#define UART        0x10020000u
#define UART_TXDATA 0x00
#define UART_TXCTRL 0x08
#define UART_DIV    0x18
#define UART_DIV_115200 4344u

static void uart_init(void) {
    *(volatile uint32_t *)(UART + UART_DIV) = UART_DIV_115200;
    *(volatile uint32_t *)(UART + UART_TXCTRL) = 1;   /* txen */
}

static unsigned tx_chars;   /* frames still in flight when the sim stops */

static void uart_putc(char c) {
    while (*(volatile uint32_t *)(UART + UART_TXDATA) & 0x80000000u) ;
    *(volatile uint32_t *)(UART + UART_TXDATA) = (uint8_t)c;
    tx_chars++;
}

/* 10 bits x (4344+1) SoC cycles per character. Verilator stops the instant
 * tohost is written, so anything still shifting is lost: wait it out. */
__attribute__((unused)) static void uart_drain(void) {
    uint64_t deadline = cyc() + (uint64_t)tx_chars * 10ull * 4345ull + 20000ull;
    tx_chars = 0;
    while (cyc() < deadline) ;
}

/* Reporting helpers: used only by the full-sweep build, so mark them unused
 * rather than wrapping every print in #ifdefs. */
__attribute__((unused)) static void puts1(const char *s) { while (*s) uart_putc(*s++); }

__attribute__((unused)) static void putu(uint64_t v) {
    char buf[24];
    int n = 0;
    do { buf[n++] = (char)('0' + (int)(v % 10)); v /= 10; } while (v);
    while (n) uart_putc((uint8_t)buf[--n]);
}

static int digits(uint64_t v) {
    int d = 1;
    while (v >= 10) { v /= 10; d++; }
    return d;
}

__attribute__((unused)) static void putu_pad(uint64_t v, int w) {
    int d = digits(v);
    while (d++ < w) uart_putc(' ');
    putu(v);
}

__attribute__((unused)) static void putpct(uint64_t num, uint64_t den) {
    if (!den) { puts1("    n/a"); return; }
    uint64_t f = num * 10000 / den;
    putu_pad(f / 100, 5);
    uart_putc('.');
    putu_pad(f % 100, 2);
}

/* DMA source: 1024 beats x 16 B = 16 KiB, filled outside every window. */
static volatile uint32_t *const src = (volatile uint32_t *)0x80100000u;

/* Cost of one MMIO read, measured per run and used to discount polling. */
static uint64_t read_cost;

static void dma_program(uint32_t len, uint32_t buf) {
    wr(REG_DMA_SRC, (uint32_t)(uintptr_t)src);
    wr(REG_DMA_DST, 0);
    wr(REG_DMA_LEN, len);
    wr(REG_DMA_STRIDE, 1);
    wr(REG_DMA_CTRL, 1u | (buf << 1));
}

/* Wait until exactly `want` bytes moved past `bytes_before` and done is latched.
 * The poll budget scales with the transfer so a stuck job fails fast.
 * Returns poll iterations, or -1 on timeout. */
static int dma_wait(uint32_t bytes_before, uint32_t want, uint32_t beats) {
    uint32_t budget = 2000u + beats * 20u;
    for (uint32_t i = 0; i < budget; i++) {
        if (want == 0) {
            if (rd(REG_STATUS) & STATUS_DMA_DONE) return (int)i;
        } else if (rd(REG_DMA_BYTES) - bytes_before == want &&
                   (rd(REG_STATUS) & STATUS_DMA_DONE)) {
            return (int)i;
        }
    }
    return -1;
}

/* One measured job at `beats`. Best-of-reps: min wall time, i.e. the least
 * contended run, which is what a queue-less single-producer driver would see. */
typedef struct {
    uint64_t cpu, accel, stall, polls, overhead;
    int ok;
} job_t;

static job_t measure_job(uint32_t beats, int reps) {
    job_t j = {0, 0, 0, 0, 0, 0};
    uint32_t bytes = beats * 16u;
    uint64_t best = ~0ull;

    for (int r = 0; r < reps; r++) {
        if (!(rd(REG_STATUS) & STATUS_DESC_READY)) { j.ok = -1; return j; }

        /* Snapshot the perf counters *outside* the timed window. If these reads
         * sit inside it, -DFIELD lets the compiler delete the unused ones and
         * the window shrinks, so cpu and accel stop agreeing. */
        uint32_t before = rd(REG_DMA_BYTES);
        uint32_t c_total = rd(REG_DMA_TOTAL_CYC);
        uint32_t c_stall = rd(REG_DMA_STALL_CYC);

        uint64_t a = cyc();
        dma_program(beats, (uint32_t)(r & 1));
        int polls = dma_wait(before, bytes, beats);
        drain();
        uint64_t b = cyc();
        if (polls < 0) { j.ok = -2; return j; }

        uint32_t d_bytes = rd(REG_DMA_BYTES) - before;
        uint64_t d_total = (uint32_t)(rd(REG_DMA_TOTAL_CYC) - c_total);
        uint64_t d_stall = (uint32_t)(rd(REG_DMA_STALL_CYC) - c_stall);
        if (d_bytes != bytes) { j.ok = -3; return j; }

        uint64_t span = b - a;
        if (span < best) {
            /* The CPU spin-waits *while* the DMA runs, so poll time overlaps
             * data-plane time and must not be subtracted wholesale. What the
             * window gains is only the granularity error: completion is
             * noticed at the next iteration, at most one poll interval late. */
            best = span;
            j.cpu = span;
            j.accel = d_total;
            j.stall = d_stall;
            j.polls = (uint64_t)polls;
            j.overhead = span > d_total + 2 * read_cost
                       ? span - d_total - 2 * read_cost : 0;
        }
    }
    /* Keep every metric live: otherwise which field the caller reports changes
     * what survives -O2 dead-code elimination, and the measurement itself moves. */
    __asm__ volatile("" :: "r"(j.cpu), "r"(j.accel), "r"(j.stall),
                     "r"(j.polls), "r"(j.overhead) : "memory");
    j.ok = 1;
    return j;
}

/* ---- control-plane micro-costs ---- */
typedef struct {
    uint64_t read, write_issue, write_pair, program, empty_rt;
    int ok;
} t0_t;

static t0_t measure_t0(void) {
    const int N = 64;
    t0_t t = {0, 0, 0, 0, 0, 0};
    uint64_t a, b;

    a = cyc();
    for (int i = 0; i < N; i++) (void)rd(REG_STATUS);
    b = cyc();
    t.read = (b - a) / (uint64_t)N;

    /* Consecutive posted writes may pipeline: this is a submission *rate*,
     * not completion latency. The trailing drain costs one read. */
    a = cyc();
    for (int i = 0; i < N; i++) wr(REG_DMA_SRC, (uint32_t)i);
    drain();
    b = cyc();
    t.write_issue = (b - a - t.read) / (uint64_t)N;

    /* Serialized: write then read-back each iteration. */
    a = cyc();
    for (int i = 0; i < N; i++) { wr(REG_DMA_SRC, (uint32_t)i); (void)rd(REG_STATUS); }
    b = cyc();
    t.write_pair = (b - a) / (uint64_t)N;

    /* Five descriptor writes, no start: cost to program one job. */
    a = cyc();
    for (int i = 0; i < N; i++) {
        wr(REG_DMA_SRC, (uint32_t)(uintptr_t)src);
        wr(REG_DMA_DST, 0);
        wr(REG_DMA_LEN, 0);
        wr(REG_DMA_STRIDE, 1);
        wr(REG_DMA_CTRL, 0);
    }
    drain();
    b = cyc();
    t.program = (b - a - t.read) / (uint64_t)N;

    /* Empty job round trip: len_beats=0 never enters RUN, so total_cycles
     * does not move. What is left is pure control-plane latency. */
    uint64_t best = ~0ull;
    for (int i = 0; i < 16; i++) {
        uint32_t before = rd(REG_DMA_BYTES);
        uint64_t x = cyc();
        dma_program(0, (uint32_t)(i & 1));
        int polls = dma_wait(before, 0, 0);
        drain();
        uint64_t y = cyc();
        if (polls < 0) { t.ok = -2; return t; }
        if (y - x < best) best = y - x;
    }
    t.empty_rt = best;
    __asm__ volatile("" :: "r"(t.read), "r"(t.write_issue), "r"(t.write_pair),
                     "r"(t.program), "r"(t.empty_rt) : "memory");
    t.ok = 1;
    return t;
}

#ifdef CASE
/* ---- tuning / integrity (DEPTH and LAT are compile-time so one binary
 * reports one point; the registers themselves are runtime-settable) ---- */
#define REG_GEMM_WADDR  0x34
#define REG_GEMM_ACT_LO 0x38
#define REG_GEMM_ACT_HI 0x3C
#define REG_GEMM_SCALE  0x40
#define REG_GEMM_CMD    0x44
#define REG_GEMM_ACC    0x48

static void tune_apply(void) {
    wr(REG_DMA_DEPTH, DEPTH);
    wr(REG_DMA_LAT, LAT);
}

/* Client status: [19:12] latency, [11:6] depth, [5:0] in flight. */
static uint32_t client_readback(void) { return rd(REG_DMA_CLIENT); }

/* Build a word whose 8 INT4 nibbles sum to s (s in 1..56). All nibbles stay
 * <= 7 so they remain positive under the GEMM's signed decode. */
static uint32_t nibble_enc(int s) {
    uint32_t v = 0;
    int rem = s;
    for (int j = 0; j < 8; j++) {
        int n = rem > 7 ? 7 : rem;
        rem -= n;
        v |= (uint32_t)n << (4 * j);
    }
    return v;
}

/* GEMM clears its accumulator with the scratchpad word at waddr; with
 * activations all 1 and scale 256 the result is that word's nibble sum. */
static int32_t spad_probe(uint32_t waddr) {
    wr(REG_GEMM_ACT_LO, 0x01010101u);
    wr(REG_GEMM_ACT_HI, 0x01010101u);
    wr(REG_GEMM_SCALE, 256);
    wr(REG_GEMM_WADDR, waddr);
    wr(REG_GEMM_CMD, 0b011);
    return (int32_t)rd(REG_GEMM_ACC);
}

/* A depth>1 client that mis-assembles or reorders beats is the main risk of the
 * change, so give every scratchpad word a *distinct* nibble sum and spot-check
 * positions. A permutation moves the sums to the wrong indices and is caught. */
static int integrity_check(uint32_t *first_bad) {
    const int beats = 32;
    for (int i = 0; i < beats * 4; i++) src[i] = 0;
    for (int k = 0; k < beats; k++) src[4 * k] = nibble_enc(k + 1);
    __asm__ volatile("fence" ::: "memory");

    uint32_t before = rd(REG_DMA_BYTES);
    dma_program(beats, 0);
    if (dma_wait(before, beats * 16u, beats) < 0) return -2;

    static const uint32_t idx[4] = { 0, 7, 15, 31 };
    for (int i = 0; i < 4; i++) {
        if (spad_probe(idx[i]) != (int32_t)(idx[i] + 1)) {
            *first_bad = idx[i];
            return -3;
        }
    }
    /* Sum over all 32 words = 1+2+...+32, catches losses elsewhere. */
    int32_t total = spad_probe(0);
    for (uint32_t k = 1; k < 32; k++) {
        wr(REG_GEMM_WADDR, k);
        wr(REG_GEMM_CMD, 0b101);
        total = (int32_t)rd(REG_GEMM_ACC);
    }
    if (total != 528) { *first_bad = 999; return -4; }
    return 0;
}

static uint32_t pack(uint32_t tag, uint64_t value) {
    if (value > MAXVAL) value = MAXVAL;   /* clamped: flag it in the doc */
    return (tag << 24) | (uint32_t)value;
}
#endif

int main(void) {
    if (rd(REG_DKVT_ID) != 0x444B5654u) return 900;
    uart_init();

    for (int i = 0; i < 1024 * 4; i++) src[i] = 0x11111111u;
    __asm__ volatile("fence" ::: "memory");

    /* Warm the path: first touch costs TLB, cache and TL credit allocation. */
    uint32_t wb = rd(REG_DMA_BYTES);
    dma_program(4, 0);
    if (dma_wait(wb, 64, 4) < 0) return 902;

    /* read_cost is needed by every measurement to discount poll granularity. */
    {
        uint64_t a = cyc();
        for (int i = 0; i < 64; i++) (void)rd(REG_STATUS);
        uint64_t b = cyc();
        read_cost = (b - a) / 64u;
    }

#ifdef CASE
    /* ---- single-metric run: report through the htif exit code ---- */
    {
        uint32_t tag, val;
        if (CASE == CASE_TUNE) {
            /* Depth/latency are runtime registers; verify they landed, then prove
             * the assembly is still correct before trusting any timing number. */
            tune_apply();
            uint32_t st = client_readback();
            if ((((st >> 8) & 0xFFu) != (uint32_t)DEPTH) ||
                (((st >> 16) & 0xFFu) != (uint32_t)LAT)) return 930;
            if (FIELD == 3) return (int)pack(TAG_CLIENT, st);
            uint32_t bad = 0;
            if (integrity_check(&bad) < 0) return 931 + (int)bad;
            job_t j = measure_job(1024, 3);
            if (j.ok < 0) return 920 - j.ok;
            switch (FIELD) {
            case 0:  tag = 71; val = j.cpu;   break;
            case 2:  tag = 72; val = j.stall; break;
            default: tag = 70; val = j.accel; break;
            }
            return (int)pack(tag, val);
        }
        if (CASE == CASE_INTEGRITY) {
            tune_apply();
            uint32_t bad = 0;
            int rc = integrity_check(&bad);
            if (rc < 0) return 931 + (int)bad;
            return (int)pack(TAG_INTEG_OK, 1);
        }
        if (CASE >= 100) {
            t0_t t = measure_t0();
            if (t.ok < 0) return 910 - t.ok;
            switch (CASE) {
            case CASE_T0_READ:    tag = TAG_T0_READ;      val = t.read;        break;
            case CASE_T0_WRISSUE: tag = TAG_T0_WRISSUE;   val = t.write_issue; break;
            case CASE_T0_WRPAIR:  tag = TAG_T0_WRPAIR;    val = t.write_pair;  break;
            case CASE_T0_PROGRAM: tag = TAG_T0_PROGRAM;   val = t.program;     break;
            default:              tag = TAG_T0_EMPTYRT;   val = t.empty_rt;    break;
            }
        } else {
            job_t j = measure_job(sizes[CASE], 3);
            if (j.ok < 0) return 920 - j.ok;
            switch (FIELD) {
            case 1: tag = TAG_T1_ACCEL + CASE;    val = j.accel;    break;
            case 2: tag = TAG_T1_STALL + CASE;    val = j.stall;    break;
            case 3: tag = TAG_T1_POLLS + CASE;    val = j.polls;    break;
            case 4: tag = TAG_T1_OVERHEAD + CASE; val = j.overhead; break;
            default: tag = TAG_T1_CPU + CASE;     val = j.cpu;      break;
            }
        }
        return (int)pack(tag, val);
    }
#elif defined(SUMMARY)
    /* One compact line. At 115200 baud each character costs ~87 us of sim time
     * (~1.8 s wall here), so keep this short and use the exit-code path for the
     * full table. */
    t0_t t = measure_t0();
    if (t.ok < 0) return 1;
    job_t j = measure_job(1024, 3);
    if (j.ok < 0) return 2;
    puts1("PERF rt="); putu(t.empty_rt);
    puts1(" prog="); putu(t.program);
    puts1(" oh="); putu(j.overhead);
    puts1(" cpb="); putu(j.accel / 1024u);
    puts1("\n");
    uart_drain();
    return 0;
#else
    /* ---- full sweep, printed to the UART (slow: ~1.8 s wall per character) ---- */
    puts1("decode_kv submission-path perf baseline (cycles, mcycle)\n");
    puts1("\n== T0 control plane ==\n");
    t0_t t = measure_t0();
    if (t.ok < 0) return 1;
    puts1("T0.1 mmio_read        "); putu_pad(t.read, 6); puts1(" cyc/read\n");
    puts1("T0.2 write_issue      "); putu_pad(t.write_issue, 6); puts1("\n");
    puts1("T0.3 write+readback   "); putu_pad(t.write_pair, 6); puts1("\n");
    puts1("T0.4 program_job(5wr) "); putu_pad(t.program, 6); puts1("\n");
    puts1("T0.5 empty_roundtrip  "); putu_pad(t.empty_rt, 7); puts1(" cyc\n");
    if (t.program > GATE_SUBMIT_CYCLES) puts1("GATE-WARN programming over budget\n");
    else puts1("GATE-OK control-plane budget\n");

    puts1("\n== T1 amortization ==\n");
    puts1("  beats     cpu   accel   stall    polls    overhead  cyc/beat  data-plane\n");
    for (int s = 0; s < NSIZES; s++) {
        job_t j = measure_job(sizes[s], sizes[s] >= 256u ? 3 : 6);
        if (j.ok < 0) return 2;
        puts1("  "); putu_pad(sizes[s], 5);
        puts1(" "); putu_pad(j.cpu, 7);
        puts1(" "); putu_pad(j.accel, 6);
        puts1(" "); putu_pad(j.stall, 6);
        puts1(" "); putu_pad(j.polls, 6);
        puts1(" "); putu_pad(j.overhead, 9);
        puts1(" "); putu_pad(j.cpu / sizes[s], 8);
        puts1(" "); putpct(j.accel, j.cpu);
        puts1("\n");
        if (sizes[s] >= 64u && j.overhead > GATE_SUBMIT_CYCLES)
            puts1("      GATE-WARN submission overhead over budget\n");
    }
    puts1("\nPERF-DONE\n");
    uart_drain();
    return 0;
#endif
}
