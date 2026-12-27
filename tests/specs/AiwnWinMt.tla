---------------------------- MODULE AiwnWinMt ----------------------------
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS Mode, Actors, MaxSleeps
VARIABLES kind, core, dbg, mem
vars == <<kind, core, dbg, mem>>
Turn == {"new", "claimed", "sent", "done"}
Slots == Actors \cup {0}

CoreInitial ==
  [life |-> "empty", handle |-> FALSE, handoff |-> "none", pinned |-> FALSE,
   stage |-> "idle", sleep |-> 0, skip |-> FALSE, ev |-> FALSE,
   pending |-> 0, consumed |-> 0, accepted |-> 0, sleeps |-> 0,
   turn |-> [i \in Actors |-> "new"], interrupt |-> "idle",
   contextValid |-> FALSE, interrupted |-> FALSE]
DbgInitial ==
  [phase |-> [i \in Actors |-> "new"], bit |-> {},
   fault |-> {}, reported |-> {}, resume |-> {}, signal |-> FALSE,
   scan |-> 0, messages |-> <<>>, inserted |-> <<>>, popped |-> <<>>]
MemInitial ==
  [pending |-> Actors, writers |-> {}, initialized |-> FALSE, lock |-> 0,
   cursor |-> 0, snapshot |-> 0, commits |-> 0, oom |-> FALSE,
   last |-> "none", finished |-> {}]

Init ==
  /\ kind \in (IF Mode = "normal" THEN {"core", "dbg", "mem"}
               ELSE IF Mode \in {"context", "shutdown"} THEN {"core"} ELSE {"mem"})
  /\ core = CoreInitial /\ dbg = DbgInitial /\ mem = MemInitial

\* SpawnCore CreateThread can start the child before returning the handle.
\* CCPU sleeps have auto-reset events. Wake requests are intentionally coalesced.
CoreSpawn == [core EXCEPT !.life = "launch", !.handoff = "owned"]
CoreStart == [core EXCEPT !.life = "live", !.pinned = TRUE,
                       !.handoff = "none"]
Runnable == core.life = "live" /\ core.interrupt = "idle"

CoreAdvance ==
  \/ /\ core.life = "empty" /\ core' = CoreSpawn
  \/ /\ core.life = "launch" /\ core' = CoreStart
  \/ /\ core.life \in {"launch","live"} /\ ~core.handle
     /\ core' = [core EXCEPT !.handle = TRUE]
  \/ /\ Runnable /\ core.stage = "idle" /\ core.sleeps < MaxSleeps
     /\ core' = [core EXCEPT !.stage = "entry"]
  \/ /\ Runnable /\ core.stage = "entry" /\ core.skip
     /\ core' = [core EXCEPT !.skip = FALSE, !.stage = "idle", !.sleeps = @ + 1]
  \/ /\ Runnable /\ core.stage = "entry" /\ ~core.skip
     /\ core' = [core EXCEPT !.sleep = 1, !.stage = "check"]
  \/ /\ Runnable /\ core.stage = "check"
     /\ core' = [core EXCEPT !.stage = IF core.skip THEN "settle" ELSE "wait",
                            !.skip = FALSE]
  \/ /\ Runnable /\ core.stage = "wait"
     /\ core' = [core EXCEPT !.stage = IF core.ev THEN "wake" ELSE "settle",
                            !.ev = IF core.ev THEN FALSE ELSE @,
                            !.consumed = IF core.ev THEN @+1 ELSE @]
  \/ /\ Runnable /\ core.stage = "settle"
     /\ core' = [core EXCEPT !.stage = IF core.sleep=2 THEN "drain" ELSE "idle",
                            !.sleep = IF core.sleep=2 THEN 2 ELSE 0,
                            !.sleeps = IF core.sleep=2 THEN @ ELSE @+1]
  \/ /\ Runnable /\ core.stage = "drain" /\ core.ev
     /\ core' = [core EXCEPT !.ev = FALSE, !.stage = "wake", !.consumed = @+1]
  \/ /\ Runnable /\ core.stage = "wake"
     /\ core' = [core EXCEPT !.sleep = 0, !.stage = "idle", !.sleeps = @+1]

