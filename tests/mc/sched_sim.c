/*
 * Zero-dependency C11 deterministic explicit-state schedule explorer for Aiwnios:
 *   1. multic_posix.inc 3-state futex sleep/wake protocol (no lost wakeups)
 *   2. JobQue + CoreAPSethTask + TaskWait/TaskQueInsChild BreakLock protocol
 *   3. WASM JSPI per-worker ownership, cross-core coreWake guard, and
 *      WAKE_KILL deferred TaskEnd on a dying task's own stack
 *
 * Includes negative-control runs verifying that each model catches the real
 * concurrency/logic bugs fixed in multic_posix.inc, Job.HC, Sched.HC, and
 * wasm_state.c.
 */

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Bit positions matching Src/KernelA.HH and Src/Sched.HC */
enum {
  TASKf_KILL_TASK = 1,
  TASKf_SUSPENDED = 2,
  TASKf_IDLE = 3,
  TASKf_AWAITING_MSG = 9,
  TASKf_BREAK_LOCKED = 10,
  TASKf_PENDING_BREAK = 11,
  TASKf_WASM_WAKE_BREAK = 15,
  TASKf_WASM_WAKE_KILL = 16,
};

/* =========================================================================
 * Generic explicit-state DFS/graph store with open-addressing deduplication
 * ========================================================================= */

#define SIM_MAX_STATES (1u << 18) /* 262,144 states cap */
#define SIM_HASH_CAP   (1u << 19) /* 524,288 slots */

typedef struct {
  uint8_t *states;     /* dense array: idx * state_sz */
  uint32_t *ht;        /* hash -> idx + 1 (0 = empty) */
  int32_t *parent;     /* parent state index for trace printing */
  const char **action; /* action label reaching this state */
  uint32_t count;
  size_t state_sz;
  /* Adjacency edges for reverse-reachability (AG EF goal) checks. */
  uint32_t *rev_head;
  uint32_t *rev_to;
  uint32_t *rev_next;
  uint32_t edge_count;
  uint32_t edge_cap;
} StateGraph;

static uint64_t fnv1a(const void *buf, size_t len) {
  const uint8_t *p = (const uint8_t *)buf;
  uint64_t h = 14695981039346656037ULL;
  for (size_t i = 0; i < len; i++) {
    h ^= p[i];
    h *= 1099511628211ULL;
  }
  return h;
}

static void graph_init(StateGraph *g, size_t state_sz) {
  memset(g, 0, sizeof *g);
  g->state_sz = state_sz;
  g->states = calloc(SIM_MAX_STATES, state_sz);
  g->ht = calloc(SIM_HASH_CAP, sizeof(uint32_t));
  g->parent = malloc(SIM_MAX_STATES * sizeof(int32_t));
  g->action = calloc(SIM_MAX_STATES, sizeof(char *));
  g->rev_head = malloc(SIM_MAX_STATES * sizeof(uint32_t));
  g->edge_cap = SIM_MAX_STATES * 4u;
  g->rev_to = malloc(g->edge_cap * sizeof(uint32_t));
  g->rev_next = malloc(g->edge_cap * sizeof(uint32_t));
  if (!g->states || !g->ht || !g->parent || !g->action || !g->rev_head ||
      !g->rev_to || !g->rev_next) {
    fprintf(stderr, "sched_sim: OOM allocating state graph\n");
    abort();
  }
  memset(g->rev_head, 0xff, SIM_MAX_STATES * sizeof(uint32_t));
}

static void graph_free(StateGraph *g) {
  free(g->states);
  free(g->ht);
  free(g->parent);
  free(g->action);
  free(g->rev_head);
  free(g->rev_to);
  free(g->rev_next);
}

static void graph_add_rev_edge(StateGraph *g, uint32_t from, uint32_t to) {
  if (g->edge_count >= g->edge_cap) {
    uint32_t new_cap = g->edge_cap * 2u;
    uint32_t *nt = realloc(g->rev_to, new_cap * sizeof(uint32_t));
    uint32_t *nn = realloc(g->rev_next, new_cap * sizeof(uint32_t));
    if (!nt || !nn) {
      fprintf(stderr, "sched_sim: OOM growing edges\n");
      abort();
    }
    g->rev_to = nt;
    g->rev_next = nn;
    g->edge_cap = new_cap;
  }
  uint32_t e = g->edge_count++;
  g->rev_to[e] = from;
  g->rev_next[e] = g->rev_head[to];
  g->rev_head[to] = e;
}

/* Returns true if newly inserted; *out_idx receives state id. */
static bool graph_intern(StateGraph *g, const void *st, int32_t parent_idx,
                         const char *act, uint32_t *out_idx) {
  uint64_t h = fnv1a(st, g->state_sz);
  uint32_t mask = SIM_HASH_CAP - 1u;
  uint32_t slot = (uint32_t)h & mask;
  while (g->ht[slot] != 0) {
    uint32_t id = g->ht[slot] - 1u;
    if (memcmp(g->states + (size_t)id * g->state_sz, st, g->state_sz) == 0) {
      *out_idx = id;
      return false;
    }
    slot = (slot + 1u) & mask;
  }
  if (g->count >= SIM_MAX_STATES) {
    fprintf(stderr, "sched_sim: exceeded SIM_MAX_STATES (%u)\n",
            SIM_MAX_STATES);
    abort();
  }
  uint32_t id = g->count++;
  memcpy(g->states + (size_t)id * g->state_sz, st, g->state_sz);
  g->ht[slot] = id + 1u;
  g->parent[id] = parent_idx;
  g->action[id] = act;
  *out_idx = id;
  return true;
}

