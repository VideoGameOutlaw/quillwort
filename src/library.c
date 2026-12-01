/* define-library, import sets, and the primitives that compile and load. */
#include <stdlib.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "ast.h"
#include "embedded.h"
#include "syntax.h"
#include "tools.h"

static Value libraries = V_NIL; /* alist: name -> environment */
static Value user_env = V_FALSE, boot_forms = V_NIL;
static int compile_depth;
char **program_argv;
int program_argc;

Value compile_form(Value form, Value env);

static Value find_library(Value name) {
  for (Value l = libraries; l != V_NIL; l = cdr(l))
    if (equal(car(car(l)), name)) return cdr(car(l));
  return V_FALSE;
}

static Value read_all(Value port) {
  Value out = V_NIL, v;
  while ((v = read_datum(port_of(port))) != V_EOF) out = cons(v, out);
  return reverse_list(out);
}

Value read_file_forms(const char *path, bool fold_case) {
  FILE *f = fopen(path, "rb");
  if (!f) error_kind("file", "open", "cannot open file", LIST(cstr(path)));
  StrBuf b = {0};
  char buf[8192];
  size_t n;
  while ((n = fread(buf, 1, sizeof buf, f)) > 0) sb_write(&b, buf, n);
  fclose(f);
  size_t skip = 0;
  if (b.n > 2 && b.p[0] == '#' && b.p[1] == '!' && b.p[2] != 'f' && b.p[2] != 'e')
    while (skip < b.n && b.p[skip] != '\n') skip++; /* script line */
  Value port = open_input_bytes(b.p ? b.p + skip : "", b.n - skip);
  port_of(port)->fold = fold_case;
  free(b.p);
  return read_all(port);
}

/* (srfi 1) -> "srfi-1", (foo bar) -> "foo/bar" */
static void library_path(Value name, char sep, StrBuf *b) {
  for (Value n = name; is_pair(n); n = cdr(n)) {
    if (n != name) sb_char(b, (uint32_t)sep);
    print_value(b, car(n), false, PRINT_SIMPLE);
  }
}

static const Embedded *embedded_library(Value name) {
  StrBuf b = {0};
  library_path(name, '-', &b);
  sb_write(&b, ".scm", 5);
  const Embedded *e = embedded;
  while (e->name && strcmp(e->name, b.p)) e++;
  free(b.p);
  return e->name ? e : NULL;
}

static bool library_file(Value name, char *out, size_t size) {
  static const char *const roots[] = {".", "lib"};
  StrBuf b = {0};
  library_path(name, '/', &b);
  sb_write(&b, "", 1);
  bool ok = false;
  for (int i = 0; i < 2 && !ok; i++) {
    snprintf(out, size, "%s/%s.sld", roots[i], b.p);
    ok = access(out, R_OK) == 0;
  }
  free(b.p);
  return ok;
}

bool library_exists(Value name) {
  char path[512];
  return find_library(name) != V_FALSE || embedded_library(name) || library_file(name, path, sizeof path);
}

bool feature_holds(Value req) {
  if (is_symbol(req)) {
    static const char *const list[] = {"r7rs", "quillwort", "exact-closed", "exact-complex", "ieee-float",
                                       "full-unicode", "ratios", "else"};
    for (size_t i = 0; i < sizeof list / sizeof list[0]; i++)
      if (req == intern(list[i])) return true;
    return false;
  }
  if (!is_pair(req)) return false;
  if (car(req) == intern("library")) return is_pair(cdr(req)) && library_exists(cadr(req));
  if (car(req) == intern("not")) return is_pair(cdr(req)) && !feature_holds(cadr(req));
  bool all = car(req) == intern("and");
  for (Value l = cdr(req); is_pair(l); l = cdr(l))
    if (feature_holds(car(l)) != all) return !all;
  return all;
}

/* --- import sets ------------------------------------------------------------------- */
typedef struct Loads { Node *nodes[64]; int n; } Loads;

static Value load_library(Value name, Loads *loads) {
  Value env = find_library(name);
  if (env != V_FALSE) return env;
  const Embedded *e = embedded_library(name);
  char path[512];
  Value forms;
  Value saved = current_file;
  if (e) {
    current_file = cstr(e->name);
    forms = read_all(open_input_bytes(e->text, e->size));
  } else if (library_file(name, path, sizeof path)) {
    current_file = cstr(path);
    forms = read_file_forms(path, false);
  } else {
    error_kind("syntax", "import", "library not found", LIST(name));
  }
  for (; forms != V_NIL; forms = cdr(forms)) {
    Node *n = expand_library(car(forms));
    if (loads->n == 64) error_kind("syntax", "import", "too many libraries", V_NIL);
    loads->nodes[loads->n++] = n;
  }
  current_file = saved;
  env = find_library(name);
  if (env == V_FALSE) error_kind("syntax", "import", "file does not define the library", LIST(name));
  return env;
}

