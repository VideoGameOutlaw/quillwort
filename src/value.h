/* Tagged values and heap object layouts.
 *
 *   ...............0  fixnum (63 bit, value in the upper bits)
 *   .............001  pointer to a heap object
 *   ......kkkkk  011  immediate: kind 0 = constants, kind 1 = character
 */
#ifndef QW_VALUE_H
#define QW_VALUE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef uint64_t Value;
typedef unsigned __int128 u128;
typedef __int128 i128;

#define CONSTANT(n) (((Value)(n) << 8) | 3)
#define V_FALSE CONSTANT(0)
#define V_TRUE CONSTANT(1)
#define V_NIL CONSTANT(2)
#define V_UNSPEC CONSTANT(3)
#define V_EOF CONSTANT(4)
#define V_UNBOUND CONSTANT(5) /* global or letrec variable without a value */
#define V_DEFAULT CONSTANT(6) /* absent optional argument */
#define V_EMPTY CONSTANT(7)   /* free hash table slot */
#define V_DELETED CONSTANT(8) /* hash table tombstone, also a broken weak slot */

#define FIX_MAX ((int64_t)0x3fffffffffffffff)
#define FIX_MIN (-FIX_MAX - 1)

static inline bool is_fix(Value v) { return (v & 1) == 0; }
static inline int64_t fix(Value v) { return (int64_t)v >> 1; }
static inline Value mkfix(int64_t n) { return (Value)n << 1; }
static inline bool fits_fix(int64_t n) { return n >= FIX_MIN && n <= FIX_MAX; }
static inline bool is_ptr(Value v) { return (v & 7) == 1; }
static inline bool is_char(Value v) { return (v & 0xff) == 0x0b; }
static inline uint32_t char_code(Value v) { return (uint32_t)(v >> 8); }
static inline Value mkchar(uint32_t c) { return ((Value)c << 8) | 0x0b; }
static inline Value mkbool(bool b) { return b ? V_TRUE : V_FALSE; }
static inline bool truthy(Value v) { return v != V_FALSE; }

enum Type {
  T_FREE, T_PAIR, T_FLONUM, T_BIGNUM, T_RATIO, T_COMPLEX, T_STRING, T_SYMBOL,
  T_BYTES, T_VECTOR, T_CLOSURE, T_PRIM, T_CODE, T_CELL, T_BOX, T_VALUES,
  T_KONT, T_SEGMENT, T_PORT, T_RECORD, T_RTD, T_PROMISE, T_ENV, T_IDENT,
  T_MACRO, T_TABLE, T_WEAK, T_EPHEMERON, T_PARAM, T_BINDING,
  T_LIMIT, T_FORWARD = 0xff
};

enum { F_OLD = 1, F_MARK = 2, F_REMEMBERED = 4, F_LARGE = 8, F_IMMUTABLE = 16 };

typedef struct Obj {
  uint8_t type, flags;
  uint16_t aux;
  uint32_t size; /* payload size in words */
  Value f[];
} Obj;

static inline Obj *obj(Value v) { return (Obj *)(v - 1); }
static inline Value mkptr(const void *p) { return (Value)p + 1; }
static inline bool has_type(Value v, int t) { return is_ptr(v) && obj(v)->type == t; }

#define is_pair(v) has_type(v, T_PAIR)
#define is_flo(v) has_type(v, T_FLONUM)
#define is_big(v) has_type(v, T_BIGNUM)
#define is_ratio(v) has_type(v, T_RATIO)
#define is_string(v) has_type(v, T_STRING)
#define is_symbol(v) has_type(v, T_SYMBOL)
#define is_bytes(v) has_type(v, T_BYTES)
#define is_vector(v) has_type(v, T_VECTOR)
#define is_closure(v) has_type(v, T_CLOSURE)
#define is_prim(v) has_type(v, T_PRIM)

#define car(v) (obj(v)->f[0])
#define cdr(v) (obj(v)->f[1])
#define cadr(v) car(cdr(v))
#define cddr(v) cdr(cdr(v))
#define caddr(v) car(cddr(v))

static inline double flo(Value v) {
  double d;
  memcpy(&d, &obj(v)->f[0], 8);
  return d;
}

/* T_BYTES: f[0] is the raw length, the data follows. */
#define bytes_len(v) (obj(v)->f[0])
#define bytes_data(v) ((uint8_t *)&obj(v)->f[1])
/* T_STRING: f[0] length (fixnum), f[1] T_BYTES storage, aux = bytes per char. */
#define str_len(v) fix(obj(v)->f[0])
/* T_SYMBOL: f[0] name, f[1] hash, f[2] list of T_BINDING; aux = 1 when uninterned. */
#define sym_name(v) (obj(v)->f[0])
/* T_CLOSURE: f[0] T_CODE, f[1] Code* (even, so it scans as a fixnum), f[2..] free. */
#define closure_code(v) ((struct Code *)obj(v)->f[1])
/* T_CELL: f[0] value, f[1] name, f[2] fixnum flags. */
#define cell_value(v) (obj(v)->f[0])
enum { CELL_CONST = 1, CELL_MUTABLE = 2 };

#endif
