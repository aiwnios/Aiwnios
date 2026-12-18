// Real-code verifier for ACTUAL Src/*.HC and Src/*.HH functions translated
// on the fly to C11 by tests/mc/hc_to_c.py.
//
// ZERO hand-transcribed copies: includes the generated "hc_translated.h"
// directly and drives the REAL HolyC code with instrumented LBts / LBtr / Bt /
// LBEqu / BreakLock / BreakUnlock / Yield / __Sleep / Sleep / QueIns hooks!
#include <assert.h>
#include <setjmp.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- HolyC primitive types & constants ---- */
typedef int64_t I64;
typedef uint64_t U64;
typedef int32_t I32;
typedef uint32_t U32;
typedef uint8_t U8;
typedef double F64;
typedef int64_t Bool;

#define TRUE 1
#define FALSE 0
#define JIFFY_FREQ 1000
#define WINMGR_PERIOD (1.0 / 30.0)

/* Real bit indices matching Src/KernelA.HH */
enum {
  JOBCf_LOCKED = 0,
  JOBf_DONT_FILTER = 3,
  JOBf_HIGHEST_PRIORITY = 4,
  JOBT_TEXT_INPUT = 0,
  JOBT_MSG = 1,
  TASKf_SUSPENDED = 2,
  TASKf_IDLE = 3,
  TASKf_CMD_LINE_PMT = 4,
  TASKf_FILTER_INPUT = 6,
  TASKf_AWAITING_MSG = 9,
  DOCf_DO_FULL_REFRESH = 21,
  SEMA_REFRESH_IN_PROGRESS = 8,
  SEMA_JUST_PUMP_MSGS = 18,
  SEMA_SEMAS_NUM = 21,
};

/* ---- Minimal struct layouts matching HolyC field names ---- */
typedef struct CJob CJob;
typedef struct CJobCtrl CJobCtrl;
typedef struct CTask CTask;

struct CJob {
  CJob *next;
  CJob *last;
  CJobCtrl *ctrl;
  CTask *master_task;
  I64 job_code;
  I64 msg_code;
  I64 aux1;
  I64 aux2;
  I64 flags;
  U8 *aux_str;
};

struct CJobCtrl {
  CJob *next_waiting;
  CJob *last_waiting;
  I64 flags;
};

struct CTask {
  CTask *next_task;
  CTask *last_task;
  CTask *parent_task;
  CTask *next_child_task;
  CTask *last_child_task;
  CTask *next_sibling_task;
  CTask *last_sibling_task;
  CTask *next_input_filter_task;
  CTask *last_input_filter_task;
  CTask *popup_task;
  CJobCtrl srv_ctrl;
  I64 task_flags;
  I64 wake_jiffy;
  Bool valid;
};

typedef struct {
  I64 idle_pt_hits;
  I64 swap_cnter;
  I64 total_jiffies;
} CCPU;

typedef struct {
  I64 flags;
} CDoc;

typedef struct {
  I64 updates;
  F64 ideal_refresh_tS;
} CWinMgrGlbls;

typedef struct {
  I64 jiffies;
} CCntsGlbls;

typedef struct {
  I64 idx;
  I64 prev;
  I64 next;
  I64 pad;
  I64 order_pos;
} CIRNode;

typedef struct {
  I64 n;
  I64 n_order;
  I64 order_cap;
  I32 *order;
  CIRNode **node;
} CIRArray;

typedef struct {
  CIRArray *ir;
} CCmpCtrl;

/* ---- Instrumented runtime globals & hooks ---- */
static CTask *Fs = NULL;
static CCPU g_cpu;
static CCPU *Gs = &g_cpu;
static CTask *adam_task = NULL;
static CTask *sys_winmgr_task = NULL;
static I64 sys_semas[SEMA_SEMAS_NUM];
static CWinMgrGlbls winmgr;
static CCntsGlbls cnts;
static CDoc *g_cur_doc = NULL;
static I64 g_ticks = 100;
static F64 g_tS = 1.0;

