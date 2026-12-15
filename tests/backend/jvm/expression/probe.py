#!/usr/bin/env python3
"""Verify live plain-source expression parsing and CIR folding entirely on JVM."""
import argparse
import importlib.util
import os
from pathlib import Path
import random
import re
import shutil
import subprocess
import sys
import tempfile

HERE=Path(__file__).resolve().parent
ROOT=HERE.parents[3]
AIR_ROOT=ROOT/'vendor/air'
HOST='aiwnios/runtime/ExpressionHost'
LEX='aiwnios/runtime/HolyCLexHost'
HEAP='aiwnios/runtime/DataHeap'
METHODS=(
    'CirAt','CirAddChunk','CirChunkAlloc','CirInit','CirOrderEnsure','CirEmit',
    'CirOrderInsert','CirOrderRemove','CirOrderRebuild','CirNew','CirNewHead',
    'CirArg1Cls','CirSetArg1Cls','CirArg2Cls','CirSetArg2Cls','CirInsAfter',
    'CirInsBefore','CirRem','CirFreeAll','LexConstFold','FoldSize','FoldStringOp',
    'FoldBegin','FoldPush','FoldArenaOK','CirPush2','CirPush3','CirPop2','RpnAlloc',
    'NewImmI64','NewImmI64Raw','IsPtrNode','RpnArenaFreeAll','RPNDel','DerefType',
    'AddrOfType','RPNPtrWidth','AssignRawTypeToNode','ICNext','RPNAdd','RPNAddNew',
    'PushOpers','PrsPush','PrsPush2','PrsPush3','PrsPop','PrsPop2','PrsPop3',
    'PrsExpression','ExpressionSize','ExpressionTypes','ExpressionEOF',
    'ExpressionCount','ExpressionNode','ExpressionOpcode',
)
UNAVAILABLE={
    'AiwnAddrImportFinish': 'JJ:V', 'COCMiscNew':'JJ', 'CodeMiscHashNew':'JJ',
    'HashFind':'JJJJ','throw':'JJ:V','OptClassFwd':'J','PrsMembers':'J:V','PrsOffsetOf':'J:V',
    'PrsSizeOf':'J:V','StrLen':'J','HashAdd':'JJ:V','HashAddAfter':'JJJ:V',
    'ImplicitFunCall':'JJJ','MissingType':'J','MissingString':'J',
}


def run(*cmd,**kwargs):
    return subprocess.run(cmd, check=True, timeout=90, **kwargs)


def chunk(data,start,end):
    return data[data.index(start):data.index(end,data.index(start))]


