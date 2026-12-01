/* Exact integers on top of the limb kernels. */
#include <math.h>
#include <stdlib.h>

#include "mpn.h"
#include "number.h"

/* A uniform view of a fixnum or bignum as sign and magnitude. */
typedef struct Mag {
  const Limb *p;
  size_t n;
  int neg;
  Limb small;
} Mag;

static void mag_of(Value v, Mag *m) {
  if (is_fix(v)) {
    int64_t x = fix(v);
    m->neg = x < 0;
    m->small = x < 0 ? 0 - (uint64_t)x : (uint64_t)x;
    m->p = &m->small;
    m->n = x != 0;
  } else {
    m->neg = obj(v)->aux;
    m->p = (const Limb *)obj(v)->f;
    m->n = obj(v)->size;
  }
}

static Obj *new_big(size_t n) { return alloc(T_BIGNUM, (uint32_t)n); }

/* Trim a freshly built bignum; the slack stays behind as dead words. */
static Value finish(Obj *o, size_t n, int neg) {
  Limb *p = (Limb *)o->f;
  n = mpn_norm(p, n);
  if (n == 0) return mkfix(0);
  if (n == 1) {
    if (!neg && p[0] <= (Limb)FIX_MAX) return mkfix((int64_t)p[0]);
    if (neg && p[0] <= (Limb)FIX_MAX + 1) return mkfix((int64_t)(0 - p[0]));
  }
  if (!(o->flags & F_LARGE)) {
    o->size = (uint32_t)n;
  } else if (n < o->size) {
    Obj *c = new_big(n);
    memcpy(c->f, p, n * 8);
    o = c;
  }
  o->aux = (uint16_t)neg;
  return mkptr(o);
}

Value int_from_i128(i128 v) {
  int neg = v < 0;
  u128 m = neg ? 0 - (u128)v : (u128)v;
  Obj *o = new_big(2);
  o->f[0] = (Limb)m;
  o->f[1] = (Limb)(m >> 64);
  return finish(o, 2, neg);
}
Value int_from_i64(int64_t n) { return fits_fix(n) ? mkfix(n) : int_from_i128(n); }
Value int_from_u64(uint64_t n) {
  return n <= (uint64_t)FIX_MAX ? mkfix((int64_t)n) : int_from_i128((i128)(u128)n);
}

static int mag_cmp(const Mag *a, const Mag *b) {
  if (a->n != b->n) return a->n < b->n ? -1 : 1;
  return mpn_cmp(a->p, b->p, a->n);
}

static Value add_signed(Value a, Value b, int flip) {
  Mag x, y;
  mag_of(a, &x);
  mag_of(b, &y);
  y.neg ^= flip;
  const Mag *big = &x, *small = &y;
  if (x.neg == y.neg) {
    if (x.n < y.n) big = &y, small = &x;
    Obj *o = new_big(big->n + 1);
    o->f[big->n] = mpn_add((Limb *)o->f, big->p, big->n, small->p, small->n);
    return finish(o, big->n + 1, x.neg);
  }
  int c = mag_cmp(&x, &y);
  if (c == 0) return mkfix(0);
  if (c < 0) big = &y, small = &x;
  Obj *o = new_big(big->n);
  mpn_sub((Limb *)o->f, big->p, big->n, small->p, small->n);
  return finish(o, big->n, big->neg);
}

Value int_add(Value a, Value b) {
  if (is_fix(a) && is_fix(b)) return int_from_i64(fix(a) + fix(b));
  return add_signed(a, b, 0);
}
Value int_sub(Value a, Value b) {
  if (is_fix(a) && is_fix(b)) return int_from_i64(fix(a) - fix(b));
  return add_signed(a, b, 1);
}
Value int_neg(Value a) { return int_sub(mkfix(0), a); }

Value int_mul(Value a, Value b) {
  if (is_fix(a) && is_fix(b)) {
    int64_t r;
    if (!__builtin_mul_overflow(fix(a), fix(b), &r)) return int_from_i64(r);
    return int_from_i128((i128)fix(a) * fix(b));
  }
  Mag x, y;
  mag_of(a, &x);
  mag_of(b, &y);
  if (!x.n || !y.n) return mkfix(0);
  Obj *o = new_big(x.n + y.n);
  mpn_mul((Limb *)o->f, x.p, x.n, y.p, y.n);
  return finish(o, x.n + y.n, x.neg ^ y.neg);
}

