/* Register bytecode. Registers are frame slots; every instruction is 8 bytes:
 * op, n (8 bit), a, b, c (16 bit). Branch targets are absolute, in c. */
#ifndef QW_BYTECODE_H
#define QW_BYTECODE_H

#include "vm.h"

#define OPCODES(X)                                                             \
  X(NOP, "")                                                                   \
  X(MOVE, "ab")      /* a = b */                                               \
  X(LOADK, "ak")     /* a = consts[b] */                                       \
  X(LOADI, "ai")     /* a = fixnum (int16)b */                                 \
  X(GLOBAL, "ak")    /* a = value of cell consts[b] */                         \
  X(SETGLOBAL, "Ak") X(DEFGLOBAL, "Ak")                                        \
  X(FREE, "ai")      /* a = closure free variable b */                         \
  X(CLOSURE, "ak")   /* a = closure of consts[b], n captures from slot c */    \
  X(CLOSURE_SET, "Aib") /* closure a, free variable b = c */                   \
  X(BOX, "ab") X(UNBOX, "ab") X(SETBOX, "Ab")                                  \
  X(JMP, "j") X(JF, "Aj") X(JT, "Aj")                                          \
  X(JLT, "ABj") X(JLE, "ABj") X(JGT, "ABj") X(JGE, "ABj") X(JNUM, "ABj")       \
  X(JEQ, "ABj") X(JNULL, "Aj") X(JPAIR, "Aj") /* jump when the test equals n */ \
  X(LOOP, "")        /* loop header: safepoint and OSR entry */                \
  X(ADD, "abc") X(SUB, "abc") X(MUL, "abc") X(DIV, "abc")                      \
  X(ADDI, "abi")     /* a = b + (int16)c */                                    \
  X(LT, "abc") X(LE, "abc") X(GT, "abc") X(GE, "abc") X(NUMEQ, "abc")          \
  X(EQ, "abc") X(NOT, "ab") X(NULLP, "ab") X(PAIRP, "ab")                      \
  X(CONS, "abc") X(CAR, "ab") X(CDR, "ab") X(SETCAR, "Ab") X(SETCDR, "Ab")     \
  X(VREF, "abc") X(VSET, "ABC") X(VLEN, "ab")                                  \
  X(RECREF, "abc")   /* a = field n of b, checked against type c */            \
  X(RECSET, "ABC")   /* field n of b (type c) = a */                           \
  X(RECIS, "abc")                                                              \
  X(PRIM, "ap")      /* a = prims[c](n args from slot b) */                    \
  X(CALL, "ap") X(TAILCALL, "p") X(RET, "A") X(STEP, "")

enum Op {
#define X(name, fmt) OP_##name,
  OPCODES(X)
#undef X
  OP_COUNT
};

extern const char *const op_names[];

/* def: slot written or -1. Uses: up to 3 single slots plus one range. */
typedef struct InsnInfo {
  int def, nuses, uses[3], range, range_len;
  int target;        /* branch target or -1 */
  bool falls;        /* continues to pc + 1 */
} InsnInfo;

void insn_info(const Insn *i, InsnInfo *out);
void disassemble(StrBuf *b, Code *c);
void compute_liveness(Code *c);
Code *new_code(void);

#endif
