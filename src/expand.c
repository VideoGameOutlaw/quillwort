/* The expander: syntax objects to core AST. Local variables resolve to Var,
 * globals to cells, so everything after this pass is free of names. */
#include "syntax.h"

#include <stdlib.h>

Value core_env, current_file = V_FALSE;

typedef struct Body { /* definition context */
  Value scope, use_scopes;
  struct Body *up;
} Body;

static Body *bodies;
static Value toplevel_env;
static int depth;

/* --- AST construction ------------------------------------------------------- */
typedef struct Arena { struct Arena *next; size_t used, cap; char data[]; } Arena;
static Arena *arena;

void *ast_alloc(size_t n) {
  n = (n + 15) & ~(size_t)15;
  if (!arena || arena->used + n > arena->cap) {
    size_t cap = n > 1 << 16 ? n : 1 << 16;
    Arena *a = malloc(sizeof *a + cap + 16);
    a->next = arena;
    a->cap = cap;
    a->used = (16 - ((uintptr_t)a->data & 15)) & 15;
    arena = a;
  }
  void *p = arena->data + arena->used;
  arena->used += n;
  memset(p, 0, n);
  return p;
}
void ast_reset(void) {
  while (arena) {
    Arena *next = arena->next;
    free(arena);
    arena = next;
  }
  bodies = NULL;
  depth = 0;
  clear_local_bindings();
}

Var *new_var(Value name) {
  Var *v = ast_alloc(sizeof *v);
  v->name = name;
  return v;
}
Node *new_node(int type, int nkids, uint32_t loc) {
  Node *n = ast_alloc(sizeof *n);
  n->type = (uint8_t)type;
  n->loc = loc;
  n->n = nkids;
  n->kids = nkids ? ast_alloc((size_t)nkids * sizeof(Node *)) : NULL;
  return n;
}
Node *node_const(Value v) {
  Node *n = new_node(N_CONST, 0, 0);
  n->val = v;
  return n;
}
Node *node_local(Var *v, uint32_t loc) {
  Node *n = new_node(N_LOCAL, 0, loc);
  n->var = v;
  return n;
}
Node *node_if(Node *a, Node *b, Node *c, uint32_t loc) {
  Node *n = new_node(N_IF, 3, loc);
  n->kids[0] = a, n->kids[1] = b, n->kids[2] = c;
  return n;
}
Node *node_seq(int n, Node **k, uint32_t loc) {
  if (n == 0) return node_const(V_UNSPEC);
  if (n == 1) return k[0];
  Node *s = new_node(N_SEQ, n, loc);
  if (n) memcpy(s->kids, k, (size_t)n * sizeof *k);
  return s;
}
Node *node_call(Node *f, int n, Node **args, uint32_t loc) {
  Node *c = new_node(N_CALL, n + 1, loc);
  c->kids[0] = f;
  if (n) memcpy(c->kids + 1, args, (size_t)n * sizeof *args);
  return c;
}
static Node *node_global(Value cell, uint32_t loc) {
  Node *n = new_node(N_GLOBAL, 0, loc);
  n->val = cell;
  return n;
}
static Node *core_call(const char *name, int n, Node **args, uint32_t loc) {
  return node_call(node_global(env_cell(core_env, intern(name)), loc), n, args, loc);
}
static Node *node_set(Var *v, Node *e, uint32_t loc) {
  Node *n = new_node(N_SETLOCAL, 1, loc);
  n->var = v;
  n->kids[0] = e;
  v->sets++;
  return n;
}
static Node *node_lambda(Var **vars, int nvars, bool rest, Node *body, Value name, uint32_t loc) {
  Node *n = new_node(N_LAMBDA, 1, loc);
  n->vars = vars;
  n->nvars = nvars;
  n->rest = rest;
  n->kids[0] = body;
  n->val = name;
  n->file = current_file;
  return n;
}
static Node *node_let(Var **vars, Node **inits, int nv, Node *body, uint32_t loc) {
  if (!nv) return body;
  Node *n = new_node(N_LET, nv + 1, loc);
  n->vars = vars;
  n->nvars = nv;
  if (nv) memcpy(n->kids, inits, (size_t)nv * sizeof *inits);
  n->kids[nv] = body;
  return n;
}

/* --- environments ------------------------------------------------------------- */
/* T_ENV: f[0] scope, f[1] name, f[2] exports alist or #f. */
Value make_env(Value name) {
  Value scope = new_scope();
  Value env = MKOBJ(T_ENV, scope, name, V_FALSE);
  register_env_scope(scope, env);
  return env;
}
static Value env_ident(Value env, Value sym) { return make_ident(sym, scope_set(obj(env)->f[0])); }
void env_bind(Value env, Value sym, Value den) { bind_ident(env_ident(env, sym), den, false); }
Value env_lookup(Value env, Value sym) { return resolve(env_ident(env, sym)); }
static Value new_cell(Value name) { return MKOBJ(T_CELL, V_UNBOUND, name, mkfix(0)); }
Value env_cell(Value env, Value sym) {
  Value d = env_lookup(env, sym);
  if (has_type(d, T_CELL)) return d;
  Value c = new_cell(sym);
  env_bind(env, sym, c);
  return c;
}

