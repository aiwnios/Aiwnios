/* Exhaustive C11 state-space verifier for AIR invariants:
 *   1. structured_loops() + branch_depth() + WASM label-stack equivalence
 *      across ALL CFG shapes for N = 1..5 blocks (forward edges, backedges,
 *      nested loops, and AIR_SWITCH inside/outside loops).
 *   2. wasm_match_mem_offset() memory64 unbounded (u64 + u32) vs mod-2^64
 *      wraparound across boundary 64-bit values and [0, 1024) guard page,
 *      plus constructive counterexample when imm >= 1024 for non-frame base.
 *   3. AIR_BOUNDS_CHECK 8-byte granule arithmetic across ALL
 *      (off in 0..15, width in {1,2,4,8}, s0, s1 in {0..8, 0xFD}).
 */
#include <assert.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- 1. structured_loops() + branch_depth() + WASM label stack ---- */

enum {
  EX_RET = 0,
  EX_NEXT = 1,
  EX_JMP = 2,
  EX_JNZ = 3,
  EX_SWITCH = 4,
};

typedef struct {
  uint8_t exit_kind;
  uint8_t t1;
  uint8_t t2;
  uint8_t t3;
  uint8_t nswitch;
} McBlock;

typedef struct {
  uint32_t nb;
  McBlock blk[6];
} McCfg;

typedef struct {
  unsigned end, parent, labels, closes;
  unsigned forward_level, loop_level, active;
} McWasmRegion;

/* Mirrors air_switch_case_body() for empty JMP forwarding blocks: follows
 * pure forwarding blocks (capped at nb steps to guard against cycles). */
static unsigned cfg_switch_case_body(const McCfg *f, unsigned b) {
  for (unsigned step = 0; step < f->nb; step++) {
    const McBlock *blk = &f->blk[b];
    if (blk->exit_kind == EX_NEXT && b + 1 < f->nb) {
      b = b + 1;
    } else if (blk->exit_kind == EX_JMP) {
      b = blk->t1;
    } else {
      break;
    }
  }
  return b;
}

static unsigned cfg_branch_depth(const McWasmRegion *p, unsigned k,
                                 unsigned dst) {
  if (!p)
    return dst - k - 1;
  return p[k].active - (dst <= k ? p[dst].loop_level : p[dst].forward_level);
}

static int cfg_switch_target_ok(const McWasmRegion *p, unsigned root,
                                unsigned k, unsigned dst) {
  if (dst > k) {
    unsigned landing = p[dst].parent;
    if (landing != root && k < landing)
      return 0;
  }
  return 1;
}

/* Exact translation of structured_loops() from vendor/air/src/wasm.c. */
static McWasmRegion *cfg_structured_loops(const McCfg *f,
                                          int resolve_switch_body) {
  unsigned root = f->nb, owner = root;
  McWasmRegion *p = calloc((size_t)root + 1, sizeof *p);
  if (!p)
    return NULL;
  p[root].end = root;

  for (unsigned k = 0; k < root; k++) {
    const McBlock *b = &f->blk[k];
    if ((b->exit_kind == EX_JMP || b->exit_kind == EX_JNZ) && b->t1 <= k) {
      if (k + 1 > p[b->t1].end)
        p[b->t1].end = k + 1;
    } else if (b->exit_kind == EX_SWITCH) {
      unsigned targets[3] = {b->t1, b->t2, b->t3};
      for (unsigned j = 0; j < b->nswitch; j++) {
        unsigned raw = targets[j];
        unsigned body =
            resolve_switch_body ? cfg_switch_case_body(f, raw) : raw;
        if ((raw <= k) != (body <= k))
          goto fallback;
        if (raw <= k && k + 1 > p[raw].end)
          p[raw].end = k + 1;
        if (body <= k && k + 1 > p[body].end)
          p[body].end = k + 1;
      }
    }
  }

  for (unsigned k = 0; k < root; k++) {
    while (owner != root && p[owner].end == k)
      owner = p[owner].parent;
    p[k].parent = owner;
    if (k)
      p[owner].labels++;
    if (p[k].end) {
      if (p[k].end > p[owner].end)
        goto fallback;
      p[p[k].end - 1].closes++;
      owner = k;
    }
  }

  unsigned open = p[root].labels;
  for (unsigned k = 0; k < root; k++) {
    const McBlock *b = &f->blk[k];
    if ((b->exit_kind == EX_JMP || b->exit_kind == EX_JNZ) && b->t1 > k) {
      unsigned landing = p[b->t1].parent;
      if (landing != root && k < landing)
        goto fallback;
    } else if (b->exit_kind == EX_SWITCH) {
      unsigned targets[3] = {b->t1, b->t2, b->t3};
      for (unsigned j = 0; j < b->nswitch; j++) {
        unsigned raw = targets[j];
        unsigned body =
            resolve_switch_body ? cfg_switch_case_body(f, raw) : raw;
        if (!cfg_switch_target_ok(p, root, k, raw) ||
            !cfg_switch_target_ok(p, root, k, body))
          goto fallback;
      }
    }
    if (k)
      p[k].forward_level = open--;
    if (p[k].end) {
      p[k].loop_level = ++open;
      open += p[k].labels;
    }
    p[k].active = open;
    open -= p[k].closes;
  }
  return p;
fallback:
  free(p);
  return NULL;
}

