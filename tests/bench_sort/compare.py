#!/usr/bin/env python3
"""Aggregate four whole-grid ABBA blocks; input is compare.sh's CSV directory."""
import argparse
import collections
import csv
from pathlib import Path
from statistics import median


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("run",type=Path)
    parser.add_argument("aggregate",type=Path)
    args = parser.parse_args()
    runs=collections.defaultdict(dict)
    for block in range(4):
        for i,arm in enumerate(("base","cand","cand","base"),1):
            cells=collections.defaultdict(list)
            with (args.run/f"{block}-{i}-{arm}.csv").open() as f:
                for r in csv.DictReader(f):
                    if r["algo"]!="aiwn":
                        raise ValueError(f"{r}: unexpected algorithm")
                    cells[int(r["n"]),int(r["width"]),r["dist"]].append(int(r["ns"])/int(r["batch"]))
            if len(cells)!=120 or any(len(s)!=8 for s in cells.values()):
                raise ValueError(f"invalid or incomplete run {block}/{i}")
            for cell,times in cells.items():
                runs[cell][block,i,arm]=median(times)
    if len(runs)!=120 or any(len(s)!=16 for s in runs.values()):
        raise ValueError("input runs disagree about the tested grid")
    with args.aggregate.open("w",newline="") as f:
        out=csv.writer(f,lineterminator="\n")
        out.writerow(["n","width","dist","baseline_ns","candidate_ns","ratio",
                      "block0_ratio","block1_ratio","block2_ratio","block3_ratio"])
        for cell,times in sorted(runs.items()):
            base=median(v for (_,_,a),v in times.items() if a=="base")
            cand=median(v for (_,_,a),v in times.items() if a=="cand")
            local_ratios=[median(times[b,i,"cand"] for i in (2,3))
                          / median(times[b,i,"base"] for i in (1,4)) for b in range(4)]
            out.writerow([*cell,f"{base:.2f}",f"{cand:.2f}",f"{cand/base:.6f}",
                          *(f"{v:.6f}" for v in local_ratios)])


if __name__=="__main__":
    main()
