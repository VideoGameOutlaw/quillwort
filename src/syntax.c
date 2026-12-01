/* Sets of scopes (after Flatt, "Binding as Sets of Scopes"): an identifier is
 * a symbol plus the set of scopes it has passed through; a reference resolves
 * to the binding whose scope set is the largest subset of the reference's. */
#include "syntax.h"

#include <stdio.h>
#include <stdlib.h>

static int64_t scope_counter;
static Value touched = V_NIL;   /* symbols with local bindings */
static Value env_scopes = V_NIL; /* alist scope -> environment */

Value new_scope(void) { return mkfix(++scope_counter); }

Value scope_set(Value scope) {
  Value v = make_vector(1, scope);
  return v;
}

static int set_index(Value set, Value scope) { /* position, or ~insertion point */
  int lo = 0, hi = (int)obj(set)->size;
  while (lo < hi) {
    int mid = (lo + hi) / 2;
    if (fix(obj(set)->f[mid]) < fix(scope)) lo = mid + 1;
    else hi = mid;
  }
  return lo < (int)obj(set)->size && obj(set)->f[lo] == scope ? lo : ~lo;
}

Value scopes_add(Value set, Value scope) {
  int i = set_index(set, scope);
  if (i >= 0) return set;
  i = ~i;
  int n = (int)obj(set)->size;
  Value r = make_vector(n + 1, scope);
  memcpy(obj(r)->f, obj(set)->f, (size_t)i * 8);
  memcpy(obj(r)->f + i + 1, obj(set)->f + i, (size_t)(n - i) * 8);
  return r;
}

Value scopes_remove(Value set, Value scope) {
  int i = set_index(set, scope);
  if (i < 0) return set;
  int n = (int)obj(set)->size;
  Value r = make_vector(n - 1, V_FALSE);
  memcpy(obj(r)->f, obj(set)->f, (size_t)i * 8);
  memcpy(obj(r)->f + i, obj(set)->f + i + 1, (size_t)(n - 1 - i) * 8);
  return r;
}

static bool subset(Value a, Value b) {
  uint32_t na = obj(a)->size, nb = obj(b)->size, j = 0;
  if (na > nb) return false;
  for (uint32_t i = 0; i < na; i++, j++) {
    while (j < nb && fix(obj(b)->f[j]) < fix(obj(a)->f[i])) j++;
    if (j == nb || obj(b)->f[j] != obj(a)->f[i]) return false;
  }
  return true;
}

Value make_ident(Value symbol, Value scopes) { return MKOBJ(T_IDENT, symbol, scopes); }

/* --- tree walks ---------------------------------------------------------------
 * One walker serves datum->syntax, scope addition and syntax->datum. Lists are
 * copied iteratively along the cdr, keeping source locations. */
typedef struct Walk {
  enum { W_WRAP, W_ADD, W_STRIP } mode;
  Value scope;
  Value last_in, last_out; /* memo: identifiers mostly share scope sets */
  int depth;
} Walk;

static Value walk(Walk *w, Value v) {
  if (++w->depth > 12000) error_kind("syntax", "expand", "syntax nested too deeply", V_NIL);
  Value r = v;
  if (is_pair(v)) {
    Value tail = V_NIL;
    r = V_NIL;
    Value slow = v;
    for (int64_t n = 1; is_pair(v); v = cdr(v), n++) {
      if (n > 1 && n % 2 == 1 && (slow = cdr(slow)) == v)
        error_kind("syntax", "expand", "circular syntax", V_NIL);
      Value cell = cons(walk(w, car(v)), V_NIL);
      if (pair_loc(v) && w->mode != W_STRIP) cell = with_location(cell, pair_loc(v));
      if (r == V_NIL) r = cell;
      else set_field(tail, 1, cell);
      tail = cell;
    }
    if (v != V_NIL) set_field(tail, 1, walk(w, v));
  } else if (is_symbol(v)) {
    if (w->mode == W_WRAP) r = make_ident(v, w->scope);
  } else if (is_ident(v)) {
    if (w->mode == W_STRIP) {
      r = ident_symbol(v);
    } else if (w->mode == W_ADD) {
      if (w->last_in != ident_scopes(v)) {
        w->last_in = ident_scopes(v);
        w->last_out = scopes_add(w->last_in, w->scope);
      }
      r = make_ident(ident_symbol(v), w->last_out);
    }
  } else if (is_vector(v)) {
    r = make_vector(obj(v)->size, V_FALSE);
    for (uint32_t i = 0; i < obj(v)->size; i++) set_field(r, (int)i, walk(w, obj(v)->f[i]));
  }
  w->depth--;
  return r;
}