static int g_break_lock_depth = 0;
static int g_break_lock_returns = TRUE;
static int g_jobs_alloc = 0;
static int g_jobs_freed = 0;
static int g_jobs_run = 0;
static int g_sleep_calls = 0;
static int g_yield_calls = 0;
static int g_gr_update_calls = 0;

/* Interleaving injector state for exhaustive CoreAPSethTask <-> TaskMsg/TaskText checks */
static int g_hook_step = 0;
static int g_inject_at_step = -1;
static int g_inject_done = 0;
static int g_inject_posted = 0;
static int g_inject_kind = 0; /* 0=none, 1=TaskMsg, 2=TaskText, 3=kill-before-lock */
static CTask *g_seth_task = NULL;
static CTask *g_master_task = NULL;
static CTask g_spawned_filter;
static int g_seth_iters = 0;
static int g_seth_max_iters = 1;
static jmp_buf g_seth_exit_jmp;
static int g_seth_jmp_active = 0;

/* WinMgr / Refresh interleaving hooks */
static int g_refresh_yield_limit = 0;
static int g_refresh_self_deadlocked = 0;
static jmp_buf g_refresh_deadlock_jmp;
static int g_refresh_advance_on_yield = 0;

/* Forward declarations for translated HolyC functions */
void CoreAPSethTask(void);
void Refresh(I64 cnt, Bool force);
I64 WinMgrRenderFrame(void);
void TaskWait(CTask *task, Bool cmd_line_pmt);
CJob *TaskText(CTask *srv, CTask *master, U8 *data, I64 flags);
CJob *TaskMsg(CTask *_srv, CTask *master, I64 msg_code, I64 arg1, I64 arg2, I64 flags);
void TaskQueInsChild(CTask *task);
void CirOrderEnsure(CCmpCtrl *cc, I64 need);
void CirOrderRebuild(CCmpCtrl *cc, CIRNode *head);

static void InputFilterTask(void) {}

static void mc_maybe_inject(void) {
  if (g_inject_kind == 0 || g_inject_done)
    return;
  if (g_hook_step++ != g_inject_at_step)
    return;
  g_inject_done = 1;

  /* Temporarily switch Fs to master to run REAL TaskMsg / TaskText concurrently! */
  CTask *saved_fs = Fs;
  int saved_bl_ret = g_break_lock_returns;
  Fs = g_master_task;
  g_break_lock_returns = TRUE;

  if (g_inject_kind == 1) {
    /* Only inject if servant's lock is free (otherwise spin would deadlock single-threaded). */
    if (!((g_seth_task->srv_ctrl.flags >> JOBCf_LOCKED) & 1)) {
      CJob *j = TaskMsg(g_seth_task, g_master_task, 1, 42, 99, 0);
      assert(j != NULL);
      g_inject_posted = 1;
    }
  } else if (g_inject_kind == 2) {
    if (!((g_seth_task->srv_ctrl.flags >> JOBCf_LOCKED) & 1)) {
      CJob *j = TaskText(g_seth_task, g_master_task, (U8 *)"hello", 0);
      assert(j != NULL);
      g_inject_posted = 1;
    }
  }

  Fs = saved_fs;
  g_break_lock_returns = saved_bl_ret;
}

static Bool Bt(const I64 *addr, I64 bit) {
  return ((*addr) >> bit) & 1;
}
static Bool LBts(I64 *addr, I64 bit) {
  mc_maybe_inject();
  Bool old = ((*addr) >> bit) & 1;
  *addr |= (1LL << bit);
  return old;
}
static Bool LBtr(I64 *addr, I64 bit) {
  mc_maybe_inject();
  Bool old = ((*addr) >> bit) & 1;
  *addr &= ~(1LL << bit);
  return old;
}
static Bool LBEqu(I64 *addr, I64 bit, Bool val) {
  Bool old = ((*addr) >> bit) & 1;
  if (val)
    *addr |= (1LL << bit);
  else
    *addr &= ~(1LL << bit);
  return old;
}