typedef struct {
  uint8_t is_loop;
  uint8_t target;
} WasmLabel;

/* Verify structural invariants + constructive WASM label-stack equivalence. */
static void verify_accepted_cfg(const McCfg *f, const McWasmRegion *reg,
                                int resolve_switch_body) {
  unsigned root = f->nb;

  /* 1. Zero crossing intervals. */
  for (unsigned h = 0; h < root; h++) {
    if (!reg[h].end)
      continue;
    assert(reg[h].end > h && reg[h].end <= root);
    for (unsigned inner = h + 1; inner < reg[h].end; inner++) {
      if (reg[inner].end)
        assert(reg[inner].end <= reg[h].end);
    }
  }

  /* 2. Zero side entries. */
  for (unsigned k = 0; k < root; k++) {
    const McBlock *b = &f->blk[k];
    if ((b->exit_kind == EX_JMP || b->exit_kind == EX_JNZ) && b->t1 > k) {
      unsigned landing = reg[b->t1].parent;
      assert(landing == root || k >= landing);
    } else if (b->exit_kind == EX_SWITCH) {
      unsigned targets[3] = {b->t1, b->t2, b->t3};
      for (unsigned j = 0; j < b->nswitch; j++) {
        unsigned dst =
            resolve_switch_body ? cfg_switch_case_body(f, targets[j]) : targets[j];
        if (dst > k) {
          unsigned landing = reg[dst].parent;
          assert(landing == root || k >= landing);
        }
      }
    }
  }

  /* 3. Constructive WASM structured control-flow label stack simulation. */
  WasmLabel stk[64];
  unsigned sp = 0;

  /* Outer blocks owned by root, pushed in reverse landing order so the
   * innermost targets the earliest block > 0 with parent == root. */
  for (int j = (int)root - 1; j >= 1; j--) {
    if (reg[j].parent == root) {
      assert(sp < 64);
      stk[sp++] = (WasmLabel){0, (uint8_t)j};
    }
  }
  assert(sp == reg[root].labels);

  for (unsigned k = 0; k < root; k++) {
    if (reg[k].end) {
      assert(sp < 64);
      stk[sp++] = (WasmLabel){1, (uint8_t)k};
      unsigned pushed_blks = 0;
      for (int j = (int)root - 1; j > (int)k; j--) {
        if (reg[j].parent == k) {
          assert(sp < 64);
          stk[sp++] = (WasmLabel){0, (uint8_t)j};
          pushed_blks++;
        }
      }
      assert(pushed_blks == reg[k].labels);
    }

    /* Active depth invariant at emission of block k. */
    assert(sp == reg[k].active);

    const McBlock *b = &f->blk[k];
    if ((b->exit_kind == EX_JMP || b->exit_kind == EX_JNZ) && b->t1 != k + 1) {
      unsigned dst = b->t1;
      unsigned d = cfg_branch_depth(reg, k, dst);
      assert(d < sp);
      unsigned idx = sp - 1 - d;
      if (dst <= k) {
        assert(stk[idx].is_loop == 1 && stk[idx].target == dst);
        assert(d == reg[k].active - reg[dst].loop_level);
      } else {
        assert(stk[idx].is_loop == 0 && stk[idx].target == dst);
        assert(d == reg[k].active - reg[dst].forward_level);
      }
    } else if (b->exit_kind == EX_SWITCH) {
      unsigned targets[3] = {b->t1, b->t2, b->t3};
      for (unsigned j = 0; j < b->nswitch; j++) {
        unsigned dst =
            resolve_switch_body ? cfg_switch_case_body(f, targets[j]) : targets[j];
        unsigned d = cfg_branch_depth(reg, k, dst);
        assert(d < sp);
        unsigned idx = sp - 1 - d;
        if (dst <= k) {
          assert(stk[idx].is_loop == 1 && stk[idx].target == dst);
          assert(d == reg[k].active - reg[dst].loop_level);
        } else {
          assert(stk[idx].is_loop == 0 && stk[idx].target == dst);
          assert(d == reg[k].active - reg[dst].forward_level);
        }
      }
    }

    /* Close loops ending at k. */
    for (unsigned c = 0; c < reg[k].closes; c++) {
      assert(sp > 0);
      WasmLabel top = stk[--sp];
      assert(top.is_loop == 1 && reg[top.target].end == k + 1);
    }
    /* Close forward block landing at k + 1. */
    if (k + 1 < root) {
      assert(sp > 0);
      WasmLabel top = stk[--sp];
      assert(top.is_loop == 0 && top.target == k + 1);
    }
  }
  assert(sp == 0);
}

