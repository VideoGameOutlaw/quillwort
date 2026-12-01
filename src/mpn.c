/* Multiplication: schoolbook, Karatsuba, Toom-3 and a number theoretic
 * transform over the prime 2^64 - 2^32 + 1. Division: Knuth's algorithm D and
 * the Burnikel-Ziegler recursion on top of fast multiplication. */
#include "mpn.h"

#include <stdlib.h>

enum { KARATSUBA = 28, TOOM3 = 150, NTT = 1800, BURNIKEL = 60 };

static Limb *limbs(size_t n) {
  Limb *p = malloc((n ? n : 1) * sizeof *p);
  if (!p) abort();
  return p;
}

int mpn_cmp(const Limb *a, const Limb *b, size_t n) {
  while (n--)
    if (a[n] != b[n]) return a[n] < b[n] ? -1 : 1;
  return 0;
}

Limb mpn_add(Limb *r, const Limb *a, size_t an, const Limb *b, size_t bn) {
  u128 c = 0;
  size_t i = 0;
  for (; i < bn; i++) {
    c += (u128)a[i] + b[i];
    r[i] = (Limb)c;
    c >>= 64;
  }
  for (; i < an; i++) {
    c += a[i];
    r[i] = (Limb)c;
    c >>= 64;
  }
  return (Limb)c;
}

Limb mpn_sub(Limb *r, const Limb *a, size_t an, const Limb *b, size_t bn) {
  Limb borrow = 0;
  for (size_t i = 0; i < an; i++) {
    u128 d = (u128)a[i] - (i < bn ? b[i] : 0) - borrow;
    r[i] = (Limb)d;
    borrow = (Limb)(d >> 64) & 1;
  }
  return borrow;
}

Limb mpn_mul1(Limb *r, const Limb *a, size_t n, Limb b, Limb carry) {
  for (size_t i = 0; i < n; i++) {
    u128 t = (u128)a[i] * b + carry;
    r[i] = (Limb)t;
    carry = (Limb)(t >> 64);
  }
  return carry;
}

static Limb addmul1(Limb *r, const Limb *a, size_t n, Limb b) {
  Limb carry = 0;
  for (size_t i = 0; i < n; i++) {
    u128 t = (u128)a[i] * b + r[i] + carry;
    r[i] = (Limb)t;
    carry = (Limb)(t >> 64);
  }
  return carry;
}

Limb mpn_divrem1(Limb *q, const Limb *a, size_t n, Limb d) {
  Limb rem = 0;
  while (n--) {
    u128 t = ((u128)rem << 64) | a[n];
    q[n] = (Limb)(t / d);
    rem = (Limb)(t % d);
  }
  return rem;
}

Limb mpn_shl(Limb *r, const Limb *a, size_t n, unsigned bits) {
  if (!bits) {
    memmove(r, a, n * sizeof *r);
    return 0;
  }
  Limb out = n ? a[n - 1] >> (64 - bits) : 0;
  for (size_t i = n; i-- > 0;) r[i] = a[i] << bits | (i ? a[i - 1] >> (64 - bits) : 0);
  return out;
}

void mpn_shr(Limb *r, const Limb *a, size_t n, unsigned bits) {
  if (!bits) {
    memmove(r, a, n * sizeof *r);
    return;
  }
  for (size_t i = 0; i < n; i++)
    r[i] = a[i] >> bits | (i + 1 < n ? a[i + 1] << (64 - bits) : 0);
}

static void mul_basic(Limb *r, const Limb *a, size_t an, const Limb *b, size_t bn) {
  memset(r, 0, (an + bn) * sizeof *r);
  for (size_t j = 0; j < bn; j++) r[an + j] = addmul1(r + j, a, an, b[j]);
}

/* r += a, r has n limbs and the sum is known to fit */
static void accumulate(Limb *r, size_t n, const Limb *a, size_t an) {
  an = mpn_norm(a, an);
  mpn_add(r, r, n, a, an);
}

