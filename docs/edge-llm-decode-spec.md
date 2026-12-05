# Edge LLM Decode Spec (Market-Focused Pivot)

## Goal
Build a **cost-optimized, edge RISC-V SoC** that wins on **tokens/sec/W**, **$/tok/s**, and predictable batch=1 latency for LLM decode — not on peak TOPS.

This targets the real bottleneck for batch=1 decode: **memory/data movement** (streaming weights + KV cache), not compute.

## Target workload (v1)
- **Model class:** Llama/Qwen-class 1.5B to 7B, **INT4 weight-only** (group quantized), FP16/FP32 accumulate.
- **Context:** 512 / 2048 / 8192 (paged KV cache).
- **KV cache:** FP16 baseline, **INT8 option** (bandwidth/capacity win at long context).
- **Batch:** 1 (interactive/agent edge use). Prefill is secondary but must work.
- **Mode:** decode-first (one token/step, GEMV-dominated).

## Target SKU (SoC B — primary)
| Item | Target |
|---|---|
| Control | RISC-V control core (RV32/RV64 + RVV) tightly coupled to tensor tile |
| Tensor engine | INT4/INT8 GEMV + attention microkernels, FP32 accum |
| Memory | 64-bit LPDDR5X, **~102 GB/s** usable peak class |
| On-chip SRAM | Software-managed scratchpad (double-buffered) + small shared L2 |
| Power | **10–15W** module/SoC envelope (edge box) |
| DRAM capacity | 8–16 GB (fits 7B INT4 + KV) |
| Cost posture | No GPU graphics stack required; mature node/chiplet-friendly; no ISA royalty |

Reference SKU A (lower cost): 64-bit LPDDR5 68 GB/s, 8–12W. SKU C (higher perf): 2x64-bit LPDDR5X 136 GB/s, 15–20W.

## Performance goals (batch=1 decode, analytical roofline)
Roofline: `tok/s ~= usable_BW / (weight_bytes + KV_read_bytes + KV_write_bytes)` (3% overhead assumed).
Run: `python3 sw/llm_decode_roofline.py`.

| Model | Ctx | SKU A 68 GB/s | SKU B 102 GB/s (target) | SKU C 136 GB/s |
|---|---:|---:|---:|---:|
| 7B INT4 (FP16 KV) | 2048 | 17.5 tok/s | **26.3 tok/s** | 35.0 tok/s |
| 7B INT4 (FP16 KV) | 8192 | 14.4 tok/s | **21.6 tok/s** | 28.8 tok/s |
| 7B INT4 (INT8 KV) | 8192 | 16.3 tok/s | **24.5 tok/s** | 32.7 tok/s |
| 1.5B INT4 (FP16 KV) | 2048 | 81.6 tok/s | **122.3 tok/s** | 163.1 tok/s |

**Efficiency goal (SKU B):** >= 2.0 tok/s/W on 7B INT4 @2k ctx (vs ~1.1 tok/s/W Jetson-class at same BW class). **Latency goal:** p95 < 50 ms/token for 7B @2k on SKU B (roofline 38 ms/token).

## Why this can win on edge (market)
- **Same raw tok/s as same-BW GPU class** (physics) — win comes from **lower power, lower BOM, lower system cost**.
- No NVIDIA module premium / no big GPU graphics stack; RISC-V has no ISA royalty.
- Tighter batch=1 latency/utilization via explicit scratchpad+DMA (no generic GPU runtime overhead).
- Better sustained decode than many TOPS-heavy NPUs that are DDR/BW limited in practice.

**Not the target:** beating datacenter GPUs (HBM-class BW) on raw training/inference throughput.

## Architecture decisions (decode-first)
1. **Explicit memory hierarchy:** L0 accum/regs -> L1 software-managed SRAM scratchpad (double-buffer) -> optional L2 SRAM (hot KV) -> LPDDR5X.
2. **DMA engine** (descriptor-based, async, burst, strided/gather) for weight tiles + KV pages; LSU for control only.
3. **Fused INT4 dequant + GEMV** tile; FP32 accumulators.
4. **Paged KV cache** with FP16/INT8 element option.
5. **RISC-V control runs ahead**: prefetch next tile/layer, manage KV pages, schedule attention/matvec.
6. **Perf counters**: bytes read, DMA stalls, MAC util, cycles/token, BW utilization.

## Current repo mapping (tiny-gpu)
| Current | Role now | Change |
|---|---|---|
| `src/controller.sv` | simple mem arbiter | extend to burst/outstanding + DMA channel |
| `src/lsu.sv` | per-thread scalar/vector loads | keep for control; add DMA path for tensor streams |
| `src/l1_cache.sv` | per-thread 2-way cache | bypass/replace with scratchpad mode for weight stream |
| `src/vec_alu.sv` | INT8/INT4 SIMD ops | add INT4 GEMV/dequant-fuse + accumulators |
| `src/core.sv` / `scheduler.sv` | SIMT threads | add control+tensor-tile mode / command queue |
| `src/gpu.sv` | top SIMT GPU | add LLM-edge config (no graphics) |
| `src/rasterizer.sv` etc. | graphics | exclude in LLM-edge SKU build |

## Roadmap / status
- [x] **Step 1 — Spec + roofline**: this doc + `sw/llm_decode_roofline.py` (analytical model validated against published edge numbers).
- [ ] **Step 2 — DMA + double-buffered scratchpad**: RTL module + weight-stream microbench (measure BW utilization %).
- [ ] **Step 3 — INT4 GEMV tile**: fused dequant GEMV + accumulators; matvec throughput vs BW.
- [ ] **Step 4 — Paged KV + decode attention**: batch=1 attention kernel, KV INT8 option.
- [ ] **Step 5 — End-to-end decode-step sim**: tokens/s, ms/token, tok/s/W, roofline gap.
- [ ] **Step 6 — Scale lanes/channels** only after near-roofline BW utilization is proven.

## Validation references (real-world anchors)
- Jetson Orin Nano 8GB: ~68 GB/s; Llama 3.1 8B INT4 ~14–19 tok/s (NVIDIA Super Mode / Jetson AI Lab measurements).
- Jetson Orin NX 16GB: ~102 GB/s; proportionally higher decode roofline.
- Hailo-10H: Llama 2 7B INT4 ~10 tok/s, 8B ~11 tok/s (vendor/community tables) — BW/host limited.
- Decode is memory-bandwidth bound at batch=1 (arXiv:2603.23640, arXiv:2607.05475, Apple Silicon LLM profiling, etc.).
