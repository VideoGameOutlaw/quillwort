/* Closure conversion and bytecode generation. Closures are flat; a closure
 * without free variables is allocated once, at compile time. */
#include <stdlib.h>

#include "ast.h"
#include "bytecode.h"

bool debug_code;

typedef struct LoopCtx {
  Node *lam;
  int *entries, nentries, cap; /* jumps waiting for the header address */
  int header;                  /* -1 until emitted */
  bool tail;
  int dest;
} LoopCtx;

typedef struct Fn {
  struct Fn *up;
  int id;
  Insn *insns;
  uint32_t *lines;
  int n, cap;
  Value *consts;
  int nconsts, consts_cap;
  int top, max;
  Var **captured;
  int ncaptured;
  uint32_t loc;
  Value *names;
  int names_cap;
} Fn;

static int fn_counter;
static struct { const char *name; int op, argc; } const prim_ops[] = {
    {"+", OP_ADD, 2}, {"-", OP_SUB, 2}, {"*", OP_MUL, 2}, {"/", OP_DIV, 2}, {"<", OP_LT, 2},
    {"<=", OP_LE, 2}, {">", OP_GT, 2}, {">=", OP_GE, 2}, {"=", OP_NUMEQ, 2}, {"eq?", OP_EQ, 2},
    {"not", OP_NOT, 1}, {"null?", OP_NULLP, 1}, {"pair?", OP_PAIRP, 1}, {"cons", OP_CONS, 2},
    {"car", OP_CAR, 1}, {"cdr", OP_CDR, 1}, {"vector-ref", OP_VREF, 2}, {"vector-length", OP_VLEN, 1}};
static int8_t *prim_map; /* prim index -> prim_ops index, or -1 */

static int op_for_prim(int prim, int argc) {
  if (!prim_map) {
    prim_map = malloc((size_t)nprims);
    for (int i = 0; i < nprims; i++) {
      prim_map[i] = -1;
      for (size_t k = 0; k < sizeof prim_ops / sizeof prim_ops[0]; k++)
        if (!strcmp(prims[i].name, prim_ops[k].name)) prim_map[i] = (int8_t)k;
    }
  }
  int k = prim_map[prim];
  return k >= 0 && prim_ops[k].argc == argc ? prim_ops[k].op : -1;
}

/* --- emission -------------------------------------------------------------------- */
_Noreturn static void too_big(void) {
  error_kind("syntax", "compile", "procedure too large", V_NIL);
}

static int emit(Fn *f, int op, int n, int a, int b, int c) {
  if (f->n == f->cap) {
    f->cap = f->cap ? f->cap * 2 : 64;
    f->insns = realloc(f->insns, (size_t)f->cap * sizeof *f->insns);
    f->lines = realloc(f->lines, (size_t)f->cap * sizeof *f->lines);
  }
  if (f->n >= 65000) too_big();
  f->insns[f->n] = (Insn){(uint8_t)op, (uint8_t)n, (uint16_t)a, (uint16_t)b, (uint16_t)c};
  f->lines[f->n] = f->loc;
  return f->n++;
}
static void patch(Fn *f, int at) { f->insns[at].c = (uint16_t)f->n; }

static int constant(Fn *f, Value v) {
  int from = f->nconsts > 64 ? f->nconsts - 64 : 0;
  for (int i = from; i < f->nconsts; i++)
    if (f->consts[i] == v) return i;
  if (f->nconsts == f->consts_cap) {
    f->consts_cap = f->consts_cap ? f->consts_cap * 2 : 16;
    f->consts = realloc(f->consts, (size_t)f->consts_cap * sizeof *f->consts);
  }
  if (f->nconsts >= 65000) too_big();
  f->consts[f->nconsts] = v;
  return f->nconsts++;
}

static int alloc_slots(Fn *f, int n) {
  int s = f->top;
  f->top += n;
  if (f->top > f->max) f->max = f->top;
  if (f->max > 60000) too_big();
  return s;
}
static int temp(Fn *f) { return alloc_slots(f, 1); }

static void name_slot(Fn *f, int slot, Value name) {
  while (slot >= f->names_cap) {
    int cap = f->names_cap ? f->names_cap * 2 : 16;
    f->names = realloc(f->names, (size_t)cap * sizeof *f->names);
    for (int i = f->names_cap; i < cap; i++) f->names[i] = V_FALSE;
    f->names_cap = cap;
  }
  f->names[slot] = name;
}