static void mul_karatsuba(Limb *r, const Limb *a, const Limb *b, size_t n) {
  size_t h = n / 2, t = n - h; /* low parts have t limbs, high parts h <= t */
  Limb *s = limbs(4 * (t + 1));
  Limb *sa = s, *sb = s + t + 1, *m = s + 2 * (t + 1);
  sa[t] = mpn_add(sa, a, t, a + t, h);
  sb[t] = mpn_add(sb, b, t, b + t, h);
  mpn_mul(m, sa, t + 1, sb, t + 1);
  mpn_mul(r, a, t, b, t);
  mpn_mul(r + 2 * t, a + t, h, b + t, h);
  mpn_sub(m, m, 2 * t + 2, r, 2 * t);
  mpn_sub(m, m, 2 * t + 2, r + 2 * t, 2 * h);
  accumulate(r + t, 2 * n - t, m, 2 * t + 2);
  free(s);
}

/* Signed fixed width helpers for Toom-3: sign is returned, 1 for negative. */
static int sub_signed(Limb *r, const Limb *a, const Limb *b, size_t n) {
  if (mpn_cmp(a, b, n) >= 0) {
    mpn_sub(r, a, n, b, n);
    return 0;
  }
  mpn_sub(r, b, n, a, n);
  return 1;
}

/* evaluate x0 + x1 t + x2 t^2 at 1, -1 and 2; each output has k+1 limbs */
static int toom_eval(const Limb *x, size_t k, size_t top, Limb *p1, Limb *m1, Limb *p2) {
  Limb *t = limbs(k + 1);
  t[k] = mpn_add(t, x, k, x + 2 * k, top); /* x0 + x2 */
  memcpy(p1, x + k, k * sizeof *p1);
  p1[k] = 0;
  int sign = sub_signed(m1, t, p1, k + 1);
  mpn_add(p1, t, k + 1, x + k, k);
  /* x(2) = 2 (2 x2 + x1) + x0 */
  memset(p2, 0, (k + 1) * sizeof *p2);
  memcpy(p2, x + 2 * k, top * sizeof *p2);
  mpn_shl(p2, p2, k + 1, 1);
  mpn_add(p2, p2, k + 1, x + k, k);
  mpn_shl(p2, p2, k + 1, 1);
  mpn_add(p2, p2, k + 1, x, k);
  free(t);
  return sign;
}

static void mul_toom3(Limb *r, const Limb *a, const Limb *b, size_t n) {
  size_t k = (n + 2) / 3, top = n - 2 * k, w = 2 * k + 2;
  Limb *s = limbs(6 * (k + 1) + 4 * w);
  Limb *a1 = s, *am = a1 + k + 1, *a2 = am + k + 1;
  Limb *b1 = a2 + k + 1, *bm = b1 + k + 1, *b2 = bm + k + 1;
  Limb *v1 = b2 + k + 1, *vm1 = v1 + w, *v2 = vm1 + w, *t = v2 + w;
  int sign = toom_eval(a, k, top, a1, am, a2) ^ toom_eval(b, k, top, b1, bm, b2);
  mpn_mul(v1, a1, k + 1, b1, k + 1);
  mpn_mul(vm1, am, k + 1, bm, k + 1);
  mpn_mul(v2, a2, k + 1, b2, k + 1);
  mpn_mul(r, a, k, b, k);
  mpn_mul(r + 4 * k, a + 2 * k, top, b + 2 * k, top);
  const Limb *v0 = r, *vinf = r + 4 * k;
  size_t ni = mpn_norm(vinf, 2 * top), n0 = mpn_norm(v0, 2 * k);
  /* t = (v1 + vm1)/2 = c0 + c2 + c4;  v1 - t = c1 + c3 */
  if (sign) mpn_sub(t, v1, w, vm1, w);
  else mpn_add(t, v1, w, vm1, w);
  mpn_shr(t, t, w, 1);
  mpn_sub(v1, v1, w, t, w); /* c1 + c3 */
  mpn_sub(t, t, w, v0, n0);
  mpn_sub(t, t, w, vinf, ni); /* c2 */
  /* v2 = c0 + 2 c1 + 4 c2 + 8 c3 + 16 c4 */
  mpn_sub(v2, v2, w, v0, n0);
  for (int i = 0; i < 16; i++) mpn_sub(v2, v2, w, vinf, ni);
  for (int i = 0; i < 4; i++) mpn_sub(v2, v2, w, t, w);
  mpn_shr(v2, v2, w, 1);         /* c1 + 4 c3 */
  mpn_sub(v2, v2, w, v1, w);     /* 3 c3 */
  mpn_divrem1(v2, v2, w, 3);     /* c3 */
  mpn_sub(v1, v1, w, v2, w);     /* c1 */
  memset(r + 2 * k, 0, 2 * k * sizeof *r);
  accumulate(r + k, 2 * n - k, v1, w);
  accumulate(r + 2 * k, 2 * n - 2 * k, t, w);
  accumulate(r + 3 * k, 2 * n - 3 * k, v2, w);
  free(s);
}

