# Bandwidth Playbook (Decode-First)

Goal: increase **effective bandwidth** for batch=1 LLM decode on a small RISC-V CPU+accelerator.

> Rule: `tok/s ~= usable_BW / bytes_per_token` (decode, memory-bound).  
> “Usable BW” = physical BW × sustained utilization. “Effective BW” = usable BW × data-reduction factor.

## Evidence labels
- **Measured (this repo, sim/microbench):** DMA+double-buffer scratchpad raised BW util **19.71% -> 87.95%** (`sw/dma_scratchpad_microbench.py`). iverilog decode top tests pass.
- **Analytical model:** 7B INT4, 2k ctx, 102 GB/s, 12W, 87.95% util => **23.80 tok/s**, 42.02 ms/tok, 9.3% roofline gap (`sw/decode_step_sim.py`, `sw/llm_decode_roofline.py`).
- **Not measured:** real RISC-V board tok/s/W, silicon power/area.

## What actually feeds math units faster

1. **Sustain the bus (done first)**
   - Double-buffered DMA + enough outstanding requests.
   - Tile so DMA fills next scratchpad buffer while GEMV/attention consumes current buffer.
   - Status: proven in microbench/sim (87.95% util).

2. **Move fewer bytes per token (next)**
   - INT4 weights (already assumed).
   - KV layout/quantization (INT8/INT4/packed).
   - On-the-fly decompress/unpack in DMA/consume path (no DRAM writeback of unpacked data).
   - Lossless block compression for KV/weights when entropy allows.

3. **Match DRAM behavior**
   - Tile size aligned to burst/row/bank behavior.
   - Sequential, page-aligned weight/KV streams.
   - Bank/channel interleaving; avoid random small accesses.
   - Expose MMIO knobs: burst, stride, tile, format, prefetch distance.

4. **Only then add math units**
   - Add lanes/tiles when compute_time > memory_time or after BW/util is near roofline.
   - For batch=1 decode, extra MACs usually idle if DRAM is the limiter.

## Interesting research directions (mapped to our case)

| Direction | Idea | Why interesting | Our fit |
|---|---|---|---|
| CMP 170HX “hidden headroom” lesson | Shipped silicon/memory can be limited by config/fuses/policy | Shows big gains can come from controller/config, not just more silicon | Use as inspiration: expose our own layout/format knobs; do **not** rely on locked-vendor hacks |
| On-the-fly decomp + GEMM/attn (ZipServ/ZipFusion/GAAC/Ecco) | Load compressed, decompress in-flight, compute immediately | Raises effective BW without changing model math | High: add packed-KV/weight unpack stage before GEMV/attn |
| Bit-plane / precision-scalable layout (CXL-NDP) | Read only needed bit planes for INT8/INT4/mixed precision | Avoids repack and keeps BW useful | Medium: future memory layout |
| PIM / near-memory (LPDDR5X-PIM/AiM/HPIM) | Compute near banks to use internal BW | Bypasses external bus limits | Research/future SKU (needs memory IP/partner) |
| Row-granularity/stream-friendly controller (RoMe) | Reduce cacheline/command overhead for large streams | Better sustained BW for decode streams | Medium: DMA/tile/controller policy |
| Chiplet + local memory | More real BW, not shared-BW TP | Real scaling path | Long-term only if each tile gets BW |

## Practical next experiments

1. Run `sw/effective_bw_sim.py` to compare FP16/INT8/INT4 + packed KV effective BW/tok/s.
2. Add a packed-KV tile format to the decode sim/RTL path; measure bytes/token delta.
3. Add a lossless block-compress prototype for KV tiles (software first), then fuse unpack into consume path.
4. Benchmark on real RISC-V board (`sw/riscv_board_llama_bench.md`) before claiming gains.

## Takeaway
Don’t make the chip do more math first. Make it move fewer bytes per token, and keep the bytes it does move flowing at near-peak sustained utilization.
