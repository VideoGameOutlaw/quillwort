/* Sampling profiler: SIGPROF asks for a safepoint, where the stack is walked
 * precisely and merged into a call tree drawn as a flame graph. */
#include <signal.h>
#include <stdlib.h>
#include <sys/time.h>

#include "tools.h"

typedef struct Site {
  char *name;
  uint64_t total;
  struct Site *child, *next;
} Site;

static Site root;
static bool running;

static void on_tick(int sig) {
  (void)sig;
  vm.profile_tick = 1;
  vm.limit = NULL;
}

static void set_timer(int hz) {
  struct itimerval t = {{0, hz ? 1000000 / hz : 0}, {0, hz ? 1000000 / hz : 0}};
  setitimer(ITIMER_PROF, &t, NULL);
}

void profile_start(int hz) {
  signal(SIGPROF, on_tick);
  running = true;
  set_timer(hz);
}
void profile_stop(void) {
  if (running) set_timer(0);
  running = false;
}

enum { MAX_FRAMES = 4096 };
typedef struct Stack { char *names[MAX_FRAMES]; bool boot[MAX_FRAMES]; int n; } Stack;

static char *site_name(Code *c, int pc) {
  StrBuf b = {0};
  if (c->name != V_FALSE) print_value(&b, c->name, false, PRINT_SIMPLE);
  else if (pc >= 0 && c->lines[0] && c->file != V_FALSE) sb_printf(&b, "lambda:%u", c->lines[0] >> 12);
  else sb_puts(&b, "toplevel");
  sb_write(&b, "", 1);
  return b.p;
}
static void push(Code *c, int pc, Value *fp, void *ctx) {
  (void)fp;
  Stack *s = ctx;
  if (s->n == MAX_FRAMES) return;
  char *file = c->file == V_FALSE ? NULL : value_to_cstr(c->file, false);
  s->boot[s->n] = !file || !strcmp(file, "prelude.scm");
  s->names[s->n++] = site_name(c, pc);
  free(file);
}

static Site *child_of(Site *s, const char *name) {
  Site **p = &s->child;
  for (; *p; p = &(*p)->next)
    if (!strcmp((*p)->name, name)) return *p;
  *p = calloc(1, sizeof **p);
  (*p)->name = strdup(name);
  return *p;
}

void profile_sample(void) {
  vm.profile_tick = 0;
  static Stack s;
  s.n = 0;
  if (is_closure(vm.fp[2])) push(closure_code(vm.fp[2]), 0, NULL, &s);
  vm_walk(push, &s);
  Site *at = &root;
  root.total++;
  while (s.n && s.boot[s.n - 1]) free(s.names[--s.n]); /* the loader */
  for (int i = s.n; i-- > 0;) {
    if (!at->name || strcmp(at->name, s.names[i])) { /* direct recursion is one box */
      at = child_of(at, s.names[i]);
      at->total++;
    }
    free(s.names[i]);
  }
}

static int depth_of(Site *s) {
  int d = 0;
  for (Site *c = s->child; c; c = c->next)
    if (c->total * 400 >= root.total) {
      int k = depth_of(c);
      if (k > d) d = k;
    }
  return d + 1;
}

static void escape(FILE *f, const char *s, int limit) {
  for (int n = 0; *s && n < limit; s++, n++)
    if (*s == '<') fputs("&lt;", f);
    else if (*s == '>') fputs("&gt;", f);
    else if (*s == '&') fputs("&amp;", f);
    else fputc(*s, f);
}

static void draw(FILE *f, Site *s, double x, double width, int level, int height) {
  static const char *const fills[] = {"#e0704a", "#e68a4f", "#eaa257", "#d95f4b", "#eeb866", "#cf5546"};
  if (s != &root) {
    unsigned h = 5381;
    for (const char *p = s->name; *p; p++) h = h * 33 + (unsigned char)*p;
    double y = height - 18.0 * level - 8;
    double pct = 100.0 * (double)s->total / (double)root.total;
    fprintf(f, "<g><title>");
    escape(f, s->name, 80);
    fprintf(f, " %.1f%%</title><rect x=\"%.1f\" y=\"%.1f\" width=\"%.1f\" height=\"17\" rx=\"2\" fill=\"%s\"/>",
            pct, x, y, width > 0.6 ? width - 0.5 : width, fills[h % 6]);
    if (width > 34) {
      fprintf(f, "<text x=\"%.1f\" y=\"%.1f\">", x + 4, y + 12.5);
      escape(f, s->name, (int)((width - 6) / 6.7));
      fprintf(f, "</text>");
    }
    fprintf(f, "</g>\n");
  }
  /* self time sits to the right of the children */
  for (Site *c = s->child; c; c = c->next) {
    double w = width * (double)c->total / (double)(s->total ? s->total : 1);
    if (w >= 1) draw(f, c, x, w, level + 1, height);
    x += w;
  }
}

void profile_write_svg(const char *path) {
  FILE *f = fopen(path, "w");
  if (!f) {
    fprintf(stderr, "quillwort: cannot write %s\n", path);
    return;
  }
  int height = depth_of(&root) * 18 + 40;
  fprintf(f, "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 1000 %d\" font-family=\"ui-monospace, Menlo, monospace\" font-size=\"11\">\n"
             "<rect width=\"1000\" height=\"%d\" fill=\"#fbf7f0\"/><text x=\"10\" y=\"18\" fill=\"#333\">%llu samples</text>\n",
          height, height, (unsigned long long)root.total);
  if (root.total) draw(f, &root, 10, 980, 0, height);
  fputs("</svg>\n", f);
  fclose(f);
}
