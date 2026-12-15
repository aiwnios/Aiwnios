#!/usr/bin/env python3
"""Measure value arguments using a single fixed HCRT and checked tiny JIT kernels.

Use taskset externally to pin the process. Pass the binary and a boot directory
containing Src, God, Doc, HCRT2.BIN and HCRT2.DBG.Z. Only kernel JIT mode varies.
"""
import argparse
import json
import os
from pathlib import Path
import re
import statistics
import subprocess
import tempfile

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("binary", type=Path)
parser.add_argument("image", type=Path)
parser.add_argument("--backend", choices=["air", "cranelift"], required=True)
parser.add_argument("--pairs", type=int, default=9)
parser.add_argument("--json", type=Path)
a = parser.parse_args()
binary, image = a.binary.resolve(strict=True), a.image.resolve(strict=True)
assert a.pairs > 0
def loop(seed):
    for k in range(40, 0, -1):
        seed = (seed & 65535) + k
    return seed

cases = {
    "merge": ("VAMerge(k&31,k&7,k&1)",
              lambda k: 3 * ((k&31) + (k&7) if k&1 else (k&31) - (k&7)), 400000),
    "loop": ("VALoop(40,k&7)", lambda k: loop(k&7), 40000),
    "calls": ("VACall(k&31,k&7)", lambda k: 3*(k&31)+((k&7)^3)+7, 400000),
    "escape": ("VAEscape(k&31)", lambda k: (k&31)+11, 400000),
}
parts = [Path(__file__).with_name("value_args_kernels.HC").read_text(),
         "U0 VATouch(I64 *p) { *p=0; }",
         "U0 VATime(){ I64 k,rep,h; F64 start,delta; VATouch(&k);"]
for name, (expr, oracle, count) in cases.items():
    expected = sum(oracle(k) for k in range(count))
    parts.append(f'for(rep=0;rep<6;rep++) {{ h=0; start=tS; for(k=0;k<{count};k++) h+={expr}; '
                 f'delta=tS-start; if(h!={expected}) ExitAiwnios(90); "HOT {name} %12.9f %d\\n",delta,h; }}')
parts += ['} VACheck; VATime; ExitAiwnios(0);']
rows = {}
with tempfile.TemporaryDirectory(prefix="cir-jit-timer-") as n:
    d = Path(n)
    for f in ["Doc", "God", "Src", "HCRT2.BIN", "HCRT2.DBG.Z"]:
        (d/f).symlink_to((image/f).resolve(strict=True))
    (d/"Timer.HC").write_text("\n".join(parts))
    env = dict(os.environ, SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy",
               AIWN_BLOCK_STRICT=str(int(a.backend == "air")),
               AIWN_BLOCK_BACKEND=str(int(a.backend == "air")), AIWN_CIR_LEGACY_OPT="0", AIWN_CIR_TYPED_LOCALS="0")
    for pair in range(-1, a.pairs):
        for mode in ([0, 1] if pair % 2 == 0 else [1, 0]):
            p = subprocess.run([binary, "-dc", "Timer.HC"], cwd=d,
                               env=env | {"AIWN_CIR_VALUE_ARGS": str(mode)},
                               stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=40)
            out = p.stdout.decode(errors="replace")
            if p.returncode or "VALUE_ARGS_OK" not in out:
                raise SystemExit(f"invalid run: {p.returncode}\n{out[-1500:]}")
            ms = {}
            for case in cases:
                samples = re.findall(r"HOT "+case+r"\s+([0-9.]+)\s+-?\d+", out)
                if len(samples) != 6:
                    raise SystemExit(f"{case}: incomplete output\n{out[-1500:]}")
                ms[case] = 1000 * statistics.median(map(float, samples[2:]))
            if pair >= 0:
                rows.setdefault(pair, {})[mode] = ms
for case in cases:
    old = [p[0][case] for p in rows.values()]
    new = [p[1][case] for p in rows.values()]
    changes = [100 * (y/x-1) for x,y in zip(old, new)]
    print(f"{case:6} {statistics.median(old):.4f} -> {statistics.median(new):.4f} ms; "
          f"{statistics.median(changes):+.2f}% paired; {sum(x<0 for x in changes)}/{len(changes)} faster")
if a.json:
    a.json.write_text(json.dumps(rows, indent=2))