static bool is_modifier(Value set, const char *name) {
  return is_pair(set) && car(set) == intern(name) && is_pair(cdr(set)) && is_pair(cadr(set));
}

static Value find_name(Value alist, Value sym) {
  for (; alist != V_NIL; alist = cdr(alist))
    if (car(car(alist)) == sym) return car(alist);
  error_kind("syntax", "import", "name is not exported", LIST(sym));
}

/* alist of (symbol . denotation) */
static Value import_set(Value set, Loads *loads) {
  if (list_length(set) < 1) error_kind("syntax", "import", "bad import set", LIST(set));
  Value out = V_NIL;
  if (is_modifier(set, "only")) {
    Value in = import_set(cadr(set), loads);
    for (Value l = cddr(set); l != V_NIL; l = cdr(l)) out = cons(find_name(in, car(l)), out);
    return out;
  }
  if (is_modifier(set, "except")) {
    Value in = import_set(cadr(set), loads);
    for (Value l = cddr(set); l != V_NIL; l = cdr(l)) find_name(in, car(l));
    for (; in != V_NIL; in = cdr(in)) {
      bool drop = false;
      for (Value l = cddr(set); l != V_NIL; l = cdr(l)) drop |= car(l) == car(car(in));
      if (!drop) out = cons(car(in), out);
    }
    return out;
  }
  if (is_modifier(set, "prefix")) {
    for (Value in = import_set(cadr(set), loads); in != V_NIL; in = cdr(in)) {
      StrBuf b = {0};
      print_value(&b, caddr(set), false, PRINT_SIMPLE);
      print_value(&b, car(car(in)), false, PRINT_SIMPLE);
      out = cons(cons(intern_string(sb_finish(&b)), cdr(car(in))), out);
    }
    return out;
  }
  if (is_modifier(set, "rename")) {
    Value in = import_set(cadr(set), loads);
    for (Value l = cddr(set); l != V_NIL; l = cdr(l)) {
      if (list_length(car(l)) != 2) error_kind("syntax", "import", "bad rename", LIST(car(l)));
      find_name(in, car(car(l)));
    }
    for (; in != V_NIL; in = cdr(in)) {
      Value name = car(car(in));
      for (Value l = cddr(set); l != V_NIL; l = cdr(l))
        if (car(car(l)) == name) {
          name = cadr(car(l));
          break;
        }
      out = cons(cons(name, cdr(car(in))), out);
    }
    return out;
  }
  Value env = load_library(set, loads);
  return obj(env)->f[2];
}

static void import_into(Value sets, Value env, Loads *loads) {
  if (list_length(sets) < 0) error_kind("syntax", "import", "bad import", LIST(sets));
  for (; sets != V_NIL; sets = cdr(sets))
    for (Value l = import_set(car(sets), loads); l != V_NIL; l = cdr(l))
      env_bind(env, car(car(l)), cdr(car(l)));
}

Node *expand_import(Value sets, Value env) {
  Loads loads = {.n = 0};
  import_into(sets, env, &loads);
  return node_seq(loads.n, loads.nodes, 0);
}

Value repl_env(void) { return user_env; }

/* --- define-library ------------------------------------------------------------------- */
typedef struct Lib { Value env, exports, body; Loads loads; } Lib;

static void declarations(Lib *lib, Value decls, int depth) {
  if (depth > 20) error_kind("syntax", "define-library", "declarations nested too deeply", V_NIL);
  for (; is_pair(decls); decls = cdr(decls)) {
    Value d = car(decls);
    if (list_length(d) < 1) error_kind("syntax", "define-library", "bad declaration", LIST(d));
    Value head = car(d);
    if (head == intern("export")) {
      for (Value e = cdr(d); e != V_NIL; e = cdr(e)) lib->exports = cons(car(e), lib->exports);
    } else if (head == intern("import")) {
      import_into(cdr(d), lib->env, &lib->loads);
    } else if (head == intern("begin")) {
      for (Value b = cdr(d); b != V_NIL; b = cdr(b)) lib->body = cons(car(b), lib->body);
    } else if (head == intern("include") || head == intern("include-ci") ||
               head == intern("include-library-declarations")) {
      for (Value f = cdr(d); f != V_NIL; f = cdr(f)) {
        if (!is_string(car(f))) error_kind("syntax", "define-library", "bad include", LIST(d));
        char *path = string_to_utf8(car(f), NULL);
        Value forms = read_file_forms(path, head == intern("include-ci"));
        free(path);
        if (head == intern("include-library-declarations")) declarations(lib, forms, depth + 1);
        else
          for (; forms != V_NIL; forms = cdr(forms)) lib->body = cons(car(forms), lib->body);
      }
    } else if (head == intern("cond-expand")) {
      for (Value c = cdr(d); is_pair(c); c = cdr(c))
        if (is_pair(car(c)) && feature_holds(car(car(c)))) {
          declarations(lib, cdr(car(c)), depth + 1);
          break;
        }
    } else {
      error_kind("syntax", "define-library", "unknown declaration", LIST(d));
    }
  }
}

