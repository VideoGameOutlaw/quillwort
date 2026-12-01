/* Reading and printing numbers.
 *
 * Printing uses Schubfach (Giulietti): scale the rounding interval by a power
 * of ten taken from a 128 bit table and pick the shortest decimal inside it.
 * The table is derived once, with our own bignums. Reading uses Clinger's fast
 * path when the result is exact, and an exact big rational otherwise.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "number.h"

enum { K_MIN = -292, K_MAX = 324 };
static uint64_t g_table[K_MAX - K_MIN + 1][2];
static bool g_ready;

static int floor_log2_pow10(int e) { return (int)((int64_t)e * 1741647 >> 19); }
static int floor_log10_pow2(int e) { return (int)((int64_t)e * 1262611 >> 22); }
static int floor_log10_34_pow2(int e) { return (int)(((int64_t)e * 1262611 - 524031) >> 22); }

/* g(k) = ceil(10^k * 2^(127 - floor(log2 10^k))) */
static void build_table(void) {
  for (int k = K_MIN; k <= K_MAX; k++) {
    int shift = 127 - floor_log2_pow10(k);
    Value v;
    if (k >= 0) {
      v = int_shift(int_pow(mkfix(10), (uint64_t)k), shift);
    } else {
      int_divrem(int_shift(mkfix(1), shift), int_pow(mkfix(10), (uint64_t)-k), &v, NULL);
    }
    if (k < 0 || k > 55) v = int_add(v, mkfix(1)); /* 5^55 is the last exact one */
    g_table[k - K_MIN][0] = obj(v)->f[1];
    g_table[k - K_MIN][1] = obj(v)->f[0];
  }
  g_ready = true;
}

static uint64_t round_to_odd(const uint64_t g[2], uint64_t cp) {
  u128 x = (u128)g[1] * cp;
  u128 y = (u128)g[0] * cp + (uint64_t)(x >> 64);
  return (uint64_t)(y >> 64) | ((uint64_t)y > 1);
}

/* decimal digits and exponent: value = digits * 10^k, shortest round trip */
static uint64_t shortest(uint64_t bits, int *kout) {
  uint64_t frac = bits & 0xfffffffffffffu;
  int be = (int)(bits >> 52 & 0x7ff);
  uint64_t c = be ? frac | 1ull << 52 : frac;
  int q = be ? be - 1075 : -1074;
  if (be && q <= 0 && q > -53 && (c & ((1ull << -q) - 1)) == 0) {
    *kout = 0;
    return c >> -q;
  }
  bool even = !(c & 1), closer = frac == 0 && be > 1;
  uint64_t cbl = 4 * c - 2 + closer, cb = 4 * c, cbr = 4 * c + 2;
  int k = closer ? floor_log10_34_pow2(q) : floor_log10_pow2(q);
  int h = q + floor_log2_pow10(-k) + 1;
  const uint64_t *g = g_table[-k - K_MIN];
  uint64_t vbl = round_to_odd(g, cbl << h), vb = round_to_odd(g, cb << h);
  uint64_t vbr = round_to_odd(g, cbr << h);
  uint64_t lower = vbl + !even, upper = vbr - !even, s = vb / 4;
  if (s >= 10) {
    uint64_t sp = s / 10;
    bool up = lower <= 40 * sp, wp = 40 * sp + 40 <= upper;
    if (up != wp) {
      *kout = k + 1;
      return sp + wp;
    }
  }
  bool u = lower <= 4 * s, w = 4 * s + 4 <= upper;
  *kout = k;
  if (u != w) return s + w;
  uint64_t mid = 4 * s + 2;
  bool round_up = vb > mid || (vb == mid && (s & 1));
  return s + round_up;
}

