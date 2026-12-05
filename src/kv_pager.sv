`default_nettype none
`timescale 1ns/1ns

// PAGED KV ADDRESS GENERATOR (Step 4)
// Maps (kv_head, token_index) -> physical byte address for K or V.
// Supports FP16 (2B) and INT8 (1B) KV elements.
// Page table is an on-chip SRAM (small) indexed by logical page number.

module kv_pager #(
    parameter ADDR_BITS = 32,
    parameter PAGE_SIZE_TOKENS = 16,
    parameter HEAD_DIM = 128,
    parameter PAGE_TABLE_ENTRIES = 256
) (
    input wire clk,
    input wire reset,

    // Program page table
    input wire                    pt_we,
    input wire [7:0]              pt_idx,
    input wire [ADDR_BITS-1:0]    pt_phys_base,

    // Query
    input wire                    req_valid,
    input wire [7:0]              req_head,
    input wire [15:0]             req_token,
    input wire                    req_is_v,      // 0=K, 1=V
    input wire                    req_kv_int8,   // 0=FP16(2B), 1=INT8(1B)
    input wire [ADDR_BITS-1:0]    req_k_base,
    input wire [ADDR_BITS-1:0]    req_v_base,

    output reg                    out_valid,
    output reg  [ADDR_BITS-1:0]   out_addr,
    output reg  [15:0]            out_bytes      // bytes for one head vector
);
    reg [ADDR_BITS-1:0] page_table [0:PAGE_TABLE_ENTRIES-1];
    integer i;

    wire [15:0] page_idx = req_token / PAGE_SIZE_TOKENS;
    wire [15:0] page_off = req_token % PAGE_SIZE_TOKENS;
    wire [15:0] elem_bytes = req_kv_int8 ? 16'd1 : 16'd2;
    wire [ADDR_BITS-1:0] base = req_is_v ? req_v_base : req_k_base;
    wire [ADDR_BITS-1:0] phys_page = page_table[page_idx[7:0]];

    always @(posedge clk) begin
        if (reset) begin
            out_valid <= 0;
            out_addr <= 0;
            out_bytes <= 0;
        end else begin
            if (pt_we) page_table[pt_idx] <= pt_phys_base;
            out_valid <= req_valid;
            if (req_valid) begin
                // physical = phys_page + ((head * PAGE_SIZE_TOKENS + page_off) * HEAD_DIM * elem_bytes)
                out_addr <= phys_page + base +
                    (({{16{1'b0}}, req_head} * PAGE_SIZE_TOKENS + {{16{1'b0}}, page_off}) * HEAD_DIM * elem_bytes);
                out_bytes <= HEAD_DIM * elem_bytes;
            end
        end
    end
endmodule
