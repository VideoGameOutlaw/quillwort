/* Textual and binary ports over stdio files and memory. */
#include <errno.h>
#include <stdlib.h>
#include <unistd.h>

#include "vm.h"

Value stdin_port, stdout_port, stderr_port;

Port *port_of(Value v) { return has_type(v, T_PORT) ? (Port *)obj(v)->f[0] : NULL; }

static Port *new_port(void) {
  Port *p = calloc(1, sizeof *p);
  p->open = true;
  p->line = 1;
  return p;
}

Value make_port(Port *p) {
  Obj *o = alloc(T_PORT, 1);
  o->f[0] = (Value)p;
  gc_track_resource(mkptr(o));
  return mkptr(o);
}

void port_release(Obj *o) { /* the port object is unreachable */
  Port *p = (Port *)o->f[0];
  if (p->file && !p->console) fclose(p->file);
  free(p->buf);
  free(p->out.p);
  free(p);
}

static Value file_port(FILE *f, bool input, bool binary, bool console) {
  Port *p = new_port();
  p->file = f;
  p->input = input;
  p->output = !input;
  p->binary = binary;
  p->console = console;
  if (input) p->buf = malloc(p->cap = 65536);
  return make_port(p);
}

Value open_input_bytes(const void *data, size_t n) {

  Port *p = new_port();
  p->input = true;
  p->buf = malloc(n + 1);
  memcpy(p->buf, data, n);
  p->len = n;
  p->eof = true;
  return make_port(p);
}

/* make at least n bytes available if the source has them */
static bool fill(Port *p, size_t n) {
  while (p->len - p->pos < n && !p->eof) {
    if (p->pos) {
      memmove(p->buf, p->buf + p->pos, p->len - p->pos);
      p->len -= p->pos;
      p->pos = 0;
    }
    if (p->console) {
      fflush(stdout);
      ssize_t got = read(fileno(p->file), p->buf + p->len, p->cap - p->len);
      if (got <= 0) {
        if (got < 0 && errno == EINTR) continue;
        p->eof = true;
      } else {
        p->len += (size_t)got;
      }
    } else {
      size_t got = fread(p->buf + p->len, 1, p->cap - p->len, p->file);
      if (!got) p->eof = true;
      p->len += got;
    }
  }
  return p->len - p->pos >= n;
}

static int next_char(Port *p, uint32_t *c) {
  if (!fill(p, 1)) return 0;
  uint8_t b = p->buf[p->pos];
  if (b >= 0x80) fill(p, b >= 0xf0 ? 4 : b >= 0xe0 ? 3 : 2);
  return utf8_decode(p->buf + p->pos, p->len - p->pos, c);
}

int32_t port_peek_char(Port *p) {
  uint32_t c;
  if (p->pos < p->len && p->buf[p->pos] < 0x80) return p->buf[p->pos];
  return next_char(p, &c) ? (int32_t)c : -1;
}

int32_t port_read_char(Port *p) {
  uint32_t c;
  int n = next_char(p, &c);
  if (!n) return -1;
  p->pos += (size_t)n;
  if (c == '\n') p->line++, p->col = 0;
  else p->col++;
  return (int32_t)c;
}

int port_peek_byte(Port *p) { return fill(p, 1) ? p->buf[p->pos] : -1; }
int port_read_byte(Port *p) { return fill(p, 1) ? p->buf[p->pos++] : -1; }

void port_write(Port *p, const char *s, size_t n) {
  if (p->file) fwrite(s, 1, n, p->file);
  else sb_write(&p->out, s, n);
  for (size_t i = 0; i < n; i++) p->col = s[i] == '\n' ? 0 : p->col + 1;
}

/* --- primitives -------------------------------------------------------------- */
static Port *need(const char *who, Value v, bool input, bool binary) {
  Port *p = port_of(v);
  if (!p || (input ? !p->input : !p->output)) type_error(who, input ? "input port" : "output port", v);
  if (p->binary != binary && !p->console) type_error(who, binary ? "binary port" : "textual port", v);
  if (!p->open) error_kind("file", who, "port is closed", v);
  return p;
}