/* --- definitions and references ------------------------------------------------- */
static Node *expand(Value x);
static Node *expand_body(Value forms, uint32_t loc);

static int need_list(Value form, int least, const char *msg) {
  int64_t n = list_length(form);
  if (n < least) syntax_error(msg, form);
  return (int)n;
}

static Value strip_use_scopes(Value id) {
  for (Body *b = bodies; b; b = b->up)
    for (Value l = b->use_scopes; l != V_NIL; l = cdr(l))
      id = make_ident(ident_symbol(id), scopes_remove(ident_scopes(id), car(l)));
  return id;
}

/* The cell defined by a top level definition of this identifier. */
static Value define_cell(Value id) {
  Value d = exact_binding(id);
  if (has_type(d, T_CELL) && !(fix(obj(d)->f[2]) & CELL_CONST)) return d;
  Value c = new_cell(ident_symbol(id));
  bind_ident(id, c, false);
  return c;
}

static Node *reference(Value id) {
  Value d = resolve(id);
  if (denotes_local(d)) return node_local((Var *)d, 0);
  if (has_type(d, T_CELL)) return node_global(d, 0);
  if (d == V_FALSE) {
    /* unbound so far: a forward reference to the module it was written in */
    Value env = env_for_scopes(ident_scopes(id));
    return node_global(env_cell(env == V_FALSE ? toplevel_env : env, ident_symbol(id)), 0);
  }
  syntax_error("syntactic keyword used as a variable", id);
}

/* Expand macro uses until the head is not a macro. Returns the core form code,
 * or 0 for anything else. */
static int expand_head(Value *form) {
  for (;;) {
    Value x = *form;
    Value head = is_pair(x) ? car(x) : x;
    if (!is_ident(head)) return 0;
    Value d = resolve(head);
    if (has_type(d, T_MACRO)) {
      if (!is_pair(x)) syntax_error("macro keyword used as a variable", x);
      /* use-site scope: the macro was defined in a context still being expanded */
      for (Body *b = bodies; b; b = b->up)
        if (obj(d)->f[3] == b->scope) {
          Value u = new_scope();
          bodies->use_scopes = cons(u, bodies->use_scopes);
          x = add_scope(x, u);
          break;
        }
      *form = apply_macro(d, x);
      continue;
    }
    return denotes_core(d) && is_pair(x) ? (int)char_code(d) : 0;
  }
}

/* --- lambda and letrec* --------------------------------------------------------- */
static Var *bind_var(Value id, Value scope) {
  if (!is_ident(id)) syntax_error("expected an identifier", id);
  Var *v = new_var(ident_symbol(id));
  Value set = scope == V_FALSE ? ident_scopes(id) : scopes_add(ident_scopes(id), scope);
  bind_ident(make_ident(ident_symbol(id), set), (Value)v, true);
  return v;
}

static void check_distinct(Value formals) {
  for (Value a = formals; is_pair(a); a = cdr(a))
    for (Value b = cdr(a); b != V_NIL; b = is_pair(b) ? cdr(b) : V_NIL) {
      Value y = is_pair(b) ? car(b) : b;
      if (is_ident(car(a)) && is_ident(y) && ident_symbol(car(a)) == ident_symbol(y) &&
          equal(ident_scopes(car(a)), ident_scopes(y)))
        syntax_error("duplicate binding", y);
    }
}

static Node *expand_lambda(Value formals, Value body, Value name, uint32_t loc) {
  Value scope = new_scope();
  int n = 0;
  check_distinct(formals);
  for (Value f = formals; f != V_NIL; f = is_pair(f) ? cdr(f) : V_NIL) n++;
  if (n > 200) syntax_error("too many parameters", formals);
  Var **vars = ast_alloc((size_t)n * sizeof *vars);
  bool rest = false;
  int i = 0;
  Value f = formals;
  for (; is_pair(f); f = cdr(f)) vars[i++] = bind_var(car(f), scope);
  if (f != V_NIL) {
    vars[i++] = bind_var(f, scope);
    rest = true;
  }
  return node_lambda(vars, n, rest, expand_body(add_scope(body, scope), loc), name, loc);
}

static Node *expand_named(Value x, Value name) { /* name lambdas after their variable */
  Node *n = expand(x);
  if (n->type == N_LAMBDA && n->val == V_FALSE) n->val = name;
  return n;
}

static bool mentions(Node *n, Var *v) {
  if (n->var == v) return true;
  for (int i = 0; i < n->n; i++)
    if (mentions(n->kids[i], v)) return true;
  return false;
}

/* letrec*: lambdas that are never assigned become Fix groups; other bindings
 * become nested lets when nothing earlier refers to them, else assigned boxes. */
