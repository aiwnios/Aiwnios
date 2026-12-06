/* AIWN: sea-of-nodes / acyclic e-graph mid-end for MIR.
 *
 * This is a from-scratch implementation of the design described in
 * https://cfallin.org/blog/2026/04/09/aegraph/ and the vendored Cranelift
 * sources (egraph/{mod,elaborate,cost}.rs, scoped_hash_map.rs,
 * alias_analysis.rs, opts/isle, opts/div_const.rs).  It runs after SSA
 * construction in mir-gen.cc.
 *
 * Pipeline (same shape as Cranelift's mid-end):
 *   1. alias/memory pass on the side-effect skeleton (store-to-load
 *      forwarding), keeping loads/stores/calls/phis/branches in place;
 *   2. lift pure insns out of the CFG into a hash-consed sea of nodes:
 *      definitions are visited in domtree preorder, so operands are already
 *      canonical; scoped hashcons inserts at the domtree depth where all
 *      operands are available;
 *   3. eager ISLE-derived rewrites on node creation, with bounded recursive
 *      rebuilding of right-hand sides, union-find eclasses (union by rank,
 *      availability = shallowest member), and ISLE "subsume" for directional
 *      constant rules;
 *   4. cost extraction: Kahn toposort of the acyclic eclass DAG, saturating
 *      DP with tie-break favouring rewrites;
 *   5. demand-driven, scoped elaboration back into the CFG: reuse of a
 *      dominating definition, duplication in sibling domtree subtrees,
 *      LICM hoisting to a loop preheader, and rematerialization of constants;
 *   6. skeleton div/rem-by-constant rules (power-of-two and Cranelift's
 *      magic_u32 sequence) during elaboration.
 *
 * Every MIR SSA edge is rewired explicitly with add_ssa_edge/remove_ssa_edge;
 * no raw pointer patching is done.  AIWN opaque/custom insns are never
 * lifted.  All allocations use MIR's allocator and are freed at function end.
 *
 * Environment: AIWN_EG_STATS=1 prints rule-fire counters;
 * AIWN_EG_DUMP_FN=<substr> prints MIR CFG before/after for matching functions;
 * AIWN_EG_DISABLE=1 bypasses the pass (A/B control only).
 */

/* The header is included inside mir-gen.cc; use explicit contexts. */
#include <cstring>
#include <unordered_set>
#include <unordered_map>
#undef curr_cfg
#undef curr_func_item
#undef optimize_level

#define EG_MAX_ARGS 3
#define EG_REWRITE_DEPTH 5
#define EG_MATCHES_LIMIT 5
#define EG_ECLASS_ENODE_LIMIT 5
#define EG_RULE_SLOTS 128

/* ------------------------------- stats ---------------------------------- */

typedef struct {
  uint64_t pure_insns, deduped, nodes, unions, subsumes, rewrite_depth_hit;
  uint64_t rewrites, applied, cost_improved, scope_hits, scope_misses, rule_invoked, const_pairs,
      const_single;
  uint64_t hoisted, remats, clones, loads_forwarded, stores_tracked, clobbers;
  uint64_t lifted, deleted, skeleton_simplified, eclass_multi, copy_fired;
  uint64_t rule[EG_RULE_SLOTS];
} eg_stats_t;

static eg_stats_t eg_stats;
static int eg_func_seq;
static const char *eg_rule_names[EG_RULE_SLOTS];
static int eg_rule_names_num;
static const char *eg_class_names[EG_RULE_SLOTS];

static int eg_rule_id (const char *cls, const char *name) {
  for (int i = 0; i < eg_rule_names_num; i++)
    if (std::strcmp (eg_rule_names[i], name) == 0) return i;
  gen_assert (eg_rule_names_num < EG_RULE_SLOTS);
  eg_rule_names[eg_rule_names_num] = name;
  eg_class_names[eg_rule_names_num] = cls;
  return eg_rule_names_num++;
}

static void eg_stats_dump (const char *why) {
  fprintf (stderr,
           "AIWN_EG_STATS %s: pure=%llu dedup=%llu nodes=%llu unions=%llu subsumes=%llu "
           "rewrites=%llu applied=%llu cost_improved=%llu scope_hit=%llu scope_miss=%llu "
           "rule_invoked=%llu const_pairs=%llu const_single=%llu "
           "hoisted=%llu remat=%llu clones=%llu load_fwd=%llu stores=%llu clobbers=%llu "
           "lifted=%llu deleted=%llu skel=%llu multi_eclass=%llu depth_hit=%llu "
           "copy_fired=%llu\n",
           why, (unsigned long long) eg_stats.pure_insns,
           (unsigned long long) eg_stats.deduped, (unsigned long long) eg_stats.nodes,
           (unsigned long long) eg_stats.unions, (unsigned long long) eg_stats.subsumes,
           (unsigned long long) eg_stats.rewrites, (unsigned long long) eg_stats.applied,
           (unsigned long long) eg_stats.cost_improved, (unsigned long long) eg_stats.scope_hits,
           (unsigned long long) eg_stats.scope_misses, (unsigned long long) eg_stats.rule_invoked,
           (unsigned long long) eg_stats.const_pairs, (unsigned long long) eg_stats.const_single,
           (unsigned long long) eg_stats.hoisted,
           (unsigned long long) eg_stats.remats, (unsigned long long) eg_stats.clones,
           (unsigned long long) eg_stats.loads_forwarded,
           (unsigned long long) eg_stats.stores_tracked, (unsigned long long) eg_stats.clobbers,
           (unsigned long long) eg_stats.lifted, (unsigned long long) eg_stats.deleted,
           (unsigned long long) eg_stats.skeleton_simplified,
           (unsigned long long) eg_stats.eclass_multi,
           (unsigned long long) eg_stats.rewrite_depth_hit,
           (unsigned long long) eg_stats.copy_fired);
  for (int i = 0; i < eg_rule_names_num; i++)
    if (eg_stats.rule[i] != 0)
      fprintf (stderr, "  rule %-8s %-22s %llu\n", eg_class_names[i], eg_rule_names[i],
               (unsigned long long) eg_stats.rule[i]);
}

/* ---------------------------- representation ---------------------------- */

enum {
  EG_K_OP = 0,    /* pure operator */
  EG_K_CONST = 1, /* integer constant */
  EG_K_ROOT = 2   /* value defined by the side-effect skeleton (or function arg) */
};
#define EG_F_SUBSUMED 1
#define EG_F_REMAT 2
#define EG_F_ORIGINAL 4
#define EG_F_PLACED 8

typedef struct {
  MIR_insn_code_t op;
  MIR_type_t type;
  uint8_t kind, nargs, flags; /* flags: 1 subsumed, 2 remat, 4 original */
  int args[EG_MAX_ARGS];      /* canonical eclass ids at creation time */
  uint64_t imm;
  int parent, rank, size;
  int orig;                   /* index in origs, or -1 */
  bb_insn_t bi;               /* original defining insn when orig >= 0 */
  MIR_reg_t reg;              /* defining register */
  bb_t bb;                    /* original/defining block */
  int avail;                  /* domtree-shallowest block where computable */
  uint32_t cost, best_cost;
  int best;                   /* cheapest enode of the eclass */
  int rule;                   /* rule id that created this node, or -1 */
  /* For a constant enode: the original MOV that was subsumed into it, so
     elaboration can reuse its register instead of allocating a new one. */
  bb_insn_t origin_bi;
  MIR_reg_t origin_reg;
  bb_t origin_bb;
  int origin_eid;
} eg_node_t;

/* Direct Abseil hash-consing set: key fields only, payload `node` ignored. */
typedef struct {
  MIR_insn_code_t op;
  uint8_t kind, nargs;
  int args[EG_MAX_ARGS];
  uint64_t imm;
  int avail;                  /* scoped-hashcons insertion depth (block id) */
  int node;                   /* payload: enode id */
} eg_hc_el_t;

struct eg_hc_hash {
  size_t operator() (const eg_hc_el_t &k) const {
    uint64_t h = ((uint64_t) k.op << 16) ^ ((uint64_t) k.kind << 8) ^ (uint64_t) k.nargs;
    h ^= k.imm * 0x9e3779b97f4a7c15ULL;
    h ^= ((uint64_t) (uint32_t) k.args[0] << 32) | (uint32_t) k.args[1];
    h *= 0xff51afd7ed558ccdULL;
    h ^= ((uint64_t) (uint32_t) k.args[2] << 32) | (uint32_t) k.avail;
    h ^= h >> 33;
    h *= 0xc4ceb9fe1a85ec53ULL;
    return (size_t) (h ^ (h >> 33));
  }
};
struct eg_hc_eq {
  bool operator() (const eg_hc_el_t &a, const eg_hc_el_t &b) const {
    return a.op == b.op && a.kind == b.kind && a.nargs == b.nargs && a.imm == b.imm
           && a.args[0] == b.args[0] && a.args[1] == b.args[1] && a.args[2] == b.args[2]
           && a.avail == b.avail;
  }
};
using eg_hc_set = absl::flat_hash_set<eg_hc_el_t, eg_hc_hash, eg_hc_eq>;

typedef struct {
  int root, scope_bb;
} eg_elab_key_t;

struct eg_elab_key_hash {
  size_t operator() (const eg_elab_key_t &k) const {
    uint64_t h = ((uint64_t) (uint32_t) k.root << 32) | (uint32_t) k.scope_bb;
    h ^= h >> 33;
    h *= 0xff51afd7ed558ccdULL;
    return (size_t) (h ^ (h >> 33));
  }
};
struct eg_elab_key_eq {
  bool operator() (const eg_elab_key_t &a, const eg_elab_key_t &b) const {
    return a.root == b.root && a.scope_bb == b.scope_bb;
  }
};

struct eg_u64_hash {
  size_t operator() (uint64_t k) const {
    k ^= k >> 33;
    k *= 0xff51afd7ed558ccdULL;
    return (size_t) (k ^ (k >> 33));
  }
};

struct eg_ptr_hash {
  size_t operator() (MIR_insn_t p) const {
    uint64_t k = (uintptr_t) p;
    k ^= k >> 33;
    k *= 0xff51afd7ed558ccdULL;
    return (size_t) (k ^ (k >> 33));
  }
};

typedef struct {
  MIR_reg_t reg;              /* payload (kept first for compact initializers) */
  bb_insn_t bi;
  bb_t bb;
  uint8_t is_const;
  uint64_t imm;
} eg_elab_el_t;

using eg_elab_map = absl::flat_hash_map<eg_elab_key_t, eg_elab_el_t, eg_elab_key_hash,
                                       eg_elab_key_eq>;
using eg_const_map = absl::flat_hash_map<uint64_t, eg_elab_el_t, eg_u64_hash>;
using eg_insn_set = absl::flat_hash_set<MIR_insn_t, eg_ptr_hash>;

DEF_VARR (eg_node_t);

struct eg_scratch {
  eg_const_map *const_copies;
  eg_hc_set *hashcons;
  eg_elab_map *elab;
  eg_insn_set *in_block;
  VARR (eg_node_t) * nodes;
  VARR (bb_insn_t) * origs;
  VARR (bb_insn_t) * emitted;
  VARR (bb_insn_t) * aliased;
  VARR (MIR_insn_t) * orphans;
  int *orig_node;
  int orig_cap;
  bb_t *bbs;
  int *idom, *depth;
  int bb_cap;
  int *reg2node;
  MIR_type_t *reg2type;
  unsigned char *pinned;
  bb_insn_t *reg2def;
  int *reg2def_op;
  int reg_cap;
};

typedef struct {
  MIR_context_t ctx;
  gen_ctx_t gen;
  MIR_func_t func;
  eg_const_map *const_copies; /* (imm,bb) -> remat MOV */
  VARR (eg_node_t) * nodes;
  VARR (bb_insn_t) * origs;   /* lifted pure insns, indexed by eg_node_t.orig */
  VARR (bb_insn_t) * emitted; /* newly elaborated pure insns */
  VARR (bb_insn_t) * aliased; /* GVN-duplicates, reattached after lift */
  int *orig_node;             /* lifted-original index -> enode id */
  int orig_cap;
  eg_hc_set *hashcons;            /* scoped hashcons */
  eg_elab_map *elab;              /* (eclass, scope block) -> elaborated value */
  eg_insn_set *in_block;          /* reusable set for eg_sync_insn_order */
  VARR (MIR_insn_t) * orphans;    /* reusable buffer for eg_sync_insn_order */
  bb_t *bbs;                  /* indexed by bb index */
  int *idom, *depth;
  int bb_count;
  int *reg2node;              /* indexed by MIR register number */
  MIR_type_t *reg2type;       /* cached MIR_reg_type per reg (avoids HTAB lookup) */
  unsigned char *pinned;      /* regs used as memory-address base/index: never lift */
  bb_insn_t *reg2def;
  int *reg2def_op;
  int nregs;
  int entry_bb;
  MIR_type_t rewrite_type;    /* type to use for nodes built by a rewrite */
  int rewrite_depth, lift_mode, rewrite_origin;
  int stats_on, dump_on, env_dump_rules;
  char dump_name[128];
} eg_ctx_t;

