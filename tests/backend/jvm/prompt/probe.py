#!/usr/bin/env python3
"""Compare authentic JVM prompt-submitted statements to native ExePutS2."""
import argparse
import importlib.util
import os
import re
from pathlib import Path
import select
import struct
import subprocess
import tempfile
import time

HERE=Path(__file__).resolve().parent


def read_prompt(jvm):
    seen=bytearray()
    until=time.monotonic()+10
    while not seen.endswith(b'>'):
        if not select.select([jvm.stdout],[],[],max(0,until-time.monotonic()))[0]:
            raise ValueError(f'Timed out waiting for the real HolyC prompt: {seen!r}')
        ch=jvm.stdout.read(1)
        if not ch:
            raise ValueError(f'JVM stopped before the next HolyC prompt: {seen!r}')
        seen+=ch
    return bytes(seen)


def continuous(argv,options,source,expected):
    with subprocess.Popen([*argv,'--session'],bufsize=0,**options) as jvm:
        try:
            if read_prompt(jvm)!=b'>':
                raise ValueError('The real UserTaskCont did not display its first prompt')
            # Every new command arrives only after the prior guest command
            # published its result (or recovered) and the next prompt flushed.
            for command,want in [(source[0],expected[0]),('1 + ;',None),
                                 (source[-1],expected[-1])]:
                jvm.stdin.write((command+'\n').encode())
                jvm.stdin.flush()
                got=read_prompt(jvm)
                if want is None:
                    if got!=b'Compiler: HolyC parser rejected source\n>':
                        raise ValueError(f'No guest compiler exception: {got!r}')
                elif not got.endswith(b'='+want.split()[1]+b'\n>'):
                    raise ValueError(f'Prompt returned the wrong answer: {got!r}, want {want!r}')
            got,error=jvm.communicate(timeout=10)
        except BaseException:
            jvm.kill()
            raise
        if jvm.returncode or got.strip()!=b'session 2 1 '+expected[-1].split()[1]:
            raise ValueError(f'JVM did not end its continuous session: {got!r}, {error!r}')

    # CRLF, a genuinely blank input line, a valid F64 expression, a
    # native lexer diagnostic, and a final non-newline-terminated statement.
    for source,counts,errors in (
        (b'\n42;\r\n0.25;\n'+b'A'*300+b';\n9*11;',b'3 1 99',
         [b'Ident limited to STR_LEN chars at']),
        (b'',b'0 0 -',[]),
        ((b'1 + ;\n7*8;\n8*9;\n')*256,b'512 256 72',
         [b'HolyC parser rejected source']*256),
    ):
        result=subprocess.run([*argv,'--session'],input=source,timeout=30,**options_for_run(options))
        if (result.returncode or not result.stdout.endswith(b'\nsession '+counts+b'\n') or
            len(re.findall(rb'Compiler: [^\n]+',result.stdout))!=len(errors) or
            any(not got.startswith(want) for got,want in zip(
                re.findall(rb'Compiler: ([^\n]+)',result.stdout),errors,strict=True))):
            raise ValueError(f'Continuous prompt regression: {result.stdout[-350:]!r}, {result.stderr[-2000:]!r}')
    mixed=subprocess.run([*argv,'--session'],input=b'0.25;\n0.0/0.0;\n1 + ;\n7*8;\n',
                         timeout=30,**options_for_run(options))
    if (mixed.returncode or not re.search(rb'ansf=\s+0\.25[0]*\n>',mixed.stdout) or
        not re.search(rb'ansf=\s+NaN\n>',mixed.stdout) or
        b'Compiler: HolyC parser rejected source\n>' not in mixed.stdout or
        not mixed.stdout.endswith(b'\nsession 3 1 56\n')):
        raise ValueError(f'F64/NaN terminal sequence did not recover: {mixed.stdout!r}, {mixed.stderr[-750:]!r}')
    print('Original UserTaskCont recovered in one live JVM, exited cleanly on EOF, and survived 256 recovery cycles.')


def definitions(binary,native,env,argv,options):
    square='I64 SquarePlus(I64 n){return n*n+3;}'
    both='I64 Both(I64 x){return SquarePlus(x)+7;}'
    recur='I64 Rec(I64 n){if(n<1) return 7; return Rec(n-1)+2;}'
    draft='I64 Draft(I64 n){return n+2;}'
    cases=[
        (square,None), ('SquarePlus(6);',39), ('1 + ;','error'),
        (both,None), ('Both(4);',26), (recur,None), ('Rec(5);',17),
        ('I64 Draft(I64 n){return n + ;}','error'), (draft,None),
        ('Draft(20);',22), (square,'error'), ('Both(13);',179),
    ]
    persistent_cases(binary,native,env,argv,options,'prompt-functions',cases,b'session 5 3 179\ndefinitions 4')


