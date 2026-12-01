/* The interpreter: portable tier, profiler of types, and the place every
 * native exit comes back to. */
#include <math.h>
#include <stdlib.h>

#include "bytecode.h"
#include "jit.h"
#include "number.h"
#include "stack.h"
#include "tools.h"

VM vm;
Prim *prims;
int nprims;
static bool in_call; /* errors now belong to the frame being entered */

void add_prims(const Prim *t, int n) {
  prims = realloc(prims, (size_t)(nprims + n) * sizeof *prims);
  memcpy(prims + nprims, t, (size_t)n * sizeof *t);
  nprims += n;
}
int find_prim(const char *name) {
  for (int i = 0; i < nprims; i++)
    if (!strcmp(prims[i].name, name)) return i;
  return -1;
}

void vm_request_safepoint(void) { vm.limit = NULL; }

/* --- errors ---------------------------------------------------------------------- */
void throw_condition(Value condition) {
  vm.pending = condition;
  if (!vm.escape_ready) {
    char *s = value_to_cstr(condition, true);
    fprintf(stderr, "quillwort: fatal: %s\n", s);
    exit(70);
  }
  longjmp(vm.escape, 1);
}

/* A condition is described to Scheme as #(kind who message irritants). */
void error_kind(const char *kind, const char *who, const char *msg, Value irritant) {
  StrBuf b = {0};
  sb_printf(&b, "%s: %s", who, msg);
  Value v = make_vector(3, V_FALSE);
  obj(v)->f[0] = intern(kind);
  obj(v)->f[1] = sb_finish(&b);
  obj(v)->f[2] = irritant;
  throw_condition(v);
}
void error_msg(const char *who, const char *msg, Value irritant) {
  error_kind("error", who, msg, LIST(irritant));
}
void type_error(const char *who, const char *expected, Value got) {
  char buf[128];
  snprintf(buf, sizeof buf, "expected %s", expected);
  error_kind("type", who, buf, LIST(got));
}

Value vm_make_values(int n, const Value *v) { return n == 1 ? v[0] : mkobj(T_VALUES, n, v); }

/* --- safepoints --------------------------------------------------------------------- */
/* Returns a procedure the VM must call before going on, or V_FALSE. */
static Value safepoint(int nargs) {
  vm.limit = vm.real_limit;
  poll_nargs = nargs;
  if (vm.profile_tick) profile_sample();
  if (gc_pending()) gc_collect(false);
  if (gc_stress) vm.limit = NULL;
  if (vm.interrupt) {
    vm.interrupt = 0;
    return vm.interrupt_hook;
  }
  if (nargs >= 0 && vm.finaliser_hook != V_FALSE) {
    Value f = gc_next_finalised();
    if (f != V_FALSE) {
      vm.pending = f;
      vm_request_safepoint();
      return vm.finaliser_hook;
    }
  }
  return V_FALSE;
}

/* --- generic operations ------------------------------------------------------------- */
Value rt_arith(int64_t op, Value a, Value b) {
  switch (op) {
    case OP_ADD: case OP_ADDI: return num_add(a, b);
    case OP_SUB: return num_sub(a, b);
    case OP_MUL: return num_mul(a, b);
    default: return num_div(a, b);
  }
}
Value rt_compare(int64_t op, Value a, Value b) {
  int c;
  switch (op) {
    case OP_LT: case OP_JLT: c = num_cmp("<", a, b); return mkbool(c == -1);
    case OP_GT: case OP_JGT: c = num_cmp(">", a, b); return mkbool(c == 1);
    case OP_LE: case OP_JLE: c = num_cmp("<=", a, b); return mkbool(c == -1 || c == 0);
    case OP_GE: case OP_JGE: c = num_cmp(">=", a, b); return mkbool(c == 1 || c == 0);
    default: return mkbool(num_eq(a, b));
  }
}

static uint8_t kind_of(Value a, Value b) {
  if (is_fix(a) && is_fix(b)) return FB_FIX;
  if (is_flo(a)) return is_flo(b) ? FB_FLO : is_fix(b) ? FB_MIXED : FB_OTHER;
  return is_fix(a) && is_flo(b) ? FB_MIXED : FB_OTHER;
}

_Noreturn static void record_error(Value v, Value rtd) {
  char *name = value_to_cstr(has_type(rtd, T_RTD) ? obj(rtd)->f[0] : rtd, false);
  char buf[100];
  snprintf(buf, sizeof buf, "record of type %.60s", name);
  free(name);
  type_error("record accessor", buf, v);
}

