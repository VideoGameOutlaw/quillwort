/* AST rewriting: beta reduction, copy and constant propagation, inlining of
 * single-use and small procedures, constant folding and dead code removal. */
#include "ast.h"
#include "bytecode.h"

int opt_level = 2;
static bool changed;
static int inline_budget;

/* --- usage counts --------------------------------------------------------------- */
static void clear_counts(Node *n) {
  for (int i = 0; i < n->nvars; i++) {
    Var *v = n->vars[i];
    v->refs = v->calls = v->sets = 0;
    v->subst = NULL;
    v->lambda = NULL;
  }
  for (int i = 0; i < n->n; i++) clear_counts(n->kids[i]);
}
static void count(Node *n) {
  if (n->type == N_LOCAL) n->var->refs++;
  if (n->type == N_SETLOCAL) n->var->sets++;
  if (n->type == N_CALL && n->kids[0]->type == N_LOCAL) n->kids[0]->var->calls++;
  for (int i = 0; i < n->n; i++) count(n->kids[i]);
}

static bool mentions(Node *n, Var *v) {
  if (n->var == v) return true;
  for (int i = 0; i < n->n; i++)
    if (mentions(n->kids[i], v)) return true;
  return false;
}

static int size_of(Node *n, int limit) {
  int s = 1;
  if (n->type == N_LAMBDA || n->type == N_FIX) s += 4;
  for (int i = 0; i < n->n && s < limit; i++) s += size_of(n->kids[i], limit - s);
  return s;
}

static bool is_pure(Node *n) {
  switch (n->type) {
    case N_CONST: case N_LOCAL: case N_LAMBDA: return true;
    case N_GLOBAL: return (fix(obj(n->val)->f[2]) & CELL_CONST) && cell_value(n->val) != V_UNBOUND;
    case N_PRIM: if (!(prims[n->prim].flags & PF_PURE)) return false; break;
    case N_IF: case N_SEQ: case N_LET: break;
    case N_FIX: return is_pure(n->kids[n->n - 1]);
    default: return false;
  }
  for (int i = 0; i < n->n; i++)
    if (!is_pure(n->kids[i])) return false;
  return true;
}

/* --- copying with fresh variables -------------------------------------------------- */
static Node *copy(Node *n) {
  Node *c = new_node(n->type, n->n, n->loc);
  Node **kids = c->kids;
  *c = *n;
  c->kids = kids;
  if (n->nvars) {
    c->vars = ast_alloc((size_t)n->nvars * sizeof(Var *));
    for (int i = 0; i < n->nvars; i++) {
      Var *v = c->vars[i] = new_var(n->vars[i]->name);
      v->sets = n->vars[i]->sets; /* keeps it from being treated as constant */
      n->vars[i]->rename = v;
    }
  }
  if (n->var && n->var->rename) c->var = n->var->rename;
  for (int i = 0; i < n->n; i++) kids[i] = copy(n->kids[i]);
  for (int i = 0; i < n->nvars; i++) n->vars[i]->rename = NULL;
  return c;
}

static Node *simplify(Node *n);

/* (lambda (x ...) body) applied to args becomes a let */
static Node *beta(Node *lam, Node **args, uint32_t loc) {
  if (!lam->nvars) return lam->kids[0];
  Node *let = new_node(N_LET, lam->nvars + 1, loc);
  let->vars = lam->vars;
  let->nvars = lam->nvars;
  if (lam->nvars) memcpy(let->kids, args, (size_t)lam->nvars * sizeof *args);
  let->kids[lam->nvars] = lam->kids[0];
  return let;
}

static bool inlinable_global(Node *n) {
  return n->type == N_GLOBAL && (fix(obj(n->val)->f[2]) & (CELL_CONST | CELL_MUTABLE)) == CELL_CONST &&
         is_prim(cell_value(n->val));
}

static bool all_numbers(Node *n) {
  for (int i = 0; i < n->n; i++)
    if (n->kids[i]->type != N_CONST || !is_fix(n->kids[i]->val)) return false;
  return true;
}

static Node *simplify_prim(Node *n) {
  const Prim *p = &prims[n->prim];
  bool consts = true;
  for (int i = 0; i < n->n; i++) consts &= n->kids[i]->type == N_CONST;
  if (((p->flags & PF_FOLD) && all_numbers(n)) || ((p->flags & PF_PURE) && consts && n->n)) {
    Value args[16];
    if (n->n <= 16) {
      for (int i = 0; i < n->n; i++) args[i] = n->kids[i]->val;
      changed = true;
      return node_const(p->fn(n->n, args));
    }
  }
  if (n->n > 2 && p->name[1] == 0 && strchr("+*-", p->name[0])) {
    /* left fold to binary operations */
    Node *acc = n->kids[0];
    for (int i = 1; i < n->n; i++) {
      Node *b = new_node(N_PRIM, 2, n->loc);
      b->prim = n->prim;
      b->kids[0] = acc;
      b->kids[1] = n->kids[i];
      acc = b;
    }
    changed = true;
    return acc;
  }
  return n;
}