static void graph_print_trace(const StateGraph *g, uint32_t idx) {
  uint32_t chain[256];
  size_t len = 0;
  int32_t cur = (int32_t)idx;
  while (cur >= 0 && len < 256) {
    chain[len++] = (uint32_t)cur;
    cur = g->parent[cur];
  }
  fprintf(stderr, "Counterexample trace (%zu steps):\n", len);
  for (size_t i = len; i > 0; i--) {
    uint32_t s = chain[i - 1];
    fprintf(stderr, "  [%2zu] state=%u via %s\n", len - i, s,
            g->action[s] ? g->action[s] : "<init>");
  }
}

/* =========================================================================
 * Model 1: multic_posix.inc futex sleep/wake (1 sleeper + 2 concurrent wakers)
 * ========================================================================= */

typedef struct {
  int32_t wake_futex;
  uint8_t no_sleep; /* Used only when buggy_mode == true */
  uint8_t futex_woken;
  uint8_t work_posted;
  uint8_t work_consumed;
  uint8_t sleeper_pc;
  uint8_t waker_pc[2];
  uint8_t _pad;
} FutexState;
_Static_assert(sizeof(FutexState) == 12, "FutexState must have no padding");

typedef struct {
  FutexState st;
  const char *act;
} FutexStep;

static size_t futex_next(const FutexState *s, bool buggy_mode,
                         FutexStep out[8]) {
  size_t n = 0;

  /* Sleeper transitions */
  switch (s->sleeper_pc) {
    case 0: { /* Poll work queue before sleeping */
      FutexState ns = *s;
      if (ns.work_consumed < ns.work_posted) {
        ns.work_consumed++;
        ns.sleeper_pc = (ns.work_consumed == 2) ? 6 : 0;
        out[n++] = (FutexStep){ns, "sleeper:consume_work"};
      } else {
        ns.sleeper_pc = 1;
        out[n++] = (FutexStep){ns, "sleeper:enter_MPSleepHP"};
      }
      break;
    }
    case 1: {
      FutexState ns = *s;
      if (!buggy_mode) {
        /* 3-state xchg(&wake_futex, 1) */
        int old = ns.wake_futex;
        ns.wake_futex = 1;
        ns.sleeper_pc = (old == 2) ? 4 : 2;
        out[n++] = (FutexStep){ns, old == 2 ? "sleeper:xchg_saw_wake"
                                            : "sleeper:xchg_armed_1"};
      } else {
        /* Buggy 2-flag LBtr(&no_sleep, 0) */
        uint8_t old = ns.no_sleep;
        ns.no_sleep = 0;
        ns.sleeper_pc = old ? 5 : 2;
        out[n++] = (FutexStep){ns, old ? "sleeper:no_sleep_hit"
                                       : "sleeper:no_sleep_miss"};
      }
      break;
    }
    case 2: {
      FutexState ns = *s;
      if (!buggy_mode) {
        /* futex_wait(wake_futex, 1): returns immediately if state != 1 or woken */
        if (ns.wake_futex != 1 || ns.futex_woken) {
          ns.futex_woken = 0;
          ns.sleeper_pc = 4;
          out[n++] = (FutexStep){ns, "sleeper:futex_wake_or_eagain"};
        }
      } else {
        /* Buggy: LBts(&wake_futex, 0) AFTER checking no_sleep */
        ns.wake_futex = 1;
        ns.sleeper_pc = 3;
        out[n++] = (FutexStep){ns, "sleeper:set_wake_futex_1"};
      }
      break;
    }
    case 3: {
      /* Buggy only: futex_wait(&wake_futex, 1) */
      if (s->wake_futex != 1 || s->futex_woken) {
        FutexState ns = *s;
        ns.futex_woken = 0;
        ns.wake_futex = 0;
        ns.sleeper_pc = 5;
        out[n++] = (FutexStep){ns, "sleeper:buggy_futex_return"};
      }
      break;
    }
    case 4: {
      /* Fixed: xchg(&wake_futex, 0) before re-polling queue */
      FutexState ns = *s;
      ns.wake_futex = 0;
      ns.sleeper_pc = 5;
      out[n++] = (FutexStep){ns, "sleeper:reset_futex_0"};
      break;
    }
    case 5: {
      FutexState ns = *s;
      if (ns.work_consumed < ns.work_posted) {
        ns.work_consumed++;
        ns.sleeper_pc = (ns.work_consumed == 2) ? 6 : 0;
        out[n++] = (FutexStep){ns, "sleeper:consume_after_wake"};
      } else {
        ns.sleeper_pc = 0;
        out[n++] = (FutexStep){ns, "sleeper:retry_poll"};
      }
      break;
    }
    default:
      break;
  }

  /* Two concurrent wakers */
  for (int w = 0; w < 2; w++) {
    switch (s->waker_pc[w]) {
      case 0: {
        FutexState ns = *s;
        ns.work_posted++;
        ns.waker_pc[w] = 1;
        out[n++] = (FutexStep){ns, w == 0 ? "waker0:publish_work"
                                          : "waker1:publish_work"};
        break;
      }
      case 1: {
        FutexState ns = *s;
        if (!buggy_mode) {
          int old = ns.wake_futex;
          ns.wake_futex = 2;
          ns.waker_pc[w] = (old == 1) ? 2 : 3;
          out[n++] = (FutexStep){ns, w == 0 ? "waker0:xchg_2" : "waker1:xchg_2"};
        } else {
          ns.no_sleep = 1;
          ns.waker_pc[w] = 2;
          out[n++] = (FutexStep){ns, w == 0 ? "waker0:set_no_sleep"
                                            : "waker1:set_no_sleep"};
        }
        break;
      }
      case 2: {
        FutexState ns = *s;
        if (!buggy_mode) {
          ns.futex_woken = 1;
          ns.waker_pc[w] = 3;
          out[n++] = (FutexStep){ns, w == 0 ? "waker0:futex_wake"
                                            : "waker1:futex_wake"};
        } else {
          if (ns.wake_futex == 1)
            ns.futex_woken = 1;
          ns.waker_pc[w] = 3;
          out[n++] = (FutexStep){ns, w == 0 ? "waker0:check_wake_futex"
                                            : "waker1:check_wake_futex"};
        }
        break;
      }
      default:
        break;
    }
  }

  return n;
}