def build(work,binary,boot,jdk):
    # Reuse the same source lexer and bitmap preparation as the lexer oracle.
    spec=importlib.util.spec_from_file_location('lexer_probe',HERE.parent/'lexer/probe.py')
    lexer=importlib.util.module_from_spec(spec)
    spec.loader.exec_module(lexer)
    lexer.build(work,binary,boot,jdk)
    source=(ROOT/'Src/AIWNIOS_PrsExp.HC').read_bytes()
    header=(ROOT/'Src/CompilerA.HH').read_bytes()
    stack=(ROOT/'Src/PrsLib.HC').read_bytes()
    parser=chunk(source,b'Bool PrsExpression(',b'U0 ParserTest(')
    # This profile does not bind source strings or cast/type parsing. In these
    # two branches replace the entire unsupported call with a nonreturning stub,
    # so the JVM never needs to pass private-frame scratch to another method.
    # Require exact anchors; a frontend edit must not silently change the slice.
    for original,stub in [
        (b'tmpc=PrsType(cc,&tmpc,&mode,NULL,NULL,&ic_fun,NULL,&tmpad,0);',b'tmpc=MissingType(cc);'),
        (b'misc->str=LexExtStr(cc,&str_len);',b'misc->str=MissingString(cc);'),
    ]:
        if parser.count(original)!=1:
            raise ValueError(f'plain-expression profile needs updating: {original!r}')
        parser=parser.replace(original,stub)
    guest=work/'Expression.HC'
    guest.write_bytes(b'\n'.join([
        b'extern CPrsStk *prs_stk_free;\nextern I64 aiwn_static_cnt;'
        b'\nextern U0 AiwnAddrImportFinish(CCmpCtrl *cc,CIRNode *n);',
        chunk(header,b'class CIntermediateStruct',b'extern CHashClass *PrsClassNew('),
        b'extern CIntermediateStruct intermediate_code_table[IC_ICS_NUM];',
        chunk(header,b'class CIRChunk {',b'//Added by Nroot\nextern U0 RPNDel'),
        b'\n'.join(l for l in header.splitlines() if l.startswith(b'#define PEF_')),
        stack[:stack.index(b'U0 COCInit(')],
        chunk(source,b'U0 CirInsAfter(',b'U0 PrsOffsetOf('),
        chunk(source,b'CIRNode *ICNext(',b'static I64 aiwn_static_cnt'),
        chunk(source,b'U0 RPNAdd(CCmpCtrl *cc',b'//start_idx is the first argument'),
        chunk(source,b'Bool LexConstFold(',b'U8 *LexExpression2BinEx('),
        b'extern CHashClass *MissingType(CCmpCtrl *cc); extern U8 *MissingString(CCmpCtrl *cc);',
        parser,
        (HERE.parent/'fold/FoldState.HC').read_bytes(),
        (HERE/'ExpressionState.HC').read_bytes(),
    ]))
    init=(ROOT/'Src/CInit.HC').read_bytes()
    table=chunk(init,b'CIntermediateStruct intermediate_code_table[',b'\n};')
    counts=re.findall(rb'^\s*\{IS_([012V])_ARG,',table,re.M)
    (work/'expression-argc.bin').write_bytes(bytes(3 if b==b'V' else int(b) for b in counts))
    imports={
        'CAlloc': f'{HEAP}.calloc:(JJ)J', '__CAlloc': f'{HEAP}.calloc:(JJ)J',
        'MAlloc': f'{HEAP}.malloc:(JJ)J', 'Free': f'{LEX}.free:(J)V',
        'MemCpy': f'{LEX}.copy:(JJJ)J', 'MemSet': f'{HOST}.fill:(JJJ)J',
        'Lex': f'{HOST}.Lex:(J)J', 'LexExcept': f'{HOST}.LexExcept:(JJ)V',
        'MStrPrint': f'{HOST}.unsupportedFormat:(J[J)J',
        'StrNew':'aiwnios/runtime/GuestStrings.strNew:(JJ)J',
    }
    stubs=['package aiwnios.runtime;','public final class ExpressionUnavailable {']
    for name,sig in UNAVAILABLE.items():
        args,_,ret=sig.partition(':')
        ret=ret or 'J'
        java_name='throw_' if name=='throw' else name
        imports[name]=f'aiwnios/runtime/ExpressionUnavailable.{java_name}:({args}){ret}'
        params=', '.join(f'long a{i}' for i in range(len(args)))
        stubs.append(f'  public static {"long" if ret=="J" else "void"} {java_name}({params}) '
                     f'{{ throw new UnsupportedOperationException("plain expression: {name}"); }}')
    stubs.append('}')
    stub=work/'ExpressionUnavailable.java'
    stub.write_text('\n'.join(stubs)+'\n')
    flags=[x for n,t in imports.items() for x in ('--import',f'{n}={t}')]
    flags+=['--data-import',f'cmp={LEX}.cmp:()J']
    for name in ('intermediate_code_table','prs_stk_free','aiwn_asm_sym_name','aiwn_static_cnt'):
        flags+=['--data-import',f'{name}={HOST}.{name}:()J']
    run(sys.executable,ROOT/'tools/holyc-to-jvm.py','--module','--unsafe',*flags,
        binary,boot,guest,','.join(METHODS),work/'HolyCExpression.class')
    run(jdk/'bin/javac','--release','24','-cp',work,'-d',work,stub,HERE/'ExpressionHost.java',
        HERE/'CirWordLowering.java',AIR_ROOT/'runtime/java24/air/runtime/AirWordClass.java')


