import cocotb
from cocotb.clock import Clock
from cocotb.triggers import RisingEdge

from .helpers.axil_mem import AxilMem

# MMIO offsets (byte addresses)
REG_ID = 0x00
REG_VERSION = 0x04
REG_CTRL = 0x10
REG_STATUS = 0x14
REG_IRQ_EN = 0x18
REG_IRQ_ST = 0x1C
REG_FB_BASE = 0x20
REG_FB_STRIDE = 0x24
REG_FB_CFG = 0x28
REG_PIX_COUNT = 0x2C
REG_V0_X = 0x30
REG_V0_Y = 0x34
REG_V1_X = 0x38
REG_V1_Y = 0x3C
REG_V2_X = 0x40
REG_V2_Y = 0x44
REG_COLOR = 0x48
REG_CMD = 0x4C

CTRL_START = 1 << 0
STATUS_BUSY = 1 << 0
STATUS_DONE = 1 << 1
STATUS_ERR = 1 << 2
IRQ_DONE = 1 << 0


def fp16_16(v: float) -> int:
    return int(v * 65536) & 0xFFFFFFFF


async def axil_write(dut, addr: int, data: int):
    dut.s_axil_awaddr.value = addr
    dut.s_axil_awvalid.value = 1
    dut.s_axil_wdata.value = data
    dut.s_axil_wstrb.value = 0xF
    dut.s_axil_wvalid.value = 1
    dut.s_axil_bready.value = 1

    # Wait for address+data acceptance and response
    aw_done = False
    w_done = False
    for _ in range(20):
        await RisingEdge(dut.clk)
        if dut.s_axil_awready.value and dut.s_axil_awvalid.value:
            aw_done = True
        if dut.s_axil_wready.value and dut.s_axil_wvalid.value:
            w_done = True
        if aw_done:
            dut.s_axil_awvalid.value = 0
        if w_done:
            dut.s_axil_wvalid.value = 0
        if dut.s_axil_bvalid.value:
            break

    # Ensure response seen
    for _ in range(10):
        if dut.s_axil_bvalid.value:
            break
        await RisingEdge(dut.clk)

    assert int(dut.s_axil_bvalid.value) == 1, "AXI-Lite write response not asserted"
    await RisingEdge(dut.clk)
    dut.s_axil_bready.value = 0
    dut.s_axil_awvalid.value = 0
    dut.s_axil_wvalid.value = 0


async def axil_read(dut, addr: int) -> int:
    dut.s_axil_araddr.value = addr
    dut.s_axil_arvalid.value = 1
    dut.s_axil_rready.value = 1

    for _ in range(20):
        await RisingEdge(dut.clk)
        if dut.s_axil_arready.value:
            dut.s_axil_arvalid.value = 0
        if dut.s_axil_rvalid.value:
            data = int(dut.s_axil_rdata.value)
            await RisingEdge(dut.clk)
            dut.s_axil_rready.value = 0
            dut.s_axil_arvalid.value = 0
            return data

    raise AssertionError(f"AXI-Lite read timeout at 0x{addr:02x}")


@cocotb.test()
async def test_graphics_accel_axi_triangle(dut):
    """MMIO/AXI-Lite hello-world: submit one triangle, verify DONE/IRQ/PIXEL_COUNT.

    An AXI4-Lite slave memory must be attached: since v2 the wrapper streams
    pixels out its own master port to FB_BASE, so DONE now waits on that path.
    """
    cocotb.start_soon(Clock(dut.clk, 10, units="ns").start())

    mem = AxilMem(dut, "m_axil")
    cocotb.start_soon(mem.serve())

    # Reset
    dut.reset.value = 1
    dut.s_axil_awaddr.value = 0
    dut.s_axil_awvalid.value = 0
    dut.s_axil_wdata.value = 0
    dut.s_axil_wstrb.value = 0
    dut.s_axil_wvalid.value = 0
    dut.s_axil_bready.value = 0
    dut.s_axil_araddr.value = 0
    dut.s_axil_arvalid.value = 0
    dut.s_axil_rready.value = 0
    for _ in range(5):
        await RisingEdge(dut.clk)
    dut.reset.value = 0
    for _ in range(2):
        await RisingEdge(dut.clk)

    # Identify device
    dev_id = await axil_read(dut, REG_ID)
    ver = await axil_read(dut, REG_VERSION)
    assert dev_id == 0x54475055, f"Unexpected ID: 0x{dev_id:08x}"
    assert ver == 0x00000002, f"Unexpected VERSION: 0x{ver:08x}"

    # Configure draw
    await axil_write(dut, REG_FB_BASE, 0x0)
    await axil_write(dut, REG_FB_STRIDE, 64 * 4)  # matches small sim screen
    await axil_write(dut, REG_FB_CFG, (64 << 16) | 64)
    await axil_write(dut, REG_COLOR, 0xFF00FF00)

    # Triangle (16.16 fixed point)
    await axil_write(dut, REG_V0_X, fp16_16(10))
    await axil_write(dut, REG_V0_Y, fp16_16(10))
    await axil_write(dut, REG_V1_X, fp16_16(30))
    await axil_write(dut, REG_V1_Y, fp16_16(10))
    await axil_write(dut, REG_V2_X, fp16_16(10))
    await axil_write(dut, REG_V2_Y, fp16_16(30))

    # Enable IRQ and start
    await axil_write(dut, REG_IRQ_EN, IRQ_DONE)
    await axil_write(dut, REG_IRQ_ST, IRQ_DONE)  # clear W1C
    await axil_write(dut, REG_CTRL, CTRL_START)

    # Wait for completion
    done = False
    for _ in range(5000):
        await RisingEdge(dut.clk)
        status = await axil_read(dut, REG_STATUS)
        if status & STATUS_ERR:
            raise AssertionError(f"Accelerator error, STATUS=0x{status:08x}")
        if status & STATUS_DONE:
            done = True
            break

    assert done, "Timed out waiting for DONE"

    irq_st = await axil_read(dut, REG_IRQ_ST)
    pix = await axil_read(dut, REG_PIX_COUNT)
    status = await axil_read(dut, REG_STATUS)

    assert irq_st & IRQ_DONE, f"DONE IRQ not set: IRQ_STATUS=0x{irq_st:08x}"
    assert pix > 0, f"Expected pixels written, got {pix}"
    assert status & STATUS_DONE, f"STATUS.DONE not set: 0x{status:08x}"
    assert not (status & STATUS_BUSY), f"STATUS.BUSY still set: 0x{status:08x}"

    # Clear IRQ and confirm
    await axil_write(dut, REG_IRQ_ST, IRQ_DONE)
    irq_st2 = await axil_read(dut, REG_IRQ_ST)
    assert (irq_st2 & IRQ_DONE) == 0, f"IRQ_STATUS not cleared: 0x{irq_st2:08x}"

    # v2 also commits pixels to shared memory; the attached slave must have seen them
    assert mem.writes > 0, "no AXI writes reached the attached memory"
    assert int(await axil_read(dut, 0x50)) == mem.writes, (
        f"FB_WRITES register {int(await axil_read(dut, 0x50))} != memory writes {mem.writes}")
    assert int(await axil_read(dut, 0x58)) & 1 == 0, "slave returned an error response"

    dut._log.info(f"Graphics accel AXI test passed: pixels={pix}, status=0x{status:08x}, "
                  f"mem_writes={mem.writes}")
