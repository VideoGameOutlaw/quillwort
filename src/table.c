/* Equality predicates and hash tables.
 *
 * Tables use open addressing over two vectors. Keys hashed by address depend
 * on where the collector put them, so such tables remember the collection
 * epoch and rehash on first use after a collection.
 *
 *   T_TABLE: f[0] count, f[1] used slots, f[2] keys, f[3] values, f[4] epoch
 *            aux = kind | ADDRESSED
 */
#include <stdlib.h>

#include "number.h"

enum { ADDRESSED = 16, KIND = 3 };

bool eqv(Value a, Value b) {
  if (a == b) return true;
  if (!is_ptr(a) || !is_ptr(b) || obj(a)->type != obj(b)->type) return false;
  switch (obj(a)->type) {
    case T_FLONUM: return obj(a)->f[0] == obj(b)->f[0];
    case T_BIGNUM: return int_cmp(a, b) == 0;
    case T_RATIO:
    case T_COMPLEX: return eqv(obj(a)->f[0], obj(b)->f[0]) && eqv(obj(a)->f[1], obj(b)->f[1]);
    default: return false;
  }
}

/* equal? must terminate on circular data: after a budget of steps, pairs of
 * nodes already under comparison are assumed equal (union by table). */
typedef struct EqState {
  int64_t budget;
  Value seen;
  Value *stack; /* pending pairs of values */
  size_t n, cap;
} EqState;

static void eq_push(EqState *st, Value a, Value b) {
  if (a == b) return;
  if (st->n + 2 > st->cap) {
    st->cap = st->cap ? st->cap * 2 : 64;
    st->stack = realloc(st->stack, st->cap * sizeof(Value));
    if (!st->stack) abort();
  }
  st->stack[st->n++] = a;
  st->stack[st->n++] = b;
}

/* One step on a pair of values: false when they differ. */
static bool equal_step(Value a, Value b, EqState *st) {
  if (eqv(a, b)) return true;
  if (!is_ptr(a) || !is_ptr(b) || obj(a)->type != obj(b)->type) return false;
  int t = obj(a)->type;
  if (t == T_STRING) return string_compare(a, b) == 0;
  if (t == T_BYTES)
    return bytes_len(a) == bytes_len(b) && memcmp(bytes_data(a), bytes_data(b), bytes_len(a)) == 0;
  if (t != T_PAIR && t != T_VECTOR) return false;
  if (--st->budget < 0) {
    if (st->seen == V_FALSE) st->seen = make_table(TABLE_EQ);
    Value *known = table_find(st->seen, a);
    for (Value l = known ? *known : V_NIL; l != V_NIL; l = cdr(l))
      if (car(l) == b) return true;
    table_set(st->seen, a, cons(b, known ? *known : V_NIL));
  }
  if (t == T_PAIR) {
    eq_push(st, cdr(a), cdr(b));
    eq_push(st, car(a), car(b));
    return true;
  }
  if (obj(a)->size != obj(b)->size) return false;
  for (uint32_t i = obj(a)->size; i-- > 0;) eq_push(st, obj(a)->f[i], obj(b)->f[i]);
  return true;
}

bool equal(Value a, Value b) {
  EqState st = {.budget = 100000, .seen = V_FALSE};
  bool same = equal_step(a, b, &st);
  while (same && st.n) {
    st.n -= 2;
    same = equal_step(st.stack[st.n], st.stack[st.n + 1], &st);
  }
  free(st.stack);
  return same;
}

static uint64_t mix(uint64_t h) {
  h ^= h >> 33;
  h *= 0xff51afd7ed558ccdu;
  return h ^ h >> 33;
}

static uint64_t hash_rec(Value v, int *budget) {
  if (!is_ptr(v) || --*budget < 0) return is_ptr(v) ? obj(v)->type : mix(v);
  switch (obj(v)->type) {
    case T_FLONUM: case T_BIGNUM: case T_RATIO: case T_COMPLEX: return mix(num_hash(v));
    case T_STRING: return string_hash(v);
    case T_SYMBOL: return mix((uint64_t)fix(obj(v)->f[1]));
    case T_BYTES: {
      uint64_t h = 17;
      for (uint64_t i = 0; i < bytes_len(v); i++) h = h * 31 + bytes_data(v)[i];
      return mix(h);
    }
    case T_PAIR: return mix(hash_rec(car(v), budget) * 31 + hash_rec(cdr(v), budget));
    case T_VECTOR: {
      uint64_t h = obj(v)->size;
      for (uint32_t i = 0; i < obj(v)->size && *budget > 0; i++)
        h = h * 31 + hash_rec(obj(v)->f[i], budget);
      return mix(h);
    }
    default: return obj(v)->type;
  }
}
uint64_t equal_hash(Value v) {
  int budget = 64;
  return hash_rec(v, &budget) & 0x3fffffffffffff;
}

