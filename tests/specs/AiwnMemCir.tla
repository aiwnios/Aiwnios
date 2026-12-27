----------------------------- MODULE AiwnMemCir -----------------------------
EXTENDS Integers, Sequences, FiniteSets, TLC

CONSTANTS
    SLAB_PAGS,   \* Total slab pages (e.g., 8)
    MAX_ORDER,   \* Max buddy order (e.g., 3 -> 2^3 = 8 pages)
    MAX_IDS,     \* Max hash entry IDs (e.g., 4)
    MAX_CIR      \* Max CIR nodes (e.g., 4)

Pow2[k \in 0..MAX_ORDER] == IF k = 0 THEN 1 ELSE 2 * Pow2[k - 1]
MinOrderFor(pags) == CHOOSE k \in 0..MAX_ORDER : Pow2[k] >= pags /\ (k = 0 \/ Pow2[k - 1] < pags)
FloorLog2(n) == CHOOSE k \in 0..MAX_ORDER : Pow2[k] <= n /\ (k = MAX_ORDER \/ Pow2[k + 1] > n)

(* Bitwise XOR on 0..(SLAB_PAGS - 1) for buddy offset calculation *)
BitAt(x, b) == (x \div Pow2[b]) % 2
Xor(a, b) ==
    LET Sum[i \in 0..MAX_ORDER] ==
        IF i = 0 THEN IF BitAt(a, 0) /= BitAt(b, 0) THEN 1 ELSE 0
        ELSE Sum[i - 1] + (IF BitAt(a, i) /= BitAt(b, i) THEN Pow2[i] ELSE 0)
    IN Sum[MAX_ORDER]

(* ========================================================================= *)
(* Subsystem 1: Buddy Slab Allocator (c/mem.c:526-644)                       *)
(* ========================================================================= *)
(* Each active or free block is a record [off, order, pags]:
   - allocated: pags > 0
   - free:      pags = -(order + 1) *)

VARIABLES
    mode,
    \* --- Buddy slab ---
    slabBump,
    slabAlloc,   \* Set of [off, order, pags]
    slabFree,    \* Set of [off, order, pags]
    \* --- CHashTable (c/hash.cc) ---
    htSlots,     \* [t \in {0,1} |-> sequence of [hash, key, id, typ, next]]
    htCap,       \* [t \in {0,1} |-> Nat]
    htCount,     \* [t \in {0,1} |-> Nat]
    htTombs,     \* [t \in {0,1} |-> Nat]
    htNodes,     \* [t \in {0,1} |-> sequence of [id, typ, next]]
    htFreeNode,  \* [t \in {0,1} |-> Nat]
    htEpoch,     \* [t \in {0,1} |-> Nat]
    htTypeMask,  \* [t \in {0,1} |-> SUBSET {1, 2}]
    htNextId,    \* Next fresh entry id
    htRef,       \* [t \in {0,1} |-> [k \in {"k1","k2","k3"} |-> Seq([id, typ])]]
    \* --- CIRArray (c/cir.c + Src/CompilerA.HH) ---
    cirActive,   \* BOOLEAN (TRUE when cc->ir != NULL)
    cirBorrowed, \* BOOLEAN (in borrowed_set)
    cirN,        \* highest allocated node index (0..MAX_CIR)
    cirLive,     \* SUBSET (0..MAX_CIR)
    cirNext,     \* [i \in 0..MAX_CIR |-> 0..MAX_CIR]
    cirPrev,     \* [i \in 0..MAX_CIR |-> 0..MAX_CIR]
    cirOrderPos, \* [i \in 0..MAX_CIR |-> -1..MAX_CIR]
    cirOrder,    \* Seq(0..MAX_CIR)
    cirOrderFresh, \* BOOLEAN
    cirArrPool,  \* Nat (0..2)
    cirChunks,   \* Nat (chunks owned by active array)
    cirChunkPool,\* Nat (chunks in recycling pool)
    cirTotalChunks \* Nat (total chunks currently allocated from OS)

vars == <<mode, slabBump, slabAlloc, slabFree,
          htSlots, htCap, htCount, htTombs, htNodes, htFreeNode, htEpoch, htTypeMask, htNextId, htRef,
          cirActive, cirBorrowed, cirN, cirLive, cirNext, cirPrev, cirOrderPos, cirOrder, cirOrderFresh,
          cirArrPool, cirChunks, cirChunkPool, cirTotalChunks>>

(* ---- Buddy helpers ---- *)
FreeAtOrder(k) == { b \in slabFree : b.order = k }

MinNonEmptyOrder(k) ==
    LET avail == { m \in k..MAX_ORDER : FreeAtOrder(m) /= {} }
    IN IF avail = {} THEN -1 ELSE CHOOSE m \in avail : \A x \in avail : m <= x