static void bind_slot(Fn *f, Var *v, int slot) {
  v->owner = f->id;
  v->slot = slot;
  name_slot(f, slot, v->name);
}
/* box an assigned variable whose raw value sits in its slot */
static void box_if_assigned(Fn *f, Var *v) {
  if (v->sets) emit(f, OP_BOX, 0, v->slot, v->slot, 0);
}

/* --- variables -------------------------------------------------------------------- */
static int raw_slot(Fn *f, Var *v, int want) { /* slot holding the value or its box */
  if (v->owner == f->id) return v->slot;
  for (int i = 0; i < f->ncaptured; i++)
    if (f->captured[i] == v) {
      int t = want >= 0 ? want : temp(f);
      emit(f, OP_FREE, 0, t, i, 0);
      return t;
    }
  fprintf(stderr, "quillwort: internal error: variable without a location\n");
  abort();
}

static void load_const(Fn *f, Value v, int dest) {
  if (is_fix(v) && fix(v) >= -32768 && fix(v) <= 32767) emit(f, OP_LOADI, 0, dest, (uint16_t)fix(v), 0);
  else emit(f, OP_LOADK, 0, dest, constant(f, v), 0);
}

static int var_value(Fn *f, Var *v, int want) {
  if (v->fixed) {
    int t = want >= 0 ? want : temp(f);
    load_const(f, v->fixed, t);
    return t;
  }
  if (!v->sets) return raw_slot(f, v, want);
  int t = want >= 0 ? want : temp(f);
  int s = raw_slot(f, v, t);
  emit(f, OP_UNBOX, 0, t, s, 0);
  return t;
}

/* --- expressions ------------------------------------------------------------------- */
static void cg_to(Fn *f, Node *n, int dest);
static void cg_effect(Fn *f, Node *n);
static void cg_tail(Fn *f, Node *n);
static int cg_test(Fn *f, Node *n, bool sense, int *jumps, int count);
static void compile_lambda(Fn *up, Node *lam, Var **captured, int ncaptured, Value closure);

static int cg_value(Fn *f, Node *n) { /* a slot holding the value, maybe a variable's */
  if (n->type == N_LOCAL) return var_value(f, n->var, -1);
  int t = temp(f);
  cg_to(f, n, t);
  return t;
}

static Value static_closure(void) {
  return MKOBJ(T_CLOSURE, V_FALSE, mkfix(0));
}

static void cg_closure(Fn *f, Node *lam, int dest) {
  Var **fv;
  int n = free_vars(lam, &fv);
  if (n == 0) {
    Value c = static_closure();
    compile_lambda(f, lam, NULL, 0, c);
    load_const(f, c, dest);
    return;
  }
  if (n > 255) too_big();
  int saved = f->top, base = alloc_slots(f, n);
  for (int i = 0; i < n; i++) {
    int s = raw_slot(f, fv[i], base + i);
    if (s != base + i) emit(f, OP_MOVE, 0, base + i, s, 0);
  }
  Value c = static_closure();
  compile_lambda(f, lam, fv, n, c);
  emit(f, OP_CLOSURE, n, dest, constant(f, obj(c)->f[0]), base);
  f->top = saved;
}

/* bind a group of mutually recursive procedures */
static void cg_fix(Fn *f, Node *n) {
  int nv = n->nvars;
  Var ***fv = ast_alloc((size_t)nv * sizeof *fv);
  int *nfv = ast_alloc((size_t)nv * sizeof *nfv);
  bool all_static = true;
  for (int i = 0; i < nv; i++) {
    nfv[i] = free_vars(n->kids[i], &fv[i]);
    if (nfv[i] > 255) too_big();
    for (int j = 0; j < nfv[i]; j++) {
      bool member = false;
      for (int k = 0; k < nv; k++) member |= fv[i][j] == n->vars[k];
      all_static &= member;
    }
  }
  if (all_static) {
    for (int i = 0; i < nv; i++) n->vars[i]->fixed = static_closure();
    for (int i = 0; i < nv; i++) compile_lambda(f, n->kids[i], NULL, 0, n->vars[i]->fixed);
    return;
  }
  for (int i = 0; i < nv; i++) bind_slot(f, n->vars[i], temp(f));
  int saved = f->top;
  for (int i = 0; i < nv; i++) {
    int base = alloc_slots(f, nfv[i]);
    for (int j = 0; j < nfv[i]; j++) {
      bool later = false; /* not created yet: patched below */
      for (int k = i; k < nv; k++) later |= fv[i][j] == n->vars[k];
      if (later) {
        emit(f, OP_LOADI, 0, base + j, 0, 0);
      } else {
        int s = raw_slot(f, fv[i][j], base + j);
        if (s != base + j) emit(f, OP_MOVE, 0, base + j, s, 0);
      }
    }
    Value c = static_closure();
    compile_lambda(f, n->kids[i], fv[i], nfv[i], c);
    emit(f, OP_CLOSURE, nfv[i], n->vars[i]->slot, constant(f, obj(c)->f[0]), base);
    f->top = saved;
  }
  for (int i = 0; i < nv; i++)
    for (int j = 0; j < nfv[i]; j++)
      for (int k = i; k < nv; k++)
        if (fv[i][j] == n->vars[k]) emit(f, OP_CLOSURE_SET, 0, n->vars[i]->slot, j, n->vars[k]->slot);
}

