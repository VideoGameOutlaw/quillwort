/* Natural number kernels on little-endian arrays of 64 bit limbs. */
#ifndef QW_MPN_H
#define QW_MPN_H

#include "value.h"

typedef uint64_t Limb;

int mpn_cmp(const Limb *a, const Limb *b, size_t n);
Limb mpn_add(Limb *r, const Limb *a, size_t an, const Limb *b, size_t bn); /* an >= bn */
Limb mpn_sub(Limb *r, const Limb *a, size_t an, const Limb *b, size_t bn); /* a >= b */
Limb mpn_mul1(Limb *r, const Limb *a, size_t n, Limb b, Limb carry);
Limb mpn_divrem1(Limb *q, const Limb *a, size_t n, Limb d);
void mpn_mul(Limb *r, const Limb *a, size_t an, const Limb *b, size_t bn); /* r: an+bn */
/* q: an-bn+1 limbs, r: bn limbs. b normalised or not, top limb nonzero. */
void mpn_divrem(Limb *q, Limb *r, const Limb *a, size_t an, const Limb *b, size_t bn);
Limb mpn_shl(Limb *r, const Limb *a, size_t n, unsigned bits); /* bits < 64 */
void mpn_shr(Limb *r, const Limb *a, size_t n, unsigned bits);
static inline size_t mpn_norm(const Limb *a, size_t n) {
  while (n && !a[n - 1]) n--;
  return n;
}

#endif
