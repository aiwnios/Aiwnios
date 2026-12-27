---------------------------- MODULE AiwnSrcFull ----------------------------
EXTENDS Integers, Sequences, FiniteSets, TLC, GeneratedBindings

CONSTANTS
    MAX_JOBS,
    MAX_OWNER_SLOTS

CORES == {0, 1}
TASKS == {"WinMgr", "Task0", "Seth1", "Task1"}
NONE == "NONE"

VARIABLES
    pc,               \* [t \in TASKS |-> string]
    taskValid,        \* [t \in TASKS |-> BOOLEAN]
    taskLock,         \* [t \in TASKS |-> BOOLEAN]  (TASKf_TASK_LOCK)
    jobcLocked,       \* [t \in TASKS |-> BOOLEAN]  (JOBCf_LOCKED)
    jobcHolder,       \* [t \in TASKS |-> TASKS \cup {NONE}]
    breakLocked,      \* [t \in TASKS |-> BOOLEAN]  (TASKf_BREAK_LOCKED)
    pendingBreak,     \* [t \in TASKS |-> BOOLEAN]  (TASKf_PENDING_BREAK)
    killFlag,         \* [t \in TASKS |-> BOOLEAN]  (TASKf_KILL_TASK)
    awaitingMsg,      \* [t \in TASKS |-> BOOLEAN]  (TASKf_AWAITING_MSG)
    jobQueue,         \* [t \in TASKS |-> 0..MAX_JOBS]
    semaRefresh,      \* 0 or 1 (SEMA_REFRESH_IN_PROGRESS)
    scrnBusy,         \* BOOLEAN (ScreenUpdateInProgress inside GrUpdateScrn)
    scrnUpdatedTask,  \* TASKS \cup {NONE} (sys_task_being_scrn_updated)
    coreRunning,      \* [c \in CORES |-> TASKS]
    aiwnParked,       \* [c \in CORES |-> SUBSET TASKS]
    aiwnStarted,      \* [c \in CORES |-> SUBSET TASKS]
    taskOwners,       \* [t \in TASKS |-> CORES \cup {NONE}]
    ownersUsed,       \* 0..MAX_OWNER_SLOTS
    coreWake,         \* [c \in CORES |-> Nat]
    coreWakeSeen,     \* [c \in CORES |-> Nat]
    coreNanosleep,    \* [c \in CORES |-> BOOLEAN]
    msgTarget,        \* target of TaskMsg from Task0
    t0HasDrawIt       \* BOOLEAN: Task0 has draw_it calling Refresh()

vars == <<pc, taskValid, taskLock, jobcLocked, jobcHolder, breakLocked,
          pendingBreak, killFlag, awaitingMsg, jobQueue, semaRefresh,
          scrnBusy, scrnUpdatedTask, coreRunning, aiwnParked, aiwnStarted,
          taskOwners, ownersUsed, coreWake, coreWakeSeen, coreNanosleep,
          msgTarget, t0HasDrawIt>>

OwnerOf(t) ==
    IF taskOwners[t] \in CORES THEN taskOwners[t] ELSE 0

(* ========================================================================= *)
(* 1. WinMgr & Refresh() (Src/WinMgr.HC + Src/GrScrn.HC)                     *)
(* ========================================================================= *)

\* WinMgrRenderFrame (WinMgr.HC:233): LBts(&sys_semas[SEMA_REFRESH_IN_PROGRESS], 0)
WmStartRefresh ==
    /\ coreRunning[0] = "WinMgr"
    /\ pc["WinMgr"] = "WM_IDLE"
    /\ semaRefresh' = 1
    /\ pc' = [pc EXCEPT !["WinMgr"] = "WM_SCRN_CHECK"]
    /\ UNCHANGED <<taskValid, taskLock, jobcLocked, jobcHolder, breakLocked,
                 pendingBreak, killFlag, awaitingMsg, jobQueue, scrnBusy,
                 scrnUpdatedTask, coreRunning, aiwnParked, aiwnStarted,
                 taskOwners, ownersUsed, coreWake, coreWakeSeen, coreNanosleep,
                 msgTarget, t0HasDrawIt>>

\* GrUpdateScrn (GrScrn.HC:417): if (ScreenUpdateInProgress) return FALSE;
\* WinMgrRenderFrame (WinMgr.HC:233-235): always LBtr(SEMA_REFRESH_IN_PROGRESS)
WmScrnCheckBusy ==
    /\ coreRunning[0] = "WinMgr"
    /\ pc["WinMgr"] = "WM_SCRN_CHECK"
    /\ scrnBusy
    /\ semaRefresh' = 0
    /\ pc' = [pc EXCEPT !["WinMgr"] = "WM_IDLE"]
    /\ UNCHANGED <<taskValid, taskLock, jobcLocked, jobcHolder, breakLocked,
                 pendingBreak, killFlag, awaitingMsg, jobQueue,
                 scrnBusy, scrnUpdatedTask, coreRunning, aiwnParked, aiwnStarted,
                 taskOwners, ownersUsed, coreWake, coreWakeSeen, coreNanosleep,
                 msgTarget, t0HasDrawIt>>

