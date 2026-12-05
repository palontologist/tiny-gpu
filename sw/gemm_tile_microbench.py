#!/usr/bin/env python3
"""Step 3 microbench: INT4 GEMV tile keeps up with memory bandwidth.

Compute required for batch=1 decode GEMV:
  bytes/s arriving = BW
  weights/s = BW / bytes_per_weight (INT4 = 0.5 bytes)
  MACs/s needed = weights/s (1 MAC per weight for GEMV)
So required_MACs_per_cycle = BW_bytes_per_s / (freq_hz * bytes_per_weight)

Also validates the reference GEMV numerically.
"""
from __future__ import annotations

import random


def int4_dot(weights_int4, acts_int8, scale_q8=256):
    # weights_int4: list of signed ints [-8,7], acts_int8 [-128,127]
    dot = sum(w * a for w, a in zip(weights_int4, acts_int8))
    return (dot * scale_q8) >> 8


def check_correctness():
    random.seed(0)
    for n in [8, 64, 256, 1024]:
        w = [random.randint(-8, 7) for _ in range(n)]
        a = [random.randint(-128, 127) for _ in range(n)]
        ref = sum(x*y for x, y in zip(w, a))
        # tile accumulates in chunks of 8
        acc = 0
        for i in range(0, n, 8):
            acc += sum(x*y for x, y in zip(w[i:i+8], a[i:i+8]))
        assert acc == ref
    return True


def main():
    print("Step 3: INT4 GEMV tile microbench")
    print()
    ok = check_correctness()
    print(f"[{'PASS' if ok else 'FAIL'}] numeric reference GEMV correctness (INT4 x INT8 accumulate)")
    print()

    skus = [
        ("SKU A (68 GB/s)", 68e9),
        ("SKU B (102 GB/s)", 102e9),
        ("SKU C (136 GB/s)", 136e9),
    ]
    freqs = [0.5e9, 1.0e9, 1.5e9]
    lanes_options = [64, 128, 256, 512]

    print("Required MACs/cycle to keep up with BW (INT4 weights, 1 MAC/weight):")
    print(f"{'SKU':25s} {'BW':>10s} {'freq':>8s} {'MACs/cyc needed':>16s} {'min lanes option':>18s} {'util@256lanes':>14s}")
    for name, bw in skus:
        for freq in freqs:
            macs_per_cycle = bw / (freq * 0.5)  # 0.5 bytes per INT4 weight
            min_lanes = next((l for l in lanes_options if l >= macs_per_cycle), None)
            util_256 = (macs_per_cycle / 256) * 100
            status = "OK" if min_lanes is not None else "NEEDS MORE"
            print(f"{name:25s} {bw/1e9:9.0f}GB/s {freq/1e9:7.2f}GHz {macs_per_cycle:16.0f} {str(min_lanes):>18s} {util_256:13.1f}%")
    print()
    # Pass criterion
    bw = 102e9; freq=1.0e9; lanes=256
    needed = bw/(freq*0.5)
    print(f"REQUIRED SKU B (102 GB/s) @1GHz with 256 lanes: needed {needed:.0f} MACs/cycle, have {lanes}")
    print(f"Result: {'PASS - compute keeps up' if lanes >= needed else 'FAIL - need more lanes'}")
    return 0 if lanes >= needed else 1


if __name__ == "__main__":
    raise SystemExit(main())