static Node *build_letrec(Var **vars, Node **inits, int n, Node *body, uint32_t loc) {
  if (n == 0) return body;
  bool *simple = ast_alloc((size_t)n), *boxed = ast_alloc((size_t)n);
  for (int i = 0; i < n; i++) simple[i] = inits[i]->type == N_LAMBDA && !vars[i]->sets;
  for (int i = 0; i < n; i++) {
    bool barrier = false; /* a complex binding between a use and the definition */
    for (int j = i; j >= 0 && !boxed[i]; j--) {
      if (!simple[j] && j < i) barrier = true;
      if ((j < i ? (barrier || !simple[i]) : !simple[i]) && mentions(inits[j], vars[i]))
        boxed[i] = true;
    }
  }
  Node *out = body;
  for (int i = n; i > 0;) {
    if (simple[i - 1] && !boxed[i - 1]) {
      int j = i;
      while (j > 0 && simple[j - 1] && !boxed[j - 1]) j--;
      Node *fix = new_node(N_FIX, i - j + 1, loc);
      fix->vars = vars + j;
      fix->nvars = i - j;
      memcpy(fix->kids, inits + j, (size_t)(i - j) * sizeof *inits);
      fix->kids[i - j] = out;
      out = fix;
      i = j;
    } else {
      i--;
      if (boxed[i]) {
        Node *pair[2] = {node_set(vars[i], inits[i], loc), out};
        out = node_seq(2, pair, loc);
      } else {
        out = node_let(vars + i, inits + i, 1, out, loc);
      }
    }
  }
  for (int i = n; i-- > 0;)
    if (boxed[i]) {
      Node *unbound = node_const(V_UNBOUND);
      out = node_let(vars + i, &unbound, 1, out, loc);
    }
  return out;
}

/* --- record types --------------------------------------------------------------- */
static Value core_id(const char *name) { return env_ident(core_env, intern(name)); }
static Value quoted(Value v) { return LIST(core_id("quote"), v); }

/* (define-record-type name ctor pred field ...) as a list of definitions */
static Value record_definitions(Value form) {
  need_list(form, 4, "bad define-record-type");
  Value type_name = cadr(form), ctor = caddr(form), pred = cadr(cddr(form));
  Value fields = cddr(cddr(form)), names = V_NIL, defs = V_NIL;
  Value rtd = is_pair(type_name) ? car(type_name) : type_name;
  if (!is_ident(rtd)) syntax_error("bad record type name", form);
  for (Value f = fields; f != V_NIL; f = cdr(f)) {
    if (is_ident(car(f))) car(f) = LIST(car(f));
    int64_t n = list_length(car(f));
    if (n < 1 || n > 3) syntax_error("bad record field", form);
    names = cons(car(car(f)), names);
  }
  names = reverse_list(names);
  Value define = core_id("define"), lambda = core_id("lambda");
#define DEF(id, expr) defs = cons(LIST(define, id, expr), defs)
  DEF(rtd, LIST(core_id("%make-rtd"), quoted(rtd), quoted(names)));
  if (is_ident(ctor)) ctor = cons(ctor, names);
  if (is_pair(ctor)) {
    if (list_length(ctor) < 0) syntax_error("bad record constructor", form);
    for (Value a = cdr(ctor); a != V_NIL; a = cdr(a)) {
      bool found = false;
      for (Value f = names; f != V_NIL; f = cdr(f))
        found |= is_ident(car(a)) && ident_symbol(car(f)) == ident_symbol(car(a));
      if (!found) syntax_error("constructor argument is not a field", form);
    }
    Value args = V_NIL;
    for (Value f = names; f != V_NIL; f = cdr(f)) {
      Value init = V_FALSE;
      for (Value a = cdr(ctor); a != V_NIL; a = cdr(a))
        if (ident_symbol(car(a)) == ident_symbol(car(f))) init = car(a);
      args = cons(init, args);
    }
    DEF(car(ctor), LIST(lambda, cdr(ctor), cons(core_id("%record"), cons(rtd, reverse_list(args)))));
  }
  Value obj_id = make_ident(intern("obj"), scope_set(new_scope()));
  Value val_id = make_ident(intern("val"), ident_scopes(obj_id));
  if (is_ident(pred))
    DEF(pred, LIST(lambda, LIST(obj_id), LIST(core_id("%record-is?"), obj_id, rtd)));
  int i = 1;
  for (Value f = fields; f != V_NIL; f = cdr(f), i++) {
    Value p = cdr(car(f));
    if (p == V_NIL) continue;
    DEF(car(p), LIST(lambda, LIST(obj_id), LIST(core_id("%record-ref"), obj_id, rtd, mkfix(i))));
    if (cdr(p) != V_NIL)
      DEF(cadr(p), LIST(lambda, LIST(obj_id, val_id),
                        LIST(core_id("%record-set!"), obj_id, rtd, mkfix(i), val_id)));
  }
#undef DEF
  return cons(core_id("begin"), reverse_list(defs));
}

