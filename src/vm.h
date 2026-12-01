/* VM state, code objects and the shared runtime interface. */
#ifndef QW_VM_H
#define QW_VM_H

#include <setjmp.h>
#include <stdio.h>

#include "gc.h"

typedef struct Insn {
  uint8_t op, n;
  uint16_t a, b, c;
} Insn;

/* Compiled code for one lambda. Lives in malloc memory, owned by a T_CODE. */
typedef struct Code {
  Insn *insns;
  Value *consts;
  uint8_t *feedback;   /* per instruction: FB_* bits seen by the interpreter */
  uint32_t *lines;     /* per instruction source position */
  uint64_t *live;      /* lazily computed live-in bitmaps, live_words each */
  int ninsns, nconsts, nslots, nparams, live_words;
  bool rest;
  Value name, file;
  Value *local_names;  /* per slot: symbol or V_FALSE */
  void *native;        /* entry after arity and stack checks, or NULL */
  void *entry;         /* entry used by native callers, or NULL */
  void **osr;          /* per instruction OSR entry, or NULL */
  uint32_t native_size;
  int hot, deopts;
  bool no_jit;
  uint8_t *native_base;
  Value self;          /* weak reference to the owning T_CODE */
  struct Code *next;
} Code;

enum { FB_FIX = 1, FB_FLO = 2, FB_OTHER = 4, FB_MIXED = 8 }; /* mixed: fixnum with flonum */

/* Frame layout, in Value slots from fp: */
enum { SLOT_RET, SLOT_INFO, SLOT_CLOSURE, SLOT_ARG0 };
#define INFO(pc, delta, discard) \
  mkfix(((int64_t)(pc) << 18) | ((int64_t)(delta) << 1) | (discard))
#define INFO_PC(v) ((int)(fix(v) >> 18))
#define INFO_DELTA(v) ((int)((fix(v) >> 1) & 0xffff))
#define INFO_DISCARD(v) ((int)(fix(v) & 1))
#define INFO_UNDERFLOW mkfix(0)

typedef struct VM {
  Value *fp;        /* current frame */
  Value *limit;     /* stack limit; NULL requests a safepoint */
  Alloc alloc;      /* nursery bump pointers */
  Value result;     /* value register for returns */
  int64_t pc;       /* bytecode pc at the last C transition */
  int64_t nargs;
  void *ret_stub;   /* native stub that returns to the interpreter */
  int64_t deopt_countdown;
  Value *real_limit, *stack_base;
  Value segment, link; /* current T_SEGMENT, continuation below stack_base */
  Value winders, handlers, params;
  Value error_hook, finaliser_hook, interrupt_hook;
  jmp_buf escape;
  bool escape_ready;
  Value pending;    /* condition being delivered through escape */
  volatile int interrupt, profile_tick;
  bool use_jit, stats;
  int64_t deopt_period, jit_threshold;
  uint64_t jit_compiles, deopt_count, osr_count, jit_bytes;
} VM;

extern VM vm;

/* --- allocation ----------------------------------------------------------- */
static inline Obj *alloc(int type, uint32_t words) {
  uint8_t *p = vm.alloc.ptr, *e = p + 8 + (size_t)words * 8;
  if (words > 1024 || e > vm.alloc.end) return gc_alloc_slow(type, words);
  vm.alloc.ptr = e;
  Obj *o = (Obj *)p;
  o->type = (uint8_t)type;
  o->flags = 0;
  o->aux = 0;
  o->size = words;
  return o;
}
static inline void barrier(Obj *o) {
  if ((o->flags & (F_OLD | F_REMEMBERED)) == F_OLD) gc_remember(o);
}
static inline void set_field(Value o, int i, Value v) {
  obj(o)->f[i] = v;
  barrier(obj(o));
}
static inline Value cons(Value a, Value d) {
  Obj *o = alloc(T_PAIR, 2);
  o->f[0] = a;
  o->f[1] = d;
  return mkptr(o);
}
static inline Value mkflo(double d) {
  Obj *o = alloc(T_FLONUM, 1);
  memcpy(&o->f[0], &d, 8);
  return mkptr(o);
}
static inline Value mkobj(int type, int n, const Value *fields) {
  Obj *o = alloc(type, (uint32_t)n);
  for (int i = 0; i < n; i++) o->f[i] = fields[i];
  return mkptr(o);
}
#define MKOBJ(type, ...) \
  mkobj(type, (int)(sizeof((Value[]){__VA_ARGS__}) / 8), (Value[]){__VA_ARGS__})

Value make_vector(int64_t n, Value fill);
Value make_bytes(int64_t n);
Value list_n(int n, const Value *v);
#define LIST(...) list_n((int)(sizeof((Value[]){__VA_ARGS__}) / 8), (Value[]){__VA_ARGS__})
int64_t list_length(Value v); /* -1 when improper or circular */
Value reverse_list(Value v);

/* --- errors --------------------------------------------------------------- */
_Noreturn void throw_condition(Value condition);
_Noreturn void error_msg(const char *who, const char *msg, Value irritant);
_Noreturn void error_kind(const char *kind, const char *who, const char *msg, Value irritant);
_Noreturn void type_error(const char *who, const char *expected, Value got);

