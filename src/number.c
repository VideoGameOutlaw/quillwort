/* Generic arithmetic over the tower. */
#include "number.h"

#include <complex.h>
#include <math.h>

Value make_ratio(Value n, Value d) {
  if (d == mkfix(0)) error_kind("arithmetic", "/", "division by zero", n);
  if (int_sign(d) < 0) n = int_neg(n), d = int_neg(d);
  Value g = int_gcd(n, d);
  if (g != mkfix(1)) {
    int_divrem(n, g, &n, NULL);
    int_divrem(d, g, &d, NULL);
  }
  return d == mkfix(1) ? n : MKOBJ(T_RATIO, n, d);
}

Value make_complex(Value re, Value im) {
  if (im == mkfix(0)) return re;
  if (is_flo(re) != is_flo(im)) re = to_inexact(re), im = to_inexact(im);
  return MKOBJ(T_COMPLEX, re, im);
}

static Value numer(Value v) { return is_ratio(v) ? obj(v)->f[0] : v; }
static Value denom(Value v) { return is_ratio(v) ? obj(v)->f[1] : mkfix(1); }
static Value re_part(Value v) { return is_complex(v) ? obj(v)->f[0] : v; }
static Value im_part(Value v) { return is_complex(v) ? obj(v)->f[1] : mkfix(0); }

/* Correctly rounded n/d: scale so the quotient has at least 55 bits, keep the
 * remainder as a sticky bit, and let ldexp round once (subnormals included). */
double ratio_to_double(Value n, Value d) {
  int neg = int_sign(n) < 0;
  if (neg) n = int_neg(n);
  int64_t shift = int_bits(n) - int_bits(d) - 60;
  if (shift < 0) n = int_shift(n, -shift);
  else d = int_shift(d, shift);
  Value q, r;
  int_divrem(n, d, &q, &r);
  int64_t bits = fix(q); /* 60 or 61 bits */
  if (r != mkfix(0)) bits |= 1;
  int len = 64 - __builtin_clzll((uint64_t)bits);
  int64_t e = shift;
  int keep = 53;
  if (e + len - 1 < -1022) keep = (int)(53 - (-1022 - (e + len - 1)));
  if (keep < 0) keep = 0;
  int drop = len - keep;
  int64_t half = (int64_t)1 << (drop - 1), low = bits & ((half << 1) - 1);
  int64_t m = bits >> drop;
  if (low > half || (low == half && (m & 1))) m++;
  e += drop;
  double out = e > 2000 ? INFINITY : e < -2000 ? 0 : ldexp((double)m, (int)e);
  return neg ? -out : out;
}

double to_double(Value a) {
  if (is_flo(a)) return flo(a);
  if (is_int(a)) return int_to_double(a);
  if (is_ratio(a)) return ratio_to_double(obj(a)->f[0], obj(a)->f[1]);
  type_error("inexact", "real number", a);
}

Value to_exact(Value a) {
  if (is_exact_rational(a)) return a;
  if (is_complex(a)) return make_complex(to_exact(obj(a)->f[0]), to_exact(obj(a)->f[1]));
  if (!is_flo(a)) type_error("exact", "number", a);
  double d = flo(a);
  if (isnan(d) || isinf(d)) error_kind("arithmetic", "exact", "no exact representation", a);
  if (d == floor(d)) return int_from_double(d);
  int e;
  double m = frexp(d, &e);
  Value n = int_from_i64((int64_t)ldexp(m, 53));
  return make_ratio(n, int_shift(mkfix(1), 53 - e));
}

Value to_inexact(Value a) {
  if (is_flo(a)) return a;
  if (is_complex(a)) return make_complex(to_inexact(obj(a)->f[0]), to_inexact(obj(a)->f[1]));
  return mkflo(to_double(a));
}

static void need_number(const char *who, Value v) {
  if (!is_number(v)) type_error(who, "number", v);
}

Value num_add(Value a, Value b) {
  if (is_int(a) && is_int(b)) return int_add(a, b);
  need_number("+", a);
  need_number("+", b);
  if (is_complex(a) || is_complex(b))
    return make_complex(num_add(re_part(a), re_part(b)), num_add(im_part(a), im_part(b)));
  if (is_flo(a) || is_flo(b)) return mkflo(to_double(a) + to_double(b));
  return make_ratio(int_add(int_mul(numer(a), denom(b)), int_mul(numer(b), denom(a))),
                    int_mul(denom(a), denom(b)));
}