typedef struct {
  unsigned long long total_cfgs;
  unsigned long long accepted_cfgs;
  unsigned long long rejected_cfgs;
  unsigned long long accepted_with_switch;
  unsigned long long accepted_nested_loops;
} CfgStats;

static void enumerate_cfgs(McCfg *f, unsigned k, CfgStats *st) {
  if (k == f->nb) {
    st->total_cfgs++;
    McWasmRegion *reg = cfg_structured_loops(f, 0);
    if (reg) {
      st->accepted_cfgs++;
      int has_sw = 0, loop_cnt = 0, max_nest = 0;
      for (unsigned i = 0; i < f->nb; i++) {
        if (f->blk[i].exit_kind == EX_SWITCH)
          has_sw = 1;
        if (reg[i].end)
          loop_cnt++;
        if (reg[i].parent != f->nb && reg[i].end)
          max_nest = 1;
      }
      if (has_sw)
        st->accepted_with_switch++;
      if (max_nest || loop_cnt >= 2)
        st->accepted_nested_loops++;
      verify_accepted_cfg(f, reg, 0);
      free(reg);
    } else {
      st->rejected_cfgs++;
    }
    return;
  }

  /* EX_RET */
  f->blk[k] = (McBlock){EX_RET, 0, 0, 0, 0};
  enumerate_cfgs(f, k + 1, st);

  /* EX_NEXT */
  if (k + 1 < f->nb) {
    f->blk[k] = (McBlock){EX_NEXT, (uint8_t)(k + 1), 0, 0, 0};
    enumerate_cfgs(f, k + 1, st);
  }

  /* EX_JMP */
  for (unsigned t = 0; t < f->nb; t++) {
    if (t == k + 1)
      continue;
    f->blk[k] = (McBlock){EX_JMP, (uint8_t)t, 0, 0, 0};
    enumerate_cfgs(f, k + 1, st);
  }

  /* EX_JNZ */
  if (k + 1 < f->nb) {
    for (unsigned t = 0; t < f->nb; t++) {
      if (t == k + 1)
        continue;
      f->blk[k] = (McBlock){EX_JNZ, (uint8_t)t, 0, 0, 0};
      enumerate_cfgs(f, k + 1, st);
    }
  }

  /* EX_SWITCH (all unordered distinct pairs t1 < t2) */
  for (unsigned t1 = 0; t1 < f->nb; t1++) {
    for (unsigned t2 = t1 + 1; t2 < f->nb; t2++) {
      f->blk[k] = (McBlock){EX_SWITCH, (uint8_t)t1, (uint8_t)t2, 0, 2};
      enumerate_cfgs(f, k + 1, st);
    }
  }
}

static void check_switch_forwarding_cases(void) {
  /* Targeted 5-block CFGs with 3-way SWITCH inside nested loops and
   * forwarding blocks resolving via air_switch_case_body(). */
  McCfg nested_sw = {
      .nb = 5,
      .blk =
          {
              {EX_NEXT, 1, 0, 0, 0},
              {EX_NEXT, 2, 0, 0, 0},
              {EX_SWITCH, 1, 2, 4, 3}, /* backedges to 1 and 2, exit to 4 */
              {EX_JMP, 0, 0, 0, 0},    /* outer backedge to 0 */
              {EX_RET, 0, 0, 0, 0},
          },
  };
  McWasmRegion *reg = cfg_structured_loops(&nested_sw, 1);
  assert(reg != NULL);
  verify_accepted_cfg(&nested_sw, reg, 1);
  free(reg);

  /* Forwarding block flips (raw <= k) != (body <= k): must reject. */
  McCfg bad_fwd = {
      .nb = 5,
      .blk =
          {
              {EX_NEXT, 1, 0, 0, 0},
              {EX_SWITCH, 3, 4, 0, 2}, /* raw=3 > 1, forwards to 0 <= 1! */
              {EX_RET, 0, 0, 0, 0},
              {EX_JMP, 0, 0, 0, 0},
              {EX_RET, 0, 0, 0, 0},
          },
  };
  McWasmRegion *rej = cfg_structured_loops(&bad_fwd, 1);
  assert(rej == NULL);
}