Value add_scope(Value stx, Value scope) {
  Walk w = {W_ADD, scope, V_FALSE, V_FALSE, 0};
  return walk(&w, stx);
}
Value datum_to_syntax(Value datum, Value scopes) {
  Walk w = {W_WRAP, scopes, V_FALSE, V_FALSE, 0};
  return walk(&w, datum);
}

/* Constants without identifiers are returned unchanged, keeping identity. */
static bool has_ident(Value v, int *budget) {
  while (is_pair(v)) {
    if (--*budget < 0) return true;
    if (has_ident(car(v), budget)) return true;
    v = cdr(v);
  }
  if (is_vector(v))
    for (uint32_t i = 0; i < obj(v)->size; i++)
      if (has_ident(obj(v)->f[i], budget)) return true;
  return is_ident(v);
}
Value syntax_to_datum(Value stx) {
  int budget = 1000000;
  if (!has_ident(stx, &budget)) return stx;
  Walk w = {W_STRIP, V_FALSE, V_FALSE, V_FALSE, 0};
  return walk(&w, stx);
}
Value datum_of(Value stx) { return syntax_to_datum(stx); }

/* --- bindings ---------------------------------------------------------------- */
#define symbol_bindings(s) (obj(s)->f[2])

static bool same_set(Value a, Value b) {
  return a == b || (obj(a)->size == obj(b)->size && subset(a, b));
}

void bind_ident(Value ident, Value denotation, bool local) {
  Value sym = ident_symbol(ident);
  for (Value l = symbol_bindings(sym); l != V_NIL; l = cdr(l))
    if (same_set(obj(car(l))->f[0], ident_scopes(ident))) {
      set_field(car(l), 1, denotation);
      return;
    }
  Value b = MKOBJ(T_BINDING, ident_scopes(ident), denotation, mkbool(local));
  set_field(sym, 2, cons(b, symbol_bindings(sym)));
  if (local) touched = cons(sym, touched);
}

void clear_local_bindings(void) {
  for (; touched != V_NIL; touched = cdr(touched)) {
    Value sym = car(touched), keep = V_NIL;
    for (Value l = symbol_bindings(sym); l != V_NIL; l = cdr(l))
      if (obj(car(l))->f[2] == V_FALSE) keep = cons(car(l), keep);
    set_field(sym, 2, reverse_list(keep));
  }
}

Value resolve(Value ident) {
  Value best = V_FALSE, best_set = V_FALSE, scopes = ident_scopes(ident);
  Value list = symbol_bindings(ident_symbol(ident));
  for (Value l = list; l != V_NIL; l = cdr(l)) {
    Obj *b = obj(car(l));
    if (best_set != V_FALSE && obj(b->f[0])->size <= obj(best_set)->size) continue;
    if (!subset(b->f[0], scopes)) continue;
    best_set = b->f[0];
    best = b->f[1];
  }
  /* the winner must contain every other candidate */
  for (Value l = list; l != V_NIL && best_set != V_FALSE; l = cdr(l)) {
    Value set = obj(car(l))->f[0];
    if (set != best_set && subset(set, scopes) && !subset(set, best_set))
      syntax_error("ambiguous reference", ident);
  }
  return best;
}

Value exact_binding(Value ident) {
  for (Value l = symbol_bindings(ident_symbol(ident)); l != V_NIL; l = cdr(l))
    if (same_set(obj(car(l))->f[0], ident_scopes(ident))) return obj(car(l))->f[1];
  return V_FALSE;
}

bool same_binding(Value a, Value b) {
  Value x = resolve(a), y = resolve(b);
  if (x == V_FALSE && y == V_FALSE) return ident_symbol(a) == ident_symbol(b);
  return x == y;
}

bool core_is(Value stx, int code) { return is_ident(stx) && resolve(stx) == mkchar((uint32_t)code); }

void register_env_scope(Value scope, Value env) {
  env_scopes = cons(cons(scope, env), env_scopes);
}
Value env_for_scopes(Value scopes) {
  for (Value l = env_scopes; l != V_NIL; l = cdr(l))
    if (set_index(scopes, car(car(l))) >= 0) return cdr(car(l));
  return V_FALSE;
}

void syntax_error(const char *msg, Value form) {
  char buf[256];
  uint32_t loc = pair_loc(form);
  if (loc) snprintf(buf, sizeof buf, "%s (line %u, column %u)", msg, loc >> 12, loc & 4095);
  else snprintf(buf, sizeof buf, "%s", msg);
  Value datum = syntax_to_datum(form);
  error_kind("syntax", "syntax", buf, form == V_FALSE ? V_NIL : LIST(datum));
}

