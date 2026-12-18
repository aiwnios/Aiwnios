------------------------ MODULE AiwnBsdPosixOwnership ------------------------
EXTENDS Naturals, FiniteSets

CONSTANTS Mode, Pairs, Clients, MaxSleeps
VARIABLES pair, leases, core
vars == <<pair, leases, core>>

PairInit == [stage |-> "new", rw |-> FALSE, rx |-> FALSE,
             rwIndex |-> FALSE, rxIndex |-> FALSE, cache |-> FALSE]
CoreInit == [life |-> "new", startOwner |-> "none", target |-> FALSE,
             pc |-> "idle", sleepWord |-> 0, sleeps |-> 0,
             wakeSent |-> {}, wakeSeen |-> {}, sigSent |-> {}, sigSeen |-> {},
             inHandler |-> FALSE]
Init ==
  /\ pair = [p \in Pairs |-> PairInit]
  /\ leases = [p \in Pairs |-> [i \in Clients |-> "new"]]
  /\ core = CoreInit

\* Contract for one pair lifetime. The backing references are typed: a live
\* rw alias is writable/non-executable and a live rx alias is executable/non-
\* writable. VM setup is abstracted, not a model of mmap/mprotect internals.
Map(p) ==
  \/ /\ pair[p].stage = "new"
     /\ pair' = [pair EXCEPT ![p].stage = "rw-only", ![p].rw = TRUE]
  \/ /\ pair[p].stage = "rw-only"
     /\ pair' = [pair EXCEPT ![p].stage = "both", ![p].rx = TRUE]
  \/ /\ pair[p].stage = "both"
     /\ pair' = [pair EXCEPT ![p].stage = "open", ![p].rwIndex = TRUE,
                            ![p].rxIndex = TRUE, ![p].cache = TRUE]
  \/ /\ pair[p].stage \in {"new", "rw-only", "both"}
     /\ pair' = [pair EXCEPT ![p].stage = "failed", ![p].rw = FALSE,
                            ![p].rx = FALSE]

\* Cache eviction and a fallback lookup may happen independently of retirement.
\* Cache records are hints, not ownership references.
Cache(p) ==
  /\ pair[p].stage = "open"
  /\ pair' = [pair EXCEPT ![p].cache = ~@]

Close(p) ==
  \/ /\ pair[p].stage = "open"
     /\ pair' = [pair EXCEPT ![p].stage = "closing", ![p].rwIndex = FALSE,
                            ![p].rxIndex = FALSE, ![p].cache = FALSE]
  \/ /\ pair[p].stage = "closing"
     /\ \A i \in Clients : leases[p][i] # "held"
     /\ pair' = [pair EXCEPT ![p].stage = "released", ![p].rw = FALSE,
                            ![p].rx = FALSE]

Lease(p, i) ==
  \/ /\ leases[p][i] = "new" /\ pair[p].stage = "open"
     /\ leases' = [leases EXCEPT ![p][i] = "held"]
  \/ /\ leases[p][i] = "held"
     /\ leases' = [leases EXCEPT ![p][i] = "done"]
  \/ /\ leases[p][i] = "new" /\ pair[p].stage \in {"closing","released","failed"}
     /\ leases' = [leases EXCEPT ![p][i] = "miss"]

WxNext ==
  \/ /\ UNCHANGED <<leases, core>> /\ \E p \in Pairs : Map(p) \/ Cache(p) \/ Close(p)
  \/ /\ UNCHANGED <<pair, core>> /\ \E p \in Pairs, i \in Clients : Lease(p, i)

\* A live-but-closing pair remains mapped for previously admitted holders.
\* Coherence applies to committed pair records, not in-progress tree nodes.
MapOwnership ==
  \A p \in Pairs :
    /\ pair[p].rwIndex = pair[p].rxIndex
    /\ pair[p].rwIndex = (pair[p].stage = "open")
    /\ (pair[p].cache => pair[p].rwIndex)
    /\ (pair[p].stage \in {"both","open","closing"} =>
         pair[p].rw /\ pair[p].rx)
    /\ (pair[p].stage \in {"new","failed","released"} =>
         ~pair[p].rw /\ ~pair[p].rx /\ ~pair[p].cache)
    /\ (pair[p].stage = "rw-only" => pair[p].rw /\ ~pair[p].rx)
    /\ \A i \in Clients :
         (leases[p][i] = "held" => pair[p].stage \in {"open","closing"})

\* Intended worker lifecycle, with one futex-backed worker. Coalesced wake
\* notifications advertise queue re-polling; they are not counting semaphores.
CoreStart ==
  \/ /\ core.life = "new"
     /\ core' = [core EXCEPT !.life = "launch", !.startOwner = "parent"]
  \/ /\ core.life = "launch" /\ core.startOwner = "parent"
     /\ core' = [core EXCEPT !.life = "failed", !.startOwner = "none"]
  \/ /\ core.life = "launch" /\ core.startOwner = "parent"
     /\ core' = [core EXCEPT !.startOwner = "worker"]
  \/ /\ core.life = "launch" /\ core.startOwner = "worker"
     /\ core' = [core EXCEPT !.life = "ready", !.startOwner = "none", !.target = TRUE]