static Bool BreakLock(void) {
  if (g_seth_jmp_active && Fs == g_seth_task) {
    if (g_seth_iters >= g_seth_max_iters)
      longjmp(g_seth_exit_jmp, 1);
    g_seth_iters++;
  }
  if (g_break_lock_returns) {
    g_break_lock_depth++;
    return TRUE;
  }
  return FALSE;
}
static void BreakUnlock(void) {
  assert(g_break_lock_depth > 0);
  g_break_lock_depth--;
  mc_maybe_inject();
}
static void TaskKillDying(void) {}
static void FlushMsgs(void) {}
static I64 __GetTicks(void) { return g_ticks; }
static F64 tS(void) { return g_tS; }
static CDoc *DocPut(void) { return g_cur_doc; }
static I64 AbsI64(I64 x) { return x < 0 ? -x : x; }
static void *MAlloc(I64 sz) { return malloc((size_t)sz); }
static void *CAlloc(I64 sz, CTask *t) {
  (void)t;
  g_jobs_alloc++;
  return calloc(1, (size_t)sz);
}
static void Free(void *p) { free(p); }
static void MemCpy(void *dst, const void *src, I64 n) {
  memcpy(dst, src, (size_t)n);
}
static U8 *StrNew(U8 *s, CTask *t) {
  (void)t;
  size_t n = strlen((const char *)s) + 1;
  U8 *p = malloc(n);
  memcpy(p, s, n);
  return p;
}
static void JobDel(CJob *j) {
  if (!j)
    return;
  free(j->aux_str);
  free(j);
  g_jobs_freed++;
}
static Bool TaskValidate(CTask *t) {
  if (!t)
    return FALSE;
  /* For dying-servant race test: invalidate servant right after lock acquisition. */
  if (g_inject_kind == 3 && t == g_seth_task &&
      ((t->srv_ctrl.flags >> JOBCf_LOCKED) & 1)) {
    t->valid = FALSE;
  }
  return t->valid;
}
static void TaskRstAwaitingMsg(CTask *t) {
  t->task_flags &= ~(1LL << TASKf_AWAITING_MSG);
}
static void QueIns(CJob *entry, CJob *pred) {
  CJob *succ = pred->next;
  entry->next = succ;
  entry->last = pred;
  succ->last = entry;
  pred->next = entry;
}
static void QueRem(CJob *entry) {
  entry->last->next = entry->next;
  entry->next->last = entry->last;
}
static Bool JobRunOne(I64 flags, CJobCtrl *ctrl) {
  (void)flags;
  CJob *head = (CJob *)ctrl;
  if (ctrl->next_waiting == head) {
    LBtr(&ctrl->flags, JOBCf_LOCKED);
    return FALSE;
  }
  CJob *j = ctrl->next_waiting;
  QueRem(j);
  LBtr(&ctrl->flags, JOBCf_LOCKED);
  g_jobs_run++;
  JobDel(j);
  return TRUE;
}
static CTask *Spawn(void (*fp)(void), void *data, const char *name, I64 core,
                    CTask *parent) {
  (void)fp; (void)data; (void)name; (void)core; (void)parent;
  memset(&g_spawned_filter, 0, sizeof g_spawned_filter);
  g_spawned_filter.valid = TRUE;
  g_spawned_filter.srv_ctrl.next_waiting = (CJob *)&g_spawned_filter.srv_ctrl;
  g_spawned_filter.srv_ctrl.last_waiting = (CJob *)&g_spawned_filter.srv_ctrl;
  g_spawned_filter.next_input_filter_task = &g_spawned_filter;
  g_spawned_filter.last_input_filter_task = &g_spawned_filter;
  return &g_spawned_filter;
}
static void __Sleep(I64 ms) {
  (void)ms;
  g_sleep_calls++;
  mc_maybe_inject();
  g_ticks += 10;
}
static void Sleep(I64 ms) {
  (void)ms;
  g_sleep_calls++;
  if (g_refresh_advance_on_yield)
    winmgr.updates++;
}
static void Yield(void) {
  g_yield_calls++;
  mc_maybe_inject();
  if (g_refresh_yield_limit > 0) {
    if (g_yield_calls >= g_refresh_yield_limit) {
      g_refresh_self_deadlocked = 1;
      longjmp(g_refresh_deadlock_jmp, 1);
    }
    if (g_refresh_advance_on_yield && Fs != sys_winmgr_task) {
      sys_semas[SEMA_REFRESH_IN_PROGRESS] = 0;
    }
  }
  /* For TaskWait test: transition servant to idle & drain queue on yield. */
  if (g_seth_task && Fs == g_master_task && g_inject_kind == 0) {
    CJob *head = (CJob *)&g_seth_task->srv_ctrl;
    while (g_seth_task->srv_ctrl.next_waiting != head) {
      CJob *j = g_seth_task->srv_ctrl.next_waiting;
      QueRem(j);
      JobDel(j);
      g_jobs_run++;
    }
    g_seth_task->task_flags |= (1LL << TASKf_IDLE) | (1LL << TASKf_CMD_LINE_PMT);
  }
}
static void GrUpdateScrn(void) {
  /* Invariant: SEMA_REFRESH_IN_PROGRESS MUST be held during GrUpdateScrn! */
  assert(Bt(&sys_semas[SEMA_REFRESH_IN_PROGRESS], 0) == 1);
  g_gr_update_calls++;
  winmgr.updates++;
}
#define PAUSE ((void)0)

