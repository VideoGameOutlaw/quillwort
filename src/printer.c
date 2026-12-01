/* display and write, with datum labels for cycles and sharing. */
#include <stdlib.h>

#include "number.h"

typedef struct Out {
  StrBuf *b;
  bool write;
  Value marks; /* table: object -> #t (seen once) / fixnum label / #f pending */
  int next_label, depth;
} Out;

static void put(Out *o, Value v);

static bool plain_symbol(const char *s, size_t n) {
  if (n == 0 || (n == 1 && *s == '.')) return false;
  for (size_t i = 0; i < n; i++) {
    unsigned char ch = (unsigned char)s[i];
    if (ch <= ' ' || ch == 127 || strchr("()\";'`,|\\", ch)) return false;
  }
  return s[0] != '#' && parse_number(s, n, 10) == V_FALSE;
}

static void put_symbol(Out *o, Value v) {
  size_t n;
  char *s = string_to_utf8(sym_name(v), &n);
  if (!o->write || plain_symbol(s, n)) {
    sb_write(o->b, s, n);
  } else {
    sb_puts(o->b, "|");
    for (int64_t i = 0; i < str_len(sym_name(v)); i++) {
      uint32_t c = string_ref(sym_name(v), i);
      if (c == '|' || c == '\\') sb_printf(o->b, "\\%c", (int)c);
      else if (c < 32 || c == 127) sb_printf(o->b, "\\x%x;", c);
      else sb_char(o->b, c);
    }
    sb_puts(o->b, "|");
  }
  free(s);
}

static void put_string(Out *o, Value v) {
  int64_t n = str_len(v);
  if (o->write) sb_puts(o->b, "\"");
  for (int64_t i = 0; i < n; i++) {
    uint32_t c = string_ref(v, i);
    if (!o->write) sb_char(o->b, c);
    else if (c == '"' || c == '\\') sb_printf(o->b, "\\%c", (int)c);
    else if (c == '\n') sb_puts(o->b, "\\n");
    else if (c == '\t') sb_puts(o->b, "\\t");
    else if (c == '\r') sb_puts(o->b, "\\r");
    else if (c < 32 || c == 127) sb_printf(o->b, "\\x%x;", c);
    else sb_char(o->b, c);
  }
  if (o->write) sb_puts(o->b, "\"");
}

static void put_char(Out *o, uint32_t c) {
  static const struct { uint32_t c; const char *name; } names[] = {
      {7, "alarm"}, {8, "backspace"}, {127, "delete"}, {27, "escape"}, {10, "newline"},
      {0, "null"}, {13, "return"}, {32, "space"}, {9, "tab"}};
  if (!o->write) {
    sb_char(o->b, c);
    return;
  }
  sb_puts(o->b, "#\\");
  for (size_t i = 0; i < sizeof names / sizeof names[0]; i++)
    if (names[i].c == c) {
      sb_puts(o->b, names[i].name);
      return;
    }
  if (c < 32 || uc_whitespace(c)) sb_printf(o->b, "x%x", c);
  else sb_char(o->b, c);
}

/* Emit a label prefix or reference. Returns true when v is fully printed. */
static bool label(Out *o, Value v) {
  if (o->marks == V_FALSE) return false;
  Value *m = table_find(o->marks, v);
  if (!m || *m == V_TRUE) return false;
  if (is_fix(*m)) {
    sb_printf(o->b, "#%d#", (int)fix(*m));
    return true;
  }
  int n = o->next_label++;
  table_set(o->marks, v, mkfix(n));
  sb_printf(o->b, "#%d=", n);
  return false;
}

static bool needs_label(Out *o, Value v) {
  if (o->marks == V_FALSE) return false;
  Value *m = table_find(o->marks, v);
  return m && *m != V_TRUE;
}

static void put_list(Out *o, Value v) {
  if (is_symbol(car(v)) && is_pair(cdr(v)) && cddr(v) == V_NIL && !needs_label(o, cdr(v))) {
    static const char *const names[][2] = {{"quote", "'"}, {"quasiquote", "`"},
                                           {"unquote", ","}, {"unquote-splicing", ",@"}};
    for (int i = 0; i < 4; i++)
      if (car(v) == intern(names[i][0])) {
        sb_puts(o->b, names[i][1]);
        put(o, cadr(v));
        return;
      }
  }
  sb_puts(o->b, "(");
  put(o, car(v));
  for (v = cdr(v); is_pair(v) && !needs_label(o, v); v = cdr(v)) {
    sb_puts(o->b, " ");
    put(o, car(v));
  }
  if (v != V_NIL) {
    sb_puts(o->b, " . ");
    put(o, v);
  }
  sb_puts(o->b, ")");
}

static void put_named(Out *o, const char *kind, Value name) {
  sb_printf(o->b, "#<%s", kind);
  if (name != V_FALSE) {
    sb_puts(o->b, " ");
    put(o, name);
  }
  sb_puts(o->b, ">");
}

static void put_record(Out *o, Value v) {
  Value rtd = obj(v)->f[0], names = obj(rtd)->f[1];
  sb_puts(o->b, "#<");
  put(o, obj(rtd)->f[0]);
  for (uint32_t i = 1; i < obj(v)->size && is_pair(names); i++, names = cdr(names)) {
    sb_puts(o->b, " ");
    put(o, car(names));
    sb_puts(o->b, ": ");
    put(o, obj(v)->f[i]);
  }
  sb_puts(o->b, ">");
}

