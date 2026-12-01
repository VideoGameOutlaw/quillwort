/* Read-eval-print loop. */
#include <stdlib.h>
#include <unistd.h>

#include "ast.h"
#include "tools.h"

Value run_core(const char *name, int n, const Value *args, bool *ok);

/* Does the text hold only complete data? Negative: too many closing parens. */
static int open_parens(const char *s, size_t n) {
  int depth = 0;
  for (size_t i = 0; i < n; i++) {
    if (s[i] == ';') {
      while (i < n && s[i] != '\n') i++;
    } else if (s[i] == '"') {
      for (i++; i < n && s[i] != '"'; i++)
        if (s[i] == '\\') i++;
      if (i >= n) return depth + 1;
    } else if (s[i] == '#' && i + 2 < n && s[i + 1] == '\\') {
      i += 2;
    } else {
      depth += s[i] == '(' ? 1 : s[i] == ')' ? -1 : 0;
    }
  }
  return depth;
}

static char *plain_line(const char *prompt) {
  fputs(prompt, stdout);
  fflush(stdout);
  StrBuf b = {0};
  int c;
  while ((c = getchar()) != EOF && c != '\n') {
    char ch = (char)c;
    sb_write(&b, &ch, 1);
  }
  if (c == EOF && !b.n) return NULL;
  sb_write(&b, "", 1);
  return b.p;
}

int repl(void) {
  bool tty = isatty(0) && isatty(1), ok;
  if (tty) puts("Quillwort Scheme. Tab completes, ^D leaves.");
  StrBuf text = {0};
  for (;;) {
    const char *prompt = text.n ? ". " : "> ";
    char *line = tty ? line_edit(prompt) : plain_line(tty ? prompt : "");
    if (!line) break;
    if (*line) line_history_add(line);
    sb_puts(&text, line);
    sb_puts(&text, "\n");
    free(line);
    if (open_parens(text.p, text.n) > 0) continue;
    run_core("%run-string", 2, (Value[]){string_from_utf8(text.p, text.n), V_TRUE}, &ok);
    fflush(stdout);
    text.n = 0;
  }
  free(text.p);
  Value zero = mkfix(0);
  run_core("exit", 1, &zero, &ok);
  return 0;
}
