/* Code for each bytecode instruction. Included by jit.c only. */

static void force_deopt_point(Jit *j) {
  if (!vm.deopt_period) return;
  x_dec_mem(&j->a, VMR, VM_OFF(deopt_countdown));
  add_slow(j, SLOW_FORCE, x_jcc(&j->a, CC_S), 0, 0);
}

static void op_arith_fix(Jit *j, const Insn *i) {
  Asm *a = &j->a;
  if (i->op == OP_ADDI) {
    int x = get_fix(j, i->b, RAX);
    x_mov(a, RAX, x);
    x_alu_imm(a, 0, RAX, 2 * (int32_t)(int16_t)i->c);
  } else {
    int x = get_fix(j, i->b, RAX);
    x_mov(a, RAX, x);
    int y = get_fix(j, i->c, RDX);
    if (i->op == OP_ADD) x_op_rr(a, 0x03, RAX, y);
    else if (i->op == OP_SUB) x_op_rr(a, 0x2b, RAX, y);
    else x_sar1(a, RAX), x_imul(a, RAX, y);
  }
  deopt_if(j, CC_O);
  put(j, RAX);
}

static void op_arith_flo(Jit *j, const Insn *i) {
  Asm *a = &j->a;
  int op = i->op == OP_ADD || i->op == OP_ADDI ? 0x58 : i->op == OP_SUB ? 0x5c : i->op == OP_MUL ? 0x59 : 0x5e;
  /* a guard on the second operand may clobber xmm0 by boxing: guard it first */
  int y = 1;
  if (i->op == OP_ADDI) {
    x_imm(a, RAX, (uint64_t)(int64_t)(int16_t)i->c);
    x_xorpd(a, 1);
    x_cvtsi2sd(a, 1, RAX);
  } else {
    y = get_flo(j, i->c, 1);
  }
  int x = get_flo(j, i->b, 0);
  x_movsd(a, 0, x);
  x_sd(a, op, 0, y);
  put_flo(j, 0);
}

static void op_generic(Jit *j, const Insn *i, int x, int y, const void *fn) {
  Asm *a = &j->a;
  int rx = get(j, x, RAX);
  x_mov(a, RAX, rx);
  if (y < 0) {
    x_imm(a, RDX, (uint64_t)mkfix((int16_t)i->c));
  } else {
    int ry = get(j, y, RDX);
    x_mov(a, RDX, ry);
  }
  save_pc(j);
  x_mov(a, RSI, RAX);
  x_imm(a, RDI, i->op);
  call_abs(a, fn);
}

static void op_arith(Jit *j, const Insn *i) {
  switch (num_mode(&j->an, j->pc)) {
    case NUM_COLD: add_slow(j, SLOW_DEOPT, x_jmp(&j->a), 0, 0); break;
    case NUM_FIX: force_deopt_point(j); op_arith_fix(j, i); break;
    case NUM_FLO: force_deopt_point(j); op_arith_flo(j, i); break;
    case NUM_GENERIC:
      op_generic(j, i, i->b, i->op == OP_ADDI ? -1 : i->c, (void *)rt_arith);
      put(j, RAX);
      break;
  }
}

/* Emit a comparison; returns the condition code to branch on when true, or -1
 * when the boolean is in rax. *unordered is set when NaN needs care. */
static int op_compare(Jit *j, const Insn *i, int op, int x, int y, bool *flo) {
  Asm *a = &j->a;
  static const uint8_t fix_cc[] = {CC_L, CC_LE, CC_G, CC_GE, CC_E};
  int k = op >= OP_LT ? op - OP_LT : op - OP_JLT;
  *flo = false;
  switch (num_mode(&j->an, j->pc)) {
    case NUM_FIX: {
      force_deopt_point(j);
      int rx = get_fix(j, x, RAX), ry = get_fix(j, y, RDX);
      x_op_rr(a, 0x3b, rx, ry);
      return fix_cc[k];
    }
    case NUM_FLO: {
      force_deopt_point(j);
      int fy = get_flo(j, y, 1), fx = get_flo(j, x, 0);
      *flo = true;
      /* arrange for "above" tests, which are false for unordered operands */
      if (k <= 1) x_ucomisd(a, fy, fx);
      else x_ucomisd(a, fx, fy);
      return k == 4 ? CC_E : k == 0 || k == 2 ? CC_A : CC_AE;
    }
    default:
      op_generic(j, i, x, y, (void *)rt_compare);
      return -1;
  }
}