Value num_neg(Value a) {
  if (is_int(a)) return int_neg(a);
  if (is_flo(a)) return mkflo(-flo(a));
  return num_sub(mkfix(0), a);
}

Value num_sub(Value a, Value b) {
  if (is_int(a) && is_int(b)) return int_sub(a, b);
  need_number("-", a);
  need_number("-", b);
  if (is_complex(a) || is_complex(b))
    return make_complex(num_sub(re_part(a), re_part(b)), num_sub(im_part(a), im_part(b)));
  if (is_flo(a) || is_flo(b)) return mkflo(to_double(a) - to_double(b));
  return make_ratio(int_sub(int_mul(numer(a), denom(b)), int_mul(numer(b), denom(a))),
                    int_mul(denom(a), denom(b)));
}

Value num_mul(Value a, Value b) {
  if (is_int(a) && is_int(b)) return int_mul(a, b);
  need_number("*", a);
  need_number("*", b);
  if (is_complex(a) || is_complex(b)) {
    Value ar = re_part(a), ai = im_part(a), br = re_part(b), bi = im_part(b);
    return make_complex(num_sub(num_mul(ar, br), num_mul(ai, bi)),
                        num_add(num_mul(ar, bi), num_mul(ai, br)));
  }
  if (is_flo(a) || is_flo(b)) return mkflo(to_double(a) * to_double(b));
  return make_ratio(int_mul(numer(a), numer(b)), int_mul(denom(a), denom(b)));
}

Value num_div(Value a, Value b) {
  need_number("/", a);
  need_number("/", b);
  if (is_complex(a) || is_complex(b)) {
    Value br = re_part(b), bi = im_part(b);
    Value d = num_add(num_mul(br, br), num_mul(bi, bi));
    Value top = num_mul(a, make_complex(br, num_neg(bi)));
    return make_complex(num_div(re_part(top), d), num_div(im_part(top), d));
  }
  if (b == mkfix(0)) error_kind("arithmetic", "/", "division by zero", a);
  if (is_flo(a) || is_flo(b)) return mkflo(to_double(a) / to_double(b));
  return make_ratio(int_mul(numer(a), denom(b)), int_mul(denom(a), numer(b)));
}

int num_cmp(const char *who, Value a, Value b) {
  if (is_int(a) && is_int(b)) return int_cmp(a, b);
  if (!is_real(a)) type_error(who, "real number", a);
  if (!is_real(b)) type_error(who, "real number", b);
  if (is_flo(a) || is_flo(b)) {
    if ((is_flo(a) || is_fix(a)) && (is_flo(b) || is_fix(b))) {
      double x = to_double(a), y = to_double(b);
      if (isnan(x) || isnan(y)) return 2;
      if (x != y || (is_flo(a) && is_flo(b))) return (x > y) - (x < y);
    }
    /* compare exactly so that comparison stays transitive */
    double f = is_flo(a) ? flo(a) : flo(b);
    if (isnan(f)) return 2;
    if (isinf(f)) return (f > 0) == is_flo(a) ? 1 : -1;
    return num_cmp(who, to_exact(a), to_exact(b));
  }
  return int_cmp(int_mul(numer(a), denom(b)), int_mul(numer(b), denom(a)));
}

bool num_eq(Value a, Value b) {
  if (is_complex(a) || is_complex(b)) {
    need_number("=", a);
    need_number("=", b);
    return num_eq(re_part(a), re_part(b)) && num_eq(im_part(a), im_part(b));
  }
  return num_cmp("=", a, b) == 0;
}

uint64_t num_hash(Value v) {
  if (is_fix(v)) return (uint64_t)fix(v) * 0x9e3779b97f4a7c15u;
  uint64_t h = 0x100001b3u * obj(v)->type;
  for (uint32_t i = 0; i < obj(v)->size; i++) {
    uint64_t w = obj(v)->f[i];
    if (obj(v)->type == T_RATIO || obj(v)->type == T_COMPLEX) w = num_hash(w);
    h = (h ^ w) * 0x9e3779b97f4a7c15u;
  }
  return h ^ h >> 29;
}

/* --- transcendental functions ------------------------------------------------ */
static double complex to_cx(Value v) {
  return to_double(re_part(v)) + to_double(im_part(v)) * I;
}
static Value from_cx(double complex c) {
  return make_complex(mkflo(creal(c)), mkflo(cimag(c)));
}

