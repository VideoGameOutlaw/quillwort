/* Frames live in malloc'd segments. Capturing a continuation copies nothing:
 * the current stretch of stack is handed to a continuation object and
 * execution goes on above it in the same segment. Returning into a captured
 * continuation copies back one frame at a time, so its frames stay pristine
 * and it may be resumed again. Stack overflow captures the same way, marked
 * one-shot: coming back simply switches to the old segment. */
#include "stack.h"

#include <stdlib.h>

#include "bytecode.h"
#include "tools.h"

enum { SEGMENT_WORDS = 32768, RESERVE = 512 };
enum { K_SEG, K_BASE, K_END, K_LINK, K_RET, K_INFO, K_SHOTS, K_WIND, K_HANDLERS, K_PARAMS, K_SIZE };
enum { MULTI, EXCLUSIVE, CONTIGUOUS, SHOT }; /* K_SHOTS */

int poll_nargs = -1;
static Value *cached;
static int64_t segment_words, depth_allowance = 1 << 27; /* 1 GiB of frames */

static Value *seg_mem(Value s) { return (Value *)obj(s)->f[0]; }
static int64_t seg_size(Value s) { return (int64_t)obj(s)->f[1]; }

static Value new_segment(int64_t words) {
  Obj *o = alloc(T_SEGMENT, 2);
  if (words == SEGMENT_WORDS && cached) {
    o->f[0] = (Value)cached;
    cached = NULL;
  } else {
    o->f[0] = (Value)malloc((size_t)words * 8);
    if (!o->f[0]) {
      fprintf(stderr, "quillwort: out of memory for the stack\n");
      exit(70);
    }
  }
  o->f[1] = (Value)words;
  segment_words += words;
  gc_track_resource(mkptr(o));
  return mkptr(o);
}

void vm_release_segment(Obj *s) {
  segment_words -= (int64_t)s->f[1];
  if (s->f[1] == SEGMENT_WORDS && !cached) cached = (Value *)s->f[0];
  else free((void *)s->f[0]);
}

static void use_segment(Value s, int64_t base) {
  vm.segment = s;
  vm.stack_base = seg_mem(s) + base;
  vm.real_limit = seg_mem(s) + seg_size(s) - RESERVE;
  if (vm.limit) vm.limit = vm.real_limit;
}

void stack_init(void) {
  vm.link = vm.winders = vm.handlers = vm.params = V_NIL;
  vm.link = V_FALSE;
  use_segment(new_segment(SEGMENT_WORDS), 0);
  vm.limit = vm.real_limit;
  vm.fp = vm.stack_base;
}

void stack_reset(void) {
  vm.link = V_FALSE;
  vm.winders = vm.handlers = vm.params = V_NIL;
  vm.fp = vm.stack_base;
}

static int64_t offset(Value *p) { return p - seg_mem(vm.segment); }

static Value make_kont(Value seg, int64_t base, int64_t end, Value link, Value ret, Value info, int shots) {
  return MKOBJ(T_KONT, seg, mkfix(base), mkfix(end), link, ret, info, mkfix(shots), vm.winders,
               vm.handlers, vm.params);
}

static void promote(Value k) { /* one-shot continuations below become multi-shot */
  for (; k != V_FALSE && obj(k)->f[K_SHOTS] != mkfix(MULTI); k = obj(k)->f[K_LINK])
    obj(k)->f[K_SHOTS] = mkfix(MULTI);
}

Value stack_capture(Value *fp, bool one_shot) {
  if (fp == vm.stack_base) { /* a tail call at the base: nothing new to save */
    if (!one_shot) promote(vm.link);
    if (vm.link == V_FALSE) return vm.link = make_kont(vm.segment, offset(fp), offset(fp), V_FALSE, 0, INFO_UNDERFLOW, MULTI);
    Obj *k = obj(vm.link);
    if (k->f[K_WIND] == vm.winders && k->f[K_HANDLERS] == vm.handlers && k->f[K_PARAMS] == vm.params)
      return vm.link;
    return make_kont(k->f[K_SEG], fix(k->f[K_BASE]), fix(k->f[K_END]), k->f[K_LINK], k->f[K_RET],
                     k->f[K_INFO], (int)fix(k->f[K_SHOTS]));
  }
  if (!one_shot) promote(vm.link);
  Value k = make_kont(vm.segment, offset(vm.stack_base), offset(fp), vm.link, fp[SLOT_RET],
                      fp[SLOT_INFO], one_shot ? CONTIGUOUS : MULTI);
  fp[SLOT_RET] = (Value)vm.ret_stub;
  fp[SLOT_INFO] = INFO_UNDERFLOW;
  vm.stack_base = fp;
  vm.link = k;
  return k;
}