static eg_node_t *eg_node (eg_ctx_t *c, int id) { return &VARR_ADDR (eg_node_t, c->nodes)[id]; }
static MIR_op_t eg_var_op (eg_ctx_t *c, MIR_reg_t reg) {
  return reg > MAX_HARD_REG ? _MIR_new_var_op (c->ctx, reg) : MIR_new_reg_op (c->ctx, reg);
}

static MIR_type_t eg_type_of (eg_ctx_t *c, MIR_reg_t reg) {
  if (reg <= MAX_HARD_REG || reg >= (MIR_reg_t) c->nregs) return MIR_T_I64;
  MIR_type_t t = c->reg2type[reg];
  if (t == MIR_T_UNDEF) {
    t = MIR_reg_type (c->ctx, reg - MAX_HARD_REG, c->func);
    c->reg2type[reg] = t;
  }
  return t;
}

static int eg_find (eg_ctx_t *c, int x) {
  if (x < 0) return -1;
  eg_node_t *n = eg_node (c, x);
  while (n->parent != x) {
    n->parent = eg_node (c, n->parent)->parent;
    x = n->parent;
    n = eg_node (c, x);
  }
  return x;
}

static int eg_dominates (eg_ctx_t *c, int a, int b) {
  if (a < 0 || b < 0) return FALSE;
  if (a == b) return TRUE;
  return bitmap_bit_p (c->bbs[b]->dom_in, (size_t) a);
}

static int eg_avail_merge (eg_ctx_t *c, int a, int b) {
  if (c->depth[a] >= c->depth[b]) return a;
  return b;
}

static int eg_union (eg_ctx_t *c, int a, int b) {
  a = eg_find (c, a);
  b = eg_find (c, b);
  if (a < 0 || b < 0 || a == b) return a;
  if (eg_node (c, a)->rank < eg_node (c, b)->rank) { int t = a; a = b; b = t; }
  /* A constant representative keeps eg_const_val() valid through folds.
     When we swap a non-const root below a const root we must adopt the
     deeper tree's rank as well; otherwise each such union adds one level to
     the parent chain and eg_find() degrades to O(n) per lookup. */
  if (eg_node (c, a)->kind != EG_K_CONST && eg_node (c, b)->kind == EG_K_CONST) {
    int t = a; a = b; b = t;
    if (eg_node (c, a)->rank < eg_node (c, b)->rank)
      eg_node (c, a)->rank = eg_node (c, b)->rank;
  }
  eg_node_t *na = eg_node (c, a), *nb = eg_node (c, b);
  nb->parent = a;
  na->size += nb->size;
  if (na->rank == nb->rank) na->rank++;
  na->avail = eg_avail_merge (c, na->avail, nb->avail);
  if (nb->flags & 1) na->flags |= 1; /* subsumed eclass stays subsumed */
  eg_stats.unions++;
  if (na->size > 1) eg_stats.eclass_multi++;
  return a;
}

/* ------------------------------ cost model ------------------------------ */

static uint32_t eg_op_cost (MIR_insn_code_t op) {
  switch (op) {
  case MIR_MOV: case MIR_FMOV: case MIR_DMOV: case MIR_LDMOV: return 1;
  case MIR_EXT8: case MIR_EXT16: case MIR_EXT32:
  case MIR_UEXT8: case MIR_UEXT16: case MIR_UEXT32: return 1;
  case MIR_ADD: case MIR_ADDS: case MIR_SUB: case MIR_SUBS:
  case MIR_AND: case MIR_ANDS: case MIR_OR: case MIR_ORS:
  case MIR_XOR: case MIR_XORS: case MIR_LSH: case MIR_LSHS:
  case MIR_RSH: case MIR_RSHS: case MIR_URSH: case MIR_URSHS:
  case MIR_NEG: case MIR_NEGS: case MIR_FNEG: case MIR_DNEG: return 3;
  case MIR_MUL: case MIR_MULS: return 10;
  case MIR_FADD: case MIR_DADD: case MIR_FSUB: case MIR_DSUB:
  case MIR_FMUL: case MIR_DMUL: case MIR_FDIV: case MIR_DDIV: return 12;
  default: return 4;
  }
}

/* --------------------------- build / hashcons --------------------------- */

static int eg_build (eg_ctx_t *c, MIR_insn_code_t op, uint8_t kind, const int *args, int nargs,
                     uint64_t imm, int orig, bb_insn_t bi, MIR_reg_t reg, bb_t bb, int rule);
static void eg_apply_rules (eg_ctx_t *c, int id, int depth);

static int eg_build (eg_ctx_t *c, MIR_insn_code_t op, uint8_t kind, const int *args, int nargs,
                     uint64_t imm, int orig, bb_insn_t bi, MIR_reg_t reg, bb_t bb, int rule) {
  int canon[EG_MAX_ARGS] = {-1, -1, -1}, avail = -1, id;
  eg_hc_el_t key;
  eg_node_t *n;

  for (int i = 0; i < nargs; i++) {
    canon[i] = eg_find (c, args[i]);
    if (canon[i] < 0) continue;
    avail = avail < 0 ? eg_node (c, canon[i])->avail
                      : eg_avail_merge (c, avail, eg_node (c, canon[i])->avail);
  }
  if (kind == EG_K_CONST || avail < 0) avail = c->entry_bb;
  if (kind == EG_K_ROOT && bb != NULL) avail = (int) bb->index;
  /* Skeleton roots all use MIR_MOV with no args: distinguish them by the
     defining register so two roots in one block never hash-cons together. */
  if (kind == EG_K_ROOT) imm = (uint64_t) reg;

  key.op = op; key.kind = kind; key.nargs = (uint8_t) nargs; key.imm = imm;
  for (int i = 0; i < EG_MAX_ARGS; i++) key.args[i] = canon[i];
  key.node = -1;

  /* Cranelift's scoped hashcons: an entry inserted at an ancestor's domtree
     depth is visible here.  Walk from the current availability block up the
     idom chain, deepest first. */
  for (int b = avail; b >= 0;) {
    key.avail = b;
    auto it = c->hashcons->find (key);
    if (it != c->hashcons->end ()) {
      const eg_hc_el_t &found = *it;
      /* While lifting, never alias an original insn to a node without a
         defining insn (a shared constant or a rewrite's synthetic node):
         the original must remain a distinct enode so the ISLE rules can
         rewrite it and its SSA uses can be redirected at elaboration. */
      eg_node_t *fn = found.node >= 0 ? eg_node (c, found.node) : NULL;
      if (!(c->lift_mode && fn != NULL && fn->bi == NULL)) {
        eg_stats.deduped++;
        return found.node;
      }
    }
    b = c->idom[b];
  }

  id = (int) VARR_LENGTH (eg_node_t, c->nodes);
  VARR_PUSH (eg_node_t, c->nodes, eg_node_t {});
  n = eg_node (c, id);
  memset (n, 0, sizeof (*n));
  n->op = op; n->kind = kind; n->nargs = (uint8_t) nargs; n->imm = imm;
  n->type = (reg != MIR_NON_VAR && reg > MAX_HARD_REG && reg < (MIR_reg_t) c->nregs)
                ? eg_type_of (c, reg)
                : c->rewrite_type;
  n->orig = orig; n->bi = bi; n->reg = reg; n->bb = bb;
  n->avail = avail;
  n->parent = id; n->rank = 0; n->size = 1;
  n->cost = 0; n->best_cost = UINT32_MAX; n->best = -1; n->rule = rule;
  n->origin_eid = c->rewrite_origin;
  if (orig >= 0) n->flags |= 4;
  for (int i = 0; i < EG_MAX_ARGS; i++) n->args[i] = canon[i];
  eg_stats.nodes++;

  key.avail = avail;
  key.node = id;
  c->hashcons->insert (key);

  if (nargs > 0) {
    if (kind == EG_K_OP && c->rewrite_depth < EG_REWRITE_DEPTH) {
      c->rewrite_depth++;
      c->lift_mode = FALSE; /* rules build synthetic nodes; let them hashcons */
      MIR_type_t saved_type = c->rewrite_type;
      int saved_origin = c->rewrite_origin;
      c->rewrite_type = n->type;
      c->rewrite_origin = id;
      eg_apply_rules (c, id, c->rewrite_depth);
      c->rewrite_origin = saved_origin;
      c->rewrite_type = saved_type;
      c->rewrite_depth--;
    }
  } else if (kind == EG_K_CONST) {
    /* Constants are rematerializable (ISLE remat.isle). */
    eg_stats.rule[eg_rule_id ("remat", "iconst")]++;
    n->flags |= 2;
  }
  return id;
}

/* ------------------------------- rewrites ------------------------------- */

static int eg_const_val_depth (eg_ctx_t *c, int id, uint64_t *v, int depth) {
  /* Copy-rewrite unions can make a MOV's operand point back into its own
     eclass; legacy copy_prop has the same 30-step safety bound. */
  if (depth > 30) return FALSE;
  int r = eg_find (c, id);
  if (r < 0) return FALSE;
  eg_node_t *n = eg_node (c, r);
  if (n->kind == EG_K_CONST) { if (v != NULL) *v = n->imm; return TRUE; }
  /* HolyC emits `mov t, imm` before every arithmetic use of an immediate.
     Look through that copy instead of unioning every MOV into the constant
     eclass (which would create ~1M useless unions per bootstrap). */
  if (n->kind == EG_K_OP && n->nargs == 1 && n->op == MIR_MOV)
    return eg_const_val_depth (c, n->args[0], v, depth + 1);
  return FALSE;
}

static int eg_const_val (eg_ctx_t *c, int id, uint64_t *v) {
  return eg_const_val_depth (c, id, v, 0);
}

static eg_node_t *eg_inner (eg_ctx_t *c, int id) { return eg_node (c, eg_find (c, id)); }

static void eg_fire (eg_ctx_t *c, int id, int rule, int rhs, int subsume) {
  if (rhs < 0 || rhs == id) return;
  eg_stats.rewrites++;
  eg_stats.rule[rule]++;
  if (eg_stats.rule[rule] == 1 && c->env_dump_rules)
    fprintf (stderr, "AIWN_EG_FIRST %-8s %s\n", eg_class_names[rule], eg_rule_names[rule]);
  if (subsume) {
    eg_stats.subsumes++;
    eg_node (c, id)->flags |= 1; /* mark the original as superseded */
    eg_node_t *rn = eg_node (c, rhs);
    if (rn->kind == EG_K_CONST && rn->origin_bi == NULL) {
      eg_node_t *on = eg_node (c, id);
      rn->origin_bi = on->bi;
      rn->origin_reg = on->reg;
      rn->origin_bb = on->bb;
      rn->origin_eid = id;
    }
  }
  eg_union (c, id, rhs);
}

static int eg_const_node (eg_ctx_t *c, uint64_t v, int rule) {
  int noargs[EG_MAX_ARGS] = {-1, -1, -1};
  int id = eg_build (c, MIR_MOV, EG_K_CONST, noargs, 0, v, -1, NULL, MIR_NON_VAR, NULL, rule);
  if (c->dump_on && id >= 0 && eg_node (c, id)->imm != v)
    fprintf (stderr, "AIWN_EG_CONST_BM v=%llu id=%d got=%llu\n", (unsigned long long) v, id,
             (unsigned long long) eg_node (c, id)->imm);
  return id;
}

static int eg_op1 (eg_ctx_t *c, MIR_insn_code_t op, int a, int rule) {
  int args[EG_MAX_ARGS] = {a, -1, -1};
  return eg_build (c, op, EG_K_OP, args, 1, 0, -1, NULL, MIR_NON_VAR, NULL, rule);
}

static int eg_op2 (eg_ctx_t *c, MIR_insn_code_t op, int a, int b, int rule) {
  int args[EG_MAX_ARGS] = {a, b, -1};
  return eg_build (c, op, EG_K_OP, args, 2, 0, -1, NULL, MIR_NON_VAR, NULL, rule);
}

static int eg_is_add (MIR_insn_code_t op) { return op == MIR_ADD || op == MIR_ADDS; }
static int eg_is_sub (MIR_insn_code_t op) { return op == MIR_SUB || op == MIR_SUBS; }
static int eg_is_mul (MIR_insn_code_t op) { return op == MIR_MUL || op == MIR_MULS; }
static int eg_is_and (MIR_insn_code_t op) { return op == MIR_AND || op == MIR_ANDS; }
static int eg_is_or (MIR_insn_code_t op) { return op == MIR_OR || op == MIR_ORS; }
static int eg_is_xor (MIR_insn_code_t op) { return op == MIR_XOR || op == MIR_XORS; }
static int eg_is_neg (MIR_insn_code_t op) { return op == MIR_NEG || op == MIR_NEGS; }
static int eg_is_shl (MIR_insn_code_t op) { return op == MIR_LSH || op == MIR_LSHS; }
static int eg_is_shr (MIR_insn_code_t op) { return op == MIR_RSH || op == MIR_RSHS; }
static int eg_is_ushr (MIR_insn_code_t op) { return op == MIR_URSH || op == MIR_URSHS; }
static int eg_is_ext (MIR_insn_code_t op) {
  return op == MIR_EXT8 || op == MIR_EXT16 || op == MIR_EXT32 || op == MIR_UEXT8
         || op == MIR_UEXT16 || op == MIR_UEXT32;
}

