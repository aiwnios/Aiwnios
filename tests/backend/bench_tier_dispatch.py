#!/usr/bin/env python3
"""Paired A/B benchmark for Tier-2 JIT direct-call dispatch and stub patching.

Runs baseline and candidate binaries alternately on the same x86-64 host and
matches expected checksums. Reports guest-timer medians, paired speedups, and
reported Tier-2 code sizes.
"""
import argparse
import json
import os
from pathlib import Path
import re
import resource
import statistics
import subprocess as sp
import tempfile

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--baseline", type=Path, required=True)
parser.add_argument("--candidate", type=Path, required=True)
parser.add_argument("--image", type=Path, required=True,
                    help="boot directory with Src, God, Doc, HCRT2.BIN/HCRT2.DBG.Z")
parser.add_argument("--calls", type=int, default=50_000_000)
parser.add_argument("--reps", type=int, default=3)
parser.add_argument("--pairs", type=int, default=3)
parser.add_argument("--json", type=Path)
a = parser.parse_args()
if min(a.calls, a.reps, a.pairs) < 1:
    parser.error("calls, reps and pairs must be positive")
baseline = a.baseline.resolve(strict=True)
candidate = a.candidate.resolve(strict=True)
image = a.image.resolve(strict=True)
root = Path(__file__).resolve().parent.parent.parent
EXPECT_PER_CALL = 281

tiered_fixture = r'''
I64 HotArith(I64 a,I64 b,I64 c,I64 d,I64 e,I64 f) {
  I64 t0=a*8+b*8;
  I64 t1=(c+10)+20+d*11;
  I64 t2=e*13+f*17;
  return t0+t1+t2+(a^b)+(c^d)+(e^f);
}
I64 Driver(I64 n) {
  I64 i,s=0;
  for(i=0;i<n;i++) s+=HotArith(1,2,3,4,5,6);
  return s;
}
U0 RunTiered(I64 calls,I64 reps) {
  I64 i,r,s=0;
  for(i=0;i<64;i++) s+=Driver(32);
  for(r=0;r<reps;r++) {
    F64 t0=tS;
    s=Driver(calls);
    F64 t1=tS;
    "SAMPLE tiered %d %.9f %d\n",r,t1-t0,s;
  }
  CHashFun *fh=HashFind("HotArith",Fs->hash_table,HTT_FUN);
  CHashFun *fd=HashFind("Driver",Fs->hash_table,HTT_FUN);
  U8 *hc=NULL,*dc=NULL; I64 hsz=0,dsz=0,p=0;
  I64 hl=CL_TierLookup(fh->exe_addr,&hc,&hsz,&p);
  I64 dl=CL_TierLookup(fd->exe_addr,&dc,&dsz,&p);
  "SIZE tiered HotArith %d %d\n",hl,hsz;
  "SIZE tiered Driver %d %d\n",dl,dsz;
  ExitAiwnios(0);
}
RunTiered(%CALLS%,%REPS%);
'''

stub_fixture = r'''
I64 HotArithStub(I64 a,I64 b,I64 c,I64 d,I64 e,I64 f) {
  I64 t0=a*8+b*8;
  I64 t1=(c+10)+20+d*11;
  I64 t2=e*13+f*17;
  return t0+t1+t2+(a^b)+(c^d)+(e^f);
}
I64 DriverSingle(I64 n) {
  I64 i,s=0;
  for(i=0;i<n;i++) s+=HotArithStub(1,2,3,4,5,6);
  return s;
}
U0 RunStub(I64 calls) {
  I64 s=DriverSingle(1);
  if(s != 281) ExitAiwnios(91);
  F64 t0=tS;
  s=DriverSingle(calls);
  F64 t1=tS;
  "SAMPLE stub 0 %.9f %d\n",t1-t0,s;
  CHashFun *fh=HashFind("HotArithStub",Fs->hash_table,HTT_FUN);
  CHashFun *fd=HashFind("DriverSingle",Fs->hash_table,HTT_FUN);
  U8 *hc=NULL,*dc=NULL; I64 hsz=0,dsz=0,p=0;
  I64 hl=CL_TierLookup(fh->exe_addr,&hc,&hsz,&p);
  I64 dl=CL_TierLookup(fd->exe_addr,&dc,&dsz,&p);
  "SIZE stub HotArithStub %d %d\n",hl,hsz;
  "SIZE stub DriverSingle %d %d\n",dl,dsz;
  ExitAiwnios(0);
}
RunStub(%CALLS%);
'''