int double_to_shortest(double d, char *out) {
  if (isnan(d)) return snprintf(out, 24, "+nan.0");
  if (isinf(d)) return snprintf(out, 24, d > 0 ? "+inf.0" : "-inf.0");
  char *p = out;
  if (signbit(d)) *p++ = '-', d = -d;
  if (d == 0) return (int)(p - out) + snprintf(p, 24, "0.0");
  if (!g_ready) build_table();
  uint64_t bits;
  memcpy(&bits, &d, 8);
  int k;
  uint64_t digits = shortest(bits, &k);
  while (digits % 10 == 0) digits /= 10, k++;
  char buf[24];
  int n = snprintf(buf, 24, "%llu", (unsigned long long)digits);
  int point = n + k; /* decimal point position relative to the first digit */
  if (point > 21 || point < -6) {
    *p++ = buf[0];
    if (n > 1) *p++ = '.', memcpy(p, buf + 1, (size_t)n - 1), p += n - 1;
    p += snprintf(p, 24, "e%d", point - 1);
  } else if (point <= 0) {
    p += snprintf(p, 24, "0.");
    for (int i = point; i < 0; i++) *p++ = '0';
    memcpy(p, buf, (size_t)n), p += n;
  } else if (point >= n) {
    memcpy(p, buf, (size_t)n), p += n;
    for (int i = n; i < point; i++) *p++ = '0';
    p += snprintf(p, 24, ".0");
  } else {
    memcpy(p, buf, (size_t)point), p += point;
    *p++ = '.';
    memcpy(p, buf + point, (size_t)(n - point)), p += n - point;
  }
  *p = 0;
  return (int)(p - out);
}

double decimal_to_double(Value digits, int64_t e) {
  static const double pow10[] = {1e0,  1e1,  1e2,  1e3,  1e4,  1e5,  1e6,  1e7,
                                 1e8,  1e9,  1e10, 1e11, 1e12, 1e13, 1e14, 1e15,
                                 1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22};
  if (digits == mkfix(0)) return 0;
  if (is_fix(digits) && fix(digits) < (1ll << 53) && e >= -22 && e <= 22) {
    double d = (double)fix(digits);
    return e < 0 ? d / pow10[-e] : d * pow10[e];
  }
  int64_t magnitude = (int64_t)((double)int_bits(digits) * 0.30103) + e;
  if (magnitude > 312) return INFINITY;
  if (magnitude < -330) return 0;
  if (e >= 0) return int_to_double(int_mul(digits, int_pow(mkfix(10), (uint64_t)e)));
  return ratio_to_double(digits, int_pow(mkfix(10), (uint64_t)-e));
}

/* --- parsing --------------------------------------------------------------- */
typedef struct Scan { const char *p, *end; int radix; int exactness; } Scan;

static bool digit_ok(int c, int radix) {
  int d = c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'z' ? (c | 32) - 'a' + 10 : 99;
  return d < radix;
}
static int peek(Scan *s) { return s->p < s->end ? (unsigned char)*s->p : -1; }

static const char *digits(Scan *s) {
  const char *a = s->p;
  while (s->p < s->end && digit_ok(*s->p, s->radix)) s->p++;
  return a;
}

static bool match_word(Scan *s, const char *w) {
  size_t n = strlen(w);
  if ((size_t)(s->end - s->p) < n) return false;
  for (size_t i = 0; i < n; i++)
    if ((s->p[i] | 32) != w[i] && s->p[i] != w[i]) return false;
  s->p += n;
  return true;
}

/* unsigned real; returns V_FALSE on a syntax error */
static Value scan_ureal(Scan *s, int sign) {
  const char *a = digits(s);
  size_t n = (size_t)(s->p - a);
  if (peek(s) == '/' && n) {
    s->p++;
    const char *b = digits(s);
    if (s->p == b) return V_FALSE;
    Value num = int_parse(a, n, s->radix), den = int_parse(b, (size_t)(s->p - b), s->radix);
    if (sign < 0) num = int_neg(num);
    if (s->exactness == 'i') {
      if (den == mkfix(0)) return mkflo(num == mkfix(0) ? NAN : sign * INFINITY);
      return mkflo(int_sign(num) ? ratio_to_double(num, den) : sign * 0.0);
    }
    if (den == mkfix(0)) return V_FALSE;
    return make_ratio(num, den);
  }
  bool decimal = false;
  const char *f = NULL;
  size_t fn = 0;
  int64_t e = 0;
  if (s->radix == 10) {
    if (peek(s) == '.') {
      decimal = true;
      s->p++;
      f = digits(s);
      fn = (size_t)(s->p - f);
    }
    if ((n || fn) && (peek(s) | 32) == 'e') {
      const char *save = s->p++;
      int es = 1;
      if (peek(s) == '+' || peek(s) == '-') es = *s->p++ == '-' ? -1 : 1;
      const char *x = digits(s);
      if (s->p == x) {
        s->p = save;
      } else {
        decimal = true;
        for (; x < s->p; x++)
          if (e < 100000000) e = e * 10 + (*x - '0');
        e *= es;
      }
    }
  }
  if (!n && !fn) return V_FALSE;
  if (!decimal) {
    Value v = int_parse(a, n, s->radix);
    if (s->exactness == 'i') return mkflo(sign * int_to_double(v));
    return sign < 0 ? int_neg(v) : v;
  }
  char *all = malloc(n + fn + 1);
  memcpy(all, a, n);
  if (fn) memcpy(all + n, f, fn);
  Value m = int_parse(all, n + fn, 10);
  free(all);
  e -= (int64_t)fn;
  if (s->exactness == 'e') {
    if (e > 100000 || e < -100000) return V_FALSE;
    if (sign < 0) m = int_neg(m);
    Value p = int_pow(mkfix(10), (uint64_t)(e < 0 ? -e : e));
    return e < 0 ? make_ratio(m, p) : int_mul(m, p);
  }
  return mkflo(sign * decimal_to_double(m, e));
}

