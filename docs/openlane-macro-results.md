# decode_kv_top OpenLane macro results (Sky130, proof macro)

> Evidence label: **tool-reported OpenLane results** (not silicon-measured). Small test macro, not tapeout/signoff-clean SoC.

## Config (current)
- Design: `decode_kv_top` (DMA + scratchpad + INT4 GEMM + KV pager + attention)
- Params: `SPAD_ADDR_BITS=6`, `HEAD_DIM=8` (scratchpad synthesized as flops; real silicon should use SRAM macro)
- PDK: Sky130A (`efabless/openlane:latest`, OpenLane 1.x flow)
- Clock: 20.0 ns target (pass 3 config), 25% util, 900x900 um
- Antenna/DRC repair: enabled (`GRT_REPAIR_ANTENNAS=1`, diode insertion on)
- Timing resizer opts: disabled (earlier run killed during CTS resizer)

## Runs

| Run | Clock | Status | WNS/TNS | DRC (Magic/KLayout) | LVS | Antennas (pin/net) | Critical path | Notes |
|---|---:|---|---:|---:|---:|---:|---:|---|
| `decode_kv_macro4` | 40 ns | completed | 0 / 0 | 0 / 0 | 0 | 381 / 294 | 12.8 ns | baseline relaxed pass; slew/fanout warnings |
| `decode_kv_macro5_antfix` | 40 ns | completed | 0 / 0 | 0 / 0 | 0 | 76 / 67 | 12.85 ns | antenna repair + fanout/transition constraints; antennas improved a lot; slew/fanout warnings remain |
| `decode_kv_macro6_clk30` | 30 ns | completed | 0 / 0 | 0 / 0 | 0 | 76 / 67 | 12.85 ns | clock tightened 40->30ns; clean, same QoR as macro5 |

## macro6_clk30 details (latest completed)
- Die area: 2.374 mm^2
- Total cells: 317,094
- Wire length: 3,687,098 um; vias: 474,124
- Suggested clock (report): ~22.64 MHz (from critical path)
- Manufacturability: Magic DRC clean, LVS clean, no setup/hold violations (typical corner)

## Known issues / next tighten steps
1. **Slew/fanout warnings** remain at typical corner (needs resizer strategy that doesn't OOM/kill; or stronger constraints + incremental repair).
2. **Antenna violations** reduced but not zero (76/67).
3. **Clock push**: 40ns -> 30ns done (clean) -> 20ns next (config set) -> then lower if timing clean.
4. Replace flop scratchpad with SRAM macro for realistic area/power.
5. Add proper SDC (`PNR_SDC_FILE` / `SIGNOFF_SDC_FILE`) and IR-drop settings for real signoff.
