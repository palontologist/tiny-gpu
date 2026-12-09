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

  // TL client for DMA loads. Historically this issued one 16-byte Get at a time and
  // waited for the full response, so the DMA saw ~6 cycles/beat no matter what
  // MAX_OUTSTANDING the engine asked for. It now issues up to DMA_MAX_IDS Gets
  // concurrently (depth chosen by software via DMA_DEPTH) and can inject a fixed
  // response latency via DMA_LATENCY, because the generated SimDRAM model has no
  // latency knob at all (SimDRAM.v exposes only ADDR_BITS/DATA_BITS/ID_BITS/CLOCK_HZ,
  // with DATA_BITS=64) and answers in effectively zero time. Without that injection,
  // bandwidth measured through this wrapper describes the harness, not LPDDR.
  // supportsProbe must contain supportsGet per TLMasterParameters require (legacy RocketChip constraint).
  val DMA_MAX_IDS = 32
  val DMA_LAT_MAX = 128
  val memNode = TLClientNode(Seq(TLMasterPortParameters.v1(Seq(TLMasterParameters.v1(
    name = "decode-kv-dma",
    sourceId = IdRange(0, DMA_MAX_IDS),
    supportsProbe = TransferSizes(1, 16),
    supportsGet = TransferSizes(1, 16)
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
    val attn_done_latch = RegInit(false.B)
    val attn_score_valid_latch = RegInit(false.B)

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

    when (impl.io.attn_done) { attn_done_latch := true.B }
    when (impl.io.attn_score_valid) { attn_score_valid_latch := true.B }
    when (attn_start) { attn_done_latch := false.B; attn_score_valid_latch := false.B }

    // clear 1-cycle pulses
    when (gemm_in_valid) { gemm_in_valid := false.B; gemm_acc_clear := false.B; gemm_acc_add := false.B }
    when (kv_req_valid) { kv_req_valid := false.B }
    when (pt_we_pulse) { pt_we_pulse := false.B }
    when (attn_start) { attn_start := false.B }
    when (attn_in_valid) { attn_in_valid := false.B; attn_last_dim := false.B; attn_last_tok := false.B }

    // ---- DMA TL client: multi-outstanding Gets + injected response latency ----
    //
    // Depth: the DMA engine may have up to dmaDepth 16-byte Gets in flight. Assembly
    // is per source id (not one shared accumulator) because AXI/TL is allowed to
    // interleave the two beats of different ids once depth > 1; a shared accumulator
    // would corrupt data. Delivery back to decode_kv_top is in issue order, which is
    // what the engine expects (it writes sequential scratchpad words per response).
    //
    // Latency: the generated SimDRAM has no latency knob and answers in ~0 cycles, so
    // dmaLatency inserts a fixed number of cycles on the D channel. Sweeping depth and
    // latency together measures the bandwidth-delay product instead of assuming it.
    val beatBytesTL = edge.manager.beatBytes
    require(beatBytesTL > 0 && (16 % beatBytesTL) == 0, s"decode-kv DMA requires beatBytes dividing 16 (got $beatBytesTL)")
    val beatsPerRsp = 16 / beatBytesTL
    val beatBits = beatBytesTL * 8
    val idW = log2Ceil(DMA_MAX_IDS)
    val qW = log2Ceil(DMA_MAX_IDS + 1)
    val latIdxW = log2Ceil(DMA_LAT_MAX)
    val beatCntW = log2Ceil(beatsPerRsp)
    require(beatsPerRsp == 2, s"assembly assumes 2 beats per 16B Get (beatBytes=$beatBytesTL)")

    val dmaDepth = RegInit(1.U(8.W))
    val dmaLatency = RegInit(0.U(8.W))

    // Debug counters: distinguish "never issued", "issued but no response", and
    // "response arrived but was not delivered in order". Without these the only
    // observable is a DMA that silently stops, which cannot be localized.
    val cntIssued = RegInit(0.U(32.W))
    val cntRespIn = RegInit(0.U(32.W))
    val cntDeliv  = RegInit(0.U(32.W))

    val getSize = log2Ceil(16).U
    val baseSource = edge.Get(0.U, 0.U, getSize)._2.source.asUInt

    val nextId = RegInit(0.U(idW.W))
    val qids = Reg(Vec(DMA_MAX_IDS, UInt(idW.W)))
    val qhead = RegInit(0.U(idW.W))
    val qtail = RegInit(0.U(idW.W))
    val qlen = RegInit(0.U(qW))

    val (getLegal, getBits) = edge.Get(nextId, impl.io.mem_req_addr, getSize)
    // Clamp the software-set knobs: exceeding the allocated IDs would alias the
    // per-ID assembly buffers, and an out-of-range latency index would read past
    // the delay chain.
    val depthEff = Mux(dmaDepth > DMA_MAX_IDS.U || dmaDepth === 0.U,
                       DMA_MAX_IDS.U, dmaDepth)(qW - 1, 0)
    val latEff = Mux(dmaLatency >= DMA_LAT_MAX.U, (DMA_LAT_MAX - 1).U, dmaLatency)
    val canIssue = impl.io.mem_req_valid && (qlen < depthEff) && getLegal
    tl.a.valid := canIssue
    tl.a.bits := getBits
    // Must gate on tl.a.ready: the DMA treats mem_req_ready as consumption and
    // advances its address, so claiming ready before A fires would drop a beat.
    impl.io.mem_req_ready := tl.a.ready && canIssue

    when (tl.a.fire) {
      cntIssued := cntIssued + 1.U
      qids(qtail) := nextId
      qtail := Mux(qtail === (DMA_MAX_IDS - 1).U, 0.U, qtail + 1.U)
      nextId := Mux(nextId === (DMA_MAX_IDS - 1).U, 0.U, nextId + 1.U)
    }

    // Delay chain: chain(i) holds the beat that arrived i+1 cycles ago, so entry
    // (latency-1) adds exactly `latency` cycles. It shifts unconditionally and never
    // stalls, which is safe because the DMA consumes every response it is given and
    // in-flight requests are credit-limited above.
    val chain = RegInit(VecInit(Seq.fill(DMA_LAT_MAX)(0.U((1 + idW + beatBits).W))))
    chain(0) := Cat(tl.d.bits.data.asUInt, (tl.d.bits.source.asUInt - baseSource)(idW - 1, 0), tl.d.fire)
    for (i <- 1 until DMA_LAT_MAX) { chain(i) := chain(i - 1) }
    tl.d.ready := true.B

    val selIdx = Mux(latEff === 0.U, 0.U, (latEff - 1.U)(latIdxW - 1, 0))
    val sel = chain(selIdx)
    val rV = Mux(latEff === 0.U, tl.d.fire, sel(0))
    val rId = Mux(latEff === 0.U, (tl.d.bits.source.asUInt - baseSource)(idW - 1, 0), sel(idW, 1))
    val rData = Mux(latEff === 0.U, tl.d.bits.data.asUInt, sel >> (1 + idW))
    when (tl.d.fire) { cntRespIn := cntRespIn + 1.U }

    // accd/dond must reset to zero: the merge is an OR, so uninitialized
    // contents would corrupt the first assembled beat.
    val accd = RegInit(VecInit(Seq.fill(DMA_MAX_IDS)(0.U(128.W))))
    val accn = RegInit(VecInit(Seq.fill(DMA_MAX_IDS)(0.U(beatCntW.W))))
    val donv = RegInit(VecInit(Seq.fill(DMA_MAX_IDS)(false.B)))
    val dond = RegInit(VecInit(Seq.fill(DMA_MAX_IDS)(0.U(128.W))))

    when (rV) {
      val shifted = (rData.pad(128) << (accn(rId) * beatBits.U))(127, 0)
      val merged = accd(rId) | shifted
      when (accn(rId) === (beatsPerRsp - 1).U) {
        donv(rId) := true.B
        dond(rId) := merged
        accd(rId) := 0.U
        accn(rId) := 0.U
      } .otherwise {
        accd(rId) := merged
        accn(rId) := accn(rId) + 1.U
      }
    }

    // An id can only be re-issued after its response was delivered and popped below,
    // so rV and deliver can never name the same slot in the same cycle.
    val headId = qids(qhead)
    val deliver = (qlen =/= 0.U) && donv(headId)
    impl.io.mem_rsp_valid := deliver
    impl.io.mem_rsp_rdata := dond(headId)
    when (deliver) {
      cntDeliv := cntDeliv + 1.U
      donv(headId) := false.B
      qhead := Mux(qhead === (DMA_MAX_IDS - 1).U, 0.U, qhead + 1.U)
    }

    qlen := qlen + tl.a.fire.asUInt - deliver.asUInt

    io.busy := dma_busy || impl.io.attn_score_valid

    val status = Cat(0.U(24.W), impl.io.attn_done, impl.io.attn_score_valid, impl.io.gemm_out_valid,
      impl.io.gemm_in_ready, impl.io.kv_out_valid, dma_done, dma_busy, impl.io.dma_desc_ready)

    regNode.regmap(
      0x00 -> Seq(RegField.r(32, 0x444B5654.U)), // "DKVT"
      0x04 -> Seq(RegField.r(32, 0x00000002.U)), // v2: added 0x90 depth, 0x94 latency, 0x98 client status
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
      0x8C -> Seq(RegField.r(2, Cat(attn_done_latch | impl.io.attn_done, attn_score_valid_latch | impl.io.attn_score_valid))),
      // DMA client tuning: outstanding depth and injected response latency, both
      // readable, plus issue/response/delivery counters to localize a stall.
      // Status layout: [7:0] in flight, [15:8] depth, [23:16] latency.
      0x90 -> Seq(RegField.w(8, { (valid: Bool, data: UInt) => when (valid) { dmaDepth := data }; true.B })),
      0x94 -> Seq(RegField.w(8, { (valid: Bool, data: UInt) => when (valid) { dmaLatency := data }; true.B })),
      0x98 -> Seq(RegField.r(32, (dmaLatency << 16) | (dmaDepth << 8) | qlen)),
      0x9C -> Seq(RegField.r(32, cntIssued)),
      0xA0 -> Seq(RegField.r(32, cntRespIn)),
      0xA4 -> Seq(RegField.r(32, cntDeliv))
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
