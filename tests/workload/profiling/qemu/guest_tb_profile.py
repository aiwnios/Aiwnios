#!/usr/bin/env python3
"""Aggregate dynamic guest translation-block entries from QEMU -d exec,nochain.

Optional map rows: <start hex> <size hex> <function name>, all ranges are
half-open and must correspond to this exact execution's guest addresses.
This measures neither guest instructions nor cycles; never time trace runs.
"""
import argparse, bisect, collections, csv, re, sys
p=argparse.ArgumentParser(description=__doc__)
p.add_argument('trace',nargs='?',type=argparse.FileType(),default=sys.stdin)
p.add_argument('--map',type=argparse.FileType())
p.add_argument('--top',type=int,default=20)
a=p.parse_args()
ranges=sorted((int(start,16),int(size,16),name) for start,size,name in (line.split(None,2) for line in (a.map or ()) if line.strip() and not line.startswith('#')))
if any(size<=0 for _,size,_ in ranges) or any(start+size>end for (start,size,_),(end,_,_) in zip(ranges,ranges[1:])):
    p.error('map ranges must be positive and non-overlapping')
starts=[x[0] for x in ranges]
counts=collections.Counter()
name_counts=collections.Counter()
regex=re.compile(r'^Trace\s+\d+:\s+\S+\s+\[[0-9a-f]+/([0-9a-f]+)/[0-9a-f]+/[0-9a-f]+\]\s*(.*)$',re.I)
for line in a.trace:
    match=regex.match(line)
    if not match: continue
    pc=int(match.group(1),16)
    idx=bisect.bisect_right(starts,pc)-1
    name=match.group(2).strip()
    if idx>=0 and pc < ranges[idx][0]+ranges[idx][1]:
        name=ranges[idx][2].strip()
    counts[pc,name]+=1
    name_counts[name or '[unmapped]']+=1
total=sum(counts.values())
if not total:
    sys.exit('no QEMU execution trace entries')
out=csv.writer(sys.stdout,delimiter='\t',lineterminator='\n')
out.writerow(('guest_pc','symbol','tb_entries','pct_of_all_entries'))
for (pc,name),n in counts.most_common(a.top):
    out.writerow((f'0x{pc:x}',name,n,f'{100*n/total:.3f}'))
out.writerow(())
out.writerow(('symbol','tb_entries','pct_of_all_entries'))
for name,n in name_counts.most_common(a.top):
    out.writerow((name,n,f'{100*n/total:.3f}'))
print(f'{total} total guest TB entries',file=sys.stderr)