CoreWake(i) ==
  \/ /\ core.turn[i] = "new" /\ core.life = "live"
     /\ core' = [core EXCEPT !.turn[i] = "claimed", !.skip = TRUE]
  \/ /\ core.turn[i] = "claimed"
     /\ core' = IF core.sleep=1
           THEN [core EXCEPT !.turn[i] = "sent", !.sleep = 2,
                             !.pending = @+1, !.accepted = @+1]
           ELSE [core EXCEPT !.turn[i] = "done"]
  \/ /\ core.turn[i] = "sent"
     /\ core' = [core EXCEPT !.turn[i] = "done", !.pending = @-1, !.ev = TRUE]

CoreInterrupt ==
  \/ /\ ~core.interrupted /\ core.life = "live" /\ core.handle
     /\ core.interrupt = "idle"
     /\ core' = [core EXCEPT !.interrupt = "suspended"]
  \/ /\ core.interrupt = "suspended"
     /\ \E valid \in (IF Mode="context" THEN BOOLEAN ELSE {TRUE}) :
          core' = [core EXCEPT !.interrupt = "context", !.contextValid = valid]
  \/ /\ core.interrupt = "context"
     /\ core' = [core EXCEPT !.interrupt = "idle", !.interrupted = TRUE]

CoreRetire ==
  /\ core.life = "live" /\ core.handle /\ core.interrupt = "idle"
  /\ (Mode = "shutdown" \/
       (core.stage = "idle" /\ core.sleeps = MaxSleeps
        /\ \A i \in Actors : core.turn[i] = "done"))
  /\ core' = [core EXCEPT !.life = "retired"]

CoreNext == kind = "core" /\ UNCHANGED <<kind, dbg, mem>> /\
  (CoreAdvance \/ (\E i \in Actors : CoreWake(i)) \/ CoreInterrupt \/ CoreRetire)

WakeAccounting ==
  /\ core.accepted = core.pending + core.consumed + (IF core.ev THEN 1 ELSE 0)
  /\ core.pending = Cardinality({i \in Actors : core.turn[i]="sent"})
  /\ core.pending <= 1
  /\ (core.sleep = 0 => (~core.ev /\ core.pending=0))
\* The precondition for consuming a saved context must be checked before use.
ContextAvailable == core.interrupt # "context" \/ core.contextValid
CoreDrained == core.life # "retired" \/
    (core.sleep=0 /\ core.pending=0 /\ ~core.ev /\ core.handoff="none")

\* DebuggerWait clears the slot bit before observing the release-published code.
\* The shared event is an auto-reset notification, not ownership of slot data.
\* Each actor submits one message and one fault; one debugger services bounded slots.
SeqToSet(q) == {q[j] : j \in 1..Len(q)}
DbgActor(i) ==
  \/ /\ i \notin SeqToSet(dbg.inserted)
     /\ dbg' = [dbg EXCEPT !.messages=Append(@,i), !.inserted=Append(@,i),
                          !.signal=TRUE]
  \/ /\ dbg.phase[i]="new"
     /\ dbg' = [dbg EXCEPT !.phase[i]="publishing", !.bit=@\cup {i}]
  \/ /\ dbg.phase[i]="publishing"
     /\ dbg' = [dbg EXCEPT !.phase[i]="notify", !.fault=@\cup {i}]
  \/ /\ dbg.phase[i]="notify"
     /\ dbg' = [dbg EXCEPT !.phase[i]="waiting", !.signal=TRUE]
  \/ /\ dbg.phase[i]="waiting" /\ i \in dbg.resume
     /\ dbg' = [dbg EXCEPT !.phase[i]="done", !.resume=@\{i}]
DbgDispatch ==
  \/ /\ dbg.scan=0 /\ Len(dbg.messages)>0
     /\ dbg' = [dbg EXCEPT !.popped=Append(@,Head(dbg.messages)),
                          !.messages=Tail(@)]
  \/ /\ dbg.scan=0 /\ dbg.bit # {}
     /\ LET i == CHOOSE j \in dbg.bit : \A k \in dbg.bit : j <= k IN
          dbg' = [dbg EXCEPT !.scan=i, !.bit=@\{i}]
  \/ /\ dbg.scan # 0 /\ dbg.scan \in dbg.fault
     /\ dbg' = [dbg EXCEPT !.scan=0, !.fault=@\{dbg.scan},
                          !.reported=@\cup{dbg.scan}]
  \/ /\ dbg.scan=0 /\ dbg.signal
     /\ dbg' = [dbg EXCEPT !.signal=FALSE]
  \/ \E i \in dbg.reported \ dbg.resume :
       /\ dbg.phase[i] \in {"notify","waiting"}
       /\ dbg' = [dbg EXCEPT !.resume=@\cup {i}]