static bool exact_root(Value n, Value *root) {
  Value r;
  *root = int_sqrt(n, &r);
  return r == mkfix(0);
}

static Value num_sqrt(Value z) {
  need_number("sqrt", z);
  if (is_complex(z)) {
    Value s = from_cx(csqrt(to_cx(z)));
    if (is_complex(s) && is_exact(obj(z)->f[0])) {
      Value e = to_exact(s);
      if (num_eq(num_mul(e, e), z)) return e;
    }
    return s;
  }
  if (is_exact(z)) {
    bool neg = int_sign(numer(z)) < 0;
    Value n = neg ? int_neg(numer(z)) : numer(z), a, b;
    if (exact_root(n, &a) && exact_root(denom(z), &b)) {
      Value r = make_ratio(a, b);
      return neg ? make_complex(mkfix(0), r) : r;
    }
  }
  double d = to_double(z);
  if (d < 0) return make_complex(mkfix(0), mkflo(sqrt(-d)));
  return mkflo(sqrt(d));
}

Value num_expt(Value a, Value b) {
  need_number("expt", a);
  need_number("expt", b);
  if (is_int(b)) {
    if (is_flo(a)) return mkflo(pow(flo(a), to_double(b)));
    if (is_fix(b)) {
      int64_t e = fix(b);
      uint64_t m = e < 0 ? 0 - (uint64_t)e : (uint64_t)e;
      Value r;
      if (is_int(a)) {
        r = int_pow(a, m);
      } else if (is_ratio(a)) {
        r = MKOBJ(T_RATIO, int_pow(numer(a), m), int_pow(denom(a), m));
        if (m == 0) r = mkfix(1);
      } else {
        r = mkfix(1);
        for (Value s = a;; s = num_mul(s, s)) {
          if (m & 1) r = num_mul(r, s);
          if (!(m >>= 1)) break;
        }
      }
      return e < 0 ? num_div(mkfix(1), r) : r;
    }
    if (a == mkfix(0) || a == mkfix(1)) return a;
    if (a == mkfix(-1)) return int_is_odd(b) ? a : mkfix(1);
    error_kind("arithmetic", "expt", "exponent too large", b);
  }
  if (is_ratio(b) && is_exact(a) && !is_complex(a) && denom(b) == mkfix(2) &&
      int_sign(numer(a)) >= 0) {
    Value s = num_sqrt(a);
    if (is_exact(s)) return num_expt(s, numer(b));
  }
  if (a == mkfix(0)) return to_double(re_part(b)) > 0 ? mkfix(0) : num_div(a, a);
  if (is_complex(a) || is_complex(b) || to_double(a) < 0)
    return from_cx(cpow(to_cx(a), to_cx(b)));
  return mkflo(pow(to_double(a), to_double(b)));
}

static Value num_log(Value z) {
  need_number("log", z);
  if (z == mkfix(1)) return mkfix(0);
  if (z == mkfix(0)) error_kind("arithmetic", "log", "logarithm of zero", z);
  if (is_complex(z) || (is_real(z) && num_cmp("log", z, mkfix(0)) == -1))
    return from_cx(clog(to_cx(z)));
  if (is_big(z) && isinf(to_double(z))) {
    int64_t s = int_bits(z) - 512;
    return mkflo(log(int_to_double(int_shift(z, -s))) + (double)s * M_LN2);
  }
  return mkflo(log(to_double(z)));
}

#define FN1(NAME, SYM, EXACT_ARG, EXACT_RES, REAL_OK, RF, CF)            \
  static Value NAME(int n, Value *a) {                                   \
    (void)n;                                                             \
    need_number(SYM, a[0]);                                              \
    if (a[0] == mkfix(EXACT_ARG)) return mkfix(EXACT_RES);               \
    if (!is_complex(a[0])) {                                             \
      double x = to_double(a[0]);                                        \
      if (REAL_OK) return mkflo(RF(x));                                  \
    }                                                                    \
    return from_cx(CF(to_cx(a[0])));                                     \
  }
FN1(p_exp, "exp", 0, 1, true, exp, cexp)
FN1(p_sin, "sin", 0, 0, true, sin, csin)
FN1(p_cos, "cos", 0, 1, true, cos, ccos)
FN1(p_tan, "tan", 0, 0, true, tan, ctan)
FN1(p_asin, "asin", 0, 0, (x >= -1 && x <= 1), asin, casin)
FN1(p_acos, "acos", 1, 0, (x >= -1 && x <= 1), acos, cacos)