/* (define-values formals expr) through a list-valued temporary */
static Value values_definitions(Value form) {
  if (need_list(form, 3, "bad define-values") != 3) syntax_error("bad define-values", form);
  Value define = core_id("define"), defs = V_NIL;
  Value t = make_ident(intern("t"), scopes_add(scope_set(obj(core_env)->f[0]), new_scope()));
  Value thunk = LIST(core_id("lambda"), V_NIL, caddr(form));
  defs = cons(LIST(define, t, LIST(core_id("call-with-values"), thunk, core_id("list"))), defs);
  Value f = cadr(form);
  for (; is_pair(f); f = cdr(f)) {
    Value next = make_ident(intern("t"), scopes_add(scope_set(obj(core_env)->f[0]), new_scope()));
    defs = cons(LIST(define, car(f), LIST(core_id("car"), t)), defs);
    defs = cons(LIST(define, next, LIST(core_id("cdr"), t)), defs);
    t = next;
  }
  if (f != V_NIL) defs = cons(LIST(define, f, t), defs);
  return cons(core_id("begin"), reverse_list(defs));
}

/* (define x e) | (define (f . formals) body ...), curried heads allowed */
static void split_define(Value form, Value *id, Value *expr, Value *formals) {
  need_list(form, 2, "bad define");
  Value target = cadr(form), rest = cddr(form);
  while (is_pair(target) && is_pair(car(target))) { /* curried define */
    rest = LIST(cons(core_id("lambda"), cons(cdr(target), rest)));
    target = car(target);
  }
  *formals = V_FALSE;
  if (is_pair(target)) {
    if (rest == V_NIL) syntax_error("empty procedure body", form);
    *id = car(target);
    *formals = cdr(target);
    *expr = rest;
  } else {
    if (list_length(rest) > 1) syntax_error("bad define", form);
    *id = target;
    *expr = rest == V_NIL ? LIST(core_id("if"), V_FALSE, V_FALSE) : car(rest);
  }
  if (!is_ident(*id)) syntax_error("bad define", form);
}

static Node *define_value(Value id, Value expr, Value formals, uint32_t loc) {
  if (formals == V_FALSE) return expand_named(expr, ident_symbol(id));
  return expand_lambda(formals, expr, ident_symbol(id), loc);
}

static Value cond_expand_forms(Value form) {
  for (Value c = cdr(form); is_pair(c); c = cdr(c)) {
    if (list_length(car(c)) < 1) syntax_error("bad cond-expand clause", form);
    if (core_is(car(car(c)), C_ELSE) || feature_holds(syntax_to_datum(car(car(c)))))
      return cdr(car(c));
  }
  return V_NIL;
}

static Value include_forms(Value form, bool fold) {
  Value out = V_NIL;
  Value scopes = ident_scopes(car(form));
  for (Value n = cdr(form); is_pair(n); n = cdr(n)) {
    if (!is_string(car(n))) syntax_error("bad include", form);
    char *path = string_to_utf8(car(n), NULL);
    Value forms = read_file_forms(path, fold);
    free(path);
    for (; forms != V_NIL; forms = cdr(forms)) out = cons(datum_to_syntax(car(forms), scopes), out);
  }
  return reverse_list(out);
}

static Value prepend(Value forms, Value tail) {
  forms = reverse_list(forms);
  for (; forms != V_NIL; forms = cdr(forms)) tail = cons(car(forms), tail);
  return tail;
}

static Value spliced_copy(Value form) {
  if (list_length(form) < 0) syntax_error("bad begin", form);
  return cdr(form);
}

/* Forms that expand to a sequence spliced into a definition context. */
static bool splice(int code, Value form, Value *out) {
  switch (code) {
    case C_BEGIN: *out = spliced_copy(form); return true;
    case C_COND_EXPAND: *out = cond_expand_forms(form); return true;
    case C_INCLUDE: *out = include_forms(form, false); return true;
    case C_INCLUDE_CI: *out = include_forms(form, true); return true;
    case C_DEFINE_RECORD: *out = LIST(record_definitions(form)); return true;
    case C_DEFINE_VALUES: *out = LIST(values_definitions(form)); return true;
    default: return false;
  }
}

