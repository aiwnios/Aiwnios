#!/usr/bin/env python3
"""Compile fresh HolyC function files with loops in an already running JVM."""
import argparse
import os
from pathlib import Path
import random
import select
import subprocess
import sys
import tempfile

HERE=Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[3]))
from ports.jvm.tools import ROOT
from ports.jvm.tools.compiler import build, run

AIR_ROOT = ROOT / "vendor/air"


def compare_exceptions(work,binary,boot,jdk):
    native=work/'native-exceptions'
    native.mkdir()
    for name in ('Src','Doc','God','HCRT2.BIN','HCRT2.DBG.Z'):
        (native/name).symlink_to(boot/name)
    source=(HERE/'Exceptions.HC').read_bytes()
    checks={'Nested':(1,-1,-2,7),'Early':(9,-1,0),'Relay':(2,4),'CatchOther':(-1,3),'HostTrap':(2,),'ReturnOuter':(-1,4),'FrameCatch':(-1,4)}
    oracle=''.join(f'"exception {name} {arg} %d\\n",{name}({arg});\n'
                   for name,args in checks.items() for arg in args)
    (native/'NativeExceptions.HC').write_bytes(source+oracle.encode()+b'ExitAiwnios(0);\n')
    env={k:v for k,v in os.environ.items() if not k.startswith('AIWN_')}
    env.update(SDL_VIDEODRIVER='dummy',SDL_AUDIODRIVER='dummy',AIWN_BLOCK_BACKEND='1',AIWN_BLOCK_STRICT='1')
    expected=[l for l in run(binary,'-F','-dc','NativeExceptions.HC',cwd=native,env=env,
        stdin=subprocess.DEVNULL,stdout=subprocess.PIPE).stdout.splitlines() if l.startswith(b'exception ')]
    if len(expected)!=sum(map(len,checks.values())):
        raise ValueError(f'Native exception differential did not complete: {expected!r}')
    isolate=work/'runtime-exceptions'
    isolate.mkdir()
    with subprocess.Popen([jdk/'bin/java','-Xverify:all','--illegal-native-access=deny','-cp',work,
                           'aiwnios.runtime.LiveExceptionOracle'],cwd=isolate,env={'PATH':'','LC_ALL':'C'},
                          stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.PIPE) as jvm:
        try:
            if not select.select([jvm.stdout],[],[],10)[0] or jvm.stdout.readline()!=b'ready\n':
                raise ValueError('Live exception JVM was not ready')
            rows,err=jvm.communicate(source,timeout=10)
        except BaseException:
            jvm.kill()
            raise
        if jvm.returncode or rows.splitlines()!=[*expected,b'exception-state verified']:
            raise ValueError(f'Live JVM exception mismatch: {rows!r} vs {expected!r}; {err!r}')
    print(f'{len(expected)} native/JVM exception results matched: early return, nested handler, explicit/implicit rethrow, and direct calls.')
    print('Uncaught payload, non-guest Java exceptions, and two independent Fs exception states verified.')


