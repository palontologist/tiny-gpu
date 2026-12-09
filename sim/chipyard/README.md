# Chipyard + Verilator scaffold for `decode_kv_top` (no FPGA)

This is a **small bring-up scaffold** to run the tiny-gpu decode block inside Chipyard/Verilator as a RISC-V MMIO peripheral.

Status: scaffold files prepared (not full SoC-signoff). It reuses the real `decode_kv_top` RTL (`src/`) via a Chipyard MMIO wrapper.

## Source of truth

This repo's `src/` **is** the RTL the simulator builds - the Chipyard wrapper's `addPath` loads from here. The wrapper itself elaborates from the build tree copy (`chipyard/generators/chipyard/src/main/scala/example/DecodeKvPeripheral.scala`); edit that and mirror it back here.

Until 2026-12-09 this repo's mirror was stale: it lacked the `attn_done_latch` registers that `decode_kv_stress_test.c` depends on for its "latched status persistence" check, so `make run` here would not have reproduced the recorded PASS even though the verification itself was valid. The mirror now carries wrapper v2 (tunable DMA client depth/latency at `0x90`/`0x94`, status at `0x98`, A/D/delivery counters at `0x9C`/`0xA0`/`0xA4`); see `unified-rvv-gpu/sim/chipyard/README.md` for the full register description and current v2 status.

## Build recipe (this machine)

`make CONFIG=chipyard.DecodeKvRocketConfig` alone fails: sbt 1.8.2 cannot run on Java 21, and the flow needs `dtc`, `firtool` **1.75** (firtool 1.138 rejects Chisel 6 printf-encoded verification), and a `$RISCV` prefix providing `libfesvr`.

```bash
R=$(nix build --no-link --print-out-paths nixpkgs#spike)
nix shell github:NixOS/nixpkgs/nixos-24.05#circt nixpkgs#jdk17 nixpkgs#verilator \
        nixpkgs#dtc nixpkgs#gnumake nixpkgs#python3 nixpkgs#gnused nixpkgs#util-linux \
  --command env RISCV=$R make -C <chipyard>/sims/verilator CONFIG=chipyard.DecodeKvRocketConfig
```

If `$RISCV` was unset on an earlier attempt, delete `VTestDriver.mk` and
`VTestDriver_classes.mk` in the model directory first: they bake `-I$RISCV/include`
at generation time, and a stale copy silently keeps the empty path.

## What this adds

- `DecodeKvPeripheral.scala` — TL-MMIO peripheral wrapper that blackboxes `decode_kv_top` and exposes control/status registers + a simple TL DMA client.
- `chipyard.config.DecodeKvRocketConfig.scala` — Chipyard config fragment (Rocket + decode-kv peripheral).
- `chipyard.harness.DecodeKvHarnessConfig.scala` — harness config (convenience).
- `decode_kv_mmio_test.c` — bare-metal MMIO smoke test (mirrors the Verilator harness sequence).
- `decode_kv_stress_test.c` — SoC stress test: 100× soak of the full DMA→GEMM→KV→ATTN sequence, DMA edge cases (stride, len=0, max length, page-crossing source, back-to-back descriptors) and KV/attention sweeps.

## MMIO map (base `0x7000`, scaffold)

- `0x00` ID (`0x444B5654` = `DKVT`), `0x04` VERSION, `0x08` STATUS
- DMA: `0x10 SRC`, `0x14 DST_SPAD`, `0x18 LEN_BEATS`, `0x1C STRIDE`, `0x20 CTRL(bit0=start)`, `0x28/2C/30 bytes/total/stall`
- GEMM: `0x34 WEIGHT_ADDR`, `0x38/3C ACT_LO/HI`, `0x40 SCALE_Q8`, `0x44 CMD(bit0=valid,1=clear,2=add)`, `0x48 ACC_OUT`, `0x4C OUT_VALID`
- KV pager: `0x50 PT_IDX`, `0x54 PT_PHYS`, `0x58 PT_WE`, `0x5C {token,head}`, `0x60 {valid,kv_int8,is_v}`, `0x64 K_BASE`, `0x68 V_BASE`, `0x6C ADDR`, `0x70 BYTES`
- ATTN: `0x74 START`, `0x78 CTX_LEN`, `0x7C SCALE`, `0x80 {k_i,q_i}`, `0x84 {in_valid,last_tok,last_dim}`, `0x88 SCORE`, `0x8C {done,score_valid}`

## Install into Chipyard (1.15.0 checkout)

```bash
# from tiny-gpu repo
cp sim/chipyard/DecodeKvPeripheral.scala ../chipyard/generators/chipyard/src/main/scala/example/
cp sim/chipyard/chipyard.config.DecodeKvRocketConfig.scala ../chipyard/generators/chipyard/src/main/scala/config/DecodeKvRocketConfig.scala
cp sim/chipyard/decode_kv_mmio_test.c ../chipyard/tests/

# add to DigitalTop (one line, like GCD):
#   with chipyard.example.CanHavePeripheryDecodeKv
# in generators/chipyard/src/main/scala/DigitalTop.scala
```

`DecodeKvBlackBox` currently references RTL via absolute paths under `/home/palontologist/Downloads/dev/tiny-gpu/src/...` (edit if your checkout path differs).

## Toolchain (specific)

Default target: **`riscv64-none-elf-gcc`** (Nix `pkgsCross.riscv64-embedded.buildPackages.gcc`, GCC 14.3.0 on this machine).  
Chipyard's own toolchain uses **`riscv64-unknown-elf-*`** — override with `RISCV_PREFIX=riscv64-unknown-elf`.

```bash
# compile-check only (verified here)
cd sim/chipyard
nix shell nixpkgs#pkgsCross.riscv64-embedded.buildPackages.gcc --command   make compile CHIPYARD_TESTS=/home/palontologist/Downloads/dev/chipyard/tests

# or target Chipyard's toolchain name
make compile RISCV_PREFIX=riscv64-unknown-elf CHIPYARD_TESTS=../../chipyard/tests
```

## Build + run (Chipyard Verilator)

Build the SoC simulator (one-time, from chipyard):
```bash
cd ../chipyard/sims/verilator
make CONFIG=chipyard.DecodeKvRocketConfig
```

Build the bare-metal test. The self-contained path needs only the RISC-V
cross-compiler (Nix: `pkgsCross.riscv64-embedded.buildPackages.gcc`) and uses
the local `crt0.S` + `htif_min.ld` (no libgloss/htif specs needed):
```bash
nix shell nixpkgs#pkgsCross.riscv64-embedded.buildPackages.gcc --command make link
```

Or link against Chipyard's toolchain/libgloss instead (requires
`riscv64-unknown-elf-gcc` and the initialized `toolchains/libgloss` submodule,
so `tests/htif.ld` resolves):
```bash
make link-chipyard RISCV_PREFIX=riscv64-unknown-elf
```

Run it:
```bash
make run    # or: ../../../chipyard/sims/verilator/simulator-chipyard.harness-chipyard.DecodeKvRocketConfig decode_kv_mmio_test.riscv
```

## Caveats (important)

- **Scaffold, not signoff**: DMA TL client assumes 128-bit TL beat and simple single-outstanding behavior; for real bus widths you must adapt beat packing/width conversion.
- `mem_rsp_rdata` wiring assumes full 128-bit `tl.d.bits.data` visibility; confirm against your Chipyard/TL params.
- No interrupts/queueing; polling MMIO only.
- Verilog blackbox paths are absolute (easy to make portable with a resource/copy step).
- This validates CPU+MMIO+RTL integration path; it is still simulation, not silicon/FPGA measurement.
