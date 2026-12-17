#!/usr/bin/env python3
"""Compare authentic JVM prompt-submitted statements to native ExePutS2."""
import argparse
import sys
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


def large_includes(binary,native,env,argv,options):
    source=b'I64 Accumulate(I64 n){\n'+b'n+=1;\n'*160+b'return n;\n}\n'
    for dest in (native,options['cwd']): (dest/'Large.HC').write_bytes(source)
    (native/'LargeOracle.HC').write_bytes(
        b'#include "T:/Large.HC"\n"large include %d\\n",Accumulate(4);\nExitAiwnios(0);\n')
    reference=subprocess.run([binary,'-F','-dc','LargeOracle.HC'],cwd=native,env=env,
        stdin=subprocess.DEVNULL,capture_output=True,check=True,timeout=30)
    if b'large include 164' not in reference.stdout.splitlines():
        raise ValueError(f'Native large source reference failed: {reference.stdout[-2000:]!r}')
    isolate=options['cwd']
    (isolate/'Nested.HC').write_bytes(b'U0 Nest() {'+b'{'*140+b';'+b'}'*140+b'}\n')
    (isolate/'TokenLimit.HC').write_bytes(b'U0 TooLong() {'+b';'*34000+b'}\n')
    data=(b'#include "T:/Large.HC";\nAccumulate(4);\n#include "T:/Nested.HC";\n'
          b'#include "T:/TokenLimit.HC";\n21*2+9;\n')
    result=subprocess.run([*argv,'--definitions'],input=data,timeout=30,**options_for_run(options))
    wanted=(b' ans=0x000000A4=164\n>',b'Compiler: HolyC statement nesting exceeds 128\n>',
            b'Compiler: HolyC source exceeds the compiler token budget\n>',b' ans=0x00000033=51\n>',
            b'\nsession 2 2 51\ndefinitions 1\n')
    if result.returncode or not all(text in result.stdout for text in wanted) or not result.stdout.endswith(wanted[-1]):
        raise ValueError(f'Large include and recovery differed: {result.stdout!r} {result.stderr[-2000:]!r}')
    print('Large mounted source matches native and both parser bounds recover in the same prompt.')


def discarded_calls(binary,native,env,argv,options):
    cases=[
        ('I64 Hits[1];',None), ('U0 Touch(){Hits[0]+=1;}',None),
        ('I64 RunTouches(I64 n){I64 i;for(i=0;i<n;i++)Touch;return Hits[0];}',None),
        ('RunTouches(7);',7), ('Hits[0];',7),
        ('I64 Pick3(I64 a,I64 b,I64 c){return a+b+c;}',None),
        ('Pick3(1,2,SqrI64(5));',28),
        ('I64 Drop(I64 n){I64 i;for(i=0;i<n;i++)SqrI64(i);return i;}',None), ('Drop(5);',5),
    ]
    persistent_cases(binary,native,env,argv,options,'prompt-discarded-calls',cases,
                     b'session 4 0 5\ndefinitions 5')


def function_capabilities(binary,native,env,argv,options):
    cases=[
        ('I64 First(I64 x){return x+1;}',None), ('I64 Second(I64 x){return x+2;}',None),
        ('&First!=0;',1), ('&First!=&Second;',1),
        ('I64 Same(){return &First==&First;}',None), ('Same;',1), ('First(5);',6),
    ]
    persistent_cases(binary,native,env,argv,options,'prompt-function-capabilities',cases,
                     b'session 4 0 6\ndefinitions 3')
    retired=subprocess.run([*argv,'--capability'],timeout=10,**options_for_run(options),
        input=b'I64 Add(I64 x){return x+1;}\n&Add;\n')
    if retired.returncode or not retired.stdout.endswith(b'prompt-capability expired\n'):
        raise ValueError(f'Guest code token must retire at session EOF: {retired.stdout!r} {retired.stderr!r}')


def file_attachments(binary,native,env,argv,options):
    # Actual DolDoc CDocBin headers and embedded bytes, with a NUL within
    # one value and an attachment larger than the old 64 KiB literal budget.
    source=(b'U8 *Assets[2]={$IB,"<1>",BI=1$,$IB,"<2>",BI=2$};\n'
            b'I64 ReadAsset(){return Assets[0][0]+Assets[0][2]*10+Assets[1][73097]*100;}\n\0')
    a=b'1\0e'
    b=bytes(73097)+bytes([146])
    source+=struct.pack('<IIII',1,0,len(a),1)+a+struct.pack('<IIII',2,0,len(b),1)+b
    for dest in (native,options['cwd']): (dest/'Assets.HC').write_bytes(source)
    (native/'AssetsOracle.HC').write_bytes(
        b'#include "T:/Assets.HC"\n"registry attachment %d\\n",ReadAsset;\nExitAiwnios(0);\n')
    reference=subprocess.run([binary,'-F','-dc','AssetsOracle.HC'],cwd=native,env=env,
        stdin=subprocess.DEVNULL,capture_output=True,check=True,timeout=30)
    if b'registry attachment 15659' not in reference.stdout.splitlines():
        raise ValueError(f'Native HolyC attachment reference failed: {reference.stdout[-2000:]!r}')
    (options['cwd']/'BadAssets.HC').write_bytes(source[:-1])
    (options['cwd']/'MissingAssets.HC').write_bytes(source.replace(b'BI=2$',b'BI=3$'))
    data=(b'#include "T:/Assets.HC";\nReadAsset;\n#include "T:/BadAssets.HC";\n'
          b'#include "T:/MissingAssets.HC";\n21*2+9;\n')
    result=subprocess.run([*argv,'--definitions'],input=data,timeout=30,**options_for_run(options))
    want=(b'=15659\n>',b'Compiler: Invalid or duplicated DolDoc binary attachment',
          b'Compiler: Missing DolDoc binary attachment 3',b'=51\n>',b'\nsession 2 2 51\ndefinitions 2\n')
    if result.returncode or not all(marker in result.stdout for marker in want):
        raise ValueError(f'Embedded DolDoc bytes or recovery differed: {result.stdout!r} {result.stderr!r}')
    print('Native/JVM DolDoc binary literals matched, including embedded NUL and size above 64 KiB.')


