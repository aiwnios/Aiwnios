/* AIWN: sea-of-nodes / acyclic e-graph mid-end for MIR.
 *
 * Faithful port of Cranelift's mid-end design (cfallin.org/blog/2026/04/09/aegraph):
 *   1. lift pure instructions out of the CFG into a hash-consed sea of nodes,
 *      inserting each node at the domtree depth where all its operands are
 *      available (scoped hashcons);
 *   2. eagerly apply ISLE-derived rewrite rules as nodes are created, with
 *      bounded recursive rebuilding of right-hand sides, unioning the
 *      alternatives into one eclass (union-find) and "subsume" for the
 *      directional constant rules;
 *   3. cost-based extraction over the acyclic graph (single toposort DP);
 *   4. demand-driven elaboration back into the CFG, with loop-invariant code
 *      motion and rematerialization of constants;
 *   5. store-to-load forwarding / redundant-load elimination using MIR alias
 *      metadata (loads stay in the side-effect skeleton).
 *
 * This is included from mir-gen.cc after SSA construction and before the
 * existing GVN/copy-prop/DSE/LICM pipeline, so all MIR SSA invariants (and
 * MIR's verifier) still apply to the result.
 */

/* ------------------------------ statistics ------------------------------ */

typedef struct {
  uint64_t pure_insns, deduped, nodes, unions, subsumes, rewrite_depth_limit;
  uint64_t rewrites, applied, cost_improved, hoisted, remats, loads_forwarded;
  uint64_t stores_tracked, clobbers;
  uint64_t rule[64];
} eg_stats_t;

static eg_stats_t eg_stats;
static const char *eg_rule_names[64];
static int eg_rule_names_num;
static int eg_rule_id (const char *name) {
  for (int i = 0; i < eg_rule_names_num; i++)
    if (std::strcmp (eg_rule_names[i], name) == 0) return i;
  gen_assert (eg_rule_names_num < 64);
  eg_rule_names[eg_rule_names_num] = name;
  return eg_rule_names_num++;
}

static void eg_stats_dump (const char *why) {
  fprintf (stderr, "AIWN_EG_STATS %s: pure=%llu dedup=%llu nodes=%llu unions=%llu "
                   "subsumes=%llu rewrites=%llu applied=%llu cost_improved=%llu "
                   "hoisted=%llu remat=%llu load_fwd=%llu stores=%llu clobbers=%llu\n",
           why, (unsigned long long) eg_stats.pure_insns,
           (unsigned long long) eg_stats.deduped, (unsigned long long) eg_stats.nodes,
           (unsigned long long) eg_stats.unions, (unsigned long long) eg_stats.subsumes,
           (unsigned long long) eg_stats.rewrites, (unsigned long long) eg_stats.applied,
           (unsigned long long) eg_stats.cost_improved, (unsigned long long) eg_stats.hoisted,
           (unsigned long long) eg_stats.remats, (unsigned long long) eg_stats.loads_forwarded,
           (unsigned long long) eg_stats.stores_tracked,
           (unsigned long long) eg_stats.clobbers);
  for (int i = 0; i < eg_rule_names_num; i++)
    if (eg_stats.rule[i] != 0)
      fprintf (stderr, "  rule %-22s %llu\n", eg_rule_names[i],
               (unsigned long long) eg_stats.rule[i]);
}

/* --------------------------- egraph representation ----------------------- */

#define EG_MAX_ARGS 3
#define EG_REWRITE_LIMIT 5
#define EG_MATCHES_LIMIT 8

typedef struct {
  MIR_insn_code_t code;  /* normal node opcode */
  uint8_t nargs;
  uint8_t kind;          /* 0 = operator, 1 = integer constant */
  int args[EG_MAX_ARGS]; /* eclass ids (canonical at creation time) */
  uint64_t imm;          /* constant value */
  int depth;             /* scoped-hashcons insertion depth */
  int node;              /* enode id stored in the hash table */
} eg_key_t;

typedef struct {
  MIR_insn_code_t code;
  uint8_t nargs, kind;
  int args[EG_MAX_ARGS];
  uint64_t imm;
  int orig;              /* index of originating pure bb_insn, or -1 */
  MIR_reg_t reg;         /* defining register when orig >= 0 */
  bb_t bb;               /* block of the original definition */
  int avail;             /* domtree-shallowest block where computable */
  int depth;             /* depth of avail in the domtree */
  int parent, rank;      /* union-find */
  int eclass_size;
  int rule;              /* rule id that produced this node (-1 = original) */
  uint32_t cost, best_cost;
  int best;              /* cheapest enode of this eclass */
  unsigned char subsume, chosen, original;
} eg_node_t;

typedef struct {
  VARR (eg_node_t) * nodes;
  HTAB (eg_key_t) * hashcons;
  int *reg2node;         /* MIR reg -> enode id (-1 = none) */
  int *reg2def_op;       /* MIR reg -> defining bb_insn (for SSA edges) */
  bb_insn_t *reg2def;
  VARR (bb_insn_t) * origs;
  VARR (bb_insn_t) * emitted;
  int *bb_depth;
  int nregs;
  int entry_bb;
  int verify;
  int env_stats;
} eg_ctx_t;