static Value p_atan(int n, Value *a) {
  need_number("atan", a[0]);
  if (n == 2) {
    if (!is_real(a[1])) type_error("atan", "real number", a[1]);
    if (a[0] == mkfix(0) && is_exact(a[1]) && num_cmp("atan", a[1], mkfix(0)) > 0) return mkfix(0);
    return mkflo(atan2(to_double(a[0]), to_double(a[1])));
  }
  if (a[0] == mkfix(0)) return a[0];
  return is_complex(a[0]) ? from_cx(catan(to_cx(a[0]))) : mkflo(atan(to_double(a[0])));
}
static Value p_log(int n, Value *a) {
  return n == 1 ? num_log(a[0]) : num_div(num_log(a[0]), num_log(a[1]));
}
static Value p_sqrt(int n, Value *a) { (void)n; return num_sqrt(a[0]); }
static Value p_expt(int n, Value *a) { (void)n; return num_expt(a[0], a[1]); }

static Value p_exact_integer_sqrt(int n, Value *a) {
  (void)n;
  if (!is_int(a[0]) || int_sign(a[0]) < 0)
    type_error("exact-integer-sqrt", "non-negative exact integer", a[0]);
  Value r[2];
  r[0] = int_sqrt(a[0], &r[1]);
  return vm_make_values(2, r);
}

static bool is_integer(Value v) { return is_int(v) || (is_flo(v) && floor(flo(v)) == flo(v) && !isinf(flo(v))); }

/* mode: 'q' quotient, 'r' remainder, 'm' modulo, 'f' floor quotient */
static Value divide(const char *who, int mode, Value a, Value b) {
  if (!is_integer(a)) type_error(who, "integer", a);
  if (!is_integer(b)) type_error(who, "integer", b);
  if (is_flo(a) || is_flo(b)) {
    double x = to_double(a), y = to_double(b);
    if (y == 0) error_kind("arithmetic", who, "division by zero", a);
    if (fabs(x) < 9e15 && fabs(y) < 9e15) {
      if (mode == 'q') return mkflo(trunc(x / y));
      if (mode == 'f') return mkflo(floor(x / y));
      double r = fmod(x, y);
      if (mode == 'm' && r != 0 && (r < 0) != (y < 0)) r += y;
      return mkflo(r);
    }
    return to_inexact(divide(who, mode, to_exact(a), to_exact(b)));
  }
  if (b == mkfix(0)) error_kind("arithmetic", who, "division by zero", a);
  Value q, r;
  int_divrem(a, b, &q, &r);
  if (mode == 'q') return q;
  if (mode == 'r') return r;
  bool adjust = r != mkfix(0) && (int_sign(r) < 0) != (int_sign(b) < 0);
  if (mode == 'm') return adjust ? int_add(r, b) : r;
  return adjust ? int_sub(q, mkfix(1)) : q;
}
static Value p_quotient(int n, Value *a) { (void)n; return divide("quotient", 'q', a[0], a[1]); }
static Value p_remainder(int n, Value *a) { (void)n; return divide("remainder", 'r', a[0], a[1]); }
static Value p_modulo(int n, Value *a) { (void)n; return divide("modulo", 'm', a[0], a[1]); }
static Value p_floor_quotient(int n, Value *a) { (void)n; return divide("floor-quotient", 'f', a[0], a[1]); }

static Value p_gcd(int n, Value *a) {
  Value g = mkfix(0);
  bool inexact = false;
  for (int i = 0; i < n; i++) {
    if (!is_integer(a[i])) type_error("gcd", "integer", a[i]);
    inexact |= is_flo(a[i]);
    g = int_gcd(g, to_exact(a[i]));
  }
  return inexact ? to_inexact(g) : g;
}
static Value p_lcm(int n, Value *a) {
  Value l = mkfix(1);
  bool inexact = false;
  for (int i = 0; i < n; i++) {
    if (!is_integer(a[i])) type_error("lcm", "integer", a[i]);
    inexact |= is_flo(a[i]);
    Value x = to_exact(a[i]);
    if (x == mkfix(0)) return inexact ? mkflo(0) : mkfix(0);
    Value q;
    int_divrem(x, int_gcd(l, x), &q, NULL);
    l = int_mul(l, q);
  }
  if (int_sign(l) < 0) l = int_neg(l);
  return inexact ? to_inexact(l) : l;
}

