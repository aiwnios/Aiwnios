---------------------------- MODULE AirInvariants ----------------------------
EXTENDS Integers, Sequences, FiniteSets, TLC, GeneratedBindings

CONSTANTS
    NB \* Number of blocks for CFG enumeration (e.g., 4 or 5)

Blocks == 0 .. (NB - 1)
Root == NB

(* Exit kinds matching vendor/air/src/wasm.c:
   - "RET"    : AIR_RET / AIR_TRAP (no outgoing CFG edges)
   - "NEXT"   : AIR_NEXT (fallthrough to k + 1)
   - "JMP"    : AIR_JMP to t1
   - "JNZ"    : AIR_JNZ to t1 + fallthrough to k + 1
   - "SWITCH" : AIR_SWITCH with two distinct targets {t1, t2} *)

ValidBlockExit(k) ==
    { [kind |-> "RET", t1 |-> 0, t2 |-> 0] }
    \cup (IF k + 1 < NB THEN { [kind |-> "NEXT", t1 |-> k + 1, t2 |-> 0] } ELSE {})
    \cup { [kind |-> "JMP", t1 |-> t, t2 |-> 0] : t \in Blocks }
    \cup (IF k + 1 < NB
          THEN { [kind |-> "JNZ", t1 |-> t, t2 |-> 0] : t \in Blocks }
          ELSE {})
    \cup { [kind |-> "SWITCH", t1 |-> p[1], t2 |-> p[2]]
           : p \in { <<a, b>> \in Blocks \X Blocks : a < b } }

OutgoingTargets(k, e) ==
    CASE e.kind = "RET"    -> {}
      [] e.kind = "NEXT"   -> { k + 1 }
      [] e.kind = "JMP"    -> { e.t1 }
      [] e.kind = "JNZ"    -> { e.t1, k + 1 }
      [] e.kind = "SWITCH" -> { e.t1, e.t2 }

ExplicitTargets(e) ==
    CASE e.kind = "RET"    -> {}
      [] e.kind = "NEXT"   -> {}
      [] e.kind = "JMP"    -> { e.t1 }
      [] e.kind = "JNZ"    -> { e.t1 }
      [] e.kind = "SWITCH" -> { e.t1, e.t2 }

MaxSet(S) == CHOOSE x \in S : \A y \in S : x >= y

(* Exact pure functional translation of structured_loops() from vendor/air/src/wasm.c.
   Returns [ok |-> BOOLEAN, regions |-> ...]. *)