static uint64_t hash_key(Value t, Value key) {
  int kind = obj(t)->aux & KIND;
  if (kind == TABLE_STRING) return mix(string_hash(key));
  if (kind == TABLE_EQUAL) {
    if (!is_ptr(key)) return mix(key);
    switch (obj(key)->type) { /* compared by identity, hashed by address */
      case T_FLONUM: case T_BIGNUM: case T_RATIO: case T_COMPLEX: case T_STRING:
      case T_SYMBOL: case T_BYTES: case T_PAIR: case T_VECTOR: return equal_hash(key);
      default: break;
    }
  } else {
    if (!is_ptr(key)) return mix(key);
    if (is_symbol(key)) return mix((uint64_t)fix(obj(key)->f[1]));
    if (kind == TABLE_EQV && is_number(key)) return mix(num_hash(key));
  }
  obj(t)->aux |= ADDRESSED;
  return mix(key);
}

static bool same_key(int kind, Value a, Value b) {
  switch (kind) {
    case TABLE_EQ: return a == b;
    case TABLE_EQV: return eqv(a, b);
    case TABLE_STRING: return a == b || string_compare(a, b) == 0;
    default: return equal(a, b);
  }
}

Value make_table(int kind) {
  Obj *o = alloc(T_TABLE, 5);
  o->aux = (uint16_t)kind;
  o->f[0] = o->f[1] = mkfix(0);
  o->f[2] = make_vector(8, V_EMPTY);
  o->f[3] = make_vector(8, V_FALSE);
  o->f[4] = mkfix((int64_t)gc_epoch());
  return mkptr(o);
}

static uint32_t table_cap(Value t) { return obj(obj(t)->f[2])->size; }

/* index of key, or of the slot to insert it at (*found = false) */
static uint32_t probe(Value t, Value key, bool *found) {
  Value keys = obj(t)->f[2];
  int kind = obj(t)->aux & KIND;
  uint32_t mask = table_cap(t) - 1, i = (uint32_t)hash_key(t, key) & mask, free_slot = ~0u;
  for (;; i = (i + 1) & mask) {
    Value k = obj(keys)->f[i];
    if (k == V_EMPTY) {
      *found = false;
      return free_slot != ~0u ? free_slot : i;
    }
    if (k == V_DELETED) {
      if (free_slot == ~0u) free_slot = i;
    } else if (same_key(kind, k, key)) {
      *found = true;
      return i;
    }
  }
}

static void rebuild(Value t, uint32_t cap) {
  Value keys = obj(t)->f[2], vals = obj(t)->f[3];
  obj(t)->aux &= (uint16_t)~ADDRESSED;
  set_field(t, 2, make_vector(cap, V_EMPTY));
  set_field(t, 3, make_vector(cap, V_FALSE));
  obj(t)->f[1] = obj(t)->f[0];
  obj(t)->f[4] = mkfix((int64_t)gc_epoch());
  for (uint32_t i = 0; i < obj(keys)->size; i++) {
    Value k = obj(keys)->f[i];
    if (k == V_EMPTY || k == V_DELETED) continue;
    bool found;
    uint32_t j = probe(t, k, &found);
    set_field(obj(t)->f[2], (int)j, k);
    set_field(obj(t)->f[3], (int)j, obj(vals)->f[i]);
  }
}

static void refresh(Value t) {
  if ((obj(t)->aux & ADDRESSED) && obj(t)->f[4] != mkfix((int64_t)gc_epoch()))
    rebuild(t, table_cap(t));
}

Value *table_find(Value t, Value key) {
  refresh(t);
  bool found;
  uint32_t i = probe(t, key, &found);
  return found ? &obj(obj(t)->f[3])->f[i] : NULL;
}