def registry_commands(binary,native,env,argv,options):
    cases=[
        ('RegDft("JvmRegistry/Score","F64 RegistryScore=8.5;\\n");',0),
        ('RegDft("JvmRegistry/Score","F64 RegistryScore=90.0;\\n");',1),
        ('RegExe("JvmRegistry/Score");',0), ('RegistryScore;',8.5),
        ('RegDft("JvmRegistry/Value","6*7;\\n");',0),
        ('RegExe("JvmRegistry/Value");',42), ('RegExe("JvmRegistry/Missing");',0),
        ('RegExe("jvmRegistry/Value");',0),
    ]
    persistent_cases(binary,native,env,argv,options,'prompt-registry-commands',cases,
                     b'session 8 0 0\ndefinitions 1')
    include=(
        b'RegDft("JvmRegistry/Nested","I64 RegFromFile=43;\\n");\n'
        b'RegExe("JvmRegistry/Nested");\n'
        b'I64 ReadRegistryInSameFile(){return RegFromFile;}\n'
    )
    for dest in (native,options['cwd']): (dest/'RegistryNested.HC').write_bytes(include)
    (native/'RegistryNestedOracle.HC').write_bytes(
        b'#include "T:/RegistryNested.HC"\n"registry nested %d\\n",ReadRegistryInSameFile;\nExitAiwnios(0);\n')
    reference=subprocess.run([binary,'-F','-dc','RegistryNestedOracle.HC'],cwd=native,env=env,
        stdin=subprocess.DEVNULL,capture_output=True,check=True,timeout=30)
    if b'registry nested 43' not in reference.stdout.splitlines():
        raise ValueError(f'Native HolyC registry include test failed: {reference.stdout[-2000:]!r}')
    result=subprocess.run([*argv,'--definitions'],input=b'#include "T:/RegistryNested.HC";\nReadRegistryInSameFile;\n',
                          timeout=15,**options_for_run(options))
    if result.returncode or b'=43\n>' not in result.stdout or not result.stdout.endswith(b'\nsession 3 0 43\ndefinitions 2\n'):
        raise ValueError(f'Registry must publish to the current source hash: {result.stdout!r} {result.stderr!r}')
    print('Original HolyC compiled registry defaults and exposed the new symbol in the same include.')


def literal_storage(binary,native,env,argv,options):
    cases=[
        ('I64 Part(U8 *p,I64 i){return p[i];}',None),
        ('Part("abc",1);',98), ('Part("",0);',0),
        ('Part("A\\0Z",1);',0), ('Part("A\\0Z",2);',90),
        ('I64 Retain(){return Part("du" "rable",5);}',None),
        ('Retain;',108), ('1 + ;','error'), ('Retain;',108),
    ]
    persistent_cases(binary,native,env,argv,options,'prompt-literal-storage',cases,
                     b'session 6 1 108\ndefinitions 2')


def compound_division(binary,native,env,argv,options):
    cases=[
        ('I64 Signed(I64 n){n/=3;return n;}',None), ('Signed(-17);',-5),
        ('I64 Mixed(I64 n){n/=2.5;return n;}',None), ('Mixed(-17);',-6),
        ('I64 Unsigned(I64 n){U64 x=n;x/=3;return x;}',None),
        ('Unsigned(-1);',6148914691236517205),
        ('F64 DivideFloat(I64 n){F64 x=n;x/=4;return x;}',None), ('DivideFloat(17);',4.25),
        ('I64 Slots[2];',None), ('Slots[1]=-13;',-13), ('Slots[1]/=4;',-3), ('Slots[1];',-3),
    ]
    persistent_cases(binary,native,env,argv,options,'prompt-compound-division',cases,
                     b'session 7 0 -3\ndefinitions 5')


def assignment_expressions(binary,native,env,argv,options):
    cases=[
        ('I64 G;',None), ('I64 Chain(I64 n){I64 a,b;a=b=-n;return 100*a+b;}',None),
        ('Chain(7);',-707),
        ('I64 Nested(I64 n){I64 a=0,b=0;b=4+(a=n)*2;return 100*a+b;}',None),
        ('Nested(4);',412),
        ('I64 Mixed(I64 n){I64 a=n,b=1;b+=(a*=3);return 100*a+b;}',None),
        ('Mixed(3);',910),
        ('I64 Reuse(I64 n){I64 a=n,b=1;b=a++ + ++n;return 10000*a+100*b+n;}',None),
        ('Reuse(2);',30503),
        ('I64 Narrow(I64 n){I8 a;I64 b;b=a=n;return 100*a+b;}',None),
        ('Narrow(257);',357), ('Narrow(255);',155),
        ('I64 LocalAnd(I64 n){I64 a=2;return n&&(a=0);}',None),
        ('LocalAnd(3);',0),
        ('I64 Shift(I64 n){I64 a=n;a<<=2;a^=5;a|=8;a&=15;a>>=1;a%=3;return a;}',None),
        ('Shift(7);',1), ('Shift(2);',0),
        ('I64 Ptr(I64 *p){I64 zz;*p=zz=-*p;return zz;}',None),
        ('G=19;',19), ('Ptr(&G);',-19), ('G;',-19),
        ('F64 C(F64 x){F64 a,b;a=b=x*1.25;return a+b;}',None), ('C(7.);',17.5),
        ('1+;','error'), ('Chain(2);',-202),
    ]
    persistent_cases(binary,native,env,argv,options,'prompt-assignment-expressions',cases,
                     b'session 14 1 -202\ndefinitions 10')


def layout_queries(binary,native,env,argv,options):
    cases=[
        ('sizeof(I64);',8), ('sizeof(U8*);',8), ('sizeof(F64);',8),
        ('I16 a[3][4];',None), ('sizeof(a);',24),
        ('class TinyRecord{U8 tag;I64 value;I16 flags[3];}; TinyRecord state;',None),
        ('sizeof(TinyRecord);',15), ('offset(TinyRecord.value);',1),
        ('offset(state.flags);',9), ('sizeof(TinyRecord.flags);',6),
        ('sizeof(state.flags);',6),
        ('I64 LocalSize(){I16 cells[6];return sizeof(cells);}',None), ('LocalSize;',12),
        ('I64 TinySize(){TinyRecord x;return sizeof(x)+offset(x.value);}',None), ('TinySize;',16),
        ('offset(TinyRecord.nope);','error'), ('sizeof(I32);',4),
    ]
    persistent_cases(binary,native,env,argv,options,'prompt-layout-queries',cases,
                     b'session 12 1 4\ndefinitions 4')


