/* Forward type inference seeded by interpreter feedback, webs (connected live
 * ranges of a slot) by union-find, and linear scan over the webs. */
#include "jit_analysis.h"

#include <stdlib.h>

enum { GPR_CALLEE = 4, GPR_ALL = 10, XMM_REGS = 14 };
/* callee-saved first: they survive calls to C */
static const uint8_t gprs[GPR_ALL] = {3, 5, 14, 15, 6, 7, 8, 9, 10, 11};

static int find(Analysis *a, int x) {
  while (a->web[x] != x) x = a->web[x] = a->web[a->web[x]];
  return x;
}
static void join_webs(Analysis *a, int x, int y) {
  x = find(a, x);
  y = find(a, y);
  if (x != y) a->web[x < y ? y : x] = x < y ? x : y;
}

NumMode num_mode(Analysis *a, int pc) {
  Insn *i = &a->code->insns[pc];
  uint8_t fb = a->code->feedback[pc];
  if (!fb) return NUM_COLD;
  bool jump = i->op >= OP_JLT && i->op <= OP_JNUM, cmp = jump || i->op >= OP_LT;
  int x = type_at(a, pc, jump ? i->a : i->b);
  int y = i->op == OP_ADDI ? K_SMALL : type_at(a, pc, jump ? i->b : i->c);
  if (fb == FB_FIX || (kind_fix(x) && kind_fix(y))) return i->op == OP_DIV ? NUM_GENERIC : NUM_FIX;
  if (fb & ~(FB_FLO | FB_MIXED)) return NUM_GENERIC;
  /* a fixnum operand is converted when the other side is (or is guarded to be)
   * a flonum; comparisons must stay exact, so only small constants qualify */
  bool xfix = kind_fix(x), yfix = kind_fix(y);
  if (cmp) return (xfix && x != K_SMALL) || (yfix && y != K_SMALL) ||
                  (fb != FB_FLO && !xfix && !yfix) ? NUM_GENERIC : NUM_FLO;
  if (i->op == OP_DIV && yfix) return NUM_GENERIC; /* exact zero divisors raise */
  if (fb == FB_FLO || xfix || yfix) return NUM_FLO;
  return NUM_GENERIC;
}

int inline_prim(Analysis *a, int pc) {
  static int ids[6];
  Insn *i = &a->code->insns[pc];
  if (!ids[0]) {
    ids[IP_SQRT] = find_prim("sqrt");
    ids[IP_INEXACT] = find_prim("inexact");
    ids[IP_QUOTIENT] = find_prim("quotient");
    ids[IP_REMAINDER] = find_prim("remainder");
    ids[IP_MODULO] = find_prim("modulo");
    ids[0] = 1;
  }
  if (i->op != OP_PRIM) return IP_NONE;
  int t = i->n ? type_at(a, pc, i->b) : 0;
  if (i->c == ids[IP_SQRT]) return kind_flo(t) ? IP_SQRT : IP_NONE;
  if (i->c == ids[IP_INEXACT]) return kind_flo(t) || kind_fix(t) ? IP_INEXACT : IP_NONE;
  for (int k = IP_QUOTIENT; k <= IP_MODULO; k++)
    if (i->c == ids[k]) return k;
  return IP_NONE;
}

bool calls_c(Analysis *a, int pc) {
  Insn *i = &a->code->insns[pc];
  switch (i->op) {
    case OP_PRIM: {
      int k = inline_prim(a, pc);
      return k != IP_SQRT && k != IP_INEXACT;
    }
    case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV: case OP_ADDI:
    case OP_JLT: case OP_JLE: case OP_JGT: case OP_JGE: case OP_JNUM:
    case OP_LT: case OP_LE: case OP_GT: case OP_GE: case OP_NUMEQ:
      return num_mode(a, pc) == NUM_GENERIC;
    default: return false;
  }
}