WmScrnBeginTasks ==
    /\ coreRunning[0] = "WinMgr"
    /\ pc["WinMgr"] = "WM_SCRN_CHECK"
    /\ ~scrnBusy
    /\ IF \E t \in {"Task0", "Task1"} : ~taskLock[t] /\ taskValid[t] THEN
         /\ \E t \in {"Task0", "Task1"} :
              /\ ~taskLock[t]
              /\ taskValid[t]
              /\ scrnUpdatedTask' = t
              /\ pc' = [pc EXCEPT !["WinMgr"] = "WM_IN_DRAW"]
         /\ UNCHANGED semaRefresh
       ELSE
         /\ scrnUpdatedTask' = NONE
         /\ semaRefresh' = 0
         /\ pc' = [pc EXCEPT !["WinMgr"] = "WM_IDLE"]
    /\ UNCHANGED <<taskValid, taskLock, jobcLocked, jobcHolder, breakLocked,
                 pendingBreak, killFlag, awaitingMsg, jobQueue,
                 scrnBusy, coreRunning, aiwnParked, aiwnStarted, taskOwners,
                 ownersUsed, coreWake, coreWakeSeen, coreNanosleep, msgTarget,
                 t0HasDrawIt>>

\* Inside GrUpdateTaskWin(Task0), Task0's draw_it callback may call Refresh();
\* WinMgr.HC:14-15 returns immediately when Fs == sys_winmgr_task (no self-deadlock).
WmDrawCallsRefresh ==
    /\ coreRunning[0] = "WinMgr"
    /\ pc["WinMgr"] = "WM_IN_DRAW"
    /\ scrnUpdatedTask = "Task0"
    /\ t0HasDrawIt
    /\ UNCHANGED <<pc, taskValid, taskLock, jobcLocked, jobcHolder, breakLocked,
                 pendingBreak, killFlag, awaitingMsg, jobQueue, semaRefresh,
                 scrnBusy, scrnUpdatedTask, coreRunning, aiwnParked, aiwnStarted,
                 taskOwners, ownersUsed, coreWake, coreWakeSeen, coreNanosleep,
                 msgTarget, t0HasDrawIt>>

\* Refresh() loop inside WinMgr: while (Bt(&sys_semas[SEMA_REFRESH_IN_PROGRESS], 0)) Yield;
WmWaitRefreshYield ==
    /\ coreRunning[0] = "WinMgr"
    /\ pc["WinMgr"] = "WM_WAIT_REFRESH"
    /\ semaRefresh = 1
    /\ taskValid["Task0"]
    /\ ~killFlag["Task0"]
    /\ coreRunning' = [coreRunning EXCEPT ![0] = "Task0"]
    /\ aiwnParked' = [aiwnParked EXCEPT ![0] = @ \cup {"WinMgr"}]
    /\ aiwnStarted' = [aiwnStarted EXCEPT ![0] = @ \cup {"Task0"}]
    /\ UNCHANGED <<pc, taskValid, taskLock, jobcLocked, jobcHolder, breakLocked,
                 pendingBreak, killFlag, awaitingMsg, jobQueue, semaRefresh,
                 scrnBusy, scrnUpdatedTask, taskOwners, ownersUsed, coreWake,
                 coreWakeSeen, coreNanosleep, msgTarget, t0HasDrawIt>>

WmFinishDraw ==
    /\ coreRunning[0] = "WinMgr"
    /\ pc["WinMgr"] = "WM_IN_DRAW"
    /\ scrnUpdatedTask' = NONE
    /\ semaRefresh' = 0
    /\ pc' = [pc EXCEPT !["WinMgr"] = "WM_IDLE"]
    /\ UNCHANGED <<taskValid, taskLock, jobcLocked, jobcHolder, breakLocked,
                 pendingBreak, killFlag, awaitingMsg, jobQueue, scrnBusy,
                 coreRunning, aiwnParked, aiwnStarted, taskOwners, ownersUsed,
                 coreWake, coreWakeSeen, coreNanosleep, msgTarget, t0HasDrawIt>>

\* WinMgr yields on Core 0 to Task0 (WASM JSPI park/wake)
WmYieldToTask0 ==
    /\ coreRunning[0] = "WinMgr"
    /\ pc["WinMgr"] = "WM_IDLE"
    /\ taskValid["Task0"]
    /\ ~killFlag["Task0"]
    /\ coreRunning' = [coreRunning EXCEPT ![0] = "Task0"]
    /\ aiwnParked' = [aiwnParked EXCEPT ![0] = @ \cup {"WinMgr"}]
    /\ aiwnStarted' = [aiwnStarted EXCEPT ![0] = @ \cup {"Task0"}]
    /\ UNCHANGED <<pc, taskValid, taskLock, jobcLocked, jobcHolder, breakLocked,
                 pendingBreak, killFlag, awaitingMsg, jobQueue, semaRefresh,
                 scrnBusy, scrnUpdatedTask, taskOwners, ownersUsed, coreWake,
                 coreWakeSeen, coreNanosleep, msgTarget, t0HasDrawIt>>

(* ========================================================================= *)
(* 2. Core 0 Task0: Refresh, TaskMsg, Kill/TaskEnd, Yield (Sched/Job/KTask)  *)
(* ========================================================================= *)