def record_locals(binary,native,env,argv,options):
    cases=[
        ('class TinyRecord{U8 tag;I64 value;I16 flags[3];}; TinyRecord state;',None),
        ('I64 Bump(I64 *p){*p+=2;return *p;}',None),
        ('I64 Update(TinyRecord *p){p->tag=5;p->value=31;return p->tag;}',None),
        ('I64 Packed(I64 n){TinyRecord r;r.tag=7;r.value=n;r.flags[1]=-9;'
         'Bump(&r.value);return r.tag*1000+r.value*10+r.flags[1];}',None),
        ('Packed(8);',7091), ('Packed(-3);',6981),
        ('I64 Address(){TinyRecord r;Update(&r);return r.tag+r.value;}',None),
        ('Address;',36),
        ('I64 Array(I64 n){TinyRecord cells[2];cells[0].value=n;cells[1].value=21;'
         'return cells[0].value+cells[1].value;}',None),
        ('Array(42);',63),
        ('I64 Mix(I64 n){TinyRecord r;I64 x=n,buf[2];r.tag=7;r.value=30;buf[1]=1;'
         'Bump(&x);Bump(&r.value);return x+r.tag+r.value+buf[1];}',None),
        ('Mix(10);',52),
        ('I64 Nest(I64 n){TinyRecord r;I64 q=0;r.value=n;if(n>1)q=Nest(n-1);return q+r.value;}',None),
        ('Nest(8);',36),
        ('I64 Leak(){TinyRecord r;return &r;}','error'),
        ('I64 LeakField(){TinyRecord r;return &r.value;}','error'),
        ('I64 LeakArray(){TinyRecord r[2];return &r[1].value;}','error'),
        ('Packed(4);',7051),
    ]
    persistent_cases(binary,native,env,argv,options,'prompt-record-locals',cases,
                     b'session 7 3 7051\ndefinitions 8')


def scalar_records(binary,native,env,argv,options):
    cases=[
        ('CColorROPU32 color;',None), ('color=0x12345678;',0x12345678),
        ('color.c0.color;',0x78), ('color.c0.rop;',0x56),
        ('color.c1.color;',0x34), ('color.c1.rop;',0x12),
        ('color.c1.rop=231;',231), ('color;',0xe7345678),
        ('CDC dc;',None), ('dc.color=0x12345678;',0x12345678),
        ('dc.color.c1.rop;',0x12),
        ('I64 ColorLocal(){CColorROPU32 c;c=0x11223344;return c.c0.rop;}',None),
        ('ColorLocal;',51),
        ('I64 ColorWrite(){CColorROPU32 c;c=0x12345678;c.c0.color=9;c.c1.rop=3;return c;}',None),
        ('ColorWrite;',0x03345609),
        ('I64 LeakColor(){CColorROPU32 c;return &c.c1.rop;}','error'),
        ('ColorLocal;',51),
    ]
    persistent_cases(binary,native,env,argv,options,'prompt-scalar-records',cases,
                     b'session 12 1 51\ndefinitions 4')


def integral_arguments(binary,native,env,argv,options):
    cases=[
        ('I64 Preserve(Bool x){return x;}',None), ('Preserve(7);',7), ('Preserve(-1);',-1),
        ('I64 MixWidths(I8 a,U8 b,I16 c,U16 d,I32 e,U32 f){return a+b+c+d+e+f;}',None),
        ('MixWidths(255,255,65535,65535,4294967295,4294967295);',4295033082),
        ('MixWidths(256,256,65536,65536,4294967296,4294967296);',0),
        ('I64 Rop(CColorROPU32 color){return color.c1.rop;}',None),
        ('Rop(0x12345678);',18),
        ('I64 Echo(I64 x){return Preserve(x)+Rop(x);}',None),
        ('Echo(19);',19),
        ('1+;','error'), ('Echo(51);',51),
    ]
    persistent_cases(binary,native,env,argv,options,'prompt-integral-arguments',cases,
                     b'session 7 1 51\ndefinitions 4')


def intrinsic_truth(binary,native,env,argv,options):
    cases=[
        ('ToBool(0);',0), ('ToBool(-1);',1), ('ToBool(42);',1),
        ('ToBool(0.5);',1), ('ToBool(-0.75);',1),
        ('ToBool(0.);',0), ('ToBool(-0.);',0),
        ('I64 Truth(F64 x){return 50+ToBool(x);}',None),
        ('Truth(0.);',50), ('Truth(-0.);',50), ('Truth(0.01);',51),
    ]
    persistent_cases(binary,native,env,argv,options,'prompt-intrinsic-truth',cases,
                     b'session 10 0 51\ndefinitions 1')


def comma_expressions(binary,native,env,argv,options):
    cases=[
        ('I64 SeqSteps(I64 n){I64 i,j,total=0;for(i=0,j=n;i<j;i++,j--) total+=10*i+j;return total;}',None),
        ('SeqSteps(7);',82), ('SeqSteps(2);',2), ('SeqSteps(0);',0),
        ('I64 StepsTrack=0;',None),
        ('I64 TouchComma(I64 n){StepsTrack=StepsTrack*10+n;return n;}',None),
        ('(TouchComma(1),TouchComma(2),TouchComma(3));',3), ('StepsTrack;',123),
        ('I64 VarComma(I64 n){I64 a=0,b=0;return (a=n,b=a*2,b-1);}',None),
        ('VarComma(26);',51),
        ('F64 FloatComma(F64 n){F64 a=0.,b=0.;return (a=n+0.25,b=a*2.,b);}',None),
        ('FloatComma(6.75);',14.0), ('FloatComma(-1.5);',-2.5),
        ('I64 CommaShort(I64 n){I64 a=0;n&&(a=2,a+=3);return a;}',None),
        ('CommaShort(0);',0), ('CommaShort(5);',5),
        ('1+;','error'), ('VarComma(10);',19),
    ]
    persistent_cases(binary,native,env,argv,options,'prompt-comma',cases,
                     b'session 11 1 19\ndefinitions 6')


def register_keywords(binary,native,env,argv,options):
    cases=[
        ('class HintRecord{I64 value;}; HintRecord hints;',None),
        ('I64 RegHint(HintRecord *input){HintRecord reg *p=input;I64 noreg a=5;I64 reg b=11;'
         'p->value=a+b;return p->value;}',None),
        ('RegHint(&hints);',16), ('hints.value;',16),
        ('I64 RegLoop(I64 n){I64 reg i;I64 noreg j=0;for(i=0;i<n;i++)j+=i;return j;}',None),
        ('RegLoop(11);',55), ('RegLoop(0);',0),
        ('I64 RegBump(I64 *p){*p+=11;return *p;}',None),
        ('I64 AddressStack(){I64 noreg x=40;RegBump(&x);return x;}',None),
        ('AddressStack;',51),
        ('F64 FrameFloat(F64 n){F64 noreg a=n;a+=0.125;return a;}',None),
        ('FrameFloat(-0.75);',-0.625),
        ('I64 FrameWidths(){I8 noreg a=-2;U16 noreg b=4096;a--;return b+a;}',None),
        ('FrameWidths;',4093),
        ('I64 EscapeStack(){I64 noreg x=40;return &x;}','error'),
        ('RegLoop(0);',0),
    ]
    persistent_cases(binary,native,env,argv,options,'prompt-register-keywords',cases,
                     b'session 8 1 0\ndefinitions 7')


