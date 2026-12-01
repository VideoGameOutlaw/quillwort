/* Interface between the VM and the native compiler. */
#ifndef QW_JIT_H
#define QW_JIT_H

#include "vm.h"

#if defined(__x86_64__) && !defined(QW_NO_JIT)
#define QW_JIT 1
#else
#define QW_JIT 0
#endif

/* Status returned by native code. */
enum { EXIT_RETURN, EXIT_CALL, EXIT_DEOPT, EXIT_LOOP };

void jit_init(void);
bool jit_compile(Code *c);
int jit_enter(void *address, Value result); /* runs from vm.fp */

/* Slow paths called from native code. */
Value rt_arith(int64_t op, Value a, Value b);
Value rt_compare(int64_t op, Value a, Value b);

#endif
