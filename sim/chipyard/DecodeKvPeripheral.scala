package chipyard.example

import chisel3._
import chisel3.util._
import chisel3.experimental.IntParam
import freechips.rocketchip.amba.axi4._
import freechips.rocketchip.prci._
import freechips.rocketchip.subsystem.{BaseSubsystem, PBUS, SBUS}
import org.chipsalliance.cde.config.{Parameters, Field, Config}
import freechips.rocketchip.diplomacy._
import freechips.rocketchip.regmapper.{HasRegMap, RegField}
import freechips.rocketchip.tilelink._
import freechips.rocketchip.util._

// MMIO scaffold for tiny-gpu decode_kv_top (DMA + GEMM + KV pager + attention).
// Bring-up scaffold: polling MMIO, simple DMA TL client.

case class DecodeKvParams(
  address: BigInt = 0x7000,
  useAXI4: Boolean = false
)

case object DecodeKvKey extends Field[Option[DecodeKvParams]](None)

class DecodeKvTopIO extends Bundle {
  val busy = Output(Bool())
}

trait HasDecodeKvTopIO { def io: DecodeKvTopIO }

class DecodeKvBlackBox extends BlackBox(Map(
  "ADDR_BITS" -> IntParam(32),
  "DATA_BITS" -> IntParam(128),
  "SPAD_ADDR_BITS" -> IntParam(12),
  "LANES" -> IntParam(8),
  "HEAD_DIM" -> IntParam(8)
)) with HasBlackBoxPath {
  override def desiredName = "decode_kv_top"
  val io = IO(new Bundle {
    val clk = Input(Clock())
    val reset = Input(Bool())

    val dma_desc_valid = Input(Bool())
    val dma_desc_ready = Output(Bool())
    val dma_desc_src_addr = Input(UInt(32.W))
    val dma_desc_dst_spad = Input(UInt(12.W))
    val dma_desc_len_beats = Input(UInt(16.W))
    val dma_desc_stride_beats = Input(UInt(16.W))
    val dma_desc_buf_sel = Input(Bool())
    val mem_req_valid = Output(Bool())
    val mem_req_addr = Output(UInt(32.W))
    val mem_req_ready = Input(Bool())
    val mem_rsp_valid = Input(Bool())
    val mem_rsp_rdata = Input(UInt(128.W))

    val gemm_in_valid = Input(Bool())
    val gemm_in_ready = Output(Bool())
    val gemm_weight_addr = Input(UInt(12.W))
    val gemm_activations_int8 = Input(UInt(64.W))
    val gemm_scale_q8 = Input(SInt(16.W))
    val gemm_acc_clear = Input(Bool())
    val gemm_acc_add = Input(Bool())
    val gemm_acc_out = Output(SInt(32.W))
    val gemm_out_valid = Output(Bool())

    val pt_we = Input(Bool())
    val pt_idx = Input(UInt(8.W))
    val pt_phys_base = Input(UInt(32.W))
    val kv_req_valid = Input(Bool())
    val kv_req_head = Input(UInt(8.W))
    val kv_req_token = Input(UInt(16.W))
    val kv_req_is_v = Input(Bool())
    val kv_req_kv_int8 = Input(Bool())
    val kv_k_base = Input(UInt(32.W))
    val kv_v_base = Input(UInt(32.W))
    val kv_out_valid = Output(Bool())
    val kv_out_addr = Output(UInt(32.W))
    val kv_out_bytes = Output(UInt(16.W))

    val attn_start = Input(Bool())
    val attn_ctx_len = Input(UInt(16.W))
    val attn_scale_q8 = Input(SInt(16.W))
    val attn_in_valid = Input(Bool())
    val attn_q_i = Input(SInt(16.W))
    val attn_k_i = Input(SInt(16.W))
    val attn_last_dim = Input(Bool())
    val attn_last_tok = Input(Bool())
    val attn_score_valid = Output(Bool())
    val attn_score_out = Output(SInt(32.W))
    val attn_done = Output(Bool())

    val dma_done_pulse = Output(Bool())
    val dma_bytes_moved = Output(UInt(32.W))
    val dma_stall_cycles = Output(UInt(32.W))
    val dma_total_cycles = Output(UInt(32.W))
  })

  // Adjust these absolute paths for your local checkout.
  val base = "/home/palontologist/Downloads/dev/tiny-gpu/src"
  addPath(s"$base/decode_kv_top.sv")
  addPath(s"$base/dma_engine.sv")
  addPath(s"$base/scratchpad.sv")
  addPath(s"$base/gemm_tile_int4.sv")
  addPath(s"$base/kv_pager.sv")
  addPath(s"$base/attention_decode.sv")
}

