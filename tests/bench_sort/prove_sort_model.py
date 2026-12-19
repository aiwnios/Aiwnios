#!/usr/bin/env python3
"""Bounded SMT models of trim-aware stable two-run merge and index gather.

No C parser or compiler is involved. These checks do not prove the full
sort, allocator, heuristic or generated machine code.
"""
import subprocess


class SMT:
    def __init__(self):
        self.lines=["(set-option :timeout 60000)","(set-logic QF_AUFLIA)"]
        self.seq=0

    def val(self,formula,ty="Int"):
        self.seq+=1
        name=f"v{self.seq}"
        self.lines.append(f"(define-fun {name} () {ty} {formula})")
        return name

    def assert_(self,formula):
        self.lines.append(f"(assert {formula})")

    def declaration(self,name,ty):
        self.lines.append(f"(declare-const {name} {ty})")

    def finish(self,bad):
        self.assert_("(or "+" ".join(bad)+")")
        self.lines.append("(check-sat)")
        p=subprocess.run(["z3","-in"],input="\n".join(self.lines),text=True,
                         check=True,capture_output=True)
        if p.stdout.strip()!="unsat":
            raise RuntimeError(f"proof did not close: {p.stdout!r} {p.stderr!r}")


def sel(a,i):
    return f"(select {a} {i})"


def check_cycles(n):
    m=SMT()
    ty="(Array Int Int)"
    m.declaration("src",ty)
    perm=[sel("src",i) for i in range(n)]
    m.assert_(f"(distinct {' '.join(perm)})")
    for p in perm:
        m.assert_(f"(and (<= 0 {p}) (< {p} {n}))")
    data=m.val(f"((as const {ty}) 0)",ty)
    for i in range(n):
        data=m.val(f"(store {data} {i} {i})",ty)
    mapping="src"
    for start in range(n):
        cur=str(start)
        active=m.val(f"(distinct {sel(mapping,start)} {start})","Bool")
        saved=m.val(sel(data,start))
        for _ in range(n):
            src=m.val(sel(mapping,cur))
            last=m.val(f"(= {src} {start})","Bool")
            value=m.val(f"(ite {last} {saved} {sel(data,src)})")
            data=m.val(f"(ite {active} (store {data} {cur} {value}) {data})",ty)
            mapping=m.val(f"(ite {active} (store {mapping} {cur} {cur}) {mapping})",ty)
            cur=src
            active=m.val(f"(and {active} (not {last}))","Bool")
    m.finish([f"(distinct {sel(data,i)} {perm[i]})" for i in range(n)]
             +[f"(distinct {sel(mapping,i)} {i})" for i in range(n)])


def check_merge(n,split,backward):
    m=SMT()
    m.declaration("key","(Array Int Int)")
    def key(i):
        return sel("key",i)
    for i in range(1,n):
        if i!=split:
            m.assert_(f"(<= {key(i-1)} {key(i)})")
    # Symbolic upper/lower bounds: left keys <= first right may stay in
    # their original positions; right keys >= last left may stay at the end.
    skip=m.val("(+ "+" ".join(f"(ite (<= {key(i)} {key(split)}) 1 0)"
                             for i in range(split))+")")
    end=m.val(f"(+ {split} "+" ".join(f"(ite (< {key(i)} {key(split-1)}) 1 0)"
                                       for i in range(split,n))+")")
    result={}
    if backward:
        l,r=str(split-1),m.val(f"(- {end} 1)")
        slots=range(n-1,-1,-1)
    else:
        l,r=skip,str(split)
        slots=range(n)
    for i in slots:
        core=m.val(f"(and (>= {i} {skip}) (< {i} {end}))","Bool")
        if backward:
            pick_left=m.val(f"(or (< {r} {split}) (and (>= {l} {skip})"
                            f" (> {key(l)} {key(r)})))","Bool")
            bump="-"
        else:
            pick_left=m.val(f"(or (>= {r} {end}) (and (< {l} {split})"
                            f" (<= {key(l)} {key(r)})))","Bool")
            bump="+"
        result[i]=m.val(f"(ite {core} (ite {pick_left} {l} {r}) {i})")
        l=m.val(f"(ite (and {core} {pick_left}) ({bump} {l} 1) {l})")
        r=m.val(f"(ite (and {core} (not {pick_left})) ({bump} {r} 1) {r})")
    bad=[f"(or (< {i} 0) (>= {i} {n}))" for i in result.values()]
    bad += ["(not (distinct "+" ".join(result.values())+"))"]
    for i in range(1,n):
        l,r=result[i-1],result[i]
        bad.append(f"(or (> {key(l)} {key(r)}) (and (= {key(l)} {key(r)}) (> {l} {r})))")
    m.finish(bad)


def main():
    for n in range(2,7):
        check_cycles(n)
    for n in range(2,9):
        for split in range(1,n):
            check_merge(n,split,False)
            check_merge(n,split,True)
    print("SORT_MODEL_PASS: 5 symbolic permutation sizes, 56 symbolic merge shapes")


if __name__=="__main__":
    main()
