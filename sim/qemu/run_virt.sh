#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$ROOT"

# Build bare-metal RISC-V test (no stdlib) and run on QEMU virt.
nix shell nixpkgs#pkgsCross.riscv64-embedded.buildPackages.gcc --command bash -lc '
  set -e
  riscv64-none-elf-gcc -march=rv64imac_zicsr -mabi=lp64 -mcmodel=medany \
    -nostdlib -nostartfiles -ffreestanding -O2 \
    -T sim/qemu/link.ld sim/qemu/start.S sim/qemu/hello_mmio.c \
    -o /tmp/tinygpu_mmio_test.elf
'

# Run (exits via sifive_test finisher MMIO write).
nix shell nixpkgs#qemu --command qemu-system-riscv64 \
  -nographic -machine virt -bios none -kernel /tmp/tinygpu_mmio_test.elf