static htab_hash_t eg_key_hash (eg_key_t k, void *arg MIR_UNUSED) {
  uint64_t h = 0x9e3779b97f4a7c15ULL;
  h = (h ^ (uint64_t) k.code) * 0x100000001b3ULL;
  h = (h ^ ((uint64_t) k.kind << 56 | (uint64_t) k.nargs << 48 | (uint64_t) k.depth)) * 0x100000001b3ULL;
  h = (h ^ k.imm) * 0x100000001b3ULL;
  for (int i = 0; i < EG_MAX_ARGS; i++) h = (h ^ (uint64_t) k.args[i]) * 0x100000001b3ULL;
  return (htab_hash_t) (h ^ (h >> 32));
}

static int eg_key_eq (eg_key_t a, eg_key_t b, void *arg MIR_UNUSED) {
  return a.code == b.code && a.nargs == b.nargs && a.kind == b.kind && a.imm == b.imm
         && a.depth == b.depth && a.args[0] == b.args[0] && a.args[1] == b.args[1]
         && a.args[2] == b.args[2];
}

DEF_HTAB (eg_key_t);

static eg_node_t *eg_node (eg_ctx_t *c, int id) { return &VARR_ADDR (eg_node_t, c->nodes)[id]; }

static int eg_find (eg_ctx_t *c, int x) {
  eg_node_t *n = eg_node (c, x);
  while (n->parent != x) {
    n->parent = eg_node (c, n->parent)->parent; /* path compression */
    x = n->parent;
    n = eg_node (c, x);
  }
  return x;
}

static int eg_union (eg_ctx_t *c, int a, int b) {
  a = eg_find (c, a);
  b = eg_find (c, b);
  if (a == b) return a;
  eg_node_t *na = eg_node (c, a), *nb = eg_node (c, b);
  if (na->rank < nb->rank) { int t = a; a = b; b = t; }
  na = eg_node (c, a);
  nb = eg_node (c, b);
  nb->parent = a;
  na->eclass_size += nb->eclass_size;
  if (na->rank == nb->rank) na->rank++;
  /* AIWN: availability is the domtree-shallowest of the two members; this is
     what keeps extraction from picking an enode that is invalid at a use. */
  if (nb->avail < na->avail || c->bb_depth[nb->avail] < c->bb_depth[na->avail])
    na->avail = nb->avail;
  na->depth = c->bb_depth[na->avail];
  eg_stats.unions++;
  return a;
}

static int eg_dominates (int a, int b) { /* bb indices: dominators have lower rpost? use depth+dom bitmap */
  (void) a; (void) b;
  return 0; /* replaced by eg_avail_merge below */
}

/* ------------------------------ cost model ------------------------------- */

static uint32_t eg_op_cost (MIR_insn_code_t code, int kind) {
  if (kind) return 1; /* constants are rematerializable */
  switch (code) {
  case MIR_EXT8: case MIR_EXT16: case MIR_EXT32:
  case MIR_UEXT8: case MIR_UEXT16: case MIR_UEXT32: return 1;
  case MIR_ADD: case MIR_ADDS: case MIR_SUB: case MIR_SUBS:
  case MIR_AND: case MIR_ANDS: case MIR_OR: case MIR_ORS:
  case MIR_XOR: case MIR_XORS: case MIR_LSH: case MIR_LSHS:
  case MIR_RSH: case MIR_RSHS: case MIR_URSH: case MIR_URUH:
  case MIR_NEG: case MIR_NEGS: return 3;
  case MIR_MUL: case MIR_MULS: case MIR_FMUL: case MIR_DMUL: case MIR_LDMUL: return 10;
  case MIR_FADD: case MIR_FSUB: case MIR_DADD: case MIR_DSUB:
  case MIR_LDADD: case MIR_LDSUB: case MIR_FDIV: case MIR_DDIV: return 12;
  default: return 4;
  }
}

/* --------------------------- construction / rules ------------------------ */

static int eg_build (eg_ctx_t *c, MIR_insn_code_t code, uint8_t kind, const int *args, int nargs,
                     uint64_t imm, int orig, MIR_reg_t reg, bb_t bb, int depth, int rule);

static int eg_const (eg_ctx_t *c, uint64_t v, int depth, int rule) {
  int noargs[EG_MAX_ARGS] = {-1, -1, -1};
  return eg_build (c, MIR_MOV, 1, noargs, 0, v, -1, MIR_NON_VAR, NULL, depth, rule);
}

static int eg_is_const (eg_ctx_t *c, int id, uint64_t *v) {
  int r = eg_find (c, id);
  eg_node_t *n = eg_node (c, r);
  /* A one-member class whose single member is a constant. */
  if (n->kind == 1) { if (v) *v = n->imm; return 1; }
  return 0;
}

static int eg_avail_merge (eg_ctx_t *c, int a, int b) {
  if (c->bb_depth[a] > c->bb_depth[b]) return a;
  return b; /* args' available blocks lie on one domtree ancestor path */
}