static Value p_read(int n, Value *a) { (void)n; return read_datum(need("read", a[0], true, false)); }
static Value p_read_char(int n, Value *a) {
  (void)n;
  int32_t c = port_read_char(need("read-char", a[0], true, false));
  return c < 0 ? V_EOF : mkchar((uint32_t)c);
}
static Value p_peek_char(int n, Value *a) {
  (void)n;
  int32_t c = port_peek_char(need("peek-char", a[0], true, false));
  return c < 0 ? V_EOF : mkchar((uint32_t)c);
}
static Value p_read_line(int n, Value *a) {
  (void)n;
  Port *p = need("read-line", a[0], true, false);
  if (port_peek_char(p) < 0) return V_EOF;
  StrBuf b = {0};
  for (int32_t c; (c = port_read_char(p)) >= 0 && c != '\n';) sb_char(&b, (uint32_t)c);
  return sb_finish(&b);
}
static Value p_read_string(int n, Value *a) {
  (void)n;
  if (!is_fix(a[0]) || fix(a[0]) < 0) type_error("read-string", "length", a[0]);
  Port *p = need("read-string", a[1], true, false);
  int64_t k = fix(a[0]);
  if (k == 0) return make_string(0, ' ');
  if (port_peek_char(p) < 0) return V_EOF;
  StrBuf b = {0};
  for (int32_t c; k-- > 0 && (c = port_read_char(p)) >= 0;) sb_char(&b, (uint32_t)c);
  return sb_finish(&b);
}
static Value p_read_u8(int n, Value *a) {
  (void)n;
  int c = port_read_byte(need("read-u8", a[0], true, true));
  return c < 0 ? V_EOF : mkfix(c);
}
static Value p_peek_u8(int n, Value *a) {
  (void)n;
  int c = port_peek_byte(need("peek-u8", a[0], true, true));
  return c < 0 ? V_EOF : mkfix(c);
}
static Value p_read_bytes(int n, Value *a) {
  (void)n;
  if (!is_fix(a[0]) || fix(a[0]) < 0) type_error("read-bytevector", "length", a[0]);
  Port *p = need("read-bytevector", a[1], true, true);
  StrBuf b = {0};
  for (int64_t k = fix(a[0]); k-- > 0;) {
    int c = port_read_byte(p);
    if (c < 0) break;
    char ch = (char)c;
    sb_write(&b, &ch, 1);
  }
  if (!b.n && fix(a[0])) {
    free(b.p);
    return V_EOF;
  }
  Value v = make_bytes((int64_t)b.n);
  memcpy(bytes_data(v), b.p ? b.p : "", b.n);
  free(b.p);
  return v;
}
static Value p_char_ready(int n, Value *a) {
  (void)n;
  Port *p = port_of(a[0]);
  if (!p || !p->input) type_error("char-ready?", "input port", a[0]);
  return V_TRUE;
}

static Value put_value(const char *who, Value v, Value port, bool write, int mode) {
  Port *p = need(who, port, false, false);
  StrBuf b = {0};
  print_value(&b, v, write, mode);
  port_write(p, b.p ? b.p : "", b.n);
  free(b.p);
  return V_UNSPEC;
}
static Value p_write(int n, Value *a) { (void)n; return put_value("write", a[0], a[1], true, PRINT_CYCLES); }
static Value p_write_shared(int n, Value *a) { (void)n; return put_value("write-shared", a[0], a[1], true, PRINT_SHARED); }
static Value p_write_simple(int n, Value *a) { (void)n; return put_value("write-simple", a[0], a[1], true, PRINT_SIMPLE); }
static Value p_display(int n, Value *a) { (void)n; return put_value("display", a[0], a[1], false, PRINT_CYCLES); }
static Value p_write_char(int n, Value *a) {
  (void)n;
  if (!is_char(a[0])) type_error("write-char", "character", a[0]);
  char t[4];
  port_write(need("write-char", a[1], false, false), t, (size_t)utf8_encode(char_code(a[0]), t));
  return V_UNSPEC;
}
static Value p_write_u8(int n, Value *a) {
  (void)n;
  if (!is_fix(a[0]) || fix(a[0]) < 0 || fix(a[0]) > 255) type_error("write-u8", "byte", a[0]);
  char c = (char)fix(a[0]);
  port_write(need("write-u8", a[1], false, true), &c, 1);
  return V_UNSPEC;
}
static Value p_write_bytes(int n, Value *a) {
  (void)n;
  Port *p = need("write-bytevector", a[1], false, true);
  if (!is_bytes(a[0])) type_error("write-bytevector", "bytevector", a[0]);
  int64_t s = fix(a[2]), e = fix(a[3]);
  if (s < 0 || e < s || e > (int64_t)bytes_len(a[0])) error_msg("write-bytevector", "range error", a[0]);
  port_write(p, (char *)bytes_data(a[0]) + s, (size_t)(e - s));
  return V_UNSPEC;
}
static Value p_flush(int n, Value *a) {
  (void)n;
  Port *p = port_of(a[0]);
  if (!p) type_error("flush-output-port", "port", a[0]);
  if (p->file && p->output) fflush(p->file);
  return V_UNSPEC;
}