static void op_compare_jump(Jit *j, const Insn *i) {
  Asm *a = &j->a;
  if (num_mode(&j->an, j->pc) == NUM_COLD) {
    add_slow(j, SLOW_DEOPT, x_jmp(a), 0, 0);
    return;
  }
  bool flo;
  int cc = op_compare(j, i, i->op, i->a, i->b, &flo);
  if (cc < 0) {
    x_alu_imm(a, 7, RAX, (int32_t)V_TRUE);
    cc = CC_E;
  }
  if (flo && cc == CC_E) { /* equal and not unordered */
    if (i->n) {
      size_t nan = x_jcc(a, CC_P);
      branch_to(j, x_jcc(a, CC_E), i->c);
      x_here(a, nan);
    } else {
      branch_to(j, x_jcc(a, CC_P), i->c);
      branch_to(j, x_jcc(a, CC_NE), i->c);
    }
    return;
  }
  branch_to(j, x_jcc(a, i->n ? cc : cc ^ 1), i->c);
}

static void op_compare_value(Jit *j, const Insn *i) {
  if (num_mode(&j->an, j->pc) == NUM_COLD) {
    add_slow(j, SLOW_DEOPT, x_jmp(&j->a), 0, 0);
    return;
  }
  bool flo;
  int cc = op_compare(j, i, i->op, i->b, i->c, &flo);
  if (cc < 0) {
    put(j, RAX);
    return;
  }
  if (flo && cc == CC_E) {
    size_t nan = x_jcc(&j->a, CC_P), ne = x_jcc(&j->a, CC_NE);
    x_imm(&j->a, RAX, V_TRUE);
    size_t end = x_jmp(&j->a);
    x_here(&j->a, nan);
    x_here(&j->a, ne);
    x_imm(&j->a, RAX, V_FALSE);
    x_here(&j->a, end);
    put(j, RAX);
    return;
  }
  put_bool(j, cc);
}

static int get_checked(Jit *j, int slot, int scratch, int kind, int type) {
  int r = get(j, slot, scratch);
  if (type_of(j, slot) != kind) {
    force_deopt_point(j);
    check_type_byte(j, r, type);
  }
  return r;
}

/* vector and index into registers, bounds checked: address in rax, index rdx */
static void vector_address(Jit *j, int vec, int idx) {
  Asm *a = &j->a;
  int v = get_checked(j, vec, RAX, K_VEC, T_VECTOR);
  x_mov(a, RAX, v);
  int i = get_fix(j, idx, RDX);
  x_mov(a, RDX, i);
  /* size is the upper half of the header: compare untagged */
  x_byte(a, 0x8b), x_mem(a, RCX, RAX, 3); /* mov ecx, [rax+3] */
  x_shl1(a, RCX);
  x_op_rr(a, 0x3b, RDX, RCX);
  deopt_if(j, CC_AE); /* unsigned: negative indices fail too */
  /* rdx = index * 2; scale to bytes */
  x_shl1(a, RDX);
  x_shl1(a, RDX);
  x_op_rr(a, 0x03, RAX, RDX);
}

