/* Control flow and closure analysis: contification turns procedures that are
 * only tail called into loops; lambda lifting passes free variables of known
 * procedures as extra parameters so no closure has to be allocated. */
#include "ast.h"

enum { MAX_LIFTED_PARAMS = 10 };
static int stamp;

static void mark_bound(Node *n, int s) {
  for (int i = 0; i < n->nvars; i++) n->vars[i]->mark = s;
  for (int i = 0; i < n->n; i++) mark_bound(n->kids[i], s);
}
static void collect_free(Node *n, int s, Var ***out, int *count, int *cap) {
  Var *v = n->var;
  if (v && v->mark != s && !v->fixed) {
    v->mark = s;
    if (*count == *cap) {
      Var **grown = ast_alloc((size_t)*cap * 2 * sizeof *grown);
      memcpy(grown, *out, (size_t)*count * sizeof *grown);
      *out = grown;
      *cap *= 2;
    }
    (*out)[(*count)++] = v;
  }
  for (int i = 0; i < n->n; i++) collect_free(n->kids[i], s, out, count, cap);
}
int free_vars(Node *n, Var ***out) {
  int count = 0, cap = 8;
  *out = ast_alloc((size_t)cap * sizeof **out);
  mark_bound(n, ++stamp);
  collect_free(n, stamp, out, &count, &cap);
  return count;
}

/* number of calls to v in tail position of the current function */
static int tail_calls(Node *n, Var *v, int argc) {
  switch (n->type) {
    case N_CALL: return n->kids[0]->var == v && n->kids[0]->type == N_LOCAL && n->n - 1 == argc;
    case N_IF: return tail_calls(n->kids[1], v, argc) + tail_calls(n->kids[2], v, argc);
    case N_SEQ: case N_LET: case N_FIX: return tail_calls(n->kids[n->n - 1], v, argc);
    case N_LOOP: return tail_calls(n->kids[0]->kids[0], v, argc) + tail_calls(n->kids[1], v, argc);
    default: return 0;
  }
}
static int count_refs(Node *n, Var *v) {
  int c = n->var == v;
  for (int i = 0; i < n->n; i++) c += count_refs(n->kids[i], v);
  return c;
}

static Node *contify(Node *fix) {
  Var *v = fix->vars[0];
  Node *lam = fix->kids[0], *body = fix->kids[1];
  if (lam->rest) return NULL;
  int refs = count_refs(fix, v);
  if (refs != tail_calls(body, v, lam->nvars) + tail_calls(lam->kids[0], v, lam->nvars)) return NULL;
  Node *loop = new_node(N_LOOP, 2, fix->loc);
  loop->vars = fix->vars;
  loop->nvars = 1;
  loop->kids[0] = lam;
  loop->kids[1] = body;
  return loop;
}

/* call sites of the group: -1 when a variable escapes or arity mismatches */
static int check_known(Node *n, Node *fix) {
  int start = 0;
  if (n->type == N_CALL && n->kids[0]->type == N_LOCAL)
    for (int i = 0; i < fix->nvars; i++)
      if (fix->vars[i] == n->kids[0]->var) {
        if (n->n - 1 != fix->kids[i]->nvars) return -1;
        start = 1;
      }
  if (n->type == N_LOCAL || n->type == N_SETLOCAL)
    for (int i = 0; i < fix->nvars; i++)
      if (fix->vars[i] == n->var) return -1;
  for (int i = start; i < n->n; i++)
    if (check_known(n->kids[i], fix) < 0) return -1;
  return 0;
}

static void add_args(Node *n, Node *fix, Var **fv, int nfv) {
  for (int i = 0; i < n->n; i++) add_args(n->kids[i], fix, fv, nfv);
  if (n->type != N_CALL || n->kids[0]->type != N_LOCAL) return;
  for (int i = 0; i < fix->nvars; i++)
    if (fix->vars[i] == n->kids[0]->var) {
      Node **k = ast_alloc((size_t)(n->n + nfv) * sizeof *k);
      if (n->n) memcpy(k, n->kids, (size_t)n->n * sizeof *k);
      for (int j = 0; j < nfv; j++) k[n->n + j] = node_local(fv[j], n->loc);
      n->kids = k;
      n->n += nfv;
      return;
    }
}
static void rename_vars(Node *n) {
  if (n->var && n->var->rename) n->var = n->var->rename;
  for (int i = 0; i < n->n; i++) rename_vars(n->kids[i]);
}