def addressable_locals(binary,native,env,argv,options):
    cases=[
        ('I64 Bump(I64 *p){*p=*p+3;return *p;}',None),
        ('I64 BumpArg(I64 n){Bump(&n);return n;}',None),
        ('BumpArg(8);',11), ('BumpArg(-4);',-1),
        ('I64 Swap(I64 *a,I64 *b){I64 t=*a;*a=*b;*b=t;return 0;}',None),
        ('I64 LocalSwap(I64 n){I64 x=n,y=18;Swap(&x,&y);return x*10+y;}',None),
        ('LocalSwap(6);',186),
        ('I64 LocalMixed(I64 n){I64 a[3],x=n;a[0]=6;a[2]=9;Bump(&x);return a[0]*100+a[2]*10+x;}',None),
        ('LocalMixed(5);',698),
        ('I64 Escape(I64 n){return &n;}','error'),
        ('F64 BumpF(F64 *p){*p=*p+0.125;return *p;}',None),
        ('F64 FloatArg(F64 n){BumpF(&n);BumpF(&n);return n;}',None),
        ('FloatArg(-0.75);',-0.5),
        ('I64 Aliased(I64 *a,I64 *b){*a=4;*b=*b+7;return *a;}',None),
        ('I64 Both(I64 x){Aliased(&x,&x);return x;}',None), ('Both(15);',11),
    ]
    persistent_cases(binary,native,env,argv,options,'prompt-addressable-locals',cases,
                     b'session 6 1 11\ndefinitions 9')


def comparisons(binary,native,env,argv,options):
    cases=[
        ('I64 Hits=0;',None), ('I64 Touch(I64 n){Hits=Hits*10+n;return n;}',None),
        ('Touch(3)<Touch(2)<Touch(1);',0), ('Hits;',321),
        ('Touch(1)<Touch(2)<Touch(3);',1), ('Hits;',321123),
        ('Touch(1)<Touch(2)<Touch(3)<Touch(4);',1), ('Hits;',3211231234),
        ('-3.0<0.25<0.5;',1), ('-3.0<0.25<0.1;',0),
        ('0<2<2.1;',1), ('2<3.0<2;',0),
        ('(3<2)<1;',0), ('(4<3)<2;',0), ('4<3<2;',0), ('0<(0<1);',1),
        ('0<1<(0||3);',0), ('0<1<=(0||3);',1),
        ('I64 InRange(F64 r){return -1.5<=r<1.5;}',None),
        ('InRange(-1.5);',1), ('InRange(1.5);',0),
    ]
    persistent_cases(binary,native,env,argv,options,'prompt-comparison-chains',cases,
                     b'session 18 0 0\ndefinitions 3')


def equality_chains(binary,native,env,argv,options):
    cases=[
        ('I64 Hits=0;',None), ('I64 Touch(I64 n){Hits=Hits*10+n;return n;}',None),
        ('I64 Match(I64 p,I64 a,I64 b,I64 c){return p==a==b==c;}',None),
        ('Match(1,1,0,0);',0), ('Match(1,0,0,0);',0), ('Match(1,0,1,0);',0),
        ('Match(1,1,1,1);',1), ('Match(2,2,2,2);',1), ('Match(2,1,1,2);',0),
        ('2==2==2;',1), ('1==1==0==0;',0),
        ('(2==2)==1;',1), ('2==(2==1);',0),
        ('(2==2==2)==1;',1), ('(2==2==1)==0;',1),
        ('(1<2)==1;',1), ('1<2==1;',0), ('1<2==2;',1), ('1==2<3;',1),
        ('1!=2!=1;',1), ('1!=2==2;',1), ('2==2!=2;',0),
        ('Touch(2)==Touch(2)==Touch(2);',1), ('Hits;',222),
        ('Touch(2)==Touch(9)==Touch(1);',0), ('Hits;',222291),
    ]
    persistent_cases(binary,native,env,argv,options,'prompt-equality-chains',cases,
                     b'session 23 0 222291\ndefinitions 3')


def game_operators(binary,native,env,argv,options):
    cases=[
        ('I64 GMask(F64 x,F64 y){if(x|y)return 1;return 0;}',None),
        ('GMask(0.5,0.);',1), ('GMask(0.,0.);',0),
        ('I64 GBit(F64 x,F64 y){return (x|y)(I64);}',None),
        ('GBit(0.5,0.);',0x3fe0000000000000), ('GBit(1.0,2.0);',0x7ff0000000000000),
        ('I64 GMasked(F64 x,F64 y){return (x&y)(I64);}',None), ('GMasked(1.0,2.0);',0),
        ('I64 GXor(F64 x,F64 y){return (x^y)(I64);}',None), ('GXor(1.0,1.0);',0),
        ('I64 GNum(F64 x,F64 y){return x|y;}',None), ('GNum(1.5,0.);',1),
        ('I64 GPr(I64 v){return v`2.0;}',None), ('GPr(3);',9),
        ('I64 GPl(F64 v){return v`1.25;}',None), ('GPl(16.);',32),
        ('I64 LoopUntil(I64 x){return x<5;}',None),
        ('I64 Counter(){I64 x=0;do{x++;}while(LoopUntil(x));return x;}',None),
        ('Counter;',5),
    ]
    persistent_cases(binary,native,env,argv,options,'prompt-game-operators',cases,
                     b'session 10 0 5\ndefinitions 9')


def short_circuit(binary,native,env,argv,options):
    cases=[
        ('I64 Hits;',None),
        ('I64 Touch(I64 n){Hits=Hits*10+n;return n;}',None),
        ('0&&Touch(1);',0), ('1||Touch(2);',1), ('Hits;',0),
        ('-2&&Touch(3);',1), ('Hits;',3), ('0||Touch(5);',1), ('Hits;',35),
        ('Touch(6)&&(0||Touch(7));',1), ('Hits;',3567),
        ('I64 Pick3(I64 a,I64 b,I64 c){return a+b+c;}',None),
        ('Pick3(SqrI64(5),1&&(0||Touch(8)),3);',29), ('Hits;',35678),
        ('I64 TestF(F64 n){return n&&Touch(9);}',None),
        ('TestF(-0.0);',0), ('TestF(0.5);',1), ('Hits;',356789),
        ('I64 Safe(I64 n){return n&&(10/n);}',None), ('Safe(0);',0), ('Safe(2);',1),
        ('I64 Saved[2];',None), ('Saved[1]=7&&(0||Touch(9));',1), ('Saved[1];',1),
        ('0^^-2;',1), ('3^^4;',0),
    ]
    persistent_cases(binary,native,env,argv,options,'prompt-logical-short-circuit',cases,
                     b'session 20 0 0\ndefinitions 6')


