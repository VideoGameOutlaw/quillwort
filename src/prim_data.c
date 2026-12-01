/* Pairs, lists, symbols, vectors, records and the odds and ends. */
#include <stdlib.h>

#include "number.h"
#include "stack.h"

#define PRIM(name) static Value name(int n, Value *a)
#define UNUSED (void)n, (void)a

Value make_vector(int64_t n, Value fill) {
  Obj *o = alloc(T_VECTOR, (uint32_t)n);
  for (int64_t i = 0; i < n; i++) o->f[i] = fill;
  return mkptr(o);
}
Value make_bytes(int64_t n) {
  Obj *o = alloc(T_BYTES, (uint32_t)(1 + (n + 7) / 8));
  o->f[0] = (Value)n;
  return mkptr(o);
}
Value list_n(int n, const Value *v) {
  Value r = V_NIL;
  while (n--) r = cons(v[n], r);
  return r;
}
int64_t list_length(Value v) {
  int64_t n = 0;
  Value slow = v;
  for (; is_pair(v); v = cdr(v)) {
    if (++n % 2 == 0) {
      slow = cdr(slow);
      if (slow == v && n > 2) return -1;
    }
  }
  return v == V_NIL ? n : -1;
}
Value reverse_list(Value v) {
  Value r = V_NIL;
  for (; is_pair(v); v = cdr(v)) r = cons(car(v), r);
  return r;
}

static int64_t index_arg(const char *who, Value v, int64_t lo, int64_t hi) {
  if (!is_fix(v)) type_error(who, "index", v);
  if (fix(v) < lo || fix(v) > hi) error_kind("range", who, "index out of range", LIST(v));
  return fix(v);
}
/* optional start and end arguments a[i], a[i+1] */
static void range_args(const char *who, int n, Value *a, int i, int64_t len, int64_t *s, int64_t *e) {
  *e = n > i + 1 ? index_arg(who, a[i + 1], 0, len) : len;
  *s = n > i ? index_arg(who, a[i], 0, *e) : 0;
}

/* --- pairs and lists ------------------------------------------------------------ */
PRIM(p_cons) { UNUSED; return cons(a[0], a[1]); }
PRIM(p_car) { UNUSED; if (!is_pair(a[0])) type_error("car", "pair", a[0]); return car(a[0]); }
PRIM(p_cdr) { UNUSED; if (!is_pair(a[0])) type_error("cdr", "pair", a[0]); return cdr(a[0]); }
PRIM(p_set_car) { UNUSED; if (!is_pair(a[0])) type_error("set-car!", "pair", a[0]); set_field(a[0], 0, a[1]); return V_UNSPEC; }
PRIM(p_set_cdr) { UNUSED; if (!is_pair(a[0])) type_error("set-cdr!", "pair", a[0]); set_field(a[0], 1, a[1]); return V_UNSPEC; }
static Value cxr(const char *name, Value v) {
  for (size_t i = strlen(name) - 2; i > 0; i--) {
    if (!is_pair(v)) type_error(name, "pair", v);
    v = name[i] == 'a' ? car(v) : cdr(v);
  }
  return v;
}
#define CXR(X) PRIM(p_##X) { UNUSED; return cxr(#X, a[0]); }
#define EACH_CXR(X) X(caar) X(cadr) X(cdar) X(cddr) X(caaar) X(caadr) X(cadar) X(caddr) X(cdaar) \
  X(cdadr) X(cddar) X(cdddr) X(caaaar) X(caaadr) X(caadar) X(caaddr) X(cadaar) X(cadadr)         \
  X(caddar) X(cadddr) X(cdaaar) X(cdaadr) X(cdadar) X(cdaddr) X(cddaar) X(cddadr) X(cdddar) X(cddddr)