static Node *expand_body(Value forms, uint32_t loc) {
  Body ctx = {new_scope(), V_NIL, bodies};
  need_list(forms, 1, "empty body");
  Body *saved = bodies;
  bodies = &ctx;
  forms = add_scope(forms, ctx.scope);
  int cap = 8, n = 0;
  Var **vars = ast_alloc((size_t)cap * sizeof *vars);
  Value *exprs = ast_alloc((size_t)cap * sizeof *exprs);
  Value *formals = ast_alloc((size_t)cap * sizeof *formals);
  uint32_t *locs = ast_alloc((size_t)cap * sizeof *locs);
  while (is_pair(forms)) {
    Value form = car(forms);
    int code = expand_head(&form);
    Value spliced;
    if (splice(code, form, &spliced)) {
      bool empty_begin = spliced == V_NIL && cdr(forms) == V_NIL;
      forms = empty_begin ? LIST(LIST(core_id("if"), V_FALSE, V_FALSE)) : prepend(spliced, cdr(forms));
      continue;
    }
    if (code == C_DEFINE) {
      if (n == cap) {
#define GROW(a) a = memcpy(ast_alloc((size_t)cap * 2 * sizeof *a), a, (size_t)cap * sizeof *a)
        GROW(vars), GROW(exprs), GROW(formals), GROW(locs);
        cap *= 2;
      }
      Value id;
      split_define(form, &id, &exprs[n], &formals[n]);
      locs[n] = pair_loc(form);
      id = strip_use_scopes(id);
      vars[n++] = bind_var(id, V_FALSE);
    } else if (code == C_DEFINE_SYNTAX) {
      if (need_list(form, 3, "bad define-syntax") != 3 || !is_ident(cadr(form)))
        syntax_error("bad define-syntax", form);
      Value spec = caddr(form), d = is_ident(spec) ? resolve(spec) : V_FALSE;
      bind_ident(strip_use_scopes(cadr(form)),
                 has_type(d, T_MACRO) || denotes_core(d) ? d : make_macro(spec, ctx.scope), true);
    } else {
      car(forms) = form;
      barrier(obj(forms));
      break;
    }
    forms = cdr(forms);
  }
  if (forms == V_NIL) syntax_error("body has no expression", V_FALSE);
  Node **inits = ast_alloc((size_t)n * sizeof *inits);
  for (int i = 0; i < n; i++) {
    Node *e = formals[i] == V_FALSE ? expand(exprs[i])
                                    : expand_lambda(formals[i], exprs[i], vars[i]->name, locs[i]);
    if (e->type == N_LAMBDA && e->val == V_FALSE) e->val = vars[i]->name;
    inits[i] = e;
  }
  int m = (int)list_length(forms);
  Node **k = ast_alloc((size_t)m * sizeof *k);
  for (int i = 0; i < m; i++, forms = cdr(forms)) k[i] = expand(car(forms));
  Node *body = build_letrec(vars, inits, n, node_seq(m, k, loc), loc);
  bodies = saved;
  return body;
}

/* --- expressions ------------------------------------------------------------------ */
static Node *expand_seq(Value forms, uint32_t loc) {
  int n = need_list(forms, 0, "bad sequence");
  Node **k = ast_alloc((size_t)n * sizeof *k);
  for (int i = 0; i < n; i++, forms = cdr(forms)) k[i] = expand(car(forms));
  return node_seq(n, k, loc);
}

static void let_bindings(Value bs, Value form, int *n, Value *ids, Value *exprs) {
  if (list_length(bs) < 0) syntax_error("bad bindings", form);
  Value i = V_NIL, e = V_NIL;
  *n = 0;
  for (; bs != V_NIL; bs = cdr(bs), ++*n) {
    if (list_length(car(bs)) != 2 || !is_ident(car(car(bs)))) syntax_error("bad binding", form);
    i = cons(car(car(bs)), i);
    e = cons(cadr(car(bs)), e);
  }
  *ids = reverse_list(i);
  *exprs = reverse_list(e);
}

static Node *expand_let(Value form, uint32_t loc) {
  need_list(form, 3, "bad let");
  int n;
  Value ids, exprs, name = V_FALSE, bs = cadr(form), body = cddr(form);
  if (is_ident(bs)) {
    need_list(form, 4, "bad named let");
    name = bs;
    bs = caddr(form);
    body = cdr(body);
  }
  let_bindings(bs, form, &n, &ids, &exprs);
  Node **inits = ast_alloc((size_t)n * sizeof *inits);
  Value ids_it = ids;
  for (int i = 0; i < n; i++, exprs = cdr(exprs), ids_it = cdr(ids_it))
    inits[i] = expand_named(car(exprs), ident_symbol(car(ids_it)));
  if (name != V_FALSE) {
    Value scope = new_scope();
    Var **v = ast_alloc(sizeof *v);
    v[0] = bind_var(name, scope);
    Node **lam = ast_alloc(sizeof *lam);
    lam[0] = expand_lambda(add_scope(ids, scope), add_scope(body, scope), ident_symbol(name), loc);
    return build_letrec(v, lam, 1, node_call(node_local(v[0], loc), n, inits, loc), loc);
  }
  Node *lam = expand_lambda(ids, body, V_FALSE, loc);
  return node_let(lam->vars, inits, n, lam->kids[0], loc);
}

static Node *expand_let_star(Value bs, Value body, Value form, uint32_t loc) {
  if (list_length(bs) < 0) syntax_error("bad let*", form);
  if (bs == V_NIL) return expand_body(body, loc);
  if (list_length(car(bs)) != 2) syntax_error("bad binding", form);
  Node **init = ast_alloc(sizeof *init);
  Value scope = new_scope();
  Var **v = ast_alloc(sizeof *v);
  if (!is_ident(car(car(bs)))) syntax_error("bad binding", form);
  init[0] = expand_named(cadr(car(bs)), ident_symbol(car(car(bs))));
  v[0] = bind_var(car(car(bs)), scope);
  return node_let(v, init, 1,
                  expand_let_star(add_scope(cdr(bs), scope), add_scope(body, scope), form, loc), loc);
}

