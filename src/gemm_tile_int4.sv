`default_nettype none
`timescale 1ns/1ns

// INT4 GEMV TILE (Step 3) — fused dequant + dot-product accumulate.
// Decode-first: one activation vector multiplies a weight row tile.
// - Weights: INT4 packed (8 weights per 32-bit lane group)
// - Activations: INT8
// - Scale: per-group (simple fixed-point / integer scale factor)
// - Accumulator: INT32
//
// This is a small reference tile (LANES parallel MACs). Scale lanes up after
// proving BW utilization (Step 6).

module gemm_tile_int4 #(
    parameter LANES = 8  // MACs per cycle
) (
    input wire clk,
    input wire reset,

    input wire                   in_valid,
    output reg                   in_ready,
    input wire [LANES*4-1:0]     weights_int4,   // packed INT4 [lane]
    input wire signed [LANES*8-1:0] activations_int8,
    input wire signed [15:0]     scale_q8,       // fixed-point scale (Q8)
    input wire                   acc_clear,
    input wire                   acc_add,

    output reg signed [31:0]     acc_out,
    output reg                   out_valid
);
    integer i;
    reg signed [31:0] dot;
    reg signed [31:0] acc;
    reg signed [4:0]  w_ext;
    reg signed [8:0]  a_ext;
    reg signed [15:0] prod;

    always @(*) begin
        dot = 0;
        for (i = 0; i < LANES; i = i + 1) begin
            w_ext = $signed(weights_int4[i*4 +: 4]); // sign-extend INT4
            a_ext = $signed(activations_int8[i*8 +: 8]);
            prod  = w_ext * a_ext;
            dot   = dot + $signed(prod);
        end
    end

    always @(posedge clk) begin
        if (reset) begin
            acc <= 0;
            acc_out <= 0;
            out_valid <= 0;
            in_ready <= 1;
        end else begin
            out_valid <= 0;
            in_ready <= 1;
            if (in_valid && in_ready) begin
                if (acc_clear) acc <= (dot * $signed(scale_q8)) >>> 8;
                else if (acc_add) acc <= acc + ((dot * $signed(scale_q8)) >>> 8);
                acc_out <= (acc_clear ? (dot * $signed(scale_q8)) >>> 8 :
                            (acc_add ? acc + ((dot * $signed(scale_q8)) >>> 8) : acc));
                out_valid <= 1;
            end
        end
    end
endmodule