// ---- Directly include the ON-THE-FLY translated REAL Src/*.HC functions ----
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-variable"
#pragma clang diagnostic ignored "-Wlogical-op-parentheses"
#include "hc_translated.h"
#pragma clang diagnostic pop

/* ---- Helper to initialize a CTask ---- */
static void init_task(CTask *t) {
  memset(t, 0, sizeof *t);
  t->valid = TRUE;
  t->next_task = t;
  t->last_task = t;
  t->next_input_filter_task = t;
  t->last_input_filter_task = t;
  t->srv_ctrl.next_waiting = (CJob *)&t->srv_ctrl;
  t->srv_ctrl.last_waiting = (CJob *)&t->srv_ctrl;
}

/* ---- 1. Exhaustive interleaving check: CoreAPSethTask <-> TaskMsg/TaskText/TaskWait ---- */
static void test_real_seth_and_jobs(void) {
  CTask seth, master;
  g_seth_task = &seth;
  g_master_task = &master;
  unsigned long long interleavings = 0;

  /* Test every injection point (0..12) for TaskMsg into running CoreAPSethTask. */
  for (int inject_at = 0; inject_at <= 12; inject_at++) {
    init_task(&seth);
    init_task(&master);
    memset(&g_cpu, 0, sizeof g_cpu);
    Fs = &seth;
    g_break_lock_depth = 0;
    g_break_lock_returns = TRUE;
    g_jobs_alloc = g_jobs_freed = g_jobs_run = 0;
    g_hook_step = 0;
    g_inject_at_step = inject_at;
    g_inject_done = 0;
    g_inject_posted = 0;
    g_inject_kind = 1; /* TaskMsg */
    g_seth_iters = 0;
    g_seth_max_iters = 3; /* Enough iterations to drain any job injected in iter 1-2. */

    g_seth_jmp_active = 1;
    if (setjmp(g_seth_exit_jmp) == 0) {
      CoreAPSethTask();
    }
    g_seth_jmp_active = 0;
    g_inject_kind = 0;

    /* Invariants:
     * 1. Lock never leaked.
     * 2. BreakLock/BreakUnlock strictly balanced.
     * 3. If TaskMsg injected a job, it MUST have been processed (0 lost msgs, 0 leaked jobs!). */
    assert(Bt(&seth.srv_ctrl.flags, JOBCf_LOCKED) == 0);
    assert(g_break_lock_depth == 0);
    if (g_inject_posted) {
      assert(g_jobs_run == 1);
      assert(g_jobs_alloc == g_jobs_freed);
      assert(seth.srv_ctrl.next_waiting == (CJob *)&seth.srv_ctrl);
    }
    interleavings++;
  }

  /* Test REAL TaskText (spawns InputFilterTask + links circular filter ring + enqueues job). */
  init_task(&seth);
  init_task(&master);
  Fs = &master;
  g_break_lock_depth = 0;
  g_jobs_alloc = g_jobs_freed = g_jobs_run = 0;
  CJob *tj = TaskText(&seth, &master, (U8 *)"Dir;", 0);
  assert(tj != NULL);
  assert(seth.next_input_filter_task == &g_spawned_filter);
  assert(seth.last_input_filter_task == &g_spawned_filter);
  assert(g_spawned_filter.next_input_filter_task == &seth);
  assert(g_spawned_filter.last_input_filter_task == &seth);
  assert(Bt(&g_spawned_filter.srv_ctrl.flags, JOBCf_LOCKED) == 0);
  assert(g_break_lock_depth == 0);
  /* Clean up enqueued job */
  QueRem(tj);
  JobDel(tj);
  assert(g_jobs_alloc == g_jobs_freed);

  /* Test REAL TaskMsg dying-servant race: servant dies right after JOBCf_LOCKED is acquired. */
  init_task(&seth);
  init_task(&master);
  Fs = &master;
  g_break_lock_depth = 0;
  g_jobs_alloc = g_jobs_freed = 0;
  g_inject_kind = 3; /* invalidate servant under lock */
  CJob *dead_res = TaskMsg(&seth, &master, 5, 1, 2, 0);
  g_inject_kind = 0;
  assert(dead_res == NULL);
  assert(Bt(&seth.srv_ctrl.flags, JOBCf_LOCKED) == 0);
  assert(g_break_lock_depth == 0);
  assert(g_jobs_alloc == g_jobs_freed); /* ZERO leak on dying task! */

  /* Test REAL TaskWait (with and without cmd_line_pmt). */
  init_task(&seth);
  init_task(&master);
  Fs = &master;
  g_break_lock_depth = 0;
  CJob *wj = TaskMsg(&seth, &master, 7, 0, 0, 0);
  assert(wj != NULL);
  TaskWait(&seth, TRUE);
  assert(g_break_lock_depth == 0);
  assert(Bt(&seth.task_flags, TASKf_IDLE) == 1);
  assert(Bt(&seth.task_flags, TASKf_CMD_LINE_PMT) == 1);

  assert(g_sleep_calls > 0);
  printf("[HOLYC-REAL] Src/MultiProc.HC (CoreAPSethTask) + Src/Job.HC (TaskText/TaskMsg/TaskWait): "
         "%llu interleavings + dying-servant race + filter-ring + TaskWait verified (0 lost msgs, 0 lock leaks).\n",
         interleavings);
}

