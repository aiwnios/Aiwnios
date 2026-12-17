#!/usr/bin/env python3
"""Build a real JVM HolyC lexer; compare live-file tokenization against native HCRT."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[3]))
from ports.jvm.tools import BOOT, ROOT
from ports.jvm.tools.lexer import build, run


def native_rows(work, binary, boot, source):
    for name in ('Src','Doc','God','HCRT2.BIN','HCRT2.DBG.Z'):
        (work/name).symlink_to(boot/name)
    shutil.copyfile(HERE / 'Native.HC', work / 'Native.HC')
    shutil.copyfile(BOOT / 'lexer/LexState.HC', work / 'LexState.HC')
    (work/'input.txt').write_bytes(source)
    env={k:v for k,v in os.environ.items() if not k.startswith('AIWN_')}
    env.update(SDL_VIDEODRIVER='dummy',SDL_AUDIODRIVER='dummy',AIWN_BLOCK_BACKEND='1',AIWN_BLOCK_STRICT='1')
    r=run(binary,'-F','-dc','Native.HC',cwd=work,env=env,stdin=subprocess.DEVNULL,
          stdout=subprocess.PIPE,stderr=subprocess.STDOUT)
    rows=[line for line in r.stdout.splitlines() if line.startswith(b'token ')]
    if not rows or rows[-1].split()[1]!=b'0':
        raise ValueError(f'native oracle did not reach EOF: {r.stdout[-3000:]!r}')
    return rows

def compare(work, binary, boot, jdk):
    corpus=[b'I64 Calc(I64 n) { /* nested /* z */ +++ */ return n<<=3; } // hi\n',
            b'''0 42 0b110101 0xC0FFee -7 0.125 1e-2 .25 10..42 ... "a\\t\\x4A\\0z" 'AB'\n''',
            b'-> ++ -- && || ^^ != == <= >= >>= /= &= += -= :::: #define RAW 1\n',
            b'one\x05two\x1fthree\n' + b'"' + b'A'*700 + b'"\n',
            b'', (ROOT/'ports/jvm/examples/module/Counter.HC').read_bytes(),
            (ROOT/'Src/AIWNIOS_PrsExp.HC').read_bytes()]
    java=[jdk/'bin/java','-Xverify:all','--illegal-native-access=deny','-cp',work,'aiwnios.runtime.HolyCLexHost']
    count=0
    for i,source in enumerate(corpus):
        with tempfile.TemporaryDirectory() as loc:
            p=Path(loc)
            expected=native_rows(p,binary,boot,source)
            # Merely creating the class ahead of time does not test a live lexer:
            # launch from a distinct directory, with no compiler or HCRT on PATH.
            separate=p/'runtime-only'
            separate.mkdir()
            live=separate/'live.HC'
            live.write_bytes(source)
            r=run(*java,live,cwd=separate,env={'PATH':'','LC_ALL':'C'},stdout=subprocess.PIPE)
            got=r.stdout.splitlines()
            if got!=expected:
                k=next((k for k,(a,b) in enumerate(zip(got,expected)) if a!=b),min(len(got),len(expected)))
                raise ValueError(f'file {i}, token {k}: JVM {got[k:k+1]} vs native {expected[k:k+1]}')
            count+=len(got)
    with tempfile.TemporaryDirectory() as loc:
        invalid=Path(loc)/'too-long.HC'
        invalid.write_bytes(b'A'*4096)
        result=subprocess.run([*java,invalid],cwd=loc,env={'PATH':'','LC_ALL':'C'},
                              capture_output=True,timeout=10)
        if result.returncode==0 or b'IllegalArgumentException: HolyC lexer error' not in result.stderr:
            raise ValueError('oversized identifier did not raise the expected guest lexer error')
    print(f'{len(corpus)} live files, {count} token rows matched native HCRT (kinds/lines/values/string bytes).')

if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('aiwnios',type=Path)
    p.add_argument('boot',type=Path)
    p.add_argument('--jdk',type=Path,required=True,help='JDK 24+')
    p.add_argument('--output',type=Path,help='keep runnable classes and bitmap resources in a new directory')
    a=p.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        work=Path(tmp) if a.output is None else a.output.resolve()
        if a.output is not None: work.mkdir()
        b=a.aiwnios.resolve(strict=True); boot=a.boot.resolve(strict=True); jdk=a.jdk.resolve(strict=True)
        build(work,b,boot,jdk)
        compare(work,b,boot,jdk)
