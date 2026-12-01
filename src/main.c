/* Command line driver. */
#include <signal.h>
#include <stdlib.h>
#include <unistd.h>

#include "ast.h"
#include "jit.h"
#include "tools.h"

void runtime_init(size_t nursery);
Value run_core(const char *name, int n, const Value *args, bool *ok);
int repl(void);
extern char **program_argv;
extern int program_argc;

static void on_interrupt(int sig) {
  (void)sig;
  vm.interrupt = 1;
  vm.limit = NULL;
}

static int usage(FILE *out) {
  fputs("usage: quillwort [options] [file [arguments]]\n"
        "  -e EXPR            evaluate an expression and print it\n"
        "  --interp           use only the bytecode interpreter\n"
        "  --jit-threshold N  compile procedures after N weighted calls\n"
        "  --deopt-period N   force every Nth guard to fail (testing)\n"
        "  --gc-stress        collect at every safepoint and verify the heap\n"
        "  --gc-verify        verify the heap after every collection\n"
        "  --nursery KIB      nursery size (default 4096)\n"
        "  -O0                skip the AST optimiser\n"
        "  --debug            stop before the first call and step\n"
        "  --profile OUT.svg  write a flame graph\n"
        "  --emit-c OUT.c     translate the file to a C program\n"
        "  --stats            print collector and compiler counters at exit\n",
        out);
  return out == stderr ? 64 : 0;
}

int main(int argc, char **argv) {
  size_t nursery = 4096;
  const char *profile = NULL, *emit = NULL, *expr = NULL;
  bool debug = false, stress = false;
  vm.use_jit = true;
  int i = 1;
  for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++) {
    const char *a = argv[i], *next = i + 1 < argc ? argv[i + 1] : "";
    if (!strcmp(a, "--help")) return usage(stdout);
    if (!strcmp(a, "--interp")) vm.use_jit = false;
    else if (!strcmp(a, "--jit-threshold")) vm.jit_threshold = atoll(next), i++;
    else if (!strcmp(a, "--deopt-period")) vm.deopt_period = atoll(next), i++;
    else if (!strcmp(a, "--gc-stress")) stress = true;
    else if (!strcmp(a, "--gc-verify")) gc_verify_always = true;
    else if (!strcmp(a, "--nursery")) nursery = (size_t)atoll(next), i++;
    else if (!strcmp(a, "-O0")) opt_level = 0;
    else if (!strcmp(a, "--debug")) debug = true;
    else if (!strcmp(a, "--stats")) vm.stats = true;
    else if (!strcmp(a, "--profile")) profile = next, i++;
    else if (!strcmp(a, "--emit-c")) emit = next, i++;
    else if (!strcmp(a, "-e")) expr = next, i++;
    else return usage(stderr);
  }
  int64_t threshold = vm.jit_threshold, period = vm.deopt_period;
  runtime_init(nursery << 10);
  if (threshold) vm.jit_threshold = threshold;
  if (period) vm.deopt_countdown = period;
  program_argv = argv + i;
  program_argc = argc - i;
  if (stress) gc_stress = gc_verify_always = true, vm.limit = NULL;
  bool ok = true;
  if (emit) return emit_c(argv[i], emit) ? 0 : 1;
  if (expr) {
    Value r = run_core("%run-string", 2, (Value[]){cstr(expr), V_TRUE}, &ok);
    run_core("exit", 1, &r, &ok);
  }
  if (i >= argc) {
    signal(SIGINT, on_interrupt);
    return repl();
  }
  if (profile) profile_start(997);
  if (debug) debug_enable();
  Value r = run_core("%run-file", 1, (Value[]){cstr(argv[i])}, &ok);
  if (profile) {
    profile_stop();
    profile_write_svg(profile);
  }
  run_core("exit", 1, &r, &ok);
  return 1;
}
