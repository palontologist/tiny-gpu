#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$ROOT"

# Build RV64 bare-metal ABI test for StarFive JH7100 mapping (U74 is RV64):
# - UART: 0x12440000 (uart3)
# - TinyGPU MMIO model: 0x10030000
nix shell nixpkgs#pkgsCross.riscv64-embedded.buildPackages.gcc --command bash -lc '
  set -e
  riscv64-none-elf-gcc -march=rv64imac_zicsr -mabi=lp64 -mcmodel=medany \
    -nostdlib -nostartfiles -ffreestanding -O2 \
    -DTINYGPU_MMIO_BASE=0x10030000UL -DUART0=0x12440000UL \
    -T sim/qemu/link64.ld sim/qemu/start64.S sim/qemu/tinygpu_mmio_test.c \
    -o /tmp/tinygpu_mmio_test64_jh7100.elf
'

# Run in Renode with tiny-gpu MMIO model on JH7100 platform
renode --disable-xwt --plain --console -e "include @sim/renode/run_tinygpu_test_jh7100.resc" 2>&1 | tail -80