/* --- number theoretic transform -------------------------------------------- */
#define P 0xffffffff00000001u

static Limb addp(Limb a, Limb b) {
  Limb s = a + b;
  return (s < a || s >= P) ? s - P : s;
}
static Limb subp(Limb a, Limb b) { return a >= b ? a - b : a - b + P; }
static Limb mulp(Limb a, Limb b) {
  u128 x = (u128)a * b;
  Limb lo = (Limb)x, hi = (Limb)(x >> 64), hh = hi >> 32, hl = hi & 0xffffffffu;
  Limb t = lo - hh;
  if (lo < hh) t -= 0xffffffffu;
  Limb u = hl * 0xffffffffu;
  Limb r = t + u;
  if (r < t) r += 0xffffffffu;
  return r >= P ? r - P : r;
}
static Limb powp(Limb b, Limb e) {
  Limb r = 1;
  for (; e; e >>= 1, b = mulp(b, b))
    if (e & 1) r = mulp(r, b);
  return r;
}

/* decimation in frequency (forward) and in time (inverse): no bit reversal */
static void ntt_forward(Limb *x, size_t n, const Limb *w) {
  for (size_t len = n / 2, step = 1; len; len /= 2, step *= 2)
    for (size_t i = 0; i < n; i += 2 * len)
      for (size_t j = 0; j < len; j++) {
        Limb u = x[i + j], v = x[i + j + len];
        x[i + j] = addp(u, v);
        x[i + j + len] = mulp(subp(u, v), w[j * step]);
      }
}
static void ntt_inverse(Limb *x, size_t n, const Limb *w) {
  for (size_t len = 1, step = n / 2; len < n; len *= 2, step /= 2)
    for (size_t i = 0; i < n; i += 2 * len)
      for (size_t j = 0; j < len; j++) {
        Limb u = x[i + j], v = mulp(x[i + j + len], w[j * step]);
        x[i + j] = addp(u, v);
        x[i + j + len] = subp(u, v);
      }
}

static void mul_ntt(Limb *r, const Limb *a, size_t an, const Limb *b, size_t bn) {
  size_t digits = 4 * (an + bn), n = 1;
  while (n < digits) n *= 2;
  bool square = a == b && an == bn;
  Limb *x = limbs(n * 3), *y = x + n, *w = y + n;
  for (size_t i = 0; i < n; i++) x[i] = i / 4 < an ? a[i / 4] >> (16 * (i % 4)) & 0xffff : 0;
  Limb root = powp(7, (P - 1) / n);
  w[0] = 1;
  for (size_t i = 1; i < n / 2; i++) w[i] = mulp(w[i - 1], root);
  ntt_forward(x, n, w);
  if (!square) {
    for (size_t i = 0; i < n; i++) y[i] = i / 4 < bn ? b[i / 4] >> (16 * (i % 4)) & 0xffff : 0;
    ntt_forward(y, n, w);
  }
  Limb scale = powp((Limb)n, P - 2), inv = powp(root, P - 2);
  for (size_t i = 0; i < n; i++) x[i] = mulp(mulp(x[i], square ? x[i] : y[i]), scale);
  for (size_t i = 1; i < n / 2; i++) w[i] = mulp(w[i - 1], inv);
  ntt_inverse(x, n, w);
  u128 carry = 0;
  for (size_t i = 0; i < an + bn; i++) {
    Limb out = 0;
    for (int d = 0; d < 4; d++) {
      carry += x[4 * i + (size_t)d];
      out |= (Limb)(carry & 0xffff) << (16 * d);
      carry >>= 16;
    }
    r[i] = out;
  }
  free(x);
}

