# Renode MMIO model test (no FPGA)

Renode board-level simulation with a **PythonPeripheral model** of the tiny-gpu MMIO ABI (`docs` in unified-rvv-gpu: `accelerator-mmio-abi.md`).

## What this covers
- Loads a bare-metal RV32 test ELF on Renode `riscv_virt` platform.
- Attaches a tiny-gpu MMIO peripheral model at `0x10020000`.
- Test reads `ID/VERSION`, programs triangle registers, writes `CTRL.START`, polls `STATUS.DONE`, reads `PIXEL_COUNT`.

## Observed result (Renode 1.16.0, NixOS)
```text
=== tiny-gpu MMIO ABI test (RV virt) ===
ID=0x54475055 VERSION=0x00000001
STATUS=0x0000000a PIXELS=0x00080000
RESULT: PASS
```

## Run
```bash
# build + run (needs renode in PATH, or nix shell nixpkgs#renode)
./sim/renode/run_test.sh
```

Manual:
```bash
nix shell nixpkgs#pkgsCross.riscv32-embedded.buildPackages.gcc --command bash -lc \
  'riscv32-none-elf-gcc -march=rv32imac_zicsr -mabi=ilp32 -mcmodel=medany -nostdlib -nostartfiles -ffreestanding -O2 \
   -T sim/qemu/link32.ld sim/qemu/start32.S sim/qemu/tinygpu_mmio_test.c -o /tmp/tinygpu_mmio_test32.elf'
nix shell nixpkgs#renode --command renode --disable-xwt --plain --console -e "include @sim/renode/run_tinygpu_test.resc"
```

## Notes / limits
- This is a **functional MMIO model**, not the Verilog RTL. It validates the ABI/software contract.
- `qemu-system-riscv64 -M virt` does not include this device (QEMU would need a C device model); on plain QEMU virt the test prints `SKIP`.
- For real RTL in a RISC-V SoC (CPU + MMIO + DMA + driver), next step is **Chipyard + Verilator** integration (or Renode Verilated peripheral co-sim).