static Node *expand_letrec(Value form, uint32_t loc) {
  need_list(form, 3, "bad letrec");
  int n;
  Value ids, exprs, scope = new_scope();
  let_bindings(cadr(form), form, &n, &ids, &exprs);
  check_distinct(ids);
  exprs = add_scope(exprs, scope);
  Value body = add_scope(cddr(form), scope);
  Var **v = ast_alloc((size_t)n * sizeof *v);
  Node **inits = ast_alloc((size_t)n * sizeof *inits);
  for (int i = 0; i < n; i++, ids = cdr(ids)) v[i] = bind_var(car(ids), scope);
  for (int i = 0; i < n; i++, exprs = cdr(exprs)) inits[i] = expand_named(car(exprs), v[i]->name);
  Node *b = expand_body(body, loc);
  return build_letrec(v, inits, n, b, loc);
}

static Node *expand_or(Value forms, uint32_t loc) {
  if (forms == V_NIL) return node_const(V_FALSE);
  Node *e = expand(car(forms));
  if (cdr(forms) == V_NIL) return e;
  Var **v = ast_alloc(sizeof *v);
  v[0] = new_var(V_FALSE);
  return node_let(v, &e, 1,
                  node_if(node_local(v[0], loc), node_local(v[0], loc), expand_or(cdr(forms), loc), loc), loc);
}

static Node *expand_and(Value forms, uint32_t loc) {
  if (forms == V_NIL) return node_const(V_TRUE);
  Node *e = expand(car(forms));
  if (cdr(forms) == V_NIL) return e;
  return node_if(e, expand_and(cdr(forms), loc), node_const(V_FALSE), loc);
}

static Node *expand_cond(Value clauses, Value form, uint32_t loc) {
  if (clauses == V_NIL) return node_const(V_UNSPEC);
  Value c = car(clauses);
  int n = need_list(c, 1, "bad cond clause");
  if (core_is(car(c), C_ELSE)) {
    if (cdr(clauses) != V_NIL) syntax_error("else is not the last clause", form);
    return expand_seq(cdr(c), loc);
  }
  Node *test = expand(car(c));
  if (n > 1 && !core_is(cadr(c), C_ARROW)) {
    Node *then = expand_seq(cdr(c), loc);
    return node_if(test, then, expand_cond(cdr(clauses), form, loc), loc);
  }
  Var **v = ast_alloc(sizeof *v);
  v[0] = new_var(V_FALSE);
  Node *t = node_local(v[0], loc), *then = t;
  if (n > 1) {
    if (n != 3) syntax_error("bad => clause", form);
    Node *arg = node_local(v[0], loc);
    then = node_call(expand(caddr(c)), 1, &arg, loc);
  }
  return node_let(v, &test, 1, node_if(t, then, expand_cond(cdr(clauses), form, loc), loc), loc);
}

static bool has_unquote(Value x) {
  for (; is_pair(x); x = cdr(x)) {
    if (core_is(car(x), C_UNQUOTE) || core_is(car(x), C_UNQUOTE_SPLICING)) return true;
    if (has_unquote(car(x))) return true;
  }
  if (is_vector(x))
    for (uint32_t i = 0; i < obj(x)->size; i++)
      if (has_unquote(obj(x)->f[i])) return true;
  return core_is(x, C_UNQUOTE);
}

static Node *quasi(Value x, int depth, uint32_t loc);

static Node *quasi_wrap(Value x, int depth, uint32_t loc) { /* (unquote e) kept as data */
  Node *k[2] = {node_const(syntax_to_datum(car(x))), quasi(cdr(x), depth, loc)};
  return core_call("cons", 2, k, loc);
}

static Node *quasi(Value x, int depth, uint32_t loc) {
  if (is_vector(x)) {
    Value l = V_NIL;
    for (uint32_t i = obj(x)->size; i-- > 0;) l = cons(obj(x)->f[i], l);
    if (!has_unquote(x)) return node_const(syntax_to_datum(x));
    Node *e = quasi(l, depth, loc);
    return core_call("list->vector", 1, &e, loc);
  }
  if (!is_pair(x) || !has_unquote(x)) return node_const(syntax_to_datum(x));
  if (core_is(car(x), C_UNQUOTE)) {
    if (list_length(x) != 2) syntax_error("bad unquote", x);
    return depth == 1 ? expand(cadr(x)) : quasi_wrap(x, depth - 1, loc);
  }
  if (core_is(car(x), C_QUASIQUOTE)) return quasi_wrap(x, depth + 1, loc);
  Value head = car(x);
  if (is_pair(head) && core_is(car(head), C_UNQUOTE_SPLICING)) {
    Node *k[2];
    if (depth == 1) {
      if (list_length(head) != 2) syntax_error("bad unquote-splicing", x);
      k[0] = expand(cadr(head));
      if (cdr(x) == V_NIL) return k[0];
      k[1] = quasi(cdr(x), depth, loc);
      return core_call("append", 2, k, loc);
    }
    k[0] = quasi_wrap(head, depth - 1, loc);
    k[1] = quasi(cdr(x), depth, loc);
    return core_call("cons", 2, k, loc);
  }
  Node *k[2] = {quasi(head, depth, loc), quasi(cdr(x), depth, loc)};
  return core_call("cons", 2, k, loc);
}

