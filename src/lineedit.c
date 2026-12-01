/* Line editor: raw terminal, history, completion, highlighting, paren match. */
#include <ctype.h>
#include <stdlib.h>
#include <termios.h>
#include <unistd.h>

#include "ast.h"
#include "tools.h"

static char **history;
static int nhistory;

void line_history_add(const char *line) {
  if (!*line || (nhistory && !strcmp(history[nhistory - 1], line))) return;
  history = realloc(history, (size_t)(nhistory + 1) * sizeof *history);
  history[nhistory++] = strdup(line);
}

static bool delim(int c) { return !c || isspace(c) || strchr("()'`,\";", c); }

/* offset of the parenthesis matching the one at `at`, or -1 */
static long match_paren(const char *s, size_t n, long at) {
  int dir = s[at] == '(' ? 1 : -1, depth = 0;
  for (long i = at; i >= 0 && i < (long)n; i += dir) {
    if (i >= 2 && s[i - 1] == '\\' && s[i - 2] == '#') continue;
    depth += s[i] == '(' ? 1 : s[i] == ')' ? -1 : 0;
    if (!depth) return i;
  }
  return -1;
}

static const char *token_colour(const char *s, size_t n, bool head) {
  static const char *const forms[] = {"define", "lambda", "let", "let*", "letrec", "if", "cond", "case",
    "begin", "set!", "do", "and", "or", "when", "unless", "define-syntax", "syntax-rules", "import",
    "define-record-type", "guard", "parameterize", "delay", "quote", "define-values", "let-values"};
  if (isdigit((unsigned char)s[0]) || (strchr("+-.", s[0]) && n > 1 && isdigit((unsigned char)s[1]))) return "\x1b[35m";
  if (s[0] == '#') return "\x1b[36m";
  for (size_t i = 0; head && i < sizeof forms / sizeof forms[0]; i++)
    if (strlen(forms[i]) == n && !memcmp(forms[i], s, n)) return "\x1b[1;34m";
  return NULL;
}

void highlight(StrBuf *out, const char *s, size_t n, long cursor) {
  long m1 = -1, m2 = -1;
  if (cursor > 0 && s[cursor - 1] == ')') m1 = cursor - 1, m2 = match_paren(s, n, m1);
  bool head = false;
  for (size_t i = 0; i < n;) {
    size_t j = i + 1;
    const char *colour = NULL;
    if (s[i] == '"') {
      while (j < n && s[j] != '"') j += s[j] == '\\' && j + 1 < n ? 2 : 1;
      if (j < n) j++;
      colour = "\x1b[32m";
    } else if (s[i] == ';') {
      j = n;
      colour = "\x1b[90m";
    } else if (s[i] == '(' || s[i] == ')') {
      if (m2 >= 0 && ((long)i == m1 || (long)i == m2)) colour = "\x1b[1;7m";
      else colour = "\x1b[90m";
    } else if (!delim((unsigned char)s[i])) {
      if (s[i] == '#' && j < n && s[j] == '\\') j += 2;
      while (j < n && !delim((unsigned char)s[j])) j++;
      colour = token_colour(s + i, j - i, head);
    }
    if (colour) sb_puts(out, colour);
    sb_write(out, s + i, j - i);
    if (colour) sb_puts(out, "\x1b[0m");
    head = s[i] == '(';
    i = j;
  }
}

typedef struct Edit { char buf[4096]; size_t n, pos; const char *prompt; } Edit;

static void refresh(Edit *e) {
  StrBuf b = {0};
  sb_puts(&b, "\r\x1b[K");
  sb_puts(&b, e->prompt);
  highlight(&b, e->buf, e->n, (long)e->pos);
  sb_puts(&b, "\r");
  size_t cells = 0; /* count code points, not bytes */
  for (size_t i = 0; i < e->pos; i++) cells += (e->buf[i] & 0xc0) != 0x80;
  if (strlen(e->prompt) + cells) sb_printf(&b, "\x1b[%zuC", strlen(e->prompt) + cells);
  if (write(1, b.p, b.n) < 0) { /* terminal gone: the next read reports it */ }
  free(b.p);
}
static void insert(Edit *e, const char *s, size_t n) {
  if (e->n + n >= sizeof e->buf) return;
  memmove(e->buf + e->pos + n, e->buf + e->pos, e->n - e->pos);
  memcpy(e->buf + e->pos, s, n);
  e->n += n;
  e->pos += n;
}
static void erase(Edit *e, size_t from, size_t to) {
  memmove(e->buf + from, e->buf + to, e->n - to);
  e->n -= to - from;
  e->pos = from;
}
static void set_line(Edit *e, const char *s) {
  e->n = e->pos = strlen(s) < sizeof e->buf ? strlen(s) : 0;
  memcpy(e->buf, s, e->n);
}
static size_t prev_char(Edit *e) {
  size_t p = e->pos;
  if (p) p--;
  while (p && (e->buf[p] & 0xc0) == 0x80) p--;
  return p;
}
static size_t next_char(Edit *e) {
  size_t p = e->pos;
  if (p < e->n) p++;
  while (p < e->n && (e->buf[p] & 0xc0) == 0x80) p++;
  return p;
}

