/* Support for programs written by --emit-c. */
#ifndef QW_IMAGE_H
#define QW_IMAGE_H

#include "vm.h"

Value image_symbol(const char *s, size_t n);
Value image_string(const char *s, size_t n);
Value image_bytes(const char *s, size_t n);
Value image_flonum(uint64_t bits);
Value image_number(const char *text);
Value image_closure(void);
void image_set_closure(Value closure, Code *code);
Value image_cell(Value name, int core);
Value image_prim(const char *name);
Code *image_code(Value name, int ninsns, int nconsts, int nslots, int nparams, int rest);
int image_main(int argc, char **argv, int (*const *forms)(void), int nvalues, int ncodes,
               Value **values, Code ***codes);

Value repl_env(void);
Value compile_form(Value form, Value env);

#endif
