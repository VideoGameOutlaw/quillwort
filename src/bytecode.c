/* Instruction metadata, liveness and the disassembler. */
#include "bytecode.h"

#include <stdlib.h>

const char *const op_names[] = {
#define X(name, fmt) #name,
    OPCODES(X)
#undef X
};
static const char *const op_formats[] = {
#define X(name, fmt) fmt,
    OPCODES(X)
#undef X
};

static void add_use(InsnInfo *o, int slot) { o->uses[o->nuses++] = slot; }

void insn_info(const Insn *i, InsnInfo *o) {
  *o = (InsnInfo){.def = -1, .target = -1, .falls = true};
  for (const char *f = op_formats[i->op]; *f; f++) {
    if (*f == 'a') o->def = i->a;
    if (*f == 'A') add_use(o, i->a);
    if (*f == 'b' || *f == 'B') add_use(o, i->b);
    if (*f == 'c' || *f == 'C') add_use(o, i->c);
    if (*f == 'j') o->target = i->c;
    if (*f == 'p') o->range = i->b, o->range_len = i->n;
  }
  switch (i->op) {
    case OP_JMP: case OP_RET: o->falls = false; break;
    case OP_TAILCALL: o->falls = false; /* fall through */
    case OP_CALL: o->range = i->b + SLOT_CLOSURE, o->range_len = i->n + 1; break;
    case OP_CLOSURE: o->range = i->c, o->range_len = i->n; break;
    case OP_CLOSURE_SET: o->nuses = 0, add_use(o, i->a), add_use(o, i->c); break;
    default: break;
  }
}

#define BIT(s, i) ((s)[(i) / 64] >> ((i) % 64) & 1)

/* live[pc] = slots whose value is needed at the start of pc */
void compute_liveness(Code *c) {
  if (c->live) return;
  int w = c->live_words = (c->nslots + 63) / 64;
  uint64_t *live = calloc((size_t)(c->ninsns + 1) * (size_t)w, 8);
  bool changed = true;
  while (changed) {
    changed = false;
    for (int pc = c->ninsns - 1; pc >= 0; pc--) {
      InsnInfo in;
      insn_info(&c->insns[pc], &in);
      uint64_t set[1024];
      for (int k = 0; k < w; k++) {
        set[k] = in.falls ? live[(pc + 1) * w + k] : 0;
        if (in.target >= 0) set[k] |= live[in.target * w + k];
      }
      if (in.def >= 0) set[in.def / 64] &= ~(1ull << in.def % 64);
      for (int k = 0; k < in.nuses; k++) set[in.uses[k] / 64] |= 1ull << in.uses[k] % 64;
      for (int k = 0; k < in.range_len; k++)
        set[(in.range + k) / 64] |= 1ull << (in.range + k) % 64;
      if (memcmp(set, live + pc * w, (size_t)w * 8)) {
        memcpy(live + pc * w, set, (size_t)w * 8);
        changed = true;
      }
    }
  }
  c->live = live;
}

void disassemble(StrBuf *b, Code *c) {
  char *name = value_to_cstr(c->name, true);
  sb_printf(b, "; %s: %d params%s, %d slots, %d instructions\n", name, c->nparams,
            c->rest ? " + rest" : "", c->nslots, c->ninsns);
  free(name);
  for (int pc = 0; pc < c->ninsns; pc++) {
    Insn *i = &c->insns[pc];
    sb_printf(b, "%4d  %-12s", pc, op_names[i->op]);
    const char *sep = " ";
    for (const char *f = op_formats[i->op]; *f; f++) {
      sb_puts(b, sep);
      sep = ", ";
      char *s;
      switch (*f) {
        case 'a': case 'A': sb_printf(b, "r%d", i->a); break;
        case 'b': case 'B': sb_printf(b, "r%d", i->op == OP_CLOSURE_SET ? i->c : i->b); break;
        case 'c': case 'C': sb_printf(b, "r%d", i->c); break;
        case 'i': sb_printf(b, "%d", i->op == OP_ADDI ? (int16_t)i->c : (int16_t)i->b); break;
        case 'j': sb_printf(b, "-> %d%s", i->c, i->op == OP_JMP ? "" : i->n ? " if true" : " if false"); break;
        case 'k': {
          Value k = c->consts[i->b];
          if (has_type(k, T_CELL)) k = obj(k)->f[1];
          s = has_type(k, T_CODE) ? strdup("code") : value_to_cstr(k, true);
          if (strlen(s) > 40) strcpy(s + 37, "...");
          sb_puts(b, s);
          free(s);
          break;
        }
        case 'p':
          if (i->op == OP_PRIM) sb_printf(b, "%s r%d..%d", prims[i->c].name, i->b, i->b + i->n - 1);
          else sb_printf(b, "frame r%d, %d args", i->b, i->n);
          break;
        default: break;
      }
    }
    if (i->op == OP_RECREF || i->op == OP_RECSET) sb_printf(b, " field %d", i->n);
    if (c->lines && c->lines[pc]) sb_printf(b, "   ; line %u", c->lines[pc] >> 12);
    if (c->feedback && c->feedback[pc])
      sb_printf(b, "   ; saw%s%s%s", c->feedback[pc] & FB_FIX ? " fixnum" : "",
                c->feedback[pc] & FB_FLO ? " flonum" : "", c->feedback[pc] & FB_OTHER ? " other" : "");
    sb_puts(b, "\n");
  }
  if (!c->native) return;
  sb_printf(b, "; native code: %u bytes at %p, %d deoptimisations\n", c->native_size,
            (void *)c->native_base, c->deopts);
  for (uint32_t i = 0; i < c->native_size; i++)
    sb_printf(b, "%s%02x", i % 24 ? " " : i ? "\n      " : "      ", c->native_base[i]);
  sb_puts(b, "\n");
}
