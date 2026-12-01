/* A small x86-64 encoder: only the forms the compiler uses. */
#ifndef QW_X64_H
#define QW_X64_H

#include <stdint.h>
#include <string.h>

enum { RAX, RCX, RDX, RBX, RSP, RBP, RSI, RDI, R8, R9, R10, R11, R12, R13, R14, R15 };
enum { CC_O = 0, CC_NO, CC_B, CC_AE, CC_E, CC_NE, CC_BE, CC_A, CC_S, CC_NS, CC_P, CC_NP, CC_L, CC_GE, CC_LE, CC_G };

typedef struct Asm {
  uint8_t *buf;
  size_t n, cap;
  int overflow;
} Asm;

static inline void x_byte(Asm *a, int b) {
  if (a->n < a->cap) a->buf[a->n++] = (uint8_t)b;
  else a->overflow = 1;
}
static inline void x_u32(Asm *a, uint32_t v) {
  for (int i = 0; i < 4; i++) x_byte(a, (int)(v >> (8 * i)) & 255);
}
static inline void x_u64(Asm *a, uint64_t v) {
  x_u32(a, (uint32_t)v);
  x_u32(a, (uint32_t)(v >> 32));
}
static inline void x_rex(Asm *a, int w, int reg, int rm) {
  int rex = 0x40 | w << 3 | (reg >> 3) << 2 | rm >> 3;
  x_byte(a, rex);
}
/* modrm for [base + disp32]; base may be any register */
static inline void x_mem(Asm *a, int reg, int base, int32_t disp) {
  x_byte(a, 0x80 | (reg & 7) << 3 | (base & 7));
  if ((base & 7) == RSP) x_byte(a, 0x24);
  x_u32(a, (uint32_t)disp);
}
static inline void x_rr(Asm *a, int reg, int rm) { x_byte(a, 0xc0 | (reg & 7) << 3 | (rm & 7)); }

/* 64 bit register forms: op is the "r, r/m" opcode */
static inline void x_op_rr(Asm *a, int op, int dst, int src) { x_rex(a, 1, dst, src), x_byte(a, op), x_rr(a, dst, src); }
static inline void x_op_rm(Asm *a, int op, int reg, int base, int32_t d) { x_rex(a, 1, reg, base), x_byte(a, op), x_mem(a, reg, base, d); }
static inline void x_mov(Asm *a, int dst, int src) { if (dst != src) x_op_rr(a, 0x8b, dst, src); }
static inline void x_load(Asm *a, int dst, int base, int32_t d) { x_op_rm(a, 0x8b, dst, base, d); }
static inline void x_store(Asm *a, int base, int32_t d, int src) { x_op_rm(a, 0x89, src, base, d); }
static inline void x_lea(Asm *a, int dst, int base, int32_t d) { x_op_rm(a, 0x8d, dst, base, d); }
static inline void x_imm(Asm *a, int dst, uint64_t v) {
  if ((int64_t)v == (int32_t)v) {
    x_rex(a, 1, 0, dst), x_byte(a, 0xc7), x_rr(a, 0, dst), x_u32(a, (uint32_t)v);
  } else {
    x_rex(a, 1, 0, dst), x_byte(a, 0xb8 | (dst & 7)), x_u64(a, v);
  }
}
/* group 1 arithmetic with a 32 bit immediate: ext 0 add, 4 and, 5 sub, 7 cmp */
static inline void x_alu_imm(Asm *a, int ext, int reg, int32_t v) {
  x_rex(a, 1, 0, reg), x_byte(a, 0x81), x_rr(a, ext, reg), x_u32(a, (uint32_t)v);
}
static inline void x_cmp_mem_imm(Asm *a, int base, int32_t d, int32_t v) {
  x_rex(a, 1, 0, base), x_byte(a, 0x81), x_mem(a, 7, base, d), x_u32(a, (uint32_t)v);
}
static inline void x_store_imm(Asm *a, int base, int32_t d, int32_t v) {
  x_rex(a, 1, 0, base), x_byte(a, 0xc7), x_mem(a, 0, base, d), x_u32(a, (uint32_t)v);
}
static inline void x_cmp_byte(Asm *a, int base, int32_t d, int v) {
  x_rex(a, 0, 0, base), x_byte(a, 0x80), x_mem(a, 7, base, d), x_byte(a, v);
}
static inline void x_test_imm8(Asm *a, int reg, int v) { /* low byte */
  x_rex(a, 0, 0, reg), x_byte(a, 0xf6), x_rr(a, 0, reg), x_byte(a, v);
}
static inline void x_dec_mem(Asm *a, int base, int32_t d) { x_rex(a, 1, 0, base), x_byte(a, 0xff), x_mem(a, 1, base, d); }
static inline void x_sar1(Asm *a, int reg) { x_rex(a, 1, 0, reg), x_byte(a, 0xd1), x_rr(a, 7, reg); }
static inline void x_shl1(Asm *a, int reg) { x_rex(a, 1, 0, reg), x_byte(a, 0xd1), x_rr(a, 4, reg); }
static inline void x_imul(Asm *a, int dst, int src) { x_rex(a, 1, dst, src), x_byte(a, 0x0f), x_byte(a, 0xaf), x_rr(a, dst, src); }
static inline void x_idiv(Asm *a, int reg) { x_byte(a, 0x48), x_byte(a, 0x99), x_rex(a, 1, 0, reg), x_byte(a, 0xf7), x_rr(a, 7, reg); }
static inline void x_jmp_reg(Asm *a, int reg) { x_rex(a, 0, 0, reg), x_byte(a, 0xff), x_rr(a, 4, reg); }
static inline void x_call_reg(Asm *a, int reg) { x_rex(a, 0, 0, reg), x_byte(a, 0xff), x_rr(a, 2, reg); }
static inline void x_push(Asm *a, int r) { x_rex(a, 0, 0, r), x_byte(a, 0x50 | (r & 7)); }
static inline void x_pop(Asm *a, int r) { x_rex(a, 0, 0, r), x_byte(a, 0x58 | (r & 7)); }
static inline void x_ret(Asm *a) { x_byte(a, 0xc3); }

