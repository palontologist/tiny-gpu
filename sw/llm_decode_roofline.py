#!/usr/bin/env python3
"""Analytical batch=1 LLM decode roofline.

Decode is memory-bandwidth bound: each generated token streams model weights
(and reads/writes KV cache) once.  This script estimates tok/s and tok/s/W
for target edge SoCs vs reference GPUs/NPUs.

Usage:
  python3 sw/llm_decode_roofline.py
  python3 sw/llm_decode_roofline.py --bw 102 --power 12 --model 7b-int4 --ctx 2048
"""

from __future__ import annotations

import argparse
from dataclasses import dataclass


@dataclass
class Model:
    name: str
    params_b: float
    weight_bytes: float  # bytes per param (0.5 = INT4, 1 = INT8, 2 = FP16)
    layers: int
    kv_heads: int
    head_dim: int
    kv_bytes: float  # bytes per KV element (2=FP16, 1=INT8, 0.5=FP8/INT4)


@dataclass
class Platform:
    name: str
    bw_gbs: float
    power_w: float
    note: str = ""


MODELS = {
    "7b-int4": Model("Llama-class 7B INT4 (FP16 KV)", 7.0, 0.5, 32, 8, 128, 2.0),
    "7b-int4-kv8": Model("Llama-class 7B INT4 (INT8 KV)", 7.0, 0.5, 32, 8, 128, 1.0),
    "1.5b-int4": Model("Qwen-class 1.5B INT4 (FP16 KV)", 1.5, 0.5, 28, 2, 128, 2.0),
    "1.5b-int4-kv8": Model("Qwen-class 1.5B INT4 (INT8 KV)", 1.5, 0.5, 28, 2, 128, 1.0),
}

PLATFORMS = [
    Platform("Jetson Orin Nano 8GB", 68, 15, "measured ~10-19 tok/s on 7-8B INT4"),
    Platform("Jetson Orin NX 16GB", 102, 25, "edge GPU module"),
    Platform("Hailo-10H class (host-limited)", 17, 5, "measured ~10-11 tok/s 7-8B INT4; module BW limited"),
    Platform("Phone LPDDR5X sustained", 100, 8, "mobile SoC sustained envelope"),
    Platform("Proposed RISC-V SoC A", 68, 10, "LPDDR5 64-bit, cost-optimized"),
    Platform("Proposed RISC-V SoC B (target)", 102, 12, "LPDDR5X 64-bit, decode-first"),
    Platform("Proposed RISC-V SoC C", 136, 18, "2ch LPDDR5X, higher perf"),
    Platform("RTX 4050 laptop (ref)", 256, 60, "not edge; bandwidth reference"),
]


def decode_tokens_per_s(model: Model, bw_gbs: float, ctx: int, overhead: float = 0.03) -> dict:
    weight_bytes = model.params_b * 1e9 * model.weight_bytes
    # KV per token: read K,V for past ctx + write current K,V for each layer
    kv_read = model.layers * 2 * model.kv_heads * model.head_dim * ctx * model.kv_bytes
    kv_write = model.layers * 2 * model.kv_heads * model.head_dim * 1 * model.kv_bytes
    total_bytes = weight_bytes + kv_read + kv_write
    usable_bw = bw_gbs * 1e9 * (1.0 - overhead)
    tps = usable_bw / total_bytes
    return {
        "tok_s": tps,
        "weight_gb": weight_bytes / 1e9,
        "kv_gb": (kv_read + kv_write) / 1e9,
        "total_gb": total_bytes / 1e9,
        "ms_per_tok": 1000.0 / tps,
    }


def print_table(model: Model, ctxs: list[int], platforms: list[Platform]) -> None:
    print(f"\n=== {model.name} ===")
    print(f"params={model.params_b}B weight_bytes={model.weight_bytes} layers={model.layers} kv_heads={model.kv_heads} head_dim={model.head_dim} kv_bytes={model.kv_bytes}")
    for ctx in ctxs:
        print(f"\n  context={ctx} tokens")
        print(f"  {'platform':45s} {'tok/s':>8s} {'ms/tok':>8s} {'tok/s/W':>9s} {'GB/tok':>8s}  note")
        for p in platforms:
            r = decode_tokens_per_s(model, p.bw_gbs, ctx)
            print(
                f"  {p.name:45s} {r['tok_s']:8.2f} {r['ms_per_tok']:8.2f} {r['tok_s']/p.power_w:9.2f} {r['total_gb']:8.3f}  {p.note}"
            )


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--bw", type=float, help="memory bandwidth GB/s")
    ap.add_argument("--power", type=float, default=10.0, help="power watts")
    ap.add_argument("--model", choices=MODELS.keys(), default="7b-int4")
    ap.add_argument("--ctx", type=int, default=2048)
    ap.add_argument("--overhead", type=float, default=0.03)
    args = ap.parse_args()

    ctxs = [512, 2048, 4096, 8192]
    if args.bw:
        m = MODELS[args.model]
        r = decode_tokens_per_s(m, args.bw, args.ctx, args.overhead)
        print(f"model={m.name} bw={args.bw}GB/s power={args.power}W ctx={args.ctx}")
        print(f"tok/s={r['tok_s']:.2f} ms/tok={r['ms_per_tok']:.2f} tok/s/W={r['tok_s']/args.power:.2f}")
        print(f"weight={r['weight_gb']:.3f}GB kv={r['kv_gb']:.3f}GB total={r['total_gb']:.3f}GB/token")
        return

    for key in ["7b-int4", "7b-int4-kv8", "1.5b-int4"]:
        print_table(MODELS[key], ctxs, PLATFORMS)


if __name__ == "__main__":
    main()