static Value p_numerator(int n, Value *a) {
  (void)n;
  if (is_flo(a[0])) return to_inexact(numer(to_exact(a[0])));
  if (!is_exact_rational(a[0])) type_error("numerator", "rational", a[0]);
  return numer(a[0]);
}
static Value p_denominator(int n, Value *a) {
  (void)n;
  if (is_flo(a[0])) return to_inexact(denom(to_exact(a[0])));
  if (!is_exact_rational(a[0])) type_error("denominator", "rational", a[0]);
  return denom(a[0]);
}

static Value round_to(const char *who, int mode, Value v) {
  if (is_int(v)) return v;
  if (is_flo(v)) {
    double d = flo(v);
    switch (mode) {
      case 'f': return mkflo(floor(d));
      case 'c': return mkflo(ceil(d));
      case 't': return mkflo(trunc(d));
      default: return mkflo(rint(d));
    }
  }
  if (!is_ratio(v)) type_error(who, "real number", v);
  Value n = numer(v), d = denom(v);
  Value fl = divide(who, 'f', n, d);
  if (mode == 'f') return fl;
  if (mode == 'c') return int_add(fl, mkfix(1));
  if (mode == 't') return int_sign(n) < 0 ? int_add(fl, mkfix(1)) : fl;
  Value frac2 = int_mul(numer(num_sub(v, fl)), mkfix(2));
  int c = int_cmp(frac2, d);
  bool up = c > 0 || (c == 0 && int_is_odd(fl));
  return up ? int_add(fl, mkfix(1)) : fl;
}
static Value p_floor(int n, Value *a) { (void)n; return round_to("floor", 'f', a[0]); }
static Value p_ceiling(int n, Value *a) { (void)n; return round_to("ceiling", 'c', a[0]); }
static Value p_truncate(int n, Value *a) { (void)n; return round_to("truncate", 't', a[0]); }
static Value p_round(int n, Value *a) { (void)n; return round_to("round", 'r', a[0]); }
static Value p_exact(int n, Value *a) { (void)n; return to_exact(a[0]); }
static Value p_inexact(int n, Value *a) { (void)n; need_number("inexact", a[0]); return to_inexact(a[0]); }

static Value p_make_rect(int n, Value *a) {
  (void)n;
  if (!is_real(a[0])) type_error("make-rectangular", "real number", a[0]);
  if (!is_real(a[1])) type_error("make-rectangular", "real number", a[1]);
  return make_complex(a[0], a[1]);
}
static Value p_make_polar(int n, Value *a) {
  (void)n;
  if (a[1] == mkfix(0)) return a[0];
  double m = to_double(a[0]), t = to_double(a[1]);
  return make_complex(mkflo(m * cos(t)), mkflo(m * sin(t)));
}
static Value p_real_part(int n, Value *a) { (void)n; need_number("real-part", a[0]); return re_part(a[0]); }
static Value p_imag_part(int n, Value *a) { (void)n; need_number("imag-part", a[0]); return im_part(a[0]); }
static Value p_magnitude(int n, Value *a) {
  (void)n;
  need_number("magnitude", a[0]);
  if (!is_complex(a[0])) return num_cmp("abs", a[0], mkfix(0)) == -1 ? num_neg(a[0]) : a[0];
  Value re = re_part(a[0]), im = im_part(a[0]);
  if (is_exact(re)) return num_sqrt(num_add(num_mul(re, re), num_mul(im, im)));
  return mkflo(hypot(to_double(re), to_double(im)));
}
static Value p_angle(int n, Value *a) {
  (void)n;
  need_number("angle", a[0]);
  if (is_exact_rational(a[0]) && int_sign(numer(a[0])) > 0) return mkfix(0);
  return mkflo(atan2(to_double(im_part(a[0])), to_double(re_part(a[0]))));
}

static Value p_add(int n, Value *a) {
  Value r = mkfix(0);
  for (int i = 0; i < n; i++) r = num_add(r, a[i]);
  return r;
}
static Value p_mul(int n, Value *a) {
  Value r = mkfix(1);
  for (int i = 0; i < n; i++) r = num_mul(r, a[i]);
  return r;
}
static Value p_sub(int n, Value *a) {
  if (n == 1) return num_neg(a[0]);
  Value r = a[0];
  for (int i = 1; i < n; i++) r = num_sub(r, a[i]);
  return r;
}
static Value p_div(int n, Value *a) {
  if (n == 1) return num_div(mkfix(1), a[0]);
  Value r = a[0];
  for (int i = 1; i < n; i++) r = num_div(r, a[i]);
  return r;
}

