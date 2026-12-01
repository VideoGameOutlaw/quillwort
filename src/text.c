/* Characters, strings and symbols.
 *
 * A string stores one, two or four bytes per character, whichever the widest
 * character needs, so indexing is constant time; string-set! widens storage.
 */
#include <stdarg.h>
#include <stdlib.h>

#include "vm.h"
#include "unicode_tables.h"

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

static bool in_ranges(const Range *r, size_t n, uint32_t c) {
  size_t lo = 0, hi = n;
  while (lo < hi) {
    size_t mid = (lo + hi) / 2;
    if (c > r[mid].hi) lo = mid + 1;
    else hi = mid;
  }
  return lo < n && c >= r[lo].lo;
}

static uint32_t map_case(const Delta *d, size_t n, uint32_t c) {
  size_t lo = 0, hi = n;
  while (lo < hi) {
    size_t mid = (lo + hi) / 2;
    if (c > d[mid].hi) lo = mid + 1;
    else hi = mid;
  }
  /* runs with step 2 may interleave, so look at the neighbours as well */
  for (size_t i = lo; i < n && d[i].lo <= c; i++)
    if (c <= d[i].hi && (c - d[i].lo) % (uint32_t)d[i].step == 0)
      return (uint32_t)((int32_t)c + d[i].delta);
  return c;
}

uint32_t uc_upcase(uint32_t c) {
  if (c < 128) return c >= 'a' && c <= 'z' ? c - 32 : c;
  return map_case(upcase_deltas, COUNT(upcase_deltas), c);
}
uint32_t uc_downcase(uint32_t c) {
  if (c < 128) return c >= 'A' && c <= 'Z' ? c + 32 : c;
  return map_case(downcase_deltas, COUNT(downcase_deltas), c);
}
uint32_t uc_foldcase(uint32_t c) {
  if (c < 128) return uc_downcase(c);
  return map_case(foldcase_deltas, COUNT(foldcase_deltas), c);
}
const uint32_t *uc_special_upcase(uint32_t c) {
  static uint32_t out[4];
  if (c < 128) return NULL;
  for (size_t i = 0; i < COUNT(special_upper); i++)
    if (special_upper[i][0] == c) {
      memcpy(out, special_upper[i] + 1, 12);
      return out;
    }
  return NULL;
}
bool uc_alphabetic(uint32_t c) { return in_ranges(alpha_ranges, COUNT(alpha_ranges), c); }
bool uc_upper(uint32_t c) { return in_ranges(upper_ranges, COUNT(upper_ranges), c); }
bool uc_lower(uint32_t c) { return in_ranges(lower_ranges, COUNT(lower_ranges), c); }
bool uc_whitespace(uint32_t c) { return in_ranges(space_ranges, COUNT(space_ranges), c); }
int uc_digit(uint32_t c) {
  for (size_t i = 0; i < COUNT(digit_ranges); i++)
    if (c >= digit_ranges[i].lo && c <= digit_ranges[i].hi) return (int)(c - digit_ranges[i].lo);
  return -1;
}

/* --- UTF-8 ------------------------------------------------------------------ */
int utf8_encode(uint32_t c, char *o) {
  if (c < 0x80) return o[0] = (char)c, 1;
  if (c < 0x800) return o[0] = (char)(0xc0 | c >> 6), o[1] = (char)(0x80 | (c & 63)), 2;
  if (c < 0x10000) {
    o[0] = (char)(0xe0 | c >> 12);
    o[1] = (char)(0x80 | (c >> 6 & 63));
    o[2] = (char)(0x80 | (c & 63));
    return 3;
  }
  o[0] = (char)(0xf0 | c >> 18);
  o[1] = (char)(0x80 | (c >> 12 & 63));
  o[2] = (char)(0x80 | (c >> 6 & 63));
  o[3] = (char)(0x80 | (c & 63));
  return 4;
}

int utf8_decode(const uint8_t *s, size_t n, uint32_t *out) {
  uint8_t b = s[0];
  if (b < 0x80) return *out = b, 1;
  int len = b >= 0xf0 && b < 0xf5 ? 4 : b >= 0xe0 && b < 0xf0 ? 3 : b >= 0xc2 && b < 0xe0 ? 2 : 0;
  if (!len || (size_t)len > n) return *out = 0xfffd, 1;
  uint32_t c = b & (0xff >> (len + 1));
  for (int i = 1; i < len; i++) {
    if ((s[i] & 0xc0) != 0x80) return *out = 0xfffd, 1;
    c = c << 6 | (s[i] & 63);
  }
  static const uint32_t least[] = {0, 0, 0x80, 0x800, 0x10000};
  if (c < least[len] || c > 0x10ffff || (c >= 0xd800 && c < 0xe000)) return *out = 0xfffd, 1;
  return *out = c, len;
}

/* --- strings ---------------------------------------------------------------- */
static int width_for(uint32_t c) { return c < 256 ? 1 : c < 65536 ? 2 : 4; }

static Value string_of_width(int64_t n, int width) {
  Value data = make_bytes(n * width);
  Obj *o = alloc(T_STRING, 2);
  o->f[0] = mkfix(n);
  o->f[1] = data;
  o->aux = (uint16_t)width;
  return mkptr(o);
}

uint32_t string_ref(Value s, int64_t i) {
  const uint8_t *p = bytes_data(obj(s)->f[1]);
  switch (obj(s)->aux) {
    case 1: return p[i];
    case 2: return ((const uint16_t *)p)[i];
    default: return ((const uint32_t *)p)[i];
  }
}

