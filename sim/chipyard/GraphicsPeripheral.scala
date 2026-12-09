package chipyard.example

import chisel3._
import chisel3.util._
import chisel3.experimental.IntParam
import freechips.rocketchip.amba.axi4._
import freechips.rocketchip.devices.tilelink._
import freechips.rocketchip.diplomacy._
import freechips.rocketchip.interrupts.{IntSourceNode, IntSourcePortSimple}
import freechips.rocketchip.prci._
import freechips.rocketchip.regmapper._
import freechips.rocketchip.subsystem.{BaseSubsystem, PBUS, SBUS}
import freechips.rocketchip.tilelink._
import freechips.rocketchip.util._
import org.chipsalliance.cde.config.{Config, Field, Parameters}

// Chipyard integration of tiny-gpu's graphics_accel_axi, so that rasterized
// pixels travel the CPU's real memory path (L1 -> L2 -> DRAM) instead of a
// Python dictionary. That is what makes this a coherency experiment rather than
// an addressing test.
//
// Structure follows DecodeKvPeripheral: a ClockSinkDomain with a TLRegisterNode
// for control on PBUS and a TL client on the memory-reaching bus for pixels.
//
// The accelerator speaks AXI4-Lite on both sides, so the wrapper provides:
//   control  : register-serialized AXI4-Lite master (CPU writes AW/W/GO, polls B)
//   pixels   : AXI4-Lite slave -> TL PutFullData (one write in flight)

case class GraphicsParams(
  address: BigInt = 0x8000,
  screenW: Int = 64,
  screenH: Int = 64
)

case object GraphicsKey extends Field[Option[GraphicsParams]](None)

class GraphicsTopIO extends Bundle {
  val busy = Output(Bool())
  val frameDone = Output(Bool())
}

trait HasGraphicsTopIO { def io: GraphicsTopIO }

class GraphicsBlackBox extends BlackBox(Map(
  "SCREEN_W" -> IntParam(64),
  "SCREEN_H" -> IntParam(64),
  "ADDR_WIDTH" -> IntParam(32),
  "DATA_WIDTH" -> IntParam(32)
)) with HasBlackBoxPath {
  override def desiredName = "graphics_accel_axi"
  val io = IO(new Bundle {
    val clk = Input(Clock())
    val reset = Input(Bool())

    // control slave
    val s_axil_awaddr = Input(UInt(32.W))
    val s_axil_awvalid = Input(Bool())
    val s_axil_awready = Output(Bool())
    val s_axil_wdata = Input(UInt(32.W))
    val s_axil_wstrb = Input(UInt(4.W))
    val s_axil_wvalid = Input(Bool())
    val s_axil_wready = Output(Bool())
    val s_axil_bresp = Output(UInt(2.W))
    val s_axil_bvalid = Output(Bool())
    val s_axil_bready = Input(Bool())
    val s_axil_araddr = Input(UInt(32.W))
    val s_axil_arvalid = Input(Bool())
    val s_axil_arready = Output(Bool())
    val s_axil_rdata = Output(UInt(32.W))
    val s_axil_rresp = Output(UInt(2.W))
    val s_axil_rvalid = Output(Bool())
    val s_axil_rready = Input(Bool())

    // pixel master
    val m_axil_awaddr = Output(UInt(32.W))
    val m_axil_awvalid = Output(Bool())
    val m_axil_awready = Input(Bool())
    val m_axil_wdata = Output(UInt(32.W))
    val m_axil_wstrb = Output(UInt(4.W))
    val m_axil_wvalid = Output(Bool())
    val m_axil_wready = Input(Bool())
    val m_axil_bresp = Input(UInt(2.W))
    val m_axil_bvalid = Input(Bool())
    val m_axil_bready = Output(Bool())

    val irq = Output(Bool())
    val frame_done = Output(Bool())
    val pixels_written = Output(UInt(19.W))
  })

  val base = sys.props.get("tinygpu.rtl").getOrElse("/home/palontologist/Downloads/dev/tiny-gpu/src")
  addPath(s"$base/graphics_accel_axi.sv")
  addPath(s"$base/rasterizer.sv")
  addPath(s"$base/framebuffer_if.sv")
}

