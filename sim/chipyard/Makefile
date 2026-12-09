# Target toolchain (Nix: pkgsCross.riscv64-embedded.buildPackages.gcc)
# Override: make RISCV_PREFIX=riscv64-unknown-elf
RISCV_PREFIX ?= riscv64-none-elf
CC := $(RISCV_PREFIX)-gcc

# Chipyard bare-metal test flags (RV64, lp64). Adjust -march/-mabi for your core.
ARCH ?= rv64imac
ABI  ?= lp64
CHIPYARD_TESTS ?= ../../../chipyard/tests

CFLAGS := -O2 -Wall -I$(CHIPYARD_TESTS) -march=$(ARCH) -mabi=$(ABI) -mcmodel=medany -ffreestanding

# Compile-only check (no libgloss/htif runtime needed)
compile:
	$(CC) $(CFLAGS) -c decode_kv_mmio_test.c -o /tmp/decode_kv_mmio_test.o
	@echo "OK: compiled with $(CC)"

# Self-contained link: local crt0.S + htif_min.ld (no Chipyard libgloss/toolchain needed)
link:
	$(CC) $(CFLAGS) -nostdlib -nostartfiles -T htif_min.ld crt0.S decode_kv_mmio_test.c -o decode_kv_mmio_test.riscv
	@echo "OK: linked decode_kv_mmio_test.riscv"

# Link against Chipyard's toolchain/libgloss instead (requires riscv64-unknown-elf
# and an initialized toolchains/libgloss submodule so tests/htif.ld resolves)
link-chipyard:
	$(CC) $(CFLAGS) -nostdlib -nostartfiles -specs=htif_nano.specs -T $(CHIPYARD_TESTS)/htif.ld decode_kv_mmio_test.c -o decode_kv_mmio_test.riscv
	@echo "OK: linked decode_kv_mmio_test.riscv (chipyard toolchain)"

# Perf test reads the mcycle CSR, which newer binutils place in Zicsr rather
# than folding into I. Keep the other targets on plain $(ARCH).
ARCH_PERF ?= $(ARCH)_zicsr
CFLAGS_PERF := -O2 -Wall -I$(CHIPYARD_TESTS) -march=$(ARCH_PERF) -mabi=$(ABI) -mcmodel=medany -ffreestanding

# Perf baseline: T0 control plane + T1 amortization sweep
perf-link:
	$(CC) $(CFLAGS_PERF) -nostdlib -nostartfiles -T htif_min.ld crt0.S decode_kv_perf_test.c -o decode_kv_perf_test.riscv
	@echo "OK: linked decode_kv_perf_test.riscv ($(ARCH_PERF))"

perf-run: perf-link
	$(SIM) decode_kv_perf_test.riscv

# One metric per run, reported through the htif exit code (the harness UART is
# dead - see docs/submission-perf-baseline.md). CASE 0..5 = DMA sizes,
# CASE 100..104 = T0 control plane. FIELD 0=cpu 1=accel 2=stall 3=polls 4=overhead.
CASE ?= 0
FIELD ?= 0
perf-one:
	$(CC) $(CFLAGS_PERF) -DCASE=$(CASE) -DFIELD=$(FIELD) -nostdlib -nostartfiles \
	  -T htif_min.ld crt0.S decode_kv_perf_test.c -o /tmp/decode_kv_perf_$(CASE)_$(FIELD).riscv
	$(SIM) /tmp/decode_kv_perf_$(CASE)_$(FIELD).riscv

# Full baseline: builds/runs every (CASE, FIELD) pair and prints the table.
perf-baseline:
	./run_perf_baseline.sh

# One-line summary over the now-fixed SimUART (~105 s wall: 115200 baud costs
# roughly 2 s of wall time per character).
perf-summary:
	$(CC) $(CFLAGS_PERF) -DSUMMARY -nostdlib -nostartfiles \
	  -T htif_min.ld crt0.S decode_kv_perf_test.c -o /tmp/decode_kv_perf_summary.riscv
	$(SIM) /tmp/decode_kv_perf_summary.riscv

# Graphics-in-SoC coherency experiment (needs CONFIG=chipyard.GraphicsRocketConfig)
GFX_SIM ?= ../../../chipyard/sims/verilator/simulator-chipyard.harness-chipyard.GraphicsRocketConfig
gfx-link:
	$(CC) $(CFLAGS) -nostdlib -nostartfiles -T htif_min.ld crt0.S graphics_shared_fb_test.c -o graphics_shared_fb_test.riscv
	@echo "OK: linked graphics_shared_fb_test.riscv"

gfx-run: gfx-link
	$(GFX_SIM) graphics_shared_fb_test.riscv

gfx-irq-link:
	$(CC) $(CFLAGS) -march=rv64imac_zicsr -nostdlib -nostartfiles -T htif_min.ld crt0.S graphics_irq_test.c -o graphics_irq_test.riscv
	@echo "OK: linked graphics_irq_test.riscv"

gfx-irq-run: gfx-irq-link
	$(GFX_SIM) graphics_irq_test.riscv

# Run on the built Chipyard Verilator simulator
SIM ?= ../../../chipyard/sims/verilator/simulator-chipyard.harness-chipyard.DecodeKvRocketConfig
run: decode_kv_mmio_test.riscv
	$(SIM) decode_kv_mmio_test.riscv

clean:
	rm -f decode_kv_mmio_test.riscv decode_kv_perf_test.riscv /tmp/decode_kv_mmio_test.o