class DecodeKvTL(params: DecodeKvParams, beatBytes: Int)(implicit p: Parameters)
  extends ClockSinkDomain(ClockSinkParameters())(p) {
  val device = new SimpleDevice("decode-kv", Seq("tinygpu,decode-kv"))
  val regNode = TLRegisterNode(Seq(AddressSet(params.address, 0xFFF)), device, "reg/control", beatBytes=beatBytes)

  // Simple TL client for DMA loads. Issues one 16-byte Get per DMA mem_req and
  // assembles the returned TL beats into a single 128-bit rsp for decode_kv_top.
  val memNode = TLClientNode(Seq(TLMasterPortParameters.v1(Seq(TLMasterParameters.v1(
    name = "decode-kv-dma", sourceId = IdRange(0, 1)
  )))))

  override lazy val module = new DecodeKvImpl
  class DecodeKvImpl extends Impl with HasDecodeKvTopIO {
    val io = IO(new DecodeKvTopIO)
    val (tl, edge) = memNode.out(0)

    val impl = Module(new DecodeKvBlackBox)
    impl.io.clk := clock
    impl.io.reset := reset.asBool

    withClockAndReset(clock, reset) {
    // ---- MMIO regs ----
    val dma_src         = RegInit(0.U(32.W))
    val dma_dst         = RegInit(0.U(12.W))
    val dma_len         = RegInit(0.U(16.W))
    val dma_stride      = RegInit(1.U(16.W))
    val dma_buf_sel     = RegInit(false.B)
    val dma_start_req   = RegInit(false.B)
    val dma_busy        = RegInit(false.B)
    val dma_done        = RegInit(false.B)

    val gemm_weight_addr= RegInit(0.U(12.W))
    val gemm_act_lo     = RegInit(0.U(32.W))
    val gemm_act_hi     = RegInit(0.U(32.W))
    val gemm_scale      = RegInit(0.S(16.W))
    val gemm_in_valid   = RegInit(false.B)
    val gemm_acc_clear  = RegInit(false.B)
    val gemm_acc_add    = RegInit(false.B)

    val pt_idx          = RegInit(0.U(8.W))
    val pt_phys_base    = RegInit(0.U(32.W))
    val pt_we_pulse     = WireDefault(false.B)

    val kv_req_valid    = RegInit(false.B)
    val kv_req_head     = RegInit(0.U(8.W))
    val kv_req_token    = RegInit(0.U(16.W))
    val kv_req_is_v     = RegInit(false.B)
    val kv_req_kv_int8  = RegInit(false.B)
    val kv_k_base       = RegInit(0.U(32.W))
    val kv_v_base       = RegInit(0.U(32.W))

    val attn_start      = RegInit(false.B)
    val attn_ctx_len    = RegInit(0.U(16.W))
    val attn_scale      = RegInit(0.S(16.W))
    val attn_in_valid   = RegInit(false.B)
    val attn_q_i        = RegInit(0.S(16.W))
    val attn_k_i        = RegInit(0.S(16.W))
    val attn_last_dim   = RegInit(false.B)
    val attn_last_tok   = RegInit(false.B)

    // ---- defaults / wiring ----
    impl.io.dma_desc_valid := dma_start_req
    impl.io.dma_desc_src_addr := dma_src
    impl.io.dma_desc_dst_spad := dma_dst
    impl.io.dma_desc_len_beats := dma_len
    impl.io.dma_desc_stride_beats := dma_stride
    impl.io.dma_desc_buf_sel := dma_buf_sel

    when (dma_start_req && impl.io.dma_desc_ready) { dma_start_req := false.B; dma_busy := true.B; dma_done := false.B }
    when (impl.io.dma_done_pulse) { dma_busy := false.B; dma_done := true.B }

    impl.io.gemm_in_valid := gemm_in_valid
    impl.io.gemm_weight_addr := gemm_weight_addr
    impl.io.gemm_activations_int8 := Cat(gemm_act_hi, gemm_act_lo)
    impl.io.gemm_scale_q8 := gemm_scale
    impl.io.gemm_acc_clear := gemm_acc_clear
    impl.io.gemm_acc_add := gemm_acc_add

    impl.io.pt_we := pt_we_pulse
    impl.io.pt_idx := pt_idx
    impl.io.pt_phys_base := pt_phys_base
    impl.io.kv_req_valid := kv_req_valid
    impl.io.kv_req_head := kv_req_head
    impl.io.kv_req_token := kv_req_token
    impl.io.kv_req_is_v := kv_req_is_v
    impl.io.kv_req_kv_int8 := kv_req_kv_int8
    impl.io.kv_k_base := kv_k_base
    impl.io.kv_v_base := kv_v_base

    impl.io.attn_start := attn_start
    impl.io.attn_ctx_len := attn_ctx_len
    impl.io.attn_scale_q8 := attn_scale
    impl.io.attn_in_valid := attn_in_valid
    impl.io.attn_q_i := attn_q_i
    impl.io.attn_k_i := attn_k_i
    impl.io.attn_last_dim := attn_last_dim
    impl.io.attn_last_tok := attn_last_tok

    // clear 1-cycle pulses
    when (gemm_in_valid) { gemm_in_valid := false.B; gemm_acc_clear := false.B; gemm_acc_add := false.B }
    when (kv_req_valid) { kv_req_valid := false.B }
    when (pt_we_pulse) { pt_we_pulse := false.B }
    when (attn_start) { attn_start := false.B }
    when (attn_in_valid) { attn_in_valid := false.B; attn_last_dim := false.B; attn_last_tok := false.B }

    // ---- DMA TL client ----
    val beatBytesTL = edge.manager.beatBytes
    require(beatBytesTL > 0 && (16 % beatBytesTL) == 0, s"decode-kv DMA requires beatBytes dividing 16 (got $beatBytesTL)")
    val beatsPerRsp = 16 / beatBytesTL
    val beatBits = beatBytesTL * 8

    val dmaActive = RegInit(false.B)
    val beatsLeft = RegInit(0.U(log2Ceil(beatsPerRsp + 1).W))
    val acc = RegInit(0.U(128.W))

    val getSize = log2Ceil(16).U
    val (getLegal, getBits) = edge.Get(0.U, impl.io.mem_req_addr, getSize)

    tl.a.valid := impl.io.mem_req_valid && !dmaActive && getLegal
    tl.a.bits := getBits
    impl.io.mem_req_ready := tl.a.ready && !dmaActive && getLegal

    when (tl.a.fire) {
      dmaActive := true.B
      beatsLeft := beatsPerRsp.U
      acc := 0.U
    }

    tl.d.ready := dmaActive
    impl.io.mem_rsp_valid := false.B
    impl.io.mem_rsp_rdata := acc

    when (tl.d.fire && dmaActive) {
      val beatIdx = (beatsPerRsp.U - beatsLeft)
      val shifted = (tl.d.bits.data.asUInt.pad(128) << (beatIdx * beatBits.U))(127, 0)
      val nextAcc = acc | shifted
      when (beatsLeft === 1.U) {
        impl.io.mem_rsp_valid := true.B
        impl.io.mem_rsp_rdata := nextAcc
        dmaActive := false.B
        beatsLeft := 0.U
        acc := 0.U
      } .otherwise {
        acc := nextAcc
        beatsLeft := beatsLeft - 1.U
      }
    }

    io.busy := dma_busy || impl.io.attn_score_valid

    val status = Cat(0.U(24.W), impl.io.attn_done, impl.io.attn_score_valid, impl.io.gemm_out_valid,
      impl.io.gemm_in_ready, impl.io.kv_out_valid, dma_done, dma_busy, impl.io.dma_desc_ready)

    regNode.regmap(
      0x00 -> Seq(RegField.r(32, 0x444B5654.U)), // "DKVT"
      0x04 -> Seq(RegField.r(32, 0x00000001.U)),
      0x08 -> Seq(RegField.r(32, status)),
      0x10 -> Seq(RegField.w(32, dma_src)),
      0x14 -> Seq(RegField.w(12, dma_dst)),
      0x18 -> Seq(RegField.w(16, dma_len)),
      0x1C -> Seq(RegField.w(16, dma_stride)),
      0x20 -> Seq(RegField.w(2, { (valid: Bool, data: UInt) =>
        when (valid) { dma_buf_sel := data(1); when (data(0)) { dma_start_req := true.B } }; true.B })),
      0x28 -> Seq(RegField.r(32, impl.io.dma_bytes_moved)),
      0x2C -> Seq(RegField.r(32, impl.io.dma_total_cycles)),
      0x30 -> Seq(RegField.r(32, impl.io.dma_stall_cycles)),
      0x34 -> Seq(RegField.w(12, gemm_weight_addr)),
      0x38 -> Seq(RegField.w(32, gemm_act_lo)),
      0x3C -> Seq(RegField.w(32, gemm_act_hi)),
      0x40 -> Seq(RegField.w(16, { (valid: Bool, data: UInt) => when (valid) { gemm_scale := data(15,0).asSInt }; true.B })),
      0x44 -> Seq(RegField.w(3, { (valid: Bool, data: UInt) =>
        when (valid) { gemm_in_valid := data(0); gemm_acc_clear := data(1); gemm_acc_add := data(2) }; true.B })),
      0x48 -> Seq(RegField.r(32, impl.io.gemm_acc_out.asUInt)),
      0x4C -> Seq(RegField.r(1, impl.io.gemm_out_valid)),
      0x50 -> Seq(RegField.w(8, pt_idx)),
      0x54 -> Seq(RegField.w(32, pt_phys_base)),
      0x58 -> Seq(RegField.w(1, { (valid: Bool, data: UInt) => when (valid && data(0)) { pt_we_pulse := true.B }; true.B })),
      0x5C -> Seq(RegField.w(32, { (valid: Bool, data: UInt) => when (valid) { kv_req_head := data(7,0); kv_req_token := data(23,8) }; true.B })),
      0x60 -> Seq(RegField.w(3, { (valid: Bool, data: UInt) => when (valid) { kv_req_is_v := data(0); kv_req_kv_int8 := data(1); kv_req_valid := data(2) }; true.B })),
      0x64 -> Seq(RegField.w(32, kv_k_base)),
      0x68 -> Seq(RegField.w(32, kv_v_base)),
      0x6C -> Seq(RegField.r(32, impl.io.kv_out_addr)),
      0x70 -> Seq(RegField.r(16, impl.io.kv_out_bytes)),
      0x74 -> Seq(RegField.w(1, { (valid: Bool, data: UInt) => when (valid && data(0)) { attn_start := true.B }; true.B })),
      0x78 -> Seq(RegField.w(16, attn_ctx_len)),
      0x7C -> Seq(RegField.w(16, { (valid: Bool, data: UInt) => when (valid) { attn_scale := data(15,0).asSInt }; true.B })),
      0x80 -> Seq(RegField.w(32, { (valid: Bool, data: UInt) =>
        when (valid) {
          attn_q_i := data(15,0).asSInt
          attn_k_i := data(31,16).asSInt
        }; true.B })),
      0x84 -> Seq(RegField.w(3, { (valid: Bool, data: UInt) =>
        when (valid) { attn_last_dim := data(0); attn_last_tok := data(1); attn_in_valid := data(2) }; true.B })),
      0x88 -> Seq(RegField.r(32, impl.io.attn_score_out.asUInt)),
      0x8C -> Seq(RegField.r(2, Cat(impl.io.attn_done, impl.io.attn_score_valid)))
    )
    }
  }
}

trait CanHavePeripheryDecodeKv { this: BaseSubsystem =>
  private val portName = "decode-kv"
  p(DecodeKvKey).foreach { params =>
    val pbus = locateTLBusWrapper(PBUS)
    val sbus = locateTLBusWrapper(SBUS)
    // MMIO regs stay on PBUS; DMA TL client must be on a memory-reaching bus (SBUS), not PBUS.
    val dev = LazyModule(new DecodeKvTL(params, pbus.beatBytes)(p))
    dev.clockNode := pbus.fixedClockNode
    sbus.coupleFrom(s"port_named_${portName}_dma") { _ := dev.memNode }
    pbus.coupleTo(s"device_named_$portName") { dev.regNode := TLFragmenter(pbus.beatBytes, pbus.blockBytes) := _ }
  }
}

class WithDecodeKv(useAXI4: Boolean = false) extends Config((site, here, up) => {
  case DecodeKvKey => Some(DecodeKvParams(useAXI4 = useAXI4))
})