static void op_call(Jit *j, const Insn *i) {
  Asm *a = &j->a;
  int base = i->b;
  spill_range(j, base + SLOT_CLOSURE, i->n + 1);
  size_t ret = x_lea_rip(a, RDX);
  x_store(a, FP, base * 8, RDX);
  x_imm(a, RDX, INFO(j->pc + 1, base, 0));
  x_store(a, FP, base * 8 + 8, RDX);
  x_load(a, RAX, FP, (base + SLOT_CLOSURE) * 8);
  x_alu_imm(a, 0, FP, base * 8);
  x_imm(a, RCX, i->n);
  x_lea(a, RDX, RAX, -1);
  x_test_imm8(a, RDX, 7);
  add_slow(j, SLOW_CALL, x_jcc(a, CC_NE), 0, 0);
  x_cmp_byte(a, RAX, -1, T_CLOSURE);
  add_slow(j, SLOW_CALL, x_jcc(a, CC_NE), 0, 0);
  x_load(a, RDX, RAX, OBJ_F(1));
  x_load(a, RDX, RDX, (int32_t)offsetof(Code, entry));
  x_op_rr(a, 0x85, RDX, RDX);
  add_slow(j, SLOW_CALL, x_jcc(a, CC_E), 0, 0);
  x_jmp_reg(a, RDX);
  while (a->n & 1) x_byte(a, 0x90); /* return addresses look like fixnums */
  x_here(a, ret);
  x_alu_imm(a, 5, FP, base * 8);
  put(j, RAX);
}

static void op_tailcall(Jit *j, const Insn *i) {
  Asm *a = &j->a;
  for (int s = 0; s <= i->n; s++) {
    int r = get(j, i->b + SLOT_CLOSURE + s, RAX);
    x_store(a, FP, (SLOT_CLOSURE + s) * 8, r);
  }
  x_load(a, RAX, FP, SLOT_CLOSURE * 8);
  x_imm(a, RCX, i->n);
  x_lea(a, RDX, RAX, -1);
  x_test_imm8(a, RDX, 7);
  add_slow(j, SLOW_CALL, x_jcc(a, CC_NE), 0, 0);
  x_cmp_byte(a, RAX, -1, T_CLOSURE);
  add_slow(j, SLOW_CALL, x_jcc(a, CC_NE), 0, 0);
  x_load(a, RDX, RAX, OBJ_F(1));
  x_load(a, RDX, RDX, (int32_t)offsetof(Code, entry));
  x_op_rr(a, 0x85, RDX, RDX);
  add_slow(j, SLOW_CALL, x_jcc(a, CC_E), 0, 0);
  x_jmp_reg(a, RDX);
}

static void op_prim_c(Jit *j, const Insn *i) {
  Asm *a = &j->a;
  spill_range(j, i->b, i->n);
  save_pc(j);
  x_imm(a, RDI, i->n);
  x_lea(a, RSI, FP, i->b * 8);
  call_abs(a, (void *)prims[i->c].fn);
}

static void op_prim(Jit *j, const Insn *i) {
  Asm *a = &j->a;
  int kind = inline_prim(&j->an, j->pc);
  if (kind == IP_SQRT) {
    int x = get_flo(j, i->b, 0);
    x_xorpd(a, 1);
    x_ucomisd(a, x, 1);
    deopt_if(j, CC_B); /* negative or NaN: let the library decide */
    x_sd(a, 0x51, 0, x);
    put_flo(j, 0);
    return;
  }
  if (kind == IP_INEXACT) {
    put_flo(j, get_flo(j, i->b, 0));
    return;
  }
  if (kind == IP_NONE) {
    op_prim_c(j, i);
    put(j, RAX);
    return;
  }
  /* fixnum division with a C fallback */
  size_t slow[4];
  int n = 0;
  int x = get(j, i->b, RAX);
  x_mov(a, RAX, x);
  int y = get(j, i->b + 1, RDX);
  x_mov(a, RCX, y);
  x_mov(a, RDX, RAX);
  x_op_rr(a, 0x0b, RDX, RCX); /* or */
  x_test_imm8(a, RDX, 1);
  slow[n++] = x_jcc(a, CC_NE);
  x_alu_imm(a, 7, RCX, 0);
  slow[n++] = x_jcc(a, CC_LE); /* zero and negative divisors */
  x_sar1(a, RAX);
  x_sar1(a, RCX);
  x_idiv(a, RCX);
  if (kind == IP_QUOTIENT) {
    x_shl1(a, RAX);
  } else {
    x_mov(a, RAX, RDX);
    if (kind == IP_MODULO) {
      x_op_rr(a, 0x85, RAX, RAX);
      size_t ok = x_jcc(a, CC_NS);
      x_op_rr(a, 0x03, RAX, RCX);
      x_here(a, ok);
    }
    x_shl1(a, RAX);
  }
  size_t done = x_jmp(a);
  for (int k = 0; k < n; k++) x_here(a, slow[k]);
  op_prim_c(j, i);
  x_here(a, done);
  put(j, RAX);
}

