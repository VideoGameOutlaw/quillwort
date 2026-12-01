/* Core language produced by the expander and rewritten by the optimiser. */
#ifndef QW_AST_H
#define QW_AST_H

#include "vm.h"

typedef struct Node Node;
typedef struct Var {
  Value name;
  Node *lambda;     /* bound lambda when the variable comes from a Fix */
  struct Var *rename;
  Node *subst;      /* replacement chosen by the optimiser */
  int refs, calls, sets;
  int owner, slot;  /* code generator: function id and frame slot */
  Value fixed;      /* statically allocated closure, or 0 */
  void *loop;       /* code generator state of the loop it names */
  int mark;
} Var;

enum NodeType {
  N_CONST, N_LOCAL, N_SETLOCAL, N_GLOBAL, N_SETGLOBAL, N_DEFGLOBAL, N_IF,
  N_LAMBDA, N_SEQ, N_CALL, N_PRIM, N_LET, N_FIX, N_LOOP
};

/*  CONST val | LOCAL var | SETLOCAL var kids[0] | GLOBAL val=cell
 *  SETGLOBAL / DEFGLOBAL val=cell kids[0] | IF kids[0..2] | SEQ kids
 *  LAMBDA vars=params rest kids[0]=body val=name | CALL kids[0]=operator
 *  PRIM prim kids | LET vars kids=inits+body | FIX vars kids=lambdas+body
 *  LOOP vars=[name] kids[0]=lambda kids[1]=entry expression (contified Fix)  */
struct Node {
  uint8_t type;
  bool rest;
  uint32_t loc;
  int n, prim;
  Value val, file;
  Var *var;
  Var **vars;
  int nvars;
  Node **kids;
};

void *ast_alloc(size_t n);
void ast_reset(void);
Var *new_var(Value name);
Node *new_node(int type, int nkids, uint32_t loc);
Node *node_const(Value v);
Node *node_local(Var *v, uint32_t loc);
Node *node_if(Node *a, Node *b, Node *c, uint32_t loc);
Node *node_seq(int n, Node **k, uint32_t loc);
Node *node_call(Node *f, int n, Node **args, uint32_t loc);

/* expander */
Node *expand_toplevel(Value form, Value env);
Value make_env(Value name);
void env_bind(Value env, Value symbol, Value denotation);
Value env_lookup(Value env, Value symbol); /* denotation or V_FALSE */
Value env_cell(Value env, Value symbol);   /* cell, created when missing */
extern Value core_env, current_file;
void init_expander(void);
void init_libraries(void);
void init_compile_prims(void);

/* library system */
Node *expand_import(Value sets, Value env);
Node *expand_library(Value form);
bool library_exists(Value name);
bool feature_holds(Value req);
Value read_file_forms(const char *path, bool fold_case);
Value datum_of(Value syntax);

/* optimiser and code generator */
Node *optimise(Node *n);
Node *lift_and_contify(Node *n);
int free_vars(Node *lambda, Var ***out); /* static closures excluded */
Value compile_thunk(Node *body, Value name); /* closure of no arguments */
void dump_ast(StrBuf *b, Node *n);
extern int opt_level;
extern bool debug_code;

#endif