/* cmp opcode -> swapped condition (Cranelift intcc_swap_args). */
static MIR_insn_code_t eg_swap_cmp (MIR_insn_code_t op) {
  switch (op) {
  case MIR_LT: return MIR_GT;
  case MIR_GT: return MIR_LT;
  case MIR_LE: return MIR_GE;
  case MIR_GE: return MIR_LE;
  case MIR_ULT: return MIR_UGT;
  case MIR_UGT: return MIR_ULT;
  case MIR_ULE: return MIR_UGE;
  case MIR_UGE: return MIR_ULE;
  default: return op;
  }
}

/* Evaluate an integer comparison; returns -1 for an unsupported condition. */
static int eg_eval_cmp (MIR_insn_code_t op, uint64_t a, uint64_t b) {
  switch (op) {
  case MIR_EQ: case MIR_EQS: return a == b;
  case MIR_NE: case MIR_NES: return a != b;
  case MIR_LT: case MIR_LTS: return (int64_t) a < (int64_t) b;
  case MIR_LE: case MIR_LES: return (int64_t) a <= (int64_t) b;
  case MIR_GT: case MIR_GTS: return (int64_t) a > (int64_t) b;
  case MIR_GE: case MIR_GES: return (int64_t) a >= (int64_t) b;
  case MIR_ULT: case MIR_ULTS: return a < b;
  case MIR_ULE: case MIR_ULES: return a <= b;
  case MIR_UGT: case MIR_UGTS: return a > b;
  case MIR_UGE: case MIR_UGES: return a >= b;
  default: return -1;
  }
}

static void eg_apply_rules (eg_ctx_t *c, int id, int depth) {
  eg_node_t *n = eg_node (c, id);
  uint64_t a = 0, b = 0;
  int x = -1, y = -1, rhs = -1, rule = -1, subsume = 0;
  (void) depth;

  eg_stats.rule_invoked++;
  if (n->kind != EG_K_OP || n->nargs < 1) return;
  x = n->args[0];
  if (n->nargs >= 2) y = n->args[1];

  /* ---- cprop.isle: constant folding of pure integer operators ---- */
  if (y >= 0 && eg_const_val (c, x, &a) && eg_const_val (c, y, &b)) {
    eg_stats.const_pairs++;
    uint64_t v = 0;
    const char *rname = NULL;
    if (eg_is_add (n->op)) { v = a + b; rname = "add"; }
    else if (eg_is_sub (n->op)) { v = a - b; rname = "sub"; }
    else if (eg_is_mul (n->op)) { v = a * b; rname = "mul"; }
    else if (eg_is_and (n->op)) { v = a & b; rname = "and"; }
    else if (eg_is_or (n->op)) { v = a | b; rname = "or"; }
    else if (eg_is_xor (n->op)) { v = a ^ b; rname = "xor"; }
    else if (eg_is_shl (n->op)) { v = b < 64 ? a << b : 0; rname = "shl"; }
    else if (eg_is_shr (n->op)) { v = b < 64 ? (uint64_t) ((int64_t) a >> b) : (a >> 63 ? ~0ULL : 0); rname = "shr"; }
    else if (eg_is_ushr (n->op)) { v = b < 64 ? a >> b : 0; rname = "ushr"; }
    else if (eg_eval_cmp (n->op, a, b) >= 0) { v = (uint64_t) eg_eval_cmp (n->op, a, b); rname = "icmp"; }
    if (rname != NULL) {
      rule = eg_rule_id ("cprop", rname);
      rhs = eg_const_node (c, v, rule);
      subsume = 1;
      goto fire;
    }
  }

  /* ---- arithmetic.isle ---- */
  if (y >= 0 && eg_const_val (c, y, &a)) {
    eg_stats.const_single++;
    if (a == 0 && (eg_is_add (n->op) || eg_is_sub (n->op) || eg_is_or (n->op) || eg_is_xor (n->op))) {
      rule = eg_rule_id ("arith", "x_op_zero"); rhs = x; subsume = 1; goto fire;
    }
    if (a == 1 && eg_is_mul (n->op)) {
      rule = eg_rule_id ("arith", "mul_one"); rhs = x; subsume = 1; goto fire;
    }
    if (a == 0 && (eg_is_mul (n->op) || eg_is_and (n->op) || eg_is_shl (n->op) || eg_is_shr (n->op)
                   || eg_is_ushr (n->op))) {
      rule = eg_rule_id ("arith", "mul_zero");
      rhs = eg_const_node (c, 0, rule); subsume = 1; goto fire;
    }


  }
  if (y >= 0 && x == y && (eg_is_sub (n->op) || eg_is_xor (n->op))) {
    rule = eg_rule_id ("arith", "x_minus_x");
    rhs = eg_const_node (c, 0, rule); subsume = 1; goto fire;
  }
  if (eg_is_neg (n->op)) {
    eg_node_t *inner = eg_inner (c, x);
    if (eg_is_neg (inner->op) && inner->nargs == 1) {
      rule = eg_rule_id ("arith", "neg_neg"); rhs = inner->args[0]; subsume = 1; goto fire;
    }
  }
  if (y >= 0) {
    eg_node_t *nx = eg_inner (c, x), *ny = eg_inner (c, y);


    (void) nx;
  }

  /* ---- bitops.isle ---- */
  if (y >= 0 && eg_const_val (c, y, &a)) {
    if (a == 0 && (eg_is_or (n->op) || eg_is_xor (n->op))) {
      rule = eg_rule_id ("bitops", "or_xor_zero"); rhs = x; subsume = 1; goto fire;
    }
    if (a == 0 && eg_is_and (n->op)) {
      rule = eg_rule_id ("bitops", "and_zero"); rhs = eg_const_node (c, 0, rule); subsume = 1; goto fire;
    }
    if (a == UINT64_MAX && eg_is_and (n->op)) {
      rule = eg_rule_id ("bitops", "and_minus_one"); rhs = x; subsume = 1; goto fire;
    }
  }
  if (y >= 0 && x == y) {
    if (eg_is_or (n->op) || eg_is_and (n->op)) {
      rule = eg_rule_id ("bitops", "or_and_self"); rhs = x; subsume = 1; goto fire;
    }
    if (eg_is_xor (n->op)) {
      rule = eg_rule_id ("bitops", "xor_self"); rhs = eg_const_node (c, 0, rule); subsume = 1; goto fire;
    }
  }
  /* MIR has no NOT insn: bnot(x) is xor(x, -1).  bnot(bnot(x)) is x. */
  if (y >= 0 && eg_const_val (c, y, &a) && a == UINT64_MAX) {
    eg_node_t *inner = eg_inner (c, x);
    uint64_t a2;
    if (eg_is_xor (inner->op) && inner->nargs == 2
        && eg_const_val (c, inner->args[1], &a2) && a2 == UINT64_MAX) {
      rule = eg_rule_id ("bitops", "not_not"); rhs = inner->args[0]; subsume = 1; goto fire;
    }
  }

  /* ---- icmp.isle: identity comparisons ---- */
  if (y >= 0 && x == y && eg_eval_cmp (n->op, 0, 0) >= 0) {
    int truth = eg_eval_cmp (n->op, 1, 0);
    rule = eg_rule_id ("icmp", truth ? "self_true" : "self_false");
    rhs = eg_const_node (c, (uint64_t) truth, rule); subsume = 1; goto fire;
  }

  /* ---- shifts.isle ---- */
  if (y >= 0 && eg_const_val (c, y, &a)) {
    if (a == 0 && (eg_is_shl (n->op) || eg_is_shr (n->op) || eg_is_ushr (n->op))) {
      rule = eg_rule_id ("shifts", "shift_zero"); rhs = x; subsume = 1; goto fire;
    }
  }

  /* ---- extends.isle: collapse redundant extend chains ---- */
  if (eg_is_ext (n->op)) {
    eg_node_t *inner = eg_inner (c, x);
    if (inner->op == n->op && inner->nargs == 1) {
      rule = eg_rule_id ("extends", "ext_idempotent"); rhs = x; subsume = 1; goto fire;
    }
  }

  /* ---- remat.isle: ops with a constant argument are cheap to recompute ---- */
  if (y >= 0 && (eg_const_val (c, x, NULL) || eg_const_val (c, y, NULL))) {
    if (!eg_eval_cmp (n->op, 0, 0)) {
      eg_stats.rule[eg_rule_id ("remat", "op_with_const")]++;
      n->flags |= 2;
    }
  }

fire:
  if (rhs >= 0 && rule >= 0) eg_fire (c, id, rule, rhs, subsume);
}

/* --------------------------- extraction (DP) ---------------------------- */

static void eg_extract (eg_ctx_t *c) {
  size_t nn = VARR_LENGTH (eg_node_t, c->nodes);
  if (nn == 0) return;
  int *indeg = (int *) gen_malloc (c->gen, sizeof (int) * nn);
  int *mhead = (int *) gen_malloc (c->gen, sizeof (int) * nn);
  int *mnext = (int *) gen_malloc (c->gen, sizeof (int) * nn);
  int *ehead = (int *) gen_malloc (c->gen, sizeof (int) * nn);
  int *work = (int *) gen_malloc (c->gen, sizeof (int) * nn);
  for (size_t i = 0; i < nn; i++) {
    indeg[i] = 0; mhead[i] = -1; mnext[i] = -1; ehead[i] = -1; work[i] = -1;
  }
  /* Group members by eclass root. */
  for (size_t i = 0; i < nn; i++) {
    int r = eg_find (c, (int) i);
    mnext[i] = mhead[r];
    mhead[r] = (int) i;
  }
  /* Count dependency edges, then build them with one slot per edge (a node
     with two operands in the same eclass needs two distinct slots). */
  size_t nedges = 0;
  for (size_t i = 0; i < nn; i++) {
    eg_node_t *e = eg_node (c, (int) i);
    int sr = eg_find (c, (int) i);
    for (int j = 0; j < e->nargs; j++) {
      int ar = eg_find (c, e->args[j]);
      if (ar >= 0 && ar != sr) nedges++;
    }
  }
  int *esr = (int *) gen_malloc (c->gen, sizeof (int) * (nedges ? nedges : 1));
  int *enext = (int *) gen_malloc (c->gen, sizeof (int) * (nedges ? nedges : 1));
  size_t k = 0;
  for (size_t i = 0; i < nn; i++) {
    eg_node_t *e = eg_node (c, (int) i);
    int sr = eg_find (c, (int) i);
    for (int j = 0; j < e->nargs; j++) {
      int ar = eg_find (c, e->args[j]);
      if (ar >= 0 && ar != sr) {
        esr[k] = sr;
        enext[k] = ehead[ar];
        ehead[ar] = (int) k++;
        indeg[sr]++;
      }
    }
  }
  size_t nwork = 0;
  for (size_t i = 0; i < nn; i++)
    if (mhead[i] >= 0 && indeg[i] == 0) work[nwork++] = (int) i;

  while (nwork != 0) {
    int r = work[--nwork];
    uint32_t best_cost = UINT32_MAX;
    int best = -1;
    int subsumed = eg_node (c, r)->flags & EG_F_SUBSUMED;
    for (int eid = mhead[r]; eid >= 0; eid = mnext[eid]) {
      eg_node_t *e = eg_node (c, eid);
      uint32_t cost = eg_op_cost (e->op);
      for (int j = 0; j < e->nargs; j++) {
        int ar = eg_find (c, e->args[j]);
        uint32_t ac = ar >= 0 ? eg_node (c, ar)->best_cost : UINT32_MAX;
        cost = cost + (ac == UINT32_MAX ? 1000 : ac);
      }
      e->cost = cost;
      int eligible = !subsumed || !(e->flags & EG_F_ORIGINAL);
      if (eligible && (cost < best_cost || (cost == best_cost && eid > best))) {
        best_cost = cost; best = eid;
      }
    }
    if (best >= 0 && best != r) eg_stats.cost_improved++;
    eg_node (c, r)->best_cost = best_cost;
    eg_node (c, r)->best = best;
    if (best < 0) {
      eg_node (c, r)->best = mhead[r];
      eg_node (c, r)->best_cost = eg_node (c, mhead[r])->cost;
    }
    for (int ei = ehead[r]; ei >= 0; ei = enext[ei]) {
      int sr = esr[ei];
      if (--indeg[sr] == 0) work[nwork++] = sr;
    }
  }
  for (size_t i = 0; i < nn; i++) {
    if (mhead[i] < 0 || eg_node (c, (int) i)->best >= 0) continue;
    eg_node (c, (int) i)->best = mhead[i];
    eg_node (c, (int) i)->best_cost = eg_node (c, mhead[i])->cost;
  }
  gen_free (c->gen, enext);
  gen_free (c->gen, esr);
  gen_free (c->gen, work);
  gen_free (c->gen, ehead);
  gen_free (c->gen, mnext);
  gen_free (c->gen, mhead);
  gen_free (c->gen, indeg);
}

/* ----------------------------- elaboration ------------------------------ */

static eg_elab_key_t eg_elab_key (int root, int scope_bb) {
  eg_elab_key_t k = {root, scope_bb};
  return k;
}

static int eg_ctx_dump_term;
static int eg_term_insn_p (MIR_insn_t insn) {
  int r = MIR_any_branch_code_p (insn->code) || insn->code == MIR_RET || insn->code == MIR_JRET
          || insn->code == MIR_SWITCH;
  if (r && eg_ctx_dump_term)
    fprintf (stderr, "AIWN_EG_TERM code=%d\n", (int) insn->code);
  return r;
}