/* complete the symbol before the cursor from the names bound at the REPL */
static void complete(Edit *e) {
  size_t start = e->pos;
  while (start && !delim((unsigned char)e->buf[start - 1])) start--;
  size_t n = e->pos - start;
  if (!n) return insert(e, "  ", 2);
  char best[256] = "";
  int count = 0;
  StrBuf list = {0};
  for (Value s = all_symbols(); s != V_NIL; s = cdr(s)) {
    if (env_lookup(repl_env(), cdr(car(s))) == V_FALSE) continue;
    size_t len;
    char *name = string_to_utf8(car(car(s)), &len);
    if (len >= n && len < sizeof best && !memcmp(name, e->buf + start, n)) {
      if (!count++) strcpy(best, name);
      size_t k = 0;
      while (best[k] && best[k] == name[k]) k++;
      best[k] = 0;
      sb_printf(&list, "%s  ", name);
    }
    free(name);
  }
  if (count > 1 && strlen(best) == n) {
    if (write(1, "\r\n", 2) < 0 || write(1, list.p, list.n) < 0 || write(1, "\r\n", 2) < 0) { /* ignored */ }
  } else if (count) {
    insert(e, best + n, strlen(best) - n);
  }
  free(list.p);
}

/* Returns a malloc'd line, or NULL at end of input. */
char *line_edit(const char *prompt) {

  struct termios saved, raw;
  if (tcgetattr(0, &saved)) return NULL;
  raw = saved;
  raw.c_lflag &= (tcflag_t) ~(ECHO | ICANON | ISIG | IEXTEN);
  raw.c_iflag &= (tcflag_t) ~(IXON | ICRNL);
  tcsetattr(0, TCSADRAIN, &raw);
  Edit e = {.prompt = prompt};
  int hist = nhistory;
  char *result = NULL;
  for (;;) {
    refresh(&e);
    char c;
    if (read(0, &c, 1) <= 0) break;
    if (c == '\r' || c == '\n') {
      e.buf[e.n] = 0;
      result = strdup(e.buf);
      break;
    }
    if (c == 3) { /* ^C: start over */
      e.n = e.pos = 0;
      result = strdup("");
      break;
    }
    if (c == 4 && e.n == 0) break;
    switch (c) {
      case 1: e.pos = 0; break;
      case 5: e.pos = e.n; break;
      case 2: e.pos = prev_char(&e); break;
      case 6: e.pos = next_char(&e); break;
      case 4: { size_t p = e.pos, q = next_char(&e); erase(&e, p, q); break; }
      case 11: e.n = e.pos; break;
      case 21: erase(&e, 0, e.pos); break;
      case 23: {
        size_t p = e.pos;
        while (p && isspace((unsigned char)e.buf[p - 1])) p--;
        while (p && !delim((unsigned char)e.buf[p - 1])) p--;
        erase(&e, p, e.pos);
        break;
      }
      case 9: complete(&e); break;
      case 8: case 127: { size_t p = prev_char(&e); erase(&e, p, e.pos); break; }
      case 16: case 14: case 27: {
        char seq[2] = {0, c == 16 ? 'A' : 'B'};
        if (c == 27 && (read(0, seq, 1) <= 0 || read(0, seq + 1, 1) <= 0)) break;
        if (seq[1] == 'A' && hist > 0) set_line(&e, history[--hist]);
        if (seq[1] == 'B' && hist < nhistory) set_line(&e, ++hist < nhistory ? history[hist] : "");
        if (seq[1] == 'C') e.pos = next_char(&e);
        if (seq[1] == 'D') e.pos = prev_char(&e);
        if (seq[1] == 'H') e.pos = 0;
        if (seq[1] == 'F') e.pos = e.n;
        break;
      }
      default:
        if ((unsigned char)c >= 32) insert(&e, &c, 1);
    }
  }
  tcsetattr(0, TCSADRAIN, &saved);
  if (write(1, "\r\n", 2) < 0) { /* ignored */ }
  return result;
}
