--------------------------- MODULE AiwnSchedWasm ---------------------------
(*
 * Formal TLA+ model of the Aiwnios multicore scheduler, 3-state futex
 * sleep/wake protocol, BreakLock/BreakUnlock discipline, and WASM JSPI
 * per-worker task ownership + cross-core wake handoff.
 *
 * State-bit constants below are cross-checked against Src/KernelA.HH and
 * Src/Sched.HC by specs/check_constants.py.
 *)
EXTENDS Integers, FiniteSets

CONSTANTS MaxJobs, t0, t1, t2, t3

\* Bit indices matching Src/KernelA.HH and Src/Sched.HC
CTRL_ALT_C              == 1
CTRL_ALT_X              == 2

JOBf_DONE               == 5
JOBf_DISPATCHED         == 6
JOBf_FREE_ON_COMPLETE   == 7
JOBCf_LOCKED            == 0

TASKf_TASK_LOCK         == 0
TASKf_KILL_TASK         == 1
TASKf_SUSPENDED         == 2
TASKf_IDLE              == 3
TASKf_AWAITING_MSG      == 9
TASKf_BREAK_LOCKED      == 10
TASKf_PENDING_BREAK     == 11
TASKf_WASM_WAKE_BREAK   == 15
TASKf_WASM_WAKE_KILL    == 16

Cores == {0, 1}
Tasks == {t0, t1, t2, t3}
NONE  == "NONE"

\* t0 = core 0 Seth/Adam, t1 = core 1 Seth, t2 = core 0 user task,
\* t3 = core 1 worker task carrying a task_end_cb.
SethTask(c)    == IF c = 0 THEN t0 ELSE t1
InitialCore(t) == IF t \in {t0, t2} THEN 0 ELSE 1
HasEndCb(t)    == (t = t3)

VARIABLES
  curTask,        \* [Cores -> Tasks \cup {NONE}]
  taskAlive,      \* [Tasks -> BOOLEAN]
  taskOwner,      \* [Tasks -> Cores \cup {-1}]
  taskFlags,      \* [Tasks -> SUBSET Nat]
  parkedOn,       \* [Tasks -> Cores \cup {-1}]
  started,        \* [Tasks -> BOOLEAN]
  inBreakCS,      \* [Tasks -> BOOLEAN]
  coreSleep,      \* [Cores -> 0..2] (0=idle, 1=waiting, 2=pending wake)
  coreWait,       \* [Cores -> BOOLEAN]
  coreWake,       \* [Cores -> Nat]
  jobsWaiting,    \* 0..MaxJobs
  jobsPosted,     \* 0..MaxJobs
  jobsDone,       \* 0..MaxJobs
  jobCtrlLocked,  \* BOOLEAN
  sethPc,         \* Core 1 CoreAPSethTask step
  postPc,         \* Core 0 JobQue step
  ctrlAltKillSent \* BOOLEAN

vars == <<curTask, taskAlive, taskOwner, taskFlags, parkedOn, started,
          inBreakCS, coreSleep, coreWait, coreWake, jobsWaiting, jobsPosted,
          jobsDone, jobCtrlLocked, sethPc, postPc, ctrlAltKillSent>>

Init ==
  /\ curTask = [c \in Cores |-> SethTask(c)]
  /\ taskAlive = [t \in Tasks |-> TRUE]
  /\ taskOwner = [t \in Tasks |-> InitialCore(t)]
  /\ taskFlags = [t \in Tasks |-> {}]
  /\ parkedOn = [t \in Tasks |->
       IF t \in {t0, t1} THEN -1 ELSE InitialCore(t)]
  /\ started = [t \in Tasks |-> t \in {t0, t1}]
  /\ inBreakCS = [t \in Tasks |-> FALSE]
  /\ coreSleep = [c \in Cores |-> 0]
  /\ coreWait = [c \in Cores |-> FALSE]
  /\ coreWake = [c \in Cores |-> 0]
  /\ jobsWaiting = 0
  /\ jobsPosted = 0
  /\ jobsDone = 0
  /\ jobCtrlLocked = FALSE
  /\ sethPc = "RUN_JOBS"
  /\ postPc = "IDLE"
  /\ ctrlAltKillSent = FALSE