(* Split block b of order m down to order k, parking upper halves on free lists. *)
RECURSIVE SplitDown(_, _, _, _)
SplitDown(off, m, k, fset) ==
    IF m = k THEN fset
    ELSE LET half == Pow2[m - 1]
             up == [off |-> off + half, order |-> m - 1, pags |-> -m]
         IN SplitDown(off, m - 1, k, fset \cup {up})

(* Park alignment-gap pages [cur, aligned) as maximal aligned power-of-2 buddies. *)
RECURSIVE ParkGap(_, _, _)
ParkGap(cur, aligned, fset) ==
    IF cur >= aligned THEN fset
    ELSE LET gap == aligned - cur
             gj == CHOOSE j \in 0..MAX_ORDER :
                     /\ Pow2[j] <= gap
                     /\ (cur % Pow2[j]) = 0
                     /\ \A j2 \in (j + 1)..MAX_ORDER :
                           ~(Pow2[j2] <= gap /\ (cur % Pow2[j2]) = 0)
             gblk == [off |-> cur, order |-> gj, pags |-> -(gj + 1)]
         IN ParkGap(cur + Pow2[gj], aligned, fset \cup {gblk})

SlabCarve(pags) ==
    /\ mode = "BUDDY"
    /\ LET k == MinOrderFor(pags)
           v == Pow2[k]
           m == MinNonEmptyOrder(k)
       IN IF m /= -1 THEN
            \E b \in FreeAtOrder(m) :
                LET f1 == slabFree \ {b}
                    f2 == SplitDown(b.off, m, k, f1)
                    nb == [off |-> b.off, order |-> k, pags |-> pags]
                IN /\ slabFree' = f2
                   /\ slabAlloc' = slabAlloc \cup {nb}
                   /\ UNCHANGED slabBump
          ELSE
            LET aligned == ((slabBump + v - 1) \div v) * v
            IN /\ aligned + v <= SLAB_PAGS
               /\ slabFree' = ParkGap(slabBump, aligned, slabFree)
               /\ slabAlloc' = slabAlloc \cup {[off |-> aligned, order |-> k, pags |-> pags]}
               /\ slabBump' = aligned + v
    /\ UNCHANGED <<mode, htSlots, htCap, htCount, htTombs, htNodes, htFreeNode, htEpoch, htTypeMask, htNextId, htRef,
                 cirActive, cirBorrowed, cirN, cirLive, cirNext, cirPrev, cirOrderPos, cirOrder, cirOrderFresh,
                 cirArrPool, cirChunks, cirChunkPool, cirTotalChunks>>

(* Recursive XOR-coalesce matching c/mem.c:615-644 *)
RECURSIVE Coalesce(_, _, _)
Coalesce(off, k, fset) ==
    IF k >= MAX_ORDER THEN [off |-> off, k |-> k, fset |-> fset]
    ELSE LET boff == Xor(off, Pow2[k])
             matches == { b \in fset : b.off = boff /\ b.order = k /\ b.pags = -(k + 1) }
         IN IF boff + Pow2[k] <= slabBump /\ matches /= {}
            THEN LET buddy == CHOOSE b \in matches : TRUE
                     newOff == IF boff < off THEN boff ELSE off
                 IN Coalesce(newOff, k + 1, fset \ {buddy})
            ELSE [off |-> off, k |-> k, fset |-> fset]

SlabRelease(blk) ==
    /\ mode = "BUDDY"
    /\ blk \in slabAlloc
    /\ LET res == Coalesce(blk.off, blk.order, slabFree)
           merged == [off |-> res.off, order |-> res.k, pags |-> -(res.k + 1)]
       IN /\ slabAlloc' = slabAlloc \ {blk}
          /\ slabFree' = res.fset \cup {merged}
          /\ UNCHANGED slabBump
    /\ UNCHANGED <<mode, htSlots, htCap, htCount, htTombs, htNodes, htFreeNode, htEpoch, htTypeMask, htNextId, htRef,
                 cirActive, cirBorrowed, cirN, cirLive, cirNext, cirPrev, cirOrderPos, cirOrder, cirOrderFresh,
                 cirArrPool, cirChunks, cirChunkPool, cirTotalChunks>>

(* ========================================================================= *)
(* Subsystem 2: CHashTable (c/hash.cc)                                       *)
(* ========================================================================= *)
HtKeys == {"k1", "k2", "k3"}
\* Deliberate hash collision between k1 and k2 (both -> bucket 0), k3 -> bucket 1.
HtHash(k) == CASE k = "k1" -> 2 [] k = "k2" -> 6 [] k = "k3" -> 3
EmptySlot == [hash |-> 0, key |-> "none", id |-> 0, typ |-> 0, next |-> 0]