def primitive_views(binary,native,env,argv,options):
    cases=[
        ('I64 Values[4];',None), ('Values[1]=0x8000000212345678;',-9223372027959421320),
        ('Values[1].i32[1];',-2147483646), ('Values[1].u32[1];',2147483650),
        ('Values[1].u8[0];',120), ('Values[1].i16[0]=-2;',-2),
        ('Values[1].u16[0];',65534), ('Values[1].i32[0];',305463294),
        ('Values[1].i32[1];',-2147483646),
        ('I64 LocalPart(I64 n){I64 a[2];a[1]=n;return a[1].i32[1];}',None),
        ('LocalPart(0x8000000212345678);',-2147483646),
    ]
    persistent_cases(binary,native,env,argv,options,'prompt-primitive-views',cases,
                     b'session 9 0 -2147483646\ndefinitions 2')


def kernel_floating_literals(binary,native,env,argv,options):
    # The raw E3 alias in KernelA.HH is a single HolyC source byte, not UTF-8.
    expressions=(b"pi",b"\xe3",b"pi+\xe3",b"0xBFF4000000000000(F64)",b"0x8000000000000000(F64)")
    (native/"KernelFloatLiteral.HC").write_bytes(
        b''.join(b'"literal %016x\\n",('+x+b')(I64);\n' for x in expressions)+b'ExitAiwnios(0);\n')
    reference=subprocess.run([binary,'-F','-dc','KernelFloatLiteral.HC'],cwd=native,env=env,
        stdin=subprocess.DEVNULL,capture_output=True,check=True,timeout=30)
    expected=re.findall(rb'^literal ([0-9a-fA-F]{16})$',reference.stdout,re.M)
    if len(expected)!=len(expressions):
        raise ValueError(f'Native float literal reference failed: {reference.stdout[-1000:]!r}')
    for source,bits in zip(expressions,expected,strict=True):
        result=subprocess.run([*argv,"--session"],input=source+b';\n',timeout=10,**options_for_run(options))
        signed=int.from_bytes(bytes.fromhex(bits.decode("ascii")),byteorder="big",signed=True)
        if result.returncode or not result.stdout.endswith(f'\nsession 1 0 {signed}\n'.encode()):
            raise ValueError(f'Kernel float literal {source!r} mismatch: {result.stdout!r}, {result.stderr[-2000:]!r}')
    print(f'{len(expected)} raw kernel F64 constant/expression bits matched native (including CP437 and negative zero).')

def platform_functions(binary,native,env,argv,options):
    cases=[
        ('SqrI64(-13);',169), ('Sqrt(144.0);',12.0),
        ('I64 Hyp2(I64 a,I64 b){return SqrI64(a)+SqrI64(b);}',None),
        ('Hyp2(5,12);',169),
        ('F64 Hyp(I64 a,I64 b){return Sqrt(Hyp2(a,b));}',None),
        ('Hyp(5,12);',13.0), ('I64 SqrI64=9;','error'),
    ]
    persistent_cases(binary,native,env,argv,options,'prompt-platform-functions',cases,
                     b'session 4 1 4623507967449235456\ndefinitions 2',native_float_direct=True)


def pointer_parameters(binary,native,env,argv,options):
    cases=[
        ('I64 Slots[4];',None), ('Slots[0]=2;',2), ('Slots[1]=41;',41),
        ('class LeftWord{I64 word;}; class RightWord{I64 ignored,word;}; '
         'I64 Pair(LeftWord *p,RightWord *q){return p->word*10+q->word;}',None),
        ('Pair(&Slots[0],&Slots[0]);',61),
        ('I64 Later(LeftWord *p,RightWord *q){return Pair(p,q)+1;}',None),
        ('Later(&Slots[0],&Slots[0]);',62), ('Slots[1]=71;',71),
        ('Later(&Slots[0],&Slots[0]);',92),
    ]
    persistent_cases(binary,native,env,argv,options,'prompt-pointer-parameters',cases,
                     b'session 6 0 92\ndefinitions 3')


def void_functions(binary,native,env,argv,options):
    cases=[
        ('I64 SavedValue;',None), ('U0 SetIt(I64 n){SavedValue=n;return;}',None),
        ('U0 SetImplicit(I64 n){SavedValue=n;}',None), ('U0 SetEmpty(){}',None),
        ('SetIt(42);',0), ('SavedValue;',42), ('SetImplicit(34);',34),
        ('SavedValue;',34), ('SetEmpty;',0),
        ('U0 NoData;','error'),
        ('I64 ReadAfter(I64 x){SetIt(x);return SavedValue;}',None), ('ReadAfter(93);',93),
    ]
    persistent_cases(binary,native,env,argv,options,'prompt-void-functions',cases,
                     b'session 6 1 93\ndefinitions 5')


def floating_void_tail(binary,native,env,argv,options):
    # Native PrsFun exposes the last expression through U0's word ABI.
    # ExePutS2 returns a signed word even for -0.0, unlike a numeric conversion.
    def word(value):
        return struct.unpack('>q',struct.pack('>d',value))[0]
    cases=[
        ('F64 TailValue;',None),
        ('U0 LiteralTail(){0.25;}',None), ('LiteralTail;',word(0.25)),
        ('U0 SetTail(F64 n){TailValue=n;}',None), ('SetTail(-13.25);',word(-13.25)),
        ('TailValue;',-13.25), ('SetTail(-0.0);',word(-0.0)),
        ('U0 MathTail(F64 n){TailValue=n*2.5;}',None),
        ('MathTail(7.5);',word(18.75)), ('TailValue;',18.75),
        ('U0 CastTail(){TailValue=19;}',None), ('CastTail;',word(19.0)),
        ('U0 BareReturn(){TailValue=6.75;return;}',None),
        ('BareReturn;',0), ('TailValue;',6.75),
        ('1+;','error'),
        ('I64 LaterTail(){MathTail(3.);return TailValue;}',None), ('LaterTail;',7),
    ]
    persistent_cases(binary,native,env,argv,options,'prompt-floating-void-tail',cases,
                     b'session 10 1 7\ndefinitions 7')