class GraphicsTL(params: GraphicsParams, beatBytes: Int)(implicit p: Parameters)
  extends ClockSinkDomain(ClockSinkParameters())(p) {
  val device = new SimpleDevice("graphics", Seq("tinygpu,graphics-accel"))
  val regNode = TLRegisterNode(Seq(AddressSet(params.address, 0xFFF)), device, "reg/control", beatBytes = beatBytes)

  // Pixel writes must reach memory, so this couples to SBUS, not PBUS.
  // Legacy RocketChip constraint (TLMasterParameters): supportsProbe must contain
  // every operation the client issues, or node construction throws a bare
  // "requirement failed" during elaboration.
  val memNode = TLClientNode(Seq(TLMasterPortParameters.v1(Seq(TLMasterParameters.v1(
    name = "graphics-pix",
    sourceId = IdRange(0, 1),
    supportsProbe = TransferSizes(1, 4),
    supportsPutFull = TransferSizes(1, 4)
  )))))

  // Interrupt line from the accelerator into the SoC PLIC interrupt bus.
  val intNode = IntSourceNode(IntSourcePortSimple(num = 1))

  override lazy val module = new GraphicsImpl
  class GraphicsImpl extends Impl with HasGraphicsTopIO {
    val io = IO(new GraphicsTopIO)
    val (tl, edge) = memNode.out(0)

    val impl = Module(new GraphicsBlackBox)
    impl.io.clk := clock
    impl.io.reset := reset.asBool

    // Level interrupt: asserted while the accelerator's IRQ_STATUS & IRQ_ENABLE.
    intNode.out.head._1.head := impl.io.irq

    withClockAndReset(clock, reset) {
      // ------------------------------------------------------------------
      // Control side: register-serialized AXI4-Lite master.
      //   0x00 CTRL  [0]=WR_GO [1]=RD_GO  (self-clearing)
      //   0x04 AWADDR, 0x08 WDATA, 0x0C WSTRB, 0x10 ARADDR
      //   0x14 STATUS [0]=wr_done [1]=rd_done [2]=wr_err [3]=rd_err
      //   0x18 RDATA, 0x1C ACCEL_ID (ro: 0x54475055), plus pass-through regs
      // ------------------------------------------------------------------
      val cAwaddr  = RegInit(0.U(32.W))
      val cWdata   = RegInit(0.U(32.W))
      val cWstrb   = RegInit(15.U(4.W))
      val cAraddr  = RegInit(0.U(32.W))
      val wrGo     = RegInit(false.B)
      val rdGo     = RegInit(false.B)
      val wrDone   = RegInit(false.B)
      val rdDone   = RegInit(false.B)
      val wrErr    = RegInit(false.B)
      val rdErr    = RegInit(false.B)
      val rData    = RegInit(0.U(32.W))

      // tie off accelerator control inputs we drive ourselves
      impl.io.s_axil_awaddr := cAwaddr
      impl.io.s_axil_wdata := cWdata
      impl.io.s_axil_wstrb := cWstrb
      impl.io.s_axil_araddr := cAraddr
      impl.io.s_axil_bready := true.B
      impl.io.s_axil_rready := true.B
      impl.io.s_axil_awvalid := false.B
      impl.io.s_axil_wvalid := false.B
      impl.io.s_axil_arvalid := false.B

      val CS = RegInit(0.U(2.W))  // 0 idle, 1 write, 2 read
      val cBusy = RegInit(false.B)

      when(wrGo && !cBusy) {
        cBusy := true.B
        wrGo := false.B
        wrDone := false.B
        wrErr := false.B
        CS := 1.U
      }.elsewhen(rdGo && !cBusy) {
        cBusy := true.B
        rdGo := false.B
        rdDone := false.B
        rdErr := false.B
        CS := 2.U
      }

      // Write: assert AW and W together until both accepted.
      val awLatched = RegInit(false.B)
      val wLatched = RegInit(false.B)
      val arSent = RegInit(false.B)
      when(CS === 1.U) {
        impl.io.s_axil_awvalid := !awLatched
        impl.io.s_axil_wvalid := !wLatched
        when(impl.io.s_axil_awready && impl.io.s_axil_awvalid) { awLatched := true.B }
        when(impl.io.s_axil_wready && impl.io.s_axil_wvalid) { wLatched := true.B }
        when(awLatched && wLatched) {
          when(impl.io.s_axil_bvalid) {
            wrDone := true.B
            wrErr := impl.io.s_axil_bresp =/= 0.U
            cBusy := false.B
            CS := 0.U
            awLatched := false.B
            wLatched := false.B
          }
        }
      }.elsewhen(CS === 2.U) {
        // arvalid must survive the cycle in which the block's *registered*
        // arready rises: dropping it combinationally on seeing arready means the
        // block samples ready without valid and never latches the read.
        impl.io.s_axil_arvalid := !arSent
        when(impl.io.s_axil_arready && !arSent) { arSent := true.B }
        when(impl.io.s_axil_rvalid) {
          rData := impl.io.s_axil_rdata
          rdDone := true.B
          rdErr := impl.io.s_axil_rresp =/= 0.U
          cBusy := false.B
          arSent := false.B
          CS := 0.U
        }
      }

      val status = Cat(0.U(28.W), rdErr, wrErr, rdDone, wrDone)
      val ctrlW = { (valid: Bool, data: UInt) =>
        when(valid) {
          when(data(0)) { wrGo := true.B }
          when(data(1)) { rdGo := true.B }
        }
        true.B
      }

      // Pixel-path state is declared before the register map because Scala forbids
      // forward references, and the debug fields below read these registers.
      val PS = RegInit(0.U(2.W))       // 0 latch, 1 issue A, 2 wait D, 3 hold B
      val pixBusy = RegInit(false.B)
      val reqAddr = RegInit(0.U(32.W))
      val reqData = RegInit(0.U(32.W))
      val reqStrb = RegInit(15.U(4.W))
      val bPend = RegInit(false.B)
      val bErr = RegInit(false.B)
      val cntPixReq = RegInit(0.U(32.W))   // AXI write requests taken from the block
      val cntTLA    = RegInit(0.U(32.W))   // PutFullData issued on TL
      val cntTLD    = RegInit(0.U(32.W))   // TL responses acknowledged
      val (putLegal, putBits) = edge.Put(
        0.U, impl.io.m_axil_awaddr, 2.U,
        data = impl.io.m_axil_wdata, mask = impl.io.m_axil_wstrb)
      val pixPutLegal = putLegal
      val reqBits = edge.Put(0.U, reqAddr, 2.U, data = reqData, mask = reqStrb)._2

      regNode.regmap(
        0x00 -> Seq(RegField.w(2, ctrlW)),
        0x04 -> Seq(RegField.w(32, cAwaddr)),
        0x08 -> Seq(RegField.w(32, cWdata)),
        0x0C -> Seq(RegField.w(4, cWstrb)),
        0x10 -> Seq(RegField.w(32, cAraddr)),
        0x14 -> Seq(RegField.r(32, status)),
        0x18 -> Seq(RegField.r(32, rData)),
        0x1C -> Seq(RegField.r(32, 0x54475055.U)),  // "TGPU" of the wrapped block
        0x20 -> Seq(RegField.r(32, impl.io.pixels_written.pad(32))),
        0x24 -> Seq(RegField.r(1, impl.io.irq)),
        // Pixel-path observability. If a draw never completes, these say whether
        // the accelerator's AXI requests were accepted, whether TL issued them,
        // and whether responses came back - the three places this can stall.
        0x28 -> Seq(RegField.r(32, Cat(0.U(26.W), pixPutLegal, pixBusy, PS))),
        0x2C -> Seq(RegField.r(32, cntPixReq)),
        0x30 -> Seq(RegField.r(32, cntTLA)),
        0x34 -> Seq(RegField.r(32, cntTLD))
      )

      // ------------------------------------------------------------------
      // Pixel side: accelerator's AXI4-Lite master -> one TL PutFullData.
      // ------------------------------------------------------------------
      impl.io.m_axil_awready := false.B
      impl.io.m_axil_wready := false.B
      impl.io.m_axil_bvalid := bPend
      impl.io.m_axil_bresp := Mux(bErr, 2.U, 0.U)
      tl.a.valid := false.B
      tl.a.bits := DontCare
      tl.d.ready := false.B

      val accept = !pixBusy && putLegal
      when(PS === 0.U) {
        when(impl.io.m_axil_awvalid && impl.io.m_axil_wvalid && accept) {
          impl.io.m_axil_awready := true.B
          impl.io.m_axil_wready := true.B
          cntPixReq := cntPixReq + 1.U
          reqAddr := impl.io.m_axil_awaddr
          reqData := impl.io.m_axil_wdata
          reqStrb := impl.io.m_axil_wstrb
          pixBusy := true.B
          PS := 1.U
        }
      }.elsewhen(PS === 1.U) {
        tl.a.valid := true.B
        tl.a.bits := reqBits
        when(tl.a.fire) {
          cntTLA := cntTLA + 1.U
          PS := 2.U
        }
      }.elsewhen(PS === 2.U) {
        tl.d.ready := true.B
        when(tl.d.fire) {
          cntTLD := cntTLD + 1.U
          bErr := tl.d.bits.denied || tl.d.bits.corrupt
          bPend := true.B
          PS := 3.U
        }
      }.otherwise {
        when(impl.io.m_axil_bready) {
          bPend := false.B
          pixBusy := false.B
          PS := 0.U
        }
      }

      io.busy := cBusy || pixBusy || impl.io.m_axil_bready
      io.frameDone := impl.io.frame_done
    }
  }
}

trait CanHavePeripheryGraphics { this: BaseSubsystem =>
  private val portName = "graphics"
  p(GraphicsKey).foreach { params =>
    val pbus = locateTLBusWrapper(PBUS)
    val sbus = locateTLBusWrapper(SBUS)
    val dev = LazyModule(new GraphicsTL(params, pbus.beatBytes)(p))
    dev.clockNode := pbus.fixedClockNode
    sbus.coupleFrom(s"port_named_${portName}_pix") { _ := dev.memNode }
    pbus.coupleTo(s"device_named_$portName") {
      dev.regNode := TLFragmenter(pbus.beatBytes, pbus.blockBytes) := _
    }
    ibus { ibus.fromAsync := dev.intNode }
  }
}

class WithGraphics(address: BigInt = 0x8000) extends Config((site, here, up) => {
  case GraphicsKey => Some(GraphicsParams(address = address))
})
