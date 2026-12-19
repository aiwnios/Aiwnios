#!/usr/bin/env python3
"""Aggregate the sort-only paired timings, separate comparator and PMU passes."""
import argparse
import collections
import csv
import pathlib
import statistics

ALGORITHMS = ("aiwn", "air", "power", "pdq", "flux", "qsort")
DISTS = ("random", "sorted", "reverse", "1pct", "organ", "saw", "dups8", "m3killer")
SIZES = (16, 64, 1024, 16384, 262144)
WIDTHS = (8, 16, 64)
MEDIAN = statistics.median

def read_index(path):
    d = collections.defaultdict(list)
    with path.open(newline="") as f:
        for row in csv.DictReader(f):
            d[(int(row["n"]),int(row["width"]),row["dist"],row["algo"])].append(row)
    return d

def per_call(rows,col):
    return [int(r[col])/int(r["batch"]) for r in rows]

def collect(run,repeat_path):
    times=read_index(run/"time.csv")
    counts=read_index(run/"count.csv")
    repeat=read_index(repeat_path) if repeat_path else None
    pmu=read_index(run/"pmu.csv") if (run/"pmu.csv").exists() else None
    for n in SIZES:
        for w in WIDTHS:
            for d in DISTS:
                for a in ALGORITHMS:
                    key=n,w,d,a
                    t,c=times[key],counts[key]
                    if {(int(r["block"]),int(r["half"])) for r in t}!={(b,h) for b in range(4) for h in range(2)} or len(t)!=8 or len(c)!=1:
                        raise ValueError(f"{key}: incomplete ABBA/count input")
                    if repeat and len(repeat[key])!=8:
                        raise ValueError(f"{key}: incomplete repeat input")
                    if pmu and len(pmu[key])!=8:
                        raise ValueError(f"{key}: incomplete PMU input")
                    times_ns=per_call(t,"ns")
                    yield {
                        "n":n,"width":w,"dist":d,"algo":a,
                        "ns_median":f"{MEDIAN(times_ns):.2f}","ns_min":f"{min(times_ns):.2f}","ns_max":f"{max(times_ns):.2f}",
                        "repeat_ns_median":f"{MEDIAN(per_call(repeat[key], 'ns')):.2f}" if repeat else "",
                        "comparisons_seed0":c[0]["comparisons"],
                        **{name+"_median": f"{MEDIAN(per_call(pmu[key],name)):.2f}" if pmu else ""
                           for name in ("cycles","instructions","branches","branch_misses")},
                        "tie_reversals_seed0":c[0]["adjacent_tie_reversals"],
                    }

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("run",type=pathlib.Path)
    p.add_argument("csv",type=pathlib.Path)
    p.add_argument("table",type=pathlib.Path)
    p.add_argument("--holy",type=pathlib.Path)
    p.add_argument("--repeat",type=pathlib.Path)
    args=p.parse_args()
    rows=list(collect(args.run,args.repeat))
    holy=collections.defaultdict(list)
    calls={}
    if args.holy:
        with args.holy.open(newline="") as f:
            for r in csv.DictReader(f):
                k=int(r["n"]),int(r["width"]),DISTS[int(r["dist"])]
                if int(r["trial"])<8:
                    holy[k].append(int(r["ns"])/int(r["batch"]))
                else:
                    calls[k]=r["comparisons"]
        if (len(holy)!=len(SIZES)*len(WIDTHS)*len(DISTS)
                or any(len(samples)!=8 for samples in holy.values()) or set(calls)!=set(holy)):
            raise ValueError("incomplete HolyC input")
    with args.csv.open("w",newline="") as f:
        w=csv.DictWriter(f,fieldnames=rows[0],lineterminator="\n")
        w.writeheader()
        w.writerows(rows)
        for k, samples in sorted(holy.items()):
            w.writerow(dict(n=k[0],width=k[1],dist=k[2],algo="holy",
                            ns_median=f"{MEDIAN(samples):.2f}",ns_min=f"{min(samples):.2f}",
                            ns_max=f"{max(samples):.2f}",comparisons_seed0=calls[k],
                            tie_reversals_seed0=0))
    chart=collections.defaultdict(dict)
    for row in rows:
        k=row["n"],row["width"],row["dist"]
        chart[k][row["algo"]]=float(row["ns_median"])/1000
    columns=list(ALGORITHMS)+(["HolyC"] if holy else [])
    names=["N","bytes","input"]+columns
    with args.table.open("w") as f:
        print("<!-- Generated with tests/bench_sort/report.py. Times in microseconds per sort. -->",file=f)
        print("| "+" | ".join(names)+" |",file=f)
        print("| "+" | ".join("-" for _ in names)+" |",file=f)
        for k,r in chart.items():
            vals=[str(x) for x in k]+[f"{r[c]:.3f}" for c in ALGORITHMS]
            if holy:
                vals.append(f"{MEDIAN(holy[k])/1000:.3f}")
            print("| "+" | ".join(vals)+" |",file=f)

if __name__=="__main__":
    main()