tiny_fixture = r'''
I64 Tiny(I64 n) { I64 i,s=0; for(i=0;i<n;i++) s+=i*3; return s; }
I64 DriverTiny(I64 n) { I64 i,s=0; for(i=0;i<n;i++) s+=Tiny(2); return s; }
U0 RunTiny(I64 calls) {
  I64 i, s=0;
  for(i=0;i<256;i++) s+=DriverTiny(64);
  F64 t0=tS;
  s=DriverTiny(calls);
  F64 t1=tS;
  "SAMPLE tiny 0 %.9f %d\n",t1-t0,s;
  CHashFun *fh=HashFind("Tiny",Fs->hash_table,HTT_FUN);
  CHashFun *fd=HashFind("DriverTiny",Fs->hash_table,HTT_FUN);
  U8 *hc=NULL,*dc=NULL; I64 hsz=0,dsz=0,p=0;
  I64 hl=CL_TierLookup(fh->exe_addr,&hc,&hsz,&p);
  I64 dl=CL_TierLookup(fd->exe_addr,&dc,&dsz,&p);
  "SIZE tiny Tiny %d %d\n",hl,hsz;
  "SIZE tiny DriverTiny %d %d\n",dl,dsz;
  ExitAiwnios(0);
}
RunTiny(%CALLS%);
'''

scenarios = {
    "tiered": {"source": tiered_fixture.replace("%CALLS%", str(a.calls))
                                .replace("%REPS%", str(a.reps)),
               "reps": a.reps, "expected": a.calls * EXPECT_PER_CALL},
    "stub": {"source": stub_fixture.replace("%CALLS%", str(a.calls)),
             "reps": 1, "expected": a.calls * EXPECT_PER_CALL},
    # Tiny(2) == 3 per call keeps the callee body small enough that dispatch
    # overhead, rather than arithmetic, dominates the measurement.
    "tiny": {"source": tiny_fixture.replace("%CALLS%", str(a.calls)),
             "reps": 1, "expected": a.calls * 3},
}
rows = {s: {label: [] for label in ("baseline", "candidate")} for s in scenarios}
cpu_rows = {s: {label: [] for label in ("baseline", "candidate")} for s in scenarios}
sizes = {s: {label: {} for label in ("baseline", "candidate")} for s in scenarios}
binaries = {"baseline": baseline, "candidate": candidate}