def globals_cases(binary,native,env,argv,options):
    cases=[
        ('I64 Saved=13+29;',None), ('Saved;',42), ('Saved+=9;',51),
        ('++Saved;',52), ('Saved++;',52), ('Saved--;',53), ('1 + ;','error'),
        ('Saved;',52), ('I64 B=Saved*3;',None), ('B;',156),
        ('I64 ReadSaved(I64 n){return B+Saved+n;}',None), ('ReadSaved(5);',213),
        ('I64 RaiseAt(I64 n){if(n==0) throw(666);return n;}',None),
        ('I64 Retry=RaiseAt(0);','throw'), ('I64 Retry=RaiseAt(8);',None), ('Saved+Retry;',60),
        ('I64 Broken=1 + ;','error'), ('I64 Broken=2;',None), ('Broken;',2),
        ('I64 Saved=0;','error'), ('Saved;',52), ('I64 Bare;',None), ('Bare;',0),
    ]
    persistent_cases(binary,native,env,argv,options,'prompt-globals',cases,b'session 12 4 0\ndefinitions 7')


def float_globals(binary,native,env,argv,options):
    cases=[
        ('F64 Gain=-0.0;',None), ('Gain;',-0.0), ('Gain=7;',7.0),
        ('Gain+=0.25;',7.25), ('Gain++;',7.25), ('++Gain;',9.25), ('1 + ;','error'),
        ('F64 ReadGain(I64 n){return Gain+n;}',None), ('ReadGain(2);',11.25),
        ('F64 Another=-1.25;',None), ('Another;',-1.25),
        ('I64 RaiseAt(I64 n){if(n==0) throw(666);return n;}',None),
        ('F64 Retry=RaiseAt(0);','throw'), ('F64 Retry=RaiseAt(4);',None), ('Retry;',4.0),
        ('F64 Bare;',None), ('Bare;',0.0), ('Gain=-0.0;',-0.0), ('Gain;',-0.0),
    ]
    persistent_cases(binary,native,env,argv,options,'prompt-f64-globals',cases,
                     b'session 11 2 -9223372036854775808\ndefinitions 6')


def f64_bits(value):
    return struct.pack('>d',value).hex().encode()


def matches_prompt_value(got,want):
    if isinstance(want,int):
        return got.endswith(f'={want}\n>'.encode())
    if isinstance(want,float):
        match=re.search(rb'ansf=([^\n]+)\n>$',got)
        return bool(match) and f64_bits(float(match[1]))==f64_bits(want)
    if want is None:
        return got==b'>'
    if want=='error':
        return got.startswith(b'Compiler: ')
    return want=='throw' and got==b'HolyC throw (0x29a)\n>'


def persistent_cases(binary,native,env,argv,options,kind,cases,summary):
    script=[]
    for source,want in cases:
        if want is None: script.append(f'ExePutS2("{source}");\n')
        elif isinstance(want,int): script.append(f'"declaration %d\\n",ExePutS2("{source}");\n')
        elif isinstance(want,float): script.append(f'"declaration %016x\\n",ExePutS2("{source}");\n')
    (native/(kind+".HC")).write_text(''.join(script)+'ExitAiwnios(0);\n')
    oracle=subprocess.run([binary,'-F','-dc',kind+'.HC'],cwd=native,env=env,
        stdin=subprocess.DEVNULL,capture_output=True,check=True,timeout=30)
    native_answers=[line.split()[1].lower() for line in oracle.stdout.splitlines() if line.startswith(b'declaration ')]
    if native_answers!=[f64_bits(want) if isinstance(want,float) else str(want).encode()
                        for _,want in cases if isinstance(want,(int,float))]:
        raise ValueError(f'Native HolyC declarations gave unexpected results: {oracle.stdout[-2000:]!r}')
    with subprocess.Popen([*argv,'--definitions'],bufsize=0,**options) as jvm:
        try:
            if read_prompt(jvm)!=b'>': raise ValueError('Terminal did not display a prompt')
            for source,want in cases:
                jvm.stdin.write((source+'\n').encode())
                jvm.stdin.flush()
                got=read_prompt(jvm)
                if not matches_prompt_value(got,want):
                    raise ValueError(f'Persistent declaration failed at {source!r}: {got!r} vs {want!r}')
            out,err=jvm.communicate(timeout=10)
        except BaseException:
            jvm.kill()
            raise
        if jvm.returncode or out.strip()!=summary:
            raise ValueError(f'Terminal scope was not cleaned: {out!r}, {err!r}')
    print(f'{len(native_answers)} persistent {kind} results matched native, including later lines and recovery.')


