# OpenLane (Sky130) — decode_kv_top macro

This is a starter config for RTL-to-GDSII using OpenLane + Sky130.

## What this proves now
- RTL compiles/simulates (iverilog) and passes decode_kv_top testbench.
- Yosys generic synthesis completes (see `build/synth/synth_decode_kv_small.ys`).

## Run (in an OpenLane environment)
```bash
flow.tcl -design openlane/decode_kv_top -tag decode_kv_macro
```

## Notes
- Scratchpad is parameter-reduced for macro synthesis (`SPAD_ADDR_BITS=6`). 
  For real silicon, replace scratchpad with an SRAM macro.
- This is a **test macro** path, not a full tapeout-ready SoC.
