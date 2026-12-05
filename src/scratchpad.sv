`default_nettype none
`timescale 1ns/1ns

// SOFTWARE-MANAGED SCRATCHPAD (Step 2 scaffold)
// Purpose: explicit on-chip SRAM for weight tiles / activations / KV tiles.
// Double-buffered so DMA fills next tile while tensor tile consumes current tile.
// Status: SCAFFOLD. Not wired into gpu.sv yet.

module scratchpad #(
    parameter ADDR_BITS = 12, // 4K entries
    parameter DATA_BITS = 128
) (
    input wire clk,
    input wire reset,

    // Port A (DMA / LSU)
    input  wire                   a_we,
    input  wire [ADDR_BITS-1:0]   a_addr,
    input  wire [DATA_BITS-1:0]   a_wdata,
    output reg  [DATA_BITS-1:0]   a_rdata,

    // Port B (tensor tile / vec_alu)
    input  wire                   b_we,
    input  wire [ADDR_BITS-1:0]   b_addr,
    input  wire [DATA_BITS-1:0]   b_wdata,
    output reg  [DATA_BITS-1:0]   b_rdata
);
    reg [DATA_BITS-1:0] mem [0:(1<<ADDR_BITS)-1];

    // Combinational read, synchronous write (simple reference model).
    always @(posedge clk) begin
        if (a_we) mem[a_addr] <= a_wdata;
    end
    always @(posedge clk) begin
        if (b_we) mem[b_addr] <= b_wdata;
    end
    always @(*) begin
        a_rdata = mem[a_addr];
        b_rdata = mem[b_addr];
    end
endmodule