static bool run_futex_model(bool buggy_mode, bool expect_pass) {
  StateGraph g;
  graph_init(&g, sizeof(FutexState));

  FutexState init = {0};
  uint32_t root = 0;
  graph_intern(&g, &init, -1, "<init>", &root);

  uint32_t *stack = malloc(SIM_MAX_STATES * sizeof(uint32_t));
  size_t sp = 0;
  stack[sp++] = root;

  bool found_bug = false;
  uint32_t transitions = 0;
  uint32_t terminal_states = 0;

  while (sp > 0) {
    uint32_t u = stack[--sp];
    FutexState cur;
    memcpy(&cur, g.states + (size_t)u * sizeof(FutexState), sizeof cur);

    FutexStep steps[8];
    size_t n = futex_next(&cur, buggy_mode, steps);
    if (n == 0) {
      if (cur.sleeper_pc != 6 || cur.waker_pc[0] != 3 || cur.waker_pc[1] != 3 ||
          cur.work_consumed != 2) {
        if (expect_pass) {
          fprintf(stderr, "FAIL [futex]: lost wakeup / deadlock at state %u "
                          "(sleeper_pc=%u wake_futex=%d w0=%u w1=%u "
                          "posted=%u consumed=%u)\n",
                  u, cur.sleeper_pc, cur.wake_futex, cur.waker_pc[0],
                  cur.waker_pc[1], cur.work_posted, cur.work_consumed);
          graph_print_trace(&g, u);
        }
        found_bug = true;
        break;
      }
      terminal_states++;
      continue;
    }

    for (size_t i = 0; i < n; i++) {
      transitions++;
      uint32_t v = 0;
      if (graph_intern(&g, &steps[i].st, (int32_t)u, steps[i].act, &v))
        stack[sp++] = v;
    }
  }

  printf("  [Model 1: multic_posix futex (%s)] states=%u transitions=%u "
         "terminals=%u -> %s\n",
         buggy_mode ? "negative-control buggy" : "fixed 3-state", g.count,
         transitions, terminal_states,
         expect_pass ? (found_bug ? "FAIL" : "PASS")
                     : (found_bug ? "PASS (bug caught)" : "FAIL (missed bug)"));

  free(stack);
  graph_free(&g);
  return expect_pass ? !found_bug : found_bug;
}

/* =========================================================================
 * Model 2: JobQue + CoreAPSethTask + TaskWait/TaskQueInsChild BreakLock
 * ========================================================================= */

typedef struct {
  uint32_t t0_flags;
  uint32_t t1_flags;
  int8_t core1_sleep;
  uint8_t post_pc;
  uint8_t seth_pc;
  uint8_t job_ctrl_locked;
  uint8_t jobs_waiting;
  uint8_t jobs_posted;
  uint8_t jobs_done;
  uint8_t core1_woken;
  uint8_t t0_in_break_cs;
  uint8_t t1_in_break_cs;
  uint8_t break_injected;
  uint8_t _pad;
} SchedJobState;
_Static_assert(sizeof(SchedJobState) == 20, "SchedJobState must have no padding");

typedef struct {
  SchedJobState st;
  const char *act;
} SchedJobStep;

#define MAX_MODEL_JOBS 2

