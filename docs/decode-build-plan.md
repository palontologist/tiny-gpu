# Decode Build Plan (steps 2-6)

This plan continues from Step 1 (`docs/edge-llm-decode-spec.md` + `sw/llm_decode_roofline.py`).

## Step 2 — DMA + double-buffered scratchpad
**Goal:** sustain near-roofline weight streaming with minimal stalls.
- Implement `src/dma_engine.sv`: descriptor FIFO, linear burst, strided/gather, completion IRQ/flag.
- Implement `src/scratchpad.sv` as true dual-port SRAM (or banked) with double-buffer convention.
- Add a memory-mapped descriptor interface from control core.
- Microbench: stream N KB weight tiles; measure `bytes_moved / cycles`, stall %, BW utilization.
- Pass criteria: >85% of configured BW utilization on linear stream in sim.

## Step 3 — INT4 GEMV tile (fused dequant)
**Goal:** decode hot-path compute that keeps up with BW.
- Add INT4 weight unpack + scale/zero (group quant) + dequant fuse in datapath.
- Accumulate into FP32 (or INT32) accumulators; expose tile GEMV instruction/command.
- Microbench: GEMV (KxN) with weights in scratchpad/streamed; verify correctness vs reference.
- Pass criteria: compute tile does not become bottleneck at SKU B BW (102 GB/s) for 7B decode.

## Step 4 — Paged KV + decode attention (batch=1)
**Goal:** long-context decode without KV bandwidth blowup.
- Implement paged KV buffer (page table, base + page_id + offset).
- KV format: FP16 baseline, INT8 option (scale per head/group).
- Kernel: decode attention for 1 query token (QK^T, softmax, AV) reading KV pages.
- Microbench: 2k/8k context latency and bytes/token.

## Step 5 — End-to-end decode-step sim
**Goal:** prove system-level edge claim.
- Simulate one decode step: embed/norm hook (optional) + QKV GEMVs + attention + FFN GEMVs + sample.
- Report: tok/s, ms/token, bytes/token, BW utilization, stall breakdown, tok/s/W estimate.
- Compare to roofline and to Orin Nano/NX/Hailo reference points.

## Step 6 — Scale only after proof
- Increase lanes/channels/SRAM only if BW utilization is near roofline and compute is the limiter.
- Explore SKU C (2ch LPDDR5X) or KV compression before adding raw TOPS.

## Metrics (must report per run)
- model, context, quant (weights/KV)
- BW configured / achieved
- tok/s, ms/token
- bytes/token (weights, KV read, KV write)
- MAC utilization %, DMA stall %
- power assumption and tok/s/W