static bool mentions(Node *n, Var *v) {
  if (n->var == v) return true;
  for (int i = 0; i < n->n; i++)
    if (mentions(n->kids[i], v)) return true;
  return false;
}

static void cg_loop_jump(Fn *f, Node *n, LoopCtx *l) {
  int nv = l->lam->nvars, saved = f->top;
  int *from = ast_alloc((size_t)(nv + 1) * sizeof *from);
  for (int i = 0; i < nv; i++) {
    Node *arg = n->kids[i + 1];
    Var *p = l->lam->vars[i];
    bool used_later = p->sets > 0;
    for (int k = i + 1; k < nv && !used_later; k++) used_later = mentions(n->kids[k + 1], p);
    for (int k = 0; k < i && !used_later; k++) used_later = from[k] == p->slot;
    if (arg->type == N_LOCAL && arg->var == p && !p->sets) {
      from[i] = p->slot;
    } else if (!used_later) {
      cg_to(f, arg, p->slot);
      from[i] = p->slot;
    } else {
      from[i] = temp(f);
      cg_to(f, arg, from[i]);
    }
  }
  for (int i = 0; i < nv; i++)
    if (from[i] != l->lam->vars[i]->slot) emit(f, OP_MOVE, 0, l->lam->vars[i]->slot, from[i], 0);
  f->top = saved;
  int j = emit(f, OP_JMP, 0, 0, 0, l->header);
  if (l->header < 0) {
    if (l->nentries == l->cap) {
      l->cap = l->cap ? l->cap * 2 : 4;
      l->entries = realloc(l->entries, (size_t)l->cap * sizeof *l->entries);
    }
    l->entries[l->nentries++] = j;
  }
}

static void cg_loop(Fn *f, Node *n, int dest, bool tail) {
  LoopCtx l = {.lam = n->kids[0], .header = -1, .tail = tail, .dest = dest};
  Node *lam = n->kids[0];
  int saved = f->top;
  for (int i = 0; i < lam->nvars; i++) bind_slot(f, lam->vars[i], temp(f));
  n->vars[0]->loop = &l;
  int inner = f->top;
  if (tail) cg_tail(f, n->kids[1]);
  else cg_to(f, n->kids[1], dest);
  f->top = inner;
  int skip = -1;
  bool direct = n->kids[1]->type == N_CALL && n->kids[1]->kids[0]->var == n->vars[0];
  if (!tail && !direct) skip = emit(f, OP_JMP, 0, 0, 0, 0);
  if (l.nentries && l.entries[l.nentries - 1] == f->n - 1 && skip < 0) {
    f->n--; /* the last entry jump falls through */
    l.nentries--;
  }
  for (int i = 0; i < l.nentries; i++) patch(f, l.entries[i]);
  free(l.entries);
  l.header = f->n;
  f->loc = n->loc;
  emit(f, OP_LOOP, 0, 0, 0, 0);
  for (int i = 0; i < lam->nvars; i++) box_if_assigned(f, lam->vars[i]);
  if (tail) cg_tail(f, lam->kids[0]);
  else cg_to(f, lam->kids[0], dest);
  f->top = saved;
  if (skip >= 0) patch(f, skip);
}

static int cg_frame(Fn *f, Node *n) { /* operator and arguments into a new frame */
  int argc = n->n - 1;
  if (argc > 250) too_big();
  int base = alloc_slots(f, argc + SLOT_ARG0);
  for (int i = 1; i <= argc; i++) {
    int saved = f->top;
    cg_to(f, n->kids[i], base + SLOT_ARG0 + i - 1);
    f->top = saved;
  }
  cg_to(f, n->kids[0], base + SLOT_CLOSURE);
  return base;
}