static size_t sched_job_next(const SchedJobState *s, bool buggy_breaklock,
                             SchedJobStep out[10]) {
  size_t n = 0;

  /* Core 0: JobQue (2 jobs) + TaskWait + TaskQueInsChild */
  switch (s->post_pc) {
    case 0: { /* Idle -> either post job or enter TaskQueInsChild */
      if (s->jobs_posted < MAX_MODEL_JOBS) {
        SchedJobState ns = *s;
        ns.post_pc = 1;
        out[n++] = (SchedJobStep){ns, "core0:JobQue_start"};
      } else {
        SchedJobState ns = *s;
        ns.post_pc = 6;
        out[n++] = (SchedJobStep){ns, "core0:TaskWait_start"};
      }
      break;
    }
    case 1: { /* JobQue: MPAwake(1) pre-lock */
      SchedJobState ns = *s;
      int old = ns.core1_sleep;
      ns.core1_sleep = 2;
      if (old == 1)
        ns.core1_woken = 1;
      ns.post_pc = 2;
      out[n++] = (SchedJobStep){ns, "core0:JobQue_MPAwake_pre"};
      break;
    }
    case 2: { /* JobQue: acquire JOBCf_LOCKED */
      if (!s->job_ctrl_locked) {
        SchedJobState ns = *s;
        ns.job_ctrl_locked = 1;
        ns.post_pc = 3;
        out[n++] = (SchedJobStep){ns, "core0:JobQue_lock"};
      }
      break;
    }
    case 3: { /* JobQue: clear TASKf_AWAITING_MSG if queue empty */
      SchedJobState ns = *s;
      if (ns.jobs_waiting == 0)
        ns.t1_flags &= ~(1u << TASKf_AWAITING_MSG);
      ns.post_pc = 4;
      out[n++] = (SchedJobStep){ns, "core0:JobQue_clr_await"};
      break;
    }
    case 4: { /* JobQue: MPAwake(1) inside lock */
      SchedJobState ns = *s;
      int old = ns.core1_sleep;
      ns.core1_sleep = 2;
      if (old == 1)
        ns.core1_woken = 1;
      ns.post_pc = 5;
      out[n++] = (SchedJobStep){ns, "core0:JobQue_MPAwake_inlock"};
      break;
    }
    case 5: { /* JobQue: insert job + unlock */
      SchedJobState ns = *s;
      ns.jobs_waiting++;
      ns.jobs_posted++;
      ns.job_ctrl_locked = 0;
      ns.post_pc = (ns.jobs_posted < MAX_MODEL_JOBS) ? 0 : 6;
      out[n++] = (SchedJobStep){ns, "core0:JobQue_enqueue_unlock"};
      break;
    }
    case 6: { /* TaskWait: bl = BreakLock */
      SchedJobState ns = *s;
      ns.t0_in_break_cs = 1;
      ns.t0_flags |= (1u << TASKf_BREAK_LOCKED);
      ns.post_pc = 7;
      out[n++] = (SchedJobStep){ns, "core0:TaskWait_BreakLock"};
      break;
    }
    case 7: { /* TaskWait: wait until Core 1 is idle and queue empty */
      if (s->jobs_waiting == 0 && s->jobs_done == MAX_MODEL_JOBS &&
          (s->t1_flags & (1u << TASKf_IDLE))) {
        SchedJobState ns = *s;
        ns.post_pc = 8;
        out[n++] = (SchedJobStep){ns, "core0:TaskWait_saw_idle"};
      }
      break;
    }
    case 8: { /* TaskWait: if (bl) BreakUnlock (or buggy BreakLock!) */
      SchedJobState ns = *s;
      ns.t0_in_break_cs = 0;
      if (!buggy_breaklock) {
        ns.t0_flags &= ~(1u << TASKf_BREAK_LOCKED);
        if (ns.t0_flags & (1u << TASKf_PENDING_BREAK)) {
          ns.t0_flags &= ~(1u << TASKf_PENDING_BREAK);
          ns.t0_flags |= (1u << TASKf_WASM_WAKE_BREAK);
        }
      } else {
        /* Bug from Job.HC:243: calls BreakLock again! */
        ns.t0_flags |= (1u << TASKf_BREAK_LOCKED);
      }
      ns.post_pc = 9;
      out[n++] = (SchedJobStep){
          ns, buggy_breaklock ? "core0:TaskWait_BUGGY_BreakLock"
                              : "core0:TaskWait_BreakUnlock"};
      break;
    }
    case 9: { /* TaskQueInsChild: bl = BreakLock */
      SchedJobState ns = *s;
      ns.t0_in_break_cs = 1;
      ns.t0_flags |= (1u << TASKf_BREAK_LOCKED);
      ns.post_pc = 10;
      out[n++] = (SchedJobStep){ns, "core0:TaskQueInsChild_BreakLock"};
      break;
    }
    case 10: { /* TaskQueInsChild: if (bl) BreakUnlock (or buggy BreakLock) */
      SchedJobState ns = *s;
      ns.t0_in_break_cs = 0;
      if (!buggy_breaklock) {
        ns.t0_flags &= ~(1u << TASKf_BREAK_LOCKED);
        if (ns.t0_flags & (1u << TASKf_PENDING_BREAK)) {
          ns.t0_flags &= ~(1u << TASKf_PENDING_BREAK);
          ns.t0_flags |= (1u << TASKf_WASM_WAKE_BREAK);
        }
      } else {
        ns.t0_flags |= (1u << TASKf_BREAK_LOCKED);
      }
      ns.post_pc = 11;
      out[n++] = (SchedJobStep){
          ns, buggy_breaklock ? "core0:TaskQueInsChild_BUGGY_BreakLock"
                              : "core0:TaskQueInsChild_BreakUnlock"};
      break;
    }
    default:
      break;
  }

  /* Optional Ctrl-Alt-C pending break injection while Core 0 holds BreakLock */
  if (!s->break_injected && (s->t0_flags & (1u << TASKf_BREAK_LOCKED))) {
    SchedJobState ns = *s;
    ns.t0_flags |= (1u << TASKf_PENDING_BREAK);
    ns.break_injected = 1;
    out[n++] = (SchedJobStep){ns, "irq:inject_PENDING_BREAK"};
  }

  /* Core 1: CoreAPSethTask loop */
  switch (s->seth_pc) {
    case 0: { /* bl = BreakLock */
      SchedJobState ns = *s;
      ns.t1_in_break_cs = 1;
      ns.t1_flags |= (1u << TASKf_BREAK_LOCKED);
      ns.seth_pc = 1;
      out[n++] = (SchedJobStep){ns, "core1:Seth_BreakLock"};
      break;
    }
    case 1: { /* acquire JOBCf_LOCKED */
      if (!s->job_ctrl_locked) {
        SchedJobState ns = *s;
        ns.job_ctrl_locked = 1;
        ns.seth_pc = 2;
        out[n++] = (SchedJobStep){ns, "core1:Seth_lock_ctrl"};
      }
      break;
    }
    case 2: { /* Run waiting job or exit loop to BreakUnlock */
      SchedJobState ns = *s;
      if (ns.jobs_waiting > 0) {
        ns.jobs_waiting--;
        ns.jobs_done++;
        ns.job_ctrl_locked = 0;
        ns.seth_pc = 1;
        out[n++] = (SchedJobStep){ns, "core1:JobRunOne"};
      } else {
        ns.seth_pc = 3;
        out[n++] = (SchedJobStep){ns, "core1:queue_empty"};
      }
      break;
    }
    case 3: { /* if (bl) BreakUnlock (while still holding JOBCf_LOCKED) */
      SchedJobState ns = *s;
      ns.t1_in_break_cs = 0;
      ns.t1_flags &= ~(1u << TASKf_BREAK_LOCKED);
      ns.seth_pc = 4;
      out[n++] = (SchedJobStep){ns, "core1:Seth_BreakUnlock"};
      break;
    }
    case 4: { /* LBts(AWAITING_MSG); LBtr(JOBCf_LOCKED); LBts(IDLE) */
      SchedJobState ns = *s;
      ns.t1_flags |= (1u << TASKf_AWAITING_MSG) | (1u << TASKf_IDLE);
      ns.job_ctrl_locked = 0;
      ns.seth_pc = 5;
      out[n++] = (SchedJobStep){ns, "core1:set_await_idle_unlock"};
      break;
    }
    case 5: { /* MPSleepHP(mS) if AWAITING_MSG, else finish */
      if (s->jobs_done == MAX_MODEL_JOBS && s->post_pc == 11) {
        SchedJobState ns = *s;
        ns.seth_pc = 8;
        out[n++] = (SchedJobStep){ns, "core1:quiescent_done"};
      } else if (s->t1_flags & (1u << TASKf_AWAITING_MSG)) {
        SchedJobState ns = *s;
        int old = ns.core1_sleep;
        ns.core1_sleep = 1;
        ns.seth_pc = (old == 2) ? 7 : 6;
        out[n++] = (SchedJobStep){ns, old == 2 ? "core1:MPSleepHP_saw_wake"
                                               : "core1:MPSleepHP_wait"};
      } else {
        SchedJobState ns = *s;
        ns.t1_flags &= ~(1u << TASKf_IDLE);
        ns.seth_pc = 0;
        out[n++] = (SchedJobStep){ns, "core1:skip_sleep_not_awaiting"};
      }
      break;
    }
    case 6: { /* futex_wait(1): wake on state != 1 or woken; or timeout after all jobs posted */
      if (s->core1_sleep != 1 || s->core1_woken) {
        SchedJobState ns = *s;
        ns.core1_woken = 0;
        ns.seth_pc = 7;
        out[n++] = (SchedJobStep){ns, "core1:futex_woke"};
      } else if (s->jobs_posted == MAX_MODEL_JOBS && s->post_pc == 11 &&
                 s->jobs_waiting == 0) {
        SchedJobState ns = *s;
        ns.seth_pc = 7;
        out[n++] = (SchedJobStep){ns, "core1:futex_timeout_quiescent"};
      }
      break;
    }
    case 7: { /* Reset wake_futex = 0, Yield, clear TASKf_IDLE */
      SchedJobState ns = *s;
      ns.core1_sleep = 0;
      ns.t1_flags &= ~(1u << TASKf_IDLE);
      ns.seth_pc = 0;
      out[n++] = (SchedJobStep){ns, "core1:wake_loop_restart"};
      break;
    }
    default:
      break;
  }

  return n;
}