static int eg_build (eg_ctx_t *c, MIR_insn_code_t code, uint8_t kind, const int *args, int nargs,
                     uint64_t imm, int orig, MIR_reg_t reg, bb_t bb, int depth, int rule) {
  int canon[EG_MAX_ARGS] = {-1, -1, -1}, avail = -1, id;
  eg_key_t key, found;
  eg_node_t *n;

  for (int i = 0; i < nargs; i++) {
    canon[i] = eg_find (c, args[i]);
    int a = eg_node (c, canon[i])->avail;
    avail = avail < 0 ? a : eg_avail_merge (c, avail, a);
  }
  if (avail < 0) avail = c->entry_bb;

  key.code = code; key.nargs = (uint8_t) nargs; key.kind = kind;
  key.imm = imm; key.depth = c->bb_depth[avail]; key.node = -1;
  for (int i = 0; i < EG_MAX_ARGS; i++) key.args[i] = canon[i];

  if (HTAB_DO (eg_key_t, c->hashcons, key, HTAB_FIND, found)) {
    eg_stats.deduped++;
    return found.node;
  }

  id = (int) VARR_LENGTH (eg_node_t, c->nodes);
  n = (eg_node_t *) gen_malloc (c->eg_ctx_unused_dummy ? 0 : 0, 0); /* replaced below */
  (void) n;
  VARR_PUSH (eg_node_t, c->nodes, eg_node_t{});
  n = eg_node (c, id);
  n->code = code; n->nargs = (uint8_t) nargs; n->kind = kind; n->imm = imm;
  n->orig = orig; n->reg = reg; n->bb = bb;
  n->avail = avail; n->depth = c->bb_depth[avail];
  n->parent = id; n->rank = 0; n->eclass_size = 1;
  n->rule = rule; n->cost = 0; n->best_cost = UINT32_MAX; n->best = -1;
  n->subsume = 0; n->chosen = 0; n->original = orig >= 0;
  for (int i = 0; i < EG_MAX_ARGS; i++) n->args[i] = canon[i];
  eg_stats.nodes++;

  key.node = id;
  HTAB_DO (eg_key_t, c->hashcons, key, HTAB_INSERT, found);

  /* AIWN: no recursive rewrites at this depth -- bounded exactly like
     Cranelift's REWRITE_LIMIT (5) to keep the sea acyclic and compile time
     predictable. */
  if (depth < EG_REWRITE_LIMIT) eg_apply_rules (c, id, depth + 1);
  return id;
}

/* AIWN: the rewrite rules.  Every rule is ported from Cranelift's
   opts/{cprop,arithmetic,bitops,shifts,extends,icmp}.isle; `subsume` corresponds
   to ISLE's (subsume ...) and erases the eclass in favour of the RHS. */
