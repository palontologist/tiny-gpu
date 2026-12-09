# Verilator harness (decode_kv_top)

Small cycle-accurate harness for `decode_kv_top` (DMA + scratchpad + INT4 GEMM + KV pager + attention).

## Run (NixOS)
```bash
nix shell nixpkgs#verilator nixpkgs#gnumake nixpkgs#gcc --command bash -lc '
  set -e
  rm -rf /tmp/decode_kv_verilator_obj
  verilator -Wno-WIDTHEXPAND -cc --exe --build -j 2 -O3 --top-module decode_kv_top \
    -Mdir /tmp/decode_kv_verilator_obj \
    src/dma_engine.sv src/scratchpad.sv src/gemm_tile_int4.sv \
    src/kv_pager.sv src/attention_decode.sv src/decode_kv_top.sv \
    sim/verilator/tb_decode_kv_top.cpp -o decode_kv_tb
  /tmp/decode_kv_verilator_obj/decode_kv_tb
'
```

If `/tmp` is mounted noexec, copy the binary to a writable exec path and run it.

## Example output
```
DMA:   bytes=128 total_cycles=16 stall_cycles=8 util=50.00%
GEMM:  acc=32 (expect 32)
KV:    addr=0x00001010 bytes=8 (expect 0x00001010, 8)
ATTN:  score=8 seen_done=1 (expect 8, 1)
STRESS: reqs=100 rsps=100 max_inflight=32 bytes=1728 probe=8 (expect 100, 100, 32, 1728, 8)
B2B:   done=1 bytes=1744 (expect 1, 1744; buf_sel toggled)
TOTAL: harness_cycles=260
RESULT: PASS
```

Notes: this is block-level cycle sim (not full RISC-V SoC). It does not replace Chipyard+Verilator SoC integration or real-board measurements.
