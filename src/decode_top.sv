`default_nettype none
`timescale 1ns/1ns

// DECODE TOP (Step 2+3 wiring) — DMA + double-buffered scratchpad + INT4 GEMV tile.
// Purpose: prove decode-first data path (weight stream -> scratchpad -> GEMV).
// Not yet integrated into gpu.sv (keeps existing GPU intact).

module decode_top #(
    parameter ADDR_BITS      = 32,
    parameter DATA_BITS      = 128,
    parameter SPAD_ADDR_BITS = 12,
    parameter LANES          = 8
) (
    input wire clk,
    input wire reset,

    // DMA descriptor (control core)
    input  wire                     dma_desc_valid,
    output wire                     dma_desc_ready,
    input  wire [ADDR_BITS-1:0]     dma_desc_src_addr,
    input  wire [SPAD_ADDR_BITS-1:0] dma_desc_dst_spad,
    input  wire [15:0]              dma_desc_len_beats,
    input  wire [15:0]              dma_desc_stride_beats,
    input  wire                     dma_desc_buf_sel,

    // Memory read port (to external mem / controller)
    output wire                     mem_req_valid,
    output wire [ADDR_BITS-1:0]     mem_req_addr,
    input  wire                     mem_req_ready,
    input  wire                     mem_rsp_valid,
    input  wire [DATA_BITS-1:0]     mem_rsp_rdata,

    // GEMV control (feed one tile per cycle when valid)
    input  wire                     gemm_in_valid,
    output wire                     gemm_in_ready,
    input  wire [SPAD_ADDR_BITS-1:0] gemm_weight_addr, // scratchpad read addr
    input  wire signed [LANES*8-1:0] gemm_activations_int8,
    input  wire signed [15:0]       gemm_scale_q8,
    input  wire                     gemm_acc_clear,
    input  wire                     gemm_acc_add,

    // Outputs / perf
    output wire signed [31:0]       gemm_acc_out,
    output wire                     gemm_out_valid,
    output wire                     dma_busy,
    output wire                     dma_done_pulse,
    output wire [31:0]              dma_bytes_moved,
    output wire [31:0]              dma_stall_cycles,
    output wire [31:0]              dma_total_cycles
);
    // Scratchpad ports
    wire                     spad_a_we;
    wire [SPAD_ADDR_BITS-1:0] spad_a_addr;
    wire [DATA_BITS-1:0]     spad_a_wdata;
    wire [DATA_BITS-1:0]     spad_a_rdata;
    wire                     spad_b_we;
    wire [SPAD_ADDR_BITS-1:0] spad_b_addr;
    wire [DATA_BITS-1:0]     spad_b_wdata;
    wire [DATA_BITS-1:0]     spad_b_rdata;

    // DMA writes weights into scratchpad port A
    dma_engine #(
        .ADDR_BITS(ADDR_BITS),
        .DATA_BITS(DATA_BITS),
        .SPAD_ADDR_BITS(SPAD_ADDR_BITS),
        .MAX_OUTSTANDING(32)
    ) u_dma (
        .clk(clk), .reset(reset),
        .desc_valid(dma_desc_valid),
        .desc_ready(dma_desc_ready),
        .desc_src_addr(dma_desc_src_addr),
        .desc_dst_spad(dma_desc_dst_spad),
        .desc_len_beats(dma_desc_len_beats),
        .desc_stride_beats(dma_desc_stride_beats),
        .desc_buf_sel(dma_desc_buf_sel),
        .mem_req_valid(mem_req_valid),
        .mem_req_addr(mem_req_addr),
        .mem_req_ready(mem_req_ready),
        .mem_rsp_valid(mem_rsp_valid),
        .mem_rsp_rdata(mem_rsp_rdata),
        .spad_we(spad_a_we),
        .spad_addr(spad_a_addr),
        .spad_wdata(spad_a_wdata),
        .busy(dma_busy),
        .done_pulse(dma_done_pulse),
        .done_buf_sel(),
        .bytes_moved(dma_bytes_moved),
        .stall_cycles(dma_stall_cycles),
        .total_cycles(dma_total_cycles)
    );

    // GEMM reads weights from scratchpad port B
    assign spad_b_we = 1'b0;
    assign spad_b_addr = gemm_weight_addr;
    assign spad_b_wdata = {DATA_BITS{1'b0}};

    scratchpad #(
        .ADDR_BITS(SPAD_ADDR_BITS),
        .DATA_BITS(DATA_BITS)
    ) u_spad (
        .clk(clk), .reset(reset),
        .a_we(spad_a_we), .a_addr(spad_a_addr), .a_wdata(spad_a_wdata), .a_rdata(spad_a_rdata),
        .b_we(spad_b_we), .b_addr(spad_b_addr), .b_wdata(spad_b_wdata), .b_rdata(spad_b_rdata)
    );

    // For this reference wiring, lower 32 bits of scratchpad word hold 8 INT4 weights packed.
    wire [LANES*4-1:0] weights_int4 = spad_b_rdata[LANES*4-1:0];

    gemm_tile_int4 #(.LANES(LANES)) u_gemm (
        .clk(clk), .reset(reset),
        .in_valid(gemm_in_valid),
        .in_ready(gemm_in_ready),
        .weights_int4(weights_int4),
        .activations_int8(gemm_activations_int8),
        .scale_q8(gemm_scale_q8),
        .acc_clear(gemm_acc_clear),
        .acc_add(gemm_acc_add),
        .acc_out(gemm_acc_out),
        .out_valid(gemm_out_valid)
    );
endmodule
