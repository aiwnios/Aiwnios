#!/usr/bin/env python3
"""Check both CIR modes through stage-0, fresh HCRT, JIT, and loaded AOT."""
import argparse, os, shutil, subprocess, tempfile
from pathlib import Path
p=argparse.ArgumentParser(description=__doc__)
p.add_argument('binary', type=Path)
p.add_argument('--backend', choices=['air','cranelift'], required=True)
args=p.parse_args()
binary=args.binary.resolve(strict=True)
here=Path(__file__).resolve().parent
src=here.parent.parent
for mode in ('0','1'):
    with tempfile.TemporaryDirectory(prefix='typed-cir-') as name:
        d=Path(name)
        env=dict(os.environ, AIWN_CIR_TYPED_LOCALS=mode, AIWN_CIR_LEGACY_OPT='0',
                 AIWN_CIR_TYPED_TRACE='1', SDL_VIDEODRIVER='dummy', SDL_AUDIODRIVER='dummy',
                 AIWN_BLOCK_STRICT=str(int(args.backend=='air')),
                 AIWN_BLOCK_BACKEND=str(int(args.backend=='air')))
        def check(argv, needle=None, extra=None):
            proc=subprocess.run([binary, *argv],cwd=d,env=env|(extra or {}),
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT,timeout=60)
            out=proc.stdout.decode(errors='replace')
            if proc.returncode or (needle and needle not in out):
                raise SystemExit(f'{args.backend}/{mode} {argv}: {proc.returncode}\n{out[-2000:]}')
            return out
        boot=check(['-db'],extra={'AIWN_BOOT_OVERRIDE':(here/'typed_cir_boot.HC').read_text()})
        if ('typed-cir: LocalMerge' in boot)!=(mode=='1') or 'typed-cir: LocalAddress' in boot:
            raise SystemExit(f'unexpected stage-0 storage selection:\n{boot[-1000:]}')
        shutil.copytree(src/'Src',d/'Src')
        for child in ('Doc','God'): (d/child).symlink_to(src/child)
        check(['-db'],'Errs:0')
        defs=(here/'typed_cir_locals.HC').read_text()
        (d/'Jit.HC').write_text(defs+'\nTCCheck;\nExitAiwnios(0);\n')
        check(['-dc','Jit.HC'],'TYPED_LOCALS_OK')
        (d/'Module.HC').write_text('#include "Src/KernelA.HH"\n'+defs+'\nTCCheck;\n')
        (d/'Build.HC').write_text('Cmp("Module.HC",NULL,NULL);\nExitAiwnios(0);\n')
        check(['-dc','Build.HC'],'Errs:0')
        (d/'LoadIt.HC').write_text('''U0 Go() {
 I64 n; U8 *buf=FileRead("Module.BIN.Z",&n);
 if(!buf || n<8) ExitAiwnios(84);
 if((buf[4]=='X'&&buf[5]=='8'&&buf[6]=='6')||(buf[4]=='A'&&buf[5]=='R'&&buf[6]=='M')) {
  buf[4]='T'; buf[5]='O'; buf[6]='S'; buf[7]='B'; FileWrite("Module.BIN.Z",buf,n);
 }
 Free(buf); if(!Load("Module.BIN.Z")) ExitAiwnios(85);
} Go; ExitAiwnios(0);
''')
        check(['-dc','LoadIt.HC'],'TYPED_LOCALS_OK')
        print(f'{args.backend} typed-locals={mode}: stage-0, HCRT, JIT, loaded AOT passed',flush=True)
