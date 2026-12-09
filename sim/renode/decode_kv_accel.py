# Renode PythonPeripheral: decode_kv MMIO ABI (functional model of decode_kv_top).
# Mirrors src/decode_kv_top.sv + DecodeKvPeripheral.scala register map:
#   DMA (reads real guest memory into a modeled scratchpad), INT4 GEMM tile,
#   paged KV address generator and streaming attention decode.
# This is an ABI/software-contract model, not cycle-accurate RTL.

ID = 0x444B5654          # "DKVT"
VERSION = 0x00000001
PAGE_SIZE_TOKENS = 16
HEAD_DIM = 8


def s(value, bits):
    # sign-extend value from `bits`
    value &= (1 << bits) - 1
    if value & (1 << (bits - 1)):
        value -= 1 << bits
    return value


if request.isInit:
    regs = {0x00: ID, 0x04: VERSION}
    spad = {}                 # modeled 128-bit scratchpad words, keyed by address
    page_table = {}           # kv page table: logical page -> physical base
    dma = {'src': 0, 'dst': 0, 'len': 0, 'stride': 1, 'buf': 0,
           'busy': 0, 'done': 0, 'desc_ready': 1,
           'bytes': 0, 'total': 0, 'stall': 0}
    gemm = {'waddr': 0, 'act_lo': 0, 'act_hi': 0, 'scale': 0,
            'acc': 0, 'out_valid': 0}
    kv = {'k_base': 0, 'v_base': 0, 'out_valid': 0, 'addr': 0, 'bytes': 0}
    attn = {'ctx_len': 0, 'scale': 0, 'dot': 0, 'tok': 0, 'score': 0,
            'q_i': 0, 'k_i': 0, 'state': 0, 'score_valid': 0, 'done': 0,
            'score_latch': 0, 'done_latch': 0}

if request.isRead:
    off = request.offset

    if off == 0x08:
        request.value = ((dma['desc_ready'] & 1) |
                         ((dma['busy'] & 1) << 1) |
                         ((dma['done'] & 1) << 2) |
                         ((kv['out_valid'] & 1) << 3) |
                         (1 << 4) |                    # gemm_in_ready
                         ((gemm['out_valid'] & 1) << 5) |
                         ((attn['score_valid'] & 1) << 6) |
                         ((attn['done'] & 1) << 7))
    elif off == 0x28:
        request.value = dma['bytes'] & 0xFFFFFFFF
    elif off == 0x2C:
        request.value = dma['total'] & 0xFFFFFFFF
    elif off == 0x30:
        request.value = dma['stall'] & 0xFFFFFFFF
    elif off == 0x48:
        request.value = gemm['acc'] & 0xFFFFFFFF
    elif off == 0x4C:
        request.value = gemm['out_valid'] & 1
    elif off == 0x6C:
        request.value = kv['addr'] & 0xFFFFFFFF
    elif off == 0x70:
        request.value = kv['bytes'] & 0xFFFF
    elif off == 0x88:
        request.value = attn['score'] & 0xFFFFFFFF
    elif off == 0x8C:
        request.value = ((attn['score_latch'] | attn['score_valid']) & 1) | \
                        (((attn['done_latch'] | attn['done']) & 1) << 1)
    else:
        request.value = regs.get(off, 0)