EACH_CXR(CXR)
PRIM(p_pairp) { UNUSED; return mkbool(is_pair(a[0])); }
PRIM(p_nullp) { UNUSED; return mkbool(a[0] == V_NIL); }
PRIM(p_listp) { UNUSED; return mkbool(list_length(a[0]) >= 0); }
PRIM(p_list) { return list_n(n, a); }
PRIM(p_make_list) {
  int64_t k = index_arg("make-list", a[0], 0, 1 << 28);
  Value r = V_NIL;
  while (k--) r = cons(n > 1 ? a[1] : V_UNSPEC, r);
  return r;
}
PRIM(p_length) {
  UNUSED;
  int64_t k = list_length(a[0]);
  if (k < 0) type_error("length", "list", a[0]);
  return mkfix(k);
}
static Value append2(Value x, Value y) {
  if (x == V_NIL) return y;
  if (list_length(x) < 0) type_error("append", "list", x);
  Value head = cons(car(x), V_NIL), tail = head;
  for (x = cdr(x); x != V_NIL; x = cdr(x)) {
    Value c = cons(car(x), V_NIL);
    set_field(tail, 1, c);
    tail = c;
  }
  set_field(tail, 1, y);
  return head;
}
PRIM(p_append) {
  if (n == 0) return V_NIL;
  Value r = a[n - 1];
  for (int i = n - 2; i >= 0; i--) r = append2(a[i], r);
  return r;
}
PRIM(p_reverse) {
  UNUSED;
  if (list_length(a[0]) < 0) type_error("reverse", "list", a[0]);
  return reverse_list(a[0]);
}
PRIM(p_list_tail) {
  UNUSED;
  Value l = a[0];
  for (int64_t k = index_arg("list-tail", a[1], 0, FIX_MAX); k-- > 0; l = cdr(l))
    if (!is_pair(l)) type_error("list-tail", "longer list", a[0]);
  return l;
}
PRIM(p_list_ref) {
  UNUSED;
  Value l = p_list_tail(2, a);
  if (!is_pair(l)) type_error("list-ref", "longer list", a[0]);
  return car(l);
}
PRIM(p_list_copy) {
  UNUSED;
  if (!is_pair(a[0])) return a[0];
  Value head = cons(car(a[0]), V_NIL), tail = head, l = cdr(a[0]);
  for (; is_pair(l); l = cdr(l)) {
    Value c = cons(car(l), V_NIL);
    set_field(tail, 1, c);
    tail = c;
  }
  set_field(tail, 1, l);
  return head;
}
#define MEMBER(NAME, SYM, EQ)                                                    \
  PRIM(NAME) {                                                                   \
    UNUSED;                                                                      \
    Value l = a[1];                                                              \
    for (; is_pair(l); l = cdr(l))                                               \
      if (EQ) return l;                                                          \
    if (l != V_NIL) type_error(SYM, "list", a[1]);                               \
    return V_FALSE;                                                              \
  }
MEMBER(p_memq, "memq", car(l) == a[0])
MEMBER(p_memv, "memv", eqv(a[0], car(l)))
MEMBER(p_member, "member", equal(a[0], car(l)))
#define ASSOC(NAME, SYM, EQ)                                                     \
  PRIM(NAME) {                                                                   \
    UNUSED;                                                                      \
    Value l = a[1];                                                              \
    for (; is_pair(l); l = cdr(l)) {                                             \
      Value e = car(l);                                                          \
      if (!is_pair(e)) type_error(SYM, "association list", a[1]);                \
      if (EQ) return e;                                                          \
    }                                                                            \
    if (l != V_NIL) type_error(SYM, "list", a[1]);                               \
    return V_FALSE;                                                              \
  }
ASSOC(p_assq, "assq", car(e) == a[0])
ASSOC(p_assv, "assv", eqv(a[0], car(e)))
ASSOC(p_assoc, "assoc", equal(a[0], car(e)))

/* --- symbols, booleans, predicates ------------------------------------------------ */
PRIM(p_symbolp) { UNUSED; return mkbool(is_symbol(a[0])); }
PRIM(p_symbol_to_string) { UNUSED; if (!is_symbol(a[0])) type_error("symbol->string", "symbol", a[0]); return sym_name(a[0]); }
PRIM(p_string_to_symbol) { UNUSED; if (!is_string(a[0])) type_error("string->symbol", "string", a[0]); return intern_string(a[0]); }
PRIM(p_gensym) { UNUSED; return gensym("g"); }
PRIM(p_not) { UNUSED; return mkbool(a[0] == V_FALSE); }
PRIM(p_booleanp) { UNUSED; return mkbool(a[0] == V_FALSE || a[0] == V_TRUE); }
PRIM(p_procedurep) {
  UNUSED;
  return mkbool(is_closure(a[0]) || is_prim(a[0]) || has_type(a[0], T_PARAM));
}
PRIM(p_eof) { UNUSED; return V_EOF; }
PRIM(p_eofp) { UNUSED; return mkbool(a[0] == V_EOF); }
PRIM(p_unspecified) { UNUSED; return V_UNSPEC; }

