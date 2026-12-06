// MIR registers, labels, instruction emission and per-function scratch space.

static MIR_reg_t new_reg(Be *b, MIR_type_t ty) {
  // AIWN: keep the exact "v%d" names (MIR uses them for dumps and lookups) but
  // format them without snprintf: this runs ~500k times on a bootstrap.
  char name[16];
  int n = b->nregs++, i = (int)sizeof name - 1;
  name[i] = 0;
  do {
    name[--i] = (char)('0' + n % 10);
    n /= 10;
  } while (n);
  name[--i] = 'v';
  return MIR_new_func_reg(b->ctx, b->mf, ty, name + i);
}
static MIR_reg_t new_i64(Be *b) {
  return new_reg(b, MIR_T_I64);
}
static MIR_reg_t new_d(Be *b) {
  return new_reg(b, MIR_T_D);
}
static MIR_op_t rop(MIR_reg_t r) {
  return MIR_new_reg_op(NULL, r);
}
static MIR_op_t iop(int64_t v) {
  return MIR_new_int_op(NULL, v);
}
static MIR_op_t lop(Be *b, MIR_label_t l) {
  if (!l) {
    l = MIR_new_label(b->ctx);
    MIR_append_insn(b->ctx, b->func, l);
  }
  return MIR_new_label_op(b->ctx, l);
}
// AIWN: label creation helper.  MIR keeps the label's `data` scratch free for
// duplication bookkeeping, so leave it NULL here and set it explicitly where
// needed.
static MIR_label_t nl(Be *b, const char *site) {
  (void)site;
  return MIR_new_label(b->ctx);
}
// AIWN: label lookup by the CCodeMisc that names it.  Small functions use a
// linear scan (no allocation); large ones get a pointer-keyed index built by
// the pre-scan, so gotos / switch cases / label definitions stay O(1) instead
// of re-scanning every label at each reference.
static size_t label_hash(CCodeMisc *m) {
  uint64_t x = (uint64_t)(uintptr_t)m;
  x ^= x >> 33;
  x *= 0xff51afd7ed558ccdULL;
  x ^= x >> 33;
  x *= 0xc4ceb9fe1a85ec53ULL;
  return (size_t)(x ^ (x >> 33));
}
static void label_map_insert(Be *b, CCodeMisc *m, int idx) {
  size_t mask = (size_t)b->label_map_cap - 1, h = label_hash(m) & mask;
  while (b->label_map[h])
    h = (h + 1) & mask;
  b->label_map[h] = idx + 1;
}
static int find_label(Be *b, CCodeMisc *m) {
  if (b->label_map) {
    size_t mask = (size_t)b->label_map_cap - 1, h = label_hash(m) & mask;
    while (b->label_map[h]) {
      int idx = b->label_map[h] - 1;
      if (b->labels[idx].m == m)
        return idx;
      h = (h + 1) & mask;
    }
    return -1;
  }
  for (int i = 0; i < b->nlabels; i++)
    if (b->labels[i].m == m)
      return i;
  return -1;
}

static MIR_insn_t emit_arr(Be *b, MIR_insn_code_t code, int nops,
                           MIR_op_t *ops) {
  MIR_insn_t in = MIR_new_insn_arr(b->ctx, code, (size_t)nops, ops);
  MIR_aiwn_set_insn_line(in, (unsigned)b->line);
  MIR_append_insn(b->ctx, b->func, in);
  return in;
}
static MIR_insn_t emit_insn(Be *b, MIR_insn_t in) {
  MIR_aiwn_set_insn_line(in, (unsigned)b->line);
  MIR_append_insn(b->ctx, b->func, in);
  return in;
}
static MIR_insn_t emit2(Be *b, MIR_insn_code_t c, MIR_op_t a,
                        MIR_op_t d); /* fwd */
