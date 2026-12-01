/* Numeric tower: fixnum, bignum, ratio, flonum, rectangular complex. */
#ifndef QW_NUMBER_H
#define QW_NUMBER_H

#include "vm.h"

static inline bool is_int(Value v) { return is_fix(v) || is_big(v); }
static inline bool is_exact_rational(Value v) { return is_int(v) || is_ratio(v); }
static inline bool is_real(Value v) { return is_exact_rational(v) || is_flo(v); }
static inline bool is_complex(Value v) { return has_type(v, T_COMPLEX); }
static inline bool is_number(Value v) { return is_real(v) || is_complex(v); }
static inline bool is_exact(Value v) { return is_exact_rational(v); }

/* exact integers */
Value int_from_i64(int64_t n);
Value int_from_u64(uint64_t n);
Value int_from_i128(i128 n);
Value int_add(Value a, Value b);
Value int_sub(Value a, Value b);
Value int_mul(Value a, Value b);
void int_divrem(Value a, Value b, Value *q, Value *r); /* truncating */
Value int_gcd(Value a, Value b);
Value int_neg(Value a);
int int_cmp(Value a, Value b);
int int_sign(Value a);
Value int_shift(Value a, int64_t bits); /* floor for negative shifts */
Value int_pow(Value a, uint64_t e);
Value int_sqrt(Value a, Value *rem);
bool int_is_odd(Value a);
int64_t int_bits(Value a); /* bit length of |a| */
double int_to_double(Value a);
Value int_bitop(int op, Value a, Value b); /* '&', '|', '^' */
char *int_to_cstr(Value a, int radix); /* malloc'd */
Value int_parse(const char *s, size_t n, int radix); /* digits only */
Value int_from_double(double d);

/* generic arithmetic, raising type errors */
Value num_add(Value a, Value b);
Value num_sub(Value a, Value b);
Value num_mul(Value a, Value b);
Value num_div(Value a, Value b);
int num_cmp(const char *who, Value a, Value b); /* -1 0 1, 2 unordered (NaN) */
bool num_eq(Value a, Value b);
Value num_neg(Value a);
Value make_ratio(Value n, Value d); /* normalises */
Value make_complex(Value re, Value im);
double to_double(Value a);
Value to_exact(Value a);
Value to_inexact(Value a);
double ratio_to_double(Value n, Value d);
Value num_expt(Value a, Value b);
uint64_t num_hash(Value v);

/* text */
int double_to_shortest(double d, char *out); /* Schubfach; out >= 32 bytes */
double decimal_to_double(Value digits, int64_t exp10);
char *number_to_cstr(Value v, int radix);
Value parse_number(const char *s, size_t n, int radix); /* V_FALSE if not one */

#endif