def multidimensional_arrays(binary,native,env,argv,options):
    cases=[
        ('I16 Elevation[1024][1024];',None), ('Elevation[1][1023]=-45;',-45),
        ('Elevation[1][1023]+Elevation[2][0]+Elevation[1023][1023];',-45),
        ('class SmallRec{I64 a,b;}; SmallRec Cells[2][3][4];',None),
        ('I64 Mix(){Cells[0][2][1].b=71;Cells[1][0][3].a=17;return Cells[0][2][1].b+Cells[1][0][3].a;}',None),
        ('Mix;',88), ('Cells[1][0][2].a;',0),
        ('I64 Local(I64 n){I64 board[2][3];board[1][2]=n;board[0][2]=7;return board[1][2]+board[0][2];}',None),
        ('Local(45);',52), ('I64 Oversized[65536][65536];','error'),
    ]
    persistent_cases(binary,native,env,argv,options,'prompt-multidimensional-arrays',cases,
                     b'session 5 1 52\ndefinitions 4')


def evaluated_arrays(binary,native,env,argv,options):
    cases=[
        ('I64 Width(I64 n){return n+1;}',None),
        ('I64 Sized[Width(2)]={3,7};',None), ('Sized[2];',7),
        ('class DynamicRecordCase{I64 first,second;}; DynamicRecordCase Cells[Width(1)];',None),
        ('I64 Measured(){Cells[1].first=84;Cells[0].second=7;return Cells[1].first+Cells[0].second;}',None),
        ('Measured;',91), ('Cells[1].second;',0), ('I64 Impossible[Width(-1)];','error'),
    ]
    persistent_cases(binary,native,env,argv,options,'prompt-evaluated-array-extents',cases,
                     b'session 3 1 0\ndefinitions 4')


def game_declarations(binary,native,env,argv,options):
    # These are fresh source commands, not a precompiled game fixture.
    # A new command has a fresh compiler heap, so all types, defaults,
    # image pointers and static slots have to survive a genuine rebind.
    cases=[
        ('F64 GRem(F64 x,F64 y){return x%y;}',None),
        ('GRem(7.5,2.);',1.5), ('GRem(-7.5,2.);',-1.5),
        ('F64 GCRem(F64 x,F64 y){x%=y;return x;}',None),
        ('GCRem(7.5,-2.);',1.5), ('GCRem(-7.5,-2.);',-1.5),
        ('GCRem(1.,0.1);',0.), # drem would return a result close to 0.1
        ('I64 GIntRem(I64 a,I64 b){return a%b;}',None), ('GIntRem(7,3);',1),
        ('class GField{U8 bits[(4*10+7)/8];}; '
         'I64 GSize(){I64 buf[2*3];buf[5]=12;return buf[5]+sizeof(GField);}',None),
        ('GSize;',17),
        ('class GBase { I64 key; }; class GChild:GBase { I64 val; }; GChild item;',None),
        ('item.key=11;',11),('item.val=40;',40),
        ('I64 GSum(GChild *it){return it->key+it->val;}',None),('GSum(&item);',51),
        ('I64 GStatic(){static I64 x=2; static Bool active=TRUE; if(active) x++;return x;}',None),
        ('GStatic;',3), ('GStatic;',4),
        ('I64 GOther(){static I64 x=22;return ++x;}',None), ('GOther;',23), ('GStatic;',5),
        ('public class GFrame { U8 *images[2]; F64 dt; }; '
         'GFrame imgs[2]={{{"ab","cd"},2./8},{{"ef","gh"},0.5}};',None),
        ('imgs[0].images[1][1];',100), ('imgs[1].dt;',0.5), ('imgs[1].images[0][1];',102),
        ('I64 gdirt=5,ggrass=7,gtree=8;',None),
        ('I64 *blocks[3]=&gdirt,&ggrass,&gtree;',None), ('*blocks[1];',7),
        ('I64 GTable[2][3]={{1,2,3},{4,5,6}};',None), ('GTable[1][2];',6),
        ('I64 GPartial[2][3]={{1}};',None), ('GPartial[0][2]+GPartial[1][2];',1),
        ('public I64 GDef(I64 n,I64 y=4|2,F64 x=7.5) {return n+2*x+y;}',None),
        ('GDef(30);',51), ('GDef(10,1,20.);',51),
        ('I64 GFail(){static I64 x=2;return x+;}','error'),
        ('I64 GFail(){static I64 x=7;return x;}',None),('GFail;',7),
        ('I64 GInvalid[2]={1,2,3};','error'), ('I64 GInvalid[2]={9};',None),
        ('GInvalid[1];',9), ('51;',51),
    ]
    persistent_cases(binary,native,env,argv,options,'prompt-game-declarations',cases,
                     b'session 25 2 51\ndefinitions 18')


def game_linkage(binary,native,env,argv,options):
    # The original identifier bytes are distinct, but neither is valid
    # stand-alone UTF-8. Rebind the first include before compiling the second.
    for dest in (native,options['cwd']):
        (dest/'Names.HC').write_bytes(b'I64 Dip\xe9(I64 x){return x+1;}\n'
                                      b'I64 Dip\xea(I64 x){return x+2;}\n')
        (dest/'UseNames.HC').write_bytes(b'I64 GBytes(){return Dip\xe9(20)+Dip\xea(28);}\n')
    cases=[
        ('#include "T:/Names.HC";',None), ('#include "T:/UseNames.HC";',None),
        ('GBytes;',51),
        ('extern I64 GCalc(I64 n);',None),
        ('I64 GCall(I64 n){return GCalc(n)+1;}',None),
        ('GCall(25);','error'),
        ('I64 GCalc(F64 n){return n*2;}','error'),
        ('I64 GCalc(I64 n){return n*2;}',None),
        ('GCall(25);',51), ('I64 GCalc(I64 n){return n*2;}','error'),
        ('GCall(25);',51),
        ('class GA {I64 n;}; GA ga;',None),
        ('extern GA *GGet(I64 x);',None),
        ('I64 GCheck(I64 x){return GGet(x)->n;}',None),
        ('GA *GGet(I64 x){ga.n=x;return &ga;}',None), ('GCheck(51);',51),
    ]
    persistent_cases(binary,native,env,argv,options,'prompt-game-linkage',cases,
                     b'session 4 3 51\ndefinitions 8')