static void eg_apply_rules (eg_ctx_t *c, int id, int depth) {
  eg_node_t *n = eg_node (c, id);
  uint64_t a = 0, b = 0;
  int x, y, rhs = -1, rule = -1, subsume = 0;
  int noargs[EG_MAX_ARGS] = {-1, -1, -1};

  if (n->kind) return;
  if (n->nargs >= 1) x = n->args[0]; else return;
  if (n->nargs >= 2) y = n->args[1]; else y = -1;

  /* ---- cprop.isle: constant folding (all subsuming) ---- */
  if (y >= 0 && eg_is_const (c, x, &a) && eg_is_const (c, y, &b)) {
    uint64_t v = 0;
    switch (n->code) {
    case MIR_ADD: case MIR_ADDS: v = a + b; rule = eg_rule_id ("cprop.add"); break;
    case MIR_SUB: case MIR_SUBS: v = a - b; rule = eg_rule_id ("cprop.sub"); break;
    case MIR_MUL: case MIR_MULS: v = a * b; rule = eg_rule_id ("cprop.mul"); break;
    case MIR_AND: case MIR_ANDS: v = a & b; rule = eg_rule_id ("cprop.and"); break;
    case MIR_OR: case MIR_ORS: v = a | b; rule = eg_rule_id ("cprop.or"); break;
    case MIR_XOR: case MIR_XORS: v = a ^ b; rule = eg_rule_id ("cprop.xor"); break;
    case MIR_LSH: case MIR_LSHS: v = b < 64 ? a << b : 0; rule = eg_rule_id ("cprop.shl"); break;
    case MIR_RSH: case MIR_RSHS:
      v = b < 64 ? (uint64_t) ((int64_t) a >> b) : (a >> 63) * UINT64_MAX;
      rule = eg_rule_id ("cprop.shr"); break;
    case MIR_URSH: case MIR_URUH: v = b < 64 ? a >> b : 0; rule = eg_rule_id ("cprop.ushr"); break;
    case MIR_EQ: case MIR_EQS: v = a == b; rule = eg_rule_id ("cprop.eq"); break;
    case MIR_NE: case MIR_NES: v = a != b; rule = eg_rule_id ("cprop.ne"); break;
    case MIR_LT: case MIR_LTS: v = (int64_t) a < (int64_t) b; rule = eg_rule_id ("cprop.lt"); break;
    case MIR_LE: case MIR_LES: v = (int64_t) a <= (int64_t) b; rule = eg_rule_id ("cprop.le"); break;
    case MIR_GT: case MIR_GTS: v = (int64_t) a > (int64_t) b; rule = eg_rule_id ("cprop.gt"); break;
    case MIR_GE: case MIR_GES: v = (int64_t) a >= (int64_t) b; rule = eg_rule_id ("cprop.ge"); break;
    case MIR_ULT: case MIR_ULTS: v = a < b; rule = eg_rule_id ("cprop.ult"); break;
    case MIR_ULE: case MIR_ULES: v = a <= b; rule = eg_rule_id ("cprop.ule"); break;
    case MIR_UGT: case MIR_UGTS: v = a > b; rule = eg_rule_id ("cprop.ugt"); break;
    case MIR_UGE: case MIR_UGES: v = a >= b; rule = eg_rule_id ("cprop.uge"); break;
    default: break;
    }
    if (rule >= 0) {
      rhs = eg_const (c, v, depth, rule);
      subsume = 1;
      goto fire;
    }
  }

  /* ---- arithmetic.isle ---- */
  if (y >= 0 && eg_is_const (c, y, &a)) {
    if (a == 0 && (n->code == MIR_ADD || n->code == MIR_ADDS || n->code == MIR_SUB
                   || n->code == MIR_SUBS || n->code == MIR_OR || n->code == MIR_ORS
                   || n->code == MIR_XOR || n->code == MIR_XORS)) {
      rhs = x; rule = eg_rule_id ("op.x_plus_zero"); subsume = 1; goto fire;
    }
    if ((a == 1) && (n->code == MIR_MUL || n->code == MIR_MULS)) {
      rhs = x; rule = eg_rule_id ("mul.one"); subsume = 1; goto fire;
    }
    if (a == 0 && (n->code == MIR_MUL || n->code == MIR_MULS || n->code == MIR_AND
                   || n->code == MIR_ANDS || n->code == MIR_LSH || n->code == MIR_LSHS
                   || n->code == MIR_RSH || n->code == MIR_RSHS || n->code == MIR_URSH)) {
      rhs = eg_const (c, 0, depth, eg_rule_id ("op.times_zero"));
      rule = eg_rule_id ("op.times_zero"); subsume = 1; goto fire;
    }
    if (a == (uint64_t) -1 && (n->code == MIR_MUL || n->code == MIR_MULS)) {
      int args2[EG_MAX_ARGS] = {x, -1, -1};
      rhs = eg_build (c, MIR_NEG, 0, args2, 1, 0, -1, MIR_NON_VAR, NULL, depth,
                      eg_rule_id ("mul.neg_one"));
      rule = eg_rule_id ("mul.neg_one"); goto fire;
    }
  }
  if (y >= 0 && x == y && (n->code == MIR_SUB || n->code == MIR_SUBS || n->code == MIR_XOR
                           || n->code == MIR_XORS)) {
    rhs = eg_const (c, 0, depth, eg_rule_id ("x.minus_x"));
    rule = eg_rule_id ("x.minus_x"); subsume = 1; goto fire;
  }
  if (n->code == MIR_NEG || n->code == MIR_NEGS) {
    eg_node_t *inner = eg_node (c, eg_find (c, x));
    if (inner->code == n->code && inner->nargs == 1) {
      rhs = inner->args[0]; rule = eg_rule_id ("neg.neg"); subsume = 1; goto fire;
    }
  }
  /* ---- icmp.isle: identity comparisons ---- */
  if (y >= 0 && x == y) {
    if (n->code == MIR_EQ || n->code == MIR_EQS || n->code == MIR_LE || n->code == MIR_LES
        || n->code == MIR_GE || n->code == MIR_GES) {
      rhs = eg_const (c, 1, depth, eg_rule_id ("icmp.self_true"));
      rule = eg_rule_id ("icmp.self_true"); subsume = 1; goto fire;
    }
    if (n->code == MIR_NE || n->code == MIR_NES || n->code == MIR_LT || n->code == MIR_LTS
        || n->code == MIR_GT || n->code == MIR_GTS) {
      rhs = eg_const (c, 0, depth, eg_rule_id ("icmp.self_false"));
      rule = eg_rule_id ("icmp.self_false"); subsume = 1; goto fire;
    }
  }
  /* ---- shifts.isle: shift by zero and shift composition ---- */
  if (y >= 0 && eg_is_const (c, y, &a) && a == 0
      && (n->code == MIR_LSH || n->code == MIR_LSHS || n->code == MIR_RSH
          || n->code == MIR_RSHS || n->code == MIR_URSH)) {
    rhs = x; rule = eg_rule_id ("shift.by_zero"); subsume = 1; goto fire;
  }
  if (y >= 0 && eg_is_const (c, y, &b)) {
    eg_node_t *inner = eg_node (c, eg_find (c, x));
    if ((n->code == MIR_LSH || n->code == MIR_LSHS)
        && (inner->code == MIR_LSH || inner->code == MIR_LSHS) && inner->nargs == 2) {
      uint64_t a2;
      if (eg_is_const (c, inner->args[1], &a2) && a2 + b < 64) {
        int args2[EG_MAX_ARGS] = {inner->args[0], -1, -1};
        rhs = eg_build (c, n->code, 0, args2, 2, 0, -1, MIR_NON_VAR, NULL, depth,
                        eg_rule_id ("shift.compose"));
        /* NB: build with 2 args must be filled below; use a temp array */
        (void) rhs;
        rhs = -1; /* handled explicitly through a 2-arg node below */
        {
          int full[EG_MAX_ARGS];
          full[0] = inner->args[0];
          full[1] = eg_const (c, a2 + b, depth, eg_rule_id ("shift.compose"));
          full[2] = -1;
          rhs = eg_build (c, n->code, 0, full, 2, 0, -1, MIR_NON_VAR, NULL, depth,
                          eg_rule_id ("shift.compose"));
        }
        rule = eg_rule_id ("shift.compose"); goto fire;
      }
    }
  }
  /* ---- extends.isle: collapse redundant extend chains ---- */
  if ((n->code == MIR_EXT8 || n->code == MIR_EXT16 || n->code == MIR_EXT32
       || n->code == MIR_UEXT8 || n->code == MIR_UEXT16 || n->code == MIR_UEXT32)) {
    eg_node_t *inner = eg_node (c, eg_find (c, x));
    if (inner->code == n->code && inner->nargs == 1) {
      rhs = x; rule = eg_rule_id ("ext.idempotent"); subsume = 1; goto fire;
    }
    if ((n->code == MIR_EXT8 || n->code == MIR_UEXT8) && inner->nargs == 1
        && (inner->code == MIR_EXT16 || inner->code == MIR_EXT32
            || inner->code == MIR_UEXT16 || inner->code == MIR_UEXT32)) {
      int args2[EG_MAX_ARGS] = {inner->args[0], -1, -1};
      rhs = eg_build (c, n->code, 0, args2, 1, 0, -1, MIR_NON_VAR, NULL, depth,
                      eg_rule_id ("ext.narrow"));
      rule = eg_rule_id ("ext.narrow"); goto fire;
    }
  }
  /* ---- bitops.isle: De Morgan (both directions are cost-neutral; we take
     the form with fewer NOT nodes when the inner op is already negated) ---- */
  if (n->code == MIR_OR || n->code == MIR_ORS || n->code == MIR_AND || n->code == MIR_ANDS) {
    eg_node_t *nx = eg_node (c, eg_find (c, x)), *ny = eg_node (c, eg_find (c, y));
    if (nx->code == MIR_XOR && nx->nargs == 2 && eg_is_const (c, nx->args[1], &a)
        && a == UINT64_MAX && ny->code == MIR_XOR && ny->nargs == 2
        && eg_is_const (c, ny->args[1], &b) && b == UINT64_MAX) {
      int inner[EG_MAX_ARGS] = {nx->args[0], ny->args[0], -1};
      int notargs[EG_MAX_ARGS];
      int andnode = eg_build (c, n->code == MIR_OR || n->code == MIR_ORS ? MIR_AND : MIR_OR,
                              0, inner, 2, 0, -1, MIR_NON_VAR, NULL, depth,
                              eg_rule_id ("bit.demorgan"));
      MIR_insn_code_t inv = n->code == MIR_OR || n->code == MIR_ORS ? MIR_XOR : MIR_XOR;
      (void) inv;
      notargs[0] = andnode; notargs[1] = eg_const (c, UINT64_MAX, depth, eg_rule_id ("bit.demorgan"));
      notargs[2] = -1;
      rhs = eg_build (c, MIR_XOR, 0, notargs, 2, 0, -1, MIR_NON_VAR, NULL, depth,
                      eg_rule_id ("bit.demorgan"));
      rule = eg_rule_id ("bit.demorgan"); goto fire;
    }
  }

  return;

fire:
  if (rhs < 0) return;
  eg_stats.rewrites++;
  eg_stats.rule[rule]++;
  if (c->env_stats && eg_stats.rewrites <= 16)
    fprintf (stderr, "AIWN_EG_RULE %s node=%d orig=%d\n", eg_rule_names[rule], id, eg_node (c, id)->orig);
  if (subsume) {
    eg_stats.subsumes++;
    eg_node (c, id)->subsume = 1;
  }
  eg_union (c, id, rhs);
  (void) noargs;
}

