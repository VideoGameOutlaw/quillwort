/* Character and string primitives, number<->string. */
#include <ctype.h>
#include <stdlib.h>

#include "number.h"

#define PRIM(name) static Value name(int n, Value *a)
#define UNUSED (void)n, (void)a

static uint32_t char_arg(const char *who, Value v) {
  if (!is_char(v)) type_error(who, "character", v);
  return char_code(v);
}
static void need_string(const char *who, Value v) {
  if (!is_string(v)) type_error(who, "string", v);
}
static int64_t index_arg(const char *who, Value v, int64_t lo, int64_t hi) {
  if (!is_fix(v)) type_error(who, "index", v);
  if (fix(v) < lo || fix(v) > hi) error_kind("range", who, "index out of range", LIST(v));
  return fix(v);
}
static void range_args(const char *who, int n, Value *a, int i, int64_t len, int64_t *s, int64_t *e) {
  *e = n > i + 1 ? index_arg(who, a[i + 1], 0, len) : len;
  *s = n > i ? index_arg(who, a[i], 0, *e) : 0;
}

/* --- characters -------------------------------------------------------------------- */
PRIM(p_charp) { UNUSED; return mkbool(is_char(a[0])); }
PRIM(p_char_to_integer) { UNUSED; return mkfix(char_arg("char->integer", a[0])); }
PRIM(p_integer_to_char) {
  UNUSED;
  int64_t c = index_arg("integer->char", a[0], 0, 0x10ffff);
  if (c >= 0xd800 && c < 0xe000) error_kind("range", "integer->char", "surrogate code point", LIST(a[0]));
  return mkchar((uint32_t)c);
}
PRIM(p_char_upcase) { UNUSED; return mkchar(uc_upcase(char_arg("char-upcase", a[0]))); }
PRIM(p_char_downcase) { UNUSED; return mkchar(uc_downcase(char_arg("char-downcase", a[0]))); }
PRIM(p_char_foldcase) { UNUSED; return mkchar(uc_foldcase(char_arg("char-foldcase", a[0]))); }
PRIM(p_char_alphabetic) { UNUSED; return mkbool(uc_alphabetic(char_arg("char-alphabetic?", a[0]))); }
PRIM(p_char_numeric) { UNUSED; return mkbool(uc_digit(char_arg("char-numeric?", a[0])) >= 0); }
PRIM(p_char_whitespace) { UNUSED; return mkbool(uc_whitespace(char_arg("char-whitespace?", a[0]))); }
PRIM(p_char_upper) { UNUSED; return mkbool(uc_upper(char_arg("char-upper-case?", a[0]))); }
PRIM(p_char_lower) { UNUSED; return mkbool(uc_lower(char_arg("char-lower-case?", a[0]))); }
PRIM(p_digit_value) {
  UNUSED;
  int d = uc_digit(char_arg("digit-value", a[0]));
  return d < 0 ? V_FALSE : mkfix(d);
}
#define CHAR_CMP(NAME, SYM, OP, MAP)                                      \
  PRIM(NAME) {                                                            \
    bool ok = true;                                                       \
    for (int i = 0; i + 1 < n; i++) {                                     \
      uint32_t x = MAP(char_arg(SYM, a[i])), y = MAP(char_arg(SYM, a[i + 1])); \
      ok &= x OP y;                                                       \
    }                                                                     \
    if (n == 1) char_arg(SYM, a[0]);                                      \
    return mkbool(ok);                                                    \
  }
CHAR_CMP(p_ceq, "char=?", ==, ) CHAR_CMP(p_clt, "char<?", <, ) CHAR_CMP(p_cgt, "char>?", >, )
CHAR_CMP(p_cle, "char<=?", <=, ) CHAR_CMP(p_cge, "char>=?", >=, )
CHAR_CMP(p_cieq, "char-ci=?", ==, uc_foldcase) CHAR_CMP(p_cilt, "char-ci<?", <, uc_foldcase)
CHAR_CMP(p_cigt, "char-ci>?", >, uc_foldcase) CHAR_CMP(p_cile, "char-ci<=?", <=, uc_foldcase)
CHAR_CMP(p_cige, "char-ci>=?", >=, uc_foldcase)