Node *expand_library(Value form) {
  form = datum_of(form);
  if (list_length(form) < 2 || car(form) != intern("define-library"))
    error_kind("syntax", "define-library", "expected define-library", LIST(form));
  Lib lib = {make_env(cadr(form)), V_NIL, V_NIL, {.n = 0}};
  declarations(&lib, cddr(form), 0);
  int count = (int)list_length(lib.body);
  Node **k = ast_alloc((size_t)(lib.loads.n + count + 1) * sizeof *k);
  memcpy(k, lib.loads.nodes, (size_t)lib.loads.n * sizeof *k);
  Value body = reverse_list(lib.body);
  for (int i = 0; i < count; i++, body = cdr(body)) k[lib.loads.n + i] = expand_toplevel(car(body), lib.env);
  Value exports = V_NIL;
  for (Value e = lib.exports; e != V_NIL; e = cdr(e)) {
    Value from = car(e), to = from;
    if (is_pair(from)) {
      if (list_length(from) != 3) error_kind("syntax", "define-library", "bad export", LIST(from));
      to = caddr(from);
      from = cadr(from);
    }
    Value d = env_lookup(lib.env, from);
    if (d == V_FALSE) error_kind("syntax", "define-library", "exported name is not defined", LIST(from));
    if (has_type(d, T_CELL)) obj(d)->f[2] = mkfix(fix(obj(d)->f[2]) | CELL_CONST);
    exports = cons(cons(to, d), exports);
  }
  set_field(lib.env, 2, exports);
  libraries = cons(cons(cadr(form), lib.env), libraries);
  return node_seq(lib.loads.n + count, k, 0);
}

/* --- compilation entry point ------------------------------------------------------------ */
Value compile_form(Value form, Value env) {
  if (compile_depth++ == 0) ast_reset();
  Value c = compile_thunk(optimise(expand_toplevel(form, env)), V_FALSE);
  compile_depth--;
  return c;
}