void mpn_mul(Limb *r, const Limb *a, size_t an, const Limb *b, size_t bn) {
  if (an < bn) {
    const Limb *t = a; a = b; b = t;
    size_t tn = an; an = bn; bn = tn;
  }
  if (bn < KARATSUBA) {
    mul_basic(r, a, an, b, bn);
    return;
  }
  if (bn >= NTT && an < 4 * bn) {
    mul_ntt(r, a, an, b, bn);
    return;
  }
  if (an == bn) {
    if (bn < TOOM3) mul_karatsuba(r, a, b, an);
    else mul_toom3(r, a, b, an);
    return;
  }
  /* unbalanced: slice the longer operand */
  Limb *t = limbs(2 * bn);
  memset(r, 0, (an + bn) * sizeof *r);
  for (size_t i = 0; i < an; i += bn) {
    size_t m = an - i < bn ? an - i : bn;
    mpn_mul(t, a + i, m, b, bn);
    accumulate(r + i, an + bn - i, t, m + bn);
  }
  free(t);
}

/* --- division ---------------------------------------------------------------- */

/* Knuth D. a has an limbs and is destroyed, leaving the remainder in the low bn
 * limbs; b normalised (top bit set); a's top limb is below b's. q: an-bn limbs. */
static void div_basic(Limb *q, Limb *a, size_t an, const Limb *b, size_t bn) {
  Limb top = b[bn - 1], second = bn > 1 ? b[bn - 2] : 0;
  for (size_t j = an - bn; j-- > 0;) {
    Limb *u = a + j;
    u128 num = ((u128)u[bn] << 64) | u[bn - 1];
    u128 qhat, rhat;
    if (u[bn] >= top) {
      qhat = ~(Limb)0;
      rhat = num - qhat * top;
    } else {
      qhat = num / top;
      rhat = num % top;
    }
    while (rhat >> 64 == 0 && bn > 1 && qhat * second > ((rhat << 64) | u[bn - 2])) {
      qhat--;
      rhat += top;
    }
    Limb borrow = 0, carry = 0;
    for (size_t i = 0; i < bn; i++) {
      u128 p = (u128)(Limb)qhat * b[i] + carry;
      carry = (Limb)(p >> 64);
      u128 d = (u128)u[i] - (Limb)p - borrow;
      u[i] = (Limb)d;
      borrow = (Limb)(d >> 64) & 1;
    }
    u128 d = (u128)u[bn] - carry - borrow;
    u[bn] = (Limb)d;
    if ((Limb)(d >> 64) & 1) {
      qhat--;
      u[bn] += mpn_add(u, u, bn, b, bn);
    }
    q[j] = (Limb)qhat;
  }
}

static void div_2n1n(Limb *q, Limb *r, const Limb *a, const Limb *b, size_t n);