StructuredLoops(cfg) ==
    LET
        (* Pass 1: compute end[h] for each loop header h \in 0..NB-1 and root end[NB]=NB. *)
        EndOf(h) ==
            IF h = Root THEN NB
            ELSE LET backSources == { k \in Blocks : \E t \in ExplicitTargets(cfg[k]) : t = h /\ t <= k }
                 IN IF backSources = {} THEN 0 ELSE MaxSet(backSources) + 1

        ends == [ i \in 0..NB |-> EndOf(i) ]

        (* Pass 2: compute parent[k], labels[owner], closes[k], and check crossing intervals. *)
        Step2[k \in 0..NB] ==
            IF k = 0 THEN
                [ owner |-> Root,
                  parent |-> [ i \in 0..NB |-> Root ],
                  labels |-> [ i \in 0..NB |-> 0 ],
                  closes |-> [ i \in 0..NB |-> 0 ],
                  ok |-> TRUE ]
            ELSE
                LET prev == Step2[k - 1]
                    idx == k - 1
                    (* Pop finished loop owners: while (owner != root && end[owner] == idx) owner = parent[owner] *)
                    PopOwner[o \in 0..NB] ==
                        IF o /= Root /\ ends[o] = idx THEN PopOwner[prev.parent[o]] ELSE o
                    own == PopOwner[prev.owner]
                    par == [ prev.parent EXCEPT ![idx] = own ]
                    lbl == IF idx > 0 THEN [ prev.labels EXCEPT ![own] = @ + 1 ] ELSE prev.labels
                    crossing == (ends[idx] > 0) /\ (ends[idx] > ends[own])
                    cls == IF ends[idx] > 0 /\ ~crossing
                           THEN [ prev.closes EXCEPT ![ends[idx] - 1] = @ + 1 ]
                           ELSE prev.closes
                    nextOwn == IF ends[idx] > 0 /\ ~crossing THEN idx ELSE own
                IN [ owner |-> nextOwn,
                     parent |-> par,
                     labels |-> lbl,
                     closes |-> cls,
                     ok |-> prev.ok /\ ~crossing ]

        p2 == Step2[NB]

        (* Pass 3: side-entry check + forward_level / loop_level / active assignment. *)
        SideEntryFree ==
            \A k \in Blocks :
                \A dst \in ExplicitTargets(cfg[k]) :
                    dst > k =>
                        LET landing == p2.parent[dst]
                        IN landing = Root \/ k >= landing

        Step3[k \in 0..NB] ==
            IF k = 0 THEN
                [ open |-> p2.labels[Root],
                  fwd |-> [ i \in Blocks |-> 0 ],
                  loop |-> [ i \in Blocks |-> 0 ],
                  active |-> [ i \in Blocks |-> 0 ] ]
            ELSE
                LET prev == Step3[k - 1]
                    idx == k - 1
                    o1 == IF idx > 0 THEN prev.open - 1 ELSE prev.open
                    fwd_k == IF idx > 0 THEN prev.open ELSE 0
                    o2 == IF ends[idx] > 0 THEN o1 + 1 ELSE o1
                    loop_k == IF ends[idx] > 0 THEN o2 ELSE 0
                    o3 == IF ends[idx] > 0 THEN o2 + p2.labels[idx] ELSE o2
                    act_k == o3
                    o4 == o3 - p2.closes[idx]
                IN [ open |-> o4,
                     fwd |-> [ prev.fwd EXCEPT ![idx] = fwd_k ],
                     loop |-> [ prev.loop EXCEPT ![idx] = loop_k ],
                     active |-> [ prev.active EXCEPT ![idx] = act_k ] ]

        p3 == Step3[NB]
    IN [ ok |-> p2.ok /\ SideEntryFree,
         ends |-> ends,
         parent |-> p2.parent,
         labels |-> p2.labels,
         closes |-> p2.closes,
         fwd |-> p3.fwd,
         loop |-> p3.loop,
         active |-> p3.active ]

BranchDepth(reg, k, dst) ==
    reg.active[k] - (IF dst <= k THEN reg.loop[dst] ELSE reg.fwd[dst])

(* Constructive WASM structured control-flow label stack simulator.
   Matches emit in vendor/air/src/wasm.c lines 1218-1325. *)
ChildrenOf(reg, own, after) ==
    { j \in Blocks : j > after /\ reg.parent[j] = own }

RECURSIVE PushBlocks(_, _, _)
PushBlocks(stk, targets, maxIdx) ==
    IF targets = {} THEN stk
    ELSE LET m == MaxSet(targets)
         IN PushBlocks(Append(stk, [kind |-> "BLK", target |-> m]),
                       targets \ {m}, maxIdx)

RECURSIVE PopN(_, _)
PopN(stk, cnt) ==
    IF cnt = 0 THEN stk
    ELSE PopN(SubSeq(stk, 1, Len(stk) - 1), cnt - 1)

CheckWasmStack(cfg, reg) ==
    LET
        Step[k \in 0..NB] ==
            IF k = 0 THEN
                [ stk |-> PushBlocks(<<>>, { j \in Blocks : j > 0 /\ reg.parent[j] = Root }, NB),
                  ok |-> TRUE ]
            ELSE
                LET prev == Step[k - 1]
                    idx == k - 1
                    (* Open loop + its forward landing blocks *)
                    s1 == IF reg.ends[idx] > 0
                          THEN PushBlocks(Append(prev.stk, [kind |-> "LOOP", target |-> idx]),
                                          { j \in Blocks : j > idx /\ reg.parent[j] = idx }, NB)
                          ELSE prev.stk
                    (* Verify active depth matches WASM label stack height *)
                    depthOk == Len(s1) = reg.active[idx]
                    (* Verify every branch target lands on the exact expected label! *)
                    targets == IF cfg[idx].kind = "SWITCH"
                               THEN OutgoingTargets(idx, cfg[idx])
                               ELSE { t \in ExplicitTargets(cfg[idx]) : t /= idx + 1 }
                    branchOk ==
                        \A dst \in targets :
                            LET d == BranchDepth(reg, idx, dst)
                                pos == Len(s1) - d
                            IN /\ d >= 0
                               /\ pos >= 1
                               /\ pos <= Len(s1)
                               /\ IF dst <= idx
                                  THEN s1[pos] = [kind |-> "LOOP", target |-> dst]
                                  ELSE s1[pos] = [kind |-> "BLK", target |-> dst]
                    (* Close loops ending at idx *)
                    c == reg.closes[idx]
                    closeOk == c <= Len(s1) /\
                               \A i \in 1..c :
                                   s1[Len(s1) - i + 1].kind = "LOOP" /\
                                   reg.ends[s1[Len(s1) - i + 1].target] = idx + 1
                    s2 == PopN(s1, c)
                    (* Close forward block for idx + 1 *)
                    blkOk == IF idx + 1 < NB
                             THEN Len(s2) >= 1 /\ s2[Len(s2)] = [kind |-> "BLK", target |-> idx + 1]
                             ELSE TRUE
                    s3 == IF idx + 1 < NB THEN PopN(s2, 1) ELSE s2
                IN [ stk |-> s3,
                     ok |-> prev.ok /\ depthOk /\ branchOk /\ closeOk /\ blkOk ]
        res == Step[NB]
    IN res.ok /\ Len(res.stk) = 0