static bool sched_job_goal(const SchedJobState *s) {
  return s->post_pc == 11 && s->seth_pc == 8 && s->jobs_done == MAX_MODEL_JOBS;
}

static bool run_sched_jobs_model(bool buggy_breaklock, bool expect_pass) {
  StateGraph g;
  graph_init(&g, sizeof(SchedJobState));

  SchedJobState init = {0};
  uint32_t root = 0;
  graph_intern(&g, &init, -1, "<init>", &root);

  uint32_t *stack = malloc(SIM_MAX_STATES * sizeof(uint32_t));
  size_t sp = 0;
  stack[sp++] = root;

  bool found_bug = false;
  uint32_t transitions = 0;

  while (sp > 0) {
    uint32_t u = stack[--sp];
    SchedJobState cur;
    memcpy(&cur, g.states + (size_t)u * sizeof(SchedJobState), sizeof cur);

    /* Safety invariant: NoOrphanedBreakLock */
    if ((!cur.t0_in_break_cs && (cur.t0_flags & (1u << TASKf_BREAK_LOCKED))) ||
        (!cur.t1_in_break_cs && (cur.t1_flags & (1u << TASKf_BREAK_LOCKED)))) {
      if (expect_pass) {
        fprintf(stderr, "FAIL [sched_jobs]: NoOrphanedBreakLock violated at "
                        "state %u (t0_cs=%u t0_flags=0x%x t1_cs=%u "
                        "t1_flags=0x%x)\n",
                u, cur.t0_in_break_cs, cur.t0_flags, cur.t1_in_break_cs,
                cur.t1_flags);
        graph_print_trace(&g, u);
      }
      found_bug = true;
      break;
    }

    SchedJobStep steps[10];
    size_t n = sched_job_next(&cur, buggy_breaklock, steps);
    if (n == 0 && !sched_job_goal(&cur)) {
      if (expect_pass) {
        fprintf(stderr, "FAIL [sched_jobs]: deadlock before completion at "
                        "state %u (post_pc=%u seth_pc=%u jobs_done=%u "
                        "waiting=%u sleep=%d)\n",
                u, cur.post_pc, cur.seth_pc, cur.jobs_done, cur.jobs_waiting,
                cur.core1_sleep);
        graph_print_trace(&g, u);
      }
      found_bug = true;
      break;
    }

    for (size_t i = 0; i < n; i++) {
      transitions++;
      uint32_t v = 0;
      bool is_new = graph_intern(&g, &steps[i].st, (int32_t)u, steps[i].act, &v);
      graph_add_rev_edge(&g, u, v);
      if (is_new)
        stack[sp++] = v;
    }
  }

  /* Reverse-reachability progress check: AG EF goal */
  if (!found_bug && expect_pass) {
    uint8_t *can_reach_goal = calloc(g.count, 1);
    uint32_t *bfs = malloc(g.count * sizeof(uint32_t));
    size_t head = 0, tail = 0;
    for (uint32_t i = 0; i < g.count; i++) {
      const SchedJobState *st =
          (const SchedJobState *)(g.states + (size_t)i * sizeof(SchedJobState));
      if (sched_job_goal(st)) {
        can_reach_goal[i] = 1;
        bfs[tail++] = i;
      }
    }
    while (head < tail) {
      uint32_t v = bfs[head++];
      for (uint32_t e = g.rev_head[v]; e != UINT32_MAX; e = g.rev_next[e]) {
        uint32_t u = g.rev_to[e];
        if (!can_reach_goal[u]) {
          can_reach_goal[u] = 1;
          bfs[tail++] = u;
        }
      }
    }
    for (uint32_t i = 0; i < g.count; i++) {
      if (!can_reach_goal[i]) {
        fprintf(stderr, "FAIL [sched_jobs]: progress violation (state %u "
                        "cannot reach goal)\n",
                i);
        graph_print_trace(&g, i);
        found_bug = true;
        break;
      }
    }
    free(can_reach_goal);
    free(bfs);
  }

  printf("  [Model 2: JobQue+CoreAPSethTask+BreakLock (%s)] states=%u "
         "transitions=%u -> %s\n",
         buggy_breaklock ? "negative-control buggy" : "fixed BreakUnlock",
         g.count, transitions,
         expect_pass ? (found_bug ? "FAIL" : "PASS")
                     : (found_bug ? "PASS (bug caught)" : "FAIL (missed bug)"));

  free(stack);
  graph_free(&g);
  return expect_pass ? !found_bug : found_bug;
}