HtRehash(slots, oldCap, newCap) ==
    LET liveIdxs == { i \in 1..oldCap : slots[i].hash >= 2 }
        RECURSIVE InsertAll(_, _)
        InsertAll(rem, ns) ==
            IF rem = {} THEN ns
            ELSE LET i == CHOOSE x \in rem : TRUE
                     sl == slots[i]
                     start == (sl.hash % newCap) + 1
                     RECURSIVE ProbeEmpty(_)
                     ProbeEmpty(p) == IF ns[p].hash = 0 THEN p ELSE ProbeEmpty(((p) % newCap) + 1)
                     dst == ProbeEmpty(start)
                 IN InsertAll(rem \ {i}, [ns EXCEPT ![dst] = sl])
    IN InsertAll(liveIdxs, [ j \in 1..newCap |-> EmptySlot ])

HtProbeInsert(slots, cap, tombs, count, hv, k, id, typ, nodes, freeNode) ==
    LET start == (hv % cap) + 1
        RECURSIVE Scan(_, _)
        Scan(idx, firstTomb) ==
            LET sl == slots[idx]
            IN IF sl.hash = 0 THEN
                 LET dst == IF firstTomb /= 0 THEN firstTomb ELSE idx
                     nt == IF firstTomb /= 0 THEN tombs - 1 ELSE tombs
                     nsl == [hash |-> hv, key |-> k, id |-> id, typ |-> typ, next |-> 0]
                 IN [ slots |-> [slots EXCEPT ![dst] = nsl],
                      count |-> count + 1,
                      tombs |-> nt,
                      nodes |-> nodes,
                      freeNode |-> freeNode ]
               ELSE IF sl.hash = 1 THEN
                 LET ft == IF firstTomb = 0 THEN idx ELSE firstTomb
                 IN Scan((idx % cap) + 1, ft)
               ELSE IF sl.hash = hv /\ sl.key = k THEN
                 IF freeNode /= 0 THEN
                   LET ni == freeNode
                       nf == nodes[ni].next
                       nn == [nodes EXCEPT ![ni] = [id |-> sl.id, typ |-> sl.typ, next |-> sl.next]]
                       nsl == [sl EXCEPT !.id = id, !.typ = typ, !.next = ni]
                   IN [ slots |-> [slots EXCEPT ![idx] = nsl],
                        count |-> count, tombs |-> tombs, nodes |-> nn, freeNode |-> nf ]
                 ELSE
                   LET ni == Len(nodes) + 1
                       nn == Append(nodes, [id |-> sl.id, typ |-> sl.typ, next |-> sl.next])
                       nsl == [sl EXCEPT !.id = id, !.typ = typ, !.next = ni]
                   IN [ slots |-> [slots EXCEPT ![idx] = nsl],
                        count |-> count, tombs |-> tombs, nodes |-> nn, freeNode |-> 0 ]
               ELSE Scan((idx % cap) + 1, firstTomb)
    IN Scan(start, 0)

HashAddAction(t, k, typ) ==
    /\ mode = "HASH"
    /\ htNextId <= MAX_IDS
    /\ LET cap0 == htCap[t]
           cnt0 == htCount[t]
           tmb0 == htTombs[t]
           sl0 == htSlots[t]
           needRehash == ((cnt0 + tmb0 + 1) * 5 >= cap0 * 3)
           cap1 == IF needRehash THEN (IF cnt0 * 5 >= cap0 * 2 THEN cap0 * 2 ELSE cap0) ELSE cap0
           sl1 == IF needRehash THEN HtRehash(sl0, cap0, cap1) ELSE sl0
           tmb1 == IF needRehash THEN 0 ELSE tmb0
           hv == HtHash(k)
           res == HtProbeInsert(sl1, cap1, tmb1, cnt0, hv, k, htNextId, typ, htNodes[t], htFreeNode[t])
       IN /\ cap1 <= 8
          /\ htSlots' = [htSlots EXCEPT ![t] = res.slots]
          /\ htCap' = [htCap EXCEPT ![t] = cap1]
          /\ htCount' = [htCount EXCEPT ![t] = res.count]
          /\ htTombs' = [htTombs EXCEPT ![t] = res.tombs]
          /\ htNodes' = [htNodes EXCEPT ![t] = res.nodes]
          /\ htFreeNode' = [htFreeNode EXCEPT ![t] = res.freeNode]
          /\ htEpoch' = [htEpoch EXCEPT ![t] = @ + 1]
          /\ htTypeMask' = [htTypeMask EXCEPT ![t] = @ \cup {typ}]
          /\ htNextId' = htNextId + 1
          /\ htRef' = [htRef EXCEPT ![t][k] = <<[id |-> htNextId, typ |-> typ]>> \o @]
    /\ UNCHANGED <<mode, slabBump, slabAlloc, slabFree,
                 cirActive, cirBorrowed, cirN, cirLive, cirNext, cirPrev, cirOrderPos, cirOrder, cirOrderFresh,
                 cirArrPool, cirChunks, cirChunkPool, cirTotalChunks>>

