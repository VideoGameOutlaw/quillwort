/* Rebuild the static image of an emitted program and run it. The image is
 * pinned: every value in it is registered as a root. */
#include "image.h"

#include <stdlib.h>

#include "ast.h"
#include "bytecode.h"
#include "number.h"

void runtime_init(size_t nursery);
Value run_core(const char *name, int n, const Value *args, bool *ok);
extern char **program_argv;
extern int program_argc;

Value image_symbol(const char *s, size_t n) { return intern_string(string_from_utf8(s, n)); }
Value image_string(const char *s, size_t n) { return string_from_utf8(s, n); }
Value image_bytes(const char *s, size_t n) {
  Value b = make_bytes((int64_t)n);
  memcpy(bytes_data(b), s, n);
  return b;
}
Value image_flonum(uint64_t bits) {
  double d;
  memcpy(&d, &bits, 8);
  return mkflo(d);
}
Value image_number(const char *text) { return parse_number(text, strlen(text), 10); }
Value image_closure(void) { return MKOBJ(T_CLOSURE, V_FALSE, mkfix(0)); }
void image_set_closure(Value c, Code *code) {
  obj(c)->f[0] = code->self;
  obj(c)->f[1] = (Value)code;
  barrier(obj(c));
}
Value image_cell(Value name, int core) {
  return core ? env_cell(core_env, name) : MKOBJ(T_CELL, V_UNBOUND, name, mkfix(0));
}
Value image_prim(const char *name) { return cell_value(env_cell(core_env, intern(name))); }

Code *image_code(Value name, int ninsns, int nconsts, int nslots, int nparams, int rest) {
  Code *c = new_code();
  c->name = name;
  c->ninsns = ninsns;
  c->nconsts = nconsts;
  c->nslots = nslots;
  c->nparams = nparams;
  c->rest = rest;
  c->insns = calloc((size_t)ninsns, sizeof *c->insns);
  c->consts = calloc((size_t)nconsts + 1, sizeof *c->consts);
  c->feedback = calloc((size_t)ninsns, 1);
  c->lines = calloc((size_t)ninsns, sizeof *c->lines);
  return c;
}

int image_main(int argc, char **argv, int (*const *forms)(void), int nvalues, int ncodes,
               Value **values, Code ***codes) {
  vm.use_jit = true;
  runtime_init(4096u << 10);
  program_argc = argc;
  program_argv = argv;
  *values = calloc((size_t)nvalues + 1, sizeof **values);
  *codes = calloc((size_t)ncodes + 1, sizeof **codes);
  for (int i = 0; i < nvalues; i++) gc_add_root(&(*values)[i]);
  for (int i = 0; forms[i]; i++) {
    Value thunk = (*values)[forms[i]()];
    bool ok;
    Value r = run_core("%protected", 2, (Value[]){thunk, V_UNBOUND}, &ok);
    if (!ok || r == V_UNBOUND) return 70;
  }
  bool ok;
  Value t = V_TRUE;
  run_core("exit", 1, &t, &ok);
  return 0;
}
