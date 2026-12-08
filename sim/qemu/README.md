# QEMU test (RISC-V virt, no FPGA)

Minimal board-level smoke test on QEMU `virt` (NixOS/no FPGA).

## What this covers
- Boots a bare-metal RISC-V ELF on `qemu-system-riscv64 -M virt`.
- Exercises MMIO read/write behavior and UART output.
- `tinygpu_mmio_test.c` includes a **tiny-gpu MMIO ABI skeleton** (ID/VERSION/CTRL/STATUS) but will report `SKIP` unless a device model exists at `TINYGPU_MMIO_BASE`.

## What this does NOT cover
- No Verilog RTL execution (use `sim/verilator/` for that).
- No real tiny-gpu accelerator device in QEMU yet (needs QEMU device model or Renode peripheral/co-sim).
- Not a performance measurement.

## Run
```bash
./sim/qemu/run_virt.sh
```

## Observed result (this repo)
```text
tiny-gpu qemu virt test
mmio readback test: 12345678 PASS
RESULT: PASS
```

## Next QEMU/Renode step
- Add a QEMU C MMIO device model for `docs/accelerator-mmio-abi.md` (or a Renode peripheral) so the same test returns device ID/VERSION and completes a draw command.
- For real RTL on a board-like sim, use Renode + Verilator co-sim (or Chipyard+Verilator for SoC integration).