/* --- strings ------------------------------------------------------------------------ */
PRIM(p_stringp) { UNUSED; return mkbool(is_string(a[0])); }
PRIM(p_make_string) {
  return make_string(index_arg("make-string", a[0], 0, 1 << 30), n > 1 ? char_arg("make-string", a[1]) : ' ');
}
PRIM(p_string) {
  StrBuf b = {0};
  for (int i = 0; i < n; i++)
    if (!is_char(a[i])) free(b.p), type_error("string", "character", a[i]);
    else sb_char(&b, char_code(a[i]));
  return sb_finish(&b);
}
PRIM(p_string_length) { UNUSED; need_string("string-length", a[0]); return obj(a[0])->f[0]; }
PRIM(p_string_ref) {
  UNUSED;
  need_string("string-ref", a[0]);
  return mkchar(string_ref(a[0], index_arg("string-ref", a[1], 0, str_len(a[0]) - 1)));
}
static void need_mutable(const char *who, Value s) {
  need_string(who, s);
  if (obj(s)->flags & F_IMMUTABLE) error_msg(who, "string literal is immutable", s);
}
PRIM(p_string_set) {
  UNUSED;
  need_mutable("string-set!", a[0]);
  string_set(a[0], index_arg("string-set!", a[1], 0, str_len(a[0]) - 1), char_arg("string-set!", a[2]));
  return V_UNSPEC;
}
PRIM(p_substring) {
  int64_t s, e;
  need_string("substring", a[0]);
  range_args("substring", n, a, 1, str_len(a[0]), &s, &e);
  return substring(a[0], s, e);
}
PRIM(p_string_append) {
  int64_t total = 0;
  uint32_t width = 1;
  for (int i = 0; i < n; i++) {
    need_string("string-append", a[i]);
    total += str_len(a[i]);
    if (obj(a[i])->aux > width) width = obj(a[i])->aux;
  }
  Value r = make_string(total, width == 1 ? 0 : width == 2 ? 256 : 65536);
  uint8_t *p = bytes_data(obj(r)->f[1]);
  for (int i = 0; i < n; i++) {
    int64_t len = str_len(a[i]);
    if (obj(a[i])->aux == width) {
      memcpy(p, bytes_data(obj(a[i])->f[1]), (size_t)len * width);
    } else {
      int64_t at = (p - bytes_data(obj(r)->f[1])) / width;
      for (int64_t k = 0; k < len; k++) string_set(r, at + k, string_ref(a[i], k));
    }
    p += len * width;
  }
  return r;
}
PRIM(p_string_to_list) {
  int64_t s, e;
  need_string("string->list", a[0]);
  range_args("string->list", n, a, 1, str_len(a[0]), &s, &e);
  Value r = V_NIL;
  while (e-- > s) r = cons(mkchar(string_ref(a[0], e)), r);
  return r;
}
PRIM(p_list_to_string) {
  UNUSED;
  if (list_length(a[0]) < 0) type_error("list->string", "list", a[0]);
  StrBuf b = {0};
  for (Value l = a[0]; l != V_NIL; l = cdr(l)) {
    if (!is_char(car(l))) free(b.p), type_error("list->string", "character", car(l));
    sb_char(&b, char_code(car(l)));
  }
  return sb_finish(&b);
}
PRIM(p_string_to_vector) {
  int64_t s, e;
  need_string("string->vector", a[0]);
  range_args("string->vector", n, a, 1, str_len(a[0]), &s, &e);
  Value v = make_vector(e - s, V_FALSE);
  for (int64_t i = s; i < e; i++) obj(v)->f[i - s] = mkchar(string_ref(a[0], i));
  return v;
}
PRIM(p_vector_to_string) {
  int64_t s, e;
  if (!is_vector(a[0])) type_error("vector->string", "vector", a[0]);
  range_args("vector->string", n, a, 1, obj(a[0])->size, &s, &e);
  StrBuf b = {0};
  for (; s < e; s++) {
    if (!is_char(obj(a[0])->f[s])) free(b.p), type_error("vector->string", "character", obj(a[0])->f[s]);
    sb_char(&b, char_code(obj(a[0])->f[s]));
  }
  return sb_finish(&b);
}
PRIM(p_string_copy_to) {
  int64_t s, e;
  need_mutable("string-copy!", a[0]);
  need_string("string-copy!", a[2]);
  int64_t at = index_arg("string-copy!", a[1], 0, str_len(a[0]));
  range_args("string-copy!", n, a, 3, str_len(a[2]), &s, &e);
  if (at + e - s > str_len(a[0])) error_kind("range", "string-copy!", "target too small", V_NIL);
  Value src = substring(a[2], s, e);
  for (int64_t i = 0; i < e - s; i++) string_set(a[0], at + i, string_ref(src, i));
  return V_UNSPEC;
}
PRIM(p_string_fill) {
  int64_t s, e;
  need_mutable("string-fill!", a[0]);
  range_args("string-fill!", n, a, 2, str_len(a[0]), &s, &e);
  uint32_t c = char_arg("string-fill!", a[1]);
  for (; s < e; s++) string_set(a[0], s, c);
  return V_UNSPEC;
}
static Value map_string(Value s, int mode) {
  StrBuf b = {0};
  int64_t len = str_len(s);
  for (int64_t i = 0; i < len; i++) {
    uint32_t c = string_ref(s, i);
    const uint32_t *sp = mode == 'u' ? uc_special_upcase(c) : NULL;
    if (sp) {
      for (int k = 0; k < 3 && sp[k]; k++) sb_char(&b, sp[k]);
    } else if (mode == 'f' && c == 0xdf) {
      sb_puts(&b, "ss");
    } else if (mode == 'd' && c == 0x3a3 && i > 0 && uc_alphabetic(string_ref(s, i - 1)) &&
               (i + 1 == len || !uc_alphabetic(string_ref(s, i + 1)))) {
      sb_char(&b, 0x3c2); /* final sigma */
    } else {
      sb_char(&b, mode == 'u' ? uc_upcase(c) : mode == 'd' ? uc_downcase(c) : uc_foldcase(c));
    }
  }
  return sb_finish(&b);
}
PRIM(p_string_upcase) { UNUSED; need_string("string-upcase", a[0]); return map_string(a[0], 'u'); }
PRIM(p_string_downcase) { UNUSED; need_string("string-downcase", a[0]); return map_string(a[0], 'd'); }
PRIM(p_string_foldcase) { UNUSED; need_string("string-foldcase", a[0]); return map_string(a[0], 'f'); }
#define STR_CMP(NAME, SYM, OP, FOLD)                                              \
  PRIM(NAME) {                                                                    \
    bool ok = true;                                                               \
    for (int i = 0; i < n; i++) need_string(SYM, a[i]);                           \
    for (int i = 0; i + 1 < n; i++) {                                             \
      Value x = FOLD ? map_string(a[i], 'f') : a[i];                              \
      Value y = FOLD ? map_string(a[i + 1], 'f') : a[i + 1];                      \
      ok &= string_compare(x, y) OP 0;                                            \
    }                                                                             \
    return mkbool(ok);                                                            \
  }
