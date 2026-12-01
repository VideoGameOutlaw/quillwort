/* Source level debugger: code compiled in debug mode carries STEP instructions
 * before calls; each one gives this file a chance to stop and take commands. */
#include <stdlib.h>

#include "ast.h"
#include "tools.h"

bool debug_stepping;
static int next_depth = -1; /* stop when the stack is at most this deep */
static uint32_t breakpoints[64];
static int nbreak;

void debug_enable(void) {
  debug_code = true;
  opt_level = 0; /* keep every call and variable visible */
  debug_stepping = true;
  vm.use_jit = false;
  fputs("debugger: s step, n next, c continue, b LINE, l locals, bt backtrace, w where, q quit\n", stderr);
}

static void count_frame(Code *c, int pc, Value *fp, void *ctx) {
  (void)c, (void)pc, (void)fp;
  ++*(int *)ctx;
}
static int stack_depth(void) {
  int n = 0;
  vm_walk(count_frame, &n);
  return n;
}

static void show_place(Code *c, int pc) {
  char *name = value_to_cstr(c->name == V_FALSE ? intern("toplevel") : c->name, false);
  char *file = value_to_cstr(c->file, false);
  fprintf(stderr, "%s at %s:%u:%u\n", name, file, c->lines[pc] >> 12, c->lines[pc] & 4095);
  if (c->file != V_FALSE) {
    FILE *f = fopen(file, "r");
    char line[512];
    for (uint32_t i = 0; f && i < c->lines[pc] >> 12; i++)
      if (!fgets(line, sizeof line, f)) line[0] = 0;
    if (f) {
      fprintf(stderr, "  %s", line);
      fclose(f);
    }
  }
  free(name);
  free(file);
}
static void print_frame(Code *c, int pc, Value *fp, void *ctx) {
  (void)fp, (void)ctx;
  if (pc >= 0 && c->file != V_FALSE) show_place(c, pc);
}

static void show_locals(Code *c, int pc, Value *fp) {
  const uint64_t *live;
  if (!code_live_at(c, pc, &live)) return;
  for (int s = 3; s < c->nslots; s++) {
    if (!c->local_names || c->local_names[s] == V_FALSE) continue;
    if (!(live[s / 64] >> (s % 64) & 1)) continue;
    Value v = fp[s];
    if (has_type(v, T_BOX)) v = obj(v)->f[0];
    char *n = value_to_cstr(c->local_names[s], false), *t = value_to_cstr(v, true);
    fprintf(stderr, "  %s = %s\n", n, t);
    free(n);
    free(t);
  }
}

void debug_step(Code *c, int pc, Value *fp) {
  uint32_t line = c->lines[pc] >> 12;
  bool stop = debug_stepping;
  if (!stop && next_depth >= 0 && stack_depth() <= next_depth) stop = true;
  for (int i = 0; i < nbreak; i++) stop |= breakpoints[i] == line;
  if (!stop) return;
  debug_stepping = false;
  next_depth = -1;
  fflush(stdout);
  show_place(c, pc);
  char cmd[256];
  for (;;) {
    fputs("debug> ", stderr);
    if (!fgets(cmd, sizeof cmd, stdin) || cmd[0] == 'q') {
      fflush(stdout);
      exit(1);
    }
    switch (cmd[0]) {
      case 's': case '\n': debug_stepping = true; return;
      case 'n': next_depth = stack_depth(); return;
      case 'c': return;
      case 'l': show_locals(c, pc, fp); break;
      case 'w': show_place(c, pc); break;
      case 'b':
        if (cmd[1] == 't') {
          show_place(c, pc);
          vm_walk(print_frame, NULL);
        } else if (nbreak < 64) {
          breakpoints[nbreak++] = (uint32_t)atoi(cmd + 1);
        }
        break;
      default: fputs("commands: s n c l w b LINE bt q\n", stderr);
    }
  }
}