/* --- vectors ----------------------------------------------------------------------- */
#define NEED_VECTOR(who, v) if (!is_vector(v)) type_error(who, "vector", v)
PRIM(p_vectorp) { UNUSED; return mkbool(is_vector(a[0])); }
PRIM(p_make_vector) {
  return make_vector(index_arg("make-vector", a[0], 0, 1 << 29), n > 1 ? a[1] : V_UNSPEC);
}
PRIM(p_vector) {
  Value v = make_vector(n, V_FALSE);
  for (int i = 0; i < n; i++) obj(v)->f[i] = a[i];
  return v;
}
PRIM(p_vector_length) { UNUSED; NEED_VECTOR("vector-length", a[0]); return mkfix(obj(a[0])->size); }
PRIM(p_vector_ref) {
  UNUSED;
  NEED_VECTOR("vector-ref", a[0]);
  return obj(a[0])->f[index_arg("vector-ref", a[1], 0, (int64_t)obj(a[0])->size - 1)];
}
PRIM(p_vector_set) {
  UNUSED;
  NEED_VECTOR("vector-set!", a[0]);
  set_field(a[0], (int)index_arg("vector-set!", a[1], 0, (int64_t)obj(a[0])->size - 1), a[2]);
  return V_UNSPEC;
}
PRIM(p_vector_to_list) {
  int64_t s, e;
  NEED_VECTOR("vector->list", a[0]);
  range_args("vector->list", n, a, 1, obj(a[0])->size, &s, &e);
  return list_n((int)(e - s), obj(a[0])->f + s);
}
PRIM(p_list_to_vector) {
  UNUSED;
  int64_t k = list_length(a[0]);
  if (k < 0) type_error("list->vector", "list", a[0]);
  Value v = make_vector(k, V_FALSE), l = a[0];
  for (int64_t i = 0; i < k; i++, l = cdr(l)) obj(v)->f[i] = car(l);
  return v;
}
PRIM(p_vector_fill) {
  int64_t s, e;
  NEED_VECTOR("vector-fill!", a[0]);
  range_args("vector-fill!", n, a, 2, obj(a[0])->size, &s, &e);
  for (; s < e; s++) set_field(a[0], (int)s, a[1]);
  return V_UNSPEC;
}
PRIM(p_vector_copy) {
  int64_t s, e;
  NEED_VECTOR("vector-copy", a[0]);
  range_args("vector-copy", n, a, 1, obj(a[0])->size, &s, &e);
  Value v = make_vector(e - s, V_FALSE);
  memcpy(obj(v)->f, obj(a[0])->f + s, (size_t)(e - s) * 8);
  return v;
}
PRIM(p_vector_copy_to) {
  int64_t s, e;
  NEED_VECTOR("vector-copy!", a[0]);
  NEED_VECTOR("vector-copy!", a[2]);
  int64_t at = index_arg("vector-copy!", a[1], 0, obj(a[0])->size);
  range_args("vector-copy!", n, a, 3, obj(a[2])->size, &s, &e);
  if (at + e - s > (int64_t)obj(a[0])->size) error_kind("range", "vector-copy!", "target too small", V_NIL);
  memmove(obj(a[0])->f + at, obj(a[2])->f + s, (size_t)(e - s) * 8);
  barrier(obj(a[0]));
  return V_UNSPEC;
}
PRIM(p_vector_append) {
  int64_t total = 0;
  for (int i = 0; i < n; i++) {
    NEED_VECTOR("vector-append", a[i]);
    total += obj(a[i])->size;
  }
  Value v = make_vector(total, V_FALSE);
  total = 0;
  for (int i = 0; i < n; i++) {
    memcpy(obj(v)->f + total, obj(a[i])->f, obj(a[i])->size * 8ull);
    total += obj(a[i])->size;
  }
  return v;
}