/* ---- 2. wasm_match_mem_offset() soundness ---- */

static int mc_wasm_match_mem_offset(int is_frame, uint64_t imm) {
  return (is_frame && imm <= (uint64_t)INT32_MAX) || imm < 1024ULL;
}

static void check_wasm_mem_offset(void) {
  /* Representative boundary bases covering:
   * - [0, 2048] (guard page + immediate post-guard)
   * - [2^32 - 2048, 2^32 + 2048]
   * - [UINT64_MAX - 2048, UINT64_MAX] (negative indices -1..-2049) */
  enum { MAX_VALS = 13000 };
  uint64_t *bases = malloc(MAX_VALS * sizeof(uint64_t));
  assert(bases != NULL);
  size_t nb = 0;

  for (uint64_t x = 0; x <= 2048ULL; x++)
    bases[nb++] = x;
  for (uint64_t x = (1ULL << 32) - 2048ULL; x <= (1ULL << 32) + 2048ULL; x++)
    bases[nb++] = x;
  for (uint64_t d = 0; d <= 2048ULL; d++)
    bases[nb++] = UINT64_MAX - d;

  uint64_t imms[4110];
  size_t ni = 0;
  for (uint64_t x = 0; x <= 2048ULL; x++)
    imms[ni++] = x;
  imms[ni++] = (uint64_t)INT32_MAX - 1ULL;
  imms[ni++] = (uint64_t)INT32_MAX;
  imms[ni++] = (uint64_t)INT32_MAX + 1ULL;
  imms[ni++] = (uint64_t)UINT32_MAX;
  imms[ni++] = 0x100000ULL;

  const uint64_t MEM_LIMIT = 1ULL << 33; /* 8 GiB memory64 guest max */
  unsigned long long checked_pairs = 0;
  unsigned long long nonframe_accepted_valid = 0;

  for (size_t i = 0; i < nb; i++) {
    uint64_t base = bases[i];
    int valid_frame = (base >= 1024ULL && base <= MEM_LIMIT - (uint64_t)INT32_MAX - 16ULL);
    for (size_t j = 0; j < ni; j++) {
      uint64_t imm = imms[j];
      checked_pairs++;
      uint64_t eff_wrap = base + imm;
      __uint128_t eff_unbounded = (__uint128_t)base + (__uint128_t)imm;

      /* Case A: non-frame base */
      if (mc_wasm_match_mem_offset(0, imm)) {
        if (eff_wrap >= 1024ULL && eff_wrap < MEM_LIMIT) {
          assert(eff_unbounded == (__uint128_t)eff_wrap);
          nonframe_accepted_valid++;
        }
      }

      /* Case B: frame pointer base (positive stack address in linear memory) */
      if (valid_frame && mc_wasm_match_mem_offset(1, imm)) {
        assert(eff_wrap >= 1024ULL && eff_wrap < MEM_LIMIT);
        assert(eff_unbounded == (__uint128_t)eff_wrap);
      }
    }
  }

  /* Demonstrate the exact counterexample when imm >= 1024 on non-frame base. */
  uint64_t cx_base = (uint64_t)(-(int64_t)8); /* 0xFFFFFFFFFFFFFFF8 */
  uint64_t cx_imm = 0x100000ULL;              /* >= 1024 */
  uint64_t cx_wrap = cx_base + cx_imm;        /* 0xFFFF8: valid >= 1024! */
  __uint128_t cx_unbounded = (__uint128_t)cx_base + (__uint128_t)cx_imm;
  assert(!mc_wasm_match_mem_offset(0, cx_imm));
  assert(cx_wrap == 0xFFFF8ULL && cx_wrap >= 1024ULL && cx_wrap < MEM_LIMIT);
  assert(cx_unbounded > (__uint128_t)MEM_LIMIT);

  /* Tightest boundary counterexample right at imm = 1024: base = -1 (or -8 + 1032). */
  uint64_t cx2_base = UINT64_MAX;             /* -1 */
  uint64_t cx2_imm = 1025ULL;                 /* 1025 */
  uint64_t cx2_wrap = cx2_base + cx2_imm;     /* 1024: valid! */
  __uint128_t cx2_unbounded = (__uint128_t)cx2_base + (__uint128_t)cx2_imm;
  assert(!mc_wasm_match_mem_offset(0, cx2_imm));
  assert(cx2_wrap == 1024ULL);
  assert(cx2_unbounded > (__uint128_t)MEM_LIMIT);

  printf("[AIR] wasm_match_mem_offset: %llu boundary pairs verified; "
         "%llu valid non-frame cases exact; counterexamples confirmed at "
         "imm=1025 (wrap=1024) & imm=0x100000 (wrap=0xffff8).\n",
         checked_pairs, nonframe_accepted_valid);
  free(bases);
}