static void lift(Node *fix) {
  int nv = fix->nvars;
  for (int i = 0; i < nv; i++)
    if (fix->kids[i]->rest || fix->vars[i]->sets) return;
  if (check_known(fix, fix) < 0) return;
  /* free variables of the whole group */
  Node *group = new_node(N_SEQ, nv, 0);
  if (nv) memcpy(group->kids, fix->kids, (size_t)nv * sizeof *fix->kids);
  Var **all, **fv;
  int n = free_vars(group, &all), nfv = 0;
  fv = ast_alloc((size_t)(n + 1) * sizeof *fv);
  for (int i = 0; i < n; i++) {
    bool member = false;
    for (int j = 0; j < nv; j++) member |= all[i] == fix->vars[j];
    if (member) continue;
    if (all[i]->sets) return;
    fv[nfv++] = all[i];
  }
  if (!nfv) return;
  for (int i = 0; i < nv; i++)
    if (fix->kids[i]->nvars + nfv > MAX_LIFTED_PARAMS) return;
  add_args(fix, fix, fv, nfv);
  for (int i = 0; i < nv; i++) {
    Node *lam = fix->kids[i];
    Var **vars = ast_alloc((size_t)(lam->nvars + nfv) * sizeof *vars);
    memcpy(vars, lam->vars, (size_t)lam->nvars * sizeof *vars);
    for (int j = 0; j < nfv; j++) vars[lam->nvars + j] = fv[j]->rename = new_var(fv[j]->name);
    lam->vars = vars;
    lam->nvars += nfv;
    rename_vars(lam->kids[0]);
    for (int j = 0; j < nfv; j++) fv[j]->rename = NULL;
  }
}

/* Shared closures: free variables that every procedure of a recursive group
 * captures move into one record, and each closure keeps just the record. Only
 * variables common to all members qualify, so nothing lives longer than it
 * would with flat closures. Returns the group wrapped in the record's let. */
static void read_from_record(Node *n, Var *record, Var **vars, int nvars) {
  static int vector_ref = -1;
  if (vector_ref < 0) vector_ref = find_prim("vector-ref");
  for (int i = 0; i < n->n; i++) {
    Node *k = n->kids[i];
    int at = -1;
    for (int j = 0; k->type == N_LOCAL && j < nvars; j++)
      if (vars[j] == k->var) at = j;
    if (at < 0) {
      read_from_record(k, record, vars, nvars);
      continue;
    }
    Node *ref = new_node(N_PRIM, 2, k->loc);
    ref->prim = vector_ref;
    ref->kids[0] = node_local(record, k->loc);
    ref->kids[1] = node_const(mkfix(at));
    n->kids[i] = ref;
  }
}

static Node *share(Node *fix) {
  int nv = fix->nvars, common = 0;
  if (nv < 2) return fix;
  Var **first, **vars;
  int n = free_vars(fix->kids[0], &first);
  vars = ast_alloc((size_t)(n + 1) * sizeof *vars);
  for (int i = 0; i < n; i++) {
    bool all = !first[i]->sets;
    for (int k = 0; k < nv; k++)
      all = all && first[i] != fix->vars[k] && count_refs(fix->kids[k], first[i]) > 0;
    if (all) vars[common++] = first[i];
  }
  if (common < 3) return fix; /* a record would not pay for itself */
  Var *record = new_var(V_FALSE);
  Node *make = new_node(N_PRIM, common, fix->loc);
  make->prim = find_prim("vector");
  for (int i = 0; i < common; i++) make->kids[i] = node_local(vars[i], fix->loc);
  for (int k = 0; k < nv; k++) read_from_record(fix->kids[k], record, vars, common);
  Node *let = new_node(N_LET, 2, fix->loc);
  let->vars = ast_alloc(sizeof(Var *));
  let->vars[0] = record;
  let->nvars = 1;
  let->kids[0] = make;
  let->kids[1] = fix;
  return let;
}

/* lambdas bound by let move to a fix around the body */
static Node *split_let(Node *n) {
  int nv = n->nvars, plain = 0, lams = 0;
  for (int i = 0; i < nv; i++) lams += n->kids[i]->type == N_LAMBDA && !n->vars[i]->sets;
  if (!lams) return n;
  Node *body = n->kids[nv];
  Var **pv = ast_alloc((size_t)(nv + 1) * sizeof *pv);
  Node **pk = ast_alloc((size_t)(nv + 1) * sizeof *pk);
  for (int i = 0; i < nv; i++) {
    if (n->kids[i]->type == N_LAMBDA && !n->vars[i]->sets) {
      Node *fix = new_node(N_FIX, 2, n->loc);
      fix->vars = ast_alloc(sizeof(Var *));
      fix->vars[0] = n->vars[i];
      fix->nvars = 1;
      fix->kids[0] = n->kids[i];
      fix->kids[1] = body;
      body = fix;
    } else {
      pv[plain] = n->vars[i];
      pk[plain++] = n->kids[i];
    }
  }
  if (!plain) return body;
  Node *let = new_node(N_LET, plain + 1, n->loc);
  let->vars = pv;
  let->nvars = plain;
  if (plain) memcpy(let->kids, pk, (size_t)plain * sizeof *pk);
  let->kids[plain] = body;
  return let;
}

Node *lift_and_contify(Node *n) {
  if (n->type == N_LET) {
    Node *s = split_let(n);
    if (s != n) return lift_and_contify(s);
  }
  if (n->type == N_FIX && n->nvars == 1) {
    Node *loop = contify(n);
    if (loop) n = loop;
  }
  for (int i = 0; i < n->n; i++) n->kids[i] = lift_and_contify(n->kids[i]);
  if (n->type == N_FIX) {
    if (n->nvars == 1) { /* the bodies may have become contifiable */
      Node *loop = contify(n);
      if (loop) return loop;
    }
    lift(n);
    return share(n);
  }
  return n;
}