/* --- types ----------------------------------------------------------------------- */
static void transfer(Analysis *a, int pc, uint8_t *t) {
  Insn *i = &a->code->insns[pc];
  int result = K_ANY;
#define REFINE(slot, k) do { if (t[slot] & (k)) t[slot] &= (k); else t[slot] = (k); } while (0)
  switch (i->op) {
    case OP_MOVE: result = t[i->b]; break;
    case OP_LOADI: result = K_SMALL; break;
    case OP_LOADK: {
      Value v = a->code->consts[i->b];
      result = is_fix(v) ? K_FIX : is_flo(v) ? K_FLO : is_pair(v) ? K_PAIR : is_vector(v) ? K_VEC : K_OTHER;
      break;
    }
    case OP_CLOSURE: case OP_BOX: case OP_EQ: case OP_NOT: case OP_NULLP: case OP_PAIRP:
    case OP_LT: case OP_LE: case OP_GT: case OP_GE: case OP_NUMEQ: case OP_RECIS:
      result = K_OTHER;
      break;
    case OP_CONS: result = K_PAIR; break;
    case OP_CAR: case OP_CDR: REFINE(i->b, K_PAIR); break;
    case OP_SETCAR: case OP_SETCDR: REFINE(i->a, K_PAIR); break;
    case OP_VREF: REFINE(i->b, K_VEC); REFINE(i->c, K_FIX | K_SMALL); break;
    case OP_VSET: REFINE(i->b, K_VEC); REFINE(i->c, K_FIX | K_SMALL); break;
    case OP_VLEN: REFINE(i->b, K_VEC); result = K_FIX; break;
    case OP_PRIM: {
      int k = inline_prim(a, pc);
      if (k == IP_SQRT || k == IP_INEXACT) result = K_FLO;
      break;
    }
    default: break;
  }
  bool cmp_jump = i->op >= OP_JLT && i->op <= OP_JNUM;
  bool arith = (i->op >= OP_ADD && i->op <= OP_ADDI) || (i->op >= OP_LT && i->op <= OP_NUMEQ);
  if (cmp_jump || arith) {
    NumMode m = num_mode(a, pc);
    int x = cmp_jump ? i->a : i->b, y = cmp_jump ? i->b : i->op == OP_ADDI ? -1 : i->c;
    bool keeps = arith && i->op >= OP_LT;
    if (m == NUM_FIX) {
      REFINE(x, K_FIX | K_SMALL);
      if (y >= 0) REFINE(y, K_FIX | K_SMALL);
      if (!keeps) result = K_FIX;
    } else if (m == NUM_FLO) {
      if (!kind_fix(t[x])) REFINE(x, K_FLO);
      if (y >= 0 && !kind_fix(t[y])) REFINE(y, K_FLO);
      if (!keeps) result = K_FLO;
    } else if (!keeps) {
      result = K_ANY & ~K_PAIR & ~K_VEC;
    }
  }
  InsnInfo in;
  insn_info(i, &in);
  if (in.def >= 0) t[in.def] = (uint8_t)result;
}

static bool is_cold(Analysis *a, int pc) {
  Insn *i = &a->code->insns[pc];
  bool num = (i->op >= OP_JLT && i->op <= OP_JNUM) || (i->op >= OP_ADD && i->op <= OP_NUMEQ);
  return num && a->code->feedback[pc] == 0;
}

static bool flow_into(Analysis *a, int pc, const uint8_t *t) {
  uint8_t *into = a->types + pc * a->slots;
  bool changed = !a->reachable[pc];
  a->reachable[pc] = 1;
  for (int s = 0; s < a->slots; s++) {
    uint8_t v = live_at(a, pc, s) ? into[s] | t[s] : 0;
    if ((v & K_SMALL) && (v & ~K_SMALL)) v |= K_FIX;
    if (v != into[s]) into[s] = v, changed = true;
  }
  return changed;
}

/* Iterate to a fixpoint. Types only grow, but the modes derived from them may
 * change while they do, so a final pass checks stability by construction. */
static void infer(Analysis *a) {
  uint8_t *t = malloc((size_t)a->slots);
  memset(t, K_ANY, (size_t)a->slots);
  flow_into(a, 0, t);
  for (bool changed = true; changed;) {
    changed = false;
    for (int pc = 0; pc < a->n; pc++) {
      if (!a->reachable[pc] || is_cold(a, pc)) continue;
      InsnInfo in;
      insn_info(&a->code->insns[pc], &in);
      memcpy(t, a->types + pc * a->slots, (size_t)a->slots);
      transfer(a, pc, t);
      if (in.falls) changed |= flow_into(a, pc + 1, t);
      if (in.target >= 0) changed |= flow_into(a, in.target, t);
    }
  }
  free(t);
}

/* --- webs and registers --------------------------------------------------------------- */
typedef struct Range { int web, start, end; bool scheme, c, flo; } Range;

static void link_edge(Analysis *a, int p, int q, int def) {
  for (int s = 0; s < a->slots; s++)
    if (live_at(a, q, s) && s != def) join_webs(a, p * a->slots + s, q * a->slots + s);
}

static int by_start(const void *x, const void *y) {
  const Range *a = x, *b = y;
  return a->start != b->start ? a->start - b->start : a->web - b->web;
}