/* a: 3h limbs, b: 2h limbs, q: h limbs, r: 2h limbs */
static void div_3n2n(Limb *q, Limb *r, const Limb *a, const Limb *b, size_t h) {
  Limb *t = limbs(4 * h + 1), *d = t + 2 * h + 1;
  memset(t, 0, (2 * h + 1) * sizeof *t);
  memcpy(t, a, h * sizeof *t);
  if (mpn_cmp(a + 2 * h, b + h, h) < 0) {
    div_2n1n(q, t + h, a + h, b + h, h);
  } else {
    memset(q, 0xff, h * sizeof *q);
    /* a1 a2 - b1 B^h + b1 */
    Limb *u = limbs(2 * h + 1);
    memcpy(u, a + h, 2 * h * sizeof *u);
    u[2 * h] = 0;
    mpn_sub(u + h, u + h, h + 1, b + h, h);
    u[2 * h] += mpn_add(u, u, 2 * h, b + h, h);
    memcpy(t + h, u, (h + 1) * sizeof *t);
    free(u);
  }
  mpn_mul(d, q, h, b, h);
  Limb borrow = mpn_sub(t, t, 2 * h + 1, d, 2 * h);
  Limb one = 1;
  while (borrow) {
    mpn_sub(q, q, h, &one, 1);
    if (mpn_add(t, t, 2 * h + 1, b, 2 * h)) borrow = 0;
  }
  memcpy(r, t, 2 * h * sizeof *r);
  free(t);
}

static void div_2n1n(Limb *q, Limb *r, const Limb *a, const Limb *b, size_t n) {
  if (n % 2 || n < BURNIKEL) {
    Limb *t = limbs(2 * n);
    memcpy(t, a, 2 * n * sizeof *t);
    div_basic(q, t, 2 * n, b, n);
    memcpy(r, t, n * sizeof *r);
    free(t);
    return;
  }
  size_t h = n / 2;
  Limb *t = limbs(3 * h);
  div_3n2n(q + h, t + h, a + h, b, h);
  memcpy(t, a, h * sizeof *t);
  div_3n2n(q, r, t, b, h);
  free(t);
}

void mpn_divrem(Limb *q, Limb *r, const Limb *a, size_t an, const Limb *b, size_t bn) {
  if (bn == 1) {
    r[0] = mpn_divrem1(q, a, an, b[0]);
    return;
  }
  unsigned shift = (unsigned)__builtin_clzll(b[bn - 1]);
  if (bn < BURNIKEL || an - bn < BURNIKEL) {
    Limb *t = limbs(an + 1 + bn), *d = t + an + 1;
    mpn_shl(d, b, bn, shift);
    t[an] = mpn_shl(t, a, an, shift);
    div_basic(q, t, an + 1, d, bn);
    mpn_shr(r, t, bn, shift);
    free(t);
    return;
  }
  /* pad the divisor to n = m 2^k limbs so the recursion halves evenly */
  size_t k = 1;
  while (bn / k >= BURNIKEL) k *= 2;
  size_t n = (bn + k - 1) / k * k, pad = n - bn;
  size_t un = an + 1 + pad, blocks = (un + n - 1) / n;
  if (blocks < 2) blocks = 2;
  Limb *u = limbs((blocks + 2) * n), *d = limbs(n), *out = limbs(blocks * n);
  memset(u, 0, (blocks + 2) * n * sizeof *u);
  memset(d, 0, pad * sizeof *d);
  mpn_shl(d + pad, b, bn, shift);
  u[pad + an] = mpn_shl(u + pad, a, an, shift);
  if (mpn_cmp(u + (blocks - 1) * n, d, n) >= 0) blocks++;
  Limb *w = limbs(2 * n), *rem = limbs(n);
  Limb *full = limbs(blocks * n);
  memset(full, 0, blocks * n * sizeof *full);
  memcpy(rem, u + (blocks - 1) * n, n * sizeof *rem);
  for (size_t i = blocks - 1; i-- > 0;) {
    memcpy(w, u + i * n, n * sizeof *w);
    memcpy(w + n, rem, n * sizeof *w);
    div_2n1n(full + i * n, rem, w, d, n);
  }
  memcpy(q, full, (an - bn + 1) * sizeof *q);
  mpn_shr(r, rem + pad, bn, shift);
  free(u); free(d); free(out); free(w); free(rem); free(full);
}
