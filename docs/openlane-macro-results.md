# decode_kv_top OpenLane macro results (Sky130, proof macro)

> Evidence label: **tool-reported OpenLane results** (not silicon-measured). Small test macro, not tapeout/signoff-clean SoC.

## Config (current)
- Design: `decode_kv_top` (DMA + scratchpad + INT4 GEMM + KV pager + attention)
- Params: `SPAD_ADDR_BITS=6`, `HEAD_DIM=8` (scratchpad synthesized as flops; real silicon should use SRAM macro)
- PDK: Sky130A (`efabless/openlane:latest`, OpenLane 1.x flow)
- Clock: 24.0 ns target (next tighten attempt after 25ns borderline), 25% util, 900x900 um
- Antenna/DRC repair: enabled (`GRT_REPAIR_ANTENNAS=1`, diode insertion on)
- Timing resizer opts: disabled (earlier run killed during CTS resizer)

## Runs

| Run | Clock | Status | WNS/TNS | DRC (Magic/KLayout) | LVS | Antennas (pin/net) | Critical path / suggested | Notes |
|---|---:|---|---:|---:|---:|---:|---:|---|
| `decode_kv_macro4` | 40 ns | completed | 0 / 0 | 0 / 0 | 0 | 381 / 294 | 12.8 ns | baseline relaxed pass; slew/fanout warnings |
| `decode_kv_macro5_antfix` | 40 ns | completed | 0 / 0 | 0 / 0 | 0 | 76 / 67 | 12.85 ns | antenna repair + fanout/transition constraints; antennas improved a lot; slew/fanout warnings remain |
| `decode_kv_macro6_clk30` | 30 ns | completed | 0 / 0 | 0 / 0 | 0 | 76 / 67 | 12.85 ns | clock tightened 40->30ns; clean |
| `decode_kv_macro7_clk20` | 20 ns | **failed (setup)** | -4.40 / -76.02 | 0 / 0 | 0 | 76 / 67 | suggested ~23.72 MHz (~42ns) | too tight without timing resizer; DRC/LVS clean but STA setup failed |
| `decode_kv_macro8_clk25` | 25 ns | completed (borderline) | -0.40 / -1.18 | 0 / 0 | 0 | 76 / 67 | 12.85 ns / suggested ~23.17 MHz | flow completed, DRC/LVS clean; metrics show small negative WNS/TNS though typical-corner log reported no setup/hold violations |

## Known issues / next tighten steps
1. **Slew/fanout warnings** remain at typical corner.
2. **Antenna violations** reduced but not zero (76/67).
3. **Clock push**: 30ns clean; 25ns borderline (small negative WNS/TNS in metrics); 20ns failed setup. Next: inspect 25ns STA corners / try 24ns or enable timing resizer carefully.
4. Replace flop scratchpad with SRAM macro for realistic area/power.
5. Add proper SDC (`PNR_SDC_FILE` / `SIGNOFF_SDC_FILE`) and IR-drop settings for real signoff.