def compare(work,binary,boot,jdk):
    native=work/'native-reference'
    native.mkdir()
    for name in ('Src','Doc','God','HCRT2.BIN','HCRT2.DBG.Z'):
        (native/name).symlink_to(boot/name)
    shutil.copyfile(HERE.parent/'fold/Native.HC',native/'Native.HC')
    cases=[b'1+2*3',b'(1+2)*3',b'0x1234^255',b'!0',b'~2',b'1==3',b'6>=6',
           b'2<<4',b'(-19)/4',b'(-19)%4',b'42',b'0.125',b'-0.5',b"'AB'",
           b'1/0',b'1+1.5',b'7 /* nested /* comment */ test */ * 8',
           b'+'.join(str(i).encode() for i in range(42))]
    rng=random.Random(9955)
    ops=['+','-','*','&','|','^','<','==','<=','!=']
    for _ in range(96):
        a,b,c=[rng.randrange(64) for _ in range(3)]
        f,g=rng.choices(ops,k=2)
        cases.append(f'({a} {f} {b}) {g} {c}'.encode())
    rows=[b'DumpSource("'+c.replace(b'\\',b'\\\\').replace(b'"',b'\\"')
          +f'",{i});\n'.encode() for i,c in enumerate(cases)]
    (native/'Cases.HC').write_bytes(b''.join(rows))
    env={k:v for k,v in os.environ.items() if not k.startswith('AIWN_')}
    env.update(SDL_VIDEODRIVER='dummy',SDL_AUDIODRIVER='dummy',AIWN_BLOCK_BACKEND='1',AIWN_BLOCK_STRICT='1')
    ref=run(binary,'-F','-dc','Native.HC',cwd=native,env=env,stdin=subprocess.DEVNULL,
            stdout=subprocess.PIPE,stderr=subprocess.STDOUT).stdout
    expected=[l for l in ref.splitlines() if l.startswith((b'start ',b'node ',b'result '))]
    if sum(l.startswith(b'result ') for l in expected)!=len(cases):
        raise ValueError(f'native parser did not produce all cases: {ref[-2500:]!r}')
    separate=work/'runtime-only'
    separate.mkdir()
    live=separate/'expressions.HC'
    live.write_bytes(b'\n'.join(cases)+b'\n')
    java=[jdk/'bin/java','-Xverify:all','--illegal-native-access=deny','-cp',work,
          'aiwnios.runtime.ExpressionHost',live]
    process=run(*java,cwd=separate,env={'PATH':'','LC_ALL':'C'},stdout=subprocess.PIPE)
    got=process.stdout.splitlines()
    if got!=expected:
        i=next((i for i,(a,b) in enumerate(zip(got,expected)) if a!=b),min(len(got),len(expected)))
        raise ValueError(f'JVM/native expression mismatch at row {i}: {got[i-3:i+2]!r} vs {expected[i-3:i+2]!r}')
    for source,error in [(b'UnknownName+1\n',b'HolyC parser rejected expression'),
                         (b'1;2\n',b'Expected one complete HolyC expression'),
                         (b'1+'*50+b'1\n',b'token budget')]:
        live.write_bytes(source)
        result=subprocess.run(java,cwd=separate,env={'PATH':'','LC_ALL':'C'},capture_output=True,timeout=10)
        if result.returncode==0 or error not in result.stderr:
            raise ValueError(f'plain expression rejected incorrectly: {source!r}, {result.stderr[-500:]!r}')
    # The emission path never calls the constant folder. Compare the newly
    # defined methods against native compiled functions from the same atoms.
    # Mixed relational chains have specific HolyC semantics and are not yet
    # supported by the word-CIR adapter. Include them only in parse/fold tests.
    integer_cases=[c for c in cases if b'.' not in c and c!=b'1/0'
                   and len(re.findall(rb'<=|>=|(?<!<)<(?!<)|(?<!>)>(?!>)',c))<2]
    integer_cases.extend([b'21*2+9',b'(-225)/14',b'1<<33 | 2',b'(-9)>>2'])
    (native/'NativeCode.HC').write_bytes(b''.join(
        f'I64 Test{i}() {{return '.encode()+c+b';}\n' for i,c in enumerate(integer_cases))+
        b''.join(f'"output %d\\n",Test{i};\n'.encode() for i in range(len(integer_cases)))+
        b'ExitAiwnios(0);\n')
    native_eval=run(binary,'-F','-dc','NativeCode.HC',cwd=native,env=env,stdin=subprocess.DEVNULL,
                    stdout=subprocess.PIPE,stderr=subprocess.STDOUT).stdout
    expected_values=[l.split()[1] for l in native_eval.splitlines() if l.startswith(b'output ')]
    if len(expected_values)!=len(integer_cases):
        raise ValueError(f'native code oracle missing values: {native_eval[-1500:]!r}')
    live.write_bytes(b'\n'.join(integer_cases)+b'\n')
    compiled=run(*java,'--compile',cwd=separate,env={'PATH':'','LC_ALL':'C'},
                 stdout=subprocess.PIPE).stdout.splitlines()
    if compiled!=expected_values:
        i=next((i for i,(a,b) in enumerate(zip(compiled,expected_values)) if a!=b),
               min(len(compiled),len(expected_values)))
        raise ValueError(f'native/JVM emitted expression mismatch at {i}: {compiled[i:i+1]} vs '
                         f'{expected_values[i:i+1]} ({integer_cases[i:i+1]!r})')
    print(f'{len(compiled)} expressions compiled and class-loaded live, matching native code.')
    live.write_bytes(b'\n'.join(cases)+b'\n')
    print(f'{len(cases)} live source expressions, {sum(r.startswith(b"node ") for r in got)} '
          f'CIR nodes and {sum(r.startswith(b"result 0 ") for r in got)} nonfoldable results matched native.')


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('aiwnios',type=Path)
    p.add_argument('boot',type=Path)
    p.add_argument('--jdk',type=Path,required=True,help='JDK 24+')
    p.add_argument('--output',type=Path,help='keep runnable classpath in a new directory')
    p.add_argument('--air-runtime',type=Path,default=AIR_ROOT)
    a=p.parse_args()
    AIR_ROOT=a.air_runtime.resolve(strict=True)
    with tempfile.TemporaryDirectory() as tmp:
        work=Path(tmp) if a.output is None else a.output.resolve()
        if a.output is not None: work.mkdir()
        b=a.aiwnios.resolve(strict=True); boot=a.boot.resolve(strict=True); jdk=a.jdk.resolve(strict=True)
        build(work,b,boot,jdk)
        compare(work,b,boot,jdk)