T0StartMsg ==
    /\ coreRunning[0] = "Task0"
    /\ pc["Task0"] = "T0_RUN"
    /\ \E tgt \in {"Seth1", "Task1"} :
        /\ taskValid[tgt]
        /\ msgTarget' = tgt
        /\ pc' = [pc EXCEPT !["Task0"] = "T0_MSG_LOCK"]
    /\ UNCHANGED <<taskValid, taskLock, jobcLocked, jobcHolder, breakLocked,
                 pendingBreak, killFlag, awaitingMsg, jobQueue, semaRefresh,
                 scrnBusy, scrnUpdatedTask, coreRunning, aiwnParked, aiwnStarted,
                 taskOwners, ownersUsed, coreWake, coreWakeSeen, coreNanosleep,
                 t0HasDrawIt>>

\* Src/Job.HC:151: while (LBts(&srv->srv_ctrl.flags, JOBCf_LOCKED)) PAUSE
T0MsgAcquire ==
    /\ coreRunning[0] = "Task0"
    /\ pc["Task0"] = "T0_MSG_LOCK"
    /\ ~jobcLocked[msgTarget]
    /\ jobcLocked' = [jobcLocked EXCEPT ![msgTarget] = TRUE]
    /\ jobcHolder' = [jobcHolder EXCEPT ![msgTarget] = "Task0"]
    /\ pc' = [pc EXCEPT !["Task0"] = "T0_MSG_VAL"]
    /\ UNCHANGED <<taskValid, taskLock, breakLocked, pendingBreak, killFlag,
                 awaitingMsg, jobQueue, semaRefresh, scrnBusy, scrnUpdatedTask,
                 coreRunning, aiwnParked, aiwnStarted, taskOwners, ownersUsed,
                 coreWake, coreWakeSeen, coreNanosleep, msgTarget, t0HasDrawIt>>

\* Src/Job.HC:153-161: if (!TaskValidate(srv)) { LBtr(JOBCf_LOCKED); JobDel(tmpc); ... }
T0MsgValidate ==
    /\ coreRunning[0] = "Task0"
    /\ pc["Task0"] = "T0_MSG_VAL"
    /\ IF ~taskValid[msgTarget] THEN
         /\ jobcLocked' = [jobcLocked EXCEPT ![msgTarget] = FALSE]
         /\ jobcHolder' = [jobcHolder EXCEPT ![msgTarget] = NONE]
         /\ pc' = [pc EXCEPT !["Task0"] = "T0_RUN"]
         /\ UNCHANGED <<awaitingMsg, jobQueue>>
       ELSE
         /\ awaitingMsg' = [awaitingMsg EXCEPT ![msgTarget] = FALSE]
         /\ jobQueue' = [jobQueue EXCEPT ![msgTarget] = IF @ < MAX_JOBS THEN @ + 1 ELSE @]
         /\ jobcLocked' = [jobcLocked EXCEPT ![msgTarget] = FALSE]
         /\ jobcHolder' = [jobcHolder EXCEPT ![msgTarget] = NONE]
         /\ pc' = [pc EXCEPT !["Task0"] = "T0_RUN"]
    /\ UNCHANGED <<taskValid, taskLock, breakLocked, pendingBreak, killFlag,
                 semaRefresh, scrnBusy, scrnUpdatedTask, coreRunning, aiwnParked,
                 aiwnStarted, taskOwners, ownersUsed, coreWake, coreWakeSeen,
                 coreNanosleep, msgTarget, t0HasDrawIt>>

\* Ctrl-Alt-C / Break delivery onto Seth1 or Task0 (Sched.HC:16-52, 178-182)
SendBreak(t) ==
    /\ t \in {"Task0", "Seth1"}
    /\ taskValid[t]
    /\ IF breakLocked[t] THEN
         pendingBreak' = [pendingBreak EXCEPT ![t] = TRUE]
       ELSE
         UNCHANGED pendingBreak
    /\ UNCHANGED <<pc, taskValid, taskLock, jobcLocked, jobcHolder, breakLocked,
                 killFlag, awaitingMsg, jobQueue, semaRefresh, scrnBusy,
                 scrnUpdatedTask, coreRunning, aiwnParked, aiwnStarted,
                 taskOwners, ownersUsed, coreWake, coreWakeSeen, coreNanosleep,
                 msgTarget, t0HasDrawIt>>

\* Task0 yields to WinMgr on Core 0, OR encounters a killed Task1 on Core 0's scan
T0YieldToWinMgr ==
    /\ coreRunning[0] = "Task0"
    /\ pc["Task0"] = "T0_RUN"
    /\ coreRunning' = [coreRunning EXCEPT ![0] = "WinMgr"]
    /\ aiwnParked' = [aiwnParked EXCEPT ![0] = (@ \ {"WinMgr"}) \cup {"Task0"}]
    /\ UNCHANGED <<pc, taskValid, taskLock, jobcLocked, jobcHolder, breakLocked,
                 pendingBreak, killFlag, awaitingMsg, jobQueue, semaRefresh,
                 scrnBusy, scrnUpdatedTask, aiwnStarted, taskOwners, ownersUsed,
                 coreWake, coreWakeSeen, coreNanosleep, msgTarget, t0HasDrawIt>>