Value *stack_grow(Value *fp, int nargs, int need) {
  int words = SLOT_ARG0 + nargs;
  Value *frame = malloc((size_t)words * 8); /* a reused segment may be the old one */
  if (!frame) abort();
  memcpy(frame, fp, (size_t)words * 8);
  if (fp != vm.stack_base) {
    vm.link = make_kont(vm.segment, offset(vm.stack_base), offset(fp), vm.link, fp[SLOT_RET],
                        fp[SLOT_INFO], EXCLUSIVE);
  }
  int64_t size = SEGMENT_WORDS;
  while (size < need + 4 * RESERVE) size *= 2;
  use_segment(new_segment(size), 0);
  fp = vm.stack_base;
  memcpy(fp, frame, (size_t)words * 8);
  free(frame);
  fp[SLOT_RET] = (Value)vm.ret_stub;
  fp[SLOT_INFO] = INFO_UNDERFLOW;
  return fp;
}

Value *stack_underflow(void) {
  for (;;) {
    if (vm.link == V_FALSE) return NULL;
    Obj *k = obj(vm.link);
    if (fix(k->f[K_BASE]) != fix(k->f[K_END])) break;
    vm.link = k->f[K_LINK]; /* empty: captured at the bottom */
  }
  Obj *k = obj(vm.link);
  int64_t base = fix(k->f[K_BASE]), end = fix(k->f[K_END]);
  int shots = (int)fix(k->f[K_SHOTS]);
  if (shots == SHOT) error_msg("call/1cc", "one-shot continuation resumed twice", V_FALSE);
  Value *fp;
  bool same = k->f[K_SEG] == vm.segment && end == offset(vm.stack_base);
  if (shots == EXCLUSIVE || (shots == CONTIGUOUS && same)) {
    Value seg = k->f[K_SEG];
    use_segment(seg, base);
    fp = seg_mem(seg) + end;
    k->f[K_SHOTS] = mkfix(SHOT);
    k->f[K_SEG] = V_FALSE;
    vm.link = k->f[K_LINK];
  } else {
    if (shots == CONTIGUOUS) k->f[K_SHOTS] = mkfix(MULTI);
    /* copy the top frame; split the rest off into its own continuation */
    int64_t delta = INFO_DELTA(k->f[K_INFO]);
    Value *src = seg_mem(k->f[K_SEG]) + end - delta;
    if (end - delta > base) {
      Value rest = make_kont(k->f[K_SEG], base, end - delta, k->f[K_LINK], src[SLOT_RET],
                             src[SLOT_INFO], MULTI);
      k->f[K_BASE] = mkfix(end - delta);
      k->f[K_LINK] = rest;
      barrier(k);
    }
    vm.link = k->f[K_LINK];
    if (vm.stack_base + delta + RESERVE > vm.real_limit)
      use_segment(new_segment(delta + 4 * RESERVE > SEGMENT_WORDS ? delta * 2 + 4 * RESERVE : SEGMENT_WORDS), 0);
    memcpy(vm.stack_base, src, (size_t)delta * 8);
    vm.stack_base[SLOT_RET] = (Value)vm.ret_stub;
    vm.stack_base[SLOT_INFO] = INFO_UNDERFLOW;
    fp = vm.stack_base + delta;
  }
  fp[SLOT_RET] = k->f[K_RET];
  fp[SLOT_INFO] = k->f[K_INFO];
  return fp;
}

void stack_throw(Value kont) {
  if (obj(kont)->f[K_SHOTS] == mkfix(SHOT))
    error_msg("call/1cc", "one-shot continuation resumed twice", V_FALSE);
  vm.link = kont;
  vm.winders = obj(kont)->f[K_WIND];
  vm.handlers = obj(kont)->f[K_HANDLERS];
  vm.params = obj(kont)->f[K_PARAMS];
  vm.fp = vm.stack_base;
}

/* Runaway recursion raises an error; a little more room is then allowed so the
 * handler can run. */