def compare(work,binary,boot,jdk):
    # Compile an offline native oracle for the same source. The JVM never
    # sees the oracle program/results and receives files only after readiness.
    native=work/'native-reference'
    native.mkdir()
    for name in ('Src','Doc','God','HCRT2.BIN','HCRT2.DBG.Z'):
        (native/name).symlink_to(boot/name)
    cases=[
        ('TakeDown','I64 TakeDown(I64 m) {\n while(m>7) m=m-3;\n return m;\n}\n'),
        ('CountUp','I64 CountUp(I64 x) {\n while(x<31) {x=x+4;}\n return x*2;\n}\n'),
        ('Twice','I64 Twice(I64 p) {\n while(p>10) p=p-3;\n while(p<1) p=p+2;\n return p;\n}\n'),
        ('NoLoop','I64 NoLoop(I64 arg) {return (arg*3)+9;}\n'),
    ]
    cases.extend([
        ('DoLoop','I64 DoLoop(I64 n) { I64 acc=0; do {acc+=2; n--; if(n==3) break;} while(n>0); return acc;}'),
        ('NamedJump','I64 NamedJump(I64 n) { I64 acc=0; if(n<0) goto Done; Again: acc++; n--; if(n>0) goto Again; Done: return acc; }'),
    ])
    rng=random.Random(741029)
    for i in range(12):
        name=f'Recur{i}'
        var=f'value{i}'
        lo,step,scale,bias=[rng.randrange(2,20) for _ in range(4)]
        cases.append((name,f'I64 {name}(I64 {var}) {{\n'
                     f' /* ordinary live source */ while({var}>{lo}) {{ {var}={var}-{step}; }}\n'
                     f' return {var}*{scale}-{bias};\n}}\n'))
    units=[(name,source,[(name,1)]) for name,source in cases]
    sample=(ROOT/'ports/jvm/examples/live/NumberTools.HC').read_text()
    units.append(('NumberTools',sample,[('Gcd',2),('ScoredGcd',3),('WeightedSum',2),
                                        ('RecursiveCount',1),('WindowSize',0)]))
    values=(-5,0,6,7,8,10,12,100,999)
    functions=[(name,arity) for _,_,exports in units for name,arity in exports]
    def call(name,n,arity):
        args=','.join(str(n+2*i) for i in range(arity))
        return f'"loop {name} {n} %d\\n",{name}({args});\n'
    native_src='\n'.join(source for _,source,_ in units)+'\n'+''.join(
        call(name,n,arity) for name,arity in functions for n in values)
    (native/'NativeLoops.HC').write_text(native_src+'ExitAiwnios(0);\n')
    env={k:v for k,v in os.environ.items() if not k.startswith('AIWN_')}
    env.update(SDL_VIDEODRIVER='dummy',SDL_AUDIODRIVER='dummy',AIWN_BLOCK_BACKEND='1',AIWN_BLOCK_STRICT='1')
    ref=run(binary,'-F','-dc','NativeLoops.HC',cwd=native,env=env,stdin=subprocess.DEVNULL,
            stdout=subprocess.PIPE,stderr=subprocess.STDOUT).stdout
    expected=[l for l in ref.splitlines() if l.startswith(b'loop ')]
    if len(expected)!=len(functions)*len(values):
        raise ValueError(f'native compiler did not run all loops: {ref[-2500:]!r}')
    separate=work/'runtime-only'
    separate.mkdir()
    java=[jdk/'bin/java','-Xverify:all','--illegal-native-access=deny','-cp',work,
          'aiwnios.runtime.LoopHost']
    runtime_env={'PATH':'','LC_ALL':'C'}
    with subprocess.Popen([*java,'--stdin'],cwd=separate,env=runtime_env,
                          stdin=subprocess.PIPE,stdout=subprocess.PIPE) as jvm:
        try:
            if not select.select([jvm.stdout],[],[],15)[0] or jvm.stdout.readline()!=b'jvm-compiler-ready\n':
                raise ValueError('running JVM did not request input')
            paths=[]
            for name,source,_ in units:
                file=separate/f'{name}.HC'
                file.write_text(source)
                paths.append(str(file))
            got,_=jvm.communicate('\n'.join(paths).encode()+b'\n',timeout=30)
        except BaseException:
            jvm.kill()
            raise
        if jvm.returncode:
            raise ValueError(f'JVM compiler exited: {jvm.returncode}')
    got=got.splitlines()
    if got!=expected:
        i=next((i for i,(a,b) in enumerate(zip(got,expected)) if a!=b),min(len(got),len(expected)))
        raise ValueError(f'native/JVM loop mismatch at {i}: {expected[i:i+1]} vs {got[i:i+1]}')
    invalid=separate/'Rejected.HC'
    for source in [b'I64 Broken(I64 n) { while(n>8) n=n-2; }',
                   b'I64 Broken(I64 n) {goto Missing; return n;}',
                   b'I64 Broken(I64 n) {Again: n++; Again: return n;}',
                   b'I64 Helper(I64 a,I64 b){return a+b;} I64 Broken(I64 n){return Helper(n);}',
                   b'I64 Broken(I64 n) {I64 k; while(n>8) {k=n; n=n-2;} return k;}',
                   b'I64 Broken(I64 **n) {return 0;}',
                   b'I64 Broken(I64 n) {return &n;}',
                   b'I64 Broken(I64 n) {return n;}\0 trailing source']:
        invalid.write_bytes(source)
        result=subprocess.run([*java,invalid],cwd=separate,env=runtime_env,capture_output=True,timeout=10)
        if result.returncode==0 or b'loop ' in result.stdout:
            raise ValueError(f'unsupported source was run: {source!r}')
    taskjava=[*java[:-1],'aiwnios.runtime.LiveCompilerTaskOracle']
    with subprocess.Popen(taskjava,cwd=separate,env=runtime_env,
                          stdin=subprocess.PIPE,stdout=subprocess.PIPE) as jvm:
        try:
            if not select.select([jvm.stdout],[],[],15)[0] or jvm.stdout.readline()!=b'jvm-task-compiler-ready\n':
                raise ValueError('running managed compiler task did not request input')
            file=separate/'TaskNumberTools.HC'
            file.write_text(sample)
            task_result,_=jvm.communicate(str(file).encode()+b'\n',timeout=30)
        except BaseException:
            jvm.kill()
            raise
        if jvm.returncode or b'invoked in its peer; Fs/Gs/heap restored.' not in task_result:
            raise ValueError(f'JVM managed task compiler failed: {task_result!r}')
    array_src=(ROOT/'ports/jvm/examples/live/ArrayTools.HC').read_bytes()
    (native/'NativeArrays.HC').write_bytes(array_src+b"""
I64 cells[4]={12,-7,63,-128};
U8 octets[4];
I64 i,n,sum,v;
for(i=0;i<4;i++) {
  n=BumpCell(cells,i,3*i-7);
  sum=SumCells(cells,4);
  v=WriteByte(octets,i,130+i*145);
  "array %d %d %d %d\\n",i,n,sum,v;
}
I64 q;
q=-7; "local-array %d %d %d\\n",q,LocalPair(q),SumRecursive(q);
q=1; "local-array %d %d %d\\n",q,LocalPair(q),SumRecursive(q);
q=7; "local-array %d %d %d\\n",q,LocalPair(q),SumRecursive(q);
q=21; "local-array %d %d %d\\n",q,LocalPair(q),SumRecursive(q);
ExitAiwnios(0);
""")
    ref_array=run(binary,'-F','-dc','NativeArrays.HC',cwd=native,env=env,stdin=subprocess.DEVNULL,
                  stdout=subprocess.PIPE,stderr=subprocess.STDOUT).stdout
    expected_arrays=[r for r in ref_array.splitlines() if r.startswith((b'array ',b'local-array '))]
    if len(expected_arrays)!=8:
        raise ValueError(f'native compiler did not run array fixtures: {ref_array[-2000:]!r}')
    array_file=separate/'ArrayTools.HC'
    array_file.write_bytes(array_src)
    got_array=run(*java[:-1],'aiwnios.runtime.LiveArrayOracle',array_file,cwd=separate,env=runtime_env,
                  stdout=subprocess.PIPE).stdout.splitlines()
    if got_array!=expected_arrays:
        raise ValueError(f'Native/JVM array mismatch: {got_array!r} vs {expected_arrays!r}')
    record_src=(ROOT/'ports/jvm/examples/live/RecordTools.HC').read_bytes()
    (native/'NativeRecords.HC').write_bytes(record_src+b"""
LiveHeader rows[3];
LiveWord overlaid;
LivePacket packet;
I64 r,first,update,word;
MemSet(rows,0,sizeof(LiveHeader)*3);
overlaid.word=0x0102030405060708;
for(r=0;r<3;r++) {
  first=UpdateHeader(rows+r,270+r,400-r);
  update=HeaderAt(rows,r,17*r);
  word=UpdateLow(&overlaid,64+r);
  "record %d %d %d %d %d\\n",r,first,update,word,rows[r].counter;
}
MemSet(&packet,0,sizeof(LivePacket));
packet.tag=3;
for(r=0;r<3;r++) {
  first=UpdatePacket(&packet,r,260+7*r);
  "field-array %d %d %d %d\\n",r,first,packet.items[r],packet.bytes[1];
}
ExitAiwnios(0);
""")
    ref_record=run(binary,'-F','-dc','NativeRecords.HC',cwd=native,env=env,stdin=subprocess.DEVNULL,
                   stdout=subprocess.PIPE,stderr=subprocess.STDOUT).stdout
    expected_records=[r for r in ref_record.splitlines() if r.startswith((b'record ',b'field-array '))]
    if len(expected_records)!=6:
        raise ValueError(f'native compiler did not run record fixtures: {ref_record[-2000:]!r}')
    record_file=separate/'RecordTools.HC'
    record_file.write_bytes(record_src)
    got_record=run(*java[:-1],'aiwnios.runtime.LiveRecordOracle',record_file,cwd=separate,env=runtime_env,
                   stdout=subprocess.PIPE).stdout.splitlines()
    if got_record!=expected_records:
        raise ValueError(f'Native/JVM records mismatch: {got_record!r} vs {expected_records!r}')
    imports_src=(ROOT/'ports/jvm/examples/live/ImportedScore.HC').read_bytes()
    providers=b"""I64 Weight(I64 value,I64 multiplier) {return value*multiplier+value;}
I64 DifferentWeight(I64 x,I64 y) {return x-y;}
"""
    args=(-8,0,1,7,111,2000000000)
    calls=''.join(f'"import %d %d\\n",{i},Score({i});\n' for i in args).encode()
    (native/'NativeImports.HC').write_bytes(imports_src+providers+calls+b'ExitAiwnios(0);\n')
    ref_import=run(binary,'-F','-dc','NativeImports.HC',cwd=native,env=env,stdin=subprocess.DEVNULL,
                   stdout=subprocess.PIPE,stderr=subprocess.STDOUT).stdout
    expected_imports=[r for r in ref_import.splitlines() if r.startswith(b'import ')]
    if len(expected_imports)!=len(args):
        raise ValueError(f'native compiler did not run extern fixtures: {ref_import[-2000:]!r}')
    import_file=separate/'ImportedScore.HC'
    provider_file=separate/'Provider.HC'
    import_file.write_bytes(imports_src)
    provider_file.write_bytes(providers)
    got_import=run(*java[:-1],'aiwnios.runtime.LiveImportsOracle',import_file,provider_file,cwd=separate,
                   env=runtime_env,stdout=subprocess.PIPE).stdout.splitlines()
    if got_import!=expected_imports:
        raise ValueError(f'Native/JVM extern mismatch: {got_import!r} vs {expected_imports!r}')
    float_src=(ROOT/'ports/jvm/examples/live/FloatTools.HC').read_bytes()
    (native/'NativeFloats.HC').write_bytes(float_src+b"""
F64 z=0.0, sub=0.5;
F64 a=z/z, lom=-sub/z, him=sub/z;
"f64 %016x\\n",WeightedAverage(7,0.25,4)(I64);
"f64 %016x\\n",WeightedAverage(0,-0.5,-11)(I64);
"f64 %016x\\n",ThroughWeight(4.5,-7)(I64);
"f64 %016x\\n",ThroughWeight(-0.25,53)(I64);
"f64 %016x\\n",FloatToWord(a);
"f64 %016x\\n",FloatToWord(him);
"f64 %016x\\n",FloatToWord(lom);
"f64 %016x\\n",FloatToWord(-3.9);
"f64 %016x\\n",FloatToWord(3.9);
"f64 %016x\\n",WordToFloat(9007199254740993)(I64);
"f64 %016x\\n",FloatFlags(a,0.0);
"f64 %016x\\n",FloatFlags(0.0,a);
"f64 %016x\\n",FloatFlags(-0.0,0.0);
"f64 %016x\\n",FloatFlags(-1.0,0.0);
"f64 %016x\\n",FloatFlags(1.0,0.0);
"f64 %016x\\n",NegatedZero()(I64);
"f64 %016x\\n",WeightedAverage(2,1.25,7)(I64);
ExitAiwnios(0);
""")
    ref_float=run(binary,'-F','-dc','NativeFloats.HC',cwd=native,env=env,stdin=subprocess.DEVNULL,
                  stdout=subprocess.PIPE,stderr=subprocess.STDOUT).stdout
    expected_floats=[r for r in ref_float.splitlines() if r.startswith(b'f64 ')]
    if len(expected_floats)!=17:
        raise ValueError(f'native compiler did not run F64 fixtures: {ref_float[-2000:]!r}')
    float_file=separate/'FloatTools.HC'
    float_file.write_bytes(float_src)
    got_float=run(*java[:-1],'aiwnios.runtime.LiveFloatOracle',float_file,cwd=separate,
                  env=runtime_env,stdout=subprocess.PIPE).stdout.splitlines()
    if got_float!=expected_floats:
        raise ValueError(f'Native/JVM F64 mismatch: {got_float!r} vs {expected_floats!r}')
    mem_src=(ROOT/'ports/jvm/examples/live/FloatMemory.HC').read_bytes()
    (native/'NativeFloatMemory.HC').write_bytes(mem_src+b"""
F64 arr[4];
FloatRecord row;
F64 *unaligned=(arr(U8 *)+1)(F64 *);
I64 nan_bits=0x7ff8000000000442;
F64 nan=nan_bits(F64);
"fmem %016x\\n",StoreFloat(arr,0,-0.0)(I64);
"fmem %016x\\n",StoreFloat(arr,1,nan)(I64);
"fmem %016x\\n",StoreFloat(unaligned,2,5.75)(I64);
"fmem %016x\\n",AddFloat(unaligned,2,-3.25)(I64);
"fmem %016x\\n",PackedFloat(&row,-0.0)(I64);
"fmem %016x\\n",row.sample(I64);
F64 *stored = (&row)(U8 *)+17;
"fmem %016x\\n",stored[0](I64);
"fmem %016x\\n",PackedFloat(&row,11.5)(I64);
"fmem %016x\\n",LocalFloat(nan,0)(I64);
"fmem %016x\\n",LocalFloat(nan,1)(I64);
"fmem %016x\\n",LocalFloat(nan,2)(I64);
ExitAiwnios(0);
""")
    ref_mem=run(binary,'-F','-dc','NativeFloatMemory.HC',cwd=native,env=env,stdin=subprocess.DEVNULL,
                  stdout=subprocess.PIPE,stderr=subprocess.STDOUT).stdout
    expected_mem=[r for r in ref_mem.splitlines() if r.startswith(b'fmem ')]
    if len(expected_mem)!=11:
        raise ValueError(f'native compiler did not run F64 memory fixtures: {ref_mem[-2000:]!r}')
    mem_file=separate/'FloatMemory.HC'
    mem_file.write_bytes(mem_src)
    got_mem=run(*java[:-1],'aiwnios.runtime.LiveFloatMemoryOracle',mem_file,cwd=separate,
                env=runtime_env,stdout=subprocess.PIPE).stdout.splitlines()
    if got_mem!=expected_mem:
        raise ValueError(f'Native/JVM F64 memory mismatch: {got_mem!r} vs {expected_mem!r}')
    narrow_src=(ROOT/'ports/jvm/examples/live/NarrowTools.HC').read_bytes()
    cast_src=(ROOT/'ports/jvm/examples/live/NarrowCasts.HC').read_bytes()
    (native/'NativeNarrow.HC').write_bytes(narrow_src+cast_src+b"""
"narrow %d\\n",BumpI8(127);
"narrow %d\\n",BumpI8(-2);
"narrow %d\\n",BumpU8(255);
"narrow %d\\n",BumpU8(-2);
"narrow %d\\n",BumpI16(32767);
"narrow %d\\n",BumpI16(-2);
"narrow %d\\n",BumpU16(65535);
"narrow %d\\n",BumpU16(-2);
"narrow %d\\n",BumpI32(2147483647);
"narrow %d\\n",BumpI32(-2);
"narrow %d\\n",BumpU32(4294967295);
"narrow %d\\n",BumpU32(-2);
"narrow %d\\n",PromoteThenAdd(127,2);
"narrow %d\\n",PromoteThenAdd(511,255);
"narrow %d\\n",CarrierReturn(510);
"narrow %d\\n",BoolWord(510);
"narrow %d\\n",BoolWord(-1);
"narrow %d\\n",UnsignedOps(-1,3);
"narrow %d\\n",UnsignedOps(-1,-1);
"narrow %d\\n",BoolShift(-3);
"narrow %d\\n",CastParts(510);
"narrow %d\\n",CastParts(-2);
"narrow %d\\n",PutLow(0x1122334455667788,0xfedc);
F64 narrow_zero=0.0,narrow_one=1.0;
F64 narrow_infinity=narrow_one/narrow_zero,narrow_nan=narrow_zero/narrow_zero;
"narrow %d\\n",UByteFromFloat(-3.9);
"narrow %d\\n",UByteFromFloat(257.9);
"narrow %d\\n",UByteFromFloat(narrow_infinity);
"narrow %d\\n",IByteFromFloat(-3.9);
"narrow %d\\n",WideFromFloat(narrow_infinity);
"narrow %d\\n",WideFromFloat(narrow_nan);
"narrow %d\\n",WideFromFloat(-1.0);
"narrow %d\\n",BoolToFloat(-1)(I64);
"narrow %d\\n",LargeNarrowFloat(-1)(I64);
U8 base[32];
"narrow %d\\n",StoreI8((&base[1])(I8 *),0xdeadff01fe);
"narrow %d\\n",StoreI8((&base[1])(I8 *),-2);
"narrow %d\\n",StoreU8((&base[1])(U8 *),0xdeadff01fe);
"narrow %d\\n",StoreU8((&base[1])(U8 *),-2);
"narrow %d\\n",StoreI16((&base[1])(I16 *),0xdeadff01fe);
"narrow %d\\n",StoreI16((&base[1])(I16 *),-2);
"narrow %d\\n",StoreU16((&base[1])(U16 *),0xdeadff01fe);
"narrow %d\\n",StoreU16((&base[1])(U16 *),-2);
"narrow %d\\n",StoreI32((&base[1])(I32 *),0xdeadff01fe);
"narrow %d\\n",StoreI32((&base[1])(I32 *),-2);
"narrow %d\\n",StoreU32((&base[1])(U32 *),0xdeadff01fe);
"narrow %d\\n",StoreU32((&base[1])(U32 *),-2);
"narrow %d\\n",StoreBool((&base[5])(Bool *),510);
I64 narrow_memory_start=0x1122334455667788;
"narrow %d\\n",PutMemoryLow(&narrow_memory_start,0xfedc);
"narrow %d\\n",ReinterpretPointer((&narrow_memory_start)(U8 *));
"narrow %d\\n",FixedNarrow(0x18000);
"narrow %d\\n",FixedNarrow(-2);
ExitAiwnios(0);
""")
    ref_narrow=run(binary,'-F','-dc','NativeNarrow.HC',cwd=native,env=env,stdin=subprocess.DEVNULL,
                     stdout=subprocess.PIPE,stderr=subprocess.STDOUT).stdout
    expected_narrow=[r for r in ref_narrow.splitlines() if r.startswith(b'narrow ')]
    if len(expected_narrow)!=49:
        raise ValueError(f'native compiler did not run narrow integer fixtures: {ref_narrow[-2500:]!r}')
    narrow_file=separate/'NarrowTools.HC'
    cast_file=separate/'NarrowCasts.HC'
    narrow_file.write_bytes(narrow_src)
    cast_file.write_bytes(cast_src)
    got_narrow=run(*java[:-1],'aiwnios.runtime.LiveNarrowOracle',narrow_file,cast_file,cwd=separate,
                   env=runtime_env,stdout=subprocess.PIPE).stdout.splitlines()
    if got_narrow!=expected_narrow:
        raise ValueError(f'Native/JVM narrow mismatch: {got_narrow!r} vs {expected_narrow!r}')
    print(f'{len(expected_narrow)} narrow integer and Bool results matched native, including cast views and overflow.')
    print(f'{len(expected_mem)} F64 memory results matched native bit-for-bit; direct array indexing and frame bounds passed.')
    print(f'{len(expected_floats)} typed I64/F64 results matched native, including NaN and signed zero.')
    print(f'{len(expected_imports)} cross-module extern results matched native; unload, rebind and ABI checks passed.')
    print('Packed and fixed-array fields, struct indexing and union overlay matched native.')
    print('Live I64*/U8* indexed writes/reads and array sums matched native; invalid extents rejected.')
    print(task_result.decode(),end='')
    print(f'{len(units)} fresh .HC files / {len(functions)} functions compiled in a running JVM; '
          f'{len(got)} results matched native HCRT (locals, direct calls, recursion, if/while/for/do, named jumps).')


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
        build(work, b, boot, jdk, AIR_ROOT)
        run(jdk / 'bin/javac', '--release', '24', '-cp', work, '-d', work,
            *sorted(HERE.glob('Live*Oracle.java')))
        compare(work,b,boot,jdk)
        compare_exceptions(work,b,boot,jdk)
