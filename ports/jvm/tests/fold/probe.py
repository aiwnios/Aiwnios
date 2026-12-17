#!/usr/bin/env python3
"""Replay real native-parsed CIR through the HCRT constant-folder on the JVM."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

HERE=Path(__file__).resolve().parent
ROOT=HERE.parents[3]
HOST='aiwnios/runtime/HolyCFoldHost'
HEAP='aiwnios/runtime/DataHeap'
METHODS=('CirAt','CirAddChunk','CirChunkAlloc','CirInit','CirOrderEnsure','CirEmit',
         'CirOrderInsert','CirOrderRemove','CirOrderRebuild','CirNew','CirNewHead',
         'CirInsAfter','CirInsBefore','CirRem','CirFreeAll','LexConstFold',
         'FoldSize','FoldStringOp','FoldBegin','FoldPush','FoldArenaOK')


def run(*cmd,**kwargs):
    return subprocess.run(cmd,check=True,timeout=90,**kwargs)


def build(work,binary,boot,jdk):
    src=(ROOT/'Src/AIWNIOS_PrsExp.HC').read_bytes()
    header=(ROOT/'Src/CompilerA.HH').read_bytes()
    guest=work/'Fold.HC'
    guest.write_bytes(b'\n'.join([
        header[header.index(b'class CIRChunk {'):header.index(b'//HolyC argument type analysis')],
        src[src.index(b'U0 CirInsAfter('):src.index(b'//Parse-stack helpers')],
        src[src.index(b'Bool LexConstFold('):src.index(b'U8 *LexExpression2BinEx(')],
        (ROOT/'ports/jvm/runtime/boot/fold/FoldState.HC').read_bytes()]))
    bindings={
        'CAlloc': f'{HEAP}.calloc:(JJ)J', '__CAlloc': f'{HEAP}.calloc:(JJ)J',
        'MAlloc': f'{HEAP}.malloc:(JJ)J', 'Free': f'{HOST}.free:(J)V',
        'MemCpy': f'{HOST}.copy:(JJJ)J', 'MemSet': f'{HOST}.fill:(JJJ)J',
    }
    flags=[x for n,t in bindings.items() for x in ('--import',f'{n}={t}')]
    run(sys.executable,ROOT/'ports/jvm/tools/holyc-to-jvm.py','--module','--unsafe',*flags,
        binary,boot,guest,','.join(METHODS),work/'CIRFold.class')
    runtime=ROOT/'ports/jvm/runtime/aiwnios/runtime'
    air=ROOT/'vendor/air/runtime/java/air/runtime'
    run(jdk/'bin/javac','--release','22','-cp',work,'-d',work,HERE/'HolyCFoldHost.java',
        runtime/'DataHeap.java',air/'NativeMemory.java')


def compare(work,binary,boot,jdk):
    native=work/'reference'
    native.mkdir()
    for name in ('Src','Doc','God','HCRT2.BIN','HCRT2.DBG.Z'):
        (native/name).symlink_to(boot/name)
    shutil.copyfile(HERE/'Native.HC',native/'Native.HC')
    cases=[b'1+2*3',b'(1+2)*3',b'0x1234^255',b'!0',b'~2',b'1==3',b'6>=6',
           b'2<<4',b'(-19)/4',b'(-19)%4',b'42',b'0.125',b'-0.5',b'-1.25',b'-0.0',b"'AB'",
           b'"hello"',b'""',b'1/0',b'1+1.5',b'3`2',
           b'+'.join(str(i).encode() for i in range(250))]
    rows=[b'DumpSource("'+c.replace(b'\\',b'\\\\').replace(b'"',b'\\"')
          +f'",{i});\n'.encode() for i,c in enumerate(cases)]
    (native/'Cases.HC').write_bytes(b''.join(rows))
    env={k:v for k,v in os.environ.items() if not k.startswith('AIWN_')}
    env.update(SDL_VIDEODRIVER='dummy',SDL_AUDIODRIVER='dummy',AIWN_BLOCK_BACKEND='1',AIWN_BLOCK_STRICT='1')
    ref=run(binary,'-F','-dc','Native.HC',cwd=native,env=env,stdin=subprocess.DEVNULL,
            stdout=subprocess.PIPE,stderr=subprocess.STDOUT).stdout
    expected=[l for l in ref.splitlines() if l.startswith(b'result ')]
    if len(expected)!=len(cases):
        raise ValueError(f'native parser did not produce all cases: {ref[-2500:]!r}')
    for source,bits in ((b'-0.5',0xbfe0000000000000),
                        (b'-1.25',0xbff4000000000000),
                        (b'-0.0',0x8000000000000000)):
        result=expected[cases.index(source)].split()
        if result[1]!=b'1' or (int(result[3]) & 0xffffffffffffffff)!=bits:
            raise ValueError(f'Native F64 sign fold defeated for {source!r}: {result!r}')
    separate=work/'runtime-only'
    separate.mkdir()
    stream=separate/'fold.cir.tsv'
    # Never supply the oracle's result lines to the guest process.
    records=[b'end' if l.startswith(b'result ') else l for l in ref.splitlines()
             if l.startswith((b'result ',b'node ',b'start '))]
    stream.write_bytes(b'\n'.join(records)+b'\n')
    process=run(jdk/'bin/java','-Xverify:all','--illegal-native-access=deny','-cp',work,
                'aiwnios.runtime.HolyCFoldHost',stream,cwd=separate,
                env={'PATH':'','LC_ALL':'C'},stdout=subprocess.PIPE)
    got=process.stdout.splitlines()
    if got!=expected:
        raise ValueError(f'JVM/native CIR fold mismatch: {got!r} vs {expected!r}')
    print(f'{len(expected)} original parser cases and {sum(r.startswith(b"node ") for r in records)} '
          f'CIR nodes replayed through original arena and folder; {sum(r.startswith(b"result 0 ") for r in got)} '
          'correctly returned not foldable.')


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('aiwnios',type=Path)
    p.add_argument('boot',type=Path)
    p.add_argument('--jdk',type=Path,required=True,help='JDK 24+')
    p.add_argument('--output',type=Path,help='keep generated classpath in a new directory')
    a=p.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        work=Path(tmp) if a.output is None else a.output.resolve()
        if a.output is not None: work.mkdir()
        b=a.aiwnios.resolve(strict=True); boot=a.boot.resolve(strict=True); jdk=a.jdk.resolve(strict=True)
        build(work,b,boot,jdk)
        compare(work,b,boot,jdk)