HtRemoveFromSlot(sl, targetId, nodes, freeNode) ==
    LET RECURSIVE PopHead(_, _, _)
        PopHead(curSl, nds, fn) ==
            IF curSl.id = targetId THEN
              IF curSl.next /= 0 THEN
                LET ni == curSl.next
                    nd == nds[ni]
                IN PopHead([curSl EXCEPT !.id = nd.id, !.typ = nd.typ, !.next = nd.next],
                           [nds EXCEPT ![ni] = [id |-> 0, typ |-> 0, next |-> fn]], ni)
              ELSE <<[curSl EXCEPT !.id = 0], nds, fn>>
            ELSE <<curSl, nds, fn>>
        r1 == PopHead(sl, nodes, freeNode)
        s1 == r1[1]
        n1 == r1[2]
        fn1 == r1[3]
        (* Clean remaining matching nodes in chain starting from s1.next *)
        RECURSIVE CleanChain(_, _, _)
        CleanChain(idx, nds, fn) ==
            IF idx = 0 THEN [head |-> 0, nodes |-> nds, freeNode |-> fn]
            ELSE LET nd == nds[idx]
                     rest == CleanChain(nd.next, nds, fn)
                 IN IF nd.id = targetId THEN
                      [head |-> rest.head,
                       nodes |-> [rest.nodes EXCEPT ![idx] = [id |-> 0, typ |-> 0, next |-> rest.freeNode]],
                       freeNode |-> idx]
                    ELSE
                      [head |-> idx,
                       nodes |-> [rest.nodes EXCEPT ![idx].next = rest.head],
                       freeNode |-> rest.freeNode]
        r2 == CleanChain(s1.next, n1, fn1)
        s2 == [s1 EXCEPT !.next = r2.head]
    IN [sl |-> s2, nodes |-> r2.nodes, freeNode |-> r2.freeNode]

HashRemoveAction(t, k, targetId) ==
    /\ mode = "HASH"
    /\ htCount[t] > 0
    /\ LET cap == htCap[t]
           sl0 == htSlots[t]
           hv == HtHash(k)
           start == (hv % cap) + 1
           RECURSIVE ProbeRem(_)
           ProbeRem(idx) ==
               IF sl0[idx].hash = 0 THEN 0
               ELSE IF sl0[idx].hash = hv /\ sl0[idx].key = k THEN idx
               ELSE ProbeRem((idx % cap) + 1)
           found == ProbeRem(start)
       IN /\ found /= 0
          /\ LET r == HtRemoveFromSlot(sl0[found], targetId, htNodes[t], htFreeNode[t])
                 becameEmpty == (r.sl.id = 0)
                 finalSl == IF becameEmpty
                            THEN [hash |-> 1, key |-> "none", id |-> 0, typ |-> 0, next |-> 0]
                            ELSE r.sl
             IN /\ htSlots' = [htSlots EXCEPT ![t][found] = finalSl]
                /\ htNodes' = [htNodes EXCEPT ![t] = r.nodes]
                /\ htFreeNode' = [htFreeNode EXCEPT ![t] = r.freeNode]
                /\ htCount' = [htCount EXCEPT ![t] = IF becameEmpty THEN @ - 1 ELSE @]
                /\ htTombs' = [htTombs EXCEPT ![t] = IF becameEmpty THEN @ + 1 ELSE @]
                /\ LET oldSeq == htRef[t][k]
                       RECURSIVE FilterSeq(_)
                       FilterSeq(s) ==
                           IF s = <<>> THEN <<>>
                           ELSE LET rest == FilterSeq(Tail(s))
                                IN IF Head(s).id = targetId THEN rest ELSE <<Head(s)>> \o rest
                   IN htRef' = [htRef EXCEPT ![t][k] = FilterSeq(oldSeq)]
    /\ UNCHANGED <<mode, htCap, htEpoch, htTypeMask, htNextId,
                 slabBump, slabAlloc, slabFree,
                 cirActive, cirBorrowed, cirN, cirLive, cirNext, cirPrev, cirOrderPos, cirOrder, cirOrderFresh,
                 cirArrPool, cirChunks, cirChunkPool, cirTotalChunks>>

