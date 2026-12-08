# Renode PythonPeripheral: tiny-gpu MMIO ABI v0.1 (minimal model)
# Implements accelerator-mmio-abi.md.

ID = 0x54475055      # "TGPU"
VERSION = 0x00000001

if request.isInit:
    regs = {
        0x00: ID,
        0x04: VERSION,
        0x08: 0x1,
        0x0C: 0x1,
        0x10: 0x0,
        0x14: 0x1,   # STATUS idle
        0x18: 0x0,
        0x1C: 0x0,
        0x24: 256*4,
        0x2C: 0x0,
    }

elif request.isRead:
    request.value = regs.get(request.offset, 0)

elif request.isWrite:
    off = request.offset
    val = request.value & 0xFFFFFFFF

    if off == 0x1C:
        # IRQ_STATUS W1C
        regs[0x1C] = regs.get(0x1C, 0) & (~val)
        if (regs.get(0x1C, 0) & regs.get(0x18, 0)) == 0:
            regs[0x14] = regs.get(0x14, 0) & ~(1 << 3)

    elif off == 0x10:
        regs[0x10] = val
        if val & (1 << 1):  # SOFT_RESET
            regs[0x14] = regs.get(0x14, 0) & ~((1 << 0) | (1 << 1) | (1 << 2))
            regs[0x1C] = 0
        if val & (1 << 0):  # START
            regs[0x14] = (regs.get(0x14, 0) | (1 << 0)) & ~(1 << 1)
            # fake pixel count from triangle coords (16.16)
            v0x = regs.get(0x30, 0); v0y = regs.get(0x34, 0)
            v1x = regs.get(0x38, 0); v1y = regs.get(0x3C, 0)
            v2x = regs.get(0x40, 0); v2y = regs.get(0x44, 0)
            dx1 = v1x - v0x; dy1 = v1y - v0y
            dx2 = v2x - v0x; dy2 = v2y - v0y
            area2 = abs(dx1 * dy2 - dy1 * dx2)
            pixels = (area2 >> 17) & 0xFFFFF
            if pixels == 0:
                pixels = 1
            regs[0x2C] = pixels
            st = regs.get(0x14, 0)
            st &= ~((1 << 0) | (1 << 2))
            st |= (1 << 1)  # DONE
            regs[0x14] = st
            regs[0x1C] = regs.get(0x1C, 0) | (1 << 0)  # DONE_IRQ
            if (regs.get(0x1C, 0) & regs.get(0x18, 0)) != 0:
                regs[0x14] = regs.get(0x14, 0) | (1 << 3)

    elif off == 0x4C:
        # CMD doorbell = START
        regs[0x14] = (regs.get(0x14, 0) | (1 << 0)) & ~(1 << 1)
        v0x = regs.get(0x30, 0); v0y = regs.get(0x34, 0)
        v1x = regs.get(0x38, 0); v1y = regs.get(0x3C, 0)
        v2x = regs.get(0x40, 0); v2y = regs.get(0x44, 0)
        dx1 = v1x - v0x; dy1 = v1y - v0y
        dx2 = v2x - v0x; dy2 = v2y - v0y
        area2 = abs(dx1 * dy2 - dy1 * dx2)
        pixels = (area2 >> 17) & 0xFFFFF
        if pixels == 0:
            pixels = 1
        regs[0x2C] = pixels
        st = regs.get(0x14, 0)
        st &= ~((1 << 0) | (1 << 2))
        st |= (1 << 1)
        regs[0x14] = st
        regs[0x1C] = regs.get(0x1C, 0) | (1 << 0)
        if (regs.get(0x1C, 0) & regs.get(0x18, 0)) != 0:
            regs[0x14] = regs.get(0x14, 0) | (1 << 3)

    elif off in (0x00, 0x04, 0x08, 0x0C, 0x14, 0x2C):
        pass
    else:
        regs[off] = val
        if off == 0x18:
            if (regs.get(0x1C, 0) & regs.get(0x18, 0)) != 0:
                regs[0x14] = regs.get(0x14, 0) | (1 << 3)
            else:
                regs[0x14] = regs.get(0x14, 0) & ~(1 << 3)