/* --- syntax-rules -------------------------------------------------------------- */
Value make_macro(Value spec, Value def_scope) {
  if (!is_pair(spec) || !core_is(car(spec), C_SYNTAX_RULES))
    syntax_error("expected syntax-rules", spec);
  Value ellipsis = make_ident(intern("..."), ident_scopes(car(spec)));
  Value p = cdr(spec);
  if (is_pair(p) && is_ident(car(p))) {
    ellipsis = car(p);
    p = cdr(p);
  }
  if (!is_pair(p) || list_length(car(p)) < 0) syntax_error("bad syntax-rules", spec);
  Value literals = car(p), rules = V_NIL;
  for (Value l = literals; l != V_NIL; l = cdr(l))
    if (!is_ident(car(l))) syntax_error("literal is not an identifier", spec);
  if (list_length(cdr(p)) < 0) syntax_error("bad syntax-rules", spec);
  for (p = cdr(p); p != V_NIL; p = cdr(p)) {
    if (list_length(car(p)) != 2 || !is_pair(car(car(p)))) syntax_error("bad rule", spec);
    rules = cons(cons(cdr(car(car(p))), cadr(car(p))), rules);
  }
  return MKOBJ(T_MACRO, literals, reverse_list(rules), ellipsis, def_scope);
}

typedef struct Match {
  Value literals, ellipsis, intro;
  Value last_in, last_out;
  Value form;
} Match;

static bool bound_same(Value a, Value b) {
  return ident_symbol(a) == ident_symbol(b) && same_set(ident_scopes(a), ident_scopes(b));
}
static bool is_literal(Match *m, Value id) {
  for (Value l = m->literals; l != V_NIL; l = cdr(l))
    if (bound_same(car(l), id)) return true;
  return false;
}
/* A custom ellipsis is compared as an identifier; the default one by binding. */
static bool is_ellipsis(Match *m, Value v) {
  if (!is_ident(v) || is_literal(m, v)) return false;
  if (bound_same(v, m->ellipsis)) return true;
  return core_is(m->ellipsis, C_ELLIPSIS) && core_is(v, C_ELLIPSIS);
}

static Value vector_list(Value v) {
  Value r = V_NIL;
  for (uint32_t i = obj(v)->size; i-- > 0;) r = cons(obj(v)->f[i], r);
  return r;
}

/* collect pattern variables into an alist with empty matches */
static Value empty_matches(Match *m, Value pat, Value env) {
  for (; is_pair(pat); pat = cdr(pat)) env = empty_matches(m, car(pat), env);
  if (is_vector(pat)) return empty_matches(m, vector_list(pat), env);
  if (is_ident(pat) && !is_literal(m, pat) && !is_ellipsis(m, pat) && !core_is(pat, C_UNDERSCORE))
    env = cons(cons(pat, V_NIL), env);
  return env;
}

static bool match(Match *m, Value pat, Value form, Value *env) {
  for (;;) {
    if (is_ident(pat)) {
      if (is_literal(m, pat)) return is_ident(form) && same_binding(pat, form);
      if (!core_is(pat, C_UNDERSCORE)) *env = cons(cons(pat, form), *env);
      return true;
    }
    if (!is_pair(pat)) {
      if (is_vector(pat)) {
        if (!is_vector(form)) return false;
        pat = vector_list(pat);
        form = vector_list(form);
        continue;
      }
      return equal(pat, form);
    }
    if (!is_pair(cdr(pat)) || !is_ellipsis(m, cadr(pat))) {
      if (!is_pair(form) || !match(m, car(pat), car(form), env)) return false;
      pat = cdr(pat);
      form = cdr(form);
      continue;
    }
    /* p ... tail */
    Value tail = cddr(pat);
    int64_t need = 0, have = 0;
    for (Value t = tail; is_pair(t); t = cdr(t)) need++;
    for (Value f = form; is_pair(f); f = cdr(f)) have++;
    if (have < need) return false;
    Value rows = V_NIL;
    for (int64_t i = have - need; i > 0; i--, form = cdr(form)) {
      Value row = V_NIL;
      if (!match(m, car(pat), car(form), &row)) return false;
      rows = cons(row, rows);
    }
    /* transpose: rows are in reverse, so consing restores the order */
    Value vars = empty_matches(m, car(pat), V_NIL);
    for (Value v = vars; v != V_NIL; v = cdr(v)) {
      Value items = V_NIL;
      for (Value r = rows; r != V_NIL; r = cdr(r))
        for (Value e = car(r); e != V_NIL; e = cdr(e))
          if (car(car(e)) == car(car(v)) || bound_same(car(car(e)), car(car(v)))) {
            items = cons(cdr(car(e)), items);
            break;
          }
      *env = cons(cons(car(car(v)), MKOBJ(T_BOX, items)), *env);
    }
    pat = tail;
  }
}

static Value lookup(Value env, Value id) {
  for (; env != V_NIL; env = cdr(env))
    if (bound_same(car(car(env)), id)) return car(env);
  return V_FALSE;
}