(* Exact translation of HashFind across table 0 -> parent table 1 *)
HtMatchSlot(sl, nodes, mask, n) ==
    LET RECURSIVE WalkChain(_, _)
        WalkChain(ni, rem) ==
            IF ni = 0 THEN [found |-> 0, rem |-> rem]
            ELSE LET nd == nodes[ni]
                 IN IF nd.typ \in mask THEN
                      IF rem - 1 <= 0 THEN [found |-> nd.id, rem |-> 0]
                      ELSE WalkChain(nd.next, rem - 1)
                    ELSE WalkChain(nd.next, rem)
    IN IF sl.typ \in mask THEN
         IF n - 1 <= 0 THEN [found |-> sl.id, rem |-> 0]
         ELSE WalkChain(sl.next, n - 1)
       ELSE WalkChain(sl.next, n)

HtFindInTable(t, k, mask, n) ==
    IF ~(mask \cap htTypeMask[t] /= {}) \/ htCount[t] = 0 THEN [found |-> 0, rem |-> n]
    ELSE LET cap == htCap[t]
             hv == HtHash(k)
             start == (hv % cap) + 1
             RECURSIVE Probe(_)
             Probe(idx) ==
                 LET sl == htSlots[t][idx]
                 IN IF sl.hash = 0 THEN [found |-> 0, rem |-> n]
                    ELSE IF sl.hash = hv /\ sl.key = k THEN HtMatchSlot(sl, htNodes[t], mask, n)
                    ELSE Probe((idx % cap) + 1)
         IN Probe(start)

HtFind(t, k, mask, inst) ==
    LET r0 == HtFindInTable(t, k, mask, inst)
    IN IF r0.found /= 0 THEN r0.found
       ELSE IF t = 0 THEN HtFindInTable(1, k, mask, r0.rem).found
       ELSE 0

OracleFind(t, k, mask, inst) ==
    LET seq == IF t = 0 THEN htRef[0][k] \o htRef[1][k] ELSE htRef[1][k]
        RECURSIVE Pick(_, _)
        Pick(s, n) ==
            IF s = <<>> THEN 0
            ELSE IF Head(s).typ \in mask THEN
                   IF n - 1 <= 0 THEN Head(s).id ELSE Pick(Tail(s), n - 1)
                 ELSE Pick(Tail(s), n)
    IN Pick(seq, inst)

(* ========================================================================= *)
(* Subsystem 3: CIRArray (c/cir.c + Src/CompilerA.HH)                        *)
(* ========================================================================= *)
CirInitAction ==
    /\ mode = "CIR"
    /\ ~cirActive
    /\ cirActive' = TRUE
    /\ cirBorrowed' = FALSE
    /\ cirN' = 0
    /\ cirLive' = {0}
    /\ cirNext' = [i \in 0..MAX_CIR |-> 0]
    /\ cirPrev' = [i \in 0..MAX_CIR |-> 0]
    /\ cirOrderPos' = [i \in 0..MAX_CIR |-> IF i = 0 THEN 0 ELSE -1]
    /\ cirOrder' = <<0>>
    /\ cirOrderFresh' = TRUE
    /\ IF cirArrPool > 0 THEN cirArrPool' = cirArrPool - 1 ELSE cirArrPool' = 0
    /\ IF cirChunkPool > 0 THEN
         /\ cirChunkPool' = cirChunkPool - 1
         /\ cirChunks' = 1
         /\ UNCHANGED cirTotalChunks
       ELSE
         /\ cirChunkPool' = 0
         /\ cirChunks' = 1
         /\ cirTotalChunks' = cirTotalChunks + 1
    /\ UNCHANGED <<mode, slabBump, slabAlloc, slabFree,
                 htSlots, htCap, htCount, htTombs, htNodes, htFreeNode, htEpoch, htTypeMask, htNextId, htRef>>

CirNewFrontAction ==
    /\ mode = "CIR"
    /\ cirActive
    /\ cirN < MAX_CIR
    /\ LET idx == cirN + 1
           front == cirNext[0]
       IN /\ cirN' = idx
          /\ cirLive' = cirLive \cup {idx}
          /\ cirOrderPos' = [cirOrderPos EXCEPT ![idx] = -1]
          /\ cirPrev' = (IF front > 0 /\ front <= cirN
                         THEN [cirPrev EXCEPT ![idx] = 0, ![front] = idx]
                         ELSE [cirPrev EXCEPT ![idx] = 0, ![0] = idx])
          /\ cirNext' = [cirNext EXCEPT ![idx] = front, ![0] = idx]
          /\ IF idx = 3 /\ cirChunks = 1 THEN
               IF cirChunkPool > 0 THEN
                 /\ cirChunkPool' = cirChunkPool - 1
                 /\ cirChunks' = 2
                 /\ UNCHANGED cirTotalChunks
               ELSE
                 /\ cirChunkPool' = 0
                 /\ cirChunks' = 2
                 /\ cirTotalChunks' = cirTotalChunks + 1
             ELSE UNCHANGED <<cirChunks, cirChunkPool, cirTotalChunks>>
    /\ UNCHANGED <<mode, cirActive, cirBorrowed, cirOrder, cirOrderFresh, cirArrPool,
                 slabBump, slabAlloc, slabFree,
                 htSlots, htCap, htCount, htTombs, htNodes, htFreeNode, htEpoch, htTypeMask, htNextId, htRef>>