STR_CMP(p_seq, "string=?", ==, false) STR_CMP(p_slt, "string<?", <, false)
STR_CMP(p_sgt, "string>?", >, false) STR_CMP(p_sle, "string<=?", <=, false)
STR_CMP(p_sge, "string>=?", >=, false) STR_CMP(p_sieq, "string-ci=?", ==, true)
STR_CMP(p_silt, "string-ci<?", <, true) STR_CMP(p_sigt, "string-ci>?", >, true)
STR_CMP(p_sile, "string-ci<=?", <=, true) STR_CMP(p_sige, "string-ci>=?", >=, true)
PRIM(p_string_hash) { UNUSED; need_string("string-hash", a[0]); return mkfix((int64_t)string_hash(a[0])); }
/* index of the first occurrence of a[1] in a[0] at or after a[2], or #f */
PRIM(p_string_search) {
  UNUSED;
  need_string("string-search", a[0]);
  need_string("string-search", a[1]);
  int64_t len = str_len(a[0]), m = str_len(a[1]);
  for (int64_t i = fix(a[2]); i + m <= len; i++) {
    int64_t k = 0;
    while (k < m && string_ref(a[0], i + k) == string_ref(a[1], k)) k++;
    if (k == m) return mkfix(i);
  }
  return V_FALSE;
}

