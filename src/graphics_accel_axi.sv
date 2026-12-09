`default_nettype none
`timescale 1ns/1ns

// GRAPHICS_ACCEL_AXI — Minimal AXI4-Lite MMIO wrapper for rasterizer+framebuffer.
// v0.2: single flat-color triangle draw; framebuffer lives in SHARED MEMORY.
// Pixels are streamed out an AXI4-Lite master at FB_BASE + y*FB_STRIDE + x*4, so
// a CPU can read back the render with no copy. An internal framebuffer model is
// still instantiated for scan-out visibility.
//
// Register map (byte offsets):
// 0x00 ID        RO
// 0x04 VERSION   RO
// 0x08 CAPS0     RO
// 0x0C CAPS1     RO
// 0x10 CTRL      RW  [0]=START (W1P), [1]=SOFT_RESET (W1P)
// 0x14 STATUS    RO  [0]=BUSY, [1]=DONE, [2]=ERR, [3]=IRQ_PENDING
// 0x18 IRQ_ENABLE RW
// 0x1C IRQ_STATUS RW1C
// 0x20 FB_BASE   RW  framebuffer base in shared memory (byte address)
// 0x24 FB_STRIDE  RW
// 0x28 FB_CFG    RW  [15:0]=width, [31:16]=height
// 0x2C PIXEL_COUNT RO
// 0x30 V0_X      RW  signed 16.16
// 0x34 V0_Y      RW
// 0x38 V1_X      RW
// 0x3C V1_Y      RW
// 0x40 V2_X      RW
// 0x44 V2_Y      RW
// 0x48 COLOR     RW  RGBA8888
// 0x4C CMD       WO  [0]=START
module graphics_accel_axi #(
    parameter SCREEN_W    = 640,
    parameter SCREEN_H    = 480,
    parameter ADDR_WIDTH  = 32,
    parameter DATA_WIDTH  = 32
) (
    input  wire                     clk,
    input  wire                     reset, // active-high

    // AXI4-Lite write address channel
    input  wire [ADDR_WIDTH-1:0]    s_axil_awaddr,
    input  wire                     s_axil_awvalid,
    output reg                      s_axil_awready,

    // AXI4-Lite write data channel
    input  wire [DATA_WIDTH-1:0]    s_axil_wdata,
    input  wire [(DATA_WIDTH/8)-1:0] s_axil_wstrb,
    input  wire                     s_axil_wvalid,
    output reg                      s_axil_wready,

    // AXI4-Lite write response channel
    output reg  [1:0]               s_axil_bresp,
    output reg                      s_axil_bvalid,
    input  wire                     s_axil_bready,

    // AXI4-Lite read address channel
    input  wire [ADDR_WIDTH-1:0]    s_axil_araddr,
    input  wire                     s_axil_arvalid,
    output reg                      s_axil_arready,

    // AXI4-Lite read data channel
    output reg  [DATA_WIDTH-1:0]    s_axil_rdata,
    output reg  [1:0]               s_axil_rresp,
    output reg                      s_axil_rvalid,
    input  wire                     s_axil_rready,

    // Interrupt
    output wire                     irq,

    // Optional debug/scanout visibility
    output wire                     frame_done,
    output wire [18:0]              pixels_written,

    // ---- AXI4-Lite master: framebuffer writes to shared memory ----
    // Rasterized pixels are deposited at FB_BASE + y*FB_STRIDE + x*4, so the CPU
    // can read the same buffer without a copy. Previously FB_BASE was
    // informational and pixels existed only in the internal model below.
    output reg  [ADDR_WIDTH-1:0]    m_axil_awaddr,
    output reg                      m_axil_awvalid,
    input  wire                     m_axil_awready,

    output reg  [31:0]              m_axil_wdata,
    output reg  [3:0]               m_axil_wstrb,
    output reg                      m_axil_wvalid,
    input  wire                     m_axil_wready,

    output reg                      m_axil_bready,
    input  wire                     m_axil_bvalid,
    input  wire [1:0]               m_axil_bresp   // slave status, latched into FB_FAULT
);
    localparam [31:0] REG_ID          = 32'h5447_5055; // "TGPU"
    localparam [31:0] REG_VERSION    = 32'h0000_0002;  // v2: framebuffer in shared memory
    localparam [31:0] REG_CAPS0      = 32'h0000_0101; // bit0=rasterizer, bit8=framebuffer
    localparam [31:0] REG_CAPS1      = {16'(SCREEN_H[15:0]), 16'(SCREEN_W[15:0])};

    localparam [7:0] A_ID         = 8'h00;
    localparam [7:0] A_VERSION    = 8'h04;
    localparam [7:0] A_CAPS0      = 8'h08;
    localparam [7:0] A_CAPS1      = 8'h0C;
    localparam [7:0] A_CTRL       = 8'h10;
    localparam [7:0] A_STATUS     = 8'h14;
    localparam [7:0] A_IRQ_EN     = 8'h18;
    localparam [7:0] A_IRQ_ST     = 8'h1C;
    localparam [7:0] A_FB_BASE    = 8'h20;
    localparam [7:0] A_FB_STRIDE  = 8'h24;
    localparam [7:0] A_FB_CFG     = 8'h28;
    localparam [7:0] A_PIX_COUNT  = 8'h2C;
    localparam [7:0] A_V0_X       = 8'h30;
    localparam [7:0] A_V0_Y       = 8'h34;
    localparam [7:0] A_V1_X       = 8'h38;
    localparam [7:0] A_V1_Y       = 8'h3C;
    localparam [7:0] A_V2_X       = 8'h40;
    localparam [7:0] A_V2_Y       = 8'h44;
    localparam [7:0] A_COLOR      = 8'h48;
    localparam [7:0] A_CMD        = 8'h4C;
    localparam [7:0] A_FB_WRITES  = 8'h50;  // RO: 32-bit writes committed to DRAM
    localparam [7:0] A_FB_DROPPED = 8'h54;  // RO: fragments outside FB_CFG bounds
    localparam [7:0] A_FB_FAULT   = 8'h58;  // RO: [0] bresp error, [1] writer busy

    // Registers
    reg [31:0] ctrl_reg;
    reg [31:0] irq_en_reg;
    reg [31:0] irq_st_reg;
    reg [31:0] fb_base_reg;
    reg [31:0] fb_stride_reg;
    reg [31:0] fb_cfg_reg;
    reg signed [31:0] v0_x_reg, v0_y_reg, v1_x_reg, v1_y_reg, v2_x_reg, v2_y_reg;
    reg [31:0] color_reg;

    reg busy_reg;
    reg done_reg;
    reg err_reg;

    // AXI write state
    reg [ADDR_WIDTH-1:0] awaddr_latched;
    reg aw_have;
    reg w_have;
    reg [31:0] wdata_latched;
    reg [3:0]  wstrb_latched;

    // AXI read state
    reg [ADDR_WIDTH-1:0] araddr_latched;

    // Rasterizer/framebuffer signals
    reg         tri_valid;
    wire        tri_ready;
    wire        frag_valid;
    wire [15:0] frag_x, frag_y;
    wire signed [31:0] frag_w0, frag_w1, frag_w2;
    wire        frag_ready;

    wire        pixel_write_ready;
    wire        scan_read_ready_unused;
    wire [31:0] scan_read_data_unused;

    reg start_pulse;
    reg soft_reset_pulse;
    reg job_active;

    assign irq = |(irq_st_reg & irq_en_reg);

    rasterizer #(
        .SCREEN_W(SCREEN_W),
        .SCREEN_H(SCREEN_H),
        .COORD_BITS(32)
    ) u_rasterizer (
        .clk(clk),
        .reset(reset | soft_reset_pulse),
        .enable(1'b1),
        .tri_valid(tri_valid),
        .v0_x(v0_x_reg), .v0_y(v0_y_reg),
        .v1_x(v1_x_reg), .v1_y(v1_y_reg),
        .v2_x(v2_x_reg), .v2_y(v2_y_reg),
        .tri_ready(tri_ready),
        .frag_valid(frag_valid),
        .frag_x(frag_x),
        .frag_y(frag_y),
        .frag_w0(frag_w0),
        .frag_w1(frag_w1),
        .frag_w2(frag_w2),
        .frag_ready(frag_ready)
    );

    framebuffer_if #(
        .SCREEN_W(SCREEN_W),
        .SCREEN_H(SCREEN_H),
        .PIXEL_BITS(32),
        .ADDR_BITS(19)
    ) u_framebuffer (
        .clk(clk),
        .reset(reset | soft_reset_pulse),
        .pixel_write_valid(frag_valid),
        .pixel_x(frag_x),
        .pixel_y(frag_y),
        .pixel_data(color_reg),
        .pixel_write_ready(pixel_write_ready),
        .scan_read_valid(1'b0),
        .scan_read_address(19'b0),
        .scan_read_data(scan_read_data_unused),
        .scan_read_ready(scan_read_ready_unused),
        .hsync(),
        .vsync(),
        .frame_done(frame_done),
        .pixels_written(pixels_written)
    );

    // ---- Shared-memory framebuffer write path ----
    // Fragments are queued and drained as AXI4-Lite writes at
    // FB_BASE + y*FB_STRIDE + x*4, so the CPU reads the same DRAM the GPU writes.
    // One write is outstanding at a time; the FIFO decouples that from the
    // rasterizer's rate. Soft reset flushes it so an aborted job cannot leak
    // stale pixels into the next frame.
    localparam PF_DEPTH = 16;

    wire clr = reset | soft_reset_pulse;

    reg  [31:0] pf_addr [0:PF_DEPTH-1];
    reg  [31:0] pf_data [0:PF_DEPTH-1];
    reg  [3:0]  pf_wp, pf_rp;
    reg  [4:0]  pf_cnt;
    reg  [31:0] fb_writes;
    reg  [31:0] fb_dropped;
    reg         bresp_err;

    wire [15:0] fb_w   = fb_cfg_reg[15:0];
    wire [15:0] fb_h   = fb_cfg_reg[31:16];
    wire        pf_full  = (pf_cnt >= PF_DEPTH[4:0] - 5'd1);
    wire        pf_empty = (pf_cnt == 5'd0);
    wire        frag_fire = frag_valid && frag_ready;
    wire        in_bounds = (frag_x < fb_w) && (frag_y < fb_h);
    wire [31:0] pix_addr  = fb_base_reg + (frag_y * fb_stride_reg) + {frag_x, 2'b00};
    wire        push = frag_fire && in_bounds;

    assign frag_ready = pixel_write_ready && !pf_full;

    localparam [1:0] WM_IDLE = 2'd0, WM_ISSUE = 2'd1, WM_RESP = 2'd2;
    reg [1:0] wstate;
    reg       aw_done, w_done;
    wire      pop = (wstate == WM_RESP) && m_axil_bvalid && m_axil_bready;

    always @(posedge clk) begin
        if (clr) begin
            pf_wp <= 4'd0; pf_rp <= 4'd0; pf_cnt <= 5'd0;
            fb_writes <= 32'd0; fb_dropped <= 32'd0; bresp_err <= 1'b0;
            wstate <= WM_IDLE; aw_done <= 1'b0; w_done <= 1'b0;
            m_axil_awvalid <= 1'b0; m_axil_awaddr <= 32'd0;
            m_axil_wvalid  <= 1'b0; m_axil_wdata  <= 32'd0; m_axil_wstrb <= 4'hF;
            m_axil_bready  <= 1'b0;
        end else begin
            // Single combined update: push and pop can happen in the same cycle.
            pf_cnt <= pf_cnt + (push ? 5'd1 : 5'd0) - (pop ? 5'd1 : 5'd0);
            if (push) begin
                pf_addr[pf_wp] <= pix_addr;
                pf_data[pf_wp] <= color_reg;
                pf_wp <= pf_wp + 4'd1;
            end
            if (frag_fire && !in_bounds) fb_dropped <= fb_dropped + 32'd1;
            if (pop) begin
                pf_rp     <= pf_rp + 4'd1;
                fb_writes <= fb_writes + 32'd1;
                if (m_axil_bresp != 2'b00) bresp_err <= 1'b1;
            end

            case (wstate)
            WM_IDLE: if (!pf_empty) begin
                aw_done <= 1'b0; w_done <= 1'b0;
                m_axil_awaddr  <= pf_addr[pf_rp];
                m_axil_wdata   <= pf_data[pf_rp];
                m_axil_wstrb   <= 4'hF;
                m_axil_awvalid <= 1'b1;
                m_axil_wvalid  <= 1'b1;
                wstate         <= WM_ISSUE;
            end
            WM_ISSUE: begin
                if (m_axil_awready) begin m_axil_awvalid <= 1'b0; aw_done <= 1'b1; end
                if (m_axil_wready)  begin m_axil_wvalid  <= 1'b0; w_done  <= 1'b1; end
                if ((aw_done || m_axil_awready) && (w_done || m_axil_wready)) begin
                    wstate        <= WM_RESP;
                    m_axil_bready <= 1'b1;
                end
            end
            WM_RESP: if (m_axil_bvalid) begin
                m_axil_bready <= 1'b0;
                wstate        <= WM_IDLE;
            end
            endcase
        end
    end

    wire [31:0] fault_reg = {30'b0, (wstate != WM_IDLE), bresp_err};

    wire [7:0] write_addr = awaddr_latched[7:0];
    wire [7:0] read_addr  = araddr_latched[7:0];

    wire [31:0] status_reg = {28'b0, |(irq_st_reg & irq_en_reg), err_reg, done_reg, busy_reg};

    // AXI-Lite slave
    always @(posedge clk) begin
        if (reset) begin
            s_axil_awready <= 1'b0;
            s_axil_wready  <= 1'b0;
            s_axil_bvalid  <= 1'b0;
            s_axil_bresp   <= 2'b00;
            s_axil_arready <= 1'b0;
            s_axil_rvalid  <= 1'b0;
            s_axil_rresp   <= 2'b00;
            s_axil_rdata   <= 32'b0;
            awaddr_latched <= {ADDR_WIDTH{1'b0}};
            araddr_latched <= {ADDR_WIDTH{1'b0}};
            wdata_latched  <= 32'b0;
            wstrb_latched  <= 4'b0;
            aw_have        <= 1'b0;
            w_have         <= 1'b0;

            ctrl_reg      <= 32'b0;
            irq_en_reg    <= 32'b0;
            irq_st_reg    <= 32'b0;
            fb_base_reg   <= 32'b0;
            fb_stride_reg <= SCREEN_W * 4;
            fb_cfg_reg    <= {16'(SCREEN_H[15:0]), 16'(SCREEN_W[15:0])};
            v0_x_reg <= 0; v0_y_reg <= 0;
            v1_x_reg <= 0; v1_y_reg <= 0;
            v2_x_reg <= 0; v2_y_reg <= 0;
            color_reg <= 32'hFFFF_FFFF;

            busy_reg <= 1'b0;
            done_reg <= 1'b0;
            err_reg  <= 1'b0;
            tri_valid <= 1'b0;
            start_pulse <= 1'b0;
            soft_reset_pulse <= 1'b0;
            job_active <= 1'b0;
        end else begin
            start_pulse <= 1'b0;
            soft_reset_pulse <= 1'b0;
            tri_valid <= 1'b0;

            // Write address handshake
            if (!s_axil_awready && s_axil_awvalid && !aw_have) begin
                s_axil_awready <= 1'b1;
                awaddr_latched <= s_axil_awaddr;
                aw_have <= 1'b1;
            end else begin
                s_axil_awready <= 1'b0;
            end

            // Write data handshake
            if (!s_axil_wready && s_axil_wvalid && !w_have) begin
                s_axil_wready <= 1'b1;
                wdata_latched <= s_axil_wdata;
                wstrb_latched <= s_axil_wstrb;
                w_have <= 1'b1;
            end else begin
                s_axil_wready <= 1'b0;
            end

            // Write commit
            if (aw_have && w_have && !s_axil_bvalid) begin
                s_axil_bvalid <= 1'b1;
                s_axil_bresp  <= 2'b00;
                aw_have <= 1'b0;
                w_have  <= 1'b0;

                case (write_addr)
                    A_CTRL: begin
                        if (wstrb_latched[0]) begin
                            if (wdata_latched[0]) start_pulse <= 1'b1;
                            if (wdata_latched[1]) soft_reset_pulse <= 1'b1;
                        end
                    end
                    A_IRQ_EN: if (wstrb_latched != 0) irq_en_reg <= wdata_latched;
                    A_IRQ_ST: if (wstrb_latched != 0) irq_st_reg <= irq_st_reg & ~wdata_latched; // W1C
                    A_FB_BASE: if (wstrb_latched != 0) fb_base_reg <= wdata_latched;
                    A_FB_STRIDE: if (wstrb_latched != 0) fb_stride_reg <= wdata_latched;
                    A_FB_CFG: if (wstrb_latched != 0) fb_cfg_reg <= wdata_latched;
                    A_V0_X: if (wstrb_latched != 0) v0_x_reg <= $signed(wdata_latched);
                    A_V0_Y: if (wstrb_latched != 0) v0_y_reg <= $signed(wdata_latched);
                    A_V1_X: if (wstrb_latched != 0) v1_x_reg <= $signed(wdata_latched);
                    A_V1_Y: if (wstrb_latched != 0) v1_y_reg <= $signed(wdata_latched);
                    A_V2_X: if (wstrb_latched != 0) v2_x_reg <= $signed(wdata_latched);
                    A_V2_Y: if (wstrb_latched != 0) v2_y_reg <= $signed(wdata_latched);
                    A_COLOR: if (wstrb_latched != 0) color_reg <= wdata_latched;
                    A_CMD: if (wstrb_latched[0] && wdata_latched[0]) start_pulse <= 1'b1;
                    default: begin end
                endcase
            end

            if (s_axil_bvalid && s_axil_bready) begin
                s_axil_bvalid <= 1'b0;
            end

            // Read address handshake
            if (!s_axil_arready && s_axil_arvalid && !s_axil_rvalid) begin
                s_axil_arready <= 1'b1;
                araddr_latched <= s_axil_araddr;
            end else begin
                s_axil_arready <= 1'b0;
            end

            // Read response
            if (s_axil_arready && s_axil_arvalid && !s_axil_rvalid) begin
                s_axil_rvalid <= 1'b1;
                s_axil_rresp  <= 2'b00;
                case (s_axil_araddr[7:0])
                    A_ID:        s_axil_rdata <= REG_ID;
                    A_VERSION:   s_axil_rdata <= REG_VERSION;
                    A_CAPS0:     s_axil_rdata <= REG_CAPS0;
                    A_CAPS1:     s_axil_rdata <= REG_CAPS1;
                    A_CTRL:      s_axil_rdata <= 32'b0;
                    A_STATUS:    s_axil_rdata <= status_reg;
                    A_IRQ_EN:    s_axil_rdata <= irq_en_reg;
                    A_IRQ_ST:    s_axil_rdata <= irq_st_reg;
                    A_FB_BASE:   s_axil_rdata <= fb_base_reg;
                    A_FB_STRIDE: s_axil_rdata <= fb_stride_reg;
                    A_FB_CFG:    s_axil_rdata <= fb_cfg_reg;
                    A_PIX_COUNT: s_axil_rdata <= {13'b0, pixels_written};
                    A_V0_X:      s_axil_rdata <= v0_x_reg;
                    A_V0_Y:      s_axil_rdata <= v0_y_reg;
                    A_V1_X:      s_axil_rdata <= v1_x_reg;
                    A_V1_Y:      s_axil_rdata <= v1_y_reg;
                    A_V2_X:      s_axil_rdata <= v2_x_reg;
                    A_V2_Y:      s_axil_rdata <= v2_y_reg;
                    A_COLOR:     s_axil_rdata <= color_reg;
                    A_FB_WRITES: s_axil_rdata <= fb_writes;
                    A_FB_DROPPED:s_axil_rdata <= fb_dropped;
                    A_FB_FAULT:  s_axil_rdata <= fault_reg;
                    default:     s_axil_rdata <= 32'b0;
                endcase
            end

            if (s_axil_rvalid && s_axil_rready) begin
                s_axil_rvalid <= 1'b0;
            end

            // Job control
            if (soft_reset_pulse) begin
                busy_reg <= 1'b0;
                done_reg <= 1'b0;
                err_reg  <= 1'b0;
                job_active <= 1'b0;
                tri_valid <= 1'b0;
            end else begin
                if (start_pulse && !busy_reg) begin
                    if (tri_ready) begin
                        tri_valid <= 1'b1;
                        busy_reg <= 1'b1;
                        done_reg <= 1'b0;
                        err_reg  <= 1'b0;
                        job_active <= 1'b1;
                    end else begin
                        err_reg <= 1'b1;
                        irq_st_reg[1] <= 1'b1;
                    end
                end

                // Completion: rasterizer idle AND every queued pixel has been
                // committed to shared memory. Without the drain term, DONE could
                // signal while fragments sat in the FIFO and the CPU would read a
                // partially drawn framebuffer.
                if (job_active && busy_reg && tri_ready && !tri_valid &&
                    pf_empty && (wstate == WM_IDLE)) begin
                    busy_reg <= 1'b0;
                    done_reg <= 1'b1;
                    job_active <= 1'b0;
                    irq_st_reg[0] <= 1'b1; // DONE_IRQ
                end
            end
        end
    end
endmodule