def includes(binary,native,env,argv,options):
    source = {'SourceFiles/Entry.HC': b'#include "nested/Scale.HC"\n'
              b'I64 FileFunction(I64 x){return x*INCLUDED_SCALE+7;}\n',
              'SourceFiles/nested/Scale.HC': b'#define INCLUDED_SCALE 9\n'}
    for dest in (native,options['cwd']):
        for name,data in source.items():
            path=dest/name
            path.parent.mkdir(parents=True,exist_ok=True)
            path.write_bytes(data)
    command=b'#include "T:/SourceFiles/Entry.HC";\n'
    (native/'IncludeOracle.HC').write_bytes(command+b'"include answer %d\\n",FileFunction(5);\nExitAiwnios(0);\n')
    reference=subprocess.run([binary,'-F','-dc','IncludeOracle.HC'],cwd=native,env=env,
        stdin=subprocess.DEVNULL,capture_output=True,check=True,timeout=30)
    if b'include answer 52' not in reference.stdout.splitlines():
        raise ValueError(f'Native HolyC include did not run: {reference.stdout[-2000:]!r}')
    isolate=options['cwd']
    # Preserve the original storage bytes, including its binary DolDoc tail.
    demo=isolate/'Collision.HC'
    original=HERE.parents[3]/'Demo/Games/Collision.HC'
    demo.write_bytes(original.read_bytes())
    (isolate/'Unmapped.HC').symlink_to(native/'SourceFiles/Entry.HC')
    input_data=(command+b'FileFunction(5);\n#include "T:/missing.HC";\n'
        b'#include "T:/Unmapped.HC";\n#include "T:/Collision.HC";\n4*3;\n')
    result=subprocess.run([*argv,'--definitions'],input=input_data,timeout=30,**options_for_run(options))
    wanted=(
        b' ans=0x00000034=52\n>',
        b'Compiler: HolyC source not found: T:/missing.HC\n>',
        b'Compiler: Guest path uses a symlink\n>',
        b'Compiler: Array extent needs a local or a record member\n>',
        b' ans=0x0000000C=12\n>',
        b'\nsession 2 3 12\ndefinitions 1\n',
    )
    if result.returncode or not all(text in result.stdout for text in wanted) or not result.stdout.endswith(wanted[-1]):
        raise ValueError(f'Included source or prompt recovery differed: {result.stdout!r} {result.stderr[-2000:]!r}')
    print('Nested native/JVM include, macro, relative path, missing file, symlink rejection, and untouched Collision source passed.')


def options_for_run(options):
    return {k:v for k,v in options.items() if k!='stdin'}


