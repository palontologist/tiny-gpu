`default_nettype none
`timescale 1ns/1ns

// DMA ENGINE (Step 2) — pipelined linear/strided DMA into scratchpad.
// - One descriptor at a time.
// - Issues read requests while responses are in flight (up to MAX_OUTSTANDING).
// - Writes responses to scratchpad in-order.
// - Double-buffer handshake via done_pulse/done_buf_sel.
// - Perf counters: bytes_moved, stall_cycles, total_cycles.

module dma_engine #(
    parameter ADDR_BITS       = 32,
    parameter DATA_BITS       = 128,
    parameter SPAD_ADDR_BITS  = 12,
    parameter MAX_OUTSTANDING = 4
) (
    input wire clk,
    input wire reset,

    // Descriptor (pulse desc_valid when desc_ready)
    input  wire                     desc_valid,
    output reg                      desc_ready,
    input  wire [ADDR_BITS-1:0]     desc_src_addr,
    input  wire [SPAD_ADDR_BITS-1:0] desc_dst_spad,
    input  wire [15:0]              desc_len_beats,
    input  wire [15:0]              desc_stride_beats, // 0/1 contiguous
    input  wire                     desc_buf_sel,

    // Memory read port
    output wire                     mem_req_valid,
    output wire [ADDR_BITS-1:0]     mem_req_addr,
    input  wire                     mem_req_ready,
    input  wire                     mem_rsp_valid,
    input  wire [DATA_BITS-1:0]     mem_rsp_rdata,

    // Scratchpad write port
    output reg                      spad_we,
    output reg  [SPAD_ADDR_BITS-1:0] spad_addr,
    output reg  [DATA_BITS-1:0]     spad_wdata,

    // Status
    output reg                      busy,
    output reg                      done_pulse,
    output reg                      done_buf_sel,
    output reg [31:0]               bytes_moved,
    output reg [31:0]               stall_cycles,
    output reg [31:0]               total_cycles
);
    localparam IDLE = 1'b0, RUN = 1'b1;
    reg state;

    reg [ADDR_BITS-1:0]      issue_addr;
    reg [SPAD_ADDR_BITS-1:0] write_spad;
    reg [15:0]               beats_total;
    reg [15:0]               beats_issued;
    reg [15:0]               beats_done;
    reg [15:0]               stride;
    reg                      buf_sel;
    reg [$clog2(MAX_OUTSTANDING+1)-1:0] outstanding;

    wire [15:0] step = (stride == 16'd0) ? 16'd1 : stride;
    wire can_issue = (state == RUN) && (beats_issued < beats_total) && (outstanding < MAX_OUTSTANDING);
    // Combinational valid/addr: the request the memory sees is exactly the beat
    // counted here, and its address is the current issue address.
    // (Registered versions can lag one cycle and over-issue / read the wrong beat.)
    assign mem_req_valid = can_issue;
    assign mem_req_addr  = issue_addr;
    wire issue_fire = mem_req_valid && mem_req_ready;

    always @(posedge clk) begin
        if (reset) begin
            state <= IDLE;
            desc_ready <= 1'b1;
            spad_we <= 0;
            spad_addr <= 0;
            spad_wdata <= 0;
            busy <= 0;
            done_pulse <= 0;
            done_buf_sel <= 0;
            bytes_moved <= 0;
            stall_cycles <= 0;
            total_cycles <= 0;
            issue_addr <= 0;
            write_spad <= 0;
            beats_total <= 0;
            beats_issued <= 0;
            beats_done <= 0;
            stride <= 0;
            buf_sel <= 0;
            outstanding <= 0;
        end else begin
            done_pulse <= 0;
            spad_we <= 0;

            case (state)
                IDLE: begin
                    desc_ready <= 1'b1;
                    busy <= 0;
                    if (desc_valid && desc_ready) begin
                        issue_addr   <= desc_src_addr;
                        write_spad   <= desc_dst_spad;
                        beats_total  <= desc_len_beats;
                        beats_issued <= 0;
                        beats_done   <= 0;
                        stride       <= desc_stride_beats;
                        buf_sel      <= desc_buf_sel;
                        outstanding  <= 0;
                        desc_ready   <= 1'b0;
                        busy         <= 1'b1;
                        if (desc_len_beats == 0) begin
                            done_pulse <= 1'b1;
                            done_buf_sel <= desc_buf_sel;
                            desc_ready <= 1'b1;
                            busy <= 0;
                            state <= IDLE;
                        end else begin
                            state <= RUN;
                        end
                    end
                end
                RUN: begin
                    busy <= 1'b1;
                    desc_ready <= 1'b0;
                    total_cycles <= total_cycles + 1;

                    // Issue side (valid/addr are combinational, issue_fire is the real handshake)
                    if (issue_fire) begin
                        issue_addr   <= issue_addr + ({{(ADDR_BITS-16){1'b0}}, step} * (DATA_BITS/8));
                        beats_issued <= beats_issued + 1'b1;
                    end

                    // Response side (in-order)
                    if (mem_rsp_valid) begin
                        spad_we    <= 1'b1;
                        spad_addr  <= write_spad;
                        spad_wdata <= mem_rsp_rdata;
                        write_spad <= write_spad + 1'b1;
                        bytes_moved <= bytes_moved + (DATA_BITS/8);
                        beats_done  <= beats_done + 1'b1;
                    end

                    // Outstanding tracking (actual req fire)
                    case ({issue_fire, mem_rsp_valid})
                        2'b10: outstanding <= outstanding + 1'b1;
                        2'b01: outstanding <= outstanding - 1'b1;
                        default: outstanding <= outstanding;
                    endcase

                    // Stall accounting: running but no response this cycle
                    if (!mem_rsp_valid) begin
                        stall_cycles <= stall_cycles + 1;
                    end

                    // Completion: last response accepted
                    if (mem_rsp_valid && (beats_done + 16'd1 == beats_total)) begin
                        done_pulse <= 1'b1;
                        done_buf_sel <= buf_sel;
                        state <= IDLE;
                        desc_ready <= 1'b1;
                        busy <= 0;
                    end
                end
                default: state <= IDLE;
            endcase
        end
    end
endmodule
