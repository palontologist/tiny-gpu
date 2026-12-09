# Renode MMIO model test (no FPGA)

Renode board-level simulation with a **PythonPeripheral model** of the tiny-gpu MMIO ABI (`docs` in unified-rvv-gpu: `accelerator-mmio-abi.md`).

## What this covers
- Loads a bare-metal RISC-V test ELF on a Renode platform.
- Attaches a tiny-gpu MMIO peripheral model (functional) and runs an ABI smoke test.
- Test reads `ID/VERSION`, programs triangle registers, writes `CTRL.START`, polls `STATUS.DONE`, reads `PIXEL_COUNT`.

## Platforms / observed results (Renode 1.16.0, NixOS)

### 0) `riscv_virt` (RV32) + `decode_kv` MMIO model
```text
=== decode_kv MMIO ABI test (Renode) ===
ID=0x444b5654
DMA bytes=128
GEMM acc=32
KV addr=0x00001000 bytes=8
ATTN score=8
RESULT: PASS
```
- Mapping: decodekv `0x10040000`, UART `0x10000000` (NS16550).
- Run: `./sim/renode/run_decode_kv_test.sh`
- Model: `decode_kv_accel.py` mirrors `src/decode_kv_top.sv` + `DecodeKvPeripheral.scala`:
  DMA (reads real guest memory into a modeled scratchpad), INT4 GEMM tile with
  Q8 scale, paged KV address generator and streaming attention decode.

### 1) `riscv_virt` (RV32, default)
```text
=== tiny-gpu MMIO ABI test (RV virt) ===
ID=0x54475055 VERSION=0x00000001
STATUS=0x0000000a PIXELS=0x00080000
RESULT: PASS
```
- Mapping: tinygpu `0x10020000`, UART `0x10000000` (NS16550).
- Run: `./sim/renode/run_test.sh`

### 2) StarFive JH7100 / VisionFive 1 class (`starfive-jh7100.repl`, RV64 U74)
```text
=== tiny-gpu MMIO ABI test (RV virt) ===
ID=0x54475055 VERSION=0x00000001
STATUS=0x0000000a PIXELS=0x00080000
RESULT: PASS
```
- Mapping: tinygpu `0x10030000` (0x10020000 is ethernet on JH7100), UART3 `0x12440000`.
- RV64 bare-metal build (`-march=rv64imac_zicsr -mabi=lp64`); runs on `U74_1` (`U74_2` halted).
- Run: `./sim/renode/run_jh7100_test.sh`

## Run (manual)
```bash
# RV32 virt
nix shell nixpkgs#pkgsCross.riscv32-embedded.buildPackages.gcc --command bash -lc \
  'riscv32-none-elf-gcc -march=rv32imac_zicsr -mabi=ilp32 -mcmodel=medany -nostdlib -nostartfiles -ffreestanding -O2 \
   -T sim/qemu/link32.ld sim/qemu/start32.S sim/qemu/tinygpu_mmio_test.c -o /tmp/tinygpu_mmio_test32.elf'
nix shell nixpkgs#renode --command renode --disable-xwt --plain --console -e "include @sim/renode/run_tinygpu_test.resc"

# RV64 JH7100 (VisionFive 1 class)
nix shell nixpkgs#pkgsCross.riscv64-embedded.buildPackages.gcc --command bash -lc \
  'riscv64-none-elf-gcc -march=rv64imac_zicsr -mabi=lp64 -mcmodel=medany -nostdlib -nostartfiles -ffreestanding -O2 \
   -DTINYGPU_MMIO_BASE=0x10030000UL -DUART0=0x12440000UL \
   -T sim/qemu/link64.ld sim/qemu/start64.S sim/qemu/tinygpu_mmio_test.c -o /tmp/tinygpu_mmio_test64_jh7100.elf'
nix shell nixpkgs#renode --command renode --disable-xwt --plain --console -e "include @sim/renode/run_tinygpu_test_jh7100.resc"
```

## Notes / limits
- This is a **functional MMIO model**, not the Verilog RTL. It validates the ABI/software contract.
- `qemu-system-riscv64 -M virt` does not include this device (QEMU would need a C device model); on plain QEMU virt the test prints `SKIP`.
- No Milk-V/VisionFive 2/SpacemiT/DC-ROMA Renode board models were found in this Renode 1.16.0 install; JH7100 is the closest available StarFive target.
- For real RTL in a RISC-V SoC (CPU + MMIO + DMA + driver), next step is **Chipyard + Verilator** integration (or Renode Verilated peripheral co-sim).
