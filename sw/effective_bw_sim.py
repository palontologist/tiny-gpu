#!/usr/bin/env python3
"""Effective-bandwidth simulator for decode-first LLM inference.

Analytical model (not silicon-measured). Compares how quantization and
KV packing change bytes/token and therefore tokens/s when decode is
memory-bound.

Usage:
  python3 sw/effective_bw_sim.py
  python3 sw/effective_bw_sim.py --model-b 7 --ctx 8192 --bw 102 --util 0.8795
"""
from __future__ import annotations

import argparse
from dataclasses import dataclass


@dataclass
class FormatCase:
    name: str
    weight_bytes_per_param: float
    kv_bytes_per_elem: float  # per K or V element
    kv_pack_ratio: float = 1.0  # >1 means compressed/packed
    note: str = ""


def bytes_per_token(model_b: float, ctx: int, layers: int, kv_heads: int, head_dim: int, case: FormatCase) -> dict:
    params = model_b * 1e9
    weight_bytes = params * case.weight_bytes_per_param
    # KV read per token: K and V for all past tokens, all layers, kv_heads*head_dim elements each.
    kv_elems = 2 * layers * ctx * kv_heads * head_dim
    kv_read_bytes = kv_elems * case.kv_bytes_per_elem / case.kv_pack_ratio
    # KV write per token: one token's K and V.
    kv_write_elems = 2 * layers * 1 * kv_heads * head_dim
    kv_write_bytes = kv_write_elems * case.kv_bytes_per_elem / case.kv_pack_ratio
    total = weight_bytes + kv_read_bytes + kv_write_bytes
    return {
        "weight_gb": weight_bytes / 1e9,
        "kv_read_gb": kv_read_bytes / 1e9,
        "kv_write_gb": kv_write_bytes / 1e9,
        "total_gb": total / 1e9,
        "total_bytes": total,
    }


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--model-b", type=float, default=7.0, help="Model size in billions of params")
    ap.add_argument("--ctx", type=int, default=2048, help="Context length (tokens)")
    ap.add_argument("--layers", type=int, default=32)
    ap.add_argument("--kv-heads", type=int, default=8)
    ap.add_argument("--head-dim", type=int, default=128)
    ap.add_argument("--bw", type=float, default=102.0, help="Physical DRAM bandwidth GB/s")
    ap.add_argument("--util", type=float, default=0.8795, help="Sustained DMA BW utilization (0-1)")
    ap.add_argument("--power-w", type=float, default=12.0, help="Power for tok/s/W estimate")
    args = ap.parse_args()

    cases = [
        FormatCase("FP16 weights + FP16 KV", 2.0, 2.0, 1.0, "baseline"),
        FormatCase("INT8 weights + INT8 KV", 1.0, 1.0, 1.0, "quantized"),
        FormatCase("INT4 weights + FP16 KV", 0.5, 2.0, 1.0, "weight-only quant"),
        FormatCase("INT4 weights + INT8 KV", 0.5, 1.0, 1.0, "our decode target"),
        FormatCase("INT4 weights + INT8 KV packed 1.3x", 0.5, 1.0, 1.3, "lossless-ish KV pack"),
        FormatCase("INT4 weights + INT4 KV packed 1.2x", 0.5, 0.5, 1.2, "aggressive KV"),
    ]

    usable_bw = args.bw * args.util
    print("Effective BW / decode tok/s sim (ANALYTICAL, not measured)")
    print(f"model={args.model_b}B layers={args.layers} ctx={args.ctx} kv_heads={args.kv_heads} head_dim={args.head_dim}")
    print(f"physical_bw={args.bw} GB/s  util={args.util*100:.2f}%  usable_bw={usable_bw:.2f} GB/s  power={args.power_w}W")
    print()
    header = f"{'case':42} {'weightGB':>9} {'kvGB':>9} {'totalGB':>9} {'tok/s':>8} {'ms/tok':>8} {'tok/s/W':>8} {'speedup':>8}"
    print(header)
    print("-" * len(header))

    base = None
    for c in cases:
        r = bytes_per_token(args.model_b, args.ctx, args.layers, args.kv_heads, args.head_dim, c)
        toks = usable_bw / r["total_gb"]  # GB/s / GB per token
        ms = 1000.0 / toks
        tpw = toks / args.power_w
        eff_bw = args.bw * (r["total_gb"] / bytes_per_token(args.model_b, args.ctx, args.layers, args.kv_heads, args.head_dim, cases[0])["total_gb"]) * args.util
        # effective BW relative to baseline: same physical BW but fewer bytes needed => equivalent higher BW
        if base is None:
            base = toks
        speedup = toks / base
        print(f"{c.name:42} {r['weight_gb']:9.3f} {r['kv_read_gb']+r['kv_write_gb']:9.3f} {r['total_gb']:9.3f} {toks:8.2f} {ms:8.2f} {tpw:8.2f} {speedup:7.2f}x")
        # note: last column is speedup vs baseline

    print()
    print("Notes:")
    print("- 'speedup' column is vs FP16 baseline (same physical BW/util).")
    print("- KV read scales with context length; weight bytes dominate at small ctx for large models.")
    print("- Packing/compression ratios are illustrative; real ratios depend on data distribution.")
    print("- This models bandwidth only; compute must be overlapped (DMA double-buffer) to realize it.")


if __name__ == "__main__":
    main()