/* --- bytevectors -------------------------------------------------------------------- */
#define NEED_BYTES(who, v) if (!is_bytes(v)) type_error(who, "bytevector", v)
static uint8_t byte_arg(const char *who, Value v) { return (uint8_t)index_arg(who, v, 0, 255); }
PRIM(p_bytesp) { UNUSED; return mkbool(is_bytes(a[0])); }
PRIM(p_make_bytes) {
  Value b = make_bytes(index_arg("make-bytevector", a[0], 0, 1ll << 32));
  memset(bytes_data(b), n > 1 ? byte_arg("make-bytevector", a[1]) : 0, bytes_len(b));
  return b;
}
PRIM(p_bytes) {
  Value b = make_bytes(n);
  for (int i = 0; i < n; i++) bytes_data(b)[i] = byte_arg("bytevector", a[i]);
  return b;
}
PRIM(p_bytes_length) { UNUSED; NEED_BYTES("bytevector-length", a[0]); return mkfix((int64_t)bytes_len(a[0])); }
PRIM(p_bytes_ref) {
  UNUSED;
  NEED_BYTES("bytevector-u8-ref", a[0]);
  return mkfix(bytes_data(a[0])[index_arg("bytevector-u8-ref", a[1], 0, (int64_t)bytes_len(a[0]) - 1)]);
}
PRIM(p_bytes_set) {
  UNUSED;
  NEED_BYTES("bytevector-u8-set!", a[0]);
  bytes_data(a[0])[index_arg("bytevector-u8-set!", a[1], 0, (int64_t)bytes_len(a[0]) - 1)] = byte_arg("bytevector-u8-set!", a[2]);
  return V_UNSPEC;
}
PRIM(p_bytes_copy) {
  int64_t s, e;
  NEED_BYTES("bytevector-copy", a[0]);
  range_args("bytevector-copy", n, a, 1, (int64_t)bytes_len(a[0]), &s, &e);
  Value b = make_bytes(e - s);
  memcpy(bytes_data(b), bytes_data(a[0]) + s, (size_t)(e - s));
  return b;
}
PRIM(p_bytes_copy_to) {
  int64_t s, e;
  NEED_BYTES("bytevector-copy!", a[0]);
  NEED_BYTES("bytevector-copy!", a[2]);
  int64_t at = index_arg("bytevector-copy!", a[1], 0, (int64_t)bytes_len(a[0]));
  range_args("bytevector-copy!", n, a, 3, (int64_t)bytes_len(a[2]), &s, &e);
  if (at + e - s > (int64_t)bytes_len(a[0])) error_kind("range", "bytevector-copy!", "target too small", V_NIL);
  memmove(bytes_data(a[0]) + at, bytes_data(a[2]) + s, (size_t)(e - s));
  return V_UNSPEC;
}
PRIM(p_bytes_append) {
  int64_t total = 0;
  for (int i = 0; i < n; i++) {
    NEED_BYTES("bytevector-append", a[i]);
    total += (int64_t)bytes_len(a[i]);
  }
  Value b = make_bytes(total);
  total = 0;
  for (int i = 0; i < n; i++) {
    memcpy(bytes_data(b) + total, bytes_data(a[i]), bytes_len(a[i]));
    total += (int64_t)bytes_len(a[i]);
  }
  return b;
}
PRIM(p_utf8_to_string) {
  int64_t s, e;
  NEED_BYTES("utf8->string", a[0]);
  range_args("utf8->string", n, a, 1, (int64_t)bytes_len(a[0]), &s, &e);
  return string_from_utf8((char *)bytes_data(a[0]) + s, (size_t)(e - s));
}
PRIM(p_string_to_utf8) {
  int64_t s, e;
  if (!is_string(a[0])) type_error("string->utf8", "string", a[0]);
  range_args("string->utf8", n, a, 1, str_len(a[0]), &s, &e);
  StrBuf b = {0};
  for (; s < e; s++) sb_char(&b, string_ref(a[0], s));
  Value v = make_bytes((int64_t)b.n);
  memcpy(bytes_data(v), b.p ? b.p : "", b.n);
  free(b.p);
  return v;
}

