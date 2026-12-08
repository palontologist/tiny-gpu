#include <stdint.h>
#include "mmio.h"

#define BASE 0x7000L

#define REG_DKVT_ID        0x00
#define REG_STATUS         0x08
#define REG_DMA_SRC        0x10
#define REG_DMA_DST        0x14
#define REG_DMA_LEN        0x18
#define REG_DMA_STRIDE     0x1C
#define REG_DMA_CTRL       0x20
#define REG_DMA_BYTES      0x28
#define REG_GEMM_WADDR     0x34
#define REG_GEMM_ACT_LO    0x38
#define REG_GEMM_ACT_HI    0x3C
#define REG_GEMM_SCALE     0x40
#define REG_GEMM_CMD       0x44
#define REG_GEMM_ACC       0x48
#define REG_PT_IDX         0x50
#define REG_PT_PHYS        0x54
#define REG_PT_WE          0x58
#define REG_KV_REQ_HT      0x5C
#define REG_KV_REQ_CTRL    0x60
#define REG_KV_K_BASE      0x64
#define REG_KV_V_BASE      0x68
#define REG_KV_ADDR        0x6C
#define REG_KV_BYTES       0x70
#define REG_ATTN_START     0x74
#define REG_ATTN_CTX_LEN   0x78
#define REG_ATTN_SCALE     0x7C
#define REG_ATTN_QK        0x80
#define REG_ATTN_FEED      0x84
#define REG_ATTN_SCORE     0x88
#define REG_ATTN_STATUS    0x8C

static inline uint32_t rd(uint32_t off) { return reg_read32(BASE + off); }
static inline void wr(uint32_t off, uint32_t v) { reg_write32(BASE + off, v); }

/* 8 beats * 16 bytes = 128 bytes. Each 32-bit lane = 0x11111111 so 4-bit lane = 0x1.
 * GEMM uses 8 lanes * activation(1) * weight(1) = 8 per beat; 4 beats => 32. */
static volatile uint32_t dma_buf[32] __attribute__((aligned(16)));

int main(void) {
  uint32_t id = rd(REG_DKVT_ID);
  if (id != 0x444B5654u) return 1;

  for (int i = 0; i < 32; i++) dma_buf[i] = 0x11111111u;
  asm volatile("fence" ::: "memory");

  wr(REG_DMA_SRC, (uint32_t)((uintptr_t)&dma_buf[0]));
  wr(REG_DMA_DST, 0);
  wr(REG_DMA_LEN, 8);
  wr(REG_DMA_STRIDE, 1);
  wr(REG_DMA_CTRL, 1); // start

  for (volatile int i = 0; i < 200000; i++) {
    if (rd(REG_STATUS) & (1u << 2)) break; // dma_done (bit2); bit1 is dma_busy
  }
  if (!(rd(REG_STATUS) & (1u << 2))) return 2;
  if (rd(REG_DMA_BYTES) != 128) return 3;

  wr(REG_GEMM_WADDR, 0);
  wr(REG_GEMM_ACT_LO, 0x01010101u);
  wr(REG_GEMM_ACT_HI, 0x01010101u);
  wr(REG_GEMM_SCALE, 256);
  wr(REG_GEMM_CMD, 0b011); // valid + clear
  wr(REG_GEMM_WADDR, 1); wr(REG_GEMM_CMD, 0b101); // valid + add
  wr(REG_GEMM_WADDR, 2); wr(REG_GEMM_CMD, 0b101);
  wr(REG_GEMM_WADDR, 3); wr(REG_GEMM_CMD, 0b101);
  if ((int32_t)rd(REG_GEMM_ACC) != 32) return 4;

  wr(REG_PT_IDX, 1);
  wr(REG_PT_PHYS, 0x1000);
  wr(REG_PT_WE, 1);
  wr(REG_KV_K_BASE, 0);
  wr(REG_KV_V_BASE, 0);
  wr(REG_KV_REQ_HT, (16u << 8) | 0u); // token=16, head=0
  wr(REG_KV_REQ_CTRL, 0b110); // valid, K, int8
  if (rd(REG_KV_ADDR) != 0x00001000u) return 5;
  if ((rd(REG_KV_BYTES) & 0xFFFFu) != 8u) return 6;

  wr(REG_ATTN_CTX_LEN, 2);
  wr(REG_ATTN_SCALE, 256);
  wr(REG_ATTN_START, 1);
  for (int tok = 0; tok < 2; tok++) {
    for (int d = 0; d < 8; d++) {
      wr(REG_ATTN_QK, ((uint32_t)1 << 16) | (uint32_t)1); // k_hi:q_lo
      uint32_t feed = (1u << 2); // in_valid
      if (d == 7) feed |= (1u << 0);           // last_dim
      if (tok == 1 && d == 7) feed |= (1u << 1); // last_tok
      wr(REG_ATTN_FEED, feed);
    }
  }
  for (volatile int i = 0; i < 200000; i++) {
    if (rd(REG_ATTN_STATUS) & 0x2) break; // done
  }
  if (!(rd(REG_ATTN_STATUS) & 0x2)) return 7;
  if ((int32_t)rd(REG_ATTN_SCORE) != 8) return 8;

  return 0;
}
