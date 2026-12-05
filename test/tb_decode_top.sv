`timescale 1ns/1ns
module tb_decode_top;
    reg clk=0; reg reset=1;
    always #5 clk = ~clk;

    reg dma_desc_valid;
    wire dma_desc_ready;
    reg [31:0] dma_desc_src_addr;
    reg [11:0] dma_desc_dst_spad;
    reg [15:0] dma_desc_len_beats;
    reg [15:0] dma_desc_stride_beats;
    reg dma_desc_buf_sel;

    wire mem_req_valid;
    wire [31:0] mem_req_addr;
    reg mem_req_ready;
    reg mem_rsp_valid;
    reg [127:0] mem_rsp_rdata;

    reg gemm_in_valid;
    wire gemm_in_ready;
    reg [11:0] gemm_weight_addr;
    reg signed [63:0] gemm_activations_int8;
    reg signed [15:0] gemm_scale_q8;
    reg gemm_acc_clear;
    reg gemm_acc_add;
    wire signed [31:0] gemm_acc_out;
    wire gemm_out_valid;
    wire dma_busy;
    wire dma_done_pulse;
    wire [31:0] dma_bytes_moved;
    wire [31:0] dma_stall_cycles;
    wire [31:0] dma_total_cycles;

    decode_top dut(
        .clk(clk), .reset(reset),
        .dma_desc_valid(dma_desc_valid), .dma_desc_ready(dma_desc_ready),
        .dma_desc_src_addr(dma_desc_src_addr), .dma_desc_dst_spad(dma_desc_dst_spad),
        .dma_desc_len_beats(dma_desc_len_beats), .dma_desc_stride_beats(dma_desc_stride_beats),
        .dma_desc_buf_sel(dma_desc_buf_sel),
        .mem_req_valid(mem_req_valid), .mem_req_addr(mem_req_addr),
        .mem_req_ready(mem_req_ready), .mem_rsp_valid(mem_rsp_valid), .mem_rsp_rdata(mem_rsp_rdata),
        .gemm_in_valid(gemm_in_valid), .gemm_in_ready(gemm_in_ready),
        .gemm_weight_addr(gemm_weight_addr), .gemm_activations_int8(gemm_activations_int8),
        .gemm_scale_q8(gemm_scale_q8), .gemm_acc_clear(gemm_acc_clear), .gemm_acc_add(gemm_acc_add),
        .gemm_acc_out(gemm_acc_out), .gemm_out_valid(gemm_out_valid),
        .dma_busy(dma_busy), .dma_done_pulse(dma_done_pulse),
        .dma_bytes_moved(dma_bytes_moved), .dma_stall_cycles(dma_stall_cycles), .dma_total_cycles(dma_total_cycles)
    );

    // simple memory model: fixed latency=4, always ready
    reg [127:0] mem [0:255];
    reg [31:0] pipe_addr [0:7];
    reg        pipe_valid [0:7];
    integer i;
    always @(posedge clk) begin
        if (reset) begin
            mem_rsp_valid <= 0; mem_rsp_rdata <= 0; mem_req_ready <= 1;
            for (i=0;i<8;i=i+1) begin pipe_valid[i]<=0; pipe_addr[i]<=0; end
        end else begin
            mem_rsp_valid <= pipe_valid[7];
            mem_rsp_rdata <= mem[pipe_addr[7][7:0]];
            for (i=7;i>0;i=i-1) begin pipe_valid[i]<=pipe_valid[i-1]; pipe_addr[i]<=pipe_addr[i-1]; end
            pipe_valid[0] <= mem_req_valid && mem_req_ready;
            pipe_addr[0] <= mem_req_addr;
        end
    end

    initial begin
        for (i=0;i<256;i=i+1) mem[i] = {96'h0, 32'h11111111}; // 8 INT4 weights = +1 packed as nibbles
        dma_desc_valid=0; dma_desc_src_addr=0; dma_desc_dst_spad=0; dma_desc_len_beats=0; dma_desc_stride_beats=1; dma_desc_buf_sel=0;
        gemm_in_valid=0; gemm_weight_addr=0; gemm_activations_int8={8{8'sd1}}; gemm_scale_q8=16'sd256; gemm_acc_clear=0; gemm_acc_add=0;
        #20 reset=0;
        // start DMA: 16 beats
        @(posedge clk); dma_desc_valid=1; dma_desc_src_addr=0; dma_desc_dst_spad=0; dma_desc_len_beats=16; dma_desc_stride_beats=1; dma_desc_buf_sel=0;
        @(posedge clk); dma_desc_valid=0;
        // wait done
        wait(dma_done_pulse);
        $display("DMA done bytes=%0d total_cycles=%0d stall_cycles=%0d", dma_bytes_moved, dma_total_cycles, dma_stall_cycles);
        // run GEMM on 4 tiles (combinational scratchpad read)
        @(negedge clk); gemm_in_valid=1; gemm_weight_addr=0; gemm_acc_clear=1; gemm_acc_add=0;
        @(negedge clk); gemm_weight_addr=1; gemm_acc_clear=0; gemm_acc_add=1;
        @(negedge clk); gemm_weight_addr=2; gemm_acc_clear=0; gemm_acc_add=1;
        @(negedge clk); gemm_weight_addr=3; gemm_acc_clear=0; gemm_acc_add=1;
        @(negedge clk); gemm_in_valid=0;
        repeat(4) @(posedge clk);
        $display("GEMM acc_out=%0d (expected 32 for 4 tiles * 8 lanes * 1*1)", gemm_acc_out);
        if (dma_bytes_moved == 256) $display("PASS: DMA bytes moved");
        else $display("FAIL: DMA bytes moved");
        if (gemm_acc_out == 32) $display("PASS: GEMM accumulate");
        else $display("FAIL: GEMM accumulate");
        $finish;
    end
endmodule