/* =========================================================================
 * Model 3: WASM JSPI per-worker park/wake, cross-core coreWake, WAKE_KILL
 * ========================================================================= */

typedef struct {
  uint32_t flags[4];
  int8_t owner[4];      /* 0..1 */
  int8_t parked_on[4];  /* -1 = not parked, 0/1 = parked in worker's JSPI map */
  uint8_t alive[4];     /* 1 = alive, 0 = TaskEnd finished */
  uint8_t has_end_cb[4];
  uint8_t in_break_cs[4];
  uint8_t cur_task[2];
  uint8_t core_wake[2];
  uint8_t ctrl_alt_x_sent;
  uint8_t ctrl_alt_c_sent;
  uint8_t t2_break_done;
  uint8_t _pad;
} WasmJspiState;
_Static_assert(sizeof(WasmJspiState) == 44, "WasmJspiState must have no padding");

typedef struct {
  WasmJspiState st;
  const char *act;
} WasmJspiStep;

static size_t wasm_jspi_next(const WasmJspiState *s, bool buggy_cross_core,
                             WasmJspiStep out[16]) {
  size_t n = 0;

  /* Core 0 can inject Ctrl-Alt-X on t3 (dying task with end_cb owned by core 1) */
  if (!s->ctrl_alt_x_sent && s->alive[3]) {
    WasmJspiState ns = *s;
    ns.ctrl_alt_x_sent = 1;
    ns.flags[3] |= (1u << TASKf_KILL_TASK) | (1u << TASKf_WASM_WAKE_KILL);
    out[n++] = (WasmJspiStep){ns, "core0:CTRL_ALT_X_t3"};
  }

  /* t2 BreakLock -> optional CTRL_ALT_C -> BreakUnlock */
  if (!s->t2_break_done && s->cur_task[0] == 2 && !s->in_break_cs[2]) {
    WasmJspiState ns = *s;
    ns.in_break_cs[2] = 1;
    ns.flags[2] |= (1u << TASKf_BREAK_LOCKED);
    out[n++] = (WasmJspiStep){ns, "t2:BreakLock"};
  }
  if (!s->ctrl_alt_c_sent && s->in_break_cs[2]) {
    WasmJspiState ns = *s;
    ns.ctrl_alt_c_sent = 1;
    ns.flags[2] |= (1u << TASKf_PENDING_BREAK);
    out[n++] = (WasmJspiStep){ns, "core0:CTRL_ALT_C_pending_t2"};
  }
  if (s->in_break_cs[2]) {
    WasmJspiState ns = *s;
    ns.in_break_cs[2] = 0;
    ns.t2_break_done = 1;
    ns.flags[2] &= ~(1u << TASKf_BREAK_LOCKED);
    if (ns.flags[2] & (1u << TASKf_PENDING_BREAK)) {
      ns.flags[2] &= ~(1u << TASKf_PENDING_BREAK);
      ns.flags[2] |= (1u << TASKf_WASM_WAKE_BREAK);
    }
    out[n++] = (WasmJspiStep){ns, "t2:BreakUnlock"};
  }

  /* Each core runs Yield / TaskContextRestore / cross-core guard / WAKE_KILL */
  for (int c = 0; c < 2; c++) {
    uint8_t self = s->cur_task[c];
    if (self >= 4 || !s->alive[self])
      continue;

    /* If currently executing a non-seth task that has WAKE_KILL, execute
     * TaskEnd on its own resumed JSPI stack and hand CPU to core's seth. */
    uint8_t seth = (c == 0) ? 0 : 1;
    if (self != seth && !s->in_break_cs[self] &&
        (s->flags[self] & (1u << TASKf_WASM_WAKE_KILL))) {
      WasmJspiState ns = *s;
      ns.alive[self] = 0;
      ns.parked_on[self] = -1;
      ns.flags[self] &=
          ~((1u << TASKf_WASM_WAKE_KILL) | (1u << TASKf_WASM_WAKE_BREAK));
      ns.cur_task[c] = seth;
      ns.parked_on[seth] = -1;
      out[n++] = (WasmJspiStep){ns, c == 0 ? "core0:WAKE_KILL_TaskEnd"
                                          : "core1:WAKE_KILL_TaskEnd"};
      continue;
    }

    if (s->in_break_cs[self])
      continue;

    /* Try yielding to another alive task (same-core or cross-core) */
    for (int nxt = 0; nxt < 4; nxt++) {
      if (nxt == self || !s->alive[nxt])
        continue;
      if (s->owner[nxt] != c) {
        /* Cross-core target: Sched/AiwnWasmYield guard */
        WasmJspiState ns = *s;
        if (!buggy_cross_core) {
          if (ns.core_wake[s->owner[nxt]] == 0) {
            ns.core_wake[s->owner[nxt]] = 1;
            out[n++] = (WasmJspiStep){ns, c == 0 ? "core0:cross_core_bump_wake"
                                                : "core1:cross_core_bump_wake"};
          }
        } else {
          /* Buggy path: steals foreign task onto core c's JSPI map! */
          ns.parked_on[self] = (int8_t)c;
          ns.parked_on[nxt] = -1;
          ns.cur_task[c] = (uint8_t)nxt;
          out[n++] = (WasmJspiStep){ns, "BUGGY:steal_cross_core_task"};
        }
      } else {
        /* Same-core switch: deferring cb-bearing dying task if KILL_TASK */
        WasmJspiState ns = *s;
        if ((ns.flags[nxt] & (1u << TASKf_KILL_TASK)) && ns.has_end_cb[nxt])
          ns.flags[nxt] |= (1u << TASKf_WASM_WAKE_KILL);
        ns.parked_on[self] = (int8_t)c;
        ns.parked_on[nxt] = -1;
        ns.cur_task[c] = (uint8_t)nxt;
        out[n++] = (WasmJspiStep){ns, c == 0 ? "core0:jspi_switch"
                                            : "core1:jspi_switch"};
      }
    }

    /* Core wake pump drains pending cross-core wake notice */
    if (s->core_wake[c] > 0) {
      WasmJspiState ns = *s;
      ns.core_wake[c] = 0;
      out[n++] = (WasmJspiStep){ns, c == 0 ? "core0:drain_coreWake"
                                          : "core1:drain_coreWake"};
    }
  }

  return n;
}