WorkerRuns == core.life \in {"ready","closing"} /\ ~core.inHandler

CoreSleep ==
  \/ /\ WorkerRuns /\ core.life = "ready" /\ core.pc = "idle"
     /\ core.sleeps < MaxSleeps
     /\ core' = [core EXCEPT !.sleepWord = 1,
                            !.pc = IF core.sleepWord=2 THEN "reset" ELSE "arm",
                            !.wakeSeen = IF core.sleepWord=2 THEN core.wakeSent ELSE @]
  \/ /\ WorkerRuns /\ core.pc = "arm"
     /\ core' = [core EXCEPT !.pc = IF core.sleepWord=1 THEN "waiting" ELSE "reset"]
  \/ /\ WorkerRuns /\ core.pc = "waiting"
     /\ core' = [core EXCEPT !.pc = "reset"] \* wake, timeout, or interrupted wait
  \/ /\ WorkerRuns /\ core.pc = "reset"
     /\ core' = [core EXCEPT !.pc = "idle", !.sleepWord = 0,
                            !.wakeSeen = core.wakeSent, !.sleeps = @+1]
  \/ /\ WorkerRuns /\ core.pc = "idle" /\ core.sleeps = MaxSleeps /\ core.sleepWord=2
     /\ core' = [core EXCEPT !.sleepWord = 0, !.wakeSeen = core.wakeSent]

CorePost(i) ==
  \/ /\ core.life = "ready" /\ i \notin core.wakeSent
     /\ core' = [core EXCEPT !.wakeSent = @ \cup {i}, !.sleepWord = 2]
  \/ /\ core.life = "ready" /\ i \notin core.sigSent
     /\ core' = [core EXCEPT !.sigSent = @ \cup {i}]

\* Intended delivery contract uses a single coalesced notification and never
\* re-enters the callback. This is intentionally not an async-signal-safety
\* proof of the current C or any HolyC callback.
CoreHandle ==
  \/ /\ WorkerRuns /\ core.sigSent # core.sigSeen
     /\ core' = [core EXCEPT !.inHandler = TRUE, !.sigSeen = core.sigSent]
  \/ /\ core.inHandler
     /\ core' = [core EXCEPT !.inHandler = FALSE]

CoreClose ==
  \/ /\ core.life = "ready"
     /\ core' = [core EXCEPT !.life = "closing"]
  \/ /\ core.life = "closing" /\ core.pc = "idle" /\ ~core.inHandler
     /\ core.sigSent = core.sigSeen
     /\ core' = [core EXCEPT !.life = "exited", !.sleepWord = 0,
                            !.wakeSeen = core.wakeSent]
  \/ /\ core.life = "exited"
     /\ core' = [core EXCEPT !.life = "joined", !.target = FALSE]

CoreNext == UNCHANGED <<pair, leases>>
  /\ (CoreStart \/ CoreSleep \/ CoreHandle \/ CoreClose \/ (\E i \in Clients : CorePost(i)))

CoreOwnership ==
  /\ (core.startOwner = "worker" => core.life = "launch")
  /\ (core.target = (core.life \in {"ready","closing","exited"}))
  /\ (core.inHandler => core.life \in {"ready","closing"})
  /\ (core.life \in {"failed","joined"} =>
       core.startOwner = "none" /\ core.sleepWord = 0 /\ ~core.inHandler)
CoreNotification ==
  /\ core.wakeSeen \subseteq core.wakeSent
  /\ core.sigSeen \subseteq core.sigSent
  /\ ((core.wakeSeen # core.wakeSent) = (core.sleepWord = 2))
  /\ (core.life \in {"exited","joined"} =>
       core.sigSeen = core.sigSent /\ core.wakeSeen = core.wakeSent)

WxTerminal == \A p \in Pairs :
  /\ pair[p].stage \in {"failed","released"}
  /\ \A i \in Clients : leases[p][i] \in {"miss","done"}
CoreTerminal == core.life \in {"failed","joined"}

Terminal == IF Mode = "wx" THEN WxTerminal ELSE CoreTerminal
Progress == IF Mode = "wx" THEN WxNext ELSE CoreNext
Next == Progress \/ (Terminal /\ UNCHANGED vars)
Spec == Init /\ [][Next]_vars

\* Cache churn is permitted. Make each progressing action weakly fair,
\* rather than treating cache activity as evidence of retirement progress.
WxFair ==
  /\ \A p \in Pairs : WF_vars(Map(p) /\ UNCHANGED <<leases,core>>)
                    /\ WF_vars(Close(p) /\ UNCHANGED <<leases,core>>)
  /\ \A p \in Pairs, i \in Clients : WF_vars(Lease(p,i) /\ UNCHANGED <<pair,core>>)
CoreFair == WF_vars(CoreNext)
FairSpec == Spec /\ (IF Mode = "wx" THEN WxFair ELSE CoreFair)
Finishes == <>Terminal
=============================================================================
