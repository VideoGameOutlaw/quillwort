/* Segmented stack and continuations. */
#ifndef QW_STACK_H
#define QW_STACK_H

#include "vm.h"

void stack_init(void);
Value stack_capture(Value *fp, bool one_shot); /* make everything below fp a continuation */
Value *stack_grow(Value *fp, int nargs, int need); /* move the new frame at fp to a new segment */
/* Reinstate the continuation in vm.link; returns the fp of the (empty) callee
 * frame whose return information describes where to resume, or NULL at the end. */
Value *stack_underflow(void);
void stack_throw(Value kont);
void stack_reset(void);
extern int poll_nargs; /* live arguments of the top frame during a collection, -1: use vm.pc */

#endif
