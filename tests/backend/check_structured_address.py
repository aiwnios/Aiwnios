#!/usr/bin/env python3
"""Check stride/field facts through both HolyC compilers and loaded AOT."""
import argparse
import os
import shutil
from pathlib import Path
import subprocess
import tempfile

p = argparse.ArgumentParser(description=__doc__)
p.add_argument('binary', type=Path)
p.add_argument('--backend', choices=['air', 'cranelift'], required=True)
a = p.parse_args()
binary = a.binary.resolve(strict=True)
here = Path(__file__).resolve().parent
src = here.parent.parent
defs = (here/'structured_address.HC').read_text()
boot = '''import U0 ExitAiwnios(I64i code);
class Entry { I32i tag; I32i x; };
I64i Reader(Entry *p, I64i n) { return p[n].x; }
U0 CheckIt() { Entry v[4]; v[2].x=-19; if(Reader(v+3,-1)!=-19) ExitAiwnios(86); }
CheckIt; ExitAiwnios(0);
'''
for mode in ('0', '1'):
    with tempfile.TemporaryDirectory(prefix='struct-address-') as name:
        d = Path(name)
        env = dict(os.environ, AIWN_CIR_STRUCT_ADDR=mode, AIWN_CIR_TYPED_LOCALS='1',
                   AIWN_CIR_LEGACY_OPT='0', SDL_VIDEODRIVER='dummy', SDL_AUDIODRIVER='dummy',
                   AIWN_BLOCK_STRICT=str(int(a.backend == 'air')),
                   AIWN_BLOCK_BACKEND=str(int(a.backend == 'air')))
        def check(argv, needle=None, extra=None):
            p = subprocess.run([binary, *argv], cwd=d, env=env | (extra or {}),
                               stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
            out = p.stdout.decode(errors='replace')
            if p.returncode or (needle and needle not in out):
                raise SystemExit(f'{a.backend}/{mode} {argv}: {p.returncode}\n{out[-2000:]}')
        check(['-db'], extra={'AIWN_BOOT_OVERRIDE': boot})
        # FULL_PACKAGE writes Src/STAGE1.HC. Never write into a source checkout.
        shutil.copytree(src/'Src', d/'Src')
        for item in ('Doc', 'God'):
            (d/item).symlink_to(src/item)
        check(['-db'], 'Errs:0')
        (d/'Jit.HC').write_text(defs + '\nSACheck; ExitAiwnios(0);\n')
        check(['-dc', 'Jit.HC'], 'STRUCTURED_ADDRESS_OK')
        (d/'Module.HC').write_text('#include "Src/KernelA.HH"\n' + defs + '\nSACheck;\n')
        (d/'Build.HC').write_text('Cmp("Module.HC",NULL,NULL); ExitAiwnios(0);\n')
        check(['-dc', 'Build.HC'], 'Errs:0')
        (d/'LoadIt.HC').write_text('''U0 Go() {
 I64 n; U8 *buf=FileRead("Module.BIN.Z",&n);
 if(!buf || n<8) ExitAiwnios(84);
 if((buf[4]=='X'&&buf[5]=='8'&&buf[6]=='6')||(buf[4]=='A'&&buf[5]=='R'&&buf[6]=='M')) {
  buf[4]='T'; buf[5]='O'; buf[6]='S'; buf[7]='B'; FileWrite("Module.BIN.Z",buf,n);
 }
 Free(buf); if(!Load("Module.BIN.Z")) ExitAiwnios(85);
} Go; ExitAiwnios(0);
''')
        check(['-dc', 'LoadIt.HC'], 'STRUCTURED_ADDRESS_OK')
        print(f'{a.backend} struct-addr={mode}: stage-0, HCRT, JIT, loaded AOT passed', flush=True)