static void step(Fn *f, uint32_t loc) {
  if (!loc) return;
  f->loc = loc;
  if (debug_code) emit(f, OP_STEP, 0, 0, 0, 0);
}

static void cg_prim(Fn *f, Node *n, int dest) {
  int saved = f->top, op = op_for_prim(n->prim, n->n);
  const char *name = prims[n->prim].name;
  if (n->loc) f->loc = n->loc;
  if (op >= 0) {
    Node *a = n->kids[0], *b = n->n > 1 ? n->kids[1] : NULL;
    if (op == OP_ADD && a->type == N_CONST) { Node *t = a; a = b; b = t; }
    if ((op == OP_ADD || op == OP_SUB) && b->type == N_CONST && is_fix(b->val) &&
        fix(b->val) > -32768 && fix(b->val) < 32767) {
      int64_t k = fix(b->val);
      int s = cg_value(f, a);
      emit(f, OP_ADDI, 0, dest, s, (uint16_t)(op == OP_ADD ? k : -k));
    } else {
      int s = cg_value(f, a), t = b ? cg_value(f, b) : 0;
      emit(f, op, 0, dest, s, t);
    }
  } else if (!strcmp(name, "vector-set!") || !strcmp(name, "%record-set!") ||
             !strcmp(name, "%record-ref") || !strcmp(name, "%record-is?") ||
             !strcmp(name, "set-car!") || !strcmp(name, "set-cdr!")) {
    int s[4];
    bool rec = name[1] == 'r';
    bool indexed = rec && n->n > 2;
    if (indexed && (n->kids[2]->type != N_CONST || !is_fix(n->kids[2]->val) || fix(n->kids[2]->val) > 255))
      error_kind("syntax", "compile", "record field index must be constant", V_NIL);
    for (int i = 0; i < n->n; i++) s[i] = indexed && i == 2 ? 0 : cg_value(f, n->kids[i]);
    int idx = indexed ? (int)fix(n->kids[2]->val) : 0;
    if (!strcmp(name, "vector-set!")) emit(f, OP_VSET, 0, s[2], s[0], s[1]);
    else if (!strcmp(name, "%record-set!")) emit(f, OP_RECSET, idx, s[3], s[0], s[1]);
    else if (!strcmp(name, "%record-ref")) emit(f, OP_RECREF, idx, dest, s[0], s[1]);
    else if (!strcmp(name, "%record-is?")) emit(f, OP_RECIS, 0, dest, s[0], s[1]);
    else emit(f, name[5] == 'a' ? OP_SETCAR : OP_SETCDR, 0, s[0], s[1], 0);
    if (name[n->n ? strlen(name) - 1 : 0] == '!') load_const(f, V_UNSPEC, dest);
  } else {
    if (n->n > 250) too_big();
    int base = alloc_slots(f, n->n);
    for (int i = 0; i < n->n; i++) {
      int t = f->top;
      cg_to(f, n->kids[i], base + i);
      f->top = t;
    }
    emit(f, OP_PRIM, n->n, dest, base, n->prim);
  }
  f->top = saved;
}

static void cg_let_inits(Fn *f, Node *n) {
  int nv = n->nvars;
  int first = alloc_slots(f, nv);
  for (int i = 0; i < nv; i++) {
    int saved = f->top;
    cg_to(f, n->kids[i], first + i);
    f->top = saved;
  }
  for (int i = 0; i < nv; i++) {
    bind_slot(f, n->vars[i], first + i);
    box_if_assigned(f, n->vars[i]);
  }
}

static void cg_global_store(Fn *f, Node *n) {
  int saved = f->top, s = cg_value(f, n->kids[0]);
  emit(f, n->type == N_DEFGLOBAL ? OP_DEFGLOBAL : OP_SETGLOBAL, 0, s, constant(f, n->val), 0);
  f->top = saved;
}
static void cg_set(Fn *f, Node *n) {
  int saved = f->top, s = cg_value(f, n->kids[0]), b = raw_slot(f, n->var, -1);
  emit(f, OP_SETBOX, 0, b, s, 0);
  f->top = saved;
}