static bb_insn_t eg_insert_point (bb_t bb) {
  /* Always insert before the first branch so the branch group stays last. */
  for (bb_insn_t bi = DLIST_HEAD (bb_insn_t, bb->bb_insns); bi != NULL;
       bi = DLIST_NEXT (bb_insn_t, bi))
    if (bi->insn != NULL && eg_term_insn_p (bi->insn)) return bi;
  return NULL;
}

static MIR_insn_code_t eg_move_code (MIR_type_t t) {
  return t == MIR_T_F ? MIR_FMOV : t == MIR_T_D ? MIR_DMOV : t == MIR_T_LD ? MIR_LDMOV : MIR_MOV;
}

static int eg_def_op (eg_ctx_t *c, MIR_reg_t reg) {
  return reg > MAX_HARD_REG && reg < (MIR_reg_t) c->nregs ? c->reg2def_op[reg] : 0;
}

/* Insert an insn+bb_insn before `before` in `bb`, keeping the global MIR
   insn list and the per-block list in the same order.  `move_p` is TRUE when
   the insn is already linked into the function's insn list. */
static void eg_place_insn (eg_ctx_t *c, bb_t bb, bb_insn_t before, MIR_insn_t insn, bb_insn_t bi,
                           int move_p) {
  MIR_insn_t mbefore = before != NULL ? before->insn : NULL;
  if (move_p) DLIST_REMOVE (MIR_insn_t, c->gen->curr_func_item->u.func->insns, insn);
  if (mbefore != NULL) {
    MIR_insert_insn_before (c->ctx, c->gen->curr_func_item, mbefore, insn);
    DLIST_INSERT_BEFORE (bb_insn_t, bb->bb_insns, before, bi);
  } else {
    MIR_append_insn (c->ctx, c->gen->curr_func_item, insn);
    DLIST_APPEND (bb_insn_t, bb->bb_insns, bi);
  }
  bi->bb = bb;
  insn->data = bi;
}

static void eg_rewire_input (eg_ctx_t *c, bb_insn_t use, int op_num, MIR_op_t newop,
                             bb_insn_t def, int def_op) {
  MIR_op_t *op = &use->insn->ops[op_num];
  if (op->data != NULL) remove_ssa_edge (c->gen, (ssa_edge_t) op->data);
  *op = newop;
  op->data = NULL;
  if (newop.mode == MIR_OP_VAR && c->dump_on)
    fprintf (stderr, "AIWN_EG_REWIRE use=%u op=%d var=%u def=%p\n", use->index, op_num,
             (unsigned) newop.u.var, (void *) def);
  if (def != NULL && newop.mode == MIR_OP_VAR && newop.u.var > MAX_HARD_REG)
    add_ssa_edge (c->gen, def, def_op, use, op_num);
}

/* Hash-consing deduplicated a lifted insn: redirect all uses of its result
   to the surviving definition and delete the duplicate insn.  This is MIR's
   own redirect_def/change_ssa_edge_list_def protocol, without a copy insn. */
static void eg_alias_def (eg_ctx_t *c, bb_insn_t old_bi, bb_insn_t new_bi) {
  MIR_insn_t old = old_bi->insn, nw = new_bi->insn;
  if (c->dump_on)
    fprintf (stderr, "AIWN_EG_ALIAS old=%u new=%u oldbb=%lu newbb=%lu\n", old_bi->index,
             new_bi->index, (unsigned long) old_bi->bb->index, (unsigned long) new_bi->bb->index);
  ssa_edge_t list = (ssa_edge_t) old->ops[0].data;

  old->ops[0].data = NULL;
  if (list != NULL) {
    ssa_edge_t tail = list;
    while (tail->next_use != NULL) tail = tail->next_use;
    tail->next_use = (ssa_edge_t) nw->ops[0].data;
    if (tail->next_use != NULL) tail->next_use->prev_use = tail;
    nw->ops[0].data = list;
    MIR_reg_t ov = old->ops[0].u.var, nv = nw->ops[0].u.var;
    for (ssa_edge_t se = list; se != NULL; se = se->next_use) {
      se->def = new_bi;
      se->def_op_num = 0;
      MIR_op_t *u = &se->use->insn->ops[se->use_op_num];
      if (u->mode == MIR_OP_VAR && u->u.var == ov) u->u.var = nv;
      else if (u->mode == MIR_OP_VAR_MEM) {
        if (u->u.var_mem.base == ov) u->u.var_mem.base = nv;
        if (u->u.var_mem.index == ov) u->u.var_mem.index = nv;
      }
    }
    eg_stats.deduped++;
  }
  /* Leave the duplicate as a dead MOV in the CFG instead of freeing it here:
     MIR's own DCE is the only pass that safely retires SSA definitions. */
  /* Drop any input SSA edges of the duplicate before turning it into a
     constant MOV; otherwise they dangle on the surviving def's use list. */
  for (size_t j = 1; j < old->nops; j++)
    if (old->ops[j].data != NULL) remove_ssa_edge (c->gen, (ssa_edge_t) old->ops[j].data);
  old->code = MIR_MOV;
  old->nops = 2;
  old->ops[1] = MIR_new_int_op (c->ctx, 0);
  old->ops[1].data = NULL;
}

static const char *eg_fn_name (eg_ctx_t *c) {
  return MIR_item_name (c->ctx, c->gen->curr_func_item);
}

static void eg_elab_record (eg_ctx_t *c, int root, bb_t scope, eg_elab_el_t val) {
  (*c->elab)[eg_elab_key (root, (int) scope->index)] = val;
}

static int eg_elab_lookup (eg_ctx_t *c, int root, bb_t cur, eg_elab_el_t *out) {
  for (bb_t b = cur; b != NULL;) {
    eg_elab_key_t key = eg_elab_key (root, (int) b->index);
    auto it = c->elab->find (key);
    if (it != c->elab->end ()) {
      *out = it->second;
      eg_stats.scope_hits++;
      return TRUE;
    }
    int p = c->idom[b->index];
    b = p >= 0 ? c->bbs[p] : NULL;
  }
  eg_stats.scope_misses++;
  return FALSE;
}

static int eg_loop_contains (loop_node_t outer, loop_node_t inner) {
  for (loop_node_t l = inner; l != NULL; l = l->parent)
    if (l == outer) return TRUE;
  return FALSE;
}

/* Choose a block to place a node in: the current block, or a loop preheader
   when every elaborated operand is outside that loop (LICM). */
static bb_t eg_hoist_block (eg_ctx_t *c, bb_t cur, const eg_elab_el_t *args, int nargs) {
  bb_t chosen = cur;
  loop_node_t loop = cur->loop_node;
  while (loop != NULL && loop != c->gen->curr_cfg->root_loop_node) {
    int invariant = TRUE;
    for (int i = 0; i < nargs; i++) {
      bb_t ab = args[i].bb;
      if (ab != NULL && ab->loop_node != NULL && eg_loop_contains (loop, ab->loop_node)) {
        invariant = FALSE;
        break;
      }
    }
    if (!invariant) break;
    loop_node_t pre = loop->u.preheader;
    if (pre != NULL && pre->bb != NULL) chosen = pre->bb;
    loop = loop->parent;
  }
  if (chosen != cur) eg_stats.hoisted++;
  return chosen;
}

static eg_elab_el_t eg_elaborate (eg_ctx_t *c, int id, bb_insn_t before, bb_t cur, bb_t scope,
                               int depth);

static eg_elab_el_t eg_materialize_const (eg_ctx_t *c, uint64_t val, bb_insn_t before, bb_t cur);
static eg_elab_el_t eg_arg_value (eg_ctx_t *c, eg_elab_el_t av, bb_insn_t before, bb_t cur);

/* Clone an original pure insn into a new register (needed when the original
   is placed in a block that does not dominate the current use). */
static eg_elab_el_t eg_clone_original (eg_ctx_t *c, int eid, bb_insn_t before, bb_t cur,
                                    bb_t scope, int depth) {
  eg_node_t *n = eg_node (c, eid);
  MIR_insn_t old_insn = n->bi->insn;
  eg_elab_el_t args[EG_MAX_ARGS];
  int nargs = 0;
  MIR_op_t ops[EG_MAX_ARGS + 1];
  MIR_reg_t dst = gen_new_temp_reg (c->gen, n->type, c->func);
  ops[0] = eg_var_op (c, dst);
  for (size_t j = 1; j < old_insn->nops && nargs < EG_MAX_ARGS; j++) {
    MIR_op_t *op = &old_insn->ops[j];
    if (op->mode == MIR_OP_VAR && j - 1 < (size_t) n->nargs) {
      int aid = n->args[j - 1];
      args[nargs] = eg_arg_value (c, eg_elaborate (c, aid, before, cur, scope, depth + 1),
                                  before, cur);
      ops[nargs + 1] = eg_var_op (c, args[nargs].reg);
      nargs++;
    } else if (op->mode == MIR_OP_INT || op->mode == MIR_OP_UINT) {
      uint64_t cv = op->mode == MIR_OP_UINT ? op->u.u : (uint64_t) op->u.i;
      args[nargs] = eg_materialize_const (c, cv, before, cur);
      ops[nargs + 1] = eg_var_op (c, args[nargs].reg);
      nargs++;
    }
  }
  bb_t target = eg_hoist_block (c, cur, args, nargs);
  bb_insn_t at = target == cur ? before : eg_insert_point (target);
  MIR_insn_t insn = MIR_new_insn_arr (c->ctx, old_insn->code, (size_t) nargs + 1, ops);
  bb_insn_t bi = create_bb_insn (c->gen, insn, target);
  eg_place_insn (c, target, at, insn, bi, FALSE);
  for (int j = 0; j < nargs; j++)
    if (args[j].bi != NULL && args[j].reg > MAX_HARD_REG)
      add_ssa_edge (c->gen, args[j].bi, eg_def_op (c, args[j].reg), bi, j + 1);
  VARR_PUSH (bb_insn_t, c->emitted, bi);
  eg_stats.clones++;
  eg_elab_el_t res = {dst, bi, target, 0, 0};
  eg_elab_record (c, eg_find (c, eid), target == cur ? scope : target, res);
  return res;
}

/* Rematerialize a constant as a MOV into a fresh register.  MIR's later
   passes (notably copy_prop/transform_mul_div) assume every VAR operand has
   an SSA edge to a def, so we never splice raw immediates into pure insns. */
static eg_elab_el_t eg_materialize_const (eg_ctx_t *c, uint64_t val, bb_insn_t before, bb_t cur) {
  uint64_t key = (val << 8) | ((uint64_t) cur->index & 0xff);
  auto it = c->const_copies->find (key);
  if (it != c->const_copies->end ()) return it->second;
  MIR_reg_t dst = gen_new_temp_reg (c->gen, MIR_T_I64, c->func);
  MIR_op_t ops[2] = {eg_var_op (c, dst), MIR_new_uint_op (c->ctx, val)};
  MIR_insn_t insn = MIR_new_insn_arr (c->ctx, MIR_MOV, 2, ops);
  bb_insn_t bi = create_bb_insn (c->gen, insn, cur);
  bb_insn_t at = before != NULL && before->bb == cur ? before : eg_insert_point (cur);
  eg_place_insn (c, cur, at, insn, bi, FALSE);
  VARR_PUSH (bb_insn_t, c->emitted, bi);
  eg_stats.remats++;
  eg_elab_el_t res = {dst, bi, cur, 0, val};
  (*c->const_copies)[key] = res;
  return res;
}

static eg_elab_el_t eg_arg_value (eg_ctx_t *c, eg_elab_el_t av, bb_insn_t before, bb_t cur) {
  if (av.is_const) return eg_materialize_const (c, av.imm, before, cur);
  return av;
}

/* Reuse or re-create the defining instruction of an original enode. */
static eg_elab_el_t eg_place_original (eg_ctx_t *c, int eid, bb_insn_t before, bb_t cur,
                                    bb_t scope, int depth) {
  eg_node_t *n = eg_node (c, eid);
  if (n->flags & EG_F_PLACED) {
    eg_elab_el_t res = {n->reg, n->bi, n->bb, 0, 0};
    if (eg_dominates (c, (int) n->bb->index, (int) cur->index)) return res;
    return eg_clone_original (c, eid, before, cur, scope, depth);
  }
  if (!eg_dominates (c, (int) n->bb->index, (int) cur->index))
    return eg_clone_original (c, eid, before, cur, scope, depth);
  bb_insn_t bi = n->bi;
  MIR_insn_t insn = bi->insn;
  /* Mark as placed *before* rewriting operands: a nested demand of the same
     eclass must not recurse back into this insn. */
  n->flags |= EG_F_PLACED;
  /* Place just before the demanding insn when it is in the original block;
     this preserves the SSA use-before-def order of the skeleton. */
  bb_t place_bb = n->bb;
  bb_insn_t place_before = before != NULL && before->bb == place_bb
                               ? before : eg_insert_point (place_bb);
  for (int j = 1; j < (int) insn->nops; j++) {
    MIR_op_t *op = &insn->ops[j];
    if (op->mode != MIR_OP_VAR || op->u.var <= MAX_HARD_REG || op->u.var >= (MIR_reg_t) c->nregs)
      continue;
    int aid = c->reg2node[op->u.var];
    if (aid < 0) continue;
    eg_elab_el_t av = eg_arg_value (
        c, eg_elaborate (c, aid, place_before, place_bb, place_bb, depth + 1), place_before,
        place_bb);
    if (av.reg != op->u.var)
      eg_rewire_input (c, bi, j, eg_var_op (c, av.reg), av.bi, eg_def_op (c, av.reg));
  }
  if (c->dump_on)
    fprintf (stderr, "AIWN_EG_PLACE eid=%d bi=%u before=%u bb=%lu\n", eid, bi->index,
             place_before != NULL ? place_before->index : 0, (unsigned long) place_bb->index);
  eg_place_insn (c, place_bb, place_before, insn, bi, TRUE);
  eg_elab_el_t res = {n->reg, bi, place_bb, 0, 0};
  eg_elab_record (c, eg_find (c, eid), scope, res);
  return res;
}

