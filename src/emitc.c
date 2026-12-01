/* Write a program as a C file: compiled bytecode as static data plus a main
 * that rebuilds it and runs it on libquillwort. Nothing of the program's
 * source is needed at run time; the runtime's JIT still applies. */
#include <stdlib.h>

#include "ast.h"
#include "image.h"
#include "tools.h"

typedef struct Out {
  FILE *f;
  Value code_ids, value_ids; /* tables: object -> index */
  int ncodes, nvalues;
} Out;

static int emit_code(Out *o, Code *c);

static int remember(Out *o, Value v) {
  table_set(o->value_ids, v, mkfix(o->nvalues));
  return o->nvalues++;
}

static void emit_bytes(FILE *f, const char *s, size_t n) {
  fputc('"', f);
  for (size_t i = 0; i < n; i++) {
    unsigned char ch = (unsigned char)s[i];
    if (ch < 32 || ch > 126 || ch == '"' || ch == '\\' || ch == '?') fprintf(f, "\\%03o", ch);
    else fputc(ch, f);
  }
  fputc('"', f);
}
static void emit_text(Out *o, const char *op, int id, Value string) {
  size_t n;
  char *s = string_to_utf8(string, &n);
  fprintf(o->f, "  V[%d] = %s(", id, op);
  emit_bytes(o->f, s, n);
  fprintf(o->f, ", %zu);\n", n);
  free(s);
}

/* Emit statements that build v; returns its index in the value array. */
static int emit_value(Out *o, Value v) {
  Value *known = is_ptr(v) ? table_find(o->value_ids, v) : NULL;
  if (known) return (int)fix(*known);
  if (!is_ptr(v)) {
    int id = o->nvalues++;
    fprintf(o->f, "  V[%d] = %lluull;\n", id, (unsigned long long)v);
    return id;
  }
  int id;
  switch (obj(v)->type) {
    case T_SYMBOL: emit_text(o, "image_symbol", id = remember(o, v), sym_name(v)); return id;
    case T_STRING: emit_text(o, "image_string", id = remember(o, v), v); return id;
    case T_FLONUM:
      id = remember(o, v);
      fprintf(o->f, "  V[%d] = image_flonum(%lluull);\n", id, (unsigned long long)obj(v)->f[0]);
      return id;
    case T_BIGNUM: case T_RATIO: case T_COMPLEX: {
      char *s = value_to_cstr(v, true);
      id = remember(o, v);
      fprintf(o->f, "  V[%d] = image_number(\"%s\");\n", id, s);
      free(s);
      return id;
    }
    case T_BYTES:
      id = remember(o, v);
      fprintf(o->f, "  V[%d] = image_bytes(", id);
      emit_bytes(o->f, (char *)bytes_data(v), bytes_len(v));
      fprintf(o->f, ", %llu);\n", (unsigned long long)bytes_len(v));
      return id;
    case T_CLOSURE: {
      id = remember(o, v); /* before the code: groups refer to themselves */
      fprintf(o->f, "  V[%d] = image_closure();\n", id);
      int code = emit_code(o, closure_code(v));
      fprintf(o->f, "  image_set_closure(V[%d], C[%d]);\n", id, code);
      return id;
    }
    case T_CODE: {
      int code = emit_code(o, (Code *)obj(v)->f[0]);
      id = remember(o, v);
      fprintf(o->f, "  V[%d] = C[%d]->self;\n", id, code);
      return id;
    }
    case T_CELL: {
      Value name = obj(v)->f[1], d = env_lookup(core_env, name);
      int n = emit_value(o, name);
      id = remember(o, v);
      fprintf(o->f, "  V[%d] = image_cell(V[%d], %d);\n", id, n, d == v);
      return id;
    }
    case T_PAIR: {
      int a = emit_value(o, car(v)), d = emit_value(o, cdr(v));
      id = remember(o, v);
      fprintf(o->f, "  V[%d] = cons(V[%d], V[%d]);\n", id, a, d);
      return id;
    }
    case T_VECTOR: {
      id = remember(o, v);
      fprintf(o->f, "  V[%d] = make_vector(%u, V_FALSE);\n", id, obj(v)->size);
      for (uint32_t i = 0; i < obj(v)->size; i++) {
        int e = emit_value(o, obj(v)->f[i]);
        fprintf(o->f, "  set_field(V[%d], %u, V[%d]);\n", id, i, e);
      }
      return id;
    }
    case T_PRIM:
      id = remember(o, v);
      fprintf(o->f, "  V[%d] = image_prim(\"%s\");\n", id, prims[obj(v)->f[0]].name);
      return id;
    case T_ENV:
      id = remember(o, v);
      fprintf(o->f, "  V[%d] = repl_env();\n", id);
      return id;
    default: error_msg("emit-c", "constant cannot be written", v);
  }
}

static int emit_code(Out *o, Code *c) {
  Value *known = table_find(o->code_ids, c->self);
  if (known) return (int)fix(*known);
  int id = o->ncodes++;
  table_set(o->code_ids, c->self, mkfix(id));
  int name = emit_value(o, c->name);
  fprintf(o->f, "  C[%d] = image_code(V[%d], %d, %d, %d, %d, %d);\n", id, name, c->ninsns, c->nconsts,
          c->nslots, c->nparams, c->rest);
  fprintf(o->f, "  { static const Insn code[] = {");
  for (int i = 0; i < c->ninsns; i++) {
    Insn *x = &c->insns[i];
    fprintf(o->f, "%s{%d,%d,%d,%d,%d},", i % 6 ? "" : "\n    ", x->op, x->n, x->a, x->b, x->c);
  }
  fprintf(o->f, "};\n    memcpy(C[%d]->insns, code, sizeof code); }\n", id);
  for (int i = 0; i < c->nconsts; i++) {
    int k = emit_value(o, c->consts[i]);
    fprintf(o->f, "  C[%d]->consts[%d] = V[%d];\n", id, i, k);
  }
  return id;
}

bool emit_c(const char *source, const char *path) {
  FILE *f = path && *path ? fopen(path, "w") : NULL;
  if (!source || !f) {
    fprintf(stderr, "quillwort: usage: --emit-c OUT.c FILE\n");
    return false;
  }
  vm.escape_ready = true;
  if (setjmp(vm.escape)) {
    char *s = value_to_cstr(vm.pending, false);
    fprintf(stderr, "quillwort: %s\n", s);
    free(s);
    fclose(f);
    return false;
  }
  Out o = {f, make_table(TABLE_EQ), make_table(TABLE_EQ), 0, 0};
  fputs("/* Generated by quillwort --emit-c. Link with libquillwort.a -lm. */\n#include \"image.h\"\n"
        "static Value *V;\nstatic Code **C;\n", f);
  int forms = 0;
  current_file = cstr(source);
  for (Value l = read_file_forms(source, false); l != V_NIL; l = cdr(l), forms++) {
    Value thunk = compile_form(car(l), repl_env());
    fprintf(f, "static int form%d(void) {\n", forms);
    int id = emit_value(&o, thunk);
    fprintf(f, "  return %d;\n}\n", id);
  }
  fprintf(f, "int main(int argc, char **argv) {\n  static int (*const forms[])(void) = {");
  for (int i = 0; i < forms; i++) fprintf(f, "form%d,", i);
  fprintf(f, "0};\n  return image_main(argc, argv, forms, %d, %d, &V, &C);\n}\n", o.nvalues, o.ncodes);
  vm.escape_ready = false;
  return fclose(f) == 0;
}