static Value scan_real(Scan *s, bool need_sign, bool *signed_) {
  int sign = 1;
  *signed_ = false;
  if (peek(s) == '+' || peek(s) == '-') {
    sign = *s->p++ == '-' ? -1 : 1;
    *signed_ = true;
    if (match_word(s, "inf.0")) return mkflo(sign * INFINITY);
    if (match_word(s, "nan.0")) return mkflo(NAN);
    if ((peek(s) | 32) == 'i' && s->p + 1 == s->end) return mkfix(sign);
  } else if (need_sign) {
    return V_FALSE;
  }
  return scan_ureal(s, sign);
}

Value parse_number(const char *str, size_t n, int radix) {
  Scan s = {str, str + n, radix, 0};
  while (s.end - s.p >= 2 && *s.p == '#') {
    switch (s.p[1] | 32) {
      case 'x': s.radix = 16; break;
      case 'b': s.radix = 2; break;
      case 'o': s.radix = 8; break;
      case 'd': s.radix = 10; break;
      case 'e': s.exactness = 'e'; break;
      case 'i': s.exactness = 'i'; break;
      default: return V_FALSE;
    }
    s.p += 2;
  }
  if (s.p == s.end) return V_FALSE;
  bool sg;
  Value re = scan_real(&s, false, &sg);
  if (re == V_FALSE) return V_FALSE;
  if (s.p == s.end) return re;
  if (sg && (peek(&s) | 32) == 'i' && s.p + 1 == s.end)
    return s.exactness == 'i' ? make_complex(mkfix(0), to_inexact(re)) : make_complex(mkfix(0), re);
  if (peek(&s) == '@') {
    s.p++;
    Value ang = scan_real(&s, false, &sg);
    if (ang == V_FALSE || s.p != s.end) return V_FALSE;
    if (ang == mkfix(0)) return re;
    double m = to_double(re), t = to_double(ang);
    return make_complex(mkflo(m * cos(t)), mkflo(m * sin(t)));
  }
  Value im = scan_real(&s, true, &sg);
  if (im == V_FALSE || (peek(&s) | 32) != 'i' || s.p + 1 != s.end) return V_FALSE;
  return make_complex(re, im);
}

char *number_to_cstr(Value v, int radix) {
  if (is_int(v)) return int_to_cstr(v, radix);
  char *a, *b, *r;
  if (is_flo(v)) {
    r = malloc(40);
    if (radix != 10 && isfinite(flo(v)) && flo(v) == floor(flo(v))) {
      free(r);
      a = int_to_cstr(int_from_double(flo(v)), radix);
      r = malloc(strlen(a) + 3);
      snprintf(r, strlen(a) + 3, "%s.0", a);
      free(a);
      return r;
    }
    double_to_shortest(flo(v), r);
    return r;
  }
  a = number_to_cstr(obj(v)->f[0], radix);
  b = number_to_cstr(obj(v)->f[1], radix);
  size_t cap = strlen(a) + strlen(b) + 4;
  r = malloc(cap);
  if (is_ratio(v)) snprintf(r, cap, "%s/%s", a, b);
  else snprintf(r, cap, "%s%s%si", obj(v)->f[0] == mkfix(0) ? "" : a, *b == '-' || *b == '+' ? "" : "+", b);
  if (is_complex(v) && is_fix(obj(v)->f[1]) && llabs(fix(obj(v)->f[1])) == 1)
    snprintf(r, cap, "%s%si", obj(v)->f[0] == mkfix(0) ? "" : a, *b == '-' ? "-" : "+");
  free(a);
  free(b);
  return r;
}