static void cg_to(Fn *f, Node *n, int dest) {
  int saved = f->top;
  switch (n->type) {
    case N_CONST: load_const(f, n->val, dest); break;
    case N_LOCAL: {
      int s = var_value(f, n->var, dest);
      if (s != dest) emit(f, OP_MOVE, 0, dest, s, 0);
      break;
    }
    case N_SETLOCAL: cg_set(f, n); load_const(f, V_UNSPEC, dest); break;
    case N_GLOBAL: emit(f, OP_GLOBAL, 0, dest, constant(f, n->val), 0); break;
    case N_SETGLOBAL: case N_DEFGLOBAL: cg_global_store(f, n); load_const(f, V_UNSPEC, dest); break;
    case N_IF: {
      int jumps[64], count = cg_test(f, n->kids[0], false, jumps, 0);
      cg_to(f, n->kids[1], dest);
      int end = emit(f, OP_JMP, 0, 0, 0, 0);
      for (int i = 0; i < count; i++) patch(f, jumps[i]);
      cg_to(f, n->kids[2], dest);
      patch(f, end);
      break;
    }
    case N_LAMBDA: cg_closure(f, n, dest); break;
    case N_SEQ:
      for (int i = 0; i < n->n - 1; i++) cg_effect(f, n->kids[i]);
      cg_to(f, n->kids[n->n - 1], dest);
      break;
    case N_CALL: {
      if (n->kids[0]->type == N_LOCAL && n->kids[0]->var->loop) {
        cg_loop_jump(f, n, n->kids[0]->var->loop);
        break;
      }
      step(f, n->loc);
      uint32_t loc = f->loc;
      int base = cg_frame(f, n);
      f->loc = loc;
      emit(f, OP_CALL, n->n - 1, dest, base, 0);
      break;
    }
    case N_PRIM: cg_prim(f, n, dest); break;
    case N_LET:
      cg_let_inits(f, n);
      cg_to(f, n->kids[n->nvars], dest);
      break;
    case N_FIX:
      cg_fix(f, n);
      cg_to(f, n->kids[n->nvars], dest);
      break;
    case N_LOOP: cg_loop(f, n, dest, false); break;
  }
  f->top = saved;
}

static void cg_effect(Fn *f, Node *n) {
  int saved = f->top;
  switch (n->type) {
    case N_CONST: case N_LOCAL: case N_LAMBDA: break;
    case N_SETLOCAL: cg_set(f, n); break;
    case N_SETGLOBAL: case N_DEFGLOBAL: cg_global_store(f, n); break;
    case N_SEQ:
      for (int i = 0; i < n->n; i++) cg_effect(f, n->kids[i]);
      break;
    default: cg_to(f, n, temp(f));
  }
  f->top = saved;
}

static void cg_tail(Fn *f, Node *n) {
  int saved = f->top;
  switch (n->type) {
    case N_IF: {
      int jumps[64], count = cg_test(f, n->kids[0], false, jumps, 0);
      cg_tail(f, n->kids[1]);
      for (int i = 0; i < count; i++) patch(f, jumps[i]);
      cg_tail(f, n->kids[2]);
      break;
    }
    case N_SEQ:
      for (int i = 0; i < n->n - 1; i++) cg_effect(f, n->kids[i]);
      cg_tail(f, n->kids[n->n - 1]);
      break;
    case N_LET:
      cg_let_inits(f, n);
      cg_tail(f, n->kids[n->nvars]);
      break;
    case N_FIX:
      cg_fix(f, n);
      cg_tail(f, n->kids[n->nvars]);
      break;
    case N_LOOP: cg_loop(f, n, -1, true); break;
    case N_CALL: {
      if (n->kids[0]->type == N_LOCAL && n->kids[0]->var->loop) {
        cg_loop_jump(f, n, n->kids[0]->var->loop);
        break;
      }
      step(f, n->loc);
      uint32_t loc = f->loc;
      int base = cg_frame(f, n);
      f->loc = loc;
      emit(f, OP_TAILCALL, n->n - 1, 0, base, 0);
      break;
    }
    default: emit(f, OP_RET, 0, cg_value(f, n), 0, 0);
  }
  f->top = saved;
}