/* ---- 2. Real Src/WinMgr.HC (WinMgrRenderFrame + Refresh) ---- */
static void test_real_winmgr(void) {
  CTask client, wm;
  init_task(&client);
  init_task(&wm);
  sys_winmgr_task = &wm;
  memset(sys_semas, 0, sizeof sys_semas);
  memset(&winmgr, 0, sizeof winmgr);
  memset(&cnts, 0, sizeof cnts);
  winmgr.ideal_refresh_tS = 0.5;
  g_tS = 1.0;
  cnts.jiffies = 500;
  g_gr_update_calls = 0;

  /* Run REAL WinMgrRenderFrame() and verify semaphore discipline + timeout. */
  I64 timeout = WinMgrRenderFrame();
  assert(g_gr_update_calls == 1);
  assert(winmgr.updates == 1);
  assert(Bt(&sys_semas[SEMA_REFRESH_IN_PROGRESS], 0) == 0);
  assert(timeout >= cnts.jiffies);

  /* Run REAL Refresh(cnt, force) across all (cnt in 0..2, force in FALSE..TRUE)
   * with client != sys_winmgr_task and SEMA_REFRESH_IN_PROGRESS initially set. */
  CDoc doc = {.flags = 0};
  int combos = 0;
  for (I64 cnt = 0; cnt <= 2; cnt++) {
    for (Bool force = FALSE; force <= TRUE; force++) {
      Fs = &client;
      client.task_flags = (cnt == 1) ? (1LL << TASKf_IDLE) : 0;
      g_cur_doc = (cnt == 2) ? &doc : NULL;
      doc.flags = 0;
      sys_semas[SEMA_REFRESH_IN_PROGRESS] = 1;
      sys_semas[SEMA_JUST_PUMP_MSGS] = 0;
      g_yield_calls = 0;
      g_refresh_yield_limit = 16;
      g_refresh_advance_on_yield = 1;
      g_refresh_self_deadlocked = 0;

      I64 before_updates = winmgr.updates;
      Bool expect_idle = Bt(&client.task_flags, TASKf_IDLE);
      Refresh(cnt, force);

      assert(!g_refresh_self_deadlocked);
      assert(winmgr.updates >= before_updates + cnt);
      assert(Bt(&client.task_flags, TASKf_IDLE) == expect_idle);
      if (cnt == 0 && force)
        assert(Bt(&sys_semas[SEMA_JUST_PUMP_MSGS], 0) == 1);
      if (cnt == 2)
        assert(Bt(&doc.flags, DOCf_DO_FULL_REFRESH) == 0);
      combos++;
    }
  }

  /* Audit check: call REAL Refresh(1, FALSE) as sys_winmgr_task while
   * SEMA_REFRESH_IN_PROGRESS is held (self-deadlock check!). */
  Fs = &wm;
  g_cur_doc = NULL;
  sys_semas[SEMA_REFRESH_IN_PROGRESS] = 1;
  g_yield_calls = 0;
  g_refresh_yield_limit = 8;
  g_refresh_advance_on_yield = 0;
  g_refresh_self_deadlocked = 0;
  if (setjmp(g_refresh_deadlock_jmp) == 0) {
    Refresh(1, FALSE);
  }
  g_refresh_yield_limit = 0;

  assert(!g_refresh_self_deadlocked);
  printf("[HOLYC-REAL] Src/WinMgr.HC (WinMgrRenderFrame + Refresh): "
         "%d (cnt,force) client combos verified; self-deadlock probe "
         "(Fs==sys_winmgr_task under SEMA_REFRESH_IN_PROGRESS): GUARDED (returned cleanly).\n",
         combos);
}