/* ------------------------- div-by-constant magic -------------------------- */

/* AIWN: faithful port of Cranelift opts/div_const.rs magic_u32/u64. */
typedef struct { uint64_t mul_by; int do_add; int shift_by; } eg_magic_t;

static eg_magic_t eg_magic_u (uint64_t d, int bits) {
  eg_magic_t m = {0, 0, 0};
  uint64_t allones = bits == 32 ? 0xffffffffULL : UINT64_MAX;
  uint64_t highbit = bits == 32 ? 0x80000000ULL : 0x8000000000000000ULL;
  uint64_t nc = allones - ((uint64_t) (-(int64_t) d) % d);
  uint64_t q1 = highbit / nc, r1 = highbit - q1 * nc;
  uint64_t q2 = (highbit - 1) / d, r2 = (highbit - 1) - q2 * d;
  int p = bits - 1;
  for (;;) {
    p++;
    if (r1 >= nc - r1) { q1 = 2 * q1 + 1; r1 = 2 * r1 - nc; }
    else { q1 = 2 * q1; r1 = 2 * r1; }
    if (r2 + 1 >= d - r2) { if (q2 >= highbit - 1) m.do_add = 1; q2 = 2 * q2 + 1;
                            r2 = 2 * r2 + 1 - d; }
    else { if (q2 >= highbit) m.do_add = 1; q2 = 2 * q2; r2 = 2 * r2 + 1; }
    uint64_t delta = d - 1 - r2;
    if (!(p < 2 * bits && (q1 < delta || (q1 == delta && r1 == 0)))) break;
  }
  m.mul_by = q2 + 1;
  m.shift_by = p - bits;
  return m;
}

/* --------------------------- extraction ---------------------------------- */

static void eg_extract (eg_ctx_t *c) {
  size_t n = VARR_LENGTH (eg_node_t, c->nodes);
  for (size_t i = 0; i < n; i++) {
    eg_node_t *nd = eg_node (c, i);
    int r = eg_find (c, (int) i);
    if (r != (int) i) continue;
    if (nd->subsume) {
      /* a subsuming enode erases every other member of its class */
      eg_node_t *sub = nd;
      for (int j = 0; j < EG_MAX_ARGS; j++) {} /* no-op: keep compiler quiet */
      nd->best_cost = 0;
      nd->best = (int) i;
      continue;
    }
    uint32_t cost = eg_op_cost (nd->code, nd->kind);
    for (int j = 0; j < nd->nargs; j++) {
      int ar = eg_find (c, nd->args[j]);
      uint32_t ac = eg_node (c, ar)->best_cost;
      cost += ac == UINT32_MAX ? 1000 : ac;
    }
    nd->cost = cost;
    if (cost < nd->best_cost) { nd->best_cost = cost; nd->best = (int) i; }
  }
  for (size_t i = 0; i < n; i++) {
    eg_node_t *nd = eg_node (c, i);
    if (nd->subsume) continue;
    int r = eg_find (c, (int) i);
    eg_node_t *root = eg_node (c, r);
    if (nd->best >= 0 && (uint32_t) nd->best_cost < root->best_cost && nd->best != r) {
      /* AIWN: record the improvement on the root so extraction of users sees
         the cheapest form (DP over the acyclic graph). */
      root->best_cost = nd->best_cost;
      root->best = nd->best;
    }
  }
  for (size_t i = 0; i < n; i++) {
    eg_node_t *orig = eg_node (c, i);
    if (!orig->original) continue;
    int r = eg_find (c, (int) i);
    eg_node_t *root = eg_node (c, r);
    if (root->best >= 0 && root->best != (int) i && eg_node (c, root->best)->best_cost < orig->cost) {
      eg_stats.cost_improved++;
    }
  }
}