/* Apply a rewrite in place: reuse the original instruction's destination
   register instead of allocating a fresh MIR register per rewrite. */
static eg_elab_el_t eg_rewrite_original (eg_ctx_t *c, int oeid, int eid, bb_insn_t before,
                                        bb_t cur, bb_t scope, int depth) {
  eg_node_t *orig = eg_node (c, oeid), *bestn = eg_node (c, eid);
  bb_insn_t bi = orig->bi;
  MIR_insn_t insn = bi->insn;
  orig->flags |= EG_F_PLACED;
  bb_t place_bb = orig->bb;
  bb_insn_t place_before = before != NULL && before->bb == place_bb ? before
                                                                    : eg_insert_point (place_bb);
  MIR_op_t ops[EG_MAX_ARGS + 1];
  eg_elab_el_t args[EG_MAX_ARGS];
  ops[0] = insn->ops[0];
  int nargs = 0;
  for (int j = 0; j < bestn->nargs && j < EG_MAX_ARGS; j++) {
    args[nargs] = eg_arg_value (
        c, eg_elaborate (c, bestn->args[j], place_before, place_bb, place_bb, depth + 1),
        place_before, place_bb);
    ops[j + 1] = eg_var_op (c, args[nargs].reg);
    nargs++;
    eg_stats.applied++;
  }
  for (size_t j = 1; j < insn->nops; j++)
    if (insn->ops[j].data != NULL) remove_ssa_edge (c->gen, (ssa_edge_t) insn->ops[j].data);
  insn->code = bestn->op;
  insn->nops = (unsigned) (nargs + 1);
  for (int j = 0; j <= nargs; j++) {
    insn->ops[j] = ops[j];
    insn->ops[j].data = NULL;
  }
  eg_place_insn (c, place_bb, place_before, insn, bi, TRUE);
  for (int j = 0; j < nargs; j++)
    if (args[j].bi != NULL)
      add_ssa_edge (c->gen, args[j].bi, eg_def_op (c, args[j].reg), bi, j + 1);
  eg_elab_el_t res = {orig->reg, bi, place_bb, 0, 0};
  eg_elab_record (c, eg_find (c, oeid), scope, res);
  return res;
}

/* Materialize a synthetic (rewrite-created) enode into the CFG. */
static eg_elab_el_t eg_place_new (eg_ctx_t *c, int eid, bb_insn_t before, bb_t cur, bb_t scope,
                               int depth) {
  eg_node_t *n = eg_node (c, eid);
  eg_elab_el_t args[EG_MAX_ARGS];
  int nargs = 0;
  MIR_op_t ops[EG_MAX_ARGS + 1];
  MIR_type_t type = n->type != MIR_T_UNDEF ? n->type : MIR_T_I64;
  MIR_reg_t dst = gen_new_temp_reg (c->gen, type, c->func);
  ops[0] = eg_var_op (c, dst);
  for (int j = 0; j < n->nargs && j < EG_MAX_ARGS; j++) {
    eg_elab_el_t av = eg_arg_value (c, eg_elaborate (c, n->args[j], before, cur, scope, depth + 1),
                                   before, cur);
    args[nargs] = av;
    ops[j + 1] = eg_var_op (c, av.reg);
    nargs++;
  }
  bb_t target = eg_hoist_block (c, cur, args, nargs);
  bb_insn_t at = target == cur ? before : eg_insert_point (target);
  MIR_insn_t insn = MIR_new_insn_arr (c->ctx, n->op, (size_t) nargs + 1, ops);
  bb_insn_t bi = create_bb_insn (c->gen, insn, target);
  eg_place_insn (c, target, at, insn, bi, FALSE);
  for (int j = 0; j < nargs; j++)
    if (args[j].bi != NULL && args[j].reg > MAX_HARD_REG)
      add_ssa_edge (c->gen, args[j].bi, eg_def_op (c, args[j].reg), bi, j + 1);
  VARR_PUSH (bb_insn_t, c->emitted, bi);
  eg_stats.clones++;
  eg_elab_el_t res = {dst, bi, target, 0, 0};
  eg_elab_record (c, eg_find (c, eid), target == cur ? scope : target, res);
  return res;
}

static eg_elab_el_t eg_elaborate (eg_ctx_t *c, int id, bb_insn_t before, bb_t cur, bb_t scope,
                               int depth) {
  if (depth > 24) {
    eg_stats.rewrite_depth_hit++;
    return eg_elab_el_t {MIR_NON_VAR, NULL, cur, 1, 0};
  }
  int r = eg_find (c, id);
  if (r < 0) return eg_elab_el_t {MIR_NON_VAR, NULL, cur, 1, 0};
  eg_elab_el_t found;
  if (eg_elab_lookup (c, r, cur, &found)) return found;
  eg_node_t *root = eg_node (c, r);
  if (c->dump_on)
    fprintf (stderr, "AIWN_EG_ELAB id=%d root=%d kind=%d best=%d\n", id, r, root->kind,
             root->best);
  if (root->kind == EG_K_CONST) {
    if (root->origin_bi != NULL && root->origin_bb != NULL
        && eg_dominates (c, (int) root->origin_bb->index, (int) cur->index)) {
      eg_elab_el_t res = root->origin_eid >= 0
                             ? eg_place_original (c, root->origin_eid, before, cur, scope, depth)
                             : eg_elab_el_t {root->origin_reg, root->origin_bi, root->origin_bb, 0,
                                             root->imm};
      eg_elab_record (c, r, scope, res);
      return res;
    }
    eg_stats.remats++;
    return eg_elab_el_t {MIR_NON_VAR, NULL, cur, 1, root->imm};
  }
  if (root->kind == EG_K_ROOT) {
    bb_insn_t def = root->reg > MAX_HARD_REG && root->reg < (MIR_reg_t) c->nregs
                        ? c->reg2def[root->reg] : NULL;
    eg_elab_el_t res = {root->reg, def, root->bb, 0, 0};
    eg_elab_record (c, r, scope, res);
    return res;
  }
  int best = root->best >= 0 ? root->best : r;
  eg_node_t *n = eg_node (c, best);
  if (n->kind == EG_K_CONST) {
    if (n->origin_bi != NULL && n->origin_bb != NULL
        && eg_dominates (c, (int) n->origin_bb->index, (int) cur->index)) {
      eg_elab_el_t res = n->origin_eid >= 0
                             ? eg_place_original (c, n->origin_eid, before, cur, scope, depth)
                             : eg_elab_el_t {n->origin_reg, n->origin_bi, n->origin_bb, 0, n->imm};
      eg_elab_record (c, r, scope, res);
      return res;
    }
    eg_stats.remats++;
    return eg_elab_el_t {MIR_NON_VAR, NULL, cur, 1, n->imm};
  }
  if (n->kind == EG_K_ROOT) {
    /* A skeleton value is usable only where its def dominates the use. */
    if (n->bb != NULL && !eg_dominates (c, (int) n->bb->index, (int) cur->index) && id != best) {
      eg_node_t *orig = eg_node (c, id);
      if (orig->flags & EG_F_ORIGINAL)
        return eg_place_original (c, id, before, cur, scope, depth);
    }
    return eg_elaborate (c, best, before, cur, scope, depth + 1);
  }
  if (n->flags & EG_F_ORIGINAL) {
    eg_elab_el_t res = eg_place_original (c, best, before, cur, scope, depth);
    eg_elab_record (c, r, scope, res);
    return res;
  }
  return eg_place_new (c, best, before, cur, scope, depth);
}

/* ---------------------------- alias / memory ---------------------------- */

typedef struct {
  MIR_reg_t base, index;
  MIR_disp_t disp;
  MIR_scale_t scale;
  MIR_type_t type;
  MIR_alias_t alias, nonalias;
  MIR_reg_t val;
  bb_insn_t val_insn;
  MIR_op_t val_op;
  int valid;
} eg_mem_rec_t;

static void eg_alias_pass (eg_ctx_t *c) {
  eg_mem_rec_t recs[64];
  for (bb_t bb = DLIST_HEAD (bb_t, c->gen->curr_cfg->bbs); bb != NULL;
       bb = DLIST_NEXT (bb_t, bb)) {
    int nrec = 0;
    for (bb_insn_t bi = DLIST_HEAD (bb_insn_t, bb->bb_insns); bi != NULL;
         bi = DLIST_NEXT (bb_insn_t, bi)) {
      MIR_insn_t insn = bi->insn;
      MIR_op_t *mem = NULL;
      int store_p = 0;
      if (aiwn_opaque_insn_p (insn->code) || MIR_call_code_p (insn->code)) {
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
            && r->scale == mem->u.var_mem.scale && r->disp == mem->u.var_mem.disp
            && r->type == mem->u.var_mem.type && r->alias == mem->u.var_mem.alias
            && r->nonalias == mem->u.var_mem.nonalias) { found = i; break; }
      }
      if (store_p) {
        /* Any store may alias other tracked memory locations unless proven disjoint. */
        for (int i = 0; i < nrec; i++) {
          if (i == found || !recs[i].valid) continue;
          if (recs[i].base == mem->u.var_mem.base && recs[i].index == mem->u.var_mem.index
              && recs[i].scale == mem->u.var_mem.scale) {
            int64_t a0 = recs[i].disp, a1 = a0 + 8;
            int64_t b0 = mem->u.var_mem.disp, b1 = b0 + 8;
            if (a1 <= b0 || b1 <= a0) continue;
          }
          recs[i].valid = 0;
        }
        int plain_store = (insn->code == MIR_MOV || insn->code == MIR_FMOV
                           || insn->code == MIR_DMOV || insn->code == MIR_LDMOV)
                          && (mem->u.var_mem.type == MIR_T_I64 || mem->u.var_mem.type == MIR_T_U64
                              || mem->u.var_mem.type == MIR_T_P || mem->u.var_mem.type == MIR_T_F
                              || mem->u.var_mem.type == MIR_T_D || mem->u.var_mem.type == MIR_T_LD);
        if (!plain_store) {
          if (found >= 0) recs[found].valid = 0;
          continue;
        }
        if (found < 0 && nrec < 64) found = nrec++;
        if (found >= 0) {
          eg_mem_rec_t *r = &recs[found];
          r->base = mem->u.var_mem.base; r->index = mem->u.var_mem.index;
          r->scale = mem->u.var_mem.scale; r->disp = mem->u.var_mem.disp;
          r->type = mem->u.var_mem.type;
          r->alias = mem->u.var_mem.alias; r->nonalias = mem->u.var_mem.nonalias;
          r->val = MIR_NON_VAR;
          r->val_insn = NULL;
          r->val_op = MIR_op_t {};
          int def_p = 0;
          MIR_insn_op_mode (c->ctx, insn, 1, &def_p);
          if (!def_p && insn->nops > 1 && insn->ops[1].mode == MIR_OP_VAR) {
            r->val = insn->ops[1].u.var;
            r->val_insn = r->val > MAX_HARD_REG && r->val < (MIR_reg_t) c->nregs
                              ? c->reg2def[r->val] : NULL;
            r->val_op = insn->ops[1];
          } else if (insn->nops > 1 && insn->ops[1].mode != MIR_OP_VAR
                     && insn->ops[1].mode != MIR_OP_VAR_MEM && insn->ops[1].mode != MIR_OP_MEM) {
            r->val_insn = bi;
            r->val_op = insn->ops[1];
          }
          r->valid = 1;
          eg_stats.stores_tracked++;
        }
      } else if (found >= 0
                 && (insn->code == MIR_MOV || insn->code == MIR_FMOV
                     || insn->code == MIR_DMOV || insn->code == MIR_LDMOV)
                 && (recs[found].val != MIR_NON_VAR || recs[found].val_insn != NULL)) {
        eg_mem_rec_t *r = &recs[found];
        MIR_type_t t = (insn->ops[0].mode == MIR_OP_VAR && insn->ops[0].u.var > MAX_HARD_REG)
                           ? eg_type_of (c, insn->ops[0].u.var)
                           : MIR_T_I64;
        MIR_insn_code_t mv = t == MIR_T_F ? MIR_FMOV : t == MIR_T_D ? MIR_DMOV
                             : t == MIR_T_LD ? MIR_LDMOV : MIR_MOV;
        unsigned old_nops = insn->nops;
        MIR_op_t dst = insn->ops[0];
        MIR_op_t src = r->val != MIR_NON_VAR ? eg_var_op (c, r->val) : r->val_op;
        eg_rewire_input (c, bi, 1, src, r->val_insn, eg_def_op (c, r->val));
        insn->code = mv;
        insn->nops = 2;
        insn->ops[0] = dst;
        insn->ops[1] = src;
        for (unsigned j = 2; j < old_nops; j++) insn->ops[j] = MIR_op_t {};
        eg_stats.loads_forwarded++;
      }
    }
  }
}