TypeOK ==
  /\ curTask \in [Cores -> Tasks \cup {NONE}]
  /\ taskAlive \in [Tasks -> BOOLEAN]
  /\ taskOwner \in [Tasks -> Cores \cup {-1}]
  /\ taskFlags \in [Tasks -> SUBSET {
       TASKf_TASK_LOCK, TASKf_KILL_TASK, TASKf_SUSPENDED, TASKf_IDLE,
       TASKf_AWAITING_MSG, TASKf_BREAK_LOCKED, TASKf_PENDING_BREAK,
       TASKf_WASM_WAKE_BREAK, TASKf_WASM_WAKE_KILL}]
  /\ parkedOn \in [Tasks -> Cores \cup {-1}]
  /\ started \in [Tasks -> BOOLEAN]
  /\ inBreakCS \in [Tasks -> BOOLEAN]
  /\ coreSleep \in [Cores -> 0..2]
  /\ coreWait \in [Cores -> BOOLEAN]
  /\ coreWake \in [Cores -> 0..1]
  /\ jobsWaiting \in 0..MaxJobs
  /\ jobsPosted \in 0..MaxJobs
  /\ jobsDone \in 0..MaxJobs
  /\ jobCtrlLocked \in BOOLEAN
  /\ sethPc \in {"RUN_JOBS", "LOCKED_CHECK", "SLEEP_PREP", "SLEEP_WAIT", "YIELD"}
  /\ postPc \in {"IDLE", "AWAKE_PRE", "LOCK_WAIT", "CLR_AWAIT", "AWAKE_IN_LOCK", "ENQUEUE"}
  /\ ctrlAltKillSent \in BOOLEAN

-----------------------------------------------------------------------------
(* BreakLock / BreakUnlock critical section (TaskWait / TaskQueInsChild). *)
EnterBreakLock(t) ==
  /\ taskAlive[t]
  /\ curTask[taskOwner[t]] = t
  /\ ~inBreakCS[t]
  /\ TASKf_BREAK_LOCKED \notin taskFlags[t]
  /\ inBreakCS' = [inBreakCS EXCEPT ![t] = TRUE]
  /\ taskFlags' = [taskFlags EXCEPT ![t] = @ \cup {TASKf_BREAK_LOCKED}]
  /\ UNCHANGED <<curTask, taskAlive, taskOwner, parkedOn, started, coreSleep,
               coreWait, coreWake, jobsWaiting, jobsPosted, jobsDone,
               jobCtrlLocked, sethPc, postPc, ctrlAltKillSent>>

InjectPendingBreak(t) ==
  /\ taskAlive[t]
  /\ TASKf_BREAK_LOCKED \in taskFlags[t]
  /\ taskFlags' = [taskFlags EXCEPT ![t] = @ \cup {TASKf_PENDING_BREAK}]
  /\ UNCHANGED <<curTask, taskAlive, taskOwner, parkedOn, started, inBreakCS,
               coreSleep, coreWait, coreWake, jobsWaiting, jobsPosted,
               jobsDone, jobCtrlLocked, sethPc, postPc, ctrlAltKillSent>>

ExitBreakUnlock(t) ==
  /\ curTask[taskOwner[t]] = t
  /\ inBreakCS[t]
  /\ inBreakCS' = [inBreakCS EXCEPT ![t] = FALSE]
  /\ taskFlags' = [taskFlags EXCEPT ![t] =
       IF TASKf_PENDING_BREAK \in @
         THEN (@ \ {TASKf_BREAK_LOCKED, TASKf_PENDING_BREAK})
              \cup {TASKf_WASM_WAKE_BREAK}
         ELSE @ \ {TASKf_BREAK_LOCKED}]
  /\ UNCHANGED <<curTask, taskAlive, taskOwner, parkedOn, started, coreSleep,
               coreWait, coreWake, jobsWaiting, jobsPosted, jobsDone,
               jobCtrlLocked, sethPc, postPc, ctrlAltKillSent>>

-----------------------------------------------------------------------------
(* Core 0 JobQue posting to Core 1 using 3-state MPAwake. *)
JobQueStart ==
  /\ postPc = "IDLE"
  /\ jobsPosted < MaxJobs
  /\ postPc' = "AWAKE_PRE"
  /\ UNCHANGED <<curTask, taskAlive, taskOwner, taskFlags, parkedOn, started,
               inBreakCS, coreSleep, coreWait, coreWake, jobsWaiting,
               jobsPosted, jobsDone, jobCtrlLocked, sethPc, ctrlAltKillSent>>