static Node *simplify_call(Node *n) {
  Node *f = n->kids[0];
  int argc = n->n - 1;
  if (f->type == N_LOCAL && f->var->lambda && !f->var->sets) {
    Node *lam = f->var->lambda;
    Var *v = f->var;
    bool once = v->refs == 1 && v->calls == 1;
    if (!lam->rest && lam->nvars == argc) {
      if (once) {
        changed = true;
        v->lambda = NULL;
        v->refs = 0; /* the binding is now dead */
        return simplify(beta(lam, n->kids + 1, n->loc));
      }
      if (inline_budget > 0 && size_of(lam->kids[0], 13) < 13) {
        changed = true;
        inline_budget--;
        Node *c = copy(lam);
        count(c); /* its references are additional ones */
        v->refs--;
        v->calls--;
        return beta(c, n->kids + 1, n->loc);
      }
    }
  }
  if (f->type == N_LAMBDA && !f->rest && f->nvars == argc) {
    changed = true;
    return simplify(beta(f, n->kids + 1, n->loc));
  }
  if (inlinable_global(f)) {
    int idx = (int)obj(cell_value(f->val))->f[0];
    const Prim *p = &prims[idx];
    if (!(p->flags & PF_SPECIAL) && argc >= p->min && (p->max < 0 || argc <= p->max)) {
      Node *c = new_node(N_PRIM, argc, n->loc);
      c->prim = idx;
      if (argc) memcpy(c->kids, n->kids + 1, (size_t)argc * sizeof *c->kids);
      changed = true;
      return simplify_prim(c);
    }
  }
  if (f->type == N_LET || f->type == N_SEQ) {
    /* pull the operator out: ((let (...) f) args) */
    if (argc == 0) {
      f->kids[f->n - 1] = node_call(f->kids[f->n - 1], 0, NULL, n->loc);
      changed = true;
      return f;
    }
  }
  return n;
}

static Node *simplify_let(Node *n) {
  int keep = 0, nv = n->nvars;
  for (int i = 0; i < nv; i++) {
    Var *v = n->vars[i];
    Node *init = n->kids[i];
    if (!v->sets) {
      if (init->type == N_CONST && init->val != V_UNBOUND) v->subst = init;
      else if (init->type == N_LOCAL && !init->var->sets) v->subst = init;
      else if (inlinable_global(init)) v->subst = init;
      else if (init->type == N_LAMBDA) v->lambda = init;
    }
  }
  n->kids[nv] = simplify(n->kids[nv]);
  Node **effects = ast_alloc((size_t)(nv + 1) * sizeof *effects);
  int ne = 0;
  bool only_effects_before = true;
  for (int i = 0; i < nv; i++) {
    Var *v = n->vars[i];
    Node *init = n->kids[i];
    bool dead = v->subst || (v->refs == 0 && !v->sets);
    if (dead && is_pure(init)) {
      changed = true;
      continue;
    }
    if (dead && only_effects_before) {
      effects[ne++] = init;
      changed = true;
      continue;
    }
    only_effects_before = false;
    n->vars[keep] = v;
    n->kids[keep++] = init;
  }
  Node *body = n->kids[nv];
  if (keep != nv) {
    if (keep == 0) {
      if (!ne) return body;
      effects[ne++] = body;
      return node_seq(ne, effects, n->loc);
    }
    Node *let = new_node(N_LET, keep + 1, n->loc);
    let->vars = n->vars;
    let->nvars = keep;
    if (keep) memcpy(let->kids, n->kids, (size_t)keep * sizeof *n->kids);
    let->kids[keep] = body;
    n = let;
    if (ne) {
      effects[ne++] = n;
      return node_seq(ne, effects, n->loc);
    }
  }
  return n;
}

static Node *simplify_fix(Node *n) {
  int nv = n->nvars;
  if (nv == 1) {
    /* a non-recursive procedure may be inlined like a let-bound one */
    Var *v = n->vars[0];
    if (!mentions(n->kids[0], v)) v->lambda = n->kids[0];
  }
  n->kids[nv] = simplify(n->kids[nv]);
  int keep = 0;
  for (int i = 0; i < nv; i++) {
    if (n->vars[i]->refs == 0) {
      changed = true;
      continue;
    }
    n->vars[keep] = n->vars[i];
    n->kids[keep++] = n->kids[i];
  }
  if (keep == 0) return n->kids[nv];
  n->kids[keep] = n->kids[nv];
  n->nvars = keep;
  n->n = keep + 1;
  return n;
}

