`timescale 1ns/1ns
module tb_decode_kv_top;
    reg clk=0; reg reset=1; always #5 clk=~clk;

    reg dma_desc_valid; wire dma_desc_ready;
    reg [31:0] dma_desc_src_addr; reg [11:0] dma_desc_dst_spad;
    reg [15:0] dma_desc_len_beats, dma_desc_stride_beats; reg dma_desc_buf_sel;
    wire mem_req_valid; wire [31:0] mem_req_addr; reg mem_req_ready;
    reg mem_rsp_valid; reg [127:0] mem_rsp_rdata;

    reg gemm_in_valid; wire gemm_in_ready; reg [11:0] gemm_weight_addr;
    reg signed [63:0] gemm_activations_int8; reg signed [15:0] gemm_scale_q8;
    reg gemm_acc_clear, gemm_acc_add; wire signed [31:0] gemm_acc_out; wire gemm_out_valid;

    reg pt_we; reg [7:0] pt_idx; reg [31:0] pt_phys_base;
    reg kv_req_valid; reg [7:0] kv_req_head; reg [15:0] kv_req_token;
    reg kv_req_is_v, kv_req_kv_int8; reg [31:0] kv_k_base, kv_v_base;
    wire kv_out_valid; wire [31:0] kv_out_addr; wire [15:0] kv_out_bytes;

    reg attn_start; reg [15:0] attn_ctx_len; reg signed [15:0] attn_scale_q8;
    reg attn_in_valid; reg signed [15:0] attn_q_i, attn_k_i; reg attn_last_dim, attn_last_tok;
    wire attn_score_valid; wire signed [31:0] attn_score_out; wire attn_done;
    reg seen_done; always @(posedge clk) if (reset) seen_done<=0; else if (attn_done) seen_done<=1;

    wire dma_done_pulse;
    wire [31:0] dma_bytes_moved, dma_stall_cycles, dma_total_cycles;

    decode_kv_top #(.HEAD_DIM(8)) dut (
        .clk(clk), .reset(reset),
        .dma_desc_valid(dma_desc_valid), .dma_desc_ready(dma_desc_ready),
        .dma_desc_src_addr(dma_desc_src_addr), .dma_desc_dst_spad(dma_desc_dst_spad),
        .dma_desc_len_beats(dma_desc_len_beats), .dma_desc_stride_beats(dma_desc_stride_beats), .dma_desc_buf_sel(dma_desc_buf_sel),
        .mem_req_valid(mem_req_valid), .mem_req_addr(mem_req_addr), .mem_req_ready(mem_req_ready),
        .mem_rsp_valid(mem_rsp_valid), .mem_rsp_rdata(mem_rsp_rdata),
        .gemm_in_valid(gemm_in_valid), .gemm_in_ready(gemm_in_ready), .gemm_weight_addr(gemm_weight_addr),
        .gemm_activations_int8(gemm_activations_int8), .gemm_scale_q8(gemm_scale_q8),
        .gemm_acc_clear(gemm_acc_clear), .gemm_acc_add(gemm_acc_add), .gemm_acc_out(gemm_acc_out), .gemm_out_valid(gemm_out_valid),
        .pt_we(pt_we), .pt_idx(pt_idx), .pt_phys_base(pt_phys_base),
        .kv_req_valid(kv_req_valid), .kv_req_head(kv_req_head), .kv_req_token(kv_req_token),
        .kv_req_is_v(kv_req_is_v), .kv_req_kv_int8(kv_req_kv_int8), .kv_k_base(kv_k_base), .kv_v_base(kv_v_base),
        .kv_out_valid(kv_out_valid), .kv_out_addr(kv_out_addr), .kv_out_bytes(kv_out_bytes),
        .attn_start(attn_start), .attn_ctx_len(attn_ctx_len), .attn_scale_q8(attn_scale_q8),
        .attn_in_valid(attn_in_valid), .attn_q_i(attn_q_i), .attn_k_i(attn_k_i), .attn_last_dim(attn_last_dim), .attn_last_tok(attn_last_tok),
        .attn_score_valid(attn_score_valid), .attn_score_out(attn_score_out), .attn_done(attn_done),
        .dma_done_pulse(dma_done_pulse), .dma_bytes_moved(dma_bytes_moved), .dma_stall_cycles(dma_stall_cycles), .dma_total_cycles(dma_total_cycles)
    );

    reg [127:0] mem [0:255];
    reg [31:0] pipe_addr [0:7]; reg pipe_valid [0:7];
    integer i;
    integer j;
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
        for (i=0;i<256;i=i+1) mem[i] = {96'h0, 32'h11111111};
        dma_desc_valid=0; dma_desc_src_addr=0; dma_desc_dst_spad=0; dma_desc_len_beats=0; dma_desc_stride_beats=1; dma_desc_buf_sel=0;
        gemm_in_valid=0; gemm_weight_addr=0; gemm_activations_int8={8{8'sd1}}; gemm_scale_q8=16'sd256; gemm_acc_clear=0; gemm_acc_add=0;
        pt_we=0; pt_idx=0; pt_phys_base=0; kv_req_valid=0; kv_req_head=0; kv_req_token=0; kv_req_is_v=0; kv_req_kv_int8=0; kv_k_base=0; kv_v_base=0;
        attn_start=0; attn_ctx_len=0; attn_scale_q8=16'sd256; attn_in_valid=0; attn_q_i=0; attn_k_i=0; attn_last_dim=0; attn_last_tok=0;
        #20 reset=0;

        // DMA + GEMM
        @(negedge clk); dma_desc_valid=1; dma_desc_len_beats=8;
        @(negedge clk); dma_desc_valid=0;
        wait(dma_done_pulse);
        $display("DMA bytes=%0d total=%0d stall=%0d", dma_bytes_moved, dma_total_cycles, dma_stall_cycles);
        @(negedge clk); gemm_in_valid=1; gemm_weight_addr=0; gemm_acc_clear=1; gemm_acc_add=0;
        @(negedge clk); gemm_weight_addr=1; gemm_acc_clear=0; gemm_acc_add=1;
        @(negedge clk); gemm_weight_addr=2; gemm_acc_clear=0; gemm_acc_add=1;
        @(negedge clk); gemm_weight_addr=3; gemm_acc_clear=0; gemm_acc_add=1;
        @(negedge clk); gemm_in_valid=0;
        repeat(2) @(posedge clk);
        $display("GEMM acc=%0d (expect 32)", gemm_acc_out);

        // KV pager: program page 0 -> phys 0x1000, token 2 head 0 INT8 K
        @(negedge clk); pt_we=1; pt_idx=0; pt_phys_base=32'h1000;
        @(negedge clk); pt_we=0; kv_req_valid=1; kv_req_head=0; kv_req_token=2; kv_req_is_v=0; kv_req_kv_int8=1; kv_k_base=32'h0000; kv_v_base=32'h8000;
        @(negedge clk); kv_req_valid=0;
        @(posedge clk); #1;
        $display("KV addr=%h bytes=%0d (expect 1010, 8)", kv_out_addr, kv_out_bytes);

        // Attention: 2 tokens, head_dim=8, q=1s, k=1s => dot=8 per token, scale 256>>8 => 8
        @(negedge clk); attn_start=1; attn_ctx_len=2; attn_scale_q8=16'sd256;
        @(negedge clk); attn_start=0;
        // token 0, 8 dims
        for (j=0;j<8;j=j+1) begin @(negedge clk); attn_in_valid=1; attn_q_i=1; attn_k_i=1; attn_last_dim=(j==7); attn_last_tok=0; end
        // token 1
        for (j=0;j<8;j=j+1) begin @(negedge clk); attn_in_valid=1; attn_q_i=1; attn_k_i=1; attn_last_dim=(j==7); attn_last_tok=(j==7); end
        @(negedge clk); attn_in_valid=0; attn_last_dim=0; attn_last_tok=0;
        repeat(4) @(posedge clk);
        $display("ATTN seen_done=%0d score=%0d (expect 1, 8)", seen_done, attn_score_out);

        if (dma_bytes_moved==128) $display("PASS DMA");
        else $display("FAIL DMA");
        if (gemm_acc_out==32) $display("PASS GEMM");
        else $display("FAIL GEMM");
        if (kv_out_addr==32'h00001010 && kv_out_bytes==8) $display("PASS KV");
        else $display("FAIL KV");
        if (attn_score_out==8 && seen_done) $display("PASS ATTN");
        else $display("FAIL ATTN");
        $finish;
    end
endmodule