JobQueAwakePre ==
  /\ postPc = "AWAKE_PRE"
  /\ coreSleep' = [coreSleep EXCEPT ![1] = 2]
  /\ postPc' = "LOCK_WAIT"
  /\ UNCHANGED <<curTask, taskAlive, taskOwner, taskFlags, parkedOn, started,
               inBreakCS, coreWait, coreWake, jobsWaiting, jobsPosted,
               jobsDone, jobCtrlLocked, sethPc, ctrlAltKillSent>>

JobQueLock ==
  /\ postPc = "LOCK_WAIT"
  /\ ~jobCtrlLocked
  /\ jobCtrlLocked' = TRUE
  /\ postPc' = "CLR_AWAIT"
  /\ UNCHANGED <<curTask, taskAlive, taskOwner, taskFlags, parkedOn, started,
               inBreakCS, coreSleep, coreWait, coreWake, jobsWaiting,
               jobsPosted, jobsDone, sethPc, ctrlAltKillSent>>

JobQueClearAwait ==
  /\ postPc = "CLR_AWAIT"
  /\ taskFlags' = [taskFlags EXCEPT ![t1] =
       IF jobsWaiting = 0 THEN @ \ {TASKf_AWAITING_MSG} ELSE @]
  /\ postPc' = "AWAKE_IN_LOCK"
  /\ UNCHANGED <<curTask, taskAlive, taskOwner, parkedOn, started, inBreakCS,
               coreSleep, coreWait, coreWake, jobsWaiting, jobsPosted,
               jobsDone, jobCtrlLocked, sethPc, ctrlAltKillSent>>

JobQueAwakeInLock ==
  /\ postPc = "AWAKE_IN_LOCK"
  /\ coreSleep' = [coreSleep EXCEPT ![1] = 2]
  /\ postPc' = "ENQUEUE"
  /\ UNCHANGED <<curTask, taskAlive, taskOwner, taskFlags, parkedOn, started,
               inBreakCS, coreWait, coreWake, jobsWaiting, jobsPosted,
               jobsDone, jobCtrlLocked, sethPc, ctrlAltKillSent>>

JobQueEnqueueUnlock ==
  /\ postPc = "ENQUEUE"
  /\ jobsWaiting' = jobsWaiting + 1
  /\ jobsPosted' = jobsPosted + 1
  /\ jobCtrlLocked' = FALSE
  /\ postPc' = "IDLE"
  /\ UNCHANGED <<curTask, taskAlive, taskOwner, taskFlags, parkedOn, started,
               inBreakCS, coreSleep, coreWait, coreWake, jobsDone, sethPc,
               ctrlAltKillSent>>

-----------------------------------------------------------------------------
(* Core 1 CoreAPSethTask loop + 3-state MPSleepHP. *)
SethRunJob ==
  /\ sethPc = "RUN_JOBS"
  /\ curTask[1] = t1
  /\ ~jobCtrlLocked
  /\ IF jobsWaiting > 0
       THEN /\ jobsWaiting' = jobsWaiting - 1
            /\ jobsDone' = jobsDone + 1
            /\ sethPc' = "RUN_JOBS"
            /\ UNCHANGED <<jobCtrlLocked, taskFlags>>
       ELSE /\ jobCtrlLocked' = TRUE
            /\ taskFlags' = [taskFlags EXCEPT ![t1] =
                 @ \cup {TASKf_AWAITING_MSG, TASKf_IDLE}]
            /\ sethPc' = "LOCKED_CHECK"
            /\ UNCHANGED <<jobsWaiting, jobsDone>>
  /\ UNCHANGED <<curTask, taskAlive, taskOwner, parkedOn, started, inBreakCS,
               coreSleep, coreWait, coreWake, jobsPosted, postPc,
               ctrlAltKillSent>>

SethUnlockBeforeSleep ==
  /\ sethPc = "LOCKED_CHECK"
  /\ jobCtrlLocked' = FALSE
  /\ sethPc' = "SLEEP_PREP"
  /\ UNCHANGED <<curTask, taskAlive, taskOwner, taskFlags, parkedOn, started,
               inBreakCS, coreSleep, coreWait, coreWake, jobsWaiting,
               jobsPosted, jobsDone, postPc, ctrlAltKillSent>>