/* cprop.isle-style copy propagation.  HolyC's C-like IR emits a MOV before
   almost every use of an argument or extended value; GVN alone cannot retire
   them.  Walk SSA use edges through chains of pure MOVs (same hard-register
   class, capped like MIR's legacy copy_prop) and point each use at the
   ultimate source.  The now-unused MOVs are retired by
   eg_delete_unused_originals below. */
static void eg_copy_prop (eg_ctx_t *c) {
  MIR_context_t ctx = c->ctx;
  MIR_func_t func = c->func;
  insn_var_iterator_t it;
  MIR_reg_t reg;
  int op_num;
  for (bb_t bb = DLIST_HEAD (bb_t, c->gen->curr_cfg->bbs); bb != NULL;
       bb = DLIST_NEXT (bb_t, bb))
    for (bb_insn_t bi = DLIST_HEAD (bb_insn_t, bb->bb_insns); bi != NULL;
         bi = DLIST_NEXT (bb_insn_t, bi)) {
      MIR_insn_t insn = bi->insn;
      if (MIR_addr_code_p (insn->code)) continue;
      FOREACH_IN_INSN_VAR (c->gen, it, insn, reg, op_num) {
        if (reg <= MAX_HARD_REG) continue;
        for (int step = 0; step < 30; step++) {
          ssa_edge_t se = (ssa_edge_t) insn->ops[op_num].data;
          if (se == NULL) break;
          bb_insn_t def = se->def;
          if (def->bb->index == 0) break; /* argument / undef initialization */
          MIR_insn_t def_insn = def->insn;
          if (!move_p (def_insn) || def_insn->ops[0].u.var == def_insn->ops[1].u.var) break;
          MIR_reg_t src = def_insn->ops[1].u.var;
          if (MIR_reg_hard_reg_name (ctx, def_insn->ops[0].u.var - MAX_HARD_REG, func)
              != MIR_reg_hard_reg_name (ctx, src - MAX_HARD_REG, func))
            break;
          remove_ssa_edge (c->gen, se);
          se = (ssa_edge_t) def_insn->ops[1].data;
          if (se == NULL) break;
          add_ssa_edge (c->gen, se->def, se->def_op_num, bi, op_num);
          rename_op_reg (c->gen, &insn->ops[op_num], reg, src, insn, TRUE);
          reg = src;
          eg_stats.rule[eg_rule_id ("cprop", "copy")]++;
          eg_stats.copy_fired++;
        }
      }
    }
}

/* DCE for the egraph-only pipeline.  MOVs kept in the CFG as skeleton roots
   (arguments, alloca results) can become dead after copy propagation; they
   were never lifted, so eg_delete_unused_originals does not see them.  Use
   MIR's own liveness predicate and deletion protocol, iterating to a
   fixpoint, instead of deferring to the legacy DCE pass. */
static void eg_dce (eg_ctx_t *c) {
  int changed;
  do {
    changed = 0;
    for (bb_t bb = DLIST_HEAD (bb_t, c->gen->curr_cfg->bbs); bb != NULL;
         bb = DLIST_NEXT (bb_t, bb))
      for (bb_insn_t bi = DLIST_HEAD (bb_insn_t, bb->bb_insns); bi != NULL;) {
        bb_insn_t next = DLIST_NEXT (bb_insn_t, bi);
        if (ssa_delete_insn_if_dead_p (c->gen, bi)) {
          eg_stats.deleted++;
          changed = 1;
        }
        bi = next;
      }
  } while (changed);
}

/* -------------------------- div/rem skeleton rules ---------------------- */

/* Cranelift opts/div_const.rs: magic_u32. */
typedef struct { uint64_t mul_by; int do_add; int shift_by; } eg_magic_t;

static eg_magic_t eg_magic_u32 (uint32_t d) {
  eg_magic_t m = {0, 0, 0};
  uint32_t nc = 0xffffffffu - (uint32_t) (-(int64_t) d) % d;
  uint32_t q1 = 0x80000000u / nc, r1 = 0x80000000u - q1 * nc;
  uint32_t q2 = 0x7fffffffu / d, r2 = 0x7fffffffu - q2 * d;
  int p = 31;
  for (;;) {
    p++;
    if (r1 >= nc - r1) { q1 = 2 * q1 + 1; r1 = 2 * r1 - nc; }
    else { q1 = 2 * q1; r1 = 2 * r1; }
    if (r2 + 1 >= d - r2) {
      if (q2 >= 0x7fffffffu) m.do_add = 1;
      q2 = 2 * q2 + 1; r2 = 2 * r2 + 1 - d;
    } else {
      if (q2 >= 0x80000000u) m.do_add = 1;
      q2 = 2 * q2; r2 = 2 * r2 + 1;
    }
    uint32_t delta = d - 1 - r2;
    if (!(p < 64 && (q1 < delta || (q1 == delta && r1 == 0)))) break;
  }
  m.mul_by = (uint64_t) (q2 + 1);
  m.shift_by = p - 32;
  return m;
}

static int eg_log2_u64 (uint64_t v) {
  int k = 0;
  while (v > 1) { v >>= 1; k++; }
  return k;
}

/* Returns an eclass id for the optimized division/remainder, or -1 if no
   skeleton rule applies.  Only 32-bit-safe sequences are generated: MIR has
   no umulhi insn, so 64-bit general magic is not emitted (see MIR.md). */
static int eg_skeleton_div (eg_ctx_t *c, MIR_insn_t insn, int *rule_out) {
  uint64_t d;
  int is_div = insn->code == MIR_UDIV || insn->code == MIR_UDIVS;
  int is_rem = insn->code == MIR_UMOD || insn->code == MIR_UMODS;
  if (!is_div && !is_rem) return -1;
  if (insn->nops < 3 || (insn->ops[2].mode != MIR_OP_INT && insn->ops[2].mode != MIR_OP_UINT))
    return -1;
  d = insn->ops[2].mode == MIR_OP_UINT ? insn->ops[2].u.u : (uint64_t) insn->ops[2].u.i;
  if (d == 0) return -1;
  if (insn->ops[1].mode != MIR_OP_VAR || insn->ops[1].u.var >= (MIR_reg_t) c->nregs) return -1;
  int x = c->reg2node[insn->ops[1].u.var];
  if (x < 0) return -1;
  if (d == 1) {
    *rule_out = eg_rule_id ("skeleton", is_div ? "udiv_one" : "urem_one");
    return is_div ? x : eg_const_node (c, 0, *rule_out);
  }
  if ((d & (d - 1)) == 0) {
    int k = eg_log2_u64 (d);
    if (is_div) {
      *rule_out = eg_rule_id ("skeleton", "udiv_pow2");
      return eg_op2 (c, MIR_URSH, x, eg_const_node (c, (uint64_t) k, *rule_out), *rule_out);
    }
    *rule_out = eg_rule_id ("skeleton", "urem_pow2");
    return eg_op2 (c, MIR_AND, x, eg_const_node (c, d - 1, *rule_out), *rule_out);
  }
  if (d > UINT32_MAX) return -1; /* no 128-bit product in MIR */
  eg_magic_t m = eg_magic_u32 ((uint32_t) d);
  *rule_out = eg_rule_id ("skeleton", "udiv_magic");
  int c32 = eg_const_node (c, UINT32_MAX, *rule_out);
  int x32 = eg_op2 (c, MIR_AND, x, c32, *rule_out);             /* zero-extend to 32 bits */
  int prod = eg_op2 (c, MIR_MUL, x32, eg_const_node (c, m.mul_by, *rule_out), *rule_out);
  int q0 = eg_op2 (c, MIR_URSH, prod, eg_const_node (c, 32, *rule_out), *rule_out);
  int q = q0;
  if (m.do_add) {
    int t1 = eg_op2 (c, MIR_SUB, x32, q0, *rule_out);
    int t2 = eg_op2 (c, MIR_URSH, t1, eg_const_node (c, 1, *rule_out), *rule_out);
    q = eg_op2 (c, MIR_ADD, q0, t2, *rule_out);
  }
  if (m.shift_by > 0)
    q = eg_op2 (c, MIR_URSH, q, eg_const_node (c, (uint64_t) m.shift_by, *rule_out), *rule_out);
  else if (m.do_add)
    q = eg_op2 (c, MIR_URSH, q, eg_const_node (c, 1, *rule_out), *rule_out);
  if (is_div) return q;
  int back = eg_op2 (c, MIR_AND, eg_op2 (c, MIR_MUL, q, eg_const_node (c, d, *rule_out), *rule_out),
                     c32, *rule_out);
  return eg_op2 (c, MIR_SUB, x32, back, *rule_out);
}

/* ------------------------------- driver --------------------------------- */

static void eg_walk_preorder (eg_ctx_t *c, bb_t bb, int depth);

static void eg_lift_block (eg_ctx_t *c, bb_t bb) {
  for (bb_insn_t bi = DLIST_HEAD (bb_insn_t, bb->bb_insns); bi != NULL;) {
    bb_insn_t next = DLIST_NEXT (bb_insn_t, bi);
    MIR_insn_t insn = bi->insn;
    int out_p = 0;
    MIR_insn_op_mode (c->ctx, insn, 0, &out_p);
    MIR_reg_t dst = out_p && insn->ops[0].mode == MIR_OP_VAR ? insn->ops[0].u.var : MIR_NON_VAR;

    /* Skeleton root value: keep the insn in place and record its result. */
    int skeleton = (dst == MIR_NON_VAR || dst <= MAX_HARD_REG || dst >= (MIR_reg_t) c->nregs
                    || (dst < (MIR_reg_t) c->nregs && c->pinned[dst]));
    if (!skeleton && (aiwn_opaque_insn_p (insn->code) || MIR_call_code_p (insn->code)
                      || fixed_place_insn_p (insn) || insn->code == MIR_PHI
                      || insn->code == MIR_DIV || insn->code == MIR_DIVS
                      || insn->code == MIR_UDIV || insn->code == MIR_UDIVS
                      || insn->code == MIR_MOD || insn->code == MIR_MODS
                      || insn->code == MIR_UMOD || insn->code == MIR_UMODS))
      skeleton = TRUE;
    if (!skeleton) {
      for (size_t j = 0; j < insn->nops; j++) {
        MIR_op_t *op = &insn->ops[j];
        if (op->mode == MIR_OP_VAR_MEM || op->mode == MIR_OP_MEM) skeleton = TRUE;
        else if (op->mode == MIR_OP_VAR && j > 0
                 && (op->u.var <= MAX_HARD_REG || op->u.var >= (MIR_reg_t) c->nregs
                     || c->reg2node[op->u.var] < 0))
          skeleton = TRUE;
        else if (op->mode == MIR_OP_REF || op->mode == MIR_OP_FLOAT || op->mode == MIR_OP_DOUBLE
                 || op->mode == MIR_OP_LDOUBLE)
          skeleton = TRUE;
      }
    }
    if (skeleton) {
      if (dst != MIR_NON_VAR && dst < (MIR_reg_t) c->nregs) {
        int noargs[EG_MAX_ARGS] = {-1, -1, -1};
        int id = eg_build (c, MIR_MOV, EG_K_ROOT, noargs, 0, 0, -1, bi, dst, bb, -1);
        c->reg2node[dst] = id;
      }
      bi = next;
      continue;
    }
    /* Pure: build an enode and detach the insn from the CFG. */
    int args[EG_MAX_ARGS] = {-1, -1, -1}, nargs = 0;
    for (size_t j = 1; j < insn->nops && nargs < EG_MAX_ARGS; j++) {
      MIR_op_t *op = &insn->ops[j];
      if (op->mode == MIR_OP_INT || op->mode == MIR_OP_UINT) {
        uint64_t v = op->mode == MIR_OP_UINT ? op->u.u : (uint64_t) op->u.i;
        args[nargs++] = eg_const_node (c, v, -1);
      } else if (op->mode == MIR_OP_VAR) {
        args[nargs++] = c->reg2node[op->u.var];
      } else {
        skeleton = TRUE;
        break;
      }
    }
    if (skeleton) {
      if (dst != MIR_NON_VAR && dst < (MIR_reg_t) c->nregs) {
        int noargs[EG_MAX_ARGS] = {-1, -1, -1};
        int id = eg_build (c, MIR_MOV, EG_K_ROOT, noargs, 0, 0, -1, bi, dst, bb, -1);
        c->reg2node[dst] = id;
      }
      bi = next;
      continue;
    }
    eg_stats.pure_insns++;
    c->lift_mode = TRUE;
    /* Unique key per original insn: GVN-style dedup of defs requires moving
       SSA use edges, which MIR's late passes do not tolerate; the egraph's
       own hashcons still dedups synthetic expressions and constants. */
    int id = eg_build (c, insn->code, EG_K_OP, args, nargs, ((uint64_t) bi->index) << 32, -1, bi,
                       dst, bb, -1);
    c->lift_mode = FALSE;
    eg_node_t *built = eg_node (c, id);
    if (built->bi != NULL && built->bi != bi) {
      /* GVN hit on an earlier lifted insn: alias this result to the survivor
         and delete the duplicate, exactly like Cranelift's value map. */
      MIR_reg_t surv = built->reg;
      eg_alias_def (c, bi, built->bi);
      if (dst < (MIR_reg_t) c->nregs) {
        c->reg2node[dst] = id;
        c->reg2def[dst] = c->reg2def[surv];
        c->reg2def_op[dst] = c->reg2def_op[surv];
      }
      bi = next;
      continue;
    }
    int oi = (int) VARR_LENGTH (bb_insn_t, c->origs);
    if (oi >= c->orig_cap) {
      int newcap = c->orig_cap ? c->orig_cap * 2 : 256;
      int *fresh = (int *) gen_malloc (c->gen, sizeof (int) * (size_t) newcap);
      for (int k = 0; k < oi; k++) fresh[k] = c->orig_node[k];
      if (c->orig_node != NULL) gen_free (c->gen, c->orig_node);
      c->orig_node = fresh;
      c->orig_cap = newcap;
    }
    VARR_PUSH (bb_insn_t, c->origs, bi);
    c->orig_node[oi] = id;
    built->orig = oi;
    built->flags |= EG_F_ORIGINAL;
    c->reg2node[dst] = id;
    built->flags |= EG_F_PLACED; /* stays in its original block */
    eg_stats.lifted++;
    bi = next;
  }
}