def guarded_reads(binary,native,env,argv,options):
    cases=[
        ('I64 GGuard(I64 a){I64 x;Bool fire;if(a){fire=TRUE;x=51;}else fire=FALSE;if(fire)return x;return 0;}',None),
        ('GGuard(1);',51),
        ('GGuard(0);',0),
        ('I64 GFirst(I64 n){I64 x,r=0;Bool first=TRUE;while(n--){if(first)first=FALSE;else r+=x;x=17;}return r;}',None),
        ('GFirst(4);',51),
        ('I64 GBoard(I64 n){I64 x=0,y=0,i;while(!(100<=x<400)||!(100<=y<400)||i<0){x=n;y=n;i=51;}return i;}',None),
        ('GBoard(112);',51),
        ('I64 GLeak(I64 skip){I64 x;if(skip || (x=7)) return x;return 0;}','error'),
        ('I64 GWrong(I64 n){I64 x;Bool ok=FALSE;if(n){ok=TRUE;if(n>3)x=12;}if(ok)return x;return 0;}','error'),
        ('51;',51),
    ]
    persistent_cases(binary,native,env,argv,options,'prompt-guarded-reads',cases,
                     b'session 5 2 51\ndefinitions 3')


def switch_tags(binary,native,env,argv,options):
    cases=[
        ('I64 GTag(I64 n){I64 x;switch(n){case 0:x=13;break;case 1:x=51;break;}return x;}',None),
        ('GTag(0);',13), ('GTag(1);',51), ('GTag(2);','error'),
        ('F64 GTagF(I64 n){F64 x;switch(n){case 1:x=1.5;break;case 2:x=2.5;break;}return x;}',None),
        ('GTagF(2);',2.5), ('GTagF(3);','error'),
        ('I64 GEx(I64 n){I64 x,i,t=0;switch(n){case 0:x=8;break;case 1:x=51;break;}for(i=0;i<x;i++)t++;return t;}',None),
        ('GEx(1);',51), ('GEx(2);','error'),
        # A miss that might already have a value, or might skip the read,
        # cannot safely be moved to a guaranteed runtime failure.
        ('I64 GEarly(I64 n){I64 x;if(n>3)x=12;switch(n){case 1:x=3;break;}return x;}','error'),
        ('I64 GExit(I64 n){I64 x;switch(n){case 1:x=3;break;}if(!n)return 0;return x;}','error'),
        ('51;',51),
    ]
    persistent_cases(binary,native,env,argv,options,'prompt-switch-tags',cases,
                     b'session 5 5 51\ndefinitions 3',native_float_direct=True)


def source_varargs(binary,native,env,argv,options):
    cases=[
        ('U0 Dbg(U8*,...) {}',None),
        ('I64 GCount(...){return argc;}',None),
        ('GCount;',0),
        ('GCount();',0),
        ('GCount(1,2,3);',3),
        ('I64 GSum(I64 x,...){I64 n;for(n=0;n<argc;n++)x+=argv[n];return x;}',None),
        ('GSum(12,13,26);',51),
        ('GSum(51);',51),
        ('F64 GMul(F64 x,...){return x*argv[0](F64);}',None),
        ('GMul(4.,12.75);',51.0),
        ('I64 GPair(I64 n,...){return n+GSum(argv[0],argv[1],argv[2])+argv[3];}',None),
        ('GPair(1,2,3,4,41);',51),
        ('51;',51),
        ('I64 GDbg(){Dbg("x");Dbg("y",12,0.5);return 51;}',None),('GDbg;',51),
    ]
    persistent_cases(binary,native,env,argv,options,'prompt-source-varargs',cases,
                     b'session 9 0 51\ndefinitions 6')


def game_views(binary,native,env,argv,options):
    cases=[
        ('U8 *labels[2]={"red","green"};',None), ('U8 **ref=labels;',None),
        ('ref[0][1]+ref[1][2];',202),
        ('class PairX{F64 x,y;}; class PairY{I64 flags; PairX *xy;}; PairX x1;PairY y1;',None),
        ('F64 GNested(){y1.xy=&x1;x1.x=51.;return y1.xy->x;}',None),('GNested;',51.),
        ('I64 GNoWarn(I64 a,I64 b,I64 c){no_warn a,b;return c;}',None), ('GNoWarn(0,0,51);',51),
        ('I64 GTail(I64 a){a+7;}',None), ('GTail(44);',51),
        ('I64 GBare(I64 a){if(a)a=1;else a=2;}',None), ('GBare(0);',0),
        ('I64 GBadWarn(I64 a){no_warn unknown;return a;}','error'), ('51;',51),
    ]
    persistent_cases(binary,native,env,argv,options,'prompt-game-views',cases,
                     b'session 6 1 51\ndefinitions 8')


def initialized_arrays(binary,native,env,argv,options):
    cases=[
        ('I64 Numbers[4]={3,5}, Spare[2];',None),
        ('Numbers[0]*100+Numbers[1]*10+Numbers[3]+Spare[1];',355),
        ('U8 *Words[3]={"ab","cd"}, *Again[2];',None),
        ('Words[1][1];',100), ('Words[2]==Words[1]&&Again[0]==0;',1),
        ('U8 *Saved="end";',None), ('Saved[1];',110),
        ('I16 Small[3]={-2,32767};',None), ('Small[0]+Small[1]+Small[2];',65532),
        ('I64 TooMany[2]={1,2,3};','error'), ('I64 TooMany[2]={7};',None),
        ('I64 Kept(){return Words[0][0]+TooMany[0];}',None), ('Kept;',104),
    ]
    persistent_cases(binary,native,env,argv,options,'prompt-array-initializers',cases,
                     b'session 6 1 104\ndefinitions 8')


def global_arrays(binary,native,env,argv,options):
    cases=[
        ('I64 Slots[16], Neighbor[16];',None), ('Slots[2];',0),
        ('Slots[2]=41;',41), ('Neighbor[2];',0),
        ('U8 Small[16];',None), ('Small[8]=255;',255), ('Small[8];',255),
        ('I16 Words[8];',None), ('Words[3]=-2;',-2), ('Words[3];',-2),
        ('F64 Gains[4];',None), ('Gains[1]=0.125;',0.125), ('Gains[1];',0.125),
        ('I64 TooMany[65537];','error'), ('I64 NestedInit[2][3]={{1},{2,3,4,5}};','error'),
        ('I64 TooManyValues[2]={1,2,3};','error'),
        ('I64 Across(I64 n){return Slots[n]+Small[8]+Words[3];}',None), ('Across(2);',294),
    ]
    # The native strict AIR target currently traps on a global F64 array
    # element assignment. Use the independent native MIR oracle here;
    # neither backend is present in the JVM that consumes the commands.
    native_arrays={**env,'AIWN_BLOCK_BACKEND':'0','AIWN_BLOCK_STRICT':'0'}
    persistent_cases(binary,native,native_arrays,argv,options,'prompt-global-arrays',cases,
                     b'session 10 3 294\ndefinitions 6')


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