static MIR_insn_t emit_cast(Be *b, MIR_reg_t dst, MIR_reg_t src) {
  // AIWN: a bitcast between operands of the SAME register class is just a
  // move (e.g. storing a raw F64 rvalue into an F64 variable); MIR's RA would
  // otherwise allocate both sides into XMMs and the movq GPR<->XMM encoding
  // would not match.  Cross-class bitcasts use the AIWN movq instruction.
  int dst_d = MIR_reg_type(b->ctx, dst, b->mf) == MIR_T_D;
  int src_d = MIR_reg_type(b->ctx, src, b->mf) == MIR_T_D;
  if (dst_d == src_d)
    return emit2(b, dst_d ? MIR_DMOV : MIR_MOV, rop(dst), rop(src));
  return emit_insn(b, dst_d ? MIR_aiwn_i2d_bits(b->ctx, rop(dst), rop(src))
                            : MIR_aiwn_d2i_bits(b->ctx, rop(dst), rop(src)));
}
static MIR_insn_t emit0(Be *b, MIR_insn_code_t c) {
  return emit_arr(b, c, 0, NULL);
}
static MIR_insn_t emit1(Be *b, MIR_insn_code_t c, MIR_op_t a) {
  MIR_op_t o[1] = {a};
  return emit_arr(b, c, 1, o);
}
static MIR_insn_t emit2(Be *b, MIR_insn_code_t c, MIR_op_t a, MIR_op_t d) {
  MIR_op_t o[2] = {a, d};
  return emit_arr(b, c, 2, o);
}
static MIR_insn_t emit3(Be *b, MIR_insn_code_t c, MIR_op_t a, MIR_op_t d,
                        MIR_op_t e) {
  MIR_op_t o[3] = {a, d, e};
  return emit_arr(b, c, 3, o);
}
static void mov(Be *b, MIR_reg_t dst, MIR_reg_t src) {
  emit2(b, MIR_MOV, rop(dst), rop(src));
}
static void movi(Be *b, MIR_reg_t dst, int64_t imm) {
  emit2(b, MIR_MOV, rop(dst), iop(imm));
}
// Double constants as bit patterns: MIR's generator has no DMOV-immediate
// form for hard registers, so materialize the bits in a GPR and bitcast.
static MIR_reg_t to_f64(Be *b, MIR_reg_t bits);
static MIR_reg_t int_to_f64(Be *b, MIR_reg_t v, int raw);
static MIR_reg_t dconst(Be *b, uint64_t bits) {
  MIR_reg_t r = new_i64(b);
  movi(b, r, (int64_t)bits);
  return to_f64(b, r);
}
static void addi(Be *b, MIR_reg_t dst, MIR_reg_t a, int64_t imm) {
  emit3(b, MIR_ADD, rop(dst), rop(a), iop(imm));
}
static void bin(Be *b, MIR_insn_code_t c, MIR_reg_t d, MIR_reg_t a,
                MIR_reg_t e) {
  emit3(b, c, rop(d), rop(a), rop(e));
}
static void bini(Be *b, MIR_insn_code_t c, MIR_reg_t d, MIR_reg_t a,
                 int64_t imm) {
  emit3(b, c, rop(d), rop(a), iop(imm));
}
static MIR_op_t *opbuf(Be *b, int n) {
  if (n > b->opcap) {
    int cap = b->opcap ? b->opcap : 16;
    while (cap < n)
      cap *= 2;
    MIR_op_t *p = realloc(b->ops, (size_t)cap * sizeof *p);
    if (!p)
      FAIL("out of memory");
    b->ops = p;
    b->opcap = cap;
  }
  return b->ops;
aiwn_fail:
  return NULL;
}
static Val *valbuf(Be *b, int n) {
  if (n > b->call_val_cap) {
    int cap = b->call_val_cap ? b->call_val_cap : 8;
    while (cap < n)
      cap *= 2;
    Val *p = realloc(b->call_vals, (size_t)cap * sizeof *p);
    if (!p)
      FAIL("out of memory");
    b->call_vals = p;
    b->call_val_cap = cap;
  }
  return b->call_vals;
aiwn_fail:
  return NULL;
}
static MIR_reg_t *regbuf(Be *b, int n) {
  if (n > b->call_reg_cap) {
    int cap = b->call_reg_cap ? b->call_reg_cap : 8;
    while (cap < n)
      cap *= 2;
    MIR_reg_t *p = realloc(b->call_regs, (size_t)cap * sizeof *p);
    if (!p)
      FAIL("out of memory");
    b->call_regs = p;
    b->call_reg_cap = cap;
  }
  return b->call_regs;
aiwn_fail:
  return NULL;
}
static int *flagbuf(Be *b, int n) {
  if (n > b->call_flag_cap) {
    int cap = b->call_flag_cap ? b->call_flag_cap : 8;
    while (cap < n)
      cap *= 2;
    int *p = realloc(b->call_flags, (size_t)cap * sizeof *p);
    if (!p)
      FAIL("out of memory");
    b->call_flags = p;
    b->call_flag_cap = cap;
  }
  return b->call_flags;
aiwn_fail:
  return NULL;
}

static MIR_reg_t reg_slot(Be *b, RegMap *map, int64_t id, MIR_type_t ty) {
  for (int i = 0; i < map->n; i++)
    if (map->ids[i] == id)
      return map->v[i];
  if (map->n == map->cap) {
    int cap = map->cap ? map->cap * 2 : 16;
    MIR_reg_t *v = realloc(map->v, (size_t)cap * sizeof *v);
    int64_t *ids = realloc(map->ids, (size_t)cap * sizeof *ids);
    if (!v || !ids)
      FAIL("out of memory");
    map->v = v;
    map->ids = ids;
    map->cap = cap;
  }
  map->ids[map->n] = id;
  map->v[map->n] = new_reg(b, ty);
  return map->v[map->n++];
aiwn_fail:
  return 0;
}

static void ap(Be *b, MIR_insn_t in) {
  MIR_append_insn(b->ctx, b->func, in);
}