/* branches return the offset of their rel32 for patching */
static inline size_t x_jmp(Asm *a) { return x_byte(a, 0xe9), x_u32(a, 0), a->n - 4; }
static inline size_t x_jcc(Asm *a, int cc) { return x_byte(a, 0x0f), x_byte(a, 0x80 | cc), x_u32(a, 0), a->n - 4; }
static inline size_t x_lea_rip(Asm *a, int dst) { /* patched with a label */
  return x_rex(a, 1, dst, 0), x_byte(a, 0x8d), x_byte(a, 0x05 | (dst & 7) << 3), x_u32(a, 0), a->n - 4;
}
static inline void x_patch(Asm *a, size_t at, size_t target) {
  if (a->overflow) return;
  int32_t rel = (int32_t)((int64_t)target - (int64_t)(at + 4));
  memcpy(a->buf + at, &rel, 4);
}
static inline void x_here(Asm *a, size_t at) { x_patch(a, at, a->n); }

/* scalar doubles: op 58 add, 5c sub, 59 mul, 5e div, 51 sqrt */
static inline void x_sd(Asm *a, int op, int dst, int src) {
  x_byte(a, 0xf2), x_rex(a, 0, dst, src), x_byte(a, 0x0f), x_byte(a, op), x_rr(a, dst, src);
}
static inline void x_movsd(Asm *a, int dst, int src) {
  if (dst != src) x_rex(a, 0, dst, src), x_byte(a, 0x0f), x_byte(a, 0x28), x_rr(a, dst, src); /* movaps */
}
static inline void x_loadsd(Asm *a, int dst, int base, int32_t d) {
  x_byte(a, 0xf2), x_rex(a, 0, dst, base), x_byte(a, 0x0f), x_byte(a, 0x10), x_mem(a, dst, base, d);
}
static inline void x_storesd(Asm *a, int base, int32_t d, int src) {
  x_byte(a, 0xf2), x_rex(a, 0, src, base), x_byte(a, 0x0f), x_byte(a, 0x11), x_mem(a, src, base, d);
}
static inline void x_ucomisd(Asm *a, int x, int y) {
  x_byte(a, 0x66), x_rex(a, 0, x, y), x_byte(a, 0x0f), x_byte(a, 0x2e), x_rr(a, x, y);
}
static inline void x_cvtsi2sd(Asm *a, int dst, int src) {
  x_byte(a, 0xf2), x_rex(a, 1, dst, src), x_byte(a, 0x0f), x_byte(a, 0x2a), x_rr(a, dst, src);
}
static inline void x_movq(Asm *a, int xmm, int reg) {
  x_byte(a, 0x66), x_rex(a, 1, xmm, reg), x_byte(a, 0x0f), x_byte(a, 0x6e), x_rr(a, xmm, reg);
}
static inline void x_xorpd(Asm *a, int r) {
  x_byte(a, 0x66), x_rex(a, 0, r, r), x_byte(a, 0x0f), x_byte(a, 0x57), x_rr(a, r, r);
}

#endif