/* ---- 3. AIR_BOUNDS_CHECK 8-byte granule arithmetic ---- */

static int bc_oracle_valid(unsigned off, unsigned width, uint8_t s0, uint8_t s1) {
  for (unsigned i = 0; i < width; i++) {
    unsigned b = off + i;
    unsigned g = b >> 3;
    unsigned lane = b & 7u;
    uint8_t sg = (g == 0) ? s0 : (g == 1 ? s1 : 0u);
    if (sg == 0u || sg > 8u || lane >= sg)
      return 0;
  }
  return 1;
}

static int bc_fast_path_triggers(unsigned off, unsigned width, uint8_t s0,
                                 uint8_t s1) {
  uint8_t sg = ((off >> 3) == 0) ? s0 : s1;
  int64_t sh_signed = (int64_t)(int8_t)sg;
  return (int64_t)((off & 7u) + width) > sh_signed;
}

static int bc_slow_path_rejects(unsigned off, unsigned width, uint8_t s0,
                                uint8_t s1) {
  for (unsigned i = 0; i < width; i++) {
    unsigned b = off + i;
    unsigned g = b >> 3;
    unsigned lane = b & 7u;
    uint8_t sg = (g == 0) ? s0 : (g == 1 ? s1 : 0u);
    if (sg == 0xFDu || sg == 0u || sg > 8u || lane >= sg)
      return 1;
  }
  return 0;
}

static void check_bounds_check_arithmetic(void) {
  static const uint8_t shadow_vals[10] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 0xFD};
  static const unsigned widths[4] = {1, 2, 4, 8};
  unsigned long long cases = 0;
  unsigned long long oobs = 0;
  unsigned long long valid_straddles = 0;

  for (unsigned off = 0; off < 16; off++) {
    for (unsigned wi = 0; wi < 4; wi++) {
      unsigned width = widths[wi];
      for (unsigned i0 = 0; i0 < 10; i0++) {
        for (unsigned i1 = 0; i1 < 10; i1++) {
          uint8_t s0 = shadow_vals[i0];
          uint8_t s1 = shadow_vals[i1];
          cases++;

          int valid = bc_oracle_valid(off, width, s0, s1);
          int fast = bc_fast_path_triggers(off, width, s0, s1);
          int slow = bc_slow_path_rejects(off, width, s0, s1);

          if (!valid) {
            oobs++;
            /* Fast path MUST trigger on every OOB, and slow path MUST reject. */
            assert(fast);
            assert(slow);
          } else {
            /* Valid access: either fast path skips or slow path accepts. */
            if (fast) {
              assert((off & 7u) + width > 8u); /* Only cross-granule straddles */
              assert(!slow);
              valid_straddles++;
            }
          }
          if ((off & 7u) + width <= 8u) {
            /* Same-granule fast path is exact iff. */
            assert(fast == !valid);
          }
        }
      }
    }
  }

  printf("[AIR] AIR_BOUNDS_CHECK: %llu exhaustive (off,width,s0,s1) states "
         "verified (%llu OOBs caught, %llu valid cross-granule straddles "
         "accepted by slow path, 0 missed OOBs, 0 false positives).\n",
         cases, oobs, valid_straddles);
}

int main(void) {
  unsigned long long grand_total = 0, grand_accepted = 0;
  for (unsigned nb = 1; nb <= 5; nb++) {
    McCfg f;
    memset(&f, 0, sizeof f);
    f.nb = nb;
    CfgStats st = {0};
    enumerate_cfgs(&f, 0, &st);
    grand_total += st.total_cfgs;
    grand_accepted += st.accepted_cfgs;
    printf("[AIR] structured_loops N=%u: total=%llu accepted=%llu "
           "(switch=%llu nested=%llu) rejected=%llu -- ALL WASM stacks exact.\n",
           nb, st.total_cfgs, st.accepted_cfgs, st.accepted_with_switch,
           st.accepted_nested_loops, st.rejected_cfgs);
  }
  check_switch_forwarding_cases();
  printf("[AIR] structured_loops summary: %llu total CFGs checked across "
         "N=1..5, %llu accepted CFGs passed constructive WASM stack proof.\n",
         grand_total, grand_accepted);

  check_wasm_mem_offset();
  check_bounds_check_arithmetic();
  return 0;
}