/* Jump when the test's truth equals `sense`; returns the patch list length. */
static int cg_test(Fn *f, Node *n, bool sense, int *jumps, int count) {
  int saved = f->top, op = -1, s = 0, t = 0;
  if (n->type == N_PRIM) {
    switch (op_for_prim(n->prim, n->n)) {
      case OP_LT: op = OP_JLT; break;
      case OP_LE: op = OP_JLE; break;
      case OP_GT: op = OP_JGT; break;
      case OP_GE: op = OP_JGE; break;
      case OP_NUMEQ: op = OP_JNUM; break;
      case OP_EQ: op = OP_JEQ; break;
      case OP_NULLP: op = OP_JNULL; break;
      case OP_PAIRP: op = OP_JPAIR; break;
      case OP_NOT: return cg_test(f, n->kids[0], !sense, jumps, count);
      default: break;
    }
  }
  if (n->loc) f->loc = n->loc;
  if (n->type == N_IF && count < 30) {
    Node *a = n->kids[0], *b = n->kids[1], *c = n->kids[2];
    if (!sense && c->type == N_CONST && !truthy(c->val)) { /* (and a b) */
      count = cg_test(f, a, false, jumps, count);
      return cg_test(f, b, false, jumps, count);
    }
  }
  if (op >= 0) {
    s = cg_value(f, n->kids[0]);
    if (n->n > 1) t = cg_value(f, n->kids[1]);
    jumps[count++] = emit(f, op, sense, s, t, 0);
  } else {
    s = cg_value(f, n);
    jumps[count++] = emit(f, sense ? OP_JT : OP_JF, sense, s, 0, 0);
  }
  f->top = saved;
  return count;
}

/* --- procedures ---------------------------------------------------------------------- */
static Code *code_list;

Code *new_code(void) {
  Code *c = calloc(1, sizeof *c);
  c->name = c->file = V_FALSE;
  c->next = code_list;
  code_list = c;
  Obj *o = alloc(T_CODE, 1);
  o->f[0] = (Value)c;
  c->self = mkptr(o);
  return c;
}

void vm_visit_code(Obj *o, Visitor visit) {
  Code *c = (Code *)o->f[0];
  for (int i = 0; i < c->nconsts; i++) visit(&c->consts[i]);
  visit(&c->name);
  visit(&c->file);
  if (c->local_names)
    for (int i = 0; i < c->nslots; i++) visit(&c->local_names[i]);
}

void vm_sweep_codes(bool major) {
  (void)major;
  for (Code **p = &code_list; *p;) {
    Code *c = *p;
    if (gc_resolve_weak(&c->self)) {
      p = &c->next;
      continue;
    }
    *p = c->next;
    free(c->insns), free(c->consts), free(c->feedback), free(c->lines);
    free(c->live), free(c->local_names), free(c->osr);
    free(c);
  }
}

static void compile_lambda(Fn *up, Node *lam, Var **captured, int ncaptured, Value closure) {
  Fn f = {.up = up, .id = ++fn_counter, .captured = captured, .ncaptured = ncaptured};
  f.top = f.max = SLOT_ARG0 + lam->nvars;
  f.loc = lam->loc;
  for (int i = 0; i < lam->nvars; i++) {
    bind_slot(&f, lam->vars[i], SLOT_ARG0 + i);
    box_if_assigned(&f, lam->vars[i]);
  }
  cg_tail(&f, lam->kids[0]);
  Code *c = new_code();
  c->insns = f.insns;
  c->lines = f.lines;
  c->ninsns = f.n;
  c->consts = f.consts;
  c->nconsts = f.nconsts;
  c->nslots = f.max;
  c->nparams = lam->nvars - lam->rest;
  c->rest = lam->rest;
  c->name = lam->val ? lam->val : V_FALSE;
  c->file = lam->file ? lam->file : current_file;
  c->feedback = calloc((size_t)f.n, 1);
  if (f.names || f.max) name_slot(&f, f.max, V_FALSE);
  c->local_names = f.names;
  obj(closure)->f[0] = c->self;
  obj(closure)->f[1] = (Value)c;
}

Value compile_thunk(Node *body, Value name) {
  Node *lam = new_node(N_LAMBDA, 1, body->loc);
  lam->kids[0] = body;
  lam->val = name;
  Value c = static_closure();
  compile_lambda(NULL, lam, NULL, 0, c);
  return c;
}

/* --- compile-time primitives ------------------------------------------------------------ */
static Value p_disassemble(int n, Value *a) {
  (void)n;
  if (!is_closure(a[0])) type_error("disassemble", "compiled procedure", a[0]);
  StrBuf b = {0};
  disassemble(&b, closure_code(a[0]));
  return sb_finish(&b);
}
static const Prim table[] = {{"%disassemble", p_disassemble, 1, 1, 0}};
void init_codegen_prims(void);
void init_codegen_prims(void) { ADD_PRIMS(table); }