elif request.isWrite:
    off = request.offset
    val = int(request.value) & 0xFFFFFFFF

    if off == 0x10:
        dma['src'] = val
    elif off == 0x14:
        dma['dst'] = val & 0xFFF
    elif off == 0x18:
        dma['len'] = val & 0xFFFF
    elif off == 0x1C:
        dma['stride'] = val & 0xFFFF
    elif off == 0x20:
        dma['buf'] = (val >> 1) & 1
        if val & 1:
            # One descriptor: copy len beats of 16B from guest memory into the
            # modeled scratchpad (stride is in beats).
            dma['busy'] = 1
            dma['done'] = 0
            dma['desc_ready'] = 0
            dma['bytes'] = 0
            try:
                bus = self.GetMachine().SystemBus
                stride = dma['stride'] if dma['stride'] else 1
                for i in range(dma['len']):
                    addr = (dma['src'] + i * stride * 16) & 0xFFFFFFFF
                    raw = bus.ReadBytes(addr, 16)
                    beat = 0
                    for j in range(16):
                        beat |= (int(raw[j]) & 0xFF) << (8 * j)
                    spad[(dma['dst'] + i) & 0xFFF] = beat
                dma['bytes'] = dma['len'] * 16
                dma['total'] = dma['len']
                dma['stall'] = 0
                dma['busy'] = 0
                dma['done'] = 1
                dma['desc_ready'] = 1
            except Exception as e:
                print("DECODEKV-DMA-ERROR:", e)
                dma['busy'] = 0
                dma['desc_ready'] = 1
    elif off == 0x34:
        gemm['waddr'] = val & 0xFFF
    elif off == 0x38:
        gemm['act_lo'] = val
        regs[off] = val
    elif off == 0x3C:
        gemm['act_hi'] = val
        regs[off] = val
    elif off == 0x40:
        gemm['scale'] = s(val, 16)
        regs[off] = val
    elif off == 0x44:
        if val & 1:
            weights = spad.get(gemm['waddr'], 0) & 0xFFFFFFFF
            acts = [(gemm['act_lo'] >> (8 * i)) & 0xFF for i in range(4)] + \
                   [(gemm['act_hi'] >> (8 * i)) & 0xFF for i in range(4)]
            dot = 0
            for lane in range(8):
                w = s((weights >> (lane * 4)) & 0xF, 4)
                a = s(acts[lane], 8)
                dot += w * a
            delta = (dot * gemm['scale']) >> 8
            if val & 2:
                gemm['acc'] = delta
            elif val & 4:
                gemm['acc'] += delta
            gemm['out_valid'] = 1
    elif off == 0x50:
        regs[0x50] = val & 0xFF
    elif off == 0x54:
        regs[0x54] = val
    elif off == 0x58:
        if val & 1:
            page_table[regs.get(0x50, 0) & 0xFF] = regs.get(0x54, 0) & 0xFFFFFFFF
    elif off == 0x5C:
        regs[0x5C] = val
    elif off == 0x60:
        if val & 4:  # valid
            head = regs.get(0x5C, 0) & 0xFF
            token = (regs.get(0x5C, 0) >> 8) & 0xFFFF
            elem = 1 if (val & 2) else 2              # INT8 / FP16
            base = kv['v_base'] if (val & 1) else kv['k_base']
            page_idx = (token // PAGE_SIZE_TOKENS) & 0xFF
            page_off = token % PAGE_SIZE_TOKENS
            phys = page_table.get(page_idx, 0)
            kv['addr'] = (phys + base +
                          (head * PAGE_SIZE_TOKENS + page_off) * HEAD_DIM * elem) & 0xFFFFFFFF
            kv['bytes'] = HEAD_DIM * elem
            kv['out_valid'] = 1
    elif off == 0x64:
        kv['k_base'] = val
    elif off == 0x68:
        kv['v_base'] = val
    elif off == 0x74:
        if val & 1:  # start
            attn['dot'] = 0
            attn['tok'] = 0
            attn['score'] = 0
            attn['state'] = 1
            attn['done'] = 0
            attn['score_valid'] = 0
            attn['done_latch'] = 0
            attn['score_latch'] = 0
    elif off == 0x78:
        attn['ctx_len'] = val & 0xFFFF
    elif off == 0x7C:
        attn['scale'] = s(val, 16)
    elif off == 0x80:
        attn['q_i'] = s(val & 0xFFFF, 16)
        attn['k_i'] = s((val >> 16) & 0xFFFF, 16)
    elif off == 0x84:
        if (val & 4) and attn['state'] == 1:
            attn['dot'] += attn['q_i'] * attn['k_i']
            if val & 1:  # last_dim
                attn['score'] = (attn['dot'] * attn['scale']) >> 8
                attn['score_valid'] = 1
                attn['score_latch'] = 1
                attn['dot'] = 0
                attn['tok'] += 1
                if val & 2:  # last_tok
                    attn['done'] = 1
                    attn['done_latch'] = 1
                    attn['state'] = 0
    else:
        regs[off] = val