CirNewTailAction ==
    /\ mode = "CIR"
    /\ cirActive
    /\ cirN < MAX_CIR
    /\ LET idx == cirN + 1
           tail == cirPrev[0]
       IN /\ cirN' = idx
          /\ cirLive' = cirLive \cup {idx}
          /\ cirOrderPos' = [cirOrderPos EXCEPT ![idx] = -1]
          /\ cirPrev' = [cirPrev EXCEPT ![idx] = tail, ![0] = idx]
          /\ cirNext' = [cirNext EXCEPT ![idx] = 0, ![tail] = idx]
          /\ IF idx = 3 /\ cirChunks = 1 THEN
               IF cirChunkPool > 0 THEN
                 /\ cirChunkPool' = cirChunkPool - 1
                 /\ cirChunks' = 2
                 /\ UNCHANGED cirTotalChunks
               ELSE
                 /\ cirChunkPool' = 0
                 /\ cirChunks' = 2
                 /\ cirTotalChunks' = cirTotalChunks + 1
             ELSE UNCHANGED <<cirChunks, cirChunkPool, cirTotalChunks>>
    /\ UNCHANGED <<mode, cirActive, cirBorrowed, cirOrder, cirOrderFresh, cirArrPool,
                 slabBump, slabAlloc, slabFree,
                 htSlots, htCap, htCount, htTombs, htNodes, htFreeNode, htEpoch, htTypeMask, htNextId, htRef>>

CirEmitAction(i) ==
    /\ mode = "CIR"
    /\ cirActive
    /\ i \in (cirLive \ {0})
    /\ cirOrderPos[i] < 0
    /\ cirOrderPos' = [cirOrderPos EXCEPT ![i] = 1]
    /\ cirOrderFresh' = FALSE
    /\ UNCHANGED <<mode, cirActive, cirBorrowed, cirN, cirLive, cirNext, cirPrev, cirOrder,
                 cirArrPool, cirChunks, cirChunkPool, cirTotalChunks,
                 slabBump, slabAlloc, slabFree,
                 htSlots, htCap, htCount, htTombs, htNodes, htFreeNode, htEpoch, htTypeMask, htNextId, htRef>>

CirRemoveAction(i) ==
    /\ mode = "CIR"
    /\ cirActive
    /\ i \in (cirLive \ {0})
    /\ LET p == cirPrev[i]
           nx == cirNext[i]
       IN /\ cirNext' = [cirNext EXCEPT ![p] = nx]
          /\ cirPrev' = [cirPrev EXCEPT ![nx] = p]
          /\ cirLive' = cirLive \ {i}
          /\ cirOrderPos' = [cirOrderPos EXCEPT ![i] = -1]
          /\ cirOrderFresh' = FALSE
    /\ UNCHANGED <<mode, cirActive, cirBorrowed, cirN, cirOrder, cirArrPool, cirChunks, cirChunkPool, cirTotalChunks,
                 slabBump, slabAlloc, slabFree,
                 htSlots, htCap, htCount, htTombs, htNodes, htFreeNode, htEpoch, htTypeMask, htNextId, htRef>>

CirRebuildOrderAction ==
    /\ mode = "CIR"
    /\ cirActive
    /\ LET RECURSIVE Walk(_, _, _, _)
           Walk(cur, pos, ord, opos) ==
               IF cur = 0 \/ ~(cur \in cirLive) THEN [ord |-> ord, opos |-> opos]
               ELSE IF cirOrderPos[cur] >= 0 THEN
                      Walk(cirPrev[cur], pos + 1, Append(ord, cur), [opos EXCEPT ![cur] = pos])
                    ELSE
                      Walk(cirPrev[cur], pos, ord, opos)
           r == Walk(cirPrev[0], 1, <<0>>, [cirOrderPos EXCEPT ![0] = 0])
       IN /\ cirOrder' = r.ord
          /\ cirOrderPos' = r.opos
          /\ cirOrderFresh' = TRUE
    /\ UNCHANGED <<mode, cirActive, cirBorrowed, cirN, cirLive, cirNext, cirPrev,
                 cirArrPool, cirChunks, cirChunkPool, cirTotalChunks,
                 slabBump, slabAlloc, slabFree,
                 htSlots, htCap, htCount, htTombs, htNodes, htFreeNode, htEpoch, htTypeMask, htNextId, htRef>>

