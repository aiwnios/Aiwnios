-------------------------- MODULE AiwnHeapOwnership --------------------------
EXTENDS Naturals, Sequences, FiniteSets, GeneratedBindings

(* Small reusable data-heap allocations after arena selection. This is the
   atomic ownership/ledger contract, not the allocator's locking algorithm,
   real pointer arithmetic, OS backing map, or addressability checks. *)
CONSTANTS HeapCount, ArenaCount, ActorCount, BlockCount, MaxSteps
Heaps == 1..HeapCount
Arenas == 1..ArenaCount
Actors == 1..ActorCount
Blocks == 1..BlockCount

\* The modeled classes are the first two real allocator size classes:
\* c/mem.c indexes mem_size_class[] in 64-byte granules.
Classes == {AIWN_MEM_SIZE_CLASS_GRANULE, 2 * AIWN_MEM_SIZE_CLASS_GRANULE}

VARIABLES cells, free, used, step
vars == <<cells, free, used, step>>

Unused == [kind |-> "unused", heap |-> 0, arena |-> 0, charge |-> 0, holder |-> 0]
Live(h, a, k, p) == [kind |-> "live", heap |-> h, arena |-> a, charge |-> k, holder |-> p]

Init ==
    /\ cells = [b \in Blocks |-> Unused]
    /\ free = [h \in Heaps |-> [a \in Arenas |-> [k \in Classes |-> <<>>]]]
    /\ used = [h \in Heaps |-> 0]
    /\ step = 0

New(h, a, k, p) ==
    /\ Len(free[h][a][k]) = 0
    /\ \E b \in Blocks :
        /\ cells[b].kind = "unused"
        /\ cells' = [cells EXCEPT ![b] = Live(h, a, k, p)]
    /\ used' = [used EXCEPT ![h] = @ + k]
    /\ UNCHANGED free
    /\ step' = step + 1

Reuse(h, a, k, p) ==
    /\ Len(free[h][a][k]) > 0
    /\ LET b == Head(free[h][a][k])
       IN cells' = [cells EXCEPT ![b] = Live(h, a, k, p)]
    /\ free' = [free EXCEPT ![h][a][k] = Tail(@)]
    /\ used' = [used EXCEPT ![h] = @ + k]
    /\ step' = step + 1

Handoff(b, other) ==
    /\ cells[b].kind = "live"
    /\ cells[b].holder # other
    /\ cells' = [cells EXCEPT ![b].holder = other]
    /\ UNCHANGED <<free, used>>
    /\ step' = step + 1

Release(b, actor) ==
    /\ cells[b].kind = "live"
    /\ cells[b].holder = actor
    /\ LET h == cells[b].heap
           a == cells[b].arena
           k == cells[b].charge
       IN /\ cells' = [cells EXCEPT ![b].kind = "free", ![b].holder = 0]
          /\ free' = [free EXCEPT ![h][a][k] = <<b>> \o @]
          /\ used' = [used EXCEPT ![h] = @ - k]
    /\ step' = step + 1

Next ==
    \/ /\ step < MaxSteps
       /\ \/ \E h \in Heaps, a \in Arenas, k \in Classes, p \in Actors :
                New(h, a, k, p) \/ Reuse(h, a, k, p)
          \/ \E b \in Blocks, p \in Actors : Handoff(b, p) \/ Release(b, p)
    \/ /\ step = MaxSteps
       /\ UNCHANGED vars

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ step \in 0..MaxSteps
    /\ used \in [Heaps -> Nat]
    /\ free \in [Heaps -> [Arenas -> [Classes -> Seq(Blocks)]]]
    /\ cells \in [Blocks -> [kind : {"unused", "live", "free"},
                             heap : Heaps \cup {0},
                             arena : Arenas \cup {0},
                             charge : Classes \cup {0},
                             holder : Actors \cup {0}]]

Locations(b) ==
    {loc \in Heaps \X Arenas \X Classes \X Blocks :
        LET q == free[loc[1]][loc[2]][loc[3]]
        IN IF loc[4] <= Len(q) THEN q[loc[4]] = b ELSE FALSE}

Ownership ==
    \A b \in Blocks :
        IF cells[b].kind = "unused" THEN
            /\ cells[b] = Unused
            /\ Locations(b) = {}
        ELSE
            /\ cells[b].heap \in Heaps
            /\ cells[b].arena \in Arenas
            /\ cells[b].charge \in Classes
            /\ IF cells[b].kind = "live" THEN
                   /\ cells[b].holder \in Actors
                   /\ Locations(b) = {}
               ELSE
                   /\ cells[b].holder = 0
                   /\ \E loc \in Locations(b) :
                          /\ Locations(b) = {loc}
                          /\ <<loc[1], loc[2], loc[3]>> =
                             <<cells[b].heap, cells[b].arena, cells[b].charge>>

LiveOf(h, k) == {b \in Blocks : cells[b].kind = "live" /\
                               cells[b].heap = h /\ cells[b].charge = k}
Ledger ==
    \A h \in Heaps :
        used[h] = 64 * Cardinality(LiveOf(h, 64)) + 128 * Cardinality(LiveOf(h, 128))

=============================================================================