/* --- records, promises, parameters, weak references ----------------------------------- */
PRIM(p_make_rtd) { UNUSED; return MKOBJ(T_RTD, a[0], a[1], mkfix(list_length(a[1]))); }
PRIM(p_record) {
  Value r = mkobj(T_RECORD, n, a);
  return r;
}
#define CHECK_RECORD(who)                                           \
  if (!has_type(a[0], T_RECORD) || obj(a[0])->f[0] != a[1]) type_error(who, "record", a[0]); \
  int64_t i = index_arg(who, a[2], 1, (int64_t)obj(a[0])->size - 1)
PRIM(p_record_ref) { UNUSED; CHECK_RECORD("record accessor"); return obj(a[0])->f[i]; }
PRIM(p_record_set) { UNUSED; CHECK_RECORD("record modifier"); set_field(a[0], (int)i, a[3]); return V_UNSPEC; }
PRIM(p_record_is) { UNUSED; return mkbool(has_type(a[0], T_RECORD) && obj(a[0])->f[0] == a[1]); }
PRIM(p_recordp) { UNUSED; return mkbool(has_type(a[0], T_RECORD)); }
PRIM(p_record_type_name) {
  UNUSED;
  return has_type(a[0], T_RECORD) ? obj(obj(a[0])->f[0])->f[0] : V_FALSE;
}
/* T_PROMISE: f[0] shared box holding (done? . value or thunk) */
PRIM(p_make_promise) { UNUSED; return MKOBJ(T_PROMISE, cons(a[0], a[1])); }
PRIM(p_promisep) { UNUSED; return mkbool(has_type(a[0], T_PROMISE)); }
PRIM(p_promise_box) { UNUSED; if (!has_type(a[0], T_PROMISE)) type_error("force", "promise", a[0]); return obj(a[0])->f[0]; }
PRIM(p_promise_set_box) { UNUSED; set_field(a[0], 0, a[1]); return V_UNSPEC; }
PRIM(p_make_param) { UNUSED; return MKOBJ(T_PARAM, a[0], a[1]); }
PRIM(p_param_converter) { UNUSED; if (!has_type(a[0], T_PARAM)) type_error("parameterize", "parameter", a[0]); return obj(a[0])->f[1]; }
PRIM(p_params) { UNUSED; return vm.params; }
PRIM(p_set_params) { UNUSED; vm.params = a[0]; return V_UNSPEC; }
PRIM(p_handlers) { UNUSED; return vm.handlers; }
PRIM(p_set_handlers) { UNUSED; vm.handlers = a[0]; return V_UNSPEC; }
PRIM(p_winders) { UNUSED; return vm.winders; }
PRIM(p_set_winders) { UNUSED; vm.winders = a[0]; return V_UNSPEC; }
PRIM(p_values) { return vm_make_values(n, a); }
PRIM(p_values_to_list) {
  UNUSED;
  if (!has_type(a[0], T_VALUES)) return LIST(a[0]);
  return list_n((int)obj(a[0])->size, obj(a[0])->f);
}
PRIM(p_weak_cons) { UNUSED; return MKOBJ(T_WEAK, a[0], a[1]); }
PRIM(p_weakp) { UNUSED; return mkbool(has_type(a[0], T_WEAK)); }
PRIM(p_weak_car) { UNUSED; if (!has_type(a[0], T_WEAK)) type_error("weak-car", "weak pair", a[0]); return obj(a[0])->f[0]; }
PRIM(p_weak_cdr) { UNUSED; if (!has_type(a[0], T_WEAK)) type_error("weak-cdr", "weak pair", a[0]); return obj(a[0])->f[1]; }
PRIM(p_make_ephemeron) { UNUSED; return MKOBJ(T_EPHEMERON, a[0], a[1]); }
PRIM(p_ephemeronp) { UNUSED; return mkbool(has_type(a[0], T_EPHEMERON)); }
PRIM(p_ephemeron_key) { UNUSED; if (!has_type(a[0], T_EPHEMERON)) type_error("ephemeron-key", "ephemeron", a[0]); return obj(a[0])->f[0]; }
PRIM(p_ephemeron_value) { UNUSED; if (!has_type(a[0], T_EPHEMERON)) type_error("ephemeron-value", "ephemeron", a[0]); return obj(a[0])->f[1]; }
PRIM(p_finaliser) { UNUSED; return gc_register_finaliser(a[0], a[1]); }
PRIM(p_gc) { gc_request(n > 0 ? truthy(a[0]) : true); return V_UNSPEC; }
PRIM(p_gc_verify) { UNUSED; gc_verify_always = truthy(a[0]); return V_UNSPEC; }
PRIM(p_gc_stats) {
  UNUSED;
  return LIST(cons(intern("minor"), mkfix((int64_t)gc_stats.minor)),
              cons(intern("major"), mkfix((int64_t)gc_stats.major)),
              cons(intern("promoted-words"), mkfix((int64_t)gc_stats.promoted_words)),
              cons(intern("evacuated"), mkfix((int64_t)gc_stats.evacuated)),
              cons(intern("remembered"), mkfix((int64_t)gc_stats.remembered)),
              cons(intern("verified"), mkfix((int64_t)gc_stats.verified)),
              cons(intern("live-blocks"), mkfix((int64_t)gc_stats.live_blocks)),
              cons(intern("deopts"), mkfix((int64_t)vm.deopt_count)),
              cons(intern("jit-compiles"), mkfix((int64_t)vm.jit_compiles)));
}
PRIM(p_set_hook) {
  UNUSED;
  if (a[0] == mkfix(0)) vm.error_hook = a[1];
  else if (a[0] == mkfix(1)) vm.finaliser_hook = a[1];
  else vm.interrupt_hook = a[1];
  return V_UNSPEC;
}
static void push_trace(Code *c, int pc, Value *fp, void *ctx) {
  (void)fp;
  Value *out = ctx;
  if (list_length(*out) >= 60) return;
  uint32_t loc = pc >= 0 && pc < c->ninsns ? c->lines[pc] : 0;
  *out = cons(LIST(c->name, c->file, mkfix(loc >> 12), mkfix(loc & 4095)), *out);
}
Value vm_backtrace(void) {
  Value out = V_NIL;
  vm_walk(push_trace, &out);
  return reverse_list(out);
}
PRIM(p_backtrace) { UNUSED; return vm_backtrace(); }