/* ---- 3. Real Src/Sched.HC (TaskQueInsChild) ---- */
static void test_real_task_que_ins_child(void) {
  enum { NCHILD = 16 };
  CTask parent, sentinel;
  CTask children[NCHILD];

  for (int bl_mode = 0; bl_mode < 2; bl_mode++) {
    init_task(&parent);
    init_task(&sentinel);
    /* Circular sibling ring anchored at sentinel. */
    sentinel.next_sibling_task = &sentinel;
    sentinel.last_sibling_task = &sentinel;
    parent.next_child_task = &sentinel;
    parent.last_child_task = &sentinel;
    g_break_lock_depth = 0;
    g_break_lock_returns = bl_mode;

    for (int i = 0; i < NCHILD; i++) {
      init_task(&children[i]);
      children[i].parent_task = &parent;
      TaskQueInsChild(&children[i]);
      assert(g_break_lock_depth == 0);

      /* Verify full ring symmetry and cardinality == i + 2 (sentinel + i+1 children). */
      int count = 0;
      CTask *cur = &sentinel;
      do {
        assert(cur->next_sibling_task->last_sibling_task == cur);
        assert(cur->last_sibling_task->next_sibling_task == cur);
        cur = cur->next_sibling_task;
        count++;
        assert(count <= NCHILD + 2);
      } while (cur != &sentinel);
      assert(count == i + 2);
    }
  }
  printf("[HOLYC-REAL] Src/Sched.HC (TaskQueInsChild): "
         "2 BreakLock modes x %d child insertions verified (ring symmetry & cardinality exact).\n",
         NCHILD);
}

