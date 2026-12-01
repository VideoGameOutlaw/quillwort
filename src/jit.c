/* Native tier: bytecode with type feedback to x86-64.
 *
 * r12 holds the frame pointer, r13 &vm; rax, rcx, rdx, xmm0 and xmm1 are
 * scratch. Anything live across a Scheme call sits in its frame slot, so the
 * frame layout doubles as the stack map and a failing guard only has to store
 * the live registers back before handing over to the interpreter.
 */
#include "jit.h"

#include <stdio.h>
#include <stdlib.h>

#if QW_JIT
#include <sys/mman.h>
#include <unistd.h>

#include "jit_analysis.h"
#include "x64.h"

enum { ARENA = 1 << 20, FP = R12, VMR = R13 };
#define VM_OFF(field) ((int32_t)offsetof(VM, field))
#define OBJ_F(i) (8 * (i) + 7) /* field i of a tagged pointer */

/* --- executable memory: never writable and executable at the same time -------- */
static uint8_t *arena;
static size_t arena_used, arena_size;

static uint8_t *publish(const uint8_t *code, size_t n) {
  n = (n + 15) & ~(size_t)15;
  if (!arena || arena_used + n > arena_size) {
    arena_size = n > ARENA ? n : ARENA;
    arena = mmap(NULL, arena_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (arena == MAP_FAILED) return arena = NULL;
    arena_used = 0;
  } else if (mprotect(arena, arena_size, PROT_READ | PROT_WRITE)) {
    return NULL;
  }
  uint8_t *at = arena + arena_used;
  memcpy(at, code, n);
  arena_used += n;
  if (mprotect(arena, arena_size, PROT_READ | PROT_EXEC)) {
    perror("quillwort: mprotect");
    exit(70);
  }
  vm.jit_bytes += n;
  return at;
}

/* --- shared stubs ---------------------------------------------------------------- */
typedef int (*EnterFn)(void *target, Value result);
static EnterFn enter_native;
static uint8_t *stub_exit, *stub_call, *stub_alloc, *stub_barrier;

static const int saved_gprs[] = {RSI, RDI, R8, R9, R10, R11};

static void save_caller_regs(Asm *a) {
  for (int i = 0; i < 6; i++) x_push(a, saved_gprs[i]);
  x_alu_imm(a, 5, RSP, 16 * 8);
  for (int i = 0; i < 16; i++) x_storesd(a, RSP, i * 8, i);
}
static void restore_caller_regs(Asm *a) {
  for (int i = 0; i < 16; i++) x_loadsd(a, i, RSP, i * 8);
  x_alu_imm(a, 0, RSP, 16 * 8);
  for (int i = 5; i >= 0; i--) x_pop(a, saved_gprs[i]);
}

static void build_stubs(void) {
  uint8_t buf[2048];
  Asm a = {buf, 0, sizeof buf, 0};
  static const int callee[] = {RBX, RBP, R12, R13, R14, R15};
  /* int enter(void *target, Value result) */
  for (int i = 0; i < 6; i++) x_push(&a, callee[i]);
  x_alu_imm(&a, 5, RSP, 8);
  x_imm(&a, VMR, (uint64_t)&vm);
  x_load(&a, FP, VMR, VM_OFF(fp));
  x_mov(&a, RAX, RSI);
  x_jmp_reg(&a, RDI);
  /* exit: status in eax, vm.fp from r12 */
  size_t exit_at = a.n;
  x_store(&a, VMR, VM_OFF(fp), FP);
  x_alu_imm(&a, 0, RSP, 8);
  for (int i = 5; i >= 0; i--) x_pop(&a, callee[i]);
  x_ret(&a);
  /* return into an interpreted frame: rax = value */
  while (a.n & 15) x_byte(&a, 0x90);
  size_t ret_at = a.n;
  x_store(&a, VMR, VM_OFF(result), RAX);
  x_imm(&a, RAX, EXIT_RETURN);
  x_patch(&a, x_jmp(&a), exit_at);
  /* call through the interpreter: rcx = nargs */
  size_t call_at = a.n;
  x_store(&a, VMR, VM_OFF(nargs), RCX);
  x_imm(&a, RAX, EXIT_CALL);
  x_patch(&a, x_jmp(&a), exit_at);
  /* allocate: ecx = type, edx = words, object address in rax. Entered by call. */
  size_t alloc_at = a.n;
  save_caller_regs(&a);
  x_alu_imm(&a, 5, RSP, 8);
  x_mov(&a, RDI, RCX);
  x_mov(&a, RSI, RDX);
  x_imm(&a, RAX, (uint64_t)gc_alloc_slow);
  x_call_reg(&a, RAX);
  x_alu_imm(&a, 0, RSP, 8);
  restore_caller_regs(&a);
  x_ret(&a);
  /* write barrier slow path: rcx = object address */
  size_t barrier_at = a.n;
  x_push(&a, RAX);
  save_caller_regs(&a);
  x_mov(&a, RDI, RCX);
  x_imm(&a, RAX, (uint64_t)gc_remember);
  x_call_reg(&a, RAX);
  restore_caller_regs(&a);
  x_pop(&a, RAX);
  x_ret(&a);
  uint8_t *base = publish(buf, a.n);
  if (!base) return;
  enter_native = (EnterFn)(void *)base;
  stub_exit = base + exit_at;
  vm.ret_stub = base + ret_at;
  stub_call = base + call_at;
  stub_alloc = base + alloc_at;
  stub_barrier = base + barrier_at;
}

/* --- per-procedure state ------------------------------------------------------------ */
typedef struct Fixup { size_t at; int pc; } Fixup; /* pc >= 0: bytecode label */
typedef struct Slow { int kind; size_t at, back; int pc; int a, b; } Slow;
enum { SLOW_DEOPT, SLOW_ALLOC, SLOW_BARRIER, SLOW_FORCE, SLOW_LOOP, SLOW_CALL };

typedef struct Jit {
  Asm a;
  Analysis an;
  Code *code;
  size_t *labels, *osr_labels;
  Fixup *fix;
  int nfix, fix_cap;
  Slow *slow;
  int nslow, slow_cap;
  int pc;
} Jit;

static void add_slow(Jit *j, int kind, size_t at, int x, int y) {
  if (j->nslow == j->slow_cap) {
    j->slow_cap = j->slow_cap ? j->slow_cap * 2 : 64;
    j->slow = realloc(j->slow, (size_t)j->slow_cap * sizeof *j->slow);
  }
  j->slow[j->nslow++] = (Slow){kind, at, j->a.n, j->pc, x, y};
}
static void branch_to(Jit *j, size_t at, int pc) {
  if (j->nfix == j->fix_cap) {
    j->fix_cap = j->fix_cap ? j->fix_cap * 2 : 64;
    j->fix = realloc(j->fix, (size_t)j->fix_cap * sizeof *j->fix);
  }
  j->fix[j->nfix++] = (Fixup){at, pc};
}
static void deopt_if(Jit *j, int cc) { add_slow(j, SLOW_DEOPT, x_jcc(&j->a, cc), 0, 0); }
static void jump_abs(Asm *a, const void *target) { /* clobbers rdx */
  x_imm(a, RDX, (uint64_t)target);
  x_jmp_reg(a, RDX);
}
static void call_abs(Asm *a, const void *target) {
  x_imm(a, RAX, (uint64_t)target);
  x_call_reg(a, RAX);
}

/* allocate an object; its address ends up in rax. Clobbers rcx, rdx. */
static void emit_alloc(Jit *j, int type, int words) {
  Asm *a = &j->a;
  x_load(a, RAX, VMR, VM_OFF(alloc.ptr));
  x_lea(a, RDX, RAX, 8 + 8 * words);
  x_op_rm(a, 0x3b, RDX, VMR, VM_OFF(alloc.end));
  size_t at = x_jcc(a, CC_A);
  x_store(a, VMR, VM_OFF(alloc.ptr), RDX);
  x_imm(a, RDX, (uint64_t)type | (uint64_t)words << 32);
  x_store(a, RAX, 0, RDX);
  add_slow(j, SLOW_ALLOC, at, type, words);
}
/* box xmm0 into rax */
static void emit_box(Jit *j) {
  emit_alloc(j, T_FLONUM, 1);
  x_storesd(&j->a, RAX, 8, 0);
  x_lea(&j->a, RAX, RAX, 1);
}
/* write barrier for the object whose tagged pointer is in reg */
static void emit_barrier(Jit *j, int reg) {
  x_lea(&j->a, RCX, reg, -1);
  x_load(&j->a, RDX, RCX, 0);
  x_alu_imm(&j->a, 4, RDX, (F_OLD | F_REMEMBERED) << 8);
  x_alu_imm(&j->a, 7, RDX, F_OLD << 8);
  add_slow(j, SLOW_BARRIER, x_jcc(&j->a, CC_E), 0, 0);
}

/* --- operands ------------------------------------------------------------------------- */
static int type_of(Jit *j, int slot) { return type_at(&j->an, j->pc, slot); }

/* tagged value of a slot; returns the register holding it (maybe `scratch`) */
static int get(Jit *j, int slot, int scratch) {
  Loc l = loc_at(&j->an, j->pc, slot);
  if (l.kind == LOC_GPR) return l.reg;
  if (l.kind == LOC_XMM) {
    x_movsd(&j->a, 0, l.reg);
    if (scratch == RAX) {
      emit_box(j);
    } else { /* keep rax: the caller may hold another operand there */
      x_push(&j->a, RAX);
      x_push(&j->a, RAX);
      emit_box(j);
      x_mov(&j->a, scratch, RAX);
      x_pop(&j->a, RAX);
      x_pop(&j->a, RAX);
    }
    return scratch;
  }
  x_load(&j->a, scratch, FP, slot * 8);
  return scratch;
}

static void check_type_byte(Jit *j, int reg, int type) { /* clobbers rcx when reg != rcx */
  x_lea(&j->a, RCX, reg, -1);
  x_test_imm8(&j->a, RCX, 7);
  deopt_if(j, CC_NE);
  x_cmp_byte(&j->a, reg, -1, type);
  deopt_if(j, CC_NE);
}

/* unboxed value of a flonum-mode operand in an xmm register */
static int get_flo(Jit *j, int slot, int scratch) {
  Loc l = loc_at(&j->an, j->pc, slot);
  int t = type_of(j, slot);
  if (l.kind == LOC_XMM) return l.reg;
  int r = get(j, slot, RAX);
  if (kind_fix(t)) {
    x_mov(&j->a, RAX, r);
    x_sar1(&j->a, RAX);
    x_xorpd(&j->a, scratch);
    x_cvtsi2sd(&j->a, scratch, RAX);
    return scratch;
  }
  if (!kind_flo(t)) check_type_byte(j, r, T_FLONUM);
  x_loadsd(&j->a, scratch, r, OBJ_F(0));
  return scratch;
}
/* fixnum operand, guarded unless known */
static int get_fix(Jit *j, int slot, int scratch) {
  int r = get(j, slot, scratch);
  if (!kind_fix(type_of(j, slot))) {
    x_test_imm8(&j->a, r, 1);
    deopt_if(j, CC_NE);
  }
  return r;
}

/* store the result in rax / xmm0 to the destination of the current instruction */
static void put(Jit *j, int reg) {
  Loc l = def_loc(&j->an, j->pc);
  if (l.kind == LOC_GPR) x_mov(&j->a, l.reg, reg);
  else if (l.kind == LOC_MEM) x_store(&j->a, FP, j->code->insns[j->pc].a * 8, reg);
  else if (l.kind == LOC_XMM) x_loadsd(&j->a, l.reg, reg, OBJ_F(0));
}
static void put_flo(Jit *j, int xmm) {
  Loc l = def_loc(&j->an, j->pc);
  if (l.kind == LOC_XMM) {
    x_movsd(&j->a, l.reg, xmm);
  } else if (l.kind != LOC_NONE) {
    x_movsd(&j->a, 0, xmm);
    emit_box(j);
    put(j, RAX);
  }
}
static void put_bool(Jit *j, int cc) { /* from flags */
  size_t yes = x_jcc(&j->a, cc);
  x_imm(&j->a, RAX, V_FALSE);
  size_t end = x_jmp(&j->a);
  x_here(&j->a, yes);
  x_imm(&j->a, RAX, V_TRUE);
  x_here(&j->a, end);
  put(j, RAX);
}

static void store_to_frame(Jit *j, int slot) { /* spill one live slot */
  Loc l = loc_at(&j->an, j->pc, slot);
  if (l.kind == LOC_GPR) {
    x_store(&j->a, FP, slot * 8, l.reg);
  } else if (l.kind == LOC_XMM) {
    x_movsd(&j->a, 0, l.reg);
    emit_box(j);
    x_store(&j->a, FP, slot * 8, RAX);
  }
}
static void spill_range(Jit *j, int from, int n) {
  for (int s = from; s < from + n; s++) store_to_frame(j, s);
}
/* C calls may raise: publish where we are */
static void save_pc(Jit *j) {
  x_store(&j->a, VMR, VM_OFF(fp), FP);
  x_store_imm(&j->a, VMR, VM_OFF(pc), j->pc);
}

#include "jit_ops.h"

/* --- out of line code -------------------------------------------------------------------- */
static void spill_live(Jit *j, int pc) {
  for (int s = SLOT_ARG0; s < j->an.slots; s++)
    if (live_at(&j->an, pc, s)) store_to_frame(j, s);
}
static void leave(Jit *j, int pc, int status) {
  x_store_imm(&j->a, VMR, VM_OFF(pc), pc);
  x_imm(&j->a, RAX, (uint64_t)status);
  jump_abs(&j->a, stub_exit);
}

static void emit_slow_paths(Jit *j) {
  size_t *deopt_at = calloc((size_t)j->an.n, sizeof *deopt_at);
  for (int i = 0; i < j->nslow; i++) { /* the list grows while we emit */
    Slow s = j->slow[i];
    Asm *a = &j->a;
    j->pc = s.pc;
    switch (s.kind) {
      case SLOW_FORCE:
        x_here(a, s.at);
        x_load(a, RAX, VMR, VM_OFF(deopt_period));
        x_store(a, VMR, VM_OFF(deopt_countdown), RAX);
        /* fall through */
      case SLOW_DEOPT:
        if (s.kind == SLOW_DEOPT) {
          if (deopt_at[s.pc]) {
            x_patch(a, s.at, deopt_at[s.pc]);
            break;
          }
          x_here(a, s.at);
          deopt_at[s.pc] = a->n;
        }
        spill_live(j, s.pc);
        leave(j, s.pc, EXIT_DEOPT);
        break;
      case SLOW_LOOP:
        x_here(a, s.at);
        spill_live(j, s.pc);
        leave(j, s.pc, EXIT_LOOP);
        break;
      case SLOW_ALLOC:
        x_here(a, s.at);
        x_imm(a, RCX, (uint64_t)s.a);
        x_imm(a, RDX, (uint64_t)s.b);
        call_abs(a, stub_alloc);
        x_patch(a, x_jmp(a), s.back);
        break;
      case SLOW_BARRIER:
        x_here(a, s.at);
        x_push(a, RAX);
        x_push(a, RAX);
        call_abs(a, stub_barrier);
        x_pop(a, RAX);
        x_pop(a, RAX);
        x_patch(a, x_jmp(a), s.back);
        break;
      case SLOW_CALL:
        x_here(a, s.at);
        jump_abs(a, stub_call);
        break;
    }
  }
  free(deopt_at);
}

/* Enter a loop header from the interpreter: load registers, check types. */
static size_t emit_osr(Jit *j, int pc) {
  Asm *a = &j->a;
  size_t at = a->n, fails[256];
  int nfails = 0;
  j->pc = pc;
  for (int s = SLOT_ARG0; s < j->an.slots; s++) {
    if (!live_at(&j->an, pc, s)) continue;
    int t = type_at(&j->an, pc, s);
    Loc l = loc_at(&j->an, pc, s);
    if (t == K_ANY && l.kind == LOC_MEM) continue;
    x_load(a, RAX, FP, s * 8);
    if (nfails > 250) return 0;
    if (kind_fix(t)) {
      x_test_imm8(a, RAX, 1);
      fails[nfails++] = x_jcc(a, CC_NE);
    } else if (t == K_FLO || t == K_PAIR || t == K_VEC) {
      x_lea(a, RCX, RAX, -1);
      x_test_imm8(a, RCX, 7);
      fails[nfails++] = x_jcc(a, CC_NE);
      x_cmp_byte(a, RAX, -1, t == K_FLO ? T_FLONUM : t == K_PAIR ? T_PAIR : T_VECTOR);
      fails[nfails++] = x_jcc(a, CC_NE);
    } else if (t != K_ANY) {
      /* a mixture: accept only what the static type allows */
      static const struct { int kind, type; } heap[] = {{K_FLO, T_FLONUM}, {K_PAIR, T_PAIR}, {K_VEC, T_VECTOR}};
      if (!(t & K_FIX)) {
        x_test_imm8(a, RAX, 1);
        fails[nfails++] = x_jcc(a, CC_E);
      }
      for (int k = 0; k < 3; k++) {
        if (t & heap[k].kind) continue;
        x_lea(a, RCX, RAX, -1);
        x_test_imm8(a, RCX, 7);
        size_t skip = x_jcc(a, CC_NE);
        x_cmp_byte(a, RAX, -1, heap[k].type);
        fails[nfails++] = x_jcc(a, CC_E);
        x_here(a, skip);
      }
    }
    if (l.kind == LOC_GPR) x_mov(a, l.reg, RAX);
    if (l.kind == LOC_XMM) x_loadsd(a, l.reg, RAX, OBJ_F(0));
  }
  x_patch(a, x_jmp(a), j->osr_labels[pc]);
  for (int i = 0; i < nfails; i++) x_here(a, fails[i]);
  leave(j, pc + 1, EXIT_DEOPT); /* the interpreter continues past the header */
  return at;
}

bool jit_compile(Code *c) {
  Jit j = {.code = c};
  if (c->rest || !analyse(&j.an, c)) {
    c->no_jit = true;
    return false;
  }
  size_t cap = (size_t)c->ninsns * 600 + (size_t)c->nslots * 200 + 8192;
  j.a = (Asm){malloc(cap), 0, cap, 0};
  j.labels = calloc((size_t)c->ninsns + 1, sizeof *j.labels);
  j.osr_labels = calloc((size_t)c->ninsns + 1, sizeof *j.osr_labels);
  Asm *a = &j.a;
  /* entry for native callers: nargs in rcx */
  x_alu_imm(a, 7, RCX, c->nparams);
  size_t bad1 = x_jcc(a, CC_NE);
  x_lea(a, RAX, FP, c->nslots * 8);
  x_op_rm(a, 0x3b, RAX, VMR, VM_OFF(limit));
  size_t bad2 = x_jcc(a, CC_A);
  size_t body = a->n;
  for (int s = SLOT_ARG0; s < SLOT_ARG0 + c->nparams; s++) {
    Loc l = loc_at(&j.an, 0, s);
    if (l.kind == LOC_GPR) x_load(a, l.reg, FP, s * 8);
  }
  for (j.pc = 0; j.pc < c->ninsns; j.pc++) {
    j.labels[j.pc] = a->n;
    if (j.an.reachable[j.pc]) emit_insn(&j);
  }
  x_here(a, bad1);
  x_here(a, bad2);
  jump_abs(a, stub_call);
  size_t *osr_at = calloc((size_t)c->ninsns, sizeof *osr_at);
  for (int pc = 0; pc < c->ninsns; pc++)
    if (c->insns[pc].op == OP_LOOP && j.an.reachable[pc]) osr_at[pc] = emit_osr(&j, pc);
  emit_slow_paths(&j);
  for (int i = 0; i < j.nfix; i++) x_patch(a, j.fix[i].at, j.labels[j.fix[i].pc]);
  uint8_t *base = a->overflow ? NULL : publish(a->buf, a->n);
  if (base) {
    c->entry = base;
    c->native = base + body;
    c->native_base = base;
    c->native_size = (uint32_t)a->n;
    free(c->osr);
    c->osr = calloc((size_t)c->ninsns, sizeof *c->osr);
    for (int pc = 0; pc < c->ninsns; pc++)
      if (osr_at[pc]) c->osr[pc] = base + osr_at[pc];
    vm.jit_compiles++;
  } else {
    c->no_jit = true;
  }
  free(osr_at);
  free(j.labels);
  free(j.osr_labels);
  free(j.fix);
  free(j.slow);
  free(a->buf);
  analysis_free(&j.an);
  return base != NULL;
}

void jit_init(void) {
  build_stubs();
  if (!enter_native) {
    vm.use_jit = false;
    vm.ret_stub = (void *)16;
  }
}
int jit_enter(void *address, Value result) { return enter_native(address, result); }

#else /* interpreter only */

void jit_init(void) {
  vm.use_jit = false;
  vm.ret_stub = (void *)16; /* any even non-null marker */
}
bool jit_compile(Code *c) { (void)c; return false; }
int jit_enter(void *address, Value result) { (void)address, (void)result; abort(); }

#endif