#define CXR_ENTRY(X) {#X, p_##X, 1, 1, 0},
#define P1(name, fn) {name, fn, 1, 1, PF_PURE}
#define SPECIAL(k) (uint8_t)(PF_SPECIAL | (k) << 4)
PRIM(p_special) { UNUSED; error_msg("vm", "special primitive called directly", V_FALSE); }
static const Prim table[] = {
    {"cons", p_cons, 2, 2, 0}, {"car", p_car, 1, 1, 0}, {"cdr", p_cdr, 1, 1, 0},
    {"set-car!", p_set_car, 2, 2, 0}, {"set-cdr!", p_set_cdr, 2, 2, 0}, EACH_CXR(CXR_ENTRY)
    P1("pair?", p_pairp), P1("null?", p_nullp), {"list?", p_listp, 1, 1, 0},
    {"list", p_list, 0, -1, 0}, {"make-list", p_make_list, 1, 2, 0}, {"length", p_length, 1, 1, 0},
    {"append", p_append, 0, -1, 0}, {"reverse", p_reverse, 1, 1, 0},
    {"list-tail", p_list_tail, 2, 2, 0}, {"list-ref", p_list_ref, 2, 2, 0},
    {"list-copy", p_list_copy, 1, 1, 0}, {"memq", p_memq, 2, 2, 0}, {"memv", p_memv, 2, 2, 0},
    {"%member", p_member, 2, 2, 0}, {"assq", p_assq, 2, 2, 0}, {"assv", p_assv, 2, 2, 0},
    {"%assoc", p_assoc, 2, 2, 0}, P1("symbol?", p_symbolp),
    {"symbol->string", p_symbol_to_string, 1, 1, 0}, {"string->symbol", p_string_to_symbol, 1, 1, 0},
    {"%gensym", p_gensym, 0, 0, 0}, P1("not", p_not), P1("boolean?", p_booleanp),
    P1("procedure?", p_procedurep), {"eof-object", p_eof, 0, 0, 0}, P1("eof-object?", p_eofp),
    {"%unspecified", p_unspecified, 0, 0, 0}, P1("vector?", p_vectorp),
    {"make-vector", p_make_vector, 1, 2, 0}, {"vector", p_vector, 0, -1, 0},
    {"vector-length", p_vector_length, 1, 1, 0}, {"vector-ref", p_vector_ref, 2, 2, 0},
    {"vector-set!", p_vector_set, 3, 3, 0}, {"vector->list", p_vector_to_list, 1, 3, 0},
    {"list->vector", p_list_to_vector, 1, 1, 0}, {"vector-fill!", p_vector_fill, 2, 4, 0},
    {"vector-copy", p_vector_copy, 1, 3, 0}, {"vector-copy!", p_vector_copy_to, 3, 5, 0},
    {"vector-append", p_vector_append, 0, -1, 0}, P1("bytevector?", p_bytesp),
    {"make-bytevector", p_make_bytes, 1, 2, 0}, {"bytevector", p_bytes, 0, -1, 0},
    {"bytevector-length", p_bytes_length, 1, 1, 0}, {"bytevector-u8-ref", p_bytes_ref, 2, 2, 0},
    {"bytevector-u8-set!", p_bytes_set, 3, 3, 0}, {"bytevector-copy", p_bytes_copy, 1, 3, 0},
    {"bytevector-copy!", p_bytes_copy_to, 3, 5, 0}, {"bytevector-append", p_bytes_append, 0, -1, 0},
    {"utf8->string", p_utf8_to_string, 1, 3, 0}, {"string->utf8", p_string_to_utf8, 1, 3, 0},
    {"%make-rtd", p_make_rtd, 2, 2, 0}, {"%record", p_record, 1, -1, 0},
    {"%record-ref", p_record_ref, 3, 3, 0}, {"%record-set!", p_record_set, 4, 4, 0},
    {"%record-is?", p_record_is, 2, 2, 0}, P1("%record?", p_recordp),
    {"%record-type-name", p_record_type_name, 1, 1, 0}, {"%make-promise", p_make_promise, 2, 2, 0},
    P1("promise?", p_promisep), {"%promise-box", p_promise_box, 1, 1, 0},
    {"%promise-set-box!", p_promise_set_box, 2, 2, 0}, {"%make-parameter", p_make_param, 2, 2, 0},
    {"%parameter-converter", p_param_converter, 1, 1, 0}, {"%params", p_params, 0, 0, 0},
    {"%set-params!", p_set_params, 1, 1, 0}, {"%handlers", p_handlers, 0, 0, 0},
    {"%set-handlers!", p_set_handlers, 1, 1, 0}, {"%winders", p_winders, 0, 0, 0},
    {"%set-winders!", p_set_winders, 1, 1, 0}, 
    {"values", p_values, 0, -1, 0}, {"%values->list", p_values_to_list, 1, 1, 0},
    {"weak-cons", p_weak_cons, 2, 2, 0}, P1("weak-pair?", p_weakp), {"weak-car", p_weak_car, 1, 1, 0},
    {"weak-cdr", p_weak_cdr, 1, 1, 0}, {"make-ephemeron", p_make_ephemeron, 2, 2, 0},
    P1("ephemeron?", p_ephemeronp), {"ephemeron-key", p_ephemeron_key, 1, 1, 0},
    {"ephemeron-value", p_ephemeron_value, 1, 1, 0}, {"register-finaliser!", p_finaliser, 2, 2, 0},
    {"gc", p_gc, 0, 1, 0}, {"gc-verify!", p_gc_verify, 1, 1, 0}, {"gc-stats", p_gc_stats, 0, 0, 0},
    {"%set-hook!", p_set_hook, 2, 2, 0}, {"%backtrace", p_backtrace, 0, 0, 0},
    {"apply", p_special, 2, -1, SPECIAL(SPECIAL_APPLY)},
    {"%call/cc", p_special, 1, 1, SPECIAL(SPECIAL_CALLCC)},
    {"%call/1cc", p_special, 1, 1, SPECIAL(SPECIAL_CALL1CC)},
    {"%throw", p_special, 1, -1, SPECIAL(SPECIAL_THROW)},
    {"%apply-values", p_special, 2, 2, SPECIAL(SPECIAL_VALUES)},
};
void init_data_prims(void);
void init_data_prims(void) { ADD_PRIMS(table); }