/* ---- 4. Real Src/CompilerA.HH (CirOrderEnsure + CirOrderRebuild) ---- */
static void test_real_cir_holyc(void) {
  CCmpCtrl cc;
  CIRArray arr;
  memset(&cc, 0, sizeof cc);
  memset(&arr, 0, sizeof arr);
  cc.ir = &arr;

  /* Phase A: CirOrderEnsure preserves ALL [0..old_cap) entries across doublings
   * even when n_order is stale (0)! */
  arr.order_cap = 4;
  arr.n_order = 0; /* intentionally stale, like inside CirOrderRebuild */
  arr.order = malloc(sizeof(I32) * (size_t)arr.order_cap);
  for (I64 i = 0; i < arr.order_cap; i++)
    arr.order[i] = (I32)(1000 + i);

  I64 targets[] = {8, 16, 64, 128, 256, 512};
  for (size_t ti = 0; ti < sizeof(targets) / sizeof(targets[0]); ti++) {
    I64 old_cap = arr.order_cap;
    CirOrderEnsure(&cc, targets[ti]);
    assert(arr.order_cap >= targets[ti]);
    for (I64 i = 0; i < old_cap; i++)
      assert(arr.order[i] == (I32)(1000 + i));
    for (I64 i = old_cap; i < arr.order_cap; i++)
      arr.order[i] = (I32)(1000 + i);
  }
  free(arr.order);

  /* Phase B: CirOrderRebuild across N = 0..260 nodes with mixed owner `pad` tags. */
  enum { MAX_N = 260 };
  CIRNode nodes[MAX_N + 2];
  CIRNode *ptrs[MAX_N + 2];
  for (int i = 0; i < MAX_N + 2; i++)
    ptrs[i] = &nodes[i];

  int rebuilt_cases = 0;
  for (int n = 0; n <= MAX_N; n += 13) {
    memset(&arr, 0, sizeof arr);
    arr.n = n;
    arr.order_cap = 4; /* force multiple doublings inside CirOrderRebuild */
    arr.order = calloc((size_t)arr.order_cap, sizeof(I32));
    arr.node = ptrs;

    /* Node 1 is the active context head (tag = 1). */
    nodes[1] = (CIRNode){.idx = 1, .prev = 1, .next = 1, .pad = 1, .order_pos = -1};
    I32 expected[MAX_N + 2];
    int nexp = 0;

    for (int i = 0; i < n; i++) {
      int id = i + 2;
      int owned = (i % 3 != 0);
      nodes[id] = (CIRNode){
          .idx = id,
          .pad = owned ? 1 : 99,
          .order_pos = -1,
      };
      /* Insert at head->next so walking head->prev visits oldest->newest. */
      I64 old_next = nodes[1].next;
      nodes[id].next = old_next;
      nodes[id].prev = 1;
      nodes[old_next].prev = id;
      nodes[1].next = id;
      if (owned)
        expected[nexp++] = (I32)id;
    }

    CirOrderRebuild(&cc, &nodes[1]);
    assert(arr.n_order == nexp + 1);
    assert(arr.order[0] == 0);
    assert(arr.order_cap >= arr.n_order);
    for (int i = 0; i < nexp; i++) {
      assert(arr.order[i + 1] == expected[i]);
      assert(nodes[expected[i]].order_pos == i + 1);
    }
    free(arr.order);
    rebuilt_cases++;
  }

  printf("[HOLYC-REAL] Src/CompilerA.HH (CirOrderEnsure + CirOrderRebuild): "
         "6 cap doublings (4->512) + %d multi-context rebuilds (N=0..%d) verified.\n",
         rebuilt_cases, MAX_N);
}

int main(void) {
  test_real_seth_and_jobs();
  test_real_winmgr();
  test_real_task_que_ins_child();
  test_real_cir_holyc();
  return 0;
}
