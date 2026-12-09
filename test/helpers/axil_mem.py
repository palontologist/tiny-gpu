"""AXI4-Lite slave memory model for cocotb.

Attach to an AXI4-Lite *master* on the DUT. The model accepts writes and answers
reads from a sparse word dictionary, standing in for the DRAM the CPU also
addresses - which is the point: the test acts as the CPU reading back exactly
what the accelerator wrote, with no copy step in between.

Signal names follow the DUT-side master prefix, e.g. prefix="m_axil".
"""

import zlib

from cocotb.triggers import RisingEdge


def _v(sig):
    """Read a signal; iverilog leaves undriven bits X, which int() rejects."""
    try:
        return int(sig.value)
    except ValueError:
        return 0


class AxilMem:
    def __init__(self, dut, prefix="m_axil", clk="clk"):
        self.dut = dut
        self.clk = getattr(dut, clk)
        s = lambda name: getattr(dut, f"{prefix}_{name}")  # noqa: E731
        self.awvalid, self.awaddr, self.awready = s("awvalid"), s("awaddr"), s("awready")
        self.wvalid, self.wdata, self.wstrb, self.wready = (
            s("wvalid"), s("wdata"), s("wstrb"), s("wready"))
        self.bvalid, self.bready, self.bresp = s("bvalid"), s("bready"), s("bresp")
        self.mem = {}          # aligned byte address -> 32-bit word
        self.writes = 0
        self.strobes = []      # distinct wstrb values observed

    # ---------- CPU-side view ----------
    def write_word(self, addr, val):
        self.mem[addr & ~3] = val & 0xFFFFFFFF

    def read_word(self, addr):
        return self.mem.get(addr & ~3, 0)

    def crc32(self, addr, nbytes):
        """CRC over a little-endian byte range, as the CPU would see it."""
        buf = bytearray()
        end = (addr + nbytes + 3) & ~3
        for a in range(addr & ~3, end, 4):
            buf += self.read_word(a).to_bytes(4, "little")
        return zlib.crc32(bytes(buf)) & 0xFFFFFFFF

    # ---------- DUT-side slave ----------
    async def serve(self):
        self.awready.value = 1
        self.wready.value = 1
        self.bvalid.value = 0
        self.bresp.value = 0

        aw_addr = None
        w_val = None
        w_stb = None

        while True:
            await RisingEdge(self.clk)

            if _v(self.awvalid):
                aw_addr = _v(self.awaddr)
            if _v(self.wvalid):
                w_val = _v(self.wdata)
                w_stb = _v(self.wstrb)
                if w_stb not in self.strobes:
                    self.strobes.append(w_stb)

            if aw_addr is None or w_val is None:
                continue

            base = aw_addr & ~3
            word = self.mem.get(base, 0)
            for b in range(4):
                if w_stb & (1 << b):
                    shift = 8 * b
                    mask = ~(0xFF << shift) & 0xFFFFFFFF
                    word = (word & mask) | (((w_val >> shift) & 0xFF) << shift)
            self.mem[base] = word & 0xFFFFFFFF
            self.writes += 1
            aw_addr, w_val, w_stb = None, None, None

            self.bvalid.value = 1
            await RisingEdge(self.clk)
            while not _v(self.bready):
                await RisingEdge(self.clk)
            self.bvalid.value = 0