static void eg_walk_preorder (eg_ctx_t *c, bb_t bb, int depth) {
  (void) depth;
  eg_lift_block (c, bb);
  for (int i = 0; i < c->bb_count; i++)
    if (c->idom[i] >= 0 && c->bbs[c->idom[i]] == bb && c->bbs[i] != NULL)
      eg_walk_preorder (c, c->bbs[i], depth + 1);
}

static void eg_elaborate_block (eg_ctx_t *c, bb_t bb) {
  eg_ctx_dump_term = c->dump_on;
  bb_insn_t first_branch = NULL;
  for (bb_insn_t bi = DLIST_HEAD (bb_insn_t, bb->bb_insns); bi != NULL;) {
    bb_insn_t next = DLIST_NEXT (bb_insn_t, bi);
    MIR_insn_t insn = bi->insn;
    /* PHIs are pure from the egraph's point of view but their operands must
       stay tied to specific CFG predecessors; rewriting them would break
       make_conventional_ssa.  Leave them completely untouched. */
    if (insn->code == MIR_PHI) { bi = next; continue; }
    if (c->dump_on) {
      fprintf (stderr, "AIWN_EG_SKEL code=%d nops=%u op0mode=%d var=%d\n", (int) insn->code,
               insn->nops, (int) insn->ops[0].mode,
               insn->ops[0].mode == MIR_OP_VAR ? (int) insn->ops[0].u.var : -1);
    }
    if (eg_term_insn_p (insn) && first_branch == NULL) first_branch = bi;
    bb_insn_t before = first_branch != NULL ? first_branch : bi;

    /* Skeleton div/rem by constant (Cranelift simplify_skeleton). */
    int rule = -1;
    int rhs = eg_skeleton_div (c, insn, &rule);
    if (rhs >= 0) {
      eg_elab_el_t av = eg_arg_value (c, eg_elaborate (c, rhs, before, bb, bb, 0), before, bb);
      int out_p = 0;
      MIR_insn_op_mode (c->ctx, insn, 0, &out_p);
      MIR_reg_t dst = out_p && insn->ops[0].mode == MIR_OP_VAR ? insn->ops[0].u.var : MIR_NON_VAR;
      unsigned old_nops = insn->nops;
      MIR_op_t dstop = insn->ops[0];
      MIR_op_t src = eg_var_op (c, av.reg);
      eg_rewire_input (c, bi, 1, src, av.bi, eg_def_op (c, av.reg));
      insn->code = dst <= MAX_HARD_REG
                       ? MIR_MOV
                       : eg_move_code (eg_type_of (c, dst));
      insn->nops = 2;
      insn->ops[0] = dstop;
      insn->ops[1] = src;
      for (unsigned j = 2; j < old_nops; j++) insn->ops[j] = MIR_op_t {};
      eg_stats.rule[rule]++;
      eg_stats.skeleton_simplified++;
      bi = next;
      continue;
    }

    /* Demand-elaborate all skeleton inputs.  Do not assume inputs start at
       operand 1: MIR_RET and branch-like insns have their input at operand 0. */
    for (size_t j = 0; j < insn->nops; j++) {
      int out_p = 0;
      MIR_insn_op_mode (c->ctx, insn, j, &out_p);
      if (out_p) continue;
      MIR_op_t *op = &insn->ops[j];
      if (op->mode != MIR_OP_VAR || op->u.var <= MAX_HARD_REG || op->u.var >= (MIR_reg_t) c->nregs)
        continue;
      int aid = c->reg2node[op->u.var];
      if (aid < 0) continue;
      eg_elab_el_t av = eg_arg_value (c, eg_elaborate (c, aid, before, bb, bb, 0), before, bb);
      if (av.reg != op->u.var)
        eg_rewire_input (c, bi, j, eg_var_op (c, av.reg), av.bi, eg_def_op (c, av.reg));
    }
    /* Publish skeleton results in the current scope. */
    for (size_t j = 0; j < insn->nops; j++) {
      int out_p = 0;
      MIR_insn_op_mode (c->ctx, insn, j, &out_p);
      if (!out_p || insn->ops[j].mode != MIR_OP_VAR || insn->ops[j].u.var >= (MIR_reg_t) c->nregs)
        continue;
      MIR_reg_t reg = insn->ops[j].u.var;
      if (c->reg2node[reg] < 0) continue;
      eg_elab_el_t res = {reg, bi, bb, 0, 0};
      eg_elab_record (c, eg_find (c, c->reg2node[reg]), bb, res);
    }
    bi = next;
  }
}

static void eg_elaborate_preorder (eg_ctx_t *c, bb_t bb) {
  eg_elaborate_block (c, bb);
  for (int i = 0; i < c->bb_count; i++)
    if (c->idom[i] >= 0 && c->bbs[c->idom[i]] == bb && c->bbs[i] != NULL)
      eg_elaborate_preorder (c, c->bbs[i]);
}

static void eg_delete_unused_originals (eg_ctx_t *c) {
  size_t n = VARR_LENGTH (bb_insn_t, c->origs);
  /* Every lifted original was marked EG_F_PLACED at lift time ("stays in its
     original block"), so that flag cannot be used to decide liveness here.
     The only liveness test that matters is the SSA use chain on the result:
     a pure original with no uses is dead.  Retire those insns with MIR's own
     SSA-safe deletion protocol instead of leaving them for the legacy DCE
     pass (which the egraph now replaces).  Iterate to a fixpoint: deleting a
     dead consumer can make its input dead too. */
  int changed;
  do {
    changed = 0;
    for (size_t i = 0; i < n; i++) {
      bb_insn_t bi = VARR_ADDR (bb_insn_t, c->origs)[i];
      if (bi == NULL || bi->insn == NULL) continue;
      if (bi->insn->ops[0].data != NULL) continue;
      ssa_delete_insn (c->gen, bi->insn);
      VARR_ADDR (bb_insn_t, c->origs)[i] = NULL;
      eg_stats.deleted++;
      changed = 1;
    }
  } while (changed);
}

/* MIR's late passes walk the global insn list between block endpoints, so
   it must have exactly the same order as the per-block bb_insn lists. */
/* Hoisted: these knobs were sampled with getenv() for every compiled
   function (27k+ per bootstrap).  One static snapshot keeps getenv() off the
   hot path; the initialization branch is always predicted not-taken. */
typedef struct eg_env_s {
  int disabled, stats_on, rule_dump;
  const char *dump_fn, *dump_seq;
} eg_env_t;
static eg_env_t eg_env_snapshot(void) {
  static int inited = 0;
  static eg_env_t env;
  if (AIWN_ENV_INIT_P (inited)) {
    const char *stats = getenv ("AIWN_EG_STATS");
    env.disabled = getenv ("AIWN_EG_DISABLE") != NULL;
    env.stats_on = stats != NULL && *stats != '\0' && strcmp (stats, "0") != 0;
    env.rule_dump = getenv ("AIWN_EG_RULE_DUMP") != NULL;
    env.dump_fn = getenv ("AIWN_EG_DUMP_FN");
    env.dump_seq = getenv ("AIWN_EG_DUMP_N");
    inited = 1;
  }
  return env;
}

static void eg_sync_insn_order (eg_ctx_t *c) {
  eg_insn_set &in_block = *c->in_block;
  if (!in_block.empty ()) in_block.clear ();
  for (bb_t bb = DLIST_HEAD (bb_t, c->gen->curr_cfg->bbs); bb != NULL;
       bb = DLIST_NEXT (bb_t, bb))
    for (bb_insn_t x = DLIST_HEAD (bb_insn_t, bb->bb_insns); x != NULL;
         x = DLIST_NEXT (bb_insn_t, x))
      in_block.insert (x->insn);
  VARR (MIR_insn_t) * orphans = c->orphans;
  VARR_TRUNC (MIR_insn_t, orphans, 0);
  size_t total = 0;
  for (MIR_insn_t mi = DLIST_HEAD (MIR_insn_t, c->func->insns); mi != NULL;
       mi = DLIST_NEXT (MIR_insn_t, mi), total++)
    if (in_block.find (mi) == in_block.end ()) VARR_PUSH (MIR_insn_t, orphans, mi);
  MIR_insn_t mi;
  while ((mi = DLIST_HEAD (MIR_insn_t, c->func->insns)) != NULL)
    DLIST_REMOVE (MIR_insn_t, c->func->insns, mi);
  for (bb_t bb = DLIST_HEAD (bb_t, c->gen->curr_cfg->bbs); bb != NULL;
       bb = DLIST_NEXT (bb_t, bb))
    for (bb_insn_t x = DLIST_HEAD (bb_insn_t, bb->bb_insns); x != NULL;
         x = DLIST_NEXT (bb_insn_t, x))
      MIR_append_insn (c->ctx, c->gen->curr_func_item, x->insn);
  for (size_t i = 0; i < VARR_LENGTH (MIR_insn_t, orphans); i++)
    MIR_append_insn (c->ctx, c->gen->curr_func_item, VARR_GET (MIR_insn_t, orphans, i));
  (void) total;
  if (eg_env_snapshot().dump_seq != NULL) {
    for (MIR_insn_t mi = DLIST_HEAD (MIR_insn_t, c->func->insns); mi != NULL;
         mi = DLIST_NEXT (MIR_insn_t, mi)) {
      MIR_insn_t cur = mi;
      for (int k = 0; k < 64 && cur->code == MIR_MOV && cur->ops[1].mode == MIR_OP_VAR; k++) {
        ssa_edge_t se = (ssa_edge_t) cur->ops[1].data;
        if (se == NULL) break;
        cur = se->def->insn;
        if (cur == mi) {
          fprintf (stderr, "AIWN_EG_MOV_CYCLE start=%p via=%p\n", (void *) mi, (void *) cur);
          break;
        }
      }
    }
  }
}

static struct eg_scratch *eg_get_scratch (gen_ctx_t gen_ctx) {
  struct eg_scratch *sc = (struct eg_scratch *) gen_ctx->eg_scratch;
  if (sc == NULL) {
    MIR_alloc_t alloc = gen_alloc (gen_ctx);
    sc = (struct eg_scratch *) gen_malloc (gen_ctx, sizeof (struct eg_scratch));
    memset (sc, 0, sizeof (*sc));
    sc->const_copies = new eg_const_map ();
    sc->hashcons = new eg_hc_set ();
    sc->elab = new eg_elab_map ();
    sc->in_block = new eg_insn_set ();
    VARR_CREATE (eg_node_t, sc->nodes, alloc, 128);
    VARR_CREATE (bb_insn_t, sc->origs, alloc, 64);
    VARR_CREATE (bb_insn_t, sc->emitted, alloc, 32);
    VARR_CREATE (bb_insn_t, sc->aliased, alloc, 32);
    VARR_CREATE (MIR_insn_t, sc->orphans, alloc, 32);
    gen_ctx->eg_scratch = sc;
  }
  return sc;
}