static void op_closure(Jit *j, const Insn *i) {
  Asm *a = &j->a;
  spill_range(j, i->c, i->n);
  emit_alloc(j, T_CLOSURE, 2 + i->n);
  x_imm(a, RDX, (uint64_t)&j->code->consts[i->b]);
  x_load(a, RDX, RDX, 0);
  x_store(a, RAX, 8, RDX);
  x_imm(a, RDX, obj(j->code->consts[i->b])->f[0]);
  x_store(a, RAX, 16, RDX);
  for (int k = 0; k < i->n; k++) {
    x_load(a, RDX, FP, (i->c + k) * 8);
    x_store(a, RAX, 24 + 8 * k, RDX);
  }
  x_lea(a, RAX, RAX, 1);
  put(j, RAX);
}

static void op_record(Jit *j, const Insn *i) {
  Asm *a = &j->a;
  int r = get(j, i->b, RAX);
  x_mov(a, RAX, r);
  int t = get(j, i->c, RDX);
  x_mov(a, RDX, t);
  x_lea(a, RCX, RAX, -1);
  x_test_imm8(a, RCX, 7);
  if (i->op == OP_RECIS) {
    size_t no1 = x_jcc(a, CC_NE);
    x_cmp_byte(a, RAX, -1, T_RECORD);
    size_t no2 = x_jcc(a, CC_NE);
    x_op_rm(a, 0x3b, RDX, RAX, OBJ_F(0));
    x_here(a, no1);
    x_here(a, no2);
    put_bool(j, CC_E);
    return;
  }
  deopt_if(j, CC_NE);
  x_cmp_byte(a, RAX, -1, T_RECORD);
  deopt_if(j, CC_NE);
  x_op_rm(a, 0x3b, RDX, RAX, OBJ_F(0));
  deopt_if(j, CC_NE);
  if (i->op == OP_RECREF) {
    x_load(a, RAX, RAX, OBJ_F(i->n));
    put(j, RAX);
  } else {
    int v = get(j, i->a, RDX);
    x_store(a, RAX, OBJ_F(i->n), v);
    emit_barrier(j, RAX);
  }
}

static void op_global(Jit *j, const Insn *i) {
  Asm *a = &j->a;
  x_imm(a, RAX, (uint64_t)&j->code->consts[i->b]);
  x_load(a, RAX, RAX, 0);
  if (i->op == OP_GLOBAL) {
    x_load(a, RAX, RAX, OBJ_F(0));
    x_alu_imm(a, 7, RAX, (int32_t)V_UNBOUND);
    deopt_if(j, CC_E);
    put(j, RAX);
    return;
  }
  if (i->op == OP_SETGLOBAL) {
    x_cmp_mem_imm(a, RAX, OBJ_F(0), (int32_t)V_UNBOUND);
    deopt_if(j, CC_E);
  }
  int v = get(j, i->a, RDX);
  x_store(a, RAX, OBJ_F(0), v);
  emit_barrier(j, RAX);
}

static void op_move(Jit *j, const Insn *i) {
  Loc from = loc_at(&j->an, j->pc, i->b);
  if (from.kind == LOC_XMM) put_flo(j, from.reg);
  else put(j, get(j, i->b, RAX));
}