DbgNext == kind="dbg" /\ UNCHANGED <<kind,core,mem>> /\
  (DbgDispatch \/ (\E i \in Actors : DbgActor(i)))
FIFO == /\ dbg.inserted = dbg.popped \o dbg.messages
        /\ Cardinality(SeqToSet(dbg.inserted)) = Len(dbg.inserted)
DbgSafe ==
  /\ dbg.resume \subseteq dbg.reported
  /\ \A i \in Actors :
       /\ (dbg.phase[i]="done" => i \in dbg.reported /\ i \notin dbg.resume)
       /\ (dbg.phase[i]="waiting" => i \in (dbg.reported \cup dbg.fault))
       /\ (i \in dbg.fault => i \in dbg.bit \/ dbg.scan=i)
       /\ (i \in dbg.reported => i \notin (dbg.bit \cup dbg.fault))

\* One reserve+commit operation under the bit lock; the low-address cursor only
\* advances on successful low-address allocation. Fallback may return NULL.
\* Mode init admits overlapping first calls before the old static lock.
MemActor(i) ==
  \/ /\ i \in mem.pending /\ ~mem.initialized /\ i \notin mem.writers
     /\ Mode="init"
     /\ mem' = [mem EXCEPT !.writers=@\cup {i}]
  \/ /\ i \in mem.writers
     /\ mem' = [mem EXCEPT !.writers=@\{i}, !.initialized=TRUE]
  \/ /\ i \in mem.pending /\ mem.lock=0
     /\ (Mode="normal" \/ (mem.initialized /\ i \notin mem.writers))
     /\ mem' = [mem EXCEPT !.lock=i, !.snapshot=mem.cursor,
                          !.initialized=TRUE, !.last="working", !.oom=FALSE]
  \/ /\ mem.lock=i /\ mem.last="working"
     /\ mem' = [mem EXCEPT !.last="low", !.cursor=@+1, !.commits=@+1]
  \/ /\ mem.lock=i /\ mem.last="working"
     /\ mem' = [mem EXCEPT !.last="fallback", !.commits=@+1]
  \/ /\ mem.lock=i /\ mem.last="working"
     /\ mem' = [mem EXCEPT !.last="null", !.oom=TRUE]
  \/ /\ mem.lock=i /\ mem.last \in {"low","fallback","null"}
     /\ mem' = [mem EXCEPT !.lock=0, !.pending=@\{i}, !.finished=@\cup{i}]

MemNext == kind="mem" /\ UNCHANGED <<kind,core,dbg>> /\
  (\E i \in Actors : MemActor(i))
MemSafe ==
  /\ (mem.lock=0 \/ mem.lock \in mem.pending)
  /\ mem.cursor <= mem.commits
  /\ mem.pending \cap mem.finished = {}
  /\ (mem.oom => mem.cursor=mem.snapshot)
NoConcurrentInit == Cardinality(mem.writers) <= 1

TypeOK ==
  /\ kind \in {"core","dbg","mem"}
  /\ core.life \in {"empty","launch","live","retired"}
  /\ core.handoff \in {"none","owned"}
  /\ core.handle \in BOOLEAN /\ core.pinned \in BOOLEAN
  /\ core.sleep \in 0..2 /\ core.turn \in [Actors -> Turn]
  /\ core.sleeps \in 0..MaxSleeps /\ core.accepted \in 0..Cardinality(Actors)
  /\ core.stage \in {"idle","entry","check","wait","settle","drain","wake"}
  /\ dbg.scan \in Slots /\ dbg.signal \in BOOLEAN
  /\ dbg.phase \in [Actors -> {"new","publishing","notify","waiting","done"}]
  /\ dbg.bit \cup dbg.fault \cup dbg.reported \cup dbg.resume \subseteq Actors
  /\ mem.lock \in Slots /\ mem.cursor \in 0..Cardinality(Actors)
  /\ mem.pending \cup mem.finished \cup mem.writers \subseteq Actors

Terminal ==
  \/ kind="core" /\ core.life="retired"
  \/ kind="dbg" /\ \A i \in Actors :
       dbg.phase[i]="done" /\ i \in SeqToSet(dbg.popped)
  \/ kind="mem" /\ mem.pending={}
Next == CoreNext \/ DbgNext \/ MemNext \/ (Terminal /\ UNCHANGED vars)
Spec == Init /\ [][Next]_vars /\ WF_vars(Next)
AllFinish == <>Terminal
=============================================================================