static Value open_file(Value name, bool input, bool binary) {
  const char *who = input ? "open-input-file" : "open-output-file";
  if (!is_string(name)) type_error(who, "string", name);
  char *s = string_to_utf8(name, NULL);
  FILE *f = fopen(s, input ? "rb" : "wb");
  free(s);
  if (!f) error_kind("file", who, "cannot open file", name);
  return file_port(f, input, binary, false);
}
static Value p_open_in(int n, Value *a) { (void)n; return open_file(a[0], true, truthy(a[1])); }
static Value p_open_out(int n, Value *a) { (void)n; return open_file(a[0], false, truthy(a[1])); }
static Value p_open_in_string(int n, Value *a) {
  (void)n;
  if (!is_string(a[0])) type_error("open-input-string", "string", a[0]);
  size_t len;
  char *s = string_to_utf8(a[0], &len);
  Value r = open_input_bytes(s, len);
  free(s);
  return r;
}
static Value p_open_in_bytes(int n, Value *a) {
  (void)n;
  if (!is_bytes(a[0])) type_error("open-input-bytevector", "bytevector", a[0]);
  Value r = open_input_bytes(bytes_data(a[0]), bytes_len(a[0]));
  port_of(r)->binary = true;
  return r;
}
static Value p_open_out_mem(int n, Value *a) {
  (void)n;
  Port *p = new_port();
  p->output = true;
  p->binary = truthy(a[0]);
  return make_port(p);
}
static Value p_get_out(int n, Value *a) {
  (void)n;
  Port *p = port_of(a[0]);
  if (!p || !p->output || p->file) type_error("get-output", "memory output port", a[0]);
  if (!p->binary) return string_from_utf8(p->out.p ? p->out.p : "", p->out.n);
  Value v = make_bytes((int64_t)p->out.n);
  memcpy(bytes_data(v), p->out.p ? p->out.p : "", p->out.n);
  return v;
}
static Value close_port(const char *who, Value v, bool in, bool out) {
  Port *p = port_of(v);
  if (!p || (in && !out && !p->input) || (out && !in && !p->output)) type_error(who, "port", v);
  if (p->open && !p->console) {
    p->open = false;
    if (p->file) fclose(p->file), p->file = NULL;
    free(p->buf);
    p->buf = NULL;
    p->pos = p->len = 0;
    p->eof = true;
  }
  return V_UNSPEC;
}
static Value p_close(int n, Value *a) { (void)n; return close_port("close-port", a[0], true, true); }
static Value p_close_in(int n, Value *a) { (void)n; return close_port("close-input-port", a[0], true, false); }
static Value p_close_out(int n, Value *a) { (void)n; return close_port("close-output-port", a[0], false, true); }
static Value p_portp(int n, Value *a) { (void)n; return mkbool(port_of(a[0])); }
static Value p_inputp(int n, Value *a) { (void)n; return mkbool(port_of(a[0]) && port_of(a[0])->input); }
static Value p_outputp(int n, Value *a) { (void)n; return mkbool(port_of(a[0]) && port_of(a[0])->output); }
static Value p_textualp(int n, Value *a) { (void)n; return mkbool(port_of(a[0]) && !port_of(a[0])->binary); }
static Value p_binaryp(int n, Value *a) { (void)n; return mkbool(port_of(a[0]) && port_of(a[0])->binary); }
static Value p_openp(int n, Value *a) {
  (void)n;
  if (!port_of(a[0])) type_error("port-open?", "port", a[0]);
  return mkbool(port_of(a[0])->open);
}
static Value p_std(int n, Value *a) {
  (void)n;
  return a[0] == mkfix(0) ? stdin_port : a[0] == mkfix(1) ? stdout_port : stderr_port;
}
static Value p_exists(int n, Value *a) {
  (void)n;
  if (!is_string(a[0])) type_error("file-exists?", "string", a[0]);
  char *s = string_to_utf8(a[0], NULL);
  bool ok = access(s, F_OK) == 0;
  free(s);
  return mkbool(ok);
}
static Value p_delete_file(int n, Value *a) {
  (void)n;
  if (!is_string(a[0])) type_error("delete-file", "string", a[0]);
  char *s = string_to_utf8(a[0], NULL);
  int r = unlink(s);
  free(s);
  if (r) error_kind("file", "delete-file", "cannot delete file", a[0]);
  return V_UNSPEC;
}