static void mir_aiwn_egraph_finish (gen_ctx_t gen_ctx) {
  struct eg_scratch *sc = (struct eg_scratch *) gen_ctx->eg_scratch;
  if (sc == NULL) return;
  delete sc->const_copies;
  delete sc->hashcons;
  delete sc->elab;
  delete sc->in_block;
  VARR_DESTROY (eg_node_t, sc->nodes);
  VARR_DESTROY (bb_insn_t, sc->origs);
  VARR_DESTROY (bb_insn_t, sc->emitted);
  VARR_DESTROY (bb_insn_t, sc->aliased);
  VARR_DESTROY (MIR_insn_t, sc->orphans);
  if (sc->orig_node != NULL) gen_free (gen_ctx, sc->orig_node);
  if (sc->bbs != NULL) gen_free (gen_ctx, sc->bbs);
  if (sc->idom != NULL) gen_free (gen_ctx, sc->idom);
  if (sc->depth != NULL) gen_free (gen_ctx, sc->depth);
  if (sc->reg2node != NULL) gen_free (gen_ctx, sc->reg2node);
  if (sc->reg2type != NULL) gen_free (gen_ctx, sc->reg2type);
  if (sc->pinned != NULL) gen_free (gen_ctx, sc->pinned);
  if (sc->reg2def != NULL) gen_free (gen_ctx, sc->reg2def);
  if (sc->reg2def_op != NULL) gen_free (gen_ctx, sc->reg2def_op);
  gen_free (gen_ctx, sc);
  gen_ctx->eg_scratch = NULL;
}

static void mir_aiwn_egraph (MIR_context_t ctx, gen_ctx_t gen_ctx) {
  eg_env_t eg_env = eg_env_snapshot();
  if (eg_env.disabled) return;
  const char *env = eg_env.stats_on ? "1" : NULL;
  const char *dump = eg_env.dump_fn;
  eg_ctx_t c;
  memset (&c, 0, sizeof (c));
  c.ctx = ctx;
  c.gen = gen_ctx;
  c.func = gen_ctx->curr_func_item->u.func;
  c.rewrite_type = MIR_T_I64;
  int seq = ++eg_func_seq;
  c.stats_on = env != NULL && *env != '\0' && strcmp (env, "0") != 0;
  c.env_dump_rules = eg_env.rule_dump;
  const char *dump_seq_env = eg_env.dump_seq;
  if (dump != NULL) {
    std::strncpy (c.dump_name, dump, sizeof (c.dump_name) - 1);
    const char *fname = MIR_item_name (ctx, gen_ctx->curr_func_item);
    c.dump_on = std::strstr (fname, c.dump_name) != NULL;
  }
  if (dump_seq_env != NULL) c.dump_on = (seq == atoi (dump_seq_env));
  c.nregs = (int) gen_ctx->curr_cfg->max_var + 1;
  /* AIWN physical/tied register variables (`reg Rn`) are opaque to the
     egraph: their pseudo-regs alias hardware registers and inline asm writes
     are visible through them.  Never rewrite such a function. */
  for (int r = MAX_HARD_REG + 1; r < c.nregs; r++)
    if (MIR_reg_hard_reg_name (ctx, r - MAX_HARD_REG, c.func) != NULL) return;
  c.bb_count = (int) curr_bb_index + 1;
  c.entry_bb = (int) DLIST_HEAD (bb_t, gen_ctx->curr_cfg->bbs)->index;

  if (c.dump_on) {
    FILE *old_dbg = debug_file;
    debug_file = stderr;
    fprintf (stderr, "AIWN_EG_BEFORE %s\n", eg_fn_name (&c));
    print_CFG (gen_ctx, TRUE, FALSE, TRUE, TRUE, NULL);
    debug_file = old_dbg;
  }

  struct eg_scratch *sc = eg_get_scratch (gen_ctx);
  if (!sc->const_copies->empty ()) sc->const_copies->clear ();
  if (!sc->hashcons->empty ()) sc->hashcons->clear ();
  if (!sc->elab->empty ()) sc->elab->clear ();
  VARR_TRUNC (eg_node_t, sc->nodes, 0);
  VARR_TRUNC (bb_insn_t, sc->origs, 0);
  VARR_TRUNC (bb_insn_t, sc->emitted, 0);
  VARR_TRUNC (bb_insn_t, sc->aliased, 0);
  c.const_copies = sc->const_copies;
  c.nodes = sc->nodes;
  c.origs = sc->origs;
  c.emitted = sc->emitted;
  c.aliased = sc->aliased;
  c.hashcons = sc->hashcons;
  c.elab = sc->elab;
  c.in_block = sc->in_block;
  c.orphans = sc->orphans;
  c.orig_node = sc->orig_node;
  c.orig_cap = sc->orig_cap;

  if (c.bb_count > sc->bb_cap) {
    int new_cap = sc->bb_cap ? sc->bb_cap : 64;
    while (new_cap < c.bb_count) new_cap *= 2;
    if (sc->bbs != NULL) gen_free (gen_ctx, sc->bbs);
    if (sc->idom != NULL) gen_free (gen_ctx, sc->idom);
    if (sc->depth != NULL) gen_free (gen_ctx, sc->depth);
    sc->bbs = (bb_t *) gen_malloc (gen_ctx, sizeof (bb_t) * (size_t) new_cap);
    sc->idom = (int *) gen_malloc (gen_ctx, sizeof (int) * (size_t) new_cap);
    sc->depth = (int *) gen_malloc (gen_ctx, sizeof (int) * (size_t) new_cap);
    sc->bb_cap = new_cap;
  }
  c.bbs = sc->bbs;
  c.idom = sc->idom;
  c.depth = sc->depth;
  memset (c.bbs, 0, sizeof (bb_t) * (size_t) c.bb_count);
  for (int i = 0; i < c.bb_count; i++) { c.idom[i] = -1; c.depth[i] = 0; }
  for (bb_t bb = DLIST_HEAD (bb_t, gen_ctx->curr_cfg->bbs); bb != NULL;
       bb = DLIST_NEXT (bb_t, bb))
    c.bbs[bb->index] = bb;

  calculate_dominators (gen_ctx);
  for (int i = 0; i < c.bb_count; i++) {
    if (c.bbs[i] == NULL || i == c.entry_bb) continue;
    bb_t bb = c.bbs[i];
    int best = -1;
    bitmap_iterator_t bi;
    size_t bit;
    for (bitmap_iterator_init (&bi, bb->dom_in); bitmap_iterator_next (&bi, &bit);) {
      int j = (int) bit;
      if (j != i && j < c.bb_count && c.bbs[j] != NULL)
        if (best < 0 || c.depth[j] > c.depth[best]) best = j;
    }
    c.idom[i] = best;
    c.depth[i] = best >= 0 ? c.depth[best] + 1 : 1;
  }

  if (c.nregs > sc->reg_cap) {
    int new_cap = sc->reg_cap ? sc->reg_cap : 256;
    while (new_cap < c.nregs) new_cap *= 2;
    if (sc->reg2node != NULL) gen_free (gen_ctx, sc->reg2node);
    if (sc->reg2type != NULL) gen_free (gen_ctx, sc->reg2type);
    if (sc->pinned != NULL) gen_free (gen_ctx, sc->pinned);
    if (sc->reg2def != NULL) gen_free (gen_ctx, sc->reg2def);
    if (sc->reg2def_op != NULL) gen_free (gen_ctx, sc->reg2def_op);
    sc->reg2node = (int *) gen_malloc (gen_ctx, sizeof (int) * (size_t) new_cap);
    sc->reg2type = (MIR_type_t *) gen_malloc (gen_ctx, sizeof (MIR_type_t) * (size_t) new_cap);
    sc->pinned = (unsigned char *) gen_malloc (gen_ctx, sizeof (unsigned char) * (size_t) new_cap);
    sc->reg2def = (bb_insn_t *) gen_malloc (gen_ctx, sizeof (bb_insn_t) * (size_t) new_cap);
    sc->reg2def_op = (int *) gen_malloc (gen_ctx, sizeof (int) * (size_t) new_cap);
    sc->reg_cap = new_cap;
  }
  c.reg2node = sc->reg2node;
  c.reg2type = sc->reg2type;
  c.pinned = sc->pinned;
  c.reg2def = sc->reg2def;
  c.reg2def_op = sc->reg2def_op;
  for (int i = 0; i < c.nregs; i++) c.reg2type[i] = MIR_T_UNDEF;
  memset (c.pinned, 0, sizeof (unsigned char) * (size_t) c.nregs);
  for (bb_t bb = DLIST_HEAD (bb_t, gen_ctx->curr_cfg->bbs); bb != NULL;
       bb = DLIST_NEXT (bb_t, bb))
    for (bb_insn_t bi = DLIST_HEAD (bb_insn_t, bb->bb_insns); bi != NULL;
         bi = DLIST_NEXT (bb_insn_t, bi))
      for (size_t j = 0; j < bi->insn->nops; j++) {
        MIR_op_t *op = &bi->insn->ops[j];
        if (op->mode != MIR_OP_VAR_MEM) continue;
        if (op->u.var_mem.base > MAX_HARD_REG && op->u.var_mem.base < (MIR_reg_t) c.nregs)
          c.pinned[op->u.var_mem.base] = 1;
        if (op->u.var_mem.index > MAX_HARD_REG && op->u.var_mem.index < (MIR_reg_t) c.nregs)
          c.pinned[op->u.var_mem.index] = 1;
      }
  for (int i = 0; i < c.nregs; i++) { c.reg2node[i] = -1; c.reg2def[i] = NULL; c.reg2def_op[i] = 0; }
  for (bb_t bb = DLIST_HEAD (bb_t, gen_ctx->curr_cfg->bbs); bb != NULL;
       bb = DLIST_NEXT (bb_t, bb))
    for (bb_insn_t bi = DLIST_HEAD (bb_insn_t, bb->bb_insns); bi != NULL;
         bi = DLIST_NEXT (bb_insn_t, bi)) {
      int out_p = 0;
      MIR_insn_op_mode (ctx, bi->insn, 0, &out_p);
      if (out_p && bi->insn->ops[0].mode == MIR_OP_VAR && bi->insn->ops[0].u.var > MAX_HARD_REG
          && bi->insn->ops[0].u.var < (MIR_reg_t) c.nregs) {
        c.reg2def[bi->insn->ops[0].u.var] = bi;
        c.reg2def_op[bi->insn->ops[0].u.var] =
            get_var_def_op_num (gen_ctx, bi->insn->ops[0].u.var, bi->insn);
      }
    }

  eg_alias_pass (&c);
  eg_copy_prop (&c);

  /* Lift pure insns in domtree preorder so defs precede uses. */
  eg_walk_preorder (&c, DLIST_HEAD (bb_t, gen_ctx->curr_cfg->bbs), 0);
  eg_extract (&c);

  if (gen_ctx->curr_cfg->root_loop_node == NULL) build_loop_tree (gen_ctx);
  /* Create preheader blocks so eg_hoist_block has a place to put hoisted
     loop-invariant computations (same as MIR's own LICM pass). */
  licm_add_loop_preheaders (gen_ctx, gen_ctx->curr_cfg->root_loop_node);
  eg_elaborate_preorder (&c, DLIST_HEAD (bb_t, gen_ctx->curr_cfg->bbs));
  eg_delete_unused_originals (&c);
  eg_dce (&c);
  if (gen_ctx->curr_cfg->root_loop_node != NULL) {
    destroy_loop_tree (gen_ctx, gen_ctx->curr_cfg->root_loop_node);
    gen_ctx->curr_cfg->root_loop_node = NULL;
  }

  eg_sync_insn_order (&c);
  if (c.dump_on) {
    FILE *old_dbg = debug_file;
    debug_file = stderr;
    fprintf (stderr, "AIWN_EG_AFTER %s\n", eg_fn_name (&c));
    print_CFG (gen_ctx, TRUE, FALSE, TRUE, TRUE, NULL);
    std::unordered_set<bb_insn_t> seen;
    for (bb_t bb = DLIST_HEAD (bb_t, c.gen->curr_cfg->bbs); bb != NULL;
         bb = DLIST_NEXT (bb_t, bb))
      for (bb_insn_t x = DLIST_HEAD (bb_insn_t, bb->bb_insns); x != NULL;
           x = DLIST_NEXT (bb_insn_t, x))
        if (!seen.insert (x).second) fprintf (stderr, "AIWN_EG_DUP_BBI %u\n", x->index);
    size_t k = 0;
    MIR_insn_t mi = DLIST_HEAD (MIR_insn_t, c.func->insns);
    for (bb_t bb = DLIST_HEAD (bb_t, c.gen->curr_cfg->bbs); bb != NULL;
         bb = DLIST_NEXT (bb_t, bb))
      for (bb_insn_t x = DLIST_HEAD (bb_insn_t, bb->bb_insns); x != NULL;
           x = DLIST_NEXT (bb_insn_t, x), k++) {
        if (mi == NULL || mi != x->insn) {
          fprintf (stderr, "AIWN_EG_ORDER_MISMATCH k=%zu mi=%p(code=%d) bi=%p(code=%d)\n", k,
                   (void *) mi, mi ? (int) mi->code : -1, (void *) x->insn, (int) x->insn->code);
          break;
        }
        mi = DLIST_NEXT (MIR_insn_t, mi);
      }
    fprintf (stderr, "AIWN_EG_ORDER checked=%zu\n", k);
    debug_file = old_dbg;
  }
  if (c.stats_on) {
    fprintf (stderr, "AIWN_EG_SEQ %d %s\n", seq, eg_fn_name (&c));
    eg_stats_dump (eg_fn_name (&c));
  }

  sc->orig_node = c.orig_node;
  sc->orig_cap = c.orig_cap;
}

/* Restore mir-gen.cc's local aliases after the header is included. */
#define curr_cfg gen_ctx->curr_cfg
#define curr_func_item gen_ctx->curr_func_item
#define optimize_level gen_ctx->optimize_level
