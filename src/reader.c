/* Datum reader. Pairs read from source carry their position in a third word. */
#include <ctype.h>
#include <stdlib.h>

#include "number.h"

typedef struct Ctx {
  Port *p;
  Value labels;   /* alist of (n . datum) or V_FALSE */
  bool used_labels;
  int depth;
} Ctx;

enum { MAX_DEPTH = 10000 };

Value with_location(Value pair, uint32_t loc) {
  return MKOBJ(T_PAIR, car(pair), cdr(pair), mkfix(loc));
}

_Noreturn static void fail(Ctx *c, const char *msg) {
  char buf[160];
  snprintf(buf, sizeof buf, "%s (line %u, column %u)", msg, c->p->line, c->p->col);
  error_kind("read", "read", buf, V_NIL);
}

static bool delimiter(int32_t c) {
  return c < 0 || c == '(' || c == ')' || c == '"' || c == ';' || c == '|' ||
         uc_whitespace((uint32_t)c);
}

static Value read_item(Ctx *c);

static void skip_block_comment(Ctx *c) {
  int depth = 1;
  while (depth) {
    int32_t ch = port_read_char(c->p);
    if (ch < 0) fail(c, "unterminated block comment");
    if (ch == '|' && port_peek_char(c->p) == '#') port_read_char(c->p), depth--;
    else if (ch == '#' && port_peek_char(c->p) == '|') port_read_char(c->p), depth++;
  }
}

static int32_t skip_space(Ctx *c) {
  for (;;) {
    int32_t ch = port_peek_char(c->p);
    if (ch < 0) return ch;
    if (uc_whitespace((uint32_t)ch)) {
      port_read_char(c->p);
    } else if (ch == ';') {
      while (ch >= 0 && ch != '\n') ch = port_read_char(c->p);
    } else {
      return ch;
    }
  }
}

static int hex_escape(Ctx *c) {
  uint32_t v = 0;
  int n = 0;
  for (;;) {
    int32_t ch = port_read_char(c->p);
    if (ch == ';' && n) break;
    if (ch < 0 || ch > 127 || !isxdigit(ch)) fail(c, "bad hex escape");
    v = v * 16 + (uint32_t)(isdigit(ch) ? ch - '0' : (ch | 32) - 'a' + 10);
    if (++n > 8 || v > 0x10ffff) fail(c, "bad hex escape");
  }
  if (v >= 0xd800 && v < 0xe000) fail(c, "surrogate in hex escape");
  return (int)v;
}

/* body of a string or |symbol| up to the closing delimiter */
static void read_quoted(Ctx *c, int32_t close, StrBuf *b) {
  for (;;) {
    int32_t ch = port_read_char(c->p);
    if (ch < 0) free(b->p), fail(c, close == '"' ? "unterminated string" : "unterminated symbol");
    if (ch == close) return;
    if (ch != '\\') {
      sb_char(b, (uint32_t)ch);
      continue;
    }
    ch = port_read_char(c->p);
    switch (ch) {
      case 'n': sb_char(b, '\n'); break;
      case 't': sb_char(b, '\t'); break;
      case 'r': sb_char(b, '\r'); break;
      case 'a': sb_char(b, 7); break;
      case 'b': sb_char(b, 8); break;
      case 'x': case 'X': sb_char(b, (uint32_t)hex_escape(c)); break;
      case '\\': case '"': case '|': sb_char(b, (uint32_t)ch); break;
      default:
        /* line continuation: \ <ws>* newline <ws>* */
        while (ch == ' ' || ch == '\t') ch = port_read_char(c->p);
        if (ch == '\r' && port_peek_char(c->p) == '\n') ch = port_read_char(c->p);
        if (ch != '\n' || close != '"') fail(c, "unknown escape");
        while (port_peek_char(c->p) == ' ' || port_peek_char(c->p) == '\t') port_read_char(c->p);
    }
  }
}

/* a token of non-delimiters; |...| segments are included verbatim */
static void read_token(Ctx *c, StrBuf *b, bool *quoted) {
  *quoted = false;
  for (;;) {
    int32_t ch = port_peek_char(c->p);
    if (ch == '|') {
      port_read_char(c->p);
      *quoted = true;
      read_quoted(c, '|', b);
    } else if (delimiter(ch)) {
      return;
    } else {
      port_read_char(c->p);
      sb_char(b, c->p->fold ? uc_foldcase((uint32_t)ch) : (uint32_t)ch);
    }
  }
}

static Value read_atom(Ctx *c) {
  StrBuf b = {0};
  bool quoted;
  read_token(c, &b, &quoted);
  if (!quoted) {
    if (b.n == 1 && b.p[0] == '.') free(b.p), fail(c, "unexpected dot");
    Value v = parse_number(b.p ? b.p : "", b.n, 10);
    if (v != V_FALSE) {
      free(b.p);
      return v;
    }
  }
  return intern_string(sb_finish(&b));
}