static void index_error(const char *who, Value vec, Value idx) {
  if (!is_vector(vec)) type_error(who, "vector", vec);
  if (!is_fix(idx)) type_error(who, "index", idx);
  error_kind("range", who, "index out of range", LIST(idx, vec));
}

static Value lookup_param(Value p) {
  for (Value l = vm.params; l != V_NIL; l = cdr(l))
    if (car(car(l)) == p) return cdr(car(l));
  return obj(p)->f[0];
}

/* --- interpreter -------------------------------------------------------------------- */
enum { LOOP_HOT = 1, CALL_HOT = 4 };

static Value run(void) {
  Value *fp = vm.fp;
  Code *code;
  Insn *ip;
  Value v;
  int nargs = (int)vm.nargs, status;

#define R(i) fp[i]
#define SAVE() (vm.pc = ip - code->insns)
#define FEEDBACK(x, y) (code->feedback[ip - code->insns] |= kind_of(x, y))
  goto call;

resume: /* continue the frame at fp from vm.pc */
  code = closure_code(fp[SLOT_CLOSURE]);
  ip = code->insns + vm.pc;
  in_call = false;
  for (;;) {
    switch ((enum Op)ip->op) {
      case OP_NOP: break;
      case OP_MOVE: R(ip->a) = R(ip->b); break;
      case OP_LOADK: R(ip->a) = code->consts[ip->b]; break;
      case OP_LOADI: R(ip->a) = mkfix((int16_t)ip->b); break;
      case OP_GLOBAL: {
        Value cell = code->consts[ip->b];
        if (cell_value(cell) == V_UNBOUND) {
          SAVE();
          error_kind("unbound", "variable", "unbound variable", LIST(obj(cell)->f[1]));
        }
        R(ip->a) = cell_value(cell);
        break;
      }
      case OP_SETGLOBAL: {
        Value cell = code->consts[ip->b];
        SAVE();
        if (cell_value(cell) == V_UNBOUND)
          error_kind("unbound", "set!", "unbound variable", LIST(obj(cell)->f[1]));
        set_field(cell, 0, R(ip->a));
        break;
      }
      case OP_DEFGLOBAL: {
        Value val = R(ip->a);
        set_field(code->consts[ip->b], 0, val);
        break;
      }
      case OP_FREE: R(ip->a) = obj(fp[SLOT_CLOSURE])->f[2 + ip->b]; break;
      case OP_CLOSURE: {
        Value k = code->consts[ip->b];
        Obj *o = alloc(T_CLOSURE, 2u + ip->n);
        o->f[0] = k;
        o->f[1] = obj(k)->f[0];
        for (int i = 0; i < ip->n; i++) o->f[2 + i] = R(ip->c + i);
        R(ip->a) = mkptr(o);
        break;
      }
      case OP_CLOSURE_SET: set_field(R(ip->a), 2 + ip->b, R(ip->c)); break;
      case OP_BOX: R(ip->a) = MKOBJ(T_BOX, R(ip->b)); break;
      case OP_UNBOX: {
        Value b = obj(R(ip->b))->f[0];
        if (b == V_UNBOUND) {
          SAVE();
          error_kind("unbound", "variable", "used before its definition", V_NIL);
        }
        R(ip->a) = b;
        break;
      }
      case OP_SETBOX: set_field(R(ip->a), 0, R(ip->b)); break;
      case OP_JMP: ip = code->insns + ip->c; continue;
      case OP_JF: if (R(ip->a) == V_FALSE) { ip = code->insns + ip->c; continue; } break;
      case OP_JT: if (R(ip->a) != V_FALSE) { ip = code->insns + ip->c; continue; } break;
#define COMPARE(OP, CMP)                                                     \
  case OP: {                                                                 \
    Value x = R(ip->a), y = R(ip->b);                                        \
    bool t;                                                                  \
    FEEDBACK(x, y);                                                          \
    if (is_fix(x) && is_fix(y)) t = (int64_t)x CMP(int64_t) y;               \
    else if (is_flo(x) && is_flo(y)) t = flo(x) CMP flo(y);                  \
    else { SAVE(); t = rt_compare(OP, x, y) == V_TRUE; }                     \
    if (t == ip->n) { ip = code->insns + ip->c; continue; }                  \
    break;                                                                   \
  }
      COMPARE(OP_JLT, <)
      COMPARE(OP_JLE, <=)
      COMPARE(OP_JGT, >)
      COMPARE(OP_JGE, >=)
      COMPARE(OP_JNUM, ==)
      case OP_JEQ: if ((R(ip->a) == R(ip->b)) == ip->n) { ip = code->insns + ip->c; continue; } break;
      case OP_JNULL: if ((R(ip->a) == V_NIL) == ip->n) { ip = code->insns + ip->c; continue; } break;
      case OP_JPAIR: if (is_pair(R(ip->a)) == ip->n) { ip = code->insns + ip->c; continue; } break;
      case OP_LOOP:
        if (!vm.limit) {
          SAVE();
          v = safepoint(-1);
          if (v != V_FALSE) goto call_hook;
        }
#if QW_JIT
        if (vm.use_jit && !code->no_jit) {
          if (!code->native && (code->hot += LOOP_HOT) > vm.jit_threshold) jit_compile(code);
          if (code->native && code->osr && code->osr[ip - code->insns]) {
            vm.osr_count++;
            SAVE();
            vm.pc = ip - code->insns;
            in_call = false;
  status = jit_enter(code->osr[ip - code->insns], 0);
            goto native_exit;
          }
        }
#endif
        break;
      case OP_ADD: {
        Value x = R(ip->b), y = R(ip->c);
        int64_t r;
        FEEDBACK(x, y);
        if (is_fix(x) && is_fix(y) && !__builtin_add_overflow((int64_t)x, (int64_t)y, &r)) v = (Value)r;
        else if (is_flo(x) && is_flo(y)) v = mkflo(flo(x) + flo(y));
        else { SAVE(); v = num_add(x, y); if (is_fix(x) && is_fix(y)) code->feedback[vm.pc] |= FB_OTHER; }
        R(ip->a) = v;
        break;
      }
      case OP_ADDI: {
        Value x = R(ip->b);
        int64_t r;
        if (is_fix(x) && !__builtin_add_overflow((int64_t)x, 2 * (int64_t)(int16_t)ip->c, &r)) {
          code->feedback[ip - code->insns] |= FB_FIX;
          v = (Value)r;
        } else {
          SAVE();
          code->feedback[vm.pc] |= is_flo(x) ? FB_MIXED : FB_OTHER;
          v = num_add(x, mkfix((int16_t)ip->c));
        }
        R(ip->a) = v;
        break;
      }
      case OP_SUB: {
        Value x = R(ip->b), y = R(ip->c);
        int64_t r;
        FEEDBACK(x, y);
        if (is_fix(x) && is_fix(y) && !__builtin_sub_overflow((int64_t)x, (int64_t)y, &r)) v = (Value)r;
        else if (is_flo(x) && is_flo(y)) v = mkflo(flo(x) - flo(y));
        else { SAVE(); v = num_sub(x, y); if (is_fix(x) && is_fix(y)) code->feedback[vm.pc] |= FB_OTHER; }
        R(ip->a) = v;
        break;
      }
      case OP_MUL: {
        Value x = R(ip->b), y = R(ip->c);
        int64_t r;
        FEEDBACK(x, y);
        if (is_fix(x) && is_fix(y) && !__builtin_mul_overflow(fix(x), (int64_t)y, &r)) v = (Value)r;
        else if (is_flo(x) && is_flo(y)) v = mkflo(flo(x) * flo(y));
        else { SAVE(); v = num_mul(x, y); if (is_fix(x) && is_fix(y)) code->feedback[vm.pc] |= FB_OTHER; }
        R(ip->a) = v;
        break;
      }
      case OP_DIV: {
        Value x = R(ip->b), y = R(ip->c);
        FEEDBACK(x, y);
        if (is_flo(x) && is_flo(y)) v = mkflo(flo(x) / flo(y));
        else { SAVE(); v = num_div(x, y); }
        R(ip->a) = v;
        break;
      }
#define COMPARE_VALUE(OP, CMP)                                               \
  case OP: {                                                                 \
    Value x = R(ip->b), y = R(ip->c);                                        \
    FEEDBACK(x, y);                                                          \
    if (is_fix(x) && is_fix(y)) v = mkbool((int64_t)x CMP(int64_t) y);       \
    else if (is_flo(x) && is_flo(y)) v = mkbool(flo(x) CMP flo(y));          \
    else { SAVE(); v = rt_compare(OP, x, y); }                               \
    R(ip->a) = v;                                                            \
    break;                                                                   \
  }
      COMPARE_VALUE(OP_LT, <)
      COMPARE_VALUE(OP_LE, <=)
      COMPARE_VALUE(OP_GT, >)
      COMPARE_VALUE(OP_GE, >=)
      COMPARE_VALUE(OP_NUMEQ, ==)
      case OP_EQ: R(ip->a) = mkbool(R(ip->b) == R(ip->c)); break;
      case OP_NOT: R(ip->a) = mkbool(R(ip->b) == V_FALSE); break;
      case OP_NULLP: R(ip->a) = mkbool(R(ip->b) == V_NIL); break;
      case OP_PAIRP: R(ip->a) = mkbool(is_pair(R(ip->b))); break;
      case OP_CONS: R(ip->a) = cons(R(ip->b), R(ip->c)); break;
      case OP_CAR:
        v = R(ip->b);
        if (!is_pair(v)) { SAVE(); type_error("car", "pair", v); }
        R(ip->a) = car(v);
        break;
      case OP_CDR:
        v = R(ip->b);
        if (!is_pair(v)) { SAVE(); type_error("cdr", "pair", v); }
        R(ip->a) = cdr(v);
        break;
      case OP_SETCAR: case OP_SETCDR:
        v = R(ip->a);
        SAVE();
        if (!is_pair(v)) type_error(ip->op == OP_SETCAR ? "set-car!" : "set-cdr!", "pair", v);
        set_field(v, ip->op == OP_SETCDR, R(ip->b));
        break;
      case OP_VREF: {
        Value vec = R(ip->b), i = R(ip->c);
        if (!is_vector(vec) || !is_fix(i) || (uint64_t)fix(i) >= obj(vec)->size) {
          SAVE();
          index_error("vector-ref", vec, i);
        }
        R(ip->a) = obj(vec)->f[fix(i)];
        break;
      }
      case OP_VSET: {
        Value vec = R(ip->b), i = R(ip->c);
        if (!is_vector(vec) || !is_fix(i) || (uint64_t)fix(i) >= obj(vec)->size) {
          SAVE();
          index_error("vector-set!", vec, i);
        }
        set_field(vec, (int)fix(i), R(ip->a));
        break;
      }
      case OP_VLEN:
        v = R(ip->b);
        if (!is_vector(v)) { SAVE(); type_error("vector-length", "vector", v); }
        R(ip->a) = mkfix(obj(v)->size);
        break;
      case OP_RECREF:
        v = R(ip->b);
        if (!has_type(v, T_RECORD) || obj(v)->f[0] != R(ip->c)) { SAVE(); record_error(v, R(ip->c)); }
        R(ip->a) = obj(v)->f[ip->n];
        break;
      case OP_RECSET:
        v = R(ip->b);
        if (!has_type(v, T_RECORD) || obj(v)->f[0] != R(ip->c)) { SAVE(); record_error(v, R(ip->c)); }
        set_field(v, ip->n, R(ip->a));
        break;
      case OP_RECIS:
        v = R(ip->b);
        R(ip->a) = mkbool(has_type(v, T_RECORD) && obj(v)->f[0] == R(ip->c));
        break;
      case OP_PRIM: {
        SAVE();
        Value r = prims[ip->c].fn(ip->n, &R(ip->b));
        R(ip->a) = r;
        break;
      }
      case OP_CALL: {
        Value *callee = fp + ip->b;
        callee[SLOT_RET] = (Value)vm.ret_stub;
        callee[SLOT_INFO] = INFO(ip - code->insns + 1, ip->b, 0);
        nargs = ip->n;
        vm.fp = fp = callee;
        goto call;
      }
      case OP_TAILCALL: {
        Value *from = fp + ip->b;
        nargs = ip->n;
        for (int i = SLOT_CLOSURE; i < SLOT_ARG0 + nargs; i++) fp[i] = from[i];
        goto call;
      }
      case OP_RET: v = R(ip->a); goto ret;
      case OP_STEP:
        SAVE();
        debug_step(code, (int)vm.pc, fp);
        break;
      case OP_COUNT: abort();
    }
    ip++;
  }

call: /* frame at fp: closure and nargs arguments */
  v = fp[SLOT_CLOSURE];
  in_call = true;
  if (is_closure(v)) {
    code = closure_code(v);
    int np = code->nparams;
    if (nargs != np || code->rest) {
      if (nargs < np || (nargs > np && !code->rest))
        error_kind("arity", "apply", "wrong number of arguments", LIST(v, mkfix(nargs)));
      if (code->rest) {
        Value list = V_NIL;
        for (int i = nargs; i > np; i--) list = cons(fp[SLOT_ARG0 + i - 1], list);
        fp[SLOT_ARG0 + np] = list;
        nargs = np + 1;
      }
    }
    if (fp + code->nslots > vm.limit) {
      if (!vm.limit) {
        vm.fp = fp;
        Value hook = safepoint(nargs);
        code = closure_code(fp[SLOT_CLOSURE]);
        if (hook != V_FALSE) { /* run the hook, then start this procedure */
          Value *hf = fp + code->nslots + 1;
          hf[SLOT_RET] = (Value)vm.ret_stub;
          hf[SLOT_INFO] = INFO(0, code->nslots + 1, 1);
          hf[SLOT_CLOSURE] = hook;
          nargs = hook == vm.finaliser_hook ? 1 : 0;
          hf[SLOT_ARG0] = vm.pending;
          vm.fp = fp = hf;
          goto call;
        }
      }
      if (fp + code->nslots > vm.real_limit) {
        if (vm.link != V_FALSE && stack_too_deep()) error_kind("error", "apply", "recursion too deep", V_NIL);
        vm.fp = fp = stack_grow(fp, nargs, code->nslots);
      }
    }
#if QW_JIT
    if (vm.use_jit && !code->no_jit) {
      if (!code->native && (code->hot += CALL_HOT) > vm.jit_threshold) jit_compile(code);
      if (code->native) {
        vm.nargs = nargs;
        in_call = false;
  status = jit_enter(code->native, 0);
        goto native_exit;
      }
    }
#endif
    vm.pc = 0;
    goto resume;
  }
  if (is_prim(v)) {
    const Prim *p = &prims[obj(v)->f[0]];
    if (nargs < p->min || (p->max >= 0 && nargs > p->max))
      error_kind("arity", p->name, "wrong number of arguments", LIST(mkfix(nargs)));
    if (!(p->flags & PF_SPECIAL)) {
      v = p->fn(nargs, fp + SLOT_ARG0);
      goto ret;
    }
    switch (p->flags >> 4) {
      case SPECIAL_APPLY: {
        Value list = fp[SLOT_ARG0 + nargs - 1];
        int64_t n = list_length(list);
        if (n < 0) type_error("apply", "list", list);
        if (n + nargs > 10000000) error_msg("apply", "too many arguments", mkfix(n));
        if (fp + SLOT_ARG0 + nargs + n + 64 > vm.real_limit) {
          /* spread the arguments in a fresh segment */
          vm.fp = fp = stack_grow(fp, nargs, (int)n + 600);
          list = fp[SLOT_ARG0 + nargs - 1];
        }
        fp[SLOT_CLOSURE] = fp[SLOT_ARG0];
        for (int i = 1; i < nargs - 1; i++) fp[SLOT_ARG0 + i - 1] = fp[SLOT_ARG0 + i];
        Value *out = fp + SLOT_ARG0 + nargs - 2;
        for (; list != V_NIL; list = cdr(list)) *out++ = car(list);
        nargs = (int)(out - fp) - SLOT_ARG0;
        goto call;
      }
      case SPECIAL_CALLCC: case SPECIAL_CALL1CC: {
        Value k = stack_capture(fp, p->flags >> 4 == SPECIAL_CALL1CC);
        fp[SLOT_CLOSURE] = fp[SLOT_ARG0];
        fp[SLOT_ARG0] = k;
        nargs = 1;
        goto call;
      }
      case SPECIAL_THROW: {
        Value k = fp[SLOT_ARG0];
        if (!has_type(k, T_KONT)) type_error("%throw", "continuation", k);
        v = vm_make_values(nargs - 1, fp + SLOT_ARG0 + 1);
        stack_throw(k);
        fp = vm.fp;
        goto underflow;
      }
      default: { /* (%apply-values producer-result consumer) */
        Value vals = fp[SLOT_ARG0];
        if (has_type(vals, T_VALUES) && fp + SLOT_ARG0 + obj(vals)->size + 64 > vm.real_limit)
          vm.fp = fp = stack_grow(fp, nargs, (int)obj(vals)->size + 600);
        fp[SLOT_CLOSURE] = fp[SLOT_ARG0 + 1];
        if (has_type(vals, T_VALUES)) {
          nargs = (int)obj(vals)->size;
          for (int i = 0; i < nargs; i++) fp[SLOT_ARG0 + i] = obj(vals)->f[i];
        } else {
          nargs = 1;
        }
        goto call;
      }
    }
  }
  if (has_type(v, T_PARAM) && nargs == 0) {
    v = lookup_param(v);
    goto ret;
  }
  error_kind("type", "apply", "not a procedure", LIST(v));

ret: /* return v from the frame at fp */
  if (fp[SLOT_INFO] == INFO_UNDERFLOW) {
    if (fp != vm.stack_base) abort();
  underflow:
    in_call = true;
    vm.pending = v;
    vm.fp = fp;
    fp = stack_underflow();
    v = vm.pending;
    if (!fp) {
      vm.fp = vm.stack_base;
      return v;
    }
  }
  vm.fp = fp;
  if (fp[SLOT_RET] != (Value)vm.ret_stub) {
    in_call = false;
  status = jit_enter((void *)fp[SLOT_RET], v);
    goto native_exit;
  }
  {
    Value info = fp[SLOT_INFO];
    vm.pc = INFO_PC(info);
    vm.fp = fp = fp - INFO_DELTA(info);
    code = closure_code(fp[SLOT_CLOSURE]);
    if (!INFO_DISCARD(info)) R(code->insns[vm.pc - 1].a) = v;
    else if (vm.pc) { /* pc 0: a hook ran first, start the procedure now */
      error_kind("error", "error handler", "returned from a non-continuable error", V_NIL);
    }
    goto resume;
  }

call_hook: { /* interrupt at a loop header */
  Value *hf = fp + code->nslots + 1;
  hf[SLOT_RET] = (Value)vm.ret_stub;
  hf[SLOT_INFO] = INFO(ip - code->insns + 1, code->nslots + 1, 1);
  hf[SLOT_CLOSURE] = v;
  nargs = 0;
  vm.fp = fp = hf;
  goto call;
}

native_exit:
  fp = vm.fp;
  switch (status) {
    case EXIT_RETURN: v = vm.result; goto ret;
    case EXIT_CALL: nargs = (int)vm.nargs; goto call;
    case EXIT_DEOPT: {
      code = closure_code(fp[SLOT_CLOSURE]);
      vm.deopt_count++;
      if (++code->deopts % 4 == 0) { /* recompile later with better feedback */
        code->native = code->entry = NULL;
        code->hot = 0;
        free(code->osr);
        code->osr = NULL;
        if (code->deopts > 60 && !vm.deopt_period) code->no_jit = true;
      }
      goto resume;
    }
    default: goto resume;
  }
}