static int radix_arg(const char *who, int n, Value *a) {
  int64_t r = n > 1 ? index_arg(who, a[1], 2, 36) : 10;
  return (int)r;
}
PRIM(p_number_to_string) {
  if (!is_number(a[0])) type_error("number->string", "number", a[0]);
  char *s = number_to_cstr(a[0], radix_arg("number->string", n, a));
  Value v = cstr(s);
  free(s);
  return v;
}
PRIM(p_string_to_number) {
  need_string("string->number", a[0]);
  size_t len;
  char *s = string_to_utf8(a[0], &len);
  Value v = parse_number(s, len, radix_arg("string->number", n, a));
  free(s);
  return v;
}

static const Prim table[] = {
    {"char?", p_charp, 1, 1, PF_PURE}, {"char->integer", p_char_to_integer, 1, 1, 0},
    {"integer->char", p_integer_to_char, 1, 1, 0}, {"char-upcase", p_char_upcase, 1, 1, 0},
    {"char-downcase", p_char_downcase, 1, 1, 0}, {"char-foldcase", p_char_foldcase, 1, 1, 0},
    {"char-alphabetic?", p_char_alphabetic, 1, 1, 0}, {"char-numeric?", p_char_numeric, 1, 1, 0},
    {"char-whitespace?", p_char_whitespace, 1, 1, 0}, {"char-upper-case?", p_char_upper, 1, 1, 0},
    {"char-lower-case?", p_char_lower, 1, 1, 0}, {"digit-value", p_digit_value, 1, 1, 0},
    {"char=?", p_ceq, 1, -1, 0}, {"char<?", p_clt, 1, -1, 0}, {"char>?", p_cgt, 1, -1, 0},
    {"char<=?", p_cle, 1, -1, 0}, {"char>=?", p_cge, 1, -1, 0}, {"char-ci=?", p_cieq, 1, -1, 0},
    {"char-ci<?", p_cilt, 1, -1, 0}, {"char-ci>?", p_cigt, 1, -1, 0},
    {"char-ci<=?", p_cile, 1, -1, 0}, {"char-ci>=?", p_cige, 1, -1, 0},
    {"string?", p_stringp, 1, 1, PF_PURE}, {"make-string", p_make_string, 1, 2, 0},
    {"string", p_string, 0, -1, 0}, {"string-length", p_string_length, 1, 1, 0},
    {"string-ref", p_string_ref, 2, 2, 0}, {"string-set!", p_string_set, 3, 3, 0},
    {"substring", p_substring, 3, 3, 0}, {"string-copy", p_substring, 1, 3, 0},
    {"string-append", p_string_append, 0, -1, 0}, {"string->list", p_string_to_list, 1, 3, 0},
    {"list->string", p_list_to_string, 1, 1, 0}, {"string->vector", p_string_to_vector, 1, 3, 0},
    {"vector->string", p_vector_to_string, 1, 3, 0}, {"string-copy!", p_string_copy_to, 3, 5, 0},
    {"string-fill!", p_string_fill, 2, 4, 0}, {"string-upcase", p_string_upcase, 1, 1, 0},
    {"string-downcase", p_string_downcase, 1, 1, 0}, {"string-foldcase", p_string_foldcase, 1, 1, 0},
    {"string=?", p_seq, 1, -1, 0}, {"string<?", p_slt, 1, -1, 0}, {"string>?", p_sgt, 1, -1, 0},
    {"string<=?", p_sle, 1, -1, 0}, {"string>=?", p_sge, 1, -1, 0},
    {"string-ci=?", p_sieq, 1, -1, 0}, {"string-ci<?", p_silt, 1, -1, 0},
    {"string-ci>?", p_sigt, 1, -1, 0}, {"string-ci<=?", p_sile, 1, -1, 0},
    {"string-ci>=?", p_sige, 1, -1, 0}, {"string-hash", p_string_hash, 1, 1, 0},
    {"%string-search", p_string_search, 3, 3, 0},
    {"number->string", p_number_to_string, 1, 2, 0}, {"string->number", p_string_to_number, 1, 2, 0},
};
void init_text_prims(void);
void init_text_prims(void) { ADD_PRIMS(table); }
