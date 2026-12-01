/* Start the runtime and call into the prelude. */
#include "ast.h"
#include "jit.h"

void init_number_prims(void);
void init_table_prims(void);
void init_port_prims(void);
void init_data_prims(void);
void init_text_prims(void);
void init_codegen_prims(void);
void init_library_prims(void);

void runtime_init(size_t nursery);
void runtime_init(size_t nursery) {
  gc_init(nursery);
  vm_init();
  jit_init();
  init_number_prims();
  init_table_prims();
  init_port_prims();
  init_data_prims();
  init_text_prims();
  init_codegen_prims();
  init_library_prims();
  init_expander();
  init_libraries();
}

/* apply a (quillwort core) procedure to constants */
Value run_core(const char *name, int n, const Value *args, bool *ok);
Value run_core(const char *name, int n, const Value *args, bool *ok) {
  ast_reset();
  Node *k[8], *f = new_node(N_GLOBAL, 0, 0);
  f->val = env_cell(core_env, intern(name));
  for (int i = 0; i < n; i++) k[i] = node_const(args[i]);
  Value r = V_FALSE;
  *ok = vm_run(compile_thunk(node_call(f, n, k, 0), V_FALSE), &r);
  return r;
}