static void template_vars(Match *m, Value t, Value env, Value *out) {
  for (; is_pair(t); t = cdr(t)) template_vars(m, car(t), env, out);
  if (is_vector(t)) template_vars(m, vector_list(t), env, out);
  else if (is_ident(t) && lookup(env, t) != V_FALSE) *out = cons(lookup(env, t), *out);
}

static Value list_tail_vector(Value l) {
  int64_t n = list_length(l);
  Value v = make_vector(n, V_FALSE);
  for (int64_t i = 0; i < n; i++, l = cdr(l)) set_field(v, (int)i, car(l));
  return v;
}

static Value instantiate(Match *m, Value t, Value env, bool escaped);

/* Expand `t` under `depth` ellipses, returning the list of results. */
static Value expand_ellipsis(Match *m, Value t, Value env, int depth) {
  Value vars = V_NIL, results = V_NIL;
  template_vars(m, t, env, &vars);
  int64_t len = -1;
  for (Value v = vars; v != V_NIL; v = cdr(v)) {
    Value items = cdr(car(v)); /* boxed: the variable still has ellipsis depth */
    if (!has_type(items, T_BOX)) continue;
    int64_t n = list_length(obj(items)->f[0]);
    if (len >= 0 && n != len) syntax_error("ellipsis matches of unequal length", m->form);
    len = n;
  }
  if (len < 0) syntax_error("ellipsis without a matching pattern variable", m->form);
  for (int64_t i = 0; i < len; i++) {
    Value inner = env;
    for (Value v = vars; v != V_NIL; v = cdr(v)) {
      if (!has_type(cdr(car(v)), T_BOX)) continue;
      Value items = obj(cdr(car(v)))->f[0];
      for (int64_t k = 0; k < i; k++) items = cdr(items);
      inner = cons(cons(car(car(v)), car(items)), inner);
    }
    if (depth > 1) {
      Value sub = expand_ellipsis(m, t, inner, depth - 1);
      for (; sub != V_NIL; sub = cdr(sub)) results = cons(car(sub), results);
    } else {
      results = cons(instantiate(m, t, inner, false), results);
    }
  }
  return reverse_list(results);
}

static Value instantiate(Match *m, Value t, Value env, bool escaped) {
  if (is_ident(t)) {
    Value b = lookup(env, t);
    if (b != V_FALSE) {
      if (has_type(cdr(b), T_BOX)) syntax_error("pattern variable used without ellipsis", m->form);
      return cdr(b);
    }
    if (m->last_in != ident_scopes(t)) {
      m->last_in = ident_scopes(t);
      m->last_out = scopes_add(m->last_in, m->intro);
    }
    return make_ident(ident_symbol(t), m->last_out);
  }
  if (is_vector(t)) return list_tail_vector(instantiate(m, vector_list(t), env, escaped));
  if (!is_pair(t)) return t;
  if (!escaped && is_ellipsis(m, car(t)) && is_pair(cdr(t)))
    return instantiate(m, cadr(t), env, true);
  if (!escaped && is_pair(cdr(t)) && is_ellipsis(m, cadr(t))) {
    int depth = 1;
    Value rest = cddr(t);
    while (is_pair(rest) && is_ellipsis(m, car(rest))) depth++, rest = cdr(rest);
    Value items = reverse_list(expand_ellipsis(m, car(t), env, depth));
    Value r = instantiate(m, rest, env, false);
    for (; items != V_NIL; items = cdr(items)) r = cons(car(items), r);
    return r;
  }
  Value cell = cons(instantiate(m, car(t), env, escaped), instantiate(m, cdr(t), env, escaped));
  return pair_loc(m->form) ? with_location(cell, pair_loc(m->form)) : cell;
}

Value apply_macro(Value macro, Value form) {
  Match m = {obj(macro)->f[0], obj(macro)->f[2], new_scope(), V_FALSE, V_FALSE, form};
  for (Value r = obj(macro)->f[1]; r != V_NIL; r = cdr(r)) {
    Value env = V_NIL;
    if (match(&m, car(car(r)), cdr(form), &env)) return instantiate(&m, cdr(car(r)), env, false);
  }
  syntax_error("no syntax-rules pattern matches", form);
}

/* alist of every symbol bound in exactly this scope (environment exports) */
Value syntax_all_bindings(Value scope) {
  Value want = scope_set(scope), out = V_NIL;
  for (Value s = all_symbols(); s != V_NIL; s = cdr(s)) {
    Value d = exact_binding(make_ident(cdr(car(s)), want));
    if (d != V_FALSE) out = cons(cons(cdr(car(s)), d), out);
  }
  return out;
}

void init_syntax(void);
void init_syntax(void) {
  gc_add_root(&touched);
  gc_add_root(&env_scopes);
}