static void emit_insn(Jit *j) {
  const Insn *i = &j->code->insns[j->pc];
  Asm *a = &j->a;
  switch ((enum Op)i->op) {
    case OP_NOP: break;
    case OP_MOVE: op_move(j, i); break;
    case OP_LOADI: x_imm(a, RAX, mkfix((int16_t)i->b)), put(j, RAX); break;
    case OP_LOADK: {
      Value v = j->code->consts[i->b];
      if (is_flo(v) && def_loc(&j->an, j->pc).kind == LOC_XMM) {
        x_imm(a, RAX, obj(v)->f[0]);
        x_movq(a, 0, RAX);
        put_flo(j, 0);
      } else if (is_ptr(v)) { /* may move: load through the constant table */
        x_imm(a, RAX, (uint64_t)&j->code->consts[i->b]);
        x_load(a, RAX, RAX, 0);
        put(j, RAX);
      } else {
        x_imm(a, RAX, v);
        put(j, RAX);
      }
      break;
    }
    case OP_GLOBAL: case OP_SETGLOBAL: case OP_DEFGLOBAL: op_global(j, i); break;
    case OP_FREE:
      x_load(a, RAX, FP, SLOT_CLOSURE * 8);
      x_load(a, RAX, RAX, OBJ_F(2 + i->b));
      put(j, RAX);
      break;
    case OP_CLOSURE: op_closure(j, i); break;
    case OP_CLOSURE_SET: {
      x_mov(a, RAX, get(j, i->a, RAX));
      int v = get(j, i->c, RDX);
      x_store(a, RAX, OBJ_F(2 + i->b), v);
      emit_barrier(j, RAX);
      break;
    }
    case OP_BOX: {
      int v = get(j, i->b, RAX);
      if (v == RAX) { /* keep the value across the allocation */
        x_store(a, FP, i->b * 8, RAX);
        emit_alloc(j, T_BOX, 1);
        x_load(a, RDX, FP, i->b * 8);
        v = RDX;
      } else {
        emit_alloc(j, T_BOX, 1);
      }
      x_store(a, RAX, 8, v);
      x_lea(a, RAX, RAX, 1);
      put(j, RAX);
      break;
    }
    case OP_UNBOX: {
      int b = get(j, i->b, RAX);
      x_load(a, RAX, b, OBJ_F(0));
      x_alu_imm(a, 7, RAX, (int32_t)V_UNBOUND);
      deopt_if(j, CC_E);
      put(j, RAX);
      break;
    }
    case OP_SETBOX: {
      x_mov(a, RAX, get(j, i->a, RAX));
      int v = get(j, i->b, RDX);
      x_store(a, RAX, OBJ_F(0), v);
      emit_barrier(j, RAX);
      break;
    }
    case OP_JMP: branch_to(j, x_jmp(a), i->c); break;
    case OP_JF: case OP_JT: {
      Loc l = loc_at(&j->an, j->pc, i->a);
      if (l.kind == LOC_XMM) { /* a flonum is true */
        if (i->op == OP_JT) branch_to(j, x_jmp(a), i->c);
        break;
      }
      x_alu_imm(a, 7, get(j, i->a, RAX), (int32_t)V_FALSE);
      branch_to(j, x_jcc(a, i->op == OP_JF ? CC_E : CC_NE), i->c);
      break;
    }
    case OP_JLT: case OP_JLE: case OP_JGT: case OP_JGE: case OP_JNUM: op_compare_jump(j, i); break;
    case OP_JEQ: {
      int x = get(j, i->a, RAX), y = get(j, i->b, RDX);
      x_op_rr(a, 0x3b, x, y);
      branch_to(j, x_jcc(a, i->n ? CC_E : CC_NE), i->c);
      break;
    }
    case OP_JNULL:
      x_alu_imm(a, 7, get(j, i->a, RAX), (int32_t)V_NIL);
      branch_to(j, x_jcc(a, i->n ? CC_E : CC_NE), i->c);
      break;
    case OP_JPAIR: {
      int r = get(j, i->a, RAX);
      x_lea(a, RCX, r, -1);
      x_test_imm8(a, RCX, 7);
      size_t no = x_jcc(a, CC_NE);
      x_cmp_byte(a, r, -1, T_PAIR);
      if (i->n) {
        branch_to(j, x_jcc(a, CC_E), i->c);
        x_here(a, no);
      } else {
        x_here(a, no);
        branch_to(j, x_jcc(a, CC_NE), i->c);
      }
      break;
    }
    case OP_LOOP:
      x_cmp_mem_imm(a, VMR, VM_OFF(limit), 0);
      add_slow(j, SLOW_LOOP, x_jcc(a, CC_E), 0, 0);
      j->osr_labels[j->pc] = a->n; /* past the poll */
      break;
    case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV: case OP_ADDI: op_arith(j, i); break;
    case OP_LT: case OP_LE: case OP_GT: case OP_GE: case OP_NUMEQ: op_compare_value(j, i); break;
    case OP_EQ: {
      int x = get(j, i->b, RAX), y = get(j, i->c, RDX);
      x_op_rr(a, 0x3b, x, y);
      put_bool(j, CC_E);
      break;
    }
    case OP_NOT: x_alu_imm(a, 7, get(j, i->b, RAX), (int32_t)V_FALSE), put_bool(j, CC_E); break;
    case OP_NULLP: x_alu_imm(a, 7, get(j, i->b, RAX), (int32_t)V_NIL), put_bool(j, CC_E); break;
    case OP_PAIRP: {
      int r = get(j, i->b, RAX);
      x_lea(a, RCX, r, -1);
      x_test_imm8(a, RCX, 7);
      size_t no = x_jcc(a, CC_NE);
      x_cmp_byte(a, r, -1, T_PAIR);
      x_here(a, no);
      put_bool(j, CC_E);
      break;
    }
    case OP_CONS: {
      /* operands first: boxing a flonum allocates too */
      store_to_frame(j, i->b);
      store_to_frame(j, i->c);
      emit_alloc(j, T_PAIR, 2);
      x_load(a, RDX, FP, i->b * 8);
      x_store(a, RAX, 8, RDX);
      x_load(a, RDX, FP, i->c * 8);
      x_store(a, RAX, 16, RDX);
      x_lea(a, RAX, RAX, 1);
      put(j, RAX);
      break;
    }
    case OP_CAR: case OP_CDR: {
      int r = get_checked(j, i->b, RAX, K_PAIR, T_PAIR);
      x_load(a, RAX, r, OBJ_F(i->op == OP_CDR));
      put(j, RAX);
      break;
    }
    case OP_SETCAR: case OP_SETCDR: {
      x_mov(a, RAX, get_checked(j, i->a, RAX, K_PAIR, T_PAIR));
      int v = get(j, i->b, RDX);
      x_store(a, RAX, OBJ_F(i->op == OP_SETCDR), v);
      emit_barrier(j, RAX);
      break;
    }
    case OP_VREF:
      vector_address(j, i->b, i->c);
      x_load(a, RAX, RAX, OBJ_F(0));
      put(j, RAX);
      break;
    case OP_VSET: {
      int v = loc_at(&j->an, j->pc, i->a).kind;
      if (v == LOC_XMM) store_to_frame(j, i->a);
      vector_address(j, i->b, i->c);
      x_load(a, RCX, FP, i->a * 8);
      int src = RCX;
      if (v == LOC_GPR) src = loc_at(&j->an, j->pc, i->a).reg;
      x_store(a, RAX, OBJ_F(0), src);
      x_mov(a, RAX, get(j, i->b, RAX));
      emit_barrier(j, RAX);
      break;
    }
    case OP_VLEN: {
      int r = get_checked(j, i->b, RAX, K_VEC, T_VECTOR);
      x_byte(a, 0x40 | r >> 3), x_byte(a, 0x8b), x_mem(a, RAX, r, 3);
      x_shl1(a, RAX);
      put(j, RAX);
      break;
    }
    case OP_RECREF: case OP_RECSET: case OP_RECIS: op_record(j, i); break;
    case OP_PRIM: op_prim(j, i); break;
    case OP_CALL: op_call(j, i); break;
    case OP_TAILCALL: op_tailcall(j, i); break;
    case OP_RET:
      x_mov(a, RAX, get(j, i->a, RAX));
      x_load(a, RDX, FP, 0);
      x_jmp_reg(a, RDX);
      break;
    case OP_STEP: case OP_COUNT: break;
  }
}