\* Cross-core Yield from Core 0 targeting Task1 (owned by Core 1):
\* wasm/runtime_glue.js:313-326 + c/wasm_state.c:418-426
T0CrossCoreBump ==
    /\ coreRunning[0] = "Task0"
    /\ pc["Task0"] = "T0_RUN"
    /\ taskValid["Task1"]
    /\ OwnerOf("Task1") = 1
    /\ coreWake' = [coreWake EXCEPT ![1] = 1]
    /\ UNCHANGED <<pc, taskValid, taskLock, jobcLocked, jobcHolder, breakLocked,
                 pendingBreak, killFlag, awaitingMsg, jobQueue, semaRefresh,
                 scrnBusy, scrnUpdatedTask, coreRunning, aiwnParked, aiwnStarted,
                 taskOwners, ownersUsed, coreWakeSeen, coreNanosleep, msgTarget,
                 t0HasDrawIt>>

\* Inline Kill -> TaskEnd on Core 0 when Task0 itself is killed without cb while parked (Sched.HC:238-239)
MarkKill(t) ==
    /\ t \in {"Task0", "Task1"}
    /\ taskValid[t]
    /\ ~killFlag[t]
    /\ killFlag' = [killFlag EXCEPT ![t] = TRUE]
    /\ UNCHANGED <<pc, taskValid, taskLock, jobcLocked, jobcHolder, breakLocked,
                 pendingBreak, awaitingMsg, jobQueue, semaRefresh, scrnBusy,
                 scrnUpdatedTask, coreRunning, aiwnParked, aiwnStarted,
                 taskOwners, ownersUsed, coreWake, coreWakeSeen, coreNanosleep,
                 msgTarget, t0HasDrawIt>>

T0InlineTaskEndOnParked ==
    /\ coreRunning[0] = "WinMgr"
    /\ taskValid["Task0"]
    /\ killFlag["Task0"]
    /\ "Task0" \in aiwnParked[0]
    /\ scrnUpdatedTask /= "Task0"
    /\ ~taskLock["Task0"]
    /\ ~jobcLocked["Task0"]
    \* Sched.HC:232 defers TASKf_WASM_WAKE_KILL for any TASKf_WASM_PARKED task,
    \* waking Task0 (removing it from aiwnParked[0]) to run TaskEnd() on its own stack.
    /\ aiwnParked' = [aiwnParked EXCEPT ![0] = @ \ {"Task0"}]
    /\ taskValid' = [taskValid EXCEPT !["Task0"] = FALSE]
    /\ UNCHANGED <<pc, taskLock, jobcLocked, jobcHolder, breakLocked,
                 pendingBreak, killFlag, awaitingMsg, jobQueue, semaRefresh,
                 scrnBusy, scrnUpdatedTask, coreRunning, aiwnStarted,
                 taskOwners, ownersUsed, coreWake, coreWakeSeen, coreNanosleep,
                 msgTarget, t0HasDrawIt>>

(* ========================================================================= *)
(* 3. Core 1 CoreAPSethTask (Src/MultiProc.HC:1-50) & Task1 TaskEnd          *)
(* ========================================================================= *)

\* MultiProc.HC:9: bl = BreakLock;
S1BreakLock ==
    /\ coreRunning[1] = "Seth1"
    /\ pc["Seth1"] = "S1_LOOP"
    /\ breakLocked' = [breakLocked EXCEPT !["Seth1"] = TRUE]
    /\ pc' = [pc EXCEPT !["Seth1"] = "S1_LOCK_JOB"]
    /\ UNCHANGED <<taskValid, taskLock, jobcLocked, jobcHolder, pendingBreak,
                 killFlag, awaitingMsg, jobQueue, semaRefresh, scrnBusy,
                 scrnUpdatedTask, coreRunning, aiwnParked, aiwnStarted,
                 taskOwners, ownersUsed, coreWake, coreWakeSeen, coreNanosleep,
                 msgTarget, t0HasDrawIt>>

\* MultiProc.HC:17: while (LBts(&ctrl->flags, JOBCf_LOCKED));
S1LockJob ==
    /\ coreRunning[1] = "Seth1"
    /\ pc["Seth1"] = "S1_LOCK_JOB"
    /\ ~jobcLocked["Seth1"]
    /\ jobcLocked' = [jobcLocked EXCEPT !["Seth1"] = TRUE]
    /\ jobcHolder' = [jobcHolder EXCEPT !["Seth1"] = "Seth1"]
    /\ pc' = [pc EXCEPT !["Seth1"] = "S1_CHECK_Q"]
    /\ UNCHANGED <<taskValid, taskLock, breakLocked, pendingBreak, killFlag,
                 awaitingMsg, jobQueue, semaRefresh, scrnBusy, scrnUpdatedTask,
                 coreRunning, aiwnParked, aiwnStarted, taskOwners, ownersUsed,
                 coreWake, coreWakeSeen, coreNanosleep, msgTarget, t0HasDrawIt>>