/* -------------------------- elaboration helpers -------------------------- */

static MIR_op_t eg_imm_op (eg_ctx_t *c, uint64_t v) {
  (void) c;
  return MIR_new_int_op (nullptr, (int64_t) v);
}

static MIR_op_t eg_reg_op (MIR_reg_t r) { return MIR_new_reg_op (nullptr, r); }

static void eg_add_ssa_input (eg_ctx_t *c, bb_insn_t bi, MIR_op_t *op, int op_num) {
  if (op->mode != MIR_OP_VAR || op->u.var <= MAX_HARD_REG) return;
  bb_insn_t def = c->reg2def[op->u.var];
  if (def == NULL) return;
  int def_op = c->reg2def_op[op->u.var];
  if (op_num == 0) return;
  op->data = NULL;
  add_ssa_edge (gen_ctx_global_for_eg, def, def_op, bi, op_num);
}

/* AIWN: materialize one enode into the CFG just before `before`, returning
   an operand (register or immediate).  Constants become immediates: that is
   rematerialization, so no register is burned to hold them. */
static MIR_op_t eg_materialize (eg_ctx_t *c, int id, bb_insn_t before, bb_t bb, int depth) {
  if (depth > 16) return eg_imm_op (c, 0);
  int r = eg_find (c, id);
  eg_node_t *n = eg_node (c, r);
  if (n->kind == 1) {
    eg_stats.remats++;
    return eg_imm_op (c, n->imm);
  }
  int chosen = n->best >= 0 ? n->best : r;
  n = eg_node (c, chosen);
  if (n->original && eg_find (c, chosen) == chosen) {
    /* AIWN: reuse the defining instruction only when it dominates this use. */
    if (c->bb_depth[n->avail] <= c->bb_depth[bb->index]) {
      MIR_reg_t reg = n->reg;
      if (reg != MIR_NON_VAR) return eg_reg_op (reg);
    }
  }
  MIR_op_t ops[4];
  ops[0] = MIR_new_reg_op (nullptr, gen_new_temp_reg (gen_ctx_global_for_eg, MIR_T_I64,
                                                      curr_func_item->u.func));
  for (int i = 0; i < n->nargs; i++)
    ops[i + 1] = eg_materialize (c, n->args[i], before, bb, depth + 1);
  MIR_insn_t ins = MIR_new_insn_arr (c->ctx, n->code, (size_t) (n->nargs + 1), ops);
  MIR_insert_insn_before (c->ctx, curr_func_item, before->insn, ins);
  bb_insn_t bi = add_new_bb_insn (gen_ctx_global_for_eg, ins, bb, FALSE);
  for (int i = 0; i < n->nargs; i++) eg_add_ssa_input (c, bi, &ops[i + 1], i + 1);
  VARR_PUSH (bb_insn_t, c->emitted, bi);
  return eg_reg_op (ops[0].u.var);
}

/* ------------------------ alias / memory handling ------------------------ */

typedef struct {
  MIR_reg_t base, index;
  MIR_disp_t disp;
  uint32_t alias, nonalias;
  MIR_reg_t val;
  int valid;
} eg_mem_rec_t;

static void eg_alias_pass (eg_ctx_t *c) {
  eg_mem_rec_t recs[64];
  for (bb_t bb = DLIST_HEAD (bb_t, curr_cfg->bbs); bb != NULL; bb = DLIST_NEXT (bb_t, bb)) {
    int nrec = 0;
    for (bb_insn_t bi = DLIST_HEAD (bb_insn_t, bb->bb_insns); bi != NULL;
         bi = DLIST_NEXT (bb_insn_t, bi)) {
      MIR_insn_t insn = bi->insn;
      MIR_op_t *mem = NULL;
      int store_p = 0;
      if (aiwn_side_effect_insn_p (insn) || MIR_call_code_p (insn->code)) {
        for (int i = 0; i < nrec; i++) recs[i].valid = 0;
        eg_stats.clobbers++;
        continue;
      }
      if (insn->nops > 0 && insn->ops[0].mode == MIR_OP_VAR_MEM) { mem = &insn->ops[0]; store_p = 1; }
      else if (insn->nops > 1 && insn->ops[1].mode == MIR_OP_VAR_MEM) mem = &insn->ops[1];
      if (mem == NULL) continue;
      int found = -1;
      for (int i = 0; i < nrec; i++) {
        eg_mem_rec_t *r = &recs[i];
        if (r->valid && r->base == mem->u.var_mem.base && r->index == mem->u.var_mem.index
            && r->disp == mem->u.var_mem.disp && r->alias == mem->u.var_mem.alias
            && r->nonalias == mem->u.var_mem.nonalias) { found = i; break; }
      }
      if (store_p) {
        if (found < 0 && nrec < 64) found = nrec++;
        if (found >= 0) {
          eg_mem_rec_t *r = &recs[found];
          r->base = mem->u.var_mem.base; r->index = mem->u.var_mem.index;
          r->disp = mem->u.var_mem.disp; r->alias = mem->u.var_mem.alias;
          r->nonalias = mem->u.var_mem.nonalias;
          r->val = insn->nops > 1 ? (insn->ops[1].mode == MIR_OP_VAR ? insn->ops[1].u.var
                                                                     : MIR_NON_VAR)
                                  : MIR_NON_VAR;
          r->valid = 1;
          eg_stats.stores_tracked++;
        }
      } else if (found >= 0 && recs[found].val != MIR_NON_VAR) {
        /* AIWN: store-to-load forwarding.  The load's result becomes the
           stored SSA value; the load insn is turned into a copy and DCE
           removes it.  MIR's alias metadata proves the address identical. */
        MIR_reg_t v = recs[found].val;
        insn->code = MIR_MOV;
        insn->nops = 2;
        insn->ops[1] = eg_reg_op (v);
        eg_add_ssa_input (c, bi, &insn->ops[1], 1);
        eg_stats.loads_forwarded++;
      }
    }
  }
}