(* ---- Part B: wasm_match_mem_offset soundness ----
   Every parameter is extracted from vendor/air/src/wasm.c by
   scripts/gen-tla-bindings.py into tests/specs/GeneratedBindings.tla:
     WORD         : address word bits (memory64 addresses are uint64_t)
     INT32_MAX_M  : bits of INT32_MAX, the largest foldable constant offset
     GUARD        : largest memory access width (the 8-byte shadow granule)
     MEM_LIMIT    : log2 of the memory64 address-space bound (8 GiB)

   The exhaustive enumeration below is a scaled instance: it treats the
   address space as 0..WORD-1 so TLC can afford to check the case split.
   RealBoundsOk separately checks the bit-level side conditions with the
   real wasm.c numbers, so the source anchors are not just labels. *)
WORD == AIR_WASM_WORD_BITS
INT32_MAX_M == AIR_WASM_INT32_MAX_BITS
GUARD == AIR_WASM_MAX_ACCESS
MEM_LIMIT == AIR_WASM_MAX_MEM_BITS

\* Upper bound of the scaled instance's valid window.  This is a model
\* parameter (WORD - 2*GUARD = 48), not a source constant; it keeps the
\* wraparound counterexample reachable inside the 6-bit toy word.
ToyWindow == WORD - 2 * GUARD

MatchMemOffsetOk(isFrame, base, imm) ==
    \/ (isFrame /\ base >= GUARD /\ base + INT32_MAX_M < ToyWindow /\ imm <= INT32_MAX_M)
    \/ (~isFrame /\ imm < GUARD)

MemOffsetSound ==
    \A isFrame \in BOOLEAN :
        \A base \in 0..(WORD - 1) :
            \A imm \in 0..(WORD - 1) :
                LET wrap == (base + imm) % WORD
                    unbounded == base + imm
                IN (MatchMemOffsetOk(isFrame, base, imm) /\ wrap >= GUARD /\ wrap < ToyWindow)
                   => (unbounded = wrap)

MemOffsetCounterexampleExists ==
    \E base \in 0..(WORD - 1) :
        \E imm \in GUARD..(WORD - 1) :
            LET wrap == (base + imm) % WORD
                unbounded == base + imm
            IN wrap >= GUARD /\ wrap < ToyWindow /\ unbounded >= ToyWindow

\* Real (unscaled) obligations with the wasm.c numbers.  TLC only has 32-bit
\* arithmetic, so the model checks the equivalent exponent relations; the
\* exact big-integer forms are checked by tests/specs/check_constants.py:
\*   2^MEM_LIMIT + 2^INT32_MAX_M <= 2^WORD     (frame fold cannot wrap)
\*   2^WORD - 2^INT32_MAX_M >= 2^MEM_LIMIT     (negative base misses the window)
\*   2^GUARD <= 2^MEM_LIMIT                   (NULL guard below memory bound)
\* For powers of two these reduce to the comparisons below.
RealBoundsOk ==
    /\ GUARD <= MEM_LIMIT
    /\ MEM_LIMIT < WORD
    /\ INT32_MAX_M < WORD