\* MultiProc.HC:18: while (ctrl->next_waiting != ctrl && JobRunOne(0, ctrl))
S1RunJob ==
    /\ coreRunning[1] = "Seth1"
    /\ pc["Seth1"] = "S1_CHECK_Q"
    /\ jobQueue["Seth1"] > 0
    /\ jobQueue' = [jobQueue EXCEPT !["Seth1"] = @ - 1]
    /\ jobcLocked' = [jobcLocked EXCEPT !["Seth1"] = FALSE]
    /\ jobcHolder' = [jobcHolder EXCEPT !["Seth1"] = NONE]
    /\ pc' = [pc EXCEPT !["Seth1"] = "S1_LOCK_JOB"]
    /\ UNCHANGED <<taskValid, taskLock, breakLocked, pendingBreak, killFlag,
                 awaitingMsg, semaRefresh, scrnBusy, scrnUpdatedTask,
                 coreRunning, aiwnParked, aiwnStarted, taskOwners, ownersUsed,
                 coreWake, coreWakeSeen, coreNanosleep, msgTarget, t0HasDrawIt>>

\* MultiProc.HC:19-20: LBts(TASKf_AWAITING_MSG); LBtr(JOBCf_LOCKED); BEFORE BreakUnlock!
S1SetAwait ==
    /\ coreRunning[1] = "Seth1"
    /\ pc["Seth1"] = "S1_CHECK_Q"
    /\ jobQueue["Seth1"] = 0
    /\ awaitingMsg' = [awaitingMsg EXCEPT !["Seth1"] = TRUE]
    /\ pc' = [pc EXCEPT !["Seth1"] = "S1_UNLOCK_JOB"]
    /\ UNCHANGED <<taskValid, taskLock, jobcLocked, jobcHolder, breakLocked,
                 pendingBreak, killFlag, jobQueue, semaRefresh, scrnBusy,
                 scrnUpdatedTask, coreRunning, aiwnParked, aiwnStarted,
                 taskOwners, ownersUsed, coreWake, coreWakeSeen, coreNanosleep,
                 msgTarget, t0HasDrawIt>>

\* MultiProc.HC:20: LBtr(&ctrl->flags, JOBCf_LOCKED);
S1UnlockJob ==
    /\ coreRunning[1] = "Seth1"
    /\ pc["Seth1"] = "S1_UNLOCK_JOB"
    /\ jobcLocked' = [jobcLocked EXCEPT !["Seth1"] = FALSE]
    /\ jobcHolder' = [jobcHolder EXCEPT !["Seth1"] = NONE]
    /\ pc' = [pc EXCEPT !["Seth1"] = "S1_BREAK_UNLOCK"]
    /\ UNCHANGED <<taskValid, taskLock, breakLocked, pendingBreak, killFlag,
                 awaitingMsg, jobQueue, semaRefresh, scrnBusy, scrnUpdatedTask,
                 coreRunning, aiwnParked, aiwnStarted, taskOwners, ownersUsed,
                 coreWake, coreWakeSeen, coreNanosleep, msgTarget, t0HasDrawIt>>

\* MultiProc.HC:21-22: if (bl) BreakUnlock; (JOBCf_LOCKED is already released!)
S1BreakUnlock ==
    /\ coreRunning[1] = "Seth1"
    /\ pc["Seth1"] = "S1_BREAK_UNLOCK"
    /\ breakLocked' = [breakLocked EXCEPT !["Seth1"] = FALSE]
    /\ IF pendingBreak["Seth1"] THEN
         /\ pendingBreak' = [pendingBreak EXCEPT !["Seth1"] = FALSE]
         /\ pc' = [pc EXCEPT !["Seth1"] = "S1_THREW_BREAK"]
       ELSE
         /\ pc' = [pc EXCEPT !["Seth1"] = "S1_SLEEP"]
         /\ UNCHANGED pendingBreak
    /\ UNCHANGED <<taskValid, taskLock, jobcLocked, jobcHolder, killFlag,
                 awaitingMsg, jobQueue, semaRefresh, scrnBusy, scrnUpdatedTask,
                 coreRunning, aiwnParked, aiwnStarted, taskOwners, ownersUsed,
                 coreWake, coreWakeSeen, coreNanosleep, msgTarget, t0HasDrawIt>>

\* Top-level Seth catch handler recovers from 'Break' and resumes the Seth loop
S1BreakRecover ==
    /\ coreRunning[1] = "Seth1"
    /\ pc["Seth1"] = "S1_THREW_BREAK"
    /\ pc' = [pc EXCEPT !["Seth1"] = "S1_LOOP"]
    /\ UNCHANGED <<taskValid, taskLock, jobcLocked, jobcHolder, breakLocked,
                 pendingBreak, killFlag, awaitingMsg, jobQueue, semaRefresh,
                 scrnBusy, scrnUpdatedTask, coreRunning, aiwnParked, aiwnStarted,
                 taskOwners, ownersUsed, coreWake, coreWakeSeen, coreNanosleep,
                 msgTarget, t0HasDrawIt>>

\* MultiProc.HC:35: __Sleep(mS) -> MPSleepHP -> nanosleep (blocks worker event loop!)
S1SleepEnter ==
    /\ coreRunning[1] = "Seth1"
    /\ pc["Seth1"] = "S1_SLEEP"
    /\ coreNanosleep' = [coreNanosleep EXCEPT ![1] = TRUE]
    /\ pc' = [pc EXCEPT !["Seth1"] = "S1_SLEEP_WAIT"]
    /\ UNCHANGED <<taskValid, taskLock, jobcLocked, jobcHolder, breakLocked,
                 pendingBreak, killFlag, awaitingMsg, jobQueue, semaRefresh,
                 scrnBusy, scrnUpdatedTask, coreRunning, aiwnParked, aiwnStarted,
                 taskOwners, ownersUsed, coreWake, coreWakeSeen, msgTarget,
                 t0HasDrawIt>>

