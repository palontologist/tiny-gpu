#include "Vdecode_kv_top.h"
#include "verilated.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <array>

static inline void set_u128(VlWide<4>& dst, uint32_t lo, uint32_t hi1=0, uint32_t hi2=0, uint32_t hi3=0) {
    dst[0] = lo;
    dst[1] = hi1;
    dst[2] = hi2;
    dst[3] = hi3;
}

int main(int argc, char** argv) {
    Verilated::commandArgs(argc, argv);
    Vdecode_kv_top* top = new Vdecode_kv_top;

    // simple memory: 256 beats of 128b, only low 32b used (matches TB)
    std::array<std::array<uint32_t,4>, 256> mem{};
    for (int i = 0; i < 256; ++i) {
        mem[i][0] = 0x11111111u;
        mem[i][1] = 0;
        mem[i][2] = 0;
        mem[i][3] = 0;
    }
    // Canary: DMA source starts at 0x40, so a stale address-0 read returns this
    // different value and fails the GEMM check instead of silently passing.
    mem[0][0] = 0x22222222u;

    // deep response pipeline for the outstanding-stress phase (8 stages by default)
    uint32_t pipe_addr[40] = {0};
    bool pipe_valid[40] = {false};
    int pipe_depth = 8;

    // request/response accounting for the outstanding stress
    uint64_t req_count = 0, rsp_count = 0, max_outstanding = 0;

    auto tick = [&](int cycles = 1) {
        for (int c = 0; c < cycles; ++c) {
            // negedge: drive inputs
            top->clk = 0;
            top->eval();

            // posedge
            top->clk = 1;
            // memory pipeline behaviour like TB: respond based on previous cycle state
            // compute next pipeline before eval? TB uses sequential logic in clocked block.
            // We'll model it explicitly: capture current req, then advance pipeline.
            bool req_fire = top->mem_req_valid && top->mem_req_ready;
            uint32_t req_addr = top->mem_req_addr;
            if (req_fire) req_count++;
            if (pipe_valid[pipe_depth-1]) rsp_count++;
            if (req_count - rsp_count > max_outstanding) max_outstanding = req_count - rsp_count;

            // advance response pipeline
            top->mem_rsp_valid = pipe_valid[pipe_depth-1] ? 1 : 0;
            if (pipe_valid[pipe_depth-1]) {
                uint32_t idx = pipe_addr[pipe_depth-1] & 0xFF;
                set_u128(top->mem_rsp_rdata, mem[idx][0], mem[idx][1], mem[idx][2], mem[idx][3]);
            } else {
                set_u128(top->mem_rsp_rdata, 0, 0, 0, 0);
            }
            for (int i = pipe_depth-1; i > 0; --i) { pipe_valid[i] = pipe_valid[i-1]; pipe_addr[i] = pipe_addr[i-1]; }
            pipe_valid[0] = req_fire;
            pipe_addr[0] = req_addr;
            top->mem_req_ready = 1;

            top->eval();
        }
    };

    // init
    top->reset = 1;
    top->dma_desc_valid = 0;
    top->dma_desc_src_addr = 0;
    top->dma_desc_dst_spad = 0;
    top->dma_desc_len_beats = 0;
    top->dma_desc_stride_beats = 1;
    top->dma_desc_buf_sel = 0;
    top->mem_req_ready = 1;
    top->mem_rsp_valid = 0;
    set_u128(top->mem_rsp_rdata, 0);
    top->gemm_in_valid = 0;
    top->gemm_weight_addr = 0;
    top->gemm_activations_int8 = 0x0101010101010101ULL; // 8 lanes of int8=1
    top->gemm_scale_q8 = 256;
    top->gemm_acc_clear = 0;
    top->gemm_acc_add = 0;
    top->pt_we = 0; top->pt_idx = 0; top->pt_phys_base = 0;
    top->kv_req_valid = 0; top->kv_req_head = 0; top->kv_req_token = 0;
    top->kv_req_is_v = 0; top->kv_req_kv_int8 = 0; top->kv_k_base = 0; top->kv_v_base = 0;
    top->attn_start = 0; top->attn_ctx_len = 0; top->attn_scale_q8 = 256;
    top->attn_in_valid = 0; top->attn_q_i = 0; top->attn_k_i = 0; top->attn_last_dim = 0; top->attn_last_tok = 0;

    // reset for a few cycles
    for (int i = 0; i < 4; ++i) tick();
    top->reset = 0;
    tick();

    uint64_t cycle = 0;
    auto tick_count = [&](int cycles = 1) { for (int i=0;i<cycles;i++){ tick(); cycle++; } };

    // DMA
    top->dma_desc_valid = 1;
    top->dma_desc_src_addr = 0x40;
    top->dma_desc_dst_spad = 0;
    top->dma_desc_len_beats = 8;
    top->dma_desc_stride_beats = 1;
    top->dma_desc_buf_sel = 0;
    tick_count(1);
    top->dma_desc_valid = 0;

    uint64_t guard = 0;
    while (!top->dma_done_pulse && guard < 100000) { tick_count(1); guard++; }
    if (!top->dma_done_pulse) { std::fprintf(stderr, "TIMEOUT waiting for DMA done\n"); return 2; }
    uint32_t dma_bytes = top->dma_bytes_moved;
    uint32_t dma_total = top->dma_total_cycles;
    uint32_t dma_stall = top->dma_stall_cycles;

    // GEMM: 4 beats, acc_clear on first, acc_add on next 3
    top->gemm_in_valid = 1; top->gemm_weight_addr = 0; top->gemm_acc_clear = 1; top->gemm_acc_add = 0; tick_count(1);
    top->gemm_weight_addr = 1; top->gemm_acc_clear = 0; top->gemm_acc_add = 1; tick_count(1);
    top->gemm_weight_addr = 2; top->gemm_acc_clear = 0; top->gemm_acc_add = 1; tick_count(1);
    top->gemm_weight_addr = 3; top->gemm_acc_clear = 0; top->gemm_acc_add = 1; tick_count(1);
    top->gemm_in_valid = 0; top->gemm_acc_clear = 0; top->gemm_acc_add = 0; tick_count(2);
    int32_t gemm_acc = (int32_t)top->gemm_acc_out;

    // KV pager
    top->pt_we = 1; top->pt_idx = 0; top->pt_phys_base = 0x1000; tick_count(1);
    top->pt_we = 0; top->kv_req_valid = 1; top->kv_req_head = 0; top->kv_req_token = 2;
    top->kv_req_is_v = 0; top->kv_req_kv_int8 = 1; top->kv_k_base = 0x0000; top->kv_v_base = 0x8000;
    tick_count(1);
    top->kv_req_valid = 0;
    tick_count(1);
    uint32_t kv_addr = top->kv_out_addr;
    uint32_t kv_bytes = top->kv_out_bytes;

    // Attention: 2 tokens * 8 dims
    top->attn_start = 1; top->attn_ctx_len = 2; top->attn_scale_q8 = 256; tick_count(1);
    top->attn_start = 0;
    bool seen_done = false;
    for (int tok = 0; tok < 2; ++tok) {
        for (int d = 0; d < 8; ++d) {
            top->attn_in_valid = 1;
            top->attn_q_i = 1;
            top->attn_k_i = 1;
            top->attn_last_dim = (d == 7) ? 1 : 0;
            top->attn_last_tok = (tok == 1 && d == 7) ? 1 : 0;
            tick_count(1);
            if (top->attn_done) seen_done = true;
        }
    }
    top->attn_in_valid = 0; top->attn_last_dim = 0; top->attn_last_tok = 0;
    for (int i = 0; i < 4; ++i) { tick_count(1); if (top->attn_done) seen_done = true; }
    int32_t attn_score = (int32_t)top->attn_score_out;
    bool attn_done = seen_done || top->attn_done;

    // ---- outstanding stress: 100-beat DMA against a 40-cycle response pipeline ----
    pipe_depth = 40;
    req_count = 0; rsp_count = 0; max_outstanding = 0;
    top->dma_desc_valid = 1;
    top->dma_desc_src_addr = 0x40;
    top->dma_desc_dst_spad = 0x100;
    top->dma_desc_len_beats = 100;
    top->dma_desc_stride_beats = 3;
    top->dma_desc_buf_sel = 0;
    tick_count(1);
    top->dma_desc_valid = 0;
    guard = 0;
    while (!top->dma_done_pulse && guard < 200000) { tick_count(1); guard++; }
    bool stress_done = top->dma_done_pulse;
    uint32_t stress_bytes = top->dma_bytes_moved;
    uint64_t stress_reqs = req_count, stress_rsps = rsp_count, stress_max = max_outstanding;

    // probe the first beat through the GEMM (mem[0x40] = 0x11111111 -> dot 8)
    top->gemm_in_valid = 1; top->gemm_weight_addr = 0x100; top->gemm_acc_clear = 1; top->gemm_acc_add = 0; tick_count(1);
    top->gemm_in_valid = 0; top->gemm_acc_clear = 0; tick_count(2);
    int32_t stress_probe = (int32_t)top->gemm_acc_out;

    // back-to-back descriptor with buf_sel toggled, issued right after done
    top->dma_desc_valid = 1;
    top->dma_desc_src_addr = 0x40;
    top->dma_desc_dst_spad = 0x200;
    top->dma_desc_len_beats = 1;
    top->dma_desc_stride_beats = 1;
    top->dma_desc_buf_sel = 1;
    tick_count(1);
    top->dma_desc_valid = 0;
    tick_count(2); // let the previous done pulse clear
    guard = 0;
    while (!top->dma_done_pulse && guard < 200000) { tick_count(1); guard++; }
    bool bb_done = top->dma_done_pulse;
    uint32_t bb_bytes = top->dma_bytes_moved;
    pipe_depth = 8;

    bool stress_ok = stress_done && (stress_reqs == 100) && (stress_rsps == 100) &&
                     (stress_max == 32) && (stress_bytes == 1728) && (stress_probe == 8);
    bool bb_ok = bb_done && (bb_bytes == 1744);

    double util = (dma_total > 0) ? (100.0 * (double)dma_bytes / ((double)dma_total * 16.0)) : 0.0;

    std::printf("=== decode_kv_top Verilator harness ===\n");
    std::printf("DMA:   bytes=%u total_cycles=%u stall_cycles=%u util=%.2f%%\n", dma_bytes, dma_total, dma_stall, util);
    std::printf("GEMM:  acc=%d (expect 32)\n", gemm_acc);
    std::printf("KV:    addr=0x%08x bytes=%u (expect 0x00001010, 8)\n", kv_addr, kv_bytes);
    std::printf("ATTN:  score=%d seen_done=%d (expect 8, 1)\n", attn_score, (int)attn_done);
    std::printf("STRESS: reqs=%llu rsps=%llu max_inflight=%llu bytes=%u probe=%d (expect 100, 100, 32, 1728, 8)\n",
                (unsigned long long)stress_reqs, (unsigned long long)stress_rsps,
                (unsigned long long)stress_max, stress_bytes, stress_probe);
    std::printf("B2B:   done=%d bytes=%u (expect 1, 1744; buf_sel toggled)\n",
                (int)bb_done, bb_bytes);
    std::printf("TOTAL: harness_cycles=%llu\n", (unsigned long long)cycle);

    bool pass = (dma_bytes == 128) && (gemm_acc == 32) && (kv_addr == 0x00001010u) && (kv_bytes == 8) && (attn_score == 8) && attn_done
                && stress_ok && bb_ok;
    std::printf("RESULT: %s\n", pass ? "PASS" : "FAIL");

    delete top;
    return pass ? 0 : 1;
}
