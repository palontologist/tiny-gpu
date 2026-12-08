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

# Run on the built Chipyard Verilator simulator
SIM ?= ../../../chipyard/sims/verilator/simulator-chipyard.harness-chipyard.DecodeKvRocketConfig
run: decode_kv_mmio_test.riscv
	$(SIM) decode_kv_mmio_test.riscv

clean:
	rm -f decode_kv_mmio_test.riscv /tmp/decode_kv_mmio_test.o