S1SleepExit ==
    /\ coreRunning[1] = "Seth1"
    /\ pc["Seth1"] = "S1_SLEEP_WAIT"
    /\ coreNanosleep' = [coreNanosleep EXCEPT ![1] = FALSE]
    /\ pc' = [pc EXCEPT !["Seth1"] = "S1_YIELD"]
    /\ UNCHANGED <<taskValid, taskLock, jobcLocked, jobcHolder, breakLocked,
                 pendingBreak, killFlag, awaitingMsg, jobQueue, semaRefresh,
                 scrnBusy, scrnUpdatedTask, coreRunning, aiwnParked, aiwnStarted,
                 taskOwners, ownersUsed, coreWake, coreWakeSeen, msgTarget,
                 t0HasDrawIt>>

\* MultiProc.HC:41: Yield -> either switch to Task1 (or run TaskEnd if killed) or loop back
S1Yield ==
    /\ coreRunning[1] = "Seth1"
    /\ pc["Seth1"] = "S1_YIELD"
    /\ IF taskValid["Task1"] /\ killFlag["Task1"] /\ scrnUpdatedTask /= "Task1" THEN
         /\ pc' = [pc EXCEPT !["Seth1"] = "S1_KILL_T1_LOCK1"]
         /\ UNCHANGED <<coreRunning, aiwnParked, aiwnStarted>>
       ELSE IF taskValid["Task1"] /\ ~killFlag["Task1"] /\ ~awaitingMsg["Task1"] THEN
         /\ coreRunning' = [coreRunning EXCEPT ![1] = "Task1"]
         /\ aiwnParked' = [aiwnParked EXCEPT ![1] = @ \cup {"Seth1"}]
         /\ aiwnStarted' = [aiwnStarted EXCEPT ![1] = @ \cup {"Task1"}]
         /\ pc' = [pc EXCEPT !["Seth1"] = "S1_LOOP"]
       ELSE
         /\ pc' = [pc EXCEPT !["Seth1"] = "S1_LOOP"]
         /\ UNCHANGED <<coreRunning, aiwnParked, aiwnStarted>>
    /\ UNCHANGED <<taskValid, taskLock, jobcLocked, jobcHolder, breakLocked,
                 pendingBreak, killFlag, awaitingMsg, jobQueue, semaRefresh,
                 scrnBusy, scrnUpdatedTask, taskOwners, ownersUsed, coreWake,
                 coreWakeSeen, coreNanosleep, msgTarget, t0HasDrawIt>>

\* TaskEnd(Task1) on Core 1 (KTask.HC:467-499): locks TASKf_TASK_LOCK, re-checks
\* sys_task_being_scrn_updated under TASKf_TASK_LOCK, then locks JOBCf_LOCKED -> invalidates
S1KillT1Lock1 ==
    /\ coreRunning[1] = "Seth1"
    /\ pc["Seth1"] = "S1_KILL_T1_LOCK1"
    /\ ~taskLock["Task1"]
    /\ IF scrnUpdatedTask = "Task1" THEN
         /\ pc' = [pc EXCEPT !["Seth1"] = "S1_LOOP"]
         /\ UNCHANGED taskLock
       ELSE
         /\ taskLock' = [taskLock EXCEPT !["Task1"] = TRUE]
         /\ pc' = [pc EXCEPT !["Seth1"] = "S1_KILL_T1_LOCK2"]
    /\ UNCHANGED <<taskValid, jobcLocked, jobcHolder, breakLocked, pendingBreak,
                 killFlag, awaitingMsg, jobQueue, semaRefresh, scrnBusy,
                 scrnUpdatedTask, coreRunning, aiwnParked, aiwnStarted,
                 taskOwners, ownersUsed, coreWake, coreWakeSeen, coreNanosleep,
                 msgTarget, t0HasDrawIt>>

S1KillT1Lock2 ==
    /\ coreRunning[1] = "Seth1"
    /\ pc["Seth1"] = "S1_KILL_T1_LOCK2"
    /\ ~jobcLocked["Task1"]
    /\ jobcLocked' = [jobcLocked EXCEPT !["Task1"] = TRUE]
    /\ jobcHolder' = [jobcHolder EXCEPT !["Task1"] = "Seth1"]
    /\ pc' = [pc EXCEPT !["Seth1"] = "S1_KILL_T1_DEL"]
    /\ UNCHANGED <<taskValid, taskLock, breakLocked, pendingBreak, killFlag,
                 awaitingMsg, jobQueue, semaRefresh, scrnBusy, scrnUpdatedTask,
                 coreRunning, aiwnParked, aiwnStarted, taskOwners, ownersUsed,
                 coreWake, coreWakeSeen, coreNanosleep, msgTarget, t0HasDrawIt>>