static bool wasm_jspi_goal(const WasmJspiState *s) {
  return s->ctrl_alt_x_sent && !s->alive[3] && s->parked_on[3] == -1 &&
         s->t2_break_done && !s->in_break_cs[2] &&
         !(s->flags[2] & (1u << TASKf_BREAK_LOCKED)) && s->core_wake[0] == 0 &&
         s->core_wake[1] == 0;
}

static bool run_wasm_jspi_model(bool buggy_cross_core, bool expect_pass) {
  StateGraph g;
  graph_init(&g, sizeof(WasmJspiState));

  WasmJspiState init = {
      .owner = {0, 1, 0, 1},
      .parked_on = {-1, -1, 0, 1},
      .alive = {1, 1, 1, 1},
      .has_end_cb = {0, 0, 0, 1},
      .cur_task = {0, 1},
  };
  uint32_t root = 0;
  graph_intern(&g, &init, -1, "<init>", &root);

  uint32_t *stack = malloc(SIM_MAX_STATES * sizeof(uint32_t));
  size_t sp = 0;
  stack[sp++] = root;

  bool found_bug = false;
  uint32_t transitions = 0;

  while (sp > 0) {
    uint32_t u = stack[--sp];
    WasmJspiState cur;
    memcpy(&cur, g.states + (size_t)u * sizeof(WasmJspiState), sizeof cur);

    /* Invariant 1: SingleWorkerOwnership */
    for (int t = 0; t < 4; t++) {
      if (cur.parked_on[t] != -1 && cur.parked_on[t] != cur.owner[t]) {
        if (expect_pass) {
          fprintf(stderr, "FAIL [wasm_jspi]: SingleWorkerOwnership violated "
                          "(task=%d parked_on=%d owner=%d)\n",
                  t, cur.parked_on[t], cur.owner[t]);
          graph_print_trace(&g, u);
        }
        found_bug = true;
        break;
      }
    }
    if (found_bug)
      break;
    for (int c = 0; c < 2; c++) {
      uint8_t t = cur.cur_task[c];
      if (cur.owner[t] != c) {
        if (expect_pass) {
          fprintf(stderr, "FAIL [wasm_jspi]: core %d running foreign task %u "
                          "(owner=%d)\n",
                  c, t, cur.owner[t]);
          graph_print_trace(&g, u);
        }
        found_bug = true;
        break;
      }
    }
    if (found_bug)
      break;

    /* Invariant 2: NoParkedDeadTask */
    for (int t = 0; t < 4; t++) {
      if (!cur.alive[t] &&
          (cur.parked_on[t] != -1 || cur.cur_task[0] == t ||
           cur.cur_task[1] == t)) {
        if (expect_pass) {
          fprintf(stderr, "FAIL [wasm_jspi]: NoParkedDeadTask violated "
                          "(task=%d parked_on=%d)\n",
                  t, cur.parked_on[t]);
          graph_print_trace(&g, u);
        }
        found_bug = true;
        break;
      }
    }
    if (found_bug)
      break;

    /* Invariant 3: NoOrphanedBreakLock */
    for (int t = 0; t < 4; t++) {
      if (!cur.in_break_cs[t] && (cur.flags[t] & (1u << TASKf_BREAK_LOCKED))) {
        if (expect_pass) {
          fprintf(stderr, "FAIL [wasm_jspi]: NoOrphanedBreakLock violated "
                          "(task=%d)\n",
                  t);
          graph_print_trace(&g, u);
        }
        found_bug = true;
        break;
      }
    }
    if (found_bug)
      break;

    WasmJspiStep steps[16];
    size_t n = wasm_jspi_next(&cur, buggy_cross_core, steps);
    for (size_t i = 0; i < n; i++) {
      transitions++;
      uint32_t v = 0;
      bool is_new = graph_intern(&g, &steps[i].st, (int32_t)u, steps[i].act, &v);
      graph_add_rev_edge(&g, u, v);
      if (is_new)
        stack[sp++] = v;
    }
  }

  /* Invariant 4: Progress check (AG EF goal) */
  if (!found_bug && expect_pass) {
    uint8_t *can_reach_goal = calloc(g.count, 1);
    uint32_t *bfs = malloc(g.count * sizeof(uint32_t));
    size_t head = 0, tail = 0;
    for (uint32_t i = 0; i < g.count; i++) {
      const WasmJspiState *st =
          (const WasmJspiState *)(g.states + (size_t)i * sizeof(WasmJspiState));
      if (wasm_jspi_goal(st)) {
        can_reach_goal[i] = 1;
        bfs[tail++] = i;
      }
    }
    while (head < tail) {
      uint32_t v = bfs[head++];
      for (uint32_t e = g.rev_head[v]; e != UINT32_MAX; e = g.rev_next[e]) {
        uint32_t u = g.rev_to[e];
        if (!can_reach_goal[u]) {
          can_reach_goal[u] = 1;
          bfs[tail++] = u;
        }
      }
    }
    for (uint32_t i = 0; i < g.count; i++) {
      if (!can_reach_goal[i]) {
        fprintf(stderr, "FAIL [wasm_jspi]: progress violation (state %u "
                        "cannot reach clean termination)\n",
                i);
        graph_print_trace(&g, i);
        found_bug = true;
        break;
      }
    }
    free(can_reach_goal);
    free(bfs);
  }

  printf("  [Model 3: WASM JSPI ownership+WAKE_KILL (%s)] states=%u "
         "transitions=%u -> %s\n",
         buggy_cross_core ? "negative-control buggy" : "fixed guard", g.count,
         transitions,
         expect_pass ? (found_bug ? "FAIL" : "PASS")
                     : (found_bug ? "PASS (bug caught)" : "FAIL (missed bug)"));

  free(stack);
  graph_free(&g);
  return expect_pass ? !found_bug : found_bug;
}

int main(void) {
  printf("=== Aiwnios Deterministic Schedule Explorer (sched_sim) ===\n");
  bool ok = true;
  ok &= run_futex_model(false, true);
  ok &= run_futex_model(true, false);
  ok &= run_sched_jobs_model(false, true);
  ok &= run_sched_jobs_model(true, false);
  ok &= run_wasm_jspi_model(false, true);
  ok &= run_wasm_jspi_model(true, false);

  if (!ok) {
    fprintf(stderr, "sched_sim: one or more model checks failed\n");
    return 1;
  }
  printf("ALL 6 model-checking runs (3 positive + 3 negative controls) PASSED.\n");
  return 0;
}