static Node *expand_let_syntax(Value form, bool recursive, uint32_t loc) {
  need_list(form, 3, "bad let-syntax");
  int n;
  Value ids, specs, scope = new_scope();
  let_bindings(cadr(form), form, &n, &ids, &specs);
  if (recursive) specs = add_scope(specs, scope);
  Value macros = V_NIL;
  for (Value s = specs; s != V_NIL; s = cdr(s)) macros = cons(make_macro(car(s), V_FALSE), macros);
  macros = reverse_list(macros);
  for (; ids != V_NIL; ids = cdr(ids), macros = cdr(macros))
    bind_ident(make_ident(ident_symbol(car(ids)), scopes_add(ident_scopes(car(ids)), scope)), car(macros), true);
  return expand_body(add_scope(cddr(form), scope), loc);
}

static Node *expand_set(Value form, uint32_t loc) {
  if (need_list(form, 3, "bad set!") != 3 || !is_ident(cadr(form))) syntax_error("bad set!", form);
  Node *e = expand(caddr(form));
  Node *ref = reference(cadr(form));
  if (ref->type == N_LOCAL) return node_set(ref->var, e, loc);
  if (fix(obj(ref->val)->f[2]) & CELL_CONST) syntax_error("cannot assign an imported variable", form);
  Node *n = new_node(N_SETGLOBAL, 1, loc);
  n->val = ref->val;
  obj(ref->val)->f[2] = mkfix(fix(obj(ref->val)->f[2]) | CELL_MUTABLE);
  n->kids[0] = e;
  return n;
}

static Node *expand_core(int code, Value form, uint32_t loc) {
  int n = need_list(form, 1, "improper form");
  switch (code) {
    case C_QUOTE:
      if (n != 2) syntax_error("bad quote", form);
      return node_const(syntax_to_datum(cadr(form)));
    case C_QUASIQUOTE:
      if (n != 2) syntax_error("bad quasiquote", form);
      return quasi(cadr(form), 1, loc);
    case C_LAMBDA:
      if (n < 3) syntax_error("bad lambda", form);
      return expand_lambda(cadr(form), cddr(form), V_FALSE, loc);
    case C_SET: return expand_set(form, loc);
    case C_IF:
      if (n != 3 && n != 4) syntax_error("bad if", form);
      {
        Node *a = expand(cadr(form)), *b = expand(caddr(form));
        return node_if(a, b, n == 4 ? expand(cadr(cddr(form))) : node_const(V_UNSPEC), loc);
      }
    case C_BEGIN:
      if (n == 1) syntax_error("empty begin", form);
      return expand_seq(cdr(form), loc);
    case C_LET: return expand_let(form, loc);
    case C_LETSTAR:
      if (n < 3) syntax_error("bad let*", form);
      return expand_let_star(cadr(form), cddr(form), form, loc);
    case C_LETREC: case C_LETRECSTAR: return expand_letrec(form, loc);
    case C_AND: return expand_and(cdr(form), loc);
    case C_OR: return expand_or(cdr(form), loc);
    case C_WHEN: case C_UNLESS: {
      if (n < 2) syntax_error("bad when or unless", form);
      Node *t = expand(cadr(form)), *b = expand_seq(cddr(form), loc);
      Node *none = node_const(V_UNSPEC);
      return code == C_WHEN ? node_if(t, b, none, loc) : node_if(t, none, b, loc);
    }
    case C_COND: return expand_cond(cdr(form), form, loc);
    case C_LET_SYNTAX: return expand_let_syntax(form, false, loc);
    case C_LETREC_SYNTAX: return expand_let_syntax(form, true, loc);
    case C_COND_EXPAND: return expand_seq(cond_expand_forms(form), loc);
    case C_INCLUDE: return expand_seq(include_forms(form, false), loc);
    case C_INCLUDE_CI: return expand_seq(include_forms(form, true), loc);
    case C_SYNTAX_ERROR: {
      char *msg = n > 1 && is_string(cadr(form)) ? string_to_utf8(cadr(form), NULL) : NULL;
      error_kind("syntax", "syntax", msg ? msg : "syntax error", n > 2 ? syntax_to_datum(cddr(form)) : V_NIL);
    }
    case C_DEFINE: case C_DEFINE_SYNTAX: case C_DEFINE_RECORD: case C_DEFINE_VALUES:
      syntax_error("definition in an expression context", form);
    default: syntax_error("misplaced syntactic keyword", form);
  }
}