S1KillT1Finish ==
    /\ coreRunning[1] = "Seth1"
    /\ pc["Seth1"] = "S1_KILL_T1_DEL"
    /\ taskValid' = [taskValid EXCEPT !["Task1"] = FALSE]
    /\ jobcLocked' = [jobcLocked EXCEPT !["Task1"] = FALSE]
    /\ jobcHolder' = [jobcHolder EXCEPT !["Task1"] = NONE]
    /\ taskLock' = [taskLock EXCEPT !["Task1"] = FALSE]
    /\ aiwnParked' = [aiwnParked EXCEPT ![1] = @ \ {"Task1"}]
    /\ pc' = [pc EXCEPT !["Seth1"] = "S1_LOOP"]
    /\ UNCHANGED <<breakLocked, pendingBreak, killFlag, awaitingMsg, jobQueue,
                 semaRefresh, scrnBusy, scrnUpdatedTask, coreRunning,
                 aiwnStarted, taskOwners, ownersUsed, coreWake, coreWakeSeen,
                 coreNanosleep, msgTarget, t0HasDrawIt>>

\* Task1 yields back to Seth1 on Core 1
T1YieldToSeth ==
    /\ coreRunning[1] = "Task1"
    /\ coreRunning' = [coreRunning EXCEPT ![1] = "Seth1"]
    /\ aiwnParked' = [aiwnParked EXCEPT ![1] = (@ \ {"Seth1"}) \cup {"Task1"}]
    /\ UNCHANGED <<pc, taskValid, taskLock, jobcLocked, jobcHolder, breakLocked,
                 pendingBreak, killFlag, awaitingMsg, jobQueue, semaRefresh,
                 scrnBusy, scrnUpdatedTask, aiwnStarted, taskOwners, ownersUsed,
                 coreWake, coreWakeSeen, coreNanosleep, msgTarget, t0HasDrawIt>>

\* Respawn Task1 on Core 1 (c/wasm_state.c:27-61): if aiwn_task_owners is full
\* (ownersUsed = MAX_OWNER_SLOTS), aiwn_owner_put silently drops it (NONE -> 0)!
S1RespawnTask1 ==
    /\ coreRunning[1] = "Seth1"
    /\ ~taskValid["Task1"]
    /\ scrnUpdatedTask /= "Task1"
    /\ ~taskLock["Task1"]
    /\ ~jobcLocked["Task1"]
    /\ taskValid' = [taskValid EXCEPT !["Task1"] = TRUE]
    /\ killFlag' = [killFlag EXCEPT !["Task1"] = FALSE]
    /\ awaitingMsg' = [awaitingMsg EXCEPT !["Task1"] = FALSE]
    /\ IF ownersUsed < MAX_OWNER_SLOTS THEN
         /\ taskOwners' = [taskOwners EXCEPT !["Task1"] = 1]
         /\ ownersUsed' = ownersUsed + 1
       ELSE
         /\ taskOwners' = [taskOwners EXCEPT !["Task1"] = -1]
         /\ UNCHANGED ownersUsed
    /\ UNCHANGED <<pc, taskLock, jobcLocked, jobcHolder, breakLocked,
                 pendingBreak, jobQueue, semaRefresh, scrnBusy, scrnUpdatedTask,
                 coreRunning, aiwnParked, aiwnStarted, coreWake, coreWakeSeen,
                 coreNanosleep, msgTarget, t0HasDrawIt>>

\* Worker JS Atomics.waitAsync -> aiwnWakeCore(1): ONLY fires when worker is NOT in nanosleep!
WorkerWakePump ==
    /\ ~coreNanosleep[1]
    /\ coreWakeSeen[1] < coreWake[1]
    /\ coreWakeSeen' = [coreWakeSeen EXCEPT ![1] = coreWake[1]]
    /\ aiwnParked' = [aiwnParked EXCEPT ![1] = {}]
    /\ UNCHANGED <<pc, taskValid, taskLock, jobcLocked, jobcHolder, breakLocked,
                 pendingBreak, killFlag, awaitingMsg, jobQueue, semaRefresh,
                 scrnBusy, scrnUpdatedTask, coreRunning, aiwnStarted, taskOwners,
                 ownersUsed, coreWake, coreNanosleep, msgTarget, t0HasDrawIt>>

\* Environment toggles ScreenUpdateInProgress or draw_it Refresh() flag
ToggleScrnBusy ==
    /\ pc["WinMgr"] = "WM_IDLE"
    /\ scrnBusy' = ~scrnBusy
    /\ UNCHANGED <<pc, taskValid, taskLock, jobcLocked, jobcHolder, breakLocked,
                 pendingBreak, killFlag, awaitingMsg, jobQueue, semaRefresh,
                 scrnUpdatedTask, coreRunning, aiwnParked, aiwnStarted,
                 taskOwners, ownersUsed, coreWake, coreWakeSeen, coreNanosleep,
                 msgTarget, t0HasDrawIt>>