with tempfile.TemporaryDirectory(prefix="tier-bench-") as name:
    d = Path(name)
    for f in ("Src", "God", "Doc"):
        (d / f).symlink_to((image / f).resolve(strict=True) if (image / f).exists()
                           else (root / f).resolve(strict=True))
    for f in ("HCRT2.BIN", "HCRT2.DBG.Z"):
        (d / f).symlink_to((image / f).resolve(strict=True))
    env = dict(os.environ, SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy")
    for scenario, spec in scenarios.items():
        (d / f"{scenario}.HC").write_text(spec["source"])
        for pair in range(a.pairs):
            order = ("baseline", "candidate") if pair % 2 == 0 else ("candidate", "baseline")
            for label in order:
                ru0 = resource.getrusage(resource.RUSAGE_CHILDREN)
                p = sp.run([str(binaries[label]), "-dc", f"{scenario}.HC"], cwd=d,
                           env=env, stdout=sp.PIPE, stderr=sp.STDOUT, timeout=180)
                ru1 = resource.getrusage(resource.RUSAGE_CHILDREN)
                cpu_s = (ru1.ru_utime - ru0.ru_utime) + (ru1.ru_stime - ru0.ru_stime)
                out = p.stdout.decode(errors="replace")
                if p.returncode:
                    raise SystemExit(f"{scenario}/{label}: exit {p.returncode}\n{out[-1500:]}")
                samples = re.findall(r"SAMPLE " + scenario + r" \d+ ([0-9.]+) (-?\d+)", out)
                if len(samples) != spec["reps"]:
                    raise SystemExit(f"{scenario}/{label}: incomplete samples\n{out[-1500:]}")
                times = []
                for t, c in samples:
                    if int(c) != spec["expected"]:
                        raise SystemExit(f"{scenario}/{label}: checksum {c} != {spec['expected']}")
                    if not float(t) > 0:
                        raise SystemExit(f"{scenario}/{label}: invalid time {t}")
                    times.append(float(t))
                rows[scenario][label].append(times)
                cpu_rows[scenario][label].append(cpu_s / len(times))
                for name, lvl, sz in re.findall(
                        r"SIZE " + scenario + r" (\S+) (\d+) (\d+)", out):
                    sizes[scenario][label][name] = {"level": int(lvl), "bytes": int(sz)}
    # baseline/candidate code size may differ; report each.

report = {"calls": a.calls, "reps": a.reps, "pairs": a.pairs,
          "scenarios": {}}
for scenario in scenarios:
    spec = scenarios[scenario]
    a_times = [statistics.median(rep) for rep in rows[scenario]["baseline"]]
    b_times = [statistics.median(rep) for rep in rows[scenario]["candidate"]]
    pa = statistics.median(a_times)
    pb = statistics.median(b_times)
    changes = [100.0 * (y / x - 1.0) for x, y in zip(a_times, b_times)]
    a_cpu = cpu_rows[scenario]["baseline"]
    b_cpu = cpu_rows[scenario]["candidate"]
    pca = statistics.median(a_cpu)
    pcb = statistics.median(b_cpu)
    cpu_changes = [100.0 * (y / x - 1.0) for x, y in zip(a_cpu, b_cpu)]
    report["scenarios"][scenario] = {
        "baseline_s": pa, "candidate_s": pb,
        "baseline_s_samples": a_times, "candidate_s_samples": b_times,
        "paired_change_pct_median": statistics.median(changes),
        "candidate_faster_pairs": sum(y < x for x, y in zip(a_times, b_times)),
        "speedup": pa / pb,
        "baseline_cpu_s": pca, "candidate_cpu_s": pcb,
        "baseline_cpu_s_samples": a_cpu, "candidate_cpu_s_samples": b_cpu,
        "paired_cpu_change_pct_median": statistics.median(cpu_changes),
        "candidate_cpu_faster_pairs": sum(y < x for x, y in zip(a_cpu, b_cpu)),
        "cpu_speedup": pca / pcb,
        "code_sizes": {label: sizes[scenario][label] for label in ("baseline", "candidate")},
        "checksum": spec["expected"],
    }
    print(f"{scenario:6} wall baseline={pa:.6f}s candidate={pb:.6f}s "
          f"cpu baseline={pca:.6f}s candidate={pcb:.6f}s "
          f"cpu_speedup={pca/pcb:.3f}x cpu_change={statistics.median(cpu_changes):+.2f}% "
          f"cpu_pairs_faster={sum(y < x for x, y in zip(a_cpu, b_cpu))}/{a.pairs} "
          f"checksum={spec['expected']}")
    for label in ("baseline", "candidate"):
        for name, info in sizes[scenario][label].items():
            print(f"  {label} {name}: T{info['level']} code={info['bytes']} bytes")
if a.json:
    a.json.write_text(json.dumps(report, indent=2))