void table_set(Value t, Value key, Value val) {
  refresh(t);
  bool found;
  uint32_t i = probe(t, key, &found);
  if (!found) {
    bool reuse = obj(obj(t)->f[2])->f[i] == V_DELETED;
    if (!reuse && (fix(obj(t)->f[1]) + 1) * 4 > (int64_t)table_cap(t) * 3) {
      rebuild(t, table_count(t) * 2 >= (int64_t)table_cap(t) ? table_cap(t) * 2 : table_cap(t));
      i = probe(t, key, &found);
      reuse = false;
    }
    obj(t)->f[0] += mkfix(1);
    if (!reuse) obj(t)->f[1] += mkfix(1);
    set_field(obj(t)->f[2], (int)i, key);
  }
  set_field(obj(t)->f[3], (int)i, val);
}

bool table_delete(Value t, Value key) {
  refresh(t);
  bool found;
  uint32_t i = probe(t, key, &found);
  if (!found) return false;
  obj(obj(t)->f[2])->f[i] = V_DELETED;
  obj(obj(t)->f[3])->f[i] = V_FALSE;
  obj(t)->f[0] -= mkfix(1);
  return true;
}

/* --- primitives -------------------------------------------------------------- */
static void need_table(const char *who, Value v) {
  if (!has_type(v, T_TABLE)) type_error(who, "hash table", v);
}
static void check_key(Value t, Value k) {
  if ((obj(t)->aux & KIND) == TABLE_STRING && !is_string(k)) type_error("hash-table", "string key", k);
}
static Value p_make(int n, Value *a) {
  (void)n;
  return make_table((int)fix(a[0]) & KIND);
}
static Value p_ref(int n, Value *a) {
  (void)n;
  need_table("%table-ref", a[0]);
  check_key(a[0], a[1]);
  Value *v = table_find(a[0], a[1]);
  return v ? *v : a[2];
}
static Value p_set(int n, Value *a) {
  (void)n;
  need_table("%table-set!", a[0]);
  check_key(a[0], a[1]);
  table_set(a[0], a[1], a[2]);
  return V_UNSPEC;
}
static Value p_delete(int n, Value *a) {
  (void)n;
  need_table("%table-delete!", a[0]);
  check_key(a[0], a[1]);
  return mkbool(table_delete(a[0], a[1]));
}
static Value p_count(int n, Value *a) {
  (void)n;
  need_table("%table-count", a[0]);
  return obj(a[0])->f[0];
}
/* association list of the entries */
static Value p_entries(int n, Value *a) {
  (void)n;
  need_table("%table->alist", a[0]);
  Value keys = obj(a[0])->f[2], vals = obj(a[0])->f[3], r = V_NIL;
  for (uint32_t i = 0; i < obj(keys)->size; i++) {
    Value k = obj(keys)->f[i];
    if (k != V_EMPTY && k != V_DELETED) r = cons(cons(k, obj(vals)->f[i]), r);
  }
  return r;
}
static Value p_tablep(int n, Value *a) { (void)n; return mkbool(has_type(a[0], T_TABLE)); }
static Value p_kind(int n, Value *a) {
  (void)n;
  need_table("%table-kind", a[0]);
  return mkfix(obj(a[0])->aux & KIND);
}
static Value p_eq(int n, Value *a) { (void)n; return mkbool(a[0] == a[1]); }
static Value p_eqv(int n, Value *a) { (void)n; return mkbool(eqv(a[0], a[1])); }
static Value p_equal(int n, Value *a) { (void)n; return mkbool(equal(a[0], a[1])); }
static Value p_equal_hash(int n, Value *a) { (void)n; return mkfix((int64_t)equal_hash(a[0])); }

static const Prim table[] = {
    {"%make-table", p_make, 1, 1, 0}, {"%table-ref", p_ref, 3, 3, 0},
    {"%table-set!", p_set, 3, 3, 0}, {"%table-delete!", p_delete, 2, 2, 0},
    {"%table-count", p_count, 1, 1, 0}, {"%table->alist", p_entries, 1, 1, 0},
    {"%table?", p_tablep, 1, 1, PF_PURE}, {"%table-kind", p_kind, 1, 1, 0},
    {"eq?", p_eq, 2, 2, PF_PURE}, {"eqv?", p_eqv, 2, 2, PF_PURE},
    {"equal?", p_equal, 2, 2, 0}, {"equal-hash", p_equal_hash, 1, 1, 0},
};
void init_table_prims(void);
void init_table_prims(void) { ADD_PRIMS(table); }