void int_divrem(Value a, Value b, Value *q, Value *r) {
  if (is_fix(a) && is_fix(b)) {
    int64_t x = fix(a), y = fix(b);
    if (q) *q = int_from_i64(x / y);
    if (r) *r = mkfix(x % y);
    return;
  }
  Mag x, y;
  mag_of(a, &x);
  mag_of(b, &y);
  if (mag_cmp(&x, &y) < 0) {
    if (q) *q = mkfix(0);
    if (r) *r = a;
    return;
  }
  Obj *qo = new_big(x.n - y.n + 1), *ro = new_big(y.n);
  mpn_divrem((Limb *)qo->f, (Limb *)ro->f, x.p, x.n, y.p, y.n);
  if (q) *q = finish(qo, x.n - y.n + 1, x.neg ^ y.neg);
  if (r) *r = finish(ro, y.n, x.neg);
}

int int_sign(Value a) {
  if (is_fix(a)) return (fix(a) > 0) - (fix(a) < 0);
  return obj(a)->aux ? -1 : 1;
}

int int_cmp(Value a, Value b) {
  if (is_fix(a) && is_fix(b)) return (fix(a) > fix(b)) - (fix(a) < fix(b));
  Mag x, y;
  mag_of(a, &x);
  mag_of(b, &y);
  if (x.neg != y.neg) return x.neg ? -1 : 1;
  int c = mag_cmp(&x, &y);
  return x.neg ? -c : c;
}

bool int_is_odd(Value a) { return is_fix(a) ? fix(a) & 1 : obj(a)->f[0] & 1; }

static uint64_t gcd64(uint64_t a, uint64_t b) {
  while (b) {
    uint64_t t = a % b;
    a = b;
    b = t;
  }
  return a;
}

/* Lehmer's algorithm: simulate Euclid on the leading 62 bits, then apply the
 * accumulated 2x2 matrix to the full numbers. */
Value int_gcd(Value a, Value b) {
  if (int_sign(a) < 0) a = int_neg(a);
  if (int_sign(b) < 0) b = int_neg(b);
  if (int_cmp(a, b) < 0) {
    Value t = a; a = b; b = t;
  }
  while (!is_fix(b)) {
    int64_t shift = int_bits(a) - 61;
    int64_t x = fix(int_shift(a, -shift)), y = fix(int_shift(b, -shift));
    int64_t A = 1, B = 0, C = 0, D = 1;
    while (y + C != 0 && y + D != 0) {
      int64_t q = (x + A) / (y + C);
      if (q != (x + B) / (y + D)) break;
      int64_t t = A - q * C; A = C; C = t;
      t = B - q * D; B = D; D = t;
      t = x - q * y; x = y; y = t;
      if (llabs(C) > (1ll << 30) || llabs(D) > (1ll << 30)) break;
    }
    if (B == 0) {
      Value r;
      int_divrem(a, b, NULL, &r);
      a = b;
      b = r;
    } else {
      Value na = int_add(int_mul(mkfix(A), a), int_mul(mkfix(B), b));
      Value nb = int_add(int_mul(mkfix(C), a), int_mul(mkfix(D), b));
      a = int_sign(na) < 0 ? int_neg(na) : na;
      b = int_sign(nb) < 0 ? int_neg(nb) : nb;
      if (int_cmp(a, b) < 0) {
        Value t = a; a = b; b = t;
      }
    }
  }
  if (b == mkfix(0)) return a;
  Value r;
  int_divrem(a, b, NULL, &r);
  return int_from_u64(gcd64((uint64_t)fix(b), (uint64_t)fix(r)));
}

int64_t int_bits(Value a) {
  Mag x;
  mag_of(a, &x);
  return x.n ? (int64_t)(x.n * 64) - __builtin_clzll(x.p[x.n - 1]) : 0;
}