static void store(uint8_t *p, int width, int64_t i, uint32_t c) {
  if (width == 1) p[i] = (uint8_t)c;
  else if (width == 2) ((uint16_t *)p)[i] = (uint16_t)c;
  else ((uint32_t *)p)[i] = c;
}

void string_set(Value s, int64_t i, uint32_t c) {
  int width = obj(s)->aux, need = width_for(c);
  if (need > width) {
    int64_t n = str_len(s);
    Value data = make_bytes(n * need);
    for (int64_t k = 0; k < n; k++) store(bytes_data(data), need, k, string_ref(s, k));
    set_field(s, 1, data);
    obj(s)->aux = (uint16_t)(width = need);
  }
  store(bytes_data(obj(s)->f[1]), width, i, c);
}

Value make_string(int64_t n, uint32_t fill) {
  Value s = string_of_width(n, width_for(fill));
  if (obj(s)->aux == 1) memset(bytes_data(obj(s)->f[1]), (int)fill, (size_t)n);
  else
    for (int64_t i = 0; i < n; i++) string_set(s, i, fill);
  return s;
}

Value string_from_utf8(const char *s, size_t n) {
  int64_t len = 0;
  uint32_t c, top = 0;
  for (size_t i = 0; i < n; len++) {
    i += (size_t)utf8_decode((const uint8_t *)s + i, n - i, &c);
    if (c > top) top = c;
  }
  int width = width_for(top);
  Value r = string_of_width(len, width);
  uint8_t *p = bytes_data(obj(r)->f[1]);
  if (top < 128) {
    memcpy(p, s, n);
    return r;
  }
  int64_t k = 0;
  for (size_t i = 0; i < n;) {
    i += (size_t)utf8_decode((const uint8_t *)s + i, n - i, &c);
    store(p, width, k++, c);
  }
  return r;
}
Value cstr(const char *s) { return string_from_utf8(s, strlen(s)); }

char *string_to_utf8(Value s, size_t *len) {
  StrBuf b = {0};
  int64_t n = str_len(s);
  for (int64_t i = 0; i < n; i++) sb_char(&b, string_ref(s, i));
  if (len) *len = b.n;
  sb_write(&b, "", 1);
  return b.p;
}

Value substring(Value s, int64_t a, int64_t b) {
  int width = obj(s)->aux;
  Value r = string_of_width(b - a, width);
  memcpy(bytes_data(obj(r)->f[1]), bytes_data(obj(s)->f[1]) + a * width, (size_t)((b - a) * width));
  return r;
}

int string_compare(Value a, Value b) {
  int64_t n = str_len(a), m = str_len(b), k = n < m ? n : m;
  for (int64_t i = 0; i < k; i++) {
    uint32_t x = string_ref(a, i), y = string_ref(b, i);
    if (x != y) return x < y ? -1 : 1;
  }
  return (n > m) - (n < m);
}

uint64_t string_hash(Value s) {
  uint64_t h = 0xcbf29ce484222325u;
  int64_t n = str_len(s);
  for (int64_t i = 0; i < n; i++) h = (h ^ string_ref(s, i)) * 0x100000001b3u;
  return (h ^ h >> 31) & 0x3fffffffffffff;
}

/* --- string buffers --------------------------------------------------------- */
void sb_write(StrBuf *b, const char *s, size_t n) {
  if (b->n + n > b->cap) {
    b->cap = (b->n + n) * 2 + 32;
    b->p = realloc(b->p, b->cap);
    if (!b->p) abort();
  }
  if (n) memcpy(b->p + b->n, s, n);
  b->n += n;
}
void sb_puts(StrBuf *b, const char *s) { sb_write(b, s, strlen(s)); }
void sb_char(StrBuf *b, uint32_t c) {
  char t[4];
  sb_write(b, t, (size_t)utf8_encode(c, t));
}
void sb_printf(StrBuf *b, const char *fmt, ...) {
  char t[512];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(t, sizeof t, fmt, ap);
  va_end(ap);
  sb_puts(b, t);
}
Value sb_finish(StrBuf *b) {
  Value s = string_from_utf8(b->p ? b->p : "", b->n);
  free(b->p);
  *b = (StrBuf){0};
  return s;
}

/* --- symbols ---------------------------------------------------------------- */
static Value symbol_table = V_FALSE;

static Value new_symbol(Value name, uint64_t hash) {
  return MKOBJ(T_SYMBOL, name, mkfix((int64_t)hash), V_NIL);
}

Value intern_string(Value s) {
  if (symbol_table == V_FALSE) {
    symbol_table = make_table(TABLE_STRING);
    gc_add_root(&symbol_table);
  }
  Value *found = table_find(symbol_table, s);
  if (found) return *found;
  Value name = substring(s, 0, str_len(s));
  obj(name)->flags |= F_IMMUTABLE;
  Value sym = new_symbol(name, string_hash(name));
  table_set(symbol_table, name, sym);
  return sym;
}
Value intern(const char *s) { return intern_string(cstr(s)); }

Value gensym(const char *prefix) {
  static int counter;
  char buf[64];
  snprintf(buf, sizeof buf, "%s.%d", prefix, ++counter);
  Value s = new_symbol(cstr(buf), (uint64_t)counter * 0x9e3779b97f4a7u);
  obj(s)->aux = 1;
  return s;
}

Value all_symbols(void) { /* alist of name string and symbol */
  Value keys = obj(symbol_table)->f[2], vals = obj(symbol_table)->f[3], r = V_NIL;
  for (uint32_t i = 0; i < obj(keys)->size; i++)
    if (is_string(obj(keys)->f[i])) r = cons(cons(obj(keys)->f[i], obj(vals)->f[i]), r);
  return r;
}
