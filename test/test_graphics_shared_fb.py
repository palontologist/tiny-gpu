"""Phase 1 gate: CPU and accelerator share one framebuffer in memory.

This is the claim the unified design rests on, and until now it was untested:
graphics_accel_axi.sv kept pixels in an internal model and FB_BASE was
informational. Here the CPU pre-fills DRAM with a sentinel, the accelerator
streams RGBA into that same memory through its AXI4-Lite master, and the CPU
reads it back and CRCs it - no copy step anywhere.

Run: make test_graphics_shared_fb
"""

import cocotb
from cocotb.clock import Clock
from cocotb.triggers import RisingEdge

from .helpers.axil_mem import AxilMem

REG_ID = 0x00
REG_VERSION = 0x04
REG_CTRL = 0x10
REG_STATUS = 0x14
REG_FB_BASE = 0x20
REG_FB_STRIDE = 0x24
REG_FB_CFG = 0x28
REG_PIX_COUNT = 0x2C
REG_V0_X, REG_V0_Y = 0x30, 0x34
REG_V1_X, REG_V1_Y = 0x38, 0x3C
REG_V2_X, REG_V2_Y = 0x40, 0x44
REG_COLOR = 0x48
REG_FB_WRITES = 0x50
REG_FB_DROPPED = 0x54
REG_FB_FAULT = 0x58

CTRL_START = 1 << 0
STATUS_DONE = 1 << 1
STATUS_ERR = 1 << 2

SCREEN = 64
STRIDE = SCREEN * 4
FB_BASE = 0x8000_0000
COLOR = 0xFF33_6699
SENTINEL = 0xDEAD_BEEF


async def axil_write(dut, addr, data):
    dut.s_axil_awaddr.value = addr
    dut.s_axil_awvalid.value = 1
    dut.s_axil_wdata.value = data
    dut.s_axil_wstrb.value = 0xF
    dut.s_axil_wvalid.value = 1
    dut.s_axil_bready.value = 1
    aw = w = False
    for _ in range(40):
        await RisingEdge(dut.clk)
        if dut.s_axil_awready.value and dut.s_axil_awvalid.value:
            aw, dut.s_axil_awvalid.value = True, 0
        if dut.s_axil_wready.value and dut.s_axil_wvalid.value:
            w, dut.s_axil_wvalid.value = True, 0
        if aw and w and dut.s_axil_bvalid.value:
            break
    for _ in range(20):
        if dut.s_axil_bvalid.value:
            break
        await RisingEdge(dut.clk)
    await RisingEdge(dut.clk)
    dut.s_axil_bready.value = 0


async def axil_read(dut, addr):
    dut.s_axil_araddr.value = addr
    dut.s_axil_arvalid.value = 1
    dut.s_axil_rready.value = 1
    for _ in range(40):
        await RisingEdge(dut.clk)
        if dut.s_axil_arready.value:
            dut.s_axil_arvalid.value = 0
        if dut.s_axil_rvalid.value:
            val = int(dut.s_axil_rdata.value)
            await RisingEdge(dut.clk)
            dut.s_axil_rready.value = 0
            dut.s_axil_arvalid.value = 0
            return val
    raise AssertionError(f"AXI-Lite read timeout at 0x{addr:02x}")


def fp16(v):
    return int(v * 65536) & 0xFFFFFFFF


def px(x, y):
    return FB_BASE + y * STRIDE + x * 4


@cocotb.test()
async def test_shared_framebuffer_roundtrip(dut):
    """CPU fills DRAM -> GPU renders into the same DRAM -> CPU reads back + CRC."""
    cocotb.start_soon(Clock(dut.clk, 10, units="ns").start())

    mem = AxilMem(dut, "m_axil")
    cocotb.start_soon(mem.serve())

    dut.reset.value = 1
    for sig in ("s_axil_awvalid", "s_axil_wvalid", "s_axil_arvalid",
                "s_axil_bready", "s_axil_rready"):
        getattr(dut, sig).value = 0
    for _ in range(5):
        await RisingEdge(dut.clk)
    dut.reset.value = 0
    for _ in range(3):
        await RisingEdge(dut.clk)

    assert await axil_read(dut, REG_ID) == 0x54475055, "bad ID"
    ver = await axil_read(dut, REG_VERSION)
    assert ver == 2, f"expected v2 (shared-memory) wrapper, got {ver}"

    # --- CPU side: pre-fill the framebuffer the GPU is about to write.
    # Both sides address the same memory; that is the whole point.
    for y in range(SCREEN):
        for x in range(SCREEN):
            mem.write_word(px(x, y), SENTINEL)

    # --- program and draw
    await axil_write(dut, REG_FB_BASE, FB_BASE)
    await axil_write(dut, REG_FB_STRIDE, STRIDE)
    await axil_write(dut, REG_FB_CFG, (SCREEN << 16) | SCREEN)
    await axil_write(dut, REG_COLOR, COLOR)
    await axil_write(dut, REG_V0_X, fp16(10)); await axil_write(dut, REG_V0_Y, fp16(10))
    await axil_write(dut, REG_V1_X, fp16(30)); await axil_write(dut, REG_V1_Y, fp16(10))
    await axil_write(dut, REG_V2_X, fp16(10)); await axil_write(dut, REG_V2_Y, fp16(30))
    await axil_write(dut, REG_CTRL, CTRL_START)

    done = False
    for _ in range(60000):
        await RisingEdge(dut.clk)
        st = await axil_read(dut, REG_STATUS)
        if st & STATUS_ERR:
            raise AssertionError(f"accelerator error, STATUS=0x{st:08x}")
        if st & STATUS_DONE:
            done = True
            break
    assert done, "draw never completed"

    # --- the accelerator believes it wrote N words; the memory saw the same
    hw_writes = await axil_read(dut, REG_FB_WRITES)
    fault = await axil_read(dut, REG_FB_FAULT)
    dropped = await axil_read(dut, REG_FB_DROPPED)
    dut._log.info(
        f"FB_WRITES={hw_writes} model_writes={mem.writes} dropped={dropped} "
        f"fault=0x{fault:x} strobes={[hex(s) for s in mem.strobes]}")

    assert hw_writes > 0, "no pixels reached shared memory"
    assert hw_writes == mem.writes, f"count mismatch: hw {hw_writes} vs memory {mem.writes}"
    assert dropped == 0, f"{dropped} fragments fell outside FB bounds"
    assert not (fault & 1), "slave returned an error response"
    assert mem.strobes == [0xF], f"unexpected write strobes {mem.strobes}"

    # --- CPU reads the buffer back and checks the render landed correctly
    inside = mem.read_word(px(12, 12))
    outside = mem.read_word(px(55, 55))
    assert inside == COLOR, f"interior pixel 0x{inside:08x}, expected 0x{COLOR:08x}"
    assert outside == SENTINEL, (
        f"exterior pixel was overwritten: 0x{outside:08x}")

    untouched = sum(1 for y in range(SCREEN) for x in range(SCREEN)
                    if mem.read_word(px(x, y)) == SENTINEL)
    drawn = SCREEN * SCREEN - untouched
    assert drawn == hw_writes, f"{drawn} distinct pixels in memory vs {hw_writes} writes"

    crc = mem.crc32(FB_BASE, SCREEN * SCREEN * 4)
    dut._log.info(f"shared framebuffer CRC32 = 0x{crc:08x} over {SCREEN*SCREEN*4} bytes")
    dut._log.info("CPU/GPU shared-memory round trip PASS")