Value int_shift(Value a, int64_t bits) {
  Mag x;
  mag_of(a, &x);
  if (!x.n || !bits) return a;
  if (bits > 0) {
    size_t w = (size_t)bits / 64, n = x.n + w + 1;
    Obj *o = new_big(n);
    memset(o->f, 0, w * 8);
    o->f[n - 1] = mpn_shl((Limb *)o->f + w, x.p, x.n, (unsigned)(bits % 64));
    return finish(o, n, x.neg);
  }
  uint64_t s = 0 - (uint64_t)bits;
  size_t w = s / 64;
  if (w >= x.n) return x.neg ? mkfix(-1) : mkfix(0);
  bool lost = false;
  for (size_t i = 0; i < w; i++) lost |= x.p[i] != 0;
  if (s % 64) lost |= (x.p[w] << (64 - s % 64)) != 0;
  Obj *o = new_big(x.n - w);
  mpn_shr((Limb *)o->f, x.p + w, x.n - w, (unsigned)(s % 64));
  Value r = finish(o, x.n - w, x.neg);
  return x.neg && lost ? int_sub(r, mkfix(1)) : r;
}

Value int_pow(Value a, uint64_t e) {
  Value r = mkfix(1);
  for (;; a = int_mul(a, a)) {
    if (e & 1) r = int_mul(r, a);
    if (!(e >>= 1)) return r;
  }
}

/* Karatsuba square root by recursive halving: the root of the top half gives
 * all but the last bits, one division step supplies the rest. */
Value int_sqrt(Value a, Value *rem) {
  int64_t bits = int_bits(a);
  if (bits <= 62) {
    uint64_t x = (uint64_t)fix(a), s = (uint64_t)sqrt((double)x);
    while (s * s > x) s--;
    while ((s + 1) * (s + 1) <= x) s++;
    if (rem) *rem = mkfix((int64_t)(x - s * s));
    return mkfix((int64_t)s);
  }
  int64_t l = (bits - 1) / 4;
  Value hi = int_shift(a, -2 * l), r0;
  Value s0 = int_sqrt(hi, &r0);
  Value mid = int_sub(int_shift(a, -l), int_shift(hi, l)); /* next l bits */
  Value low = int_sub(a, int_shift(int_shift(a, -l), l));  /* last l bits */
  Value q, u;
  int_divrem(int_add(int_shift(r0, l), mid), int_shift(s0, 1), &q, &u);
  Value s = int_add(int_shift(s0, l), q);
  Value r = int_sub(int_add(int_shift(u, l), low), int_mul(q, q));
  while (int_sign(r) < 0) { /* at most two corrections */
    r = int_add(r, int_sub(int_shift(s, 1), mkfix(1)));
    s = int_sub(s, mkfix(1));
  }
  if (rem) *rem = r;
  return s;
}

/* Correctly rounded (nearest, ties to even). */
double int_to_double(Value a) {
  if (is_fix(a)) return (double)fix(a);
  int64_t bits = int_bits(a);
  int neg = obj(a)->aux;
  if (bits > 1024) return neg ? -INFINITY : INFINITY;
  Value m = neg ? int_neg(a) : a;
  int64_t drop = bits - 62;
  Value top = int_shift(m, -drop);
  int64_t t = fix(top);
  if (drop > 0 && int_cmp(int_shift(top, drop), m) != 0) t |= 1; /* sticky */
  double d = ldexp((double)t, (int)drop);
  return neg ? -d : d;
}

Value int_from_double(double d) {
  int e;
  double m = frexp(d, &e);
  return int_shift(int_from_i64((int64_t)ldexp(m, 53)), e - 53);
}

/* Two's complement bitwise operations. */
Value int_bitop(int op, Value a, Value b) {
  if (is_fix(a) && is_fix(b)) {
    if (op == '&') return a & b;
    return op == '|' ? (a | b) : (a ^ b);
  }
  Mag m[2];
  mag_of(a, &m[0]);
  mag_of(b, &m[1]);
  size_t n = (m[0].n > m[1].n ? m[0].n : m[1].n) + 1;
  Obj *o = new_big(n);
  Limb carry[2] = {1, 1};
  for (size_t i = 0; i < n; i++) {
    Limb w[2];
    for (int k = 0; k < 2; k++) {
      w[k] = i < m[k].n ? m[k].p[i] : 0;
      if (m[k].neg) {
        w[k] = ~w[k] + carry[k];
        carry[k] = carry[k] && w[k] == 0;
      }
    }
    o->f[i] = op == '&' ? w[0] & w[1] : op == '|' ? w[0] | w[1] : w[0] ^ w[1];
  }
  int neg = (int)(o->f[n - 1] >> 63);
  if (neg) {
    Limb c = 1;
    for (size_t i = 0; i < n; i++) {
      o->f[i] = ~o->f[i] + c;
      c = c && o->f[i] == 0;
    }
  }
  return finish(o, n, neg);
}