#define CMP(NAME, SYM, TEST)                                 \
  static Value NAME(int n, Value *a) {                       \
    bool ok = true;                                          \
    if (n == 1 && !is_real(a[0])) type_error(SYM, "real number", a[0]); \
    for (int i = 0; i + 1 < n; i++) {                        \
      int c = num_cmp(SYM, a[i], a[i + 1]);                  \
      ok &= TEST;                                            \
    }                                                        \
    return mkbool(ok);                                       \
  }
CMP(p_lt, "<", c == -1)
CMP(p_gt, ">", c == 1)
CMP(p_le, "<=", (c == -1 || c == 0))
CMP(p_ge, ">=", (c == 1 || c == 0))
static Value p_num_eq(int n, Value *a) {
  bool ok = true;
  if (n == 1) need_number("=", a[0]);
  for (int i = 0; i + 1 < n; i++) ok &= num_eq(a[i], a[i + 1]);
  return mkbool(ok);
}

static Value p_numberp(int n, Value *a) { (void)n; return mkbool(is_number(a[0])); }
static Value p_realp(int n, Value *a) { (void)n; return mkbool(is_real(a[0])); }
static Value p_rationalp(int n, Value *a) {
  (void)n;
  return mkbool(is_exact_rational(a[0]) || (is_flo(a[0]) && isfinite(flo(a[0]))));
}
static Value p_integerp(int n, Value *a) { (void)n; return mkbool(is_integer(a[0])); }
static Value p_exactp(int n, Value *a) {
  (void)n;
  need_number("exact?", a[0]);
  return mkbool(is_complex(a[0]) ? is_exact(obj(a[0])->f[0]) : is_exact(a[0]));
}
static Value p_exact_integerp(int n, Value *a) { (void)n; return mkbool(is_int(a[0])); }
static Value p_flonump(int n, Value *a) { (void)n; return mkbool(is_flo(a[0])); }
static Value p_nanp(int n, Value *a) {
  (void)n;
  need_number("nan?", a[0]);
  return mkbool((is_flo(re_part(a[0])) && isnan(flo(re_part(a[0])))) ||
                (is_flo(im_part(a[0])) && isnan(flo(im_part(a[0])))));
}
static Value p_infinitep(int n, Value *a) {
  (void)n;
  need_number("infinite?", a[0]);
  return mkbool((is_flo(re_part(a[0])) && isinf(flo(re_part(a[0])))) ||
                (is_flo(im_part(a[0])) && isinf(flo(im_part(a[0])))));
}

static Value p_oddp(int n, Value *a) {
  (void)n;
  if (!is_integer(a[0])) type_error("odd?", "integer", a[0]);
  return mkbool(int_is_odd(to_exact(a[0])));
}
static Value p_evenp(int n, Value *a) {
  (void)n;
  if (!is_integer(a[0])) type_error("even?", "integer", a[0]);
  return mkbool(!int_is_odd(to_exact(a[0])));
}

static Value extreme(const char *who, int want, int n, Value *a) {
  Value r = a[0];
  bool inexact = is_flo(r);
  for (int i = 0; i < n; i++) {
    int c = num_cmp(who, a[i], r);
    inexact |= is_flo(a[i]);
    if (c == want || (c == 2 && is_flo(a[i]) && isnan(flo(a[i])))) r = a[i];
  }
  return inexact ? to_inexact(r) : r;
}
static Value p_max(int n, Value *a) { return extreme("max", 1, n, a); }
static Value p_min(int n, Value *a) { return extreme("min", -1, n, a); }