\* MPSleepHP atomic exchange to 1: if old state was 2, skip futex wait.
SethSleepPrep ==
  /\ sethPc = "SLEEP_PREP"
  /\ IF coreSleep[1] = 2
       THEN /\ coreSleep' = [coreSleep EXCEPT ![1] = 0]
            /\ coreWait' = [coreWait EXCEPT ![1] = FALSE]
            /\ sethPc' = "YIELD"
       ELSE /\ coreSleep' = [coreSleep EXCEPT ![1] = 1]
            /\ coreWait' = [coreWait EXCEPT ![1] = TRUE]
            /\ sethPc' = "SLEEP_WAIT"
  /\ UNCHANGED <<curTask, taskAlive, taskOwner, taskFlags, parkedOn, started,
               inBreakCS, coreWake, jobsWaiting, jobsPosted, jobsDone,
               jobCtrlLocked, postPc, ctrlAltKillSent>>

\* Wake from futex wait once state != 1 (pending wake) or no more jobs will ever arrive.
SethSleepWake ==
  /\ sethPc = "SLEEP_WAIT"
  /\ (coreSleep[1] = 2 \/ (jobsPosted = MaxJobs /\ jobsWaiting = 0))
  /\ coreSleep' = [coreSleep EXCEPT ![1] = 0]
  /\ coreWait' = [coreWait EXCEPT ![1] = FALSE]
  /\ sethPc' = "YIELD"
  /\ UNCHANGED <<curTask, taskAlive, taskOwner, taskFlags, parkedOn, started,
               inBreakCS, coreWake, jobsWaiting, jobsPosted, jobsDone,
               jobCtrlLocked, postPc, ctrlAltKillSent>>

SethFinishYield ==
  /\ sethPc = "YIELD"
  /\ taskFlags' = [taskFlags EXCEPT ![t1] = @ \ {TASKf_IDLE}]
  /\ sethPc' = "RUN_JOBS"
  /\ UNCHANGED <<curTask, taskAlive, taskOwner, parkedOn, started, inBreakCS,
               coreSleep, coreWait, coreWake, jobsWaiting, jobsPosted,
               jobsDone, jobCtrlLocked, postPc, ctrlAltKillSent>>

-----------------------------------------------------------------------------
(* WASM JSPI Yield / Cross-Core Guard / WAKE_KILL Delivery. *)

\* Core 0 requests kill of t3 (which belongs to core 1 and has task_end_cb).
KillWorkerTask ==
  /\ ~ctrlAltKillSent
  /\ taskAlive[t3]
  /\ ctrlAltKillSent' = TRUE
  /\ taskFlags' = [taskFlags EXCEPT ![t3] =
       @ \cup {TASKf_KILL_TASK, TASKf_WASM_WAKE_KILL}]
  /\ UNCHANGED <<curTask, taskAlive, taskOwner, parkedOn, started, inBreakCS,
               coreSleep, coreWait, coreWake, jobsWaiting, jobsPosted,
               jobsDone, jobCtrlLocked, sethPc, postPc>>

\* Cross-core yield attempt: core c tries to yield to task t owned by another core.
\* AiwnWasmYield bumps coreWake[owner] and keeps running on core c.
CrossCoreYield(c, nxt) ==
  /\ curTask[c] # NONE
  /\ taskAlive[nxt]
  /\ taskOwner[nxt] # c
  /\ coreWake' = [coreWake EXCEPT ![taskOwner[nxt]] = 1]
  /\ UNCHANGED <<curTask, taskAlive, taskOwner, taskFlags, parkedOn, started,
               inBreakCS, coreSleep, coreWait, jobsWaiting, jobsPosted,
               jobsDone, jobCtrlLocked, sethPc, postPc, ctrlAltKillSent>>

\* Same-core JSPI switch: park self on core c, start or wake nxt on core c.
SameCoreSwitch(c, nxt) ==
  /\ curTask[c] # NONE
  /\ curTask[c] # nxt
  /\ ~inBreakCS[curTask[c]]
  /\ taskAlive[nxt]
  /\ taskOwner[nxt] = c
  /\ LET self == curTask[c]
     IN /\ parkedOn' = [parkedOn EXCEPT ![self] = c, ![nxt] = -1]
        /\ started' = [started EXCEPT ![nxt] = TRUE]
        /\ curTask' = [curTask EXCEPT ![c] = nxt]
  /\ UNCHANGED <<taskAlive, taskOwner, taskFlags, inBreakCS, coreSleep,
               coreWait, coreWake, jobsWaiting, jobsPosted, jobsDone,
               jobCtrlLocked, sethPc, postPc, ctrlAltKillSent>>