/* --- radix conversion -------------------------------------------------------- */
static int chunk_digits(int radix, Limb *power) {
  int n = 0;
  Limb p = 1;
  while (p <= ~(Limb)0 / (Limb)radix) p *= (Limb)radix, n++;
  *power = p;
  return n;
}

static char digit_char(unsigned d) { return "0123456789abcdefghijklmnopqrstuvwxyz"[d]; }

typedef struct Powers { Value v[64]; int n, chunk; Limb base; int radix; } Powers;

/* Write exactly `width` digits of non-negative a, divide and conquer. */
static void write_digits(Value a, char *out, size_t width, Powers *pw, int level) {
  while (level >= 0 && int_cmp(a, pw->v[level]) < 0 && ((size_t)pw->chunk << level) >= width)
    level--;
  Mag m;
  mag_of(a, &m);
  if (level < 0 || m.n < 24) {
    Limb *t = malloc((m.n + 1) * sizeof *t);
    memcpy(t, m.p, m.n * sizeof *t);
    size_t n = m.n, pos = width;
    while (pos > 0) {
      Limb rem = n ? mpn_divrem1(t, t, n, pw->base) : 0;
      n = mpn_norm(t, n);
      for (int i = 0; i < pw->chunk && pos > 0; i++) {
        out[--pos] = digit_char((unsigned)(rem % (Limb)pw->radix));
        rem /= (Limb)pw->radix;
      }
    }
    free(t);
    return;
  }
  size_t low = (size_t)pw->chunk << level;
  Value q, r;
  int_divrem(a, pw->v[level], &q, &r);
  write_digits(q, out, width - low, pw, level - 1);
  write_digits(r, out + width - low, low, pw, level - 1);
}

char *int_to_cstr(Value a, int radix) {
  if (is_fix(a)) {
    char buf[72], *p = buf + sizeof buf;
    uint64_t m = fix(a) < 0 ? 0 - (uint64_t)fix(a) : (uint64_t)fix(a);
    *--p = 0;
    do *--p = digit_char((unsigned)(m % (unsigned)radix));
    while (m /= (unsigned)radix);
    if (fix(a) < 0) *--p = '-';
    return strdup(p);
  }
  Powers pw = {.radix = radix};
  pw.chunk = chunk_digits(radix, &pw.base);
  int neg = int_sign(a) < 0;
  Value m = neg ? int_neg(a) : a;
  double width_est = (double)int_bits(m) * log(2) / log(radix) + 2;
  size_t width = (size_t)width_est + 1;
  pw.v[0] = int_from_u64(pw.base);
  pw.n = 1;
  while (int_bits(pw.v[pw.n - 1]) * 2 <= int_bits(m) + 64) {
    pw.v[pw.n] = int_mul(pw.v[pw.n - 1], pw.v[pw.n - 1]);
    pw.n++;
  }
  char *out = malloc(width + 2);
  while (pw.n > 1 && ((size_t)pw.chunk << (pw.n - 1)) >= width) pw.n--;
  write_digits(m, out + 1, width, &pw, pw.n - 1);
  out[width + 1] = 0;
  char *s = out + 1;
  while (*s == '0' && s[1]) s++;
  if (neg) *--s = '-';
  memmove(out, s, strlen(s) + 1);
  return out;
}

Value int_parse(const char *s, size_t n, int radix) {
  Limb base;
  size_t chunk = (size_t)chunk_digits(radix, &base);
  if (n <= chunk * 8) {
    Value r = mkfix(0);
    Value scale = int_from_u64(base);
    size_t i = 0, first = n % chunk;
    while (i < n) {
      size_t end = i + (i == 0 && first ? first : chunk);
      Limb w = 0;
      for (; i < end; i++) {
        char c = s[i];
        Limb d = c <= '9' ? (Limb)(c - '0') : (Limb)((c | 32) - 'a' + 10);
        w = w * (Limb)radix + d;
      }
      r = int_add(int_mul(r, scale), int_from_u64(w));
    }
    return r;
  }
  size_t low = chunk;
  while (low * 2 < n) low *= 2;
  Value hi = int_parse(s, n - low, radix), lo = int_parse(s + n - low, low, radix);
  return int_add(int_mul(hi, int_pow(mkfix(radix), low)), lo);
}