CirBorrowAction ==
    /\ mode = "CIR"
    /\ cirActive
    /\ ~cirBorrowed
    /\ cirBorrowed' = TRUE
    /\ UNCHANGED <<mode, cirActive, cirN, cirLive, cirNext, cirPrev, cirOrderPos, cirOrder, cirOrderFresh,
                 cirArrPool, cirChunks, cirChunkPool, cirTotalChunks,
                 slabBump, slabAlloc, slabFree,
                 htSlots, htCap, htCount, htTombs, htNodes, htFreeNode, htEpoch, htTypeMask, htNextId, htRef>>

CirDelAction ==
    /\ mode = "CIR"
    /\ cirActive
    /\ IF cirBorrowed THEN
         \* Borrowed array is NOT freed by CIR_Del (kept for CirFreeAll,
         \* which releases its cirChunks externally).
         /\ cirActive' = FALSE
         /\ cirTotalChunks' = cirTotalChunks - cirChunks
         /\ cirChunks' = 0
         /\ UNCHANGED <<cirChunkPool, cirArrPool, cirN, cirLive>>
       ELSE
         /\ cirActive' = FALSE
         /\ LET room == 4 - cirChunkPool
                pooled == IF cirChunks <= room THEN cirChunks ELSE room
                freed == cirChunks - pooled
            IN /\ cirChunkPool' = cirChunkPool + pooled
               /\ cirTotalChunks' = cirTotalChunks - freed
         /\ cirChunks' = 0
         /\ cirN' = 0
         /\ cirLive' = {}
         /\ cirArrPool' = IF cirArrPool < 2 THEN cirArrPool + 1 ELSE 2
    /\ UNCHANGED <<mode, cirBorrowed, cirNext, cirPrev, cirOrderPos, cirOrder, cirOrderFresh,
                 slabBump, slabAlloc, slabFree,
                 htSlots, htCap, htCount, htTombs, htNodes, htFreeNode, htEpoch, htTypeMask, htNextId, htRef>>

(* ========================================================================= *)
(* Init & Next                                                               *)
(* ========================================================================= *)
Init ==
    /\ mode \in {"BUDDY", "HASH", "CIR"}
    /\ slabBump = 0
    /\ slabAlloc = {}
    /\ slabFree = {}
    /\ htCap = [t \in {0, 1} |-> 4]
    /\ htSlots = [t \in {0, 1} |-> [i \in 1..4 |-> EmptySlot]]
    /\ htCount = [t \in {0, 1} |-> 0]
    /\ htTombs = [t \in {0, 1} |-> 0]
    /\ htNodes = [t \in {0, 1} |-> <<>>]
    /\ htFreeNode = [t \in {0, 1} |-> 0]
    /\ htEpoch = [t \in {0, 1} |-> 1]
    /\ htTypeMask = [t \in {0, 1} |-> {}]
    /\ htNextId = 1
    /\ htRef = [t \in {0, 1} |-> [k \in HtKeys |-> <<>>]]
    /\ cirActive = FALSE
    /\ cirBorrowed = FALSE
    /\ cirN = 0
    /\ cirLive = {}
    /\ cirNext = [i \in 0..MAX_CIR |-> 0]
    /\ cirPrev = [i \in 0..MAX_CIR |-> 0]
    /\ cirOrderPos = [i \in 0..MAX_CIR |-> -1]
    /\ cirOrder = <<>>
    /\ cirOrderFresh = TRUE
    /\ cirArrPool = 0
    /\ cirChunks = 0
    /\ cirChunkPool = 0
    /\ cirTotalChunks = 0

Next ==
    \/ (\E p \in 1..SLAB_PAGS : SlabCarve(p))
    \/ (\E b \in slabAlloc : SlabRelease(b))
    \/ (\E t \in {0, 1}, k \in HtKeys, typ \in {1, 2} : HashAddAction(t, k, typ))
    \/ (\E t \in {0, 1}, k \in HtKeys, id \in 1..MAX_IDS : HashRemoveAction(t, k, id))
    \/ CirInitAction
    \/ CirNewFrontAction
    \/ CirNewTailAction
    \/ (\E i \in 1..MAX_CIR : CirEmitAction(i))
    \/ (\E i \in 1..MAX_CIR : CirRemoveAction(i))
    \/ CirRebuildOrderAction
    \/ CirBorrowAction
    \/ CirDelAction
    \/ (mode = "HASH" /\ htNextId > MAX_IDS /\ htCount[0] = 0 /\ htCount[1] = 0 /\ UNCHANGED vars)

Spec == Init /\ [][Next]_vars

(* ========================================================================= *)
(* Invariants                                                                *)
(* ========================================================================= *)
RECURSIVE SumSizes(_)
SumSizes(S) ==
    IF S = {} THEN 0
    ELSE LET b == CHOOSE x \in S : TRUE
         IN Pow2[b.order] + SumSizes(S \ {b})