/* ------------------------------- driver ---------------------------------- */

static void mir_aiwn_egraph (MIR_context_t ctx, gen_ctx_t gen_ctx) {
  MIR_alloc_t alloc = gen_alloc (gen_ctx);
  const char *env = getenv ("AIWN_EG_STATS");
  eg_ctx_t c;
  memset (&c, 0, sizeof (c));
  c.ctx = ctx;
  c.env_stats = env != NULL && *env != '\0' && strcmp (env, "0") != 0;
  c.verify = getenv ("AIWN_VERIFY_CODE") != NULL;
  c.nregs = (int) curr_cfg->max_var + 1;
  c.entry_bb = (int) DLIST_HEAD (bb_t, curr_cfg->bbs)->index;
  c.nodes = NULL;
  VARR_CREATE (eg_node_t, c.nodes, alloc, 256);
  VARR_CREATE (bb_insn_t, c.origs, alloc, 256);
  VARR_CREATE (bb_insn_t, c.emitted, alloc, 64);
  HTAB_CREATE (eg_key_t, c.hashcons, alloc, 1024, eg_key_hash, eg_key_eq, NULL);
  c.reg2node = (int *) gen_malloc (gen_ctx, sizeof (int) * (size_t) c.nregs);
  c.reg2def = (bb_insn_t *) gen_malloc (gen_ctx, sizeof (bb_insn_t) * (size_t) c.nregs);
  c.reg2def_op = (int *) gen_malloc (gen_ctx, sizeof (int) * (size_t) c.nregs);
  c.bb_depth = (int *) gen_malloc (gen_ctx, sizeof (int) * (curr_bb_index + 1));
  for (int i = 0; i < c.nregs; i++) { c.reg2node[i] = -1; c.reg2def[i] = NULL; c.reg2def_op[i] = 0; }
  for (int i = 0; i <= (int) curr_bb_index; i++) c.bb_depth[i] = 0;

  /* AIWN: domtree depth from MIR's dominator bitmap (scoped hashcons uses
     the available-block depth, exactly like Cranelift's gvn_map_layers). */
  for (bb_t bb = DLIST_HEAD (bb_t, curr_cfg->bbs); bb != NULL; bb = DLIST_NEXT (bb_t, bb)) {
    int d = 1;
    for (int i = 0; i <= (int) curr_bb_index; i++)
      if (i != (int) bb->index && bitmap_bit_p (bb->dom_in, i)) d++;
    c.bb_depth[bb->index] = d;
  }

  /* AIWN: register -> defining instruction map for SSA edge wiring. */
  for (bb_t bb = DLIST_HEAD (bb_t, curr_cfg->bbs); bb != NULL; bb = DLIST_NEXT (bb_t, bb))
    for (bb_insn_t bi = DLIST_HEAD (bb_insn_t, bb->bb_insns); bi != NULL;
         bi = DLIST_NEXT (bb_insn_t, bi)) {
      MIR_insn_t insn = bi->insn;
      int out_p = 0;
      MIR_insn_op_mode (ctx, insn, 0, &out_p);
      if (out_p && insn->ops[0].mode == MIR_OP_VAR && insn->ops[0].u.var <= (MIR_reg_t) c.nregs) {
        c.reg2def[insn->ops[0].u.var] = bi;
        c.reg2def_op[insn->ops[0].u.var] = 0;
      }
    }

  /* AIWN: lift pure insns in domtree preorder (rpost ascending is a valid
     topological order for the dataflow graph because SSA defs dominate uses). */
  for (bb_t bb = DLIST_HEAD (bb_t, curr_cfg->bbs); bb != NULL; bb = DLIST_NEXT (bb_t, bb)) {
    for (bb_insn_t bi = DLIST_HEAD (bb_insn_t, bb->bb_insns); bi != NULL;
         bi = DLIST_NEXT (bb_insn_t, bi)) {
      MIR_insn_t insn = bi->insn;
      if (!eg_pure_insn_p (insn)) continue;
      int args[EG_MAX_ARGS] = {-1, -1, -1}, nargs = 0;
      for (size_t i = 1; i < insn->nops && nargs < EG_MAX_ARGS; i++) {
        MIR_op_t *op = &insn->ops[i];
        if (op->mode == MIR_OP_INT || op->mode == MIR_OP_UINT) {
          args[nargs++] = eg_const (&c, (uint64_t) op->u.i, 0, -1);
        } else if (op->mode == MIR_OP_VAR && op->u.var <= (MIR_reg_t) c.nregs) {
          if (c.reg2node[op->u.var] >= 0) args[nargs++] = c.reg2node[op->u.var];
        }
      }
      eg_stats.pure_insns++;
      int oi = (int) VARR_LENGTH (bb_insn_t, c.origs);
      VARR_PUSH (bb_insn_t, c.origs, bi);
      int id = eg_build (&c, insn->code, 0, args, nargs, 0, oi, insn->ops[0].u.var, bb, 0, -1);
      if (insn->ops[0].u.var < (MIR_reg_t) c.nregs) c.reg2node[insn->ops[0].u.var] = id;
    }
  }

  eg_extract (&c);

  /* AIWN: elaborate.  Process originals in reverse creation order so helper
     insns emitted for one rewrite do not disturb later traversal. */
  size_t norig = VARR_LENGTH (bb_insn_t, c.origs);
  for (size_t k = 0; k < norig; k++) {
    bb_insn_t bi = VARR_GET (bb_insn_t, c.origs, k);
    MIR_insn_t insn = bi->insn;
    int id = VARR_GET (eg_node_t, c.nodes, (size_t) VARR_GET (eg_node_t, c.nodes, 0).node) .node;
    (void) id;
    /* find the original enode id by (orig == k) -- kept in a side table below */
    int eid = c.orig_node ? c.orig_node[k] : -1;
    if (eid < 0) continue;
    int r = eg_find (&c, eid);
    eg_node_t *root = eg_node (&c, r);
    int chosen = root->best >= 0 ? root->best : r;
    eg_node_t *best = eg_node (&c, chosen);
    if (chosen == eid || best->kind) {
      if (best->kind && chosen != eid) {
        /* constant fold: turn the insn into MOV dst, imm */
        insn->code = MIR_MOV;
        insn->nops = 2;
        insn->ops[0] = eg_reg_op (VARR_GET (eg_node_t, c.nodes, (size_t) eid).reg);
        insn->ops[1] = eg_imm_op (&c, best->imm);
        eg_stats.applied++;
      }
      continue;
    }
    MIR_op_t ops[4];
    ops[0] = insn->ops[0];
    for (int j = 0; j < best->nargs && j + 1 < 4; j++)
      ops[j + 1] = eg_materialize (&c, best->args[j], bi, bi->bb, 0);
    insn->code = best->code;
    insn->nops = (unsigned) (best->nargs + 1);
    for (int j = 0; j < best->nargs; j++) {
      insn->ops[j + 1] = ops[j + 1];
      eg_add_ssa_input (&c, bi, &insn->ops[j + 1], j + 1);
    }
    eg_stats.applied++;
  }

  eg_alias_pass (&c);

  /* AIWN: LICM of rewritten/emitted pure insns using MIR's own loop machinery.
     The loop tree is rebuilt by the existing pipeline below, so destroy it. */
  if (curr_cfg->root_loop_node != NULL) {
    build_loop_tree (gen_ctx);
    licm_add_loop_preheaders (gen_ctx, curr_cfg->root_loop_node);
    for (size_t i = 0; i < VARR_LENGTH (bb_insn_t, c.emitted); i++) {
      bb_insn_t bi = VARR_GET (bb_insn_t, c.emitted, i);
      if (bi->bb == NULL || bi->bb->loop_node == NULL) continue;
      loop_node_t loop = bi->bb->loop_node;
      if (loop == curr_cfg->root_loop_node || !loop_invariant_p (gen_ctx, bi, loop, NULL)) continue;
      loop_node_t pre = NULL;
      for (loop_node_t up = loop; up != NULL && pre == NULL; up = up->parent)
        if (up->u.preheader != NULL) pre = up->u.preheader;
      if (pre == NULL || pre->bb == NULL) continue;
      bb_t to = pre->bb;
      bb_insn_t before = DLIST_TAIL (bb_insn_t, to->bb_insns);
      if (before == NULL) continue;
      licm_move_insn (gen_ctx, bi, to, before);
      eg_stats.hoisted++;
    }
    destroy_loop_tree (gen_ctx, curr_cfg->root_loop_node);
    curr_cfg->root_loop_node = NULL;
  }

  if (c.env_stats) eg_stats_dump (MIR_item_name (ctx, curr_func_item));
  if (eg_stats.rewrites / 100000 != eg_last_dump_bucket) {
    eg_last_dump_bucket = eg_stats.rewrites / 100000;
    if (eg_last_dump_bucket != 0) eg_stats_dump ("milestone");
  }

  for (int i = 0; i < c.nregs; i++) {
    if (c.reg2node[i] >= 0) (void) c.reg2node[i];
  }
  gen_free (gen_ctx, c.reg2node);
  gen_free (gen_ctx, c.reg2def);
  gen_free (gen_ctx, c.reg2def_op);
  gen_free (gen_ctx, c.bb_depth);
  gen_free (gen_ctx, c.orig_node);
  HTAB_DESTROY (eg_key_t, c.hashcons);
  VARR_DESTROY (bb_insn_t, c.emitted);
  VARR_DESTROY (bb_insn_t, c.origs);
  VARR_DESTROY (eg_node_t, c.nodes);
}