static bool const_truth(Node *n, bool *truth) {
  if (n->type == N_CONST) return *truth = truthy(n->val), true;
  if (n->type == N_LAMBDA) return *truth = true, true;
  return false;
}

static Node *simplify(Node *n) {
  if (n->type == N_LOCAL) {
    while (n->type == N_LOCAL && n->var->subst) {
      n->var->refs--;
      Node *s = n->var->subst;
      changed = true;
      if (s->type == N_LOCAL) s->var->refs++;
      n = s->type == N_LOCAL ? node_local(s->var, n->loc) : copy(s);
    }
    return n;
  }
  int last = n->n - (n->type == N_LET || n->type == N_FIX);
  for (int i = 0; i < last; i++) n->kids[i] = simplify(n->kids[i]);
  switch (n->type) {
    case N_CALL: return simplify_call(n);
    case N_PRIM: return simplify_prim(n);
    case N_LET: return simplify_let(n);
    case N_FIX: return simplify_fix(n);
    case N_IF: {
      bool t;
      if (const_truth(n->kids[0], &t)) {
        changed = true;
        return n->kids[t ? 1 : 2];
      }
      Node *c = n->kids[0];
      if (c->type == N_PRIM && !strcmp(prims[c->prim].name, "not")) {
        changed = true;
        return node_if(c->kids[0], n->kids[2], n->kids[1], n->loc);
      }
      if (c->type == N_SEQ) {
        Node *inner = node_if(c->kids[c->n - 1], n->kids[1], n->kids[2], n->loc);
        c->kids[c->n - 1] = inner;
        changed = true;
        return c;
      }
      if (c->type == N_LET) { /* (if (let (...) t) a b): float the let out */
        c->kids[c->n - 1] = node_if(c->kids[c->n - 1], n->kids[1], n->kids[2], n->loc);
        changed = true;
        return c;
      }
      if (c->type == N_IF && c->kids[1]->type == N_CONST && c->kids[2]->type == N_CONST &&
          truthy(c->kids[1]->val) != truthy(c->kids[2]->val)) {
        changed = true;
        bool flip = !truthy(c->kids[1]->val);
        return node_if(c->kids[0], n->kids[flip ? 2 : 1], n->kids[flip ? 1 : 2], n->loc);
      }
      return n;
    }
    case N_SEQ: {
      Node **k = ast_alloc(256 * sizeof *k);
      int m = 0;
      if (n->n > 100) return n;
      for (int i = 0; i < n->n; i++) {
        Node *e = n->kids[i];
        if (i < n->n - 1 && is_pure(e)) continue;
        if (e->type == N_SEQ && m + e->n < 200) {
          for (int j = 0; j < e->n; j++)
            if (i == n->n - 1 || j < e->n - 1 || !is_pure(e->kids[j])) k[m++] = e->kids[j];
        } else {
          k[m++] = e;
        }
      }
      if (m == n->n) return n;
      return node_seq(m, k, n->loc);
    }
    default: return n;
  }
}

Node *optimise(Node *n) {
  for (int round = 0; round < (opt_level ? 4 : 0); round++) {
    changed = false;
    inline_budget = 60;
    clear_counts(n);
    count(n);
    n = simplify(n);
    if (!changed) break;
  }
  clear_counts(n);
  count(n);
  return lift_and_contify(n);
}

void dump_ast(StrBuf *b, Node *n) {
  static const char *const names[] = {"const", "local", "set-local!", "global", "set-global!",
                                      "define", "if", "lambda", "seq", "call", "prim", "let",
                                      "fix", "loop"};
  char *s;
  sb_printf(b, "(%s", names[n->type]);
  if (n->type == N_PRIM) sb_printf(b, " %s", prims[n->prim].name);
  if (n->type == N_CONST) s = value_to_cstr(n->val, true), sb_printf(b, " %.60s", s);
  if (n->var) s = value_to_cstr(n->var->name, true), sb_printf(b, " %s", s);
  if (n->type >= N_GLOBAL && n->type <= N_DEFGLOBAL && n->type != N_SETLOCAL)
    s = value_to_cstr(obj(n->val)->f[1], true), sb_printf(b, " %s", s);
  if (n->nvars) {
    sb_puts(b, " [");
    for (int i = 0; i < n->nvars; i++)
      s = value_to_cstr(n->vars[i]->name, true), sb_printf(b, i ? " %s" : "%s", s);
    sb_puts(b, "]");
  }
  for (int i = 0; i < n->n; i++) {
    sb_puts(b, " ");
    dump_ast(b, n->kids[i]);
  }
  sb_puts(b, ")");
}