/* --- symbols and strings -------------------------------------------------- */
Value intern(const char *s);
Value intern_string(Value s);
Value gensym(const char *prefix);
Value all_symbols(void);
Value make_string(int64_t n, uint32_t fill);
Value string_from_utf8(const char *s, size_t n);
Value cstr(const char *s);
uint32_t string_ref(Value s, int64_t i);
void string_set(Value s, int64_t i, uint32_t c);
char *string_to_utf8(Value s, size_t *len); /* malloc'd, NUL terminated */
Value substring(Value s, int64_t a, int64_t b);
int string_compare(Value a, Value b);
uint64_t string_hash(Value s);
int utf8_encode(uint32_t c, char *out);
int utf8_decode(const uint8_t *s, size_t n, uint32_t *out);
typedef struct StrBuf { char *p; size_t n, cap; } StrBuf;
void sb_char(StrBuf *b, uint32_t c);
void sb_puts(StrBuf *b, const char *s);
void sb_write(StrBuf *b, const char *s, size_t n);
void sb_printf(StrBuf *b, const char *fmt, ...);
Value sb_finish(StrBuf *b); /* to a Scheme string, frees the buffer */

uint32_t uc_upcase(uint32_t c);
uint32_t uc_downcase(uint32_t c);
uint32_t uc_foldcase(uint32_t c);
const uint32_t *uc_special_upcase(uint32_t c); /* zero terminated, or NULL */
bool uc_alphabetic(uint32_t c);
bool uc_upper(uint32_t c);
bool uc_lower(uint32_t c);
bool uc_whitespace(uint32_t c);
int uc_digit(uint32_t c); /* -1 when not a decimal digit */

/* --- equality and tables -------------------------------------------------- */
bool eqv(Value a, Value b);
bool equal(Value a, Value b);
uint64_t equal_hash(Value v);
enum { TABLE_EQ, TABLE_EQV, TABLE_EQUAL, TABLE_STRING };
Value make_table(int kind);
Value *table_find(Value t, Value key); /* NULL when absent */
void table_set(Value t, Value key, Value val);
bool table_delete(Value t, Value key);
#define table_count(t) fix(obj(t)->f[0])

/* --- reader and printer --------------------------------------------------- */

typedef struct Port Port;
Value read_datum(Port *port); /* V_EOF at end; throws read errors */
void print_value(StrBuf *b, Value v, bool write, int mode); /* mode: PRINT_* */
enum { PRINT_CYCLES, PRINT_SHARED, PRINT_SIMPLE };
char *value_to_cstr(Value v, bool write);
Value with_location(Value pair, uint32_t loc);
static inline uint32_t pair_loc(Value v) {
  return is_pair(v) && obj(v)->size == 3 ? (uint32_t)fix(obj(v)->f[2]) : 0;
}
/* Locations pack the line in the upper 20 bits, the column in the lower 12. */
#define LOC(line, col) (((uint32_t)(line) << 12) | ((col) > 4095 ? 4095u : (uint32_t)(col)))

/* --- ports ---------------------------------------------------------------- */
struct Port {
  FILE *file;
  uint8_t *buf;
  size_t pos, len, cap;
  bool input, output, binary, open, console, eof, fold;
  uint32_t line, col;
  Value name;
  StrBuf out;
};
Port *port_of(Value v);
Value make_port(Port *p);
Value open_input_bytes(const void *data, size_t n);
int32_t port_read_char(Port *p); /* -1 at eof */
int32_t port_peek_char(Port *p);
int port_read_byte(Port *p);
int port_peek_byte(Port *p);
void port_write(Port *p, const char *s, size_t n);
extern Value stdin_port, stdout_port, stderr_port;

/* --- primitives ----------------------------------------------------------- */
typedef Value (*PrimFn)(int argc, Value *argv);
typedef struct Prim {
  const char *name;
  PrimFn fn;
  int8_t min, max; /* max -1: variadic */
  uint8_t flags;
} Prim;
enum { PF_PURE = 1, PF_SPECIAL = 2, PF_FOLD = 4 };
enum { SPECIAL_APPLY, SPECIAL_CALLCC, SPECIAL_CALL1CC, SPECIAL_THROW, SPECIAL_VALUES };
extern Prim *prims;
extern int nprims;
void add_prims(const Prim *table, int n);
int find_prim(const char *name);
#define ADD_PRIMS(t) add_prims(t, (int)(sizeof(t) / sizeof(t[0])))

/* --- execution ------------------------------------------------------------ */
void vm_init(void);
/* Run a thunk to completion. Returns false when an error reached top level. */
bool vm_run(Value thunk, Value *result);
Value make_closure_from_code(Value code);
int code_live_at(Code *c, int pc, const uint64_t **bits);
Value vm_backtrace(void); /* list of (name file loc) */
void vm_walk(void (*fn)(Code *c, int pc, Value *fp, void *ctx), void *ctx);
void vm_request_safepoint(void);
Value vm_make_values(int n, const Value *v);

#endif