static Value bitop(const char *who, int op, Value unit, int n, Value *a) {
  Value r = unit;
  for (int i = 0; i < n; i++) {
    if (!is_int(a[i])) type_error(who, "exact integer", a[i]);
    r = int_bitop(op, r, a[i]);
  }
  return r;
}
static Value p_bitand(int n, Value *a) { return bitop("bitwise-and", '&', mkfix(-1), n, a); }
static Value p_bitor(int n, Value *a) { return bitop("bitwise-ior", '|', mkfix(0), n, a); }
static Value p_bitxor(int n, Value *a) { return bitop("bitwise-xor", '^', mkfix(0), n, a); }
static Value p_shift(int n, Value *a) {
  (void)n;
  if (!is_int(a[0])) type_error("arithmetic-shift", "exact integer", a[0]);
  if (!is_fix(a[1])) type_error("arithmetic-shift", "fixnum", a[1]);
  if (fix(a[1]) > (1ll << 34)) error_msg("arithmetic-shift", "shift too large", a[1]);
  return int_shift(a[0], fix(a[1]));
}

static const Prim table[] = {
    {"+", p_add, 0, -1, PF_FOLD}, {"-", p_sub, 1, -1, PF_FOLD}, {"*", p_mul, 0, -1, PF_FOLD},
    {"/", p_div, 1, -1, 0}, {"=", p_num_eq, 1, -1, PF_FOLD}, {"<", p_lt, 1, -1, PF_FOLD},
    {">", p_gt, 1, -1, PF_FOLD}, {"<=", p_le, 1, -1, PF_FOLD}, {">=", p_ge, 1, -1, PF_FOLD},
    {"quotient", p_quotient, 2, 2, 0}, {"remainder", p_remainder, 2, 2, 0},
    {"modulo", p_modulo, 2, 2, 0}, {"floor-quotient", p_floor_quotient, 2, 2, 0},
    {"floor-remainder", p_modulo, 2, 2, 0}, {"truncate-quotient", p_quotient, 2, 2, 0},
    {"truncate-remainder", p_remainder, 2, 2, 0}, {"gcd", p_gcd, 0, -1, 0},
    {"lcm", p_lcm, 0, -1, 0}, {"numerator", p_numerator, 1, 1, 0},
    {"denominator", p_denominator, 1, 1, 0}, {"floor", p_floor, 1, 1, 0},
    {"ceiling", p_ceiling, 1, 1, 0}, {"truncate", p_truncate, 1, 1, 0},
    {"round", p_round, 1, 1, 0}, {"exact", p_exact, 1, 1, 0}, {"inexact", p_inexact, 1, 1, 0},
    {"exp", p_exp, 1, 1, 0}, {"log", p_log, 1, 2, 0}, {"sin", p_sin, 1, 1, 0},
    {"cos", p_cos, 1, 1, 0}, {"tan", p_tan, 1, 1, 0}, {"asin", p_asin, 1, 1, 0},
    {"acos", p_acos, 1, 1, 0}, {"atan", p_atan, 1, 2, 0}, {"sqrt", p_sqrt, 1, 1, 0},
    {"exact-integer-sqrt", p_exact_integer_sqrt, 1, 1, 0}, {"expt", p_expt, 2, 2, 0},
    {"make-rectangular", p_make_rect, 2, 2, 0}, {"make-polar", p_make_polar, 2, 2, 0},
    {"real-part", p_real_part, 1, 1, 0}, {"imag-part", p_imag_part, 1, 1, 0},
    {"magnitude", p_magnitude, 1, 1, 0}, {"abs", p_magnitude, 1, 1, 0},
    {"angle", p_angle, 1, 1, 0}, {"number?", p_numberp, 1, 1, PF_PURE},
    {"complex?", p_numberp, 1, 1, PF_PURE}, {"real?", p_realp, 1, 1, PF_PURE},
    {"rational?", p_rationalp, 1, 1, PF_PURE}, {"integer?", p_integerp, 1, 1, PF_PURE},
    {"exact?", p_exactp, 1, 1, 0}, {"exact-integer?", p_exact_integerp, 1, 1, PF_PURE},
    {"%flonum?", p_flonump, 1, 1, PF_PURE}, {"nan?", p_nanp, 1, 1, 0},
    {"infinite?", p_infinitep, 1, 1, 0}, {"odd?", p_oddp, 1, 1, 0}, {"even?", p_evenp, 1, 1, 0},
    {"max", p_max, 1, -1, 0}, {"min", p_min, 1, -1, 0}, {"bitwise-and", p_bitand, 0, -1, 0},
    {"bitwise-ior", p_bitor, 0, -1, 0}, {"bitwise-xor", p_bitxor, 0, -1, 0},
    {"arithmetic-shift", p_shift, 2, 2, 0},
};

void init_number_prims(void);
void init_number_prims(void) { ADD_PRIMS(table); }