static Value read_list(Ctx *c, uint32_t loc) {
  Value head = V_NIL, tail = V_NIL;
  for (;;) {
    int32_t ch = skip_space(c);
    if (ch < 0) fail(c, "unterminated list");
    uint32_t item_loc = LOC(c->p->line, c->p->col);
    if (ch == ')') {
      port_read_char(c->p);
      return head;
    }
    Value v = read_item(c);
    if (v == V_EMPTY) continue; /* comment or datum comment */
    if (v == V_DELETED) {       /* dot */
      if (head == V_NIL) fail(c, "unexpected dot");
      Value d;
      do {
        if (skip_space(c) == ')') fail(c, "missing datum after dot");
        d = read_item(c);
      } while (d == V_EMPTY);
      if (d == V_DELETED) fail(c, "unexpected dot");
      set_field(tail, 1, d);
      do ch = skip_space(c);
      while (ch >= 0 && ch != ')' && read_item(c) == V_EMPTY);
      if (port_read_char(c->p) != ')') fail(c, "more than one datum after dot");
      return head;
    }
    Value cell = with_location(cons(v, V_NIL), head == V_NIL ? loc : item_loc);
    if (head == V_NIL) head = cell;
    else set_field(tail, 1, cell);
    tail = cell;
  }
}

static Value read_char_literal(Ctx *c) {
  static const struct { const char *name; uint32_t c; } names[] = {
      {"alarm", 7}, {"backspace", 8}, {"delete", 127}, {"escape", 27}, {"newline", 10},
      {"null", 0}, {"return", 13}, {"space", 32}, {"tab", 9}, {"nul", 0}, {"linefeed", 10}};
  int32_t first = port_read_char(c->p);
  if (first < 0) fail(c, "unterminated character");
  StrBuf b = {0};
  sb_char(&b, (uint32_t)first);
  while (!delimiter(port_peek_char(c->p))) sb_char(&b, (uint32_t)port_read_char(c->p));
  uint32_t cp;
  if ((size_t)utf8_decode((uint8_t *)b.p, b.n, &cp) == b.n) {
    free(b.p);
    return mkchar(cp);
  }
  sb_write(&b, "", 1);
  if (b.p[0] == 'x' || b.p[0] == 'X') {
    char *end;
    unsigned long v = strtoul(b.p + 1, &end, 16);
    if (!*end && isxdigit((unsigned char)b.p[1]) && v <= 0x10ffff && !(v >= 0xd800 && v < 0xe000)) {
      free(b.p);
      return mkchar((uint32_t)v);
    }
  }
  for (size_t i = 0; i < sizeof names / sizeof names[0]; i++)
    if (!strcmp(b.p, names[i].name)) {
      free(b.p);
      return mkchar(names[i].c);
    }
  free(b.p);
  fail(c, "unknown character name");
}

static Value list_to_vector(Value l) {
  int64_t n = list_length(l);
  Value v = make_vector(n, V_FALSE);
  for (int64_t i = 0; i < n; i++, l = cdr(l)) obj(v)->f[i] = car(l);
  return v;
}

static Value read_bytevector(Ctx *c) {
  if (port_read_char(c->p) != '8' || port_read_char(c->p) != '(') fail(c, "bad bytevector");
  Value l = read_list(c, 0);
  int64_t n = list_length(l);
  if (n < 0) fail(c, "bad bytevector");
  Value b = make_bytes(n);
  for (int64_t i = 0; i < n; i++, l = cdr(l)) {
    if (!is_fix(car(l)) || fix(car(l)) < 0 || fix(car(l)) > 255) fail(c, "bad byte");
    bytes_data(b)[i] = (uint8_t)fix(car(l));
  }
  return b;
}

/* replace label placeholders (boxes) by the labelled data */
static Value patch(Value v, Value visited) {
  if (has_type(v, T_BOX)) return obj(v)->f[0];
  if (!is_pair(v) && !is_vector(v)) return v;
  Value head = v;
  while (is_pair(v) || is_vector(v)) {
    if (table_find(visited, v)) return head;
    table_set(visited, v, V_TRUE);
    if (is_vector(v)) {
      for (uint32_t i = 0; i < obj(v)->size; i++) set_field(v, (int)i, patch(obj(v)->f[i], visited));
      return head;
    }
    set_field(v, 0, patch(car(v), visited));
    if (has_type(cdr(v), T_BOX)) {
      set_field(v, 1, obj(cdr(v))->f[0]);
      return head;
    }
    if (is_vector(cdr(v))) patch(cdr(v), visited);
    v = cdr(v);
  }
  return head;
}

static Value read_label(Ctx *c, int32_t first) {
  int64_t n = first - '0';
  int32_t ch;
  while ((ch = port_read_char(c->p)) >= '0' && ch <= '9')
    if (n < 1000000000) n = n * 10 + (ch - '0');
  if (ch == '#') {
    for (Value l = c->labels; l != V_NIL; l = cdr(l))
      if (car(car(l)) == mkfix(n)) return cdr(car(l));
    fail(c, "undefined datum label");
  }
  if (ch != '=') fail(c, "bad datum label");
  Value box = MKOBJ(T_BOX, V_UNBOUND);
  c->labels = cons(cons(mkfix(n), box), c->labels);
  c->used_labels = true;
  Value v;
  do {
    if (skip_space(c) < 0) fail(c, "missing datum after label");
    v = read_item(c);
  } while (v == V_EMPTY);
  if (v == box || v == V_DELETED) fail(c, "bad datum label");
  set_field(box, 0, v);
  return v;
}

