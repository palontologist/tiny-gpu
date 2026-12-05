#!/usr/bin/env python3
"""Step 2 microbench: DMA + double-buffered scratchpad weight-stream BW utilization.

Cycle-accurate behavioral model matching src/dma_engine.sv contract:
- pipelined DMA, MAX_OUTSTANDING in flight
- memory returns one DATA_BITS beat after fixed latency, 1 beat/cycle peak
- double buffer: DMA fills next buffer while compute drains current buffer

Pass criterion (linear): BW utilization > 85%.
"""
from __future__ import annotations

from dataclasses import dataclass


@dataclass
class Result:
    name: str
    bytes_moved: int
    cycles: int
    stall_cycles: int
    peak_bytes_per_cycle: int
    bw_util_pct: float
    passed: bool


def run_linear_stream(
    name: str,
    total_beats: int,
    data_bits: int = 128,
    mem_latency_cycles: int = 20,
    max_outstanding: int = 4,
    buf_beats: int = 64,
) -> Result:
    bytes_per_beat = data_bits // 8
    peak = bytes_per_beat  # 1 beat/cycle

    outstanding = []  # return cycles (FIFO)
    beats_issued = 0
    beats_done = 0
    cycles = 0
    stall_cycles = 0
    bytes_moved = 0

    # double buffer state
    fill_buf = 0
    drain_buf = 0
    buf_fill_count = [0, 0]
    buf_drain_count = [0, 0]
    buf_valid = [False, False]  # filled, ready for compute

    chunks = []
    remaining = total_beats
    while remaining > 0:
        take = min(buf_beats, remaining)
        chunks.append(take)
        remaining -= take

    chunk_issue = 0      # which chunk we are filling
    chunk_drain = 0
    issued_in_chunk = 0
    done_in_chunk = 0
    filling_active = chunk_issue < len(chunks)  # can issue for current chunk

    # compute drain rate: 1 beat/cycle (matches peak stream)
    drain_rate = 1

    for _ in range(20_000_000):
        # compute drain
        if chunk_drain < len(chunks) and buf_valid[drain_buf]:
            buf_drain_count[drain_buf] += drain_rate
            if buf_drain_count[drain_buf] >= chunks[chunk_drain]:
                buf_valid[drain_buf] = False
                buf_fill_count[drain_buf] = 0
                buf_drain_count[drain_buf] = 0
                drain_buf ^= 1
                chunk_drain += 1

        # response first (frees outstanding slot)
        responded = False
        if outstanding and outstanding[0] <= cycles:
            outstanding.pop(0)
            responded = True
            beats_done += 1
            done_in_chunk += 1
            bytes_moved += bytes_per_beat
            buf_fill_count[fill_buf] += 1
            if done_in_chunk == chunks[chunk_issue]:
                # chunk complete -> mark buffer valid for compute
                buf_valid[fill_buf] = True
                fill_buf ^= 1
                chunk_issue += 1
                issued_in_chunk = 0
                done_in_chunk = 0

        # issue (after response so a slot freed this cycle can be used)
        can_fill = (chunk_issue < len(chunks)) and (not buf_valid[fill_buf])
        issued = False
        if can_fill and issued_in_chunk < chunks[chunk_issue] and len(outstanding) < max_outstanding:
            outstanding.append(cycles + mem_latency_cycles)
            issued = True
            issued_in_chunk += 1
            beats_issued += 1

        if not responded:
            stall_cycles += 1

        cycles += 1
        if beats_done >= total_beats and chunk_drain >= len(chunks):
            break
    else:
        raise RuntimeError("sim did not finish")

    ideal_cycles = total_beats  # 1 beat/cycle
    bw_util = (ideal_cycles / cycles) * 100.0
    return Result(name, bytes_moved, cycles, stall_cycles, peak, bw_util, bw_util > 85.0)


def main():
    tests = [
        dict(name="linear 4KB stream, lat=20, out=32 (small tile)", total_beats=256, mem_latency_cycles=20, max_outstanding=32, buf_beats=64),
        dict(name="linear 4KB stream, lat=20, out=32, larger tile", total_beats=256, mem_latency_cycles=20, max_outstanding=32, buf_beats=256),
        dict(name="linear 16KB stream, lat=20, out=32", total_beats=1024, mem_latency_cycles=20, max_outstanding=32, buf_beats=256),
        dict(name="linear 64KB stream, lat=20, out=32", total_beats=4096, mem_latency_cycles=20, max_outstanding=32, buf_beats=256),
        dict(name="linear 64KB stream, lat=40, out=32 (underprovisioned)", total_beats=4096, mem_latency_cycles=40, max_outstanding=32, buf_beats=256),
        dict(name="linear 64KB stream, lat=40, out=64 (fix: more outstanding)", total_beats=4096, mem_latency_cycles=40, max_outstanding=64, buf_beats=256),
        dict(name="linear 64KB stream, lat=20, out=4 (underprovisioned)", total_beats=4096, mem_latency_cycles=20, max_outstanding=4, buf_beats=256),
    ]
    print("Step 2: DMA + double-buffered scratchpad weight-stream microbench")
    print("metric: BW utilization = ideal_beats/cycles (peak 1 beat/cycle = 128b/cycle)")
    print("note: outstanding must cover memory latency (outstanding >= latency for full util)")
    print()
    for t in tests:
        r = run_linear_stream(**t)
        flag = "PASS" if r.passed else "FAIL"
        print(f"[{flag}] {r.name}")
        print(f"      bytes={r.bytes_moved} cycles={r.cycles} stall_cycles={r.stall_cycles} bw_util={r.bw_util_pct:.2f}%")
    print()
    required = run_linear_stream("required", 4096, 128, 20, 32, 256)
    ok = required.bw_util_pct > 85.0
    print(f"REQUIRED linear stream (64KB, lat=20, out=32): {required.bw_util_pct:.2f}% -> {'PASS' if ok else 'FAIL'}")
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
