#!/usr/bin/env python3
"""Attribute sampled *host* cycles in QEMU TCG blocks to guest PCs.

Use the exact qemu -perfmap output and perf script -F period,ip from one
execution. Host cycles outside generated TCG code remain separate.
"""
from pathlib import Path
from bisect import bisect_right
from collections import Counter
import argparse
parser=argparse.ArgumentParser(description=__doc__)
parser.add_argument('tcg_map',type=Path)
parser.add_argument('perf_script',type=Path)
parser.add_argument('--guest-map',type=Path,help='same-run guest function ranges')
args=parser.parse_args()
a,b=args.tcg_map,args.perf_script
def entries(file):
    for line in file.open():
        start,n,name=line.strip().split(None,2)
        yield int(start,16),int(n,16),name
ranges=sorted(entries(a))
starts=[a for a,_,_ in ranges]
guest_ranges=sorted(entries(args.guest_map)) if args.guest_map else []
guest_starts=[a for a,_,_ in guest_ranges]
weights=Counter(); samples=Counter()
for ln in b.open():
    parts=ln.split()
    if not parts: continue
    period,ip=int(parts[0]),int(parts[1],16)
    i=bisect_right(starts, ip)-1
    name='[outside TCG map]'
    if i>=0:
        start,n,entry=ranges[i]
        if ip<start+n: name=entry
    if name.startswith('guest-0x') and guest_ranges:
        guest_pc=int(name.removeprefix('guest-0x'),16)
        j=bisect_right(guest_starts,guest_pc)-1
        if j>=0:
            start,n,func=guest_ranges[j]
            if guest_pc<start+n: name=func
    weights[name]+=period
    samples[name]+=1
print('mapped_guest_pc\tweighted_host_cycles\tsamples')
for name,weight in weights.most_common(24):
    print(name,weight,samples[name],sep='\t')