static Value read_hash(Ctx *c) {
  port_read_char(c->p);
  int32_t ch = port_peek_char(c->p);
  switch (ch) {
    case '(': {
      port_read_char(c->p);
      Value l = read_list(c, 0);
      if (list_length(l) < 0) fail(c, "bad vector");
      return list_to_vector(l);
    }
    case '\\': port_read_char(c->p); return read_char_literal(c);
    case '|': port_read_char(c->p); skip_block_comment(c); return V_EMPTY;
    case ';': {
      port_read_char(c->p);
      Value v;
      do {
        ch = skip_space(c);
        if (ch < 0 || ch == ')') fail(c, "missing datum after #;");
        v = read_item(c);
      } while (v == V_EMPTY);
      return V_EMPTY;
    }
    case 'u': port_read_char(c->p); return read_bytevector(c);
    default: break;
  }
  if (ch >= '0' && ch <= '9') {
    port_read_char(c->p);
    return read_label(c, ch);
  }
  StrBuf b = {0};
  bool quoted;
  sb_char(&b, '#');
  read_token(c, &b, &quoted);
  sb_write(&b, "", 1);
  Value v = V_UNBOUND;
  if (!strcmp(b.p, "#t") || !strcmp(b.p, "#true")) v = V_TRUE;
  else if (!strcmp(b.p, "#f") || !strcmp(b.p, "#false")) v = V_FALSE;
  else if (!strcmp(b.p, "#!fold-case")) c->p->fold = true, v = V_EMPTY;
  else if (!strcmp(b.p, "#!no-fold-case")) c->p->fold = false, v = V_EMPTY;
  else if (!strcmp(b.p, "#!eof")) v = V_EOF;
  else if (strchr("xXbBoOdDeEiI", b.p[1]) && b.p[1]) {
    v = parse_number(b.p, b.n - 1, 10);
    if (v == V_FALSE) v = V_UNBOUND;
  }
  free(b.p);
  if (v == V_UNBOUND) fail(c, "unknown # syntax");
  return v;
}

static Value read_quotation(Ctx *c, const char *name, uint32_t loc) {
  Value v;
  do {
    if (skip_space(c) < 0) fail(c, "missing datum after quotation");
    v = read_item(c);
  } while (v == V_EMPTY);
  if (v == V_DELETED) fail(c, "unexpected dot");
  return with_location(cons(intern(name), cons(v, V_NIL)), loc);
}

/* V_EMPTY: nothing (a comment); V_DELETED: a lone dot */
static Value read_item(Ctx *c) {
  if (++c->depth > MAX_DEPTH) fail(c, "datum nested too deeply");
  int32_t ch = port_peek_char(c->p);
  uint32_t loc = LOC(c->p->line, c->p->col);
  Value v;
  switch (ch) {
    case '(': port_read_char(c->p); v = read_list(c, loc); break;
    case ')': port_read_char(c->p); fail(c, "unexpected )");
    case '\'': port_read_char(c->p); v = read_quotation(c, "quote", loc); break;
    case '`': port_read_char(c->p); v = read_quotation(c, "quasiquote", loc); break;
    case ',':
      port_read_char(c->p);
      if (port_peek_char(c->p) == '@') {
        port_read_char(c->p);
        v = read_quotation(c, "unquote-splicing", loc);
      } else {
        v = read_quotation(c, "unquote", loc);
      }
      break;
    case '"': {
      port_read_char(c->p);
      StrBuf b = {0};
      read_quoted(c, '"', &b);
      v = sb_finish(&b);
      obj(v)->flags |= F_IMMUTABLE;
      break;
    }
    case '#': v = read_hash(c); break;
    case '.': {
      port_read_char(c->p);
      int32_t next = port_peek_char(c->p);
      if (delimiter(next)) {
        v = V_DELETED;
        break;
      }
      StrBuf b = {0};
      bool quoted;
      sb_char(&b, '.');
      read_token(c, &b, &quoted);
      v = quoted ? V_FALSE : parse_number(b.p, b.n, 10);
      if (v == V_FALSE) v = intern_string(sb_finish(&b));
      else free(b.p);
      break;
    }
    default: v = read_atom(c);
  }
  c->depth--;
  return v;
}

Value read_datum(Port *p) {
  Ctx c = {p, V_NIL, false, 0};
  Value v;
  do {
    if (skip_space(&c) < 0) return V_EOF;
    v = read_item(&c);
  } while (v == V_EMPTY);
  if (v == V_DELETED) fail(&c, "unexpected dot");
  return c.used_labels ? patch(v, make_table(TABLE_EQ)) : v;
}