static Node *expand(Value x) {
  if (++depth > 6000) {
    error_kind("syntax", "expand", "expression nested too deeply", V_NIL);
  }
  uint32_t loc = pair_loc(x);
  int code = expand_head(&x);
  if (!loc) loc = pair_loc(x);
  Node *out;
  if (code) {
    out = expand_core(code, x, loc);
  } else if (is_ident(x)) {
    out = reference(x);
  } else if (is_pair(x)) {
    int n = need_list(x, 1, "improper combination");
    Node **k = ast_alloc((size_t)n * sizeof *k);
    for (int i = 0; i < n; i++, x = cdr(x)) k[i] = expand(car(x));
    out = node_call(k[0], n - 1, k + 1, loc);
  } else if (x == V_NIL) {
    syntax_error("empty combination", x);
  } else {
    out = node_const(syntax_to_datum(x));
  }
  if (depth) depth--;
  return out;
}

/* --- top level ---------------------------------------------------------------------- */
static Node *top_form(Value form);

static Node *top_sequence(Value forms, uint32_t loc) {
  int n = need_list(forms, 0, "bad begin");
  Node **k = ast_alloc((size_t)(n + 1) * sizeof *k);
  for (int i = 0; i < n; i++, forms = cdr(forms)) k[i] = top_form(car(forms));
  return node_seq(n, k, loc);
}

static Node *top_form(Value form) {
  uint32_t loc = pair_loc(form);
  int code = expand_head(&form);
  Value spliced;
  if (splice(code, form, &spliced)) return top_sequence(spliced, loc);
  if (code == C_DEFINE) {
    Value id, expr, formals;
    split_define(form, &id, &expr, &formals);
    Value cell = define_cell(id);
    Node *n = new_node(N_DEFGLOBAL, 1, loc);
    n->val = cell;
    n->kids[0] = define_value(id, expr, formals, loc);
    return n;
  }
  if (code == C_DEFINE_SYNTAX) {
    if (need_list(form, 3, "bad define-syntax") != 3 || !is_ident(cadr(form)))
      syntax_error("bad define-syntax", form);
    Value spec = caddr(form), d = is_ident(spec) ? resolve(spec) : V_FALSE;
    bind_ident(cadr(form), has_type(d, T_MACRO) || denotes_core(d) ? d : make_macro(spec, V_FALSE), false);
    return node_const(V_UNSPEC);
  }
  if (code == C_IMPORT) return expand_import(syntax_to_datum(cdr(form)), toplevel_env);
  if (code == C_DEFINE_LIBRARY) return expand_library(syntax_to_datum(form));
  return expand(form);
}

Node *expand_toplevel(Value form, Value env) {
  Value saved = toplevel_env;
  Body *saved_bodies = bodies;
  bodies = NULL;
  toplevel_env = env;
  Node *n = top_form(datum_to_syntax(form, scope_set(obj(env)->f[0])));
  bodies = saved_bodies;
  toplevel_env = saved;
  return n;
}

void init_syntax(void);
void init_expander(void) {
  static const struct { const char *name; int code; } forms[] = {
      {"quote", C_QUOTE}, {"quasiquote", C_QUASIQUOTE}, {"lambda", C_LAMBDA}, {"define", C_DEFINE},
      {"set!", C_SET}, {"if", C_IF}, {"begin", C_BEGIN}, {"let", C_LET}, {"let*", C_LETSTAR},
      {"letrec", C_LETREC}, {"letrec*", C_LETRECSTAR}, {"and", C_AND}, {"or", C_OR},
      {"when", C_WHEN}, {"unless", C_UNLESS}, {"cond", C_COND}, {"define-syntax", C_DEFINE_SYNTAX},
      {"let-syntax", C_LET_SYNTAX}, {"letrec-syntax", C_LETREC_SYNTAX},
      {"define-record-type", C_DEFINE_RECORD}, {"define-values", C_DEFINE_VALUES},
      {"include", C_INCLUDE}, {"include-ci", C_INCLUDE_CI}, {"cond-expand", C_COND_EXPAND},
      {"syntax-error", C_SYNTAX_ERROR}, {"import", C_IMPORT}, {"define-library", C_DEFINE_LIBRARY},
      {"syntax-rules", C_SYNTAX_RULES}, {"else", C_ELSE}, {"=>", C_ARROW}, {"...", C_ELLIPSIS},
      {"_", C_UNDERSCORE}, {"unquote", C_UNQUOTE}, {"unquote-splicing", C_UNQUOTE_SPLICING}};
  init_syntax();
  gc_add_root(&core_env);
  gc_add_root(&current_file);
  gc_add_root(&toplevel_env);
  core_env = make_env(LIST(intern("quillwort"), intern("core")));
  for (size_t i = 0; i < sizeof forms / sizeof forms[0]; i++)
    env_bind(core_env, intern(forms[i].name), mkchar((uint32_t)forms[i].code));
}