def run(binary,boot,jdk,air,out):
    spec=importlib.util.spec_from_file_location('module_probe',HERE.parent/'loop/probe.py')
    module=importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    module.AIR_ROOT=air
    module.build(out,binary,boot,jdk,prompt=True)
    native=out/'native-reference'
    native.mkdir()
    for name in ('Src','Doc','God','HCRT2.BIN','HCRT2.DBG.Z'):
        (native/name).symlink_to(boot/name)
    source=['21*2+9;', '(-225)/14;', '1<<33 | 2;', '(-9)>>2;', '0x1234^255;',
            '37 > 9;', "('AB')+1;", '11 /* nested /* comment */ here */ * 2;',
            '(7+8)*2-3;', '!1;', '(-19)%4;']
    (native/'Prompt.HC').write_text(''.join(f'"prompt %d\\n",ExePutS2("{s}");\n' for s in source)
                                   +'ExitAiwnios(0);\n')
    env={k:v for k,v in os.environ.items() if not k.startswith('AIWN_')}
    env.update(SDL_VIDEODRIVER='dummy',SDL_AUDIODRIVER='dummy',AIWN_BLOCK_BACKEND='1',AIWN_BLOCK_STRICT='1')
    result=subprocess.run([binary,'-F','-dc','Prompt.HC'],cwd=native,env=env,stdin=subprocess.DEVNULL,
                          capture_output=True,check=True,timeout=30)
    expected=[l for l in result.stdout.splitlines() if l.startswith(b'prompt ')]
    if len(expected)!=len(source):
        raise ValueError(f'Native HolyC prompt reference did not run: {result.stdout[-3000:]!r}')
    isolate=out/'runtime-only'
    isolate.mkdir()
    argv=[jdk/'bin/java','-Xverify:all','--illegal-native-access=deny','-cp',out,
          'aiwnios.runtime.PromptOracle']
    options=dict(cwd=isolate,env={'PATH':'','LC_ALL':'C'},
                 stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.PIPE)
    for command,oracle in zip(source,expected,strict=True):
        with subprocess.Popen(argv,**options) as jvm:
            try:
                # The actual guest CmdLinePmt prints and flushes '>' before
                # any statement exists in the live JVM input.
                if not select.select([jvm.stdout],[],[],10)[0] or jvm.stdout.read(1)!=b'>':
                    raise ValueError('The real JVM CmdLinePmt did not display its prompt')
                got,error=jvm.communicate((command+'\n').encode(),timeout=10)
            except BaseException:
                jvm.kill()
                raise
            if jvm.returncode or got.strip()!=oracle:
                raise ValueError(f'{command!r}: {got!r} vs {oracle!r}, err {error[-1500:]!r}')
    floats=['0.25;', '1+0.25;', '-0.0;', '1.0/0.0;', '0.0/0.0;']
    (native/'PromptFloats.HC').write_text(''.join(f'"prompt-f64 %016x\\n",ExePutS2("{s}");\n' for s in floats)
                                          +'ExitAiwnios(0);\n')
    native_float=subprocess.run([binary,'-F','-dc','PromptFloats.HC'],cwd=native,env=env,
        stdin=subprocess.DEVNULL,capture_output=True,check=True,timeout=30)
    float_expected=[l for l in native_float.stdout.splitlines() if l.startswith(b'prompt-f64 ')]
    if len(float_expected)!=len(floats):
        raise ValueError(f'Native HolyC F64 prompt did not run: {native_float.stdout[-1500:]!r}')
    for command,oracle in zip(floats,float_expected,strict=True):
        bits=int(oracle.split()[1],16)
        # Native and JVM need not return the same NaN sign/payload.
        if (bits & 0x7fffffffffffffff)>0x7ff0000000000000:
            oracle=b'prompt-f64 7ff8000000000000'
        result=subprocess.run(argv,input=(command+'\n').encode(),timeout=10,
                              **options_for_run(options))
        if result.returncode or not result.stdout.endswith(b'\n'+oracle+b'\n'):
            raise ValueError(f'{command!r}: {result.stdout!r} vs {oracle!r}: {result.stderr[-1500:]!r}')
    print(f'{len(float_expected)} real F64 terminal results matched native ExePutS2, including NaN.')
    for bad in (b'',b'21*2+9; 6+1;\n',b'MissingFunction();\n'):
        result=subprocess.run(argv,cwd=isolate,env={'PATH':'','LC_ALL':'C'},
                              input=bad,capture_output=True,timeout=10)
        if result.returncode==0 or b'\nprompt ' in result.stdout:
            raise ValueError(f'Expected the bounded prompt to reject {bad!r}')
    print(f'{len(expected)} live JVM prompt submissions matched native ExePutS2 and updated Fs answer state.')
    continuous(argv,options,source,expected)
    definitions(binary,native,env,argv,options)
    globals_cases(binary,native,env,argv,options)
    float_globals(binary,native,env,argv,options)
    includes(binary,native,env,argv,options)


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('aiwnios',type=Path)
    p.add_argument('boot',type=Path)
    p.add_argument('--jdk',type=Path,required=True)
    p.add_argument('--air-runtime',type=Path,default=HERE.parents[3]/'vendor/air')
    p.add_argument('--output',type=Path,help='new output directory')
    a=p.parse_args()
    with tempfile.TemporaryDirectory() as temp:
        out=a.output.resolve() if a.output else Path(temp)
        if a.output: out.mkdir()
        run(a.aiwnios.resolve(strict=True),a.boot.resolve(strict=True),a.jdk.resolve(strict=True),
            a.air_runtime.resolve(strict=True),out)