bool stack_too_deep(void) {
  if (segment_words < 1 << 27) depth_allowance = 1 << 27;
  if (segment_words < depth_allowance) return false;
  depth_allowance = segment_words + (1 << 20);
  return true;
}

int code_live_at(Code *c, int pc, const uint64_t **bits) {
  compute_liveness(c);
  if (pc < 0 || pc >= c->ninsns) return 0;
  *bits = c->live + (size_t)pc * (size_t)c->live_words;
  return c->live_words;
}

/* --- walking frames ------------------------------------------------------------ */
/* Slots live at pc. A suspended frame is waiting for the call before pc, whose
 * result slot is not yet defined; the running frame has no such slot. */
static void visit_frame(Value *fp, int pc, bool waiting, bool dead, Visitor visit) {
  visit(&fp[SLOT_CLOSURE]);
  if (dead || !is_closure(fp[SLOT_CLOSURE])) return;
  Code *c = closure_code(fp[SLOT_CLOSURE]);
  compute_liveness(c);
  const uint64_t *live = c->live + (size_t)pc * (size_t)c->live_words;
  int def = -1;
  if (waiting && pc > 0) {
    InsnInfo in;
    insn_info(&c->insns[pc - 1], &in);
    if (c->insns[pc - 1].op == OP_CALL) def = in.def;
  }
  for (int w = 0; w < c->live_words; w++)
    for (uint64_t m = live[w]; m; m &= m - 1) {
      int s = w * 64 + __builtin_ctzll(m);
      if (s != def && s >= SLOT_ARG0) visit(&fp[s]);
    }
}

static void visit_frames(Value *base, Value *end, Value info, Visitor visit) {
  while (end > base) {
    Value *fp = end - INFO_DELTA(info);
    int pc = INFO_PC(info);
    visit_frame(fp, pc, true, INFO_DISCARD(info) && pc > 0, visit);
    end = fp;
    info = fp[SLOT_INFO];
  }
}

void vm_visit_kont(Obj *k, Visitor visit) {
  visit(&k->f[K_SEG]);
  visit(&k->f[K_LINK]);
  for (int i = K_WIND; i < K_SIZE; i++) visit(&k->f[i]);
  if (k->f[K_SEG] == V_FALSE) return;
  Value *mem = seg_mem(k->f[K_SEG]);
  visit_frames(mem + fix(k->f[K_BASE]), mem + fix(k->f[K_END]), k->f[K_INFO], visit);
}

void vm_visit_roots(Visitor visit) {
  Value *slots[] = {&vm.segment, &vm.link, &vm.winders, &vm.handlers, &vm.params,
                    &vm.error_hook, &vm.finaliser_hook, &vm.interrupt_hook, &vm.pending, &vm.result};
  for (size_t i = 0; i < sizeof slots / sizeof slots[0]; i++) visit(slots[i]);
  Value *fp = vm.fp;
  if (poll_nargs >= 0) {
    for (int i = 0; i <= poll_nargs; i++) visit(&fp[SLOT_CLOSURE + i]);
  } else if (poll_nargs == -1) {
    visit_frame(fp, (int)vm.pc, false, false, visit);
  } else {
    return; /* no frame is active */
  }
  visit_frames(vm.stack_base, fp, fp[SLOT_INFO], visit);
}

void vm_walk(void (*fn)(Code *c, int pc, Value *fp, void *ctx), void *ctx) {
  Value *base = vm.stack_base, *end = vm.fp, info = vm.fp[SLOT_INFO], link = vm.link;
  for (int guard = 0; guard < 1000000; guard++) {
    if (end == base) {
      while (link != V_FALSE && obj(link)->f[K_BASE] == obj(link)->f[K_END]) link = obj(link)->f[K_LINK];
      if (link == V_FALSE || obj(link)->f[K_SEG] == V_FALSE) return;
      Obj *k = obj(link);
      base = seg_mem(k->f[K_SEG]) + fix(k->f[K_BASE]);
      end = seg_mem(k->f[K_SEG]) + fix(k->f[K_END]);
      info = k->f[K_INFO];
      link = k->f[K_LINK];
    }
    Value *fp = end - INFO_DELTA(info);
    if (is_closure(fp[SLOT_CLOSURE])) fn(closure_code(fp[SLOT_CLOSURE]), INFO_PC(info) - 1, fp, ctx);
    end = fp;
    info = fp[SLOT_INFO];
  }
}