static Value p_compile(int n, Value *a) {
  (void)n;
  compile_depth = 0; /* an earlier compilation may have been abandoned by an error */
  if (!has_type(a[1], T_ENV)) type_error("eval", "environment", a[1]);
  return compile_form(a[0], a[1]);
}
static Value p_expand(int n, Value *a) {
  (void)n;
  compile_depth = 0;
  ast_reset();
  StrBuf b = {0};
  Node *e = expand_toplevel(a[0], user_env);
  dump_ast(&b, truthy(a[1]) ? optimise(e) : e);
  return sb_finish(&b);
}
static Value p_environment(int n, Value *a) {
  (void)n;
  Value env = make_env(V_FALSE);
  ast_reset();
  Loads loads = {.n = 0};
  import_into(a[0], env, &loads);
  /* run the bodies of freshly loaded libraries through the returned thunk */
  if (loads.n) {
    Node *k[65];
    memcpy(k, loads.nodes, (size_t)loads.n * sizeof *k);
    k[loads.n] = node_const(env);
    return compile_thunk(optimise(node_seq(loads.n + 1, k, 0)), V_FALSE);
  }
  return env;
}
static Value p_interaction(int n, Value *a) { (void)n, (void)a; return user_env; }
static Value p_read_file(int n, Value *a) {
  (void)n;
  if (!is_string(a[0])) type_error("load", "string", a[0]);
  char *s = string_to_utf8(a[0], NULL);
  Value v = read_file_forms(s, false);
  free(s);
  return v;
}
static Value p_set_file(int n, Value *a) { (void)n; current_file = a[0]; return V_UNSPEC; }
static Value p_exit(int n, Value *a) {
  (void)n;
  fflush(stdout);
  profile_stop();
  int code = a[0] == V_TRUE ? 0 : is_fix(a[0]) ? (int)fix(a[0]) & 255 : 1;
  if (vm.stats)
    fprintf(stderr, "; gc: %llu minor, %llu major; jit: %llu compiles, %llu bytes, %llu deopts, %llu osr entries\n",
            (unsigned long long)gc_stats.minor, (unsigned long long)gc_stats.major,
            (unsigned long long)vm.jit_compiles, (unsigned long long)vm.jit_bytes,
            (unsigned long long)vm.deopt_count,
            (unsigned long long)vm.osr_count);
  exit(code);
}
static Value p_features(int n, Value *a) {
  (void)n, (void)a;
  return LIST(intern("r7rs"), intern("exact-closed"), intern("exact-complex"), intern("ieee-float"),
              intern("full-unicode"), intern("ratios"), intern("quillwort"));
}
static Value p_command_line(int n, Value *a) {
  (void)n, (void)a;
  Value r = V_NIL;
  for (int i = program_argc; i-- > 0;) r = cons(cstr(program_argv[i]), r);
  return r;
}
static Value p_getenv(int n, Value *a) {
  (void)n;
  if (!is_string(a[0])) type_error("get-environment-variable", "string", a[0]);
  char *s = string_to_utf8(a[0], NULL);
  const char *v = getenv(s);
  free(s);
  return v ? cstr(v) : V_FALSE;
}
extern char **environ;
static Value p_environ(int n, Value *a) {
  (void)n, (void)a;
  Value r = V_NIL;
  for (char **e = environ; *e; e++) {
    char *eq = strchr(*e, '=');
    if (eq) r = cons(cons(string_from_utf8(*e, (size_t)(eq - *e)), cstr(eq + 1)), r);
  }
  return r;
}
static Value p_jiffy(int n, Value *a) {
  (void)n, (void)a;
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return mkfix((int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000);
}
static Value p_jps(int n, Value *a) { (void)n, (void)a; return mkfix(1000000); }
static Value p_second(int n, Value *a) {
  (void)n, (void)a;
  struct timeval t;
  gettimeofday(&t, NULL);
  return mkflo((double)t.tv_sec + t.tv_usec * 1e-6);
}

static const Prim table[] = {
    {"%compile", p_compile, 2, 2, 0}, {"%expand", p_expand, 2, 2, 0},
    {"%environment*", p_environment, 1, 1, 0}, {"interaction-environment", p_interaction, 0, 0, 0},
    {"%read-file", p_read_file, 1, 1, 0}, {"%set-file!", p_set_file, 1, 1, 0},
    {"%exit", p_exit, 1, 1, 0}, {"%features", p_features, 0, 0, 0},
    {"command-line", p_command_line, 0, 0, 0}, {"get-environment-variable", p_getenv, 1, 1, 0},
    {"get-environment-variables", p_environ, 0, 0, 0}, {"current-jiffy", p_jiffy, 0, 0, 0},
    {"jiffies-per-second", p_jps, 0, 0, 0}, {"current-second", p_second, 0, 0, 0},
};

void init_library_prims(void);
void init_library_prims(void) {
  ADD_PRIMS(table);
  gc_add_root(&libraries);
  gc_add_root(&user_env);
  gc_add_root(&boot_forms);
}

static void run_embedded(const char *name) {
  const Embedded *e = embedded;
  while (e->name && strcmp(e->name, name)) e++;
  if (!e->name) {
    fprintf(stderr, "quillwort: missing embedded %s\n", name);
    exit(70);
  }
  current_file = cstr(name);
  Value forms = read_all(open_input_bytes(e->text, e->size));
  boot_forms = forms;
  vm.escape_ready = false;
  for (; boot_forms != V_NIL; boot_forms = cdr(boot_forms)) {
    Value thunk = compile_form(car(boot_forms), core_env);
    if (!vm_run(thunk, NULL)) exit(70);
  }
}

static void bind_prims(void) {
  for (int i = 0; i < nprims; i++) {
    Obj *o = alloc(T_PRIM, 1);
    o->f[0] = (Value)i;
    Value cell = env_cell(core_env, intern(prims[i].name));
    set_field(cell, 0, mkptr(o));
    obj(cell)->f[2] = mkfix(CELL_CONST);
  }
}

void init_libraries(void) {
  bind_prims();
  run_embedded("prelude.scm");
  Value all = syntax_all_bindings(obj(core_env)->f[0]);
  for (Value l = all; l != V_NIL; l = cdr(l))
    if (has_type(cdr(car(l)), T_CELL)) {
      Value c = cdr(car(l));
      obj(c)->f[2] = mkfix(fix(obj(c)->f[2]) | CELL_CONST);
    }
  set_field(core_env, 2, all);
  libraries = cons(cons(LIST(intern("quillwort"), intern("core")), core_env), libraries);
  run_embedded("scheme.scm");
  user_env = make_env(intern("user"));
  for (Value l = libraries; l != V_NIL; l = cdr(l))
    if (cdr(car(l)) != core_env)
      for (Value e = obj(cdr(car(l)))->f[2]; e != V_NIL; e = cdr(e))
        env_bind(user_env, car(car(e)), cdr(car(e)));
  current_file = V_FALSE;
}
