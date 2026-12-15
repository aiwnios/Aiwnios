#!/usr/bin/env python3
"""Compare structured addresses with the same HCRT and a checked warm HolyC loop.

Run under taskset, supplying the binary, HCRT directory, and backend. No file in
the image directory is modified. Samples measure only the already-compiled loop.
"""
import argparse
import json
import os
from pathlib import Path
import re
import statistics
import subprocess
import tempfile

p = argparse.ArgumentParser(description=__doc__)
p.add_argument('binary', type=Path)
p.add_argument('image', type=Path)
p.add_argument('--backend', choices=['air', 'cranelift'], required=True)
p.add_argument('--pairs', type=int, default=9)
p.add_argument('--json', type=Path)
a = p.parse_args()
binary = a.binary.resolve(strict=True)
image = a.image.resolve(strict=True)
if a.pairs < 1:
    p.error('--pairs must be positive')
driver = r'''
U0 TimeAddress() {
  SARec rec[256]; I64 i,rep,h; F64 start,delta;
  for(i=0;i<256;i++) rec[i].value=-i*3;
  for(rep=0;rep<6;rep++) {
    start=tS; h=SASum(rec,8388608); delta=tS-start;
    if(h!=-3208642560) ExitAiwnios(84);
    "HOT %12.9f %d\n",delta,h;
  }
}
SACheck; TimeAddress; ExitAiwnios(0);
'''
seq = []
env = dict(os.environ, SDL_AUDIODRIVER='dummy', SDL_VIDEODRIVER='dummy',
           AIWN_CIR_LEGACY_OPT='0', AIWN_CIR_TYPED_LOCALS='1',
           AIWN_BLOCK_STRICT=str(int(a.backend == 'air')),
           AIWN_BLOCK_BACKEND=str(int(a.backend == 'air')))
with tempfile.TemporaryDirectory(prefix='structured-addr-') as tmp:
    d = Path(tmp)
    for f in ('Src', 'Doc', 'God', 'HCRT2.BIN', 'HCRT2.DBG.Z'):
        (d/f).symlink_to((image/f).resolve(strict=True))
    (d/'Time.HC').write_text(Path(__file__).with_name('structured_address.HC').read_text() + driver)
    for pair in range(-1, a.pairs):
        row = {}
        for mode in ([0, 1] if pair % 2 == 0 else [1, 0]):
            res = subprocess.run([binary, '-dc', 'Time.HC'], cwd=d, timeout=60,
                                 env=env | {'AIWN_CIR_STRUCT_ADDR': str(mode)},
                                 stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
            out = res.stdout.decode(errors='replace')
            times = re.findall(r'HOT\s+([0-9.]+)\s+-3208642560', out)
            if res.returncode or 'STRUCTURED_ADDRESS_OK' not in out or len(times) != 6:
                raise SystemExit(f'invalid run ({res.returncode}):\n{out[-2000:]}')
            row[mode] = 1000 * statistics.median(map(float, times[2:]))
        if pair >= 0:
            seq.append(row)
old = statistics.median(r[0] for r in seq)
new = statistics.median(r[1] for r in seq)
changes = [100 * (r[1]/r[0] - 1) for r in seq]
print(f'{a.backend} {old:.3f} -> {new:.3f} ms; {statistics.median(changes):+.2f}% paired; '
      f'{sum(c < 0 for c in changes)}/{len(seq)} faster')
if a.json:
    a.json.write_text(json.dumps(seq, indent=2))
