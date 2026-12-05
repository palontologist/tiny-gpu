`default_nettype none
`timescale 1ns/1ns

// ATTENTION DECODE KERNEL (Step 4, reference RTL)
// Batch=1 decode: one query token attends over ctx KV tokens.
// This is a correctness-oriented streaming dot-product unit.
// For production, tile and pipeline this with DMA+scratchpad.

module attention_decode #(
    parameter HEAD_DIM = 128,
    parameter ACC_BITS = 32
) (
    input wire clk,
    input wire reset,

    // Control
    input wire                    start,
    input wire [15:0]             ctx_len,
    input wire signed [15:0]      scale_q8, // approx 256/sqrt(head_dim)

    // Stream one element per cycle (q and k/v aligned)
    input wire                    in_valid,
    input wire signed [15:0]      q_i,
    input wire signed [15:0]      k_i,      // K element (or V element in AV phase)
    input wire                    last_dim, // last element of head_dim
    input wire                    last_tok, // last token of context

    output reg                    score_valid,
    output reg signed [ACC_BITS-1:0] score_out,
    output reg                    done
);
    localparam IDLE=2'd0, DOT=2'd1, EMIT=2'd2;
    reg [1:0] state;
    reg signed [ACC_BITS-1:0] dot;
    reg [15:0] tok_idx;

    always @(posedge clk) begin
        if (reset) begin
            state <= IDLE; dot <= 0; score_out <= 0; score_valid <= 0; done <= 0; tok_idx <= 0;
        end else begin
            score_valid <= 0; done <= 0;
            case (state)
                IDLE: begin
                    dot <= 0; tok_idx <= 0;
                    if (start) state <= DOT;
                end
                DOT: begin
                    if (in_valid) begin
                        dot <= dot + ($signed(q_i) * $signed(k_i));
                        if (last_dim) begin
                            score_out <= (dot + ($signed(q_i) * $signed(k_i))) * $signed(scale_q8) >>> 8;
                            score_valid <= 1;
                            dot <= 0;
                            tok_idx <= tok_idx + 1;
                            if (last_tok) begin
                                done <= 1;
                                state <= IDLE;
                            end
                        end
                    end
                end
                default: state <= IDLE;
            endcase
        end
    end
endmodule