(* ---- Part C: AIR_BOUNDS_CHECK 8-byte granule soundness ---- *)
\* Normal shadow values are the access widths; 253 is BC_POISON_FREED
\* (c/mem.c).  WIDTHS comes from wasm.c via GeneratedBindings.
SHADOW_VALS == {0, 1, 2, 3, 4, 5, 6, 7, 8, 253}
WIDTHS == {AIR_WASM_WIDTH_1, AIR_WASM_WIDTH_2, AIR_WASM_WIDTH_4, AIR_WASM_WIDTH_8}

OracleValid(off, width, s0, s1) ==
    \A i \in 0..(width - 1) :
        LET b == off + i
            g == b \div 8
            lane == b % 8
            sg == IF g = 0 THEN s0 ELSE s1
        IN sg \in 1..8 /\ lane < sg

FastPathTraps(off, width, s0, s1) ==
    LET g == off \div 8
        sg == IF g = 0 THEN s0 ELSE s1
        sg_signed == IF sg >= 128 THEN sg - 256 ELSE sg
    IN (off % 8) + width > sg_signed

SlowPathRejects(off, width, s0, s1) ==
    \E i \in 0..(width - 1) :
        LET b == off + i
            g == b \div 8
            lane == b % 8
            sg == IF g = 0 THEN s0 ELSE s1
        IN sg = 253 \/ sg = 0 \/ sg > 8 \/ lane >= sg

BoundsCheckSound ==
    \A off \in 0..15 :
        \A width \in WIDTHS :
            \A s0 \in SHADOW_VALS :
                \A s1 \in SHADOW_VALS :
                    LET valid == OracleValid(off, width, s0, s1)
                        traps == FastPathTraps(off, width, s0, s1)
                        slowBad == SlowPathRejects(off, width, s0, s1)
                    IN /\ (~valid => (traps /\ slowBad))
                       /\ (valid => (~traps \/ ~slowBad))
                       /\ (((off % 8) + width <= 8) => (traps <=> ~valid))

(* ---- State Machine enumerating ALL N-block CFGs step-by-step ---- *)
VARIABLES
    step,
    cfg,
    memAndBcChecked

vars == <<step, cfg, memAndBcChecked>>

Init ==
    /\ step = 0
    /\ cfg = [ k \in Blocks |-> [kind |-> "RET", t1 |-> 0, t2 |-> 0] ]
    /\ memAndBcChecked = FALSE

Next ==
    \/ /\ ~memAndBcChecked
       /\ memAndBcChecked' = TRUE
       /\ UNCHANGED <<step, cfg>>
    \/ /\ memAndBcChecked
       /\ step < NB
       /\ \E e \in ValidBlockExit(step) :
            /\ cfg' = [ cfg EXCEPT ![step] = e ]
            /\ step' = step + 1
       /\ UNCHANGED memAndBcChecked
    \/ /\ memAndBcChecked
       /\ step = NB
       /\ UNCHANGED vars

Spec == Init /\ [][Next]_vars

(* Invariant 1: Memory offset folding soundness + counterexample witness,
   plus the real-value side conditions derived from wasm.c *)
Inv_MemOffsetSound ==
    memAndBcChecked => (MemOffsetSound /\ MemOffsetCounterexampleExists /\ RealBoundsOk)

(* Invariant 2: AIR_BOUNDS_CHECK fast/slow path exactness *)
Inv_BoundsCheckSound ==
    memAndBcChecked => BoundsCheckSound

(* Invariant 3: Whenever structured_loops() accepts a CFG, there are zero crossing
   intervals, zero side entries, exact active depths, and exact WASM label stack
   correspondence across all JMP/JNZ/SWITCH edges! *)
Inv_StructuredLoopsSound ==
    (step = NB) =>
        LET reg == StructuredLoops(cfg)
        IN reg.ok =>
            /\ \A h \in Blocks :
                reg.ends[h] > 0 =>
                    \A inner \in Blocks :
                        (h < inner /\ inner < reg.ends[h] /\ reg.ends[inner] > 0) =>
                            reg.ends[inner] <= reg.ends[h]
            /\ \A k \in Blocks :
                \A dst \in ExplicitTargets(cfg[k]) :
                    dst > k => (reg.parent[dst] = Root \/ k >= reg.parent[dst])
            /\ CheckWasmStack(cfg, reg)

=============================================================================
