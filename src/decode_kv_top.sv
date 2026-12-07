`default_nettype none
`timescale 1ns/1ns

// Decode top with KV pager + attention_decode path (Step 1 freeze/verify).
module decode_kv_top #(
    parameter ADDR_BITS = 32,
    parameter DATA_BITS = 128,
    parameter SPAD_ADDR_BITS = 12,
    parameter LANES = 8,
    parameter HEAD_DIM = 8
) (
    input wire clk,
    input wire reset,

    // DMA (weight stream)
    input  wire                     dma_desc_valid,
    output wire                     dma_desc_ready,
    input  wire [ADDR_BITS-1:0]     dma_desc_src_addr,
    input  wire [SPAD_ADDR_BITS-1:0] dma_desc_dst_spad,
    input  wire [15:0]              dma_desc_len_beats,
    input  wire [15:0]              dma_desc_stride_beats,
    input  wire                     dma_desc_buf_sel,
    output wire                     mem_req_valid,
    output wire [ADDR_BITS-1:0]     mem_req_addr,
    input  wire                     mem_req_ready,
    input  wire                     mem_rsp_valid,
    input  wire [DATA_BITS-1:0]     mem_rsp_rdata,

    // GEMM
    input  wire                     gemm_in_valid,
    output wire                     gemm_in_ready,
    input  wire [SPAD_ADDR_BITS-1:0] gemm_weight_addr,
    input  wire signed [LANES*8-1:0] gemm_activations_int8,
    input  wire signed [15:0]       gemm_scale_q8,
    input  wire                     gemm_acc_clear,
    input  wire                     gemm_acc_add,
    output wire signed [31:0]       gemm_acc_out,
    output wire                     gemm_out_valid,

    // KV pager programming/query
    input  wire                     pt_we,
    input  wire [7:0]               pt_idx,
    input  wire [ADDR_BITS-1:0]     pt_phys_base,
    input  wire                     kv_req_valid,
    input  wire [7:0]               kv_req_head,
    input  wire [15:0]              kv_req_token,
    input  wire                     kv_req_is_v,
    input  wire                     kv_req_kv_int8,
    input  wire [ADDR_BITS-1:0]     kv_k_base,
    input  wire [ADDR_BITS-1:0]     kv_v_base,
    output wire                     kv_out_valid,
    output wire [ADDR_BITS-1:0]     kv_out_addr,
    output wire [15:0]              kv_out_bytes,

    // Attention decode
    input  wire                     attn_start,
    input  wire [15:0]              attn_ctx_len,
    input  wire signed [15:0]       attn_scale_q8,
    input  wire                     attn_in_valid,
    input  wire signed [15:0]       attn_q_i,
    input  wire signed [15:0]       attn_k_i,
    input  wire                     attn_last_dim,
    input  wire                     attn_last_tok,
    output wire                     attn_score_valid,
    output wire signed [31:0]       attn_score_out,
    output wire                     attn_done,

    // perf
    output wire                     dma_done_pulse,
    output wire [31:0]              dma_bytes_moved,
    output wire [31:0]              dma_stall_cycles,
    output wire [31:0]              dma_total_cycles
);
    wire dma_busy;
    // reuse decode_top internals by instantiating components directly
    wire spad_a_we; wire [SPAD_ADDR_BITS-1:0] spad_a_addr; wire [DATA_BITS-1:0] spad_a_wdata;
    wire [DATA_BITS-1:0] spad_a_rdata; wire spad_b_we; wire [SPAD_ADDR_BITS-1:0] spad_b_addr;
    wire [DATA_BITS-1:0] spad_b_wdata; wire [DATA_BITS-1:0] spad_b_rdata;

    dma_engine #(.ADDR_BITS(ADDR_BITS), .DATA_BITS(DATA_BITS), .SPAD_ADDR_BITS(SPAD_ADDR_BITS), .MAX_OUTSTANDING(32)) u_dma (
        .clk(clk), .reset(reset),
        .desc_valid(dma_desc_valid), .desc_ready(dma_desc_ready),
        .desc_src_addr(dma_desc_src_addr), .desc_dst_spad(dma_desc_dst_spad),
        .desc_len_beats(dma_desc_len_beats), .desc_stride_beats(dma_desc_stride_beats), .desc_buf_sel(dma_desc_buf_sel),
        .mem_req_valid(mem_req_valid), .mem_req_addr(mem_req_addr), .mem_req_ready(mem_req_ready),
        .mem_rsp_valid(mem_rsp_valid), .mem_rsp_rdata(mem_rsp_rdata),
        .spad_we(spad_a_we), .spad_addr(spad_a_addr), .spad_wdata(spad_a_wdata),
        .busy(dma_busy), .done_pulse(dma_done_pulse), .done_buf_sel(),
        .bytes_moved(dma_bytes_moved), .stall_cycles(dma_stall_cycles), .total_cycles(dma_total_cycles)
    );

    assign spad_b_we = 1'b0;
    assign spad_b_addr = gemm_weight_addr;
    assign spad_b_wdata = {DATA_BITS{1'b0}};

    scratchpad #(.ADDR_BITS(SPAD_ADDR_BITS), .DATA_BITS(DATA_BITS)) u_spad (
        .clk(clk), .reset(reset),
        .a_we(spad_a_we), .a_addr(spad_a_addr), .a_wdata(spad_a_wdata), .a_rdata(spad_a_rdata),
        .b_we(spad_b_we), .b_addr(spad_b_addr), .b_wdata(spad_b_wdata), .b_rdata(spad_b_rdata)
    );

    wire [LANES*4-1:0] weights_int4 = spad_b_rdata[LANES*4-1:0];
    gemm_tile_int4 #(.LANES(LANES)) u_gemm (
        .clk(clk), .reset(reset),
        .in_valid(gemm_in_valid), .in_ready(gemm_in_ready),
        .weights_int4(weights_int4), .activations_int8(gemm_activations_int8),
        .scale_q8(gemm_scale_q8), .acc_clear(gemm_acc_clear), .acc_add(gemm_acc_add),
        .acc_out(gemm_acc_out), .out_valid(gemm_out_valid)
    );

    kv_pager #(.ADDR_BITS(ADDR_BITS), .PAGE_SIZE_TOKENS(16), .HEAD_DIM(HEAD_DIM), .PAGE_TABLE_ENTRIES(256)) u_kv (
        .clk(clk), .reset(reset),
        .pt_we(pt_we), .pt_idx(pt_idx), .pt_phys_base(pt_phys_base),
        .req_valid(kv_req_valid), .req_head(kv_req_head), .req_token(kv_req_token),
        .req_is_v(kv_req_is_v), .req_kv_int8(kv_req_kv_int8),
        .req_k_base(kv_k_base), .req_v_base(kv_v_base),
        .out_valid(kv_out_valid), .out_addr(kv_out_addr), .out_bytes(kv_out_bytes)
    );

    attention_decode #(.HEAD_DIM(HEAD_DIM), .ACC_BITS(32)) u_attn (
        .clk(clk), .reset(reset),
        .start(attn_start), .ctx_len(attn_ctx_len), .scale_q8(attn_scale_q8),
        .in_valid(attn_in_valid), .q_i(attn_q_i), .k_i(attn_k_i),
        .last_dim(attn_last_dim), .last_tok(attn_last_tok),
        .score_valid(attn_score_valid), .score_out(attn_score_out), .done(attn_done)
    );
endmodule