bool vm_run(Value thunk, Value *result) {
  volatile Value start = thunk;
  stack_reset();
  vm.escape_ready = true;
  Value *fp = vm.fp = vm.stack_base;
  fp[SLOT_RET] = (Value)vm.ret_stub;
  fp[SLOT_INFO] = INFO_UNDERFLOW;
  fp[SLOT_CLOSURE] = start;
  vm.nargs = 0;
  if (setjmp(vm.escape)) {
    /* deliver vm.pending to the Scheme-level error handler */
    fp = vm.fp;
    if (vm.error_hook == V_FALSE) {
      char *s = value_to_cstr(vm.pending, true);
      fprintf(stderr, "quillwort: error before startup finished: %s\n", s);
      free(s);
      return false;
    }
    if (!in_call) {
      Code *c = closure_code(fp[SLOT_CLOSURE]);
      Value *hf = fp + c->nslots + 1;
      hf[SLOT_RET] = (Value)vm.ret_stub;
      hf[SLOT_INFO] = INFO(vm.pc + 1, c->nslots + 1, 1);
      fp = vm.fp = hf;
    }
    fp[SLOT_CLOSURE] = vm.error_hook;
    fp[SLOT_ARG0] = vm.pending;
    vm.nargs = 1;
  }
  Value r = run();
  vm.escape_ready = false;
  poll_nargs = -2;
  if (result) *result = r;
  return true;
}

void vm_init(void) {
  vm.error_hook = vm.finaliser_hook = vm.interrupt_hook = vm.pending = V_FALSE;
  vm.jit_threshold = 400;
  vm.deopt_countdown = INT64_MAX;
  poll_nargs = -2;
  stack_init();
}