static void put_object(Out *o, Value v) {
  char *s;
  switch (obj(v)->type) {
    case T_PAIR: if (!label(o, v)) put_list(o, v); return;
    case T_VECTOR:
      if (label(o, v)) return;
      sb_puts(o->b, "#(");
      for (uint32_t i = 0; i < obj(v)->size; i++) {
        if (i) sb_puts(o->b, " ");
        put(o, obj(v)->f[i]);
      }
      sb_puts(o->b, ")");
      return;
    case T_BYTES:
      sb_puts(o->b, "#u8(");
      for (uint64_t i = 0; i < bytes_len(v); i++) sb_printf(o->b, i ? " %d" : "%d", bytes_data(v)[i]);
      sb_puts(o->b, ")");
      return;
    case T_FLONUM: case T_BIGNUM: case T_RATIO: case T_COMPLEX:
      s = number_to_cstr(v, 10);
      sb_puts(o->b, s);
      free(s);
      return;
    case T_STRING: put_string(o, v); return;
    case T_SYMBOL: put_symbol(o, v); return;
    case T_IDENT: put(o, obj(v)->f[0]); return;
    case T_CLOSURE: put_named(o, "procedure", closure_code(v)->name); return;
    case T_PRIM: sb_printf(o->b, "#<procedure %s>", prims[obj(v)->f[0]].name); return;
    case T_VALUES:
      for (uint32_t i = 0; i < obj(v)->size; i++) {
        if (i) sb_puts(o->b, "\n");
        put(o, obj(v)->f[i]);
      }
      return;
    case T_RECORD: if (!label(o, v)) put_record(o, v); return;
    case T_RTD: put_named(o, "record-type", obj(v)->f[0]); return;
    case T_KONT: sb_puts(o->b, "#<continuation>"); return;
    case T_PORT: sb_puts(o->b, "#<port>"); return;
    case T_PROMISE: sb_puts(o->b, "#<promise>"); return;
    case T_ENV: sb_puts(o->b, "#<environment>"); return;
    case T_TABLE: sb_printf(o->b, "#<hash-table (%d)>", (int)table_count(v)); return;
    case T_PARAM: sb_puts(o->b, "#<parameter>"); return;
    case T_WEAK: sb_puts(o->b, "#<weak-pair>"); return;
    case T_EPHEMERON: sb_puts(o->b, "#<ephemeron>"); return;
    case T_BOX: sb_puts(o->b, "#&"); put(o, obj(v)->f[0]); return;
    default: sb_printf(o->b, "#<object %d>", obj(v)->type);
  }
}

static void put(Out *o, Value v) {
  if (o->depth > 20000) {
    sb_puts(o->b, "...");
    return;
  }
  o->depth++;
  if (is_fix(v)) sb_printf(o->b, "%lld", (long long)fix(v));
  else if (is_char(v)) put_char(o, char_code(v));
  else if (is_ptr(v)) put_object(o, v);
  else
    switch (v) {
      case V_FALSE: sb_puts(o->b, "#f"); break;
      case V_TRUE: sb_puts(o->b, "#t"); break;
      case V_NIL: sb_puts(o->b, "()"); break;
      case V_EOF: sb_puts(o->b, "#<eof>"); break;
      case V_DEFAULT: sb_puts(o->b, "#<default>"); break;
      case V_UNBOUND: sb_puts(o->b, "#<unassigned>"); break;
      default: sb_puts(o->b, "#<unspecified>");
    }
  o->depth--;
}

static bool compound(Value v) {
  return is_pair(v) || is_vector(v) || has_type(v, T_RECORD);
}

/* Marks: #t seen, #f needs a label. Iterative on cdrs. With cycles_only the
 * `active` table holds the current path and only back edges earn a label. */
static void find_shared(Value v, Value marks, Value active, int depth) {
  Value path = V_NIL;
  while (compound(v) && depth < 20000) {
    Value *m = table_find(marks, v);
    if (m) {
      if (active == V_FALSE || table_find(active, v)) table_set(marks, v, V_FALSE);
      break;
    }
    table_set(marks, v, V_TRUE);
    if (active != V_FALSE) {
      table_set(active, v, V_TRUE);
      path = cons(v, path);
    }
    if (!is_pair(v)) {
      for (uint32_t i = 0; i < obj(v)->size; i++)
        if (is_ptr(obj(v)->f[i])) find_shared(obj(v)->f[i], marks, active, depth + 1);
      break;
    }
    find_shared(car(v), marks, active, depth + 1);
    v = cdr(v);
  }
  for (; path != V_NIL; path = cdr(path)) table_delete(active, car(path));
}

/* quick test: small acyclic data needs no tables */
static bool surely_tree(Value v, int *budget) {
  while (compound(v)) {
    if (--*budget < 0) return false;
    if (!is_pair(v)) {
      for (uint32_t i = 0; i < obj(v)->size; i++)
        if (!surely_tree(obj(v)->f[i], budget)) return false;
      return true;
    }
    if (!surely_tree(car(v), budget)) return false;
    v = cdr(v);
  }
  return true;
}

void print_value(StrBuf *b, Value v, bool write, int mode) {
  Out o = {b, write, V_FALSE, 0, 0};
  int budget = 2000;
  if (mode == PRINT_SHARED || (mode == PRINT_CYCLES && !surely_tree(v, &budget))) {
    o.marks = make_table(TABLE_EQ);
    find_shared(v, o.marks, mode == PRINT_SHARED ? V_FALSE : make_table(TABLE_EQ), 0);
  }
  put(&o, v);
}

char *value_to_cstr(Value v, bool write) {
  StrBuf b = {0};
  print_value(&b, v, write, PRINT_CYCLES);
  sb_write(&b, "", 1);
  return b.p;
}