\* Dying task with WAKE_KILL executes TaskEnd on its own resumed stack and
\* hands CPU back to its core's Seth task without parking under a dead key.
SelfTaskEndOnResumedStack(c) ==
  /\ curTask[c] # NONE
  /\ curTask[c] # SethTask(c)
  /\ ~inBreakCS[curTask[c]]
  /\ TASKf_WASM_WAKE_KILL \in taskFlags[curTask[c]]
  /\ LET self == curTask[c]
         seth == SethTask(c)
     IN /\ taskAlive' = [taskAlive EXCEPT ![self] = FALSE]
        /\ parkedOn' = [parkedOn EXCEPT ![self] = -1, ![seth] = -1]
        /\ taskFlags' = [taskFlags EXCEPT ![self] =
             @ \ {TASKf_WASM_WAKE_KILL, TASKf_WASM_WAKE_BREAK}]
        /\ curTask' = [curTask EXCEPT ![c] = seth]
        /\ started' = [started EXCEPT ![seth] = TRUE]
  /\ UNCHANGED <<taskOwner, inBreakCS, coreSleep, coreWait, coreWake,
               jobsWaiting, jobsPosted, jobsDone, jobCtrlLocked, sethPc,
               postPc, ctrlAltKillSent>>

\* Worker tick consumes cross-core coreWake notice.
DrainCoreWake(c) ==
  /\ coreWake[c] > 0
  /\ coreWake' = [coreWake EXCEPT ![c] = 0]
  /\ UNCHANGED <<curTask, taskAlive, taskOwner, taskFlags, parkedOn, started,
               inBreakCS, coreSleep, coreWait, jobsWaiting, jobsPosted,
               jobsDone, jobCtrlLocked, sethPc, postPc, ctrlAltKillSent>>

Next ==
  \/ JobQueStart
  \/ JobQueAwakePre
  \/ JobQueLock
  \/ JobQueClearAwait
  \/ JobQueAwakeInLock
  \/ JobQueEnqueueUnlock
  \/ SethRunJob
  \/ SethUnlockBeforeSleep
  \/ SethSleepPrep
  \/ SethSleepWake
  \/ SethFinishYield
  \/ KillWorkerTask
  \/ \E t \in Tasks : EnterBreakLock(t) \/ InjectPendingBreak(t) \/ ExitBreakUnlock(t)
  \/ \E c \in Cores, nxt \in Tasks :
       CrossCoreYield(c, nxt) \/ SameCoreSwitch(c, nxt)
  \/ \E c \in Cores : SelfTaskEndOnResumedStack(c) \/ DrainCoreWake(c)

Spec ==
  /\ Init
  /\ [][Next]_vars
  /\ WF_vars(JobQueStart)
  /\ WF_vars(JobQueAwakePre)
  /\ WF_vars(JobQueLock)
  /\ WF_vars(JobQueClearAwait)
  /\ WF_vars(JobQueAwakeInLock)
  /\ WF_vars(JobQueEnqueueUnlock)
  /\ SF_vars(SethRunJob)
  /\ WF_vars(SethUnlockBeforeSleep)
  /\ WF_vars(SethSleepPrep)
  /\ WF_vars(SethSleepWake)
  /\ WF_vars(SethFinishYield)
  /\ \A t \in Tasks : WF_vars(ExitBreakUnlock(t))
  /\ SF_vars(SameCoreSwitch(1, t1))

-----------------------------------------------------------------------------
(* Safety and liveness invariants *)

SingleWorkerOwnership ==
  \A t \in Tasks :
    parkedOn[t] # -1 => parkedOn[t] = taskOwner[t]

NoParkedDeadTask ==
  \A t \in Tasks :
    (~taskAlive[t]) =>
      (parkedOn[t] = -1 /\ \A c \in Cores : curTask[c] # t)

NoOrphanedBreakLock ==
  \A t \in Tasks :
    (~inBreakCS[t]) => (TASKf_BREAK_LOCKED \notin taskFlags[t])

NoLostFutexWakeup ==
  (coreWait[1] /\ jobsWaiting > 0) =>
    (coreSleep[1] = 2)

AllJobsProgress ==
  <>(jobsDone = MaxJobs)

=============================================================================
