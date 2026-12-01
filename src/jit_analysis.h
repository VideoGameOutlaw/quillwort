/* Types, webs and register assignment for one bytecode procedure. */
#ifndef QW_JIT_ANALYSIS_H
#define QW_JIT_ANALYSIS_H

#include "bytecode.h"

/* Possible kinds of a value, as a bit set. K_SMALL: a constant fixnum. */
enum { K_FIX = 1, K_FLO = 2, K_PAIR = 4, K_VEC = 8, K_SMALL = 16, K_OTHER = 32, K_ANY = 63 };

typedef enum { LOC_NONE, LOC_MEM, LOC_GPR, LOC_XMM } LocKind;
typedef struct Loc { uint8_t kind, reg; } Loc;

typedef struct Analysis {
  Code *code;
  int n, slots;
  uint8_t *types;     /* [pc * slots + slot]: kinds at the start of pc */
  uint8_t *reachable;
  int *web;           /* union-find over (pc, slot) */
  Loc *locs;          /* per web representative */
} Analysis;

bool analyse(Analysis *a, Code *c);
void analysis_free(Analysis *a);
static inline uint8_t type_at(Analysis *a, int pc, int slot) { return a->types[pc * a->slots + slot]; }
Loc loc_at(Analysis *a, int pc, int slot); /* LOC_NONE when not live */
Loc def_loc(Analysis *a, int pc);          /* where instruction pc leaves its result */
static inline bool live_at(Analysis *a, int pc, int slot) {
  return a->code->live[(size_t)pc * (size_t)a->code->live_words + (size_t)slot / 64] >> (slot % 64) & 1;
}

/* What the compiler decided for a numeric instruction from its feedback. */
typedef enum { NUM_COLD, NUM_FIX, NUM_FLO, NUM_GENERIC } NumMode;
NumMode num_mode(Analysis *a, int pc);
enum InlinePrim { IP_NONE, IP_SQRT, IP_INEXACT, IP_QUOTIENT, IP_REMAINDER, IP_MODULO };
int inline_prim(Analysis *a, int pc);
bool calls_c(Analysis *a, int pc);

static inline bool kind_fix(int t) { return t && !(t & ~(K_FIX | K_SMALL)); }
static inline bool kind_flo(int t) { return t == K_FLO; }

#endif