(* ========================================================================= *)
(* Init, Next, Fairness                                                      *)
(* ========================================================================= *)
Init ==
    /\ pc = [ t \in TASKS |->
                CASE t = "WinMgr" -> "WM_IDLE"
                  [] t = "Task0"  -> "T0_RUN"
                  [] t = "Seth1"  -> "S1_LOOP"
                  [] t = "Task1"  -> "T1_RUN" ]
    /\ taskValid = [ t \in TASKS |-> TRUE ]
    /\ taskLock = [ t \in TASKS |-> FALSE ]
    /\ jobcLocked = [ t \in TASKS |-> FALSE ]
    /\ jobcHolder = [ t \in TASKS |-> NONE ]
    /\ breakLocked = [ t \in TASKS |-> FALSE ]
    /\ pendingBreak = [ t \in TASKS |-> FALSE ]
    /\ killFlag = [ t \in TASKS |-> FALSE ]
    /\ awaitingMsg = [ t \in TASKS |-> FALSE ]
    /\ jobQueue = [ t \in TASKS |-> 0 ]
    /\ semaRefresh = 0
    /\ scrnBusy \in BOOLEAN
    /\ scrnUpdatedTask = NONE
    /\ coreRunning = [ c \in CORES |-> IF c = 0 THEN "WinMgr" ELSE "Seth1" ]
    /\ aiwnParked = [ c \in CORES |-> {} ]
    /\ aiwnStarted = [ c \in CORES |-> {IF c = 0 THEN "WinMgr" ELSE "Seth1"} ]
    /\ taskOwners = [ t \in TASKS |-> IF t \in {"WinMgr", "Task0"} THEN 0 ELSE 1 ]
    /\ ownersUsed = 4
    /\ coreWake = [ c \in CORES |-> 0 ]
    /\ coreWakeSeen = [ c \in CORES |-> 0 ]
    /\ coreNanosleep = [ c \in CORES |-> FALSE ]
    /\ msgTarget = "Seth1"
    /\ t0HasDrawIt \in BOOLEAN

Next ==
    \/ WmStartRefresh
    \/ WmScrnCheckBusy
    \/ WmScrnBeginTasks
    \/ WmDrawCallsRefresh
    \/ WmWaitRefreshYield
    \/ WmFinishDraw
    \/ WmYieldToTask0
    \/ T0StartMsg
    \/ T0MsgAcquire
    \/ T0MsgValidate
    \/ T0YieldToWinMgr
    \/ T0CrossCoreBump
    \/ T0InlineTaskEndOnParked
    \/ (\E t \in {"Task0", "Seth1"} : SendBreak(t))
    \/ (\E t \in {"Task0", "Task1"} : MarkKill(t))
    \/ S1BreakLock
    \/ S1LockJob
    \/ S1RunJob
    \/ S1BreakUnlock
    \/ S1BreakRecover
    \/ S1SetAwait
    \/ S1UnlockJob
    \/ S1SleepEnter
    \/ S1SleepExit
    \/ S1Yield
    \/ S1KillT1Lock1
    \/ S1KillT1Lock2
    \/ S1KillT1Finish
    \/ S1RespawnTask1
    \/ T1YieldToSeth
    \/ WorkerWakePump
    \/ ToggleScrnBusy

Spec ==
    Init
    /\ [][Next]_vars
    /\ WF_vars(WmScrnCheckBusy)
    /\ WF_vars(WmScrnBeginTasks)
    /\ WF_vars(WmFinishDraw)
    /\ WF_vars(T0MsgAcquire)
    /\ WF_vars(T0MsgValidate)
    /\ WF_vars(S1BreakLock)
    /\ SF_vars(S1LockJob)
    /\ WF_vars(S1RunJob)
    /\ WF_vars(S1SetAwait)
    /\ WF_vars(S1UnlockJob)
    /\ WF_vars(S1BreakUnlock)
    /\ WF_vars(S1BreakRecover)
    /\ WF_vars(S1SleepEnter)
    /\ WF_vars(S1SleepExit)
    /\ WF_vars(S1Yield)
    /\ SF_vars(S1KillT1Lock1)
    /\ SF_vars(S1KillT1Lock2)
    /\ WF_vars(S1KillT1Finish)
    /\ WF_vars(T1YieldToSeth)

(* ========================================================================= *)
(* Cutthroat Invariants & Liveness Properties (ZERO weakening hacks!)        *)
(* ========================================================================= *)

\* 1. JOBCf_LOCKED must NEVER be leaked when no task holds the lock!
Inv_NoLeakedJobLock ==
    \A t \in TASKS : jobcLocked[t] => jobcHolder[t] /= NONE

\* 2. SEMA_REFRESH_IN_PROGRESS must NEVER remain 1 when WinMgr is not rendering!
Inv_RefreshSemaConsistent ==
    semaRefresh = 1 =>
        pc["WinMgr"] \in {"WM_SCRN_CHECK", "WM_DRAW_TASKS", "WM_IN_DRAW"}

\* 3. sys_task_being_scrn_updated must ALWAYS refer to a valid (non-deleted) task!
Inv_ScrnUpdatedValid ==
    scrnUpdatedTask /= NONE => taskValid[scrnUpdatedTask]

\* 4. No dead/invalid task may linger in a worker's aiwnParked map!
Inv_NoZombieParkedStack ==
    \A c \in CORES : \A t \in aiwnParked[c] : taskValid[t]

\* 5. Liveness under WF_vars: refresh always finishes & queued Seth jobs drain.
Liveness_RefreshCompletes == []<>(semaRefresh = 0)
Liveness_SethDrainsJobs == (jobQueue["Seth1"] > 0) ~> (jobQueue["Seth1"] = 0)

=============================================================================