def persistent_cases(binary,native,env,argv,options,kind,cases,summary,native_float_direct=False):
    script=[]
    for source,want in cases:
        quoted=source.replace('\\','\\\\').replace('"','\\"')
        if want is None: script.append(f'ExePutS2("{quoted}");\n')
        elif isinstance(want,int): script.append(f'"declaration %d\\n",ExePutS2("{quoted}");\n')
        elif isinstance(want,float):
            expression = source.rstrip(';') + '(I64)' if native_float_direct else f'ExePutS2("{quoted}")'
            script.append(f'"declaration %016x\\n",{expression};\n')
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
        b'#include "T:/Unmapped.HC";\n#include "T:/Collision.HC";\n'
        b'ball_x[63]+ball_velocity_y[63];\n4*3;\n')
    result=subprocess.run([*argv,'--definitions'],input=input_data,timeout=30,**options_for_run(options))
    wanted=(
        b' ans=0x00000034=52\n>',
        b'Compiler: HolyC source not found: T:/missing.HC\n>',
        b'Compiler: Guest path uses a symlink\n>',
        b'Compiler: Undefined identifier at\n>', # stock GrCircle is not yet a live prompt export
        b' ans=0x00000000=0\n>',
        b' ans=0x0000000C=12\n>',
        b'\nsession 3 3 12\ndefinitions 5\n',
    )
    if result.returncode or not all(text in result.stdout for text in wanted) or not result.stdout.endswith(wanted[-1]):
        raise ValueError(f'Included source or prompt recovery differed: {result.stdout!r} {result.stderr[-2000:]!r}')
    print('Nested native/JVM include, macro, relative path, missing file, symlink rejection, and untouched Collision source passed.')


def options_for_run(options):
    return {k:v for k,v in options.items() if k!='stdin'}


def run(binary,boot,jdk,air,out):
    sys.path.insert(0, str(HERE.parents[3]))
    from ports.jvm.tools import compiler
    compiler.build(out, binary, boot, jdk, air, prompt=True)
    subprocess.run([jdk / 'bin/javac', '--release', '24', '-cp', out, '-d', out,
                    HERE / 'PromptOracle.java'], check=True, timeout=60)
    native=out/'native-reference'
    native.mkdir()
    for name in ('Src','Doc','God','HCRT2.BIN','HCRT2.DBG.Z'):
        (native/name).symlink_to(boot/name)
    source=['21*2+9;', '(-225)/14;', '1<<33 | 2;', '(-9)>>2;', '0x1234^255;',
            '37 > 9;', "('AB')+1;", '11 /* nested /* comment */ here */ * 2;',
            '(7+8)*2-3;', '!1;', '(-19)%4;', 'SqrI64(-13);']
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
    verified=[*argv[:1],"-Dhcrt.verifyKernelTypes=true",*argv[1:],"--session"]
    loaded=subprocess.run(verified,input=b"21*2+9;\n",timeout=10,**options_for_run(options))
    if (loaded.returncode or b"=51\n>" not in loaded.stdout
            or not re.search(rb"Kernel type graph: [1-9]\d+ real layouts; [1-9]\d+ native/JVM CTask, CDC and CDoc members matched\.",loaded.stderr)):
        raise ValueError(f"Native kernel type bind did not verify: {loaded.stdout!r} {loaded.stderr[-2000:]!r}")
    print("Original JVM member lookup matches native CTask, CDC and CDoc layouts.")
    literal="RED+TRUE+JOBf_ADD_TO_QUE+DCF_NO_TRANSPARENTS;"
    (native/"KernelLiteral.HC").write_text(f'"literal %d\\n",ExePutS2("{literal}");\nExitAiwnios(0);\n')
    native_literal=subprocess.run([binary,'-F','-dc','KernelLiteral.HC'],cwd=native,env=env,
        stdin=subprocess.DEVNULL,capture_output=True,check=True,timeout=30)
    native_value=re.search(rb"^literal (-?\d+)$",native_literal.stdout,re.M)
    jvm_literal=subprocess.run([*argv,"--session"],input=(literal+"\n").encode(),timeout=10,
        **options_for_run(options))
    if (native_value is None or jvm_literal.returncode
            or b"="+native_value[1]+b"\n>" not in jvm_literal.stdout):
        raise ValueError(f"Native kernel literal mismatch: {native_literal.stdout!r} {jvm_literal.stdout!r}")
    print("Original JVM lexer expands native kernel integer definitions.")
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
    global_arrays(binary,native,env,argv,options)
    initialized_arrays(binary,native,env,argv,options)
    game_declarations(binary,native,env,argv,options)
    game_linkage(binary,native,env,argv,options)
    guarded_reads(binary,native,env,argv,options)
    switch_tags(binary,native,env,argv,options)
    source_varargs(binary,native,env,argv,options)
    game_views(binary,native,env,argv,options)
    evaluated_arrays(binary,native,env,argv,options)
    multidimensional_arrays(binary,native,env,argv,options)
    void_functions(binary,native,env,argv,options)
    floating_void_tail(binary,native,env,argv,options)
    pointer_parameters(binary,native,env,argv,options)
    platform_functions(binary,native,env,argv,options)
    kernel_floating_literals(binary,native,env,argv,options)
    primitive_views(binary,native,env,argv,options)
    discarded_calls(binary,native,env,argv,options)
    short_circuit(binary,native,env,argv,options)
    comparisons(binary,native,env,argv,options)
    equality_chains(binary,native,env,argv,options)
    game_operators(binary,native,env,argv,options)
    layout_queries(binary,native,env,argv,options)
    record_locals(binary,native,env,argv,options)
    scalar_records(binary,native,env,argv,options)
    integral_arguments(binary,native,env,argv,options)
    intrinsic_truth(binary,native,env,argv,options)
    comma_expressions(binary,native,env,argv,options)
    register_keywords(binary,native,env,argv,options)
    addressable_locals(binary,native,env,argv,options)
    assignment_expressions(binary,native,env,argv,options)
    compound_division(binary,native,env,argv,options)
    literal_storage(binary,native,env,argv,options)
    registry_commands(binary,native,env,argv,options)
    file_attachments(binary,native,env,argv,options)
    function_capabilities(binary,native,env,argv,options)
    includes(binary,native,env,argv,options)
    large_includes(binary,native,env,argv,options)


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