Inv_BuddySlab ==
    mode = "BUDDY" =>
        LET all == slabAlloc \cup slabFree
        IN /\ SumSizes(slabAlloc) + SumSizes(slabFree) = slabBump
           /\ slabBump <= SLAB_PAGS
           /\ \A b \in all :
                /\ b.off >= 0
                /\ b.off + Pow2[b.order] <= slabBump
                /\ (b.off % Pow2[b.order]) = 0
           /\ \A b \in slabAlloc : b.pags > 0 /\ b.pags <= Pow2[b.order]
           /\ \A b \in slabFree : b.pags = -(b.order + 1)
           /\ \A b1 \in all, b2 \in all :
                b1 /= b2 =>
                    (b1.off + Pow2[b1.order] <= b2.off \/ b2.off + Pow2[b2.order] <= b1.off)

(* Note: c/mem.c:591-596 parks alignment-gap pages directly onto free[gj]
   without XOR-coalescing against previously freed buddies below bump, so
   adjacent free buddies [0,1) and [1,2) can remain unmerged on free[0]. *)
Inv_BuddyNoUnmerged ==
    mode = "BUDDY" =>
        \A b1 \in slabFree, b2 \in slabFree :
            (b1 /= b2 /\ b1.order = b2.order /\ b1.order < MAX_ORDER) =>
                b2.off /= Xor(b1.off, Pow2[b1.order])

Inv_HashTable ==
    mode = "HASH" =>
        /\ \A t \in {0, 1} :
            LET liveIdxs == { i \in 1..htCap[t] : htSlots[t][i].hash >= 2 }
                tombIdxs == { i \in 1..htCap[t] : htSlots[t][i].hash = 1 }
                emptyIdxs == { i \in 1..htCap[t] : htSlots[t][i].hash = 0 }
                RECURSIVE CollectChain(_, _)
                CollectChain(ni, seen) ==
                    IF ni = 0 THEN [ok |-> TRUE, set |-> seen]
                    ELSE IF ni \in seen \/ ni < 1 \/ ni > Len(htNodes[t]) THEN [ok |-> FALSE, set |-> seen]
                    ELSE CollectChain(htNodes[t][ni].next, seen \cup {ni})
                freeChain == CollectChain(htFreeNode[t], {})
                slotChains == [ i \in liveIdxs |-> CollectChain(htSlots[t][i].next, {}) ]
                allUsedNodes == UNION { slotChains[i].set : i \in liveIdxs }
            IN /\ htCount[t] = Cardinality(liveIdxs)
               /\ htTombs[t] = Cardinality(tombIdxs)
               /\ Cardinality(emptyIdxs) >= 1
               /\ freeChain.ok
               /\ \A i \in liveIdxs : slotChains[i].ok
               /\ (freeChain.set \cap allUsedNodes) = {}
               /\ (freeChain.set \cup allUsedNodes) = (1..Len(htNodes[t]))
               /\ \A i \in liveIdxs, j \in liveIdxs :
                    i /= j =>
                        /\ htSlots[t][i].key /= htSlots[t][j].key
                        /\ (slotChains[i].set \cap slotChains[j].set) = {}
        /\ \A t \in {0, 1}, k \in HtKeys :
            \A i \in 1..Len(htRef[t][k]) : htRef[t][k][i].typ \in htTypeMask[t]
        /\ \A t \in {0, 1}, k \in HtKeys, mask \in {{1}, {2}, {1, 2}}, inst \in 1..3 :
            HtFind(t, k, mask, inst) = OracleFind(t, k, mask, inst)

Inv_CirArray ==
    mode = "CIR" =>
        /\ cirChunks + cirChunkPool = cirTotalChunks
        /\ (cirActive =>
            /\ 0 \in cirLive
            /\ \A x \in cirLive :
                /\ cirNext[cirPrev[x]] = x
                /\ cirPrev[cirNext[x]] = x
                /\ cirNext[x] \in cirLive
                /\ cirPrev[x] \in cirLive
            /\ (cirOrderFresh =>
                /\ cirOrder[1] = 0
                /\ \A p \in 2..Len(cirOrder) :
                    /\ cirOrder[p] \in (cirLive \ {0})
                    /\ cirOrderPos[cirOrder[p]] = p - 1
                /\ \A p1 \in 2..Len(cirOrder), p2 \in 2..Len(cirOrder) :
                    p1 /= p2 => cirOrder[p1] /= cirOrder[p2]
                /\ { cirOrder[p] : p \in 2..Len(cirOrder) } =
                   { x \in (cirLive \ {0}) : cirOrderPos[x] >= 0 }))

=============================================================================