static const Prim table[] = {
    {"%read", p_read, 1, 1, 0}, {"%read-char", p_read_char, 1, 1, 0},
    {"%peek-char", p_peek_char, 1, 1, 0}, {"%read-line", p_read_line, 1, 1, 0},
    {"%read-string", p_read_string, 2, 2, 0}, {"%read-u8", p_read_u8, 1, 1, 0},
    {"%peek-u8", p_peek_u8, 1, 1, 0}, {"%read-bytevector", p_read_bytes, 2, 2, 0},
    {"%char-ready?", p_char_ready, 1, 1, 0}, {"%write", p_write, 2, 2, 0},
    {"%write-shared", p_write_shared, 2, 2, 0}, {"%write-simple", p_write_simple, 2, 2, 0},
    {"%display", p_display, 2, 2, 0}, {"%write-char", p_write_char, 2, 2, 0},
    {"%write-u8", p_write_u8, 2, 2, 0}, {"%write-bytevector", p_write_bytes, 4, 4, 0},
    {"%flush", p_flush, 1, 1, 0}, {"%open-input-file", p_open_in, 2, 2, 0},
    {"%open-output-file", p_open_out, 2, 2, 0}, {"open-input-string", p_open_in_string, 1, 1, 0},
    {"open-input-bytevector", p_open_in_bytes, 1, 1, 0}, {"%open-output-memory", p_open_out_mem, 1, 1, 0},
    {"%get-output", p_get_out, 1, 1, 0}, {"close-port", p_close, 1, 1, 0},
    {"close-input-port", p_close_in, 1, 1, 0}, {"close-output-port", p_close_out, 1, 1, 0},
    {"port?", p_portp, 1, 1, PF_PURE}, {"input-port?", p_inputp, 1, 1, PF_PURE},
    {"output-port?", p_outputp, 1, 1, PF_PURE}, {"textual-port?", p_textualp, 1, 1, PF_PURE},
    {"binary-port?", p_binaryp, 1, 1, PF_PURE}, {"%port-open?", p_openp, 1, 1, 0},
    {"%standard-port", p_std, 1, 1, 0}, {"file-exists?", p_exists, 1, 1, 0},
    {"delete-file", p_delete_file, 1, 1, 0},
};
void init_port_prims(void);
void init_port_prims(void) {
  ADD_PRIMS(table);
  stdin_port = file_port(stdin, true, false, true);
  stdout_port = file_port(stdout, false, false, true);
  stderr_port = file_port(stderr, false, false, true);
  gc_add_root(&stdin_port);
  gc_add_root(&stdout_port);
  gc_add_root(&stderr_port);
}