static Range *collect_ranges(Analysis *a, int *count) {
  int total = a->n * a->slots, n = 0;
  int *index = malloc((size_t)total * sizeof *index);
  memset(index, 0xff, (size_t)total * sizeof *index);
  Range *r = NULL;
  int cap = 0;
  for (int pc = 0; pc < a->n; pc++) {
    if (!a->reachable[pc]) continue;
    InsnInfo in;
    insn_info(&a->code->insns[pc], &in);
    bool scheme = a->code->insns[pc].op == OP_CALL, c = calls_c(a, pc);
    for (int s = SLOT_ARG0; s < a->slots; s++) {
      if (!live_at(a, pc, s)) continue;
      int w = find(a, pc * a->slots + s);
      if (index[w] < 0) {
        if (n == cap) r = realloc(r, (size_t)(cap = cap ? cap * 2 : 64) * sizeof *r);
        index[w] = n;
        r[n++] = (Range){w, pc, pc, false, false, true};
      }
      Range *x = &r[index[w]];
      x->end = pc;
      if (type_at(a, pc, s) != K_FLO) x->flo = false;
      if ((scheme || c) && pc + 1 < a->n && live_at(a, pc + 1, s) && s != in.def) {
        x->scheme |= scheme;
        x->c |= c;
      }
      if (c && in.target >= 0 && live_at(a, in.target, s)) x->c = true;
    }
  }
  free(index);
  *count = n;
  return r;
}

static void linear_scan(Analysis *a) {
  int n;
  Range *r = collect_ranges(a, &n);
  if (n) qsort(r, (size_t)n, sizeof *r, by_start);
  int gpr_end[GPR_ALL], xmm_end[XMM_REGS];
  memset(gpr_end, 0xff, sizeof gpr_end);
  memset(xmm_end, 0xff, sizeof xmm_end);
  for (int i = 0; i < n; i++) {
    Loc l = {LOC_MEM, 0};
    if (r[i].flo && !r[i].scheme && !r[i].c) {
      for (int k = 0; k < XMM_REGS && l.kind == LOC_MEM; k++)
        if (xmm_end[k] < r[i].start) {
          xmm_end[k] = r[i].end;
          l = (Loc){LOC_XMM, (uint8_t)(k + 2)};
        }
    } else if (!r[i].scheme) {
      for (int k = r[i].c ? 0 : GPR_ALL - 1; l.kind == LOC_MEM && k >= 0 && k < GPR_ALL; k += r[i].c ? 1 : -1) {
        if (r[i].c && k >= GPR_CALLEE) break;
        if (gpr_end[k] < r[i].start) {
          gpr_end[k] = r[i].end;
          l = (Loc){LOC_GPR, gprs[k]};
        }
      }
    }
    a->locs[r[i].web] = l;
  }
  free(r);
}

Loc loc_at(Analysis *a, int pc, int slot) {
  if (!live_at(a, pc, slot)) return (Loc){LOC_NONE, 0};
  if (slot < SLOT_ARG0) return (Loc){LOC_MEM, 0};
  return a->locs[find(a, pc * a->slots + slot)];
}
Loc def_loc(Analysis *a, int pc) {
  InsnInfo in;
  insn_info(&a->code->insns[pc], &in);
  if (in.def < 0 || pc + 1 >= a->n || !a->reachable[pc + 1]) return (Loc){LOC_NONE, 0};
  return loc_at(a, pc + 1, in.def);
}

bool analyse(Analysis *a, Code *c) {
  *a = (Analysis){.code = c, .n = c->ninsns, .slots = c->nslots};
  if ((int64_t)a->n * a->slots > 3000000) return false;
  compute_liveness(c);
  size_t total = (size_t)a->n * (size_t)a->slots;
  a->types = calloc(total, 1);
  a->reachable = calloc((size_t)a->n + 1, 1);
  a->web = malloc(total * sizeof *a->web);
  a->locs = calloc(total, sizeof *a->locs);
  for (size_t i = 0; i < total; i++) a->web[i] = (int)i;
  infer(a);
  for (int pc = 0; pc < a->n; pc++) {
    if (!a->reachable[pc] || is_cold(a, pc)) continue;
    InsnInfo in;
    insn_info(&c->insns[pc], &in);
    if (in.falls) link_edge(a, pc, pc + 1, in.def);
    if (in.target >= 0) link_edge(a, pc, in.target, in.def);
  }
  linear_scan(a);
  return true;
}

void analysis_free(Analysis *a) {
  free(a->types);
  free(a->reachable);
  free(a->web);
  free(a->locs);
}
