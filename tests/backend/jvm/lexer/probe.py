#!/usr/bin/env python3
"""Build a real JVM HolyC lexer; compare live-file tokenization against native HCRT."""
import argparse
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
HOST = 'aiwnios/runtime/HolyCLexHost'
HEAP = 'aiwnios/runtime/DataHeap'
TABLES = ('alpha_numeric', 'hex_numeric', 'dec_numeric', 'non_eol', 'non_eol_white_space', 'printable')
METHODS = ('LexGetChar', 'LexInStr', 'LexSkipEol', 'LexWithScratch', 'ToUpper', 'CmpFillTables',
           'LexSize', 'LexPrepare', 'LexValue', 'LexLength', 'LexText', 'LexLine')
# No silent dummy values from a missing HCRT service. These are dormant in
# the unpreprocessed, plain buffer mode; an unexpected invocation must fail.
UNAVAILABLE = {
    'LexDollar': 'JJJ', 'LexFilePop': 'J', 'CmdLinePmt': '', 'StrCmp': 'JJ', 'PutChars': 'J:V',
    'LexExpression': 'J', 'PrsStreamBlk': 'J:V', 'ExtDft': 'JJ', 'FileNameAbs': 'JJ',
    'HashAdd': 'JJ:V', 'LexIncludeFileName': 'JJ', 'LexWarn': 'JJ:V', 'MemberFind': 'JJ',
    'FileRead': 'JJJ', 'HashSrcFileSet': 'JJJ:V', 'LexExtStr': 'JJJ', 'LexSkipIfBody': 'JJJ',
    'HashFind': 'JJJJ', 'LexIncludeStr': 'JJJJ:V', 'LexAttachDoc': 'JJJJJJ:V',
}
def run(*cmd, **kwargs):
    return subprocess.run(cmd, check=True, timeout=90, **kwargs)

def build(work, binary, boot, jdk, bindings=None):
    lex=(ROOT/'Src/Lex.HC').read_bytes()
    chars=(ROOT/'Src/StrA.HC').read_bytes()
    init=(ROOT/'Src/CInit.HC').read_bytes()
    source=work/'LexUnit.HC'
    source_files = bindings and "JvmReadInclude" in bindings
    front = helpers = b""
    get_char=lex[lex.index(b'I64 LexGetChar('):lex.index(b'U8 *LexFirstRem(')]
    implementation = lex[lex.index(b'I64 LexInStr('):]
    if source_files:
        lib = (ROOT / 'Src/LexLib.HC').read_bytes()
        hashes = (ROOT / 'Src/KHashB.HC').read_bytes()
        front = (b'#define LEX_JVM_SOURCE_FILES 1\nextern U0 JvmReadInclude(CCmpCtrl *,U8 *,U8 *);\n'
                 b'extern Bool JvmLexAttachment(CCmpCtrl *,U8 *,U8 *,I64 *);\n'
                 b'extern U0 JvmLexForget(U8 *);\n')
        marker=b"  if (!use_last && !(cc->opts&OPTF_ECHO)) {"
        if get_char.count(marker)!=1: raise ValueError("Original lexer fast path changed")
        get_char=get_char.replace(marker,b"""  if (!use_last && !(cc->flags&CCF_IN_QUOTES) &&
      cc->cur_buf_ptr && *cc->cur_buf_ptr=='$$') {
    I64 *asset=CAlloc(3*sizeof(I64));
    if (JvmLexAttachment(cc,cc->lex_include_stk->buf,cc->cur_buf_ptr,asset)) {
      Free(cc->cur_str);
      cc->cur_str=asset[0];
      cc->cur_str_len=asset[1];
      cc->cur_buf_ptr=asset[2];
      cc->last_U16=TK_INS_BIN;
      Free(asset);
      goto lgc_done;
    }
    Free(asset);
  }
"""+marker)
        # StreamDir is a source-location macro. Resolve it at the identifier
        # token, not with a textual rewrite (quoted strings, comments, binary
        # attachments and user defines must remain untouched).
        front+=b'extern U8 *JvmLexSourceDir(U8 *);\n'
        ident=b'  if (j & HTT_DEFINE_STR && !(cc->flags & CCF_NO_DEFINES)) {'
        if implementation.count(ident)!=1: raise ValueError("Original lexer define path changed")
        implementation=implementation.replace(ident,b"""
  if (!tmph && !cc->local_var_entry && !(cc->flags&CCF_NO_DEFINES) &&
      i==13 && !StrCmp(buf,"__CMD_LINE__")) {
    cc->cur_i64=cc->flags&CCF_CMD_LINE && cc->lex_include_stk->depth<1;
    cc->hash_entry=NULL;
    cc->token=TK_I64;
    goto lex_end;
  }
  if (!tmph && !cc->local_var_entry && !(cc->flags&CCF_NO_DEFINES) &&
      i==8 && !StrCmp(buf,"__DIR__")) {
    CLexFile *frame=cc->lex_include_stk;
    while (frame->flags&LFSF_DEFINE && frame->next) frame=frame->next;
    Free(cc->cur_str);
    cc->cur_str=JvmLexSourceDir(frame->full_name);
    i=0;
    while (cc->cur_str[i]) i++;
    cc->cur_str_len=i+1;
    cc->hash_entry=NULL;
    cc->token=TK_STR;
    goto lex_end;
  }
"""+ident)
        start = implementation.index(b'    fbuf=ExtDft(cc->cur_str,"HC.Z");')
        end = implementation.index(b'\n\t    break;', start)
        implementation = (implementation[:start] +
            b'    JvmReadInclude(cc,cc->cur_str,cc->lex_include_stk->full_name);' +
            implementation[end:])
        stack = lex[lex.index(b'CLexFile *LexFilePush('):lex.index(b'CCmpCtrl *CmpCtrlNew(')]
        stack = stack.replace(b'DocDel(tmpf->doc);',b'LexExcept(cc,"DolDoc source frames are not bound");')
        stack = stack.replace(b'Free(tmpf->buf);;',b'{JvmLexForget(tmpf->buf); Free(tmpf->buf);}')
        push = lex[lex.index(b'U0 LexIncludeStr('):lex.index(b'CDoc *LexDocRead(')]
        push = push.replace(b'  LexBackupLastChar(cc);',
            b'  if (cc->lex_include_stk->depth>=32) LexExcept(cc,"Include or macro nesting exceeds 32");\n  LexBackupLastChar(cc);')
        push = push.replace(b'StrNew(blkdev.tmp_filename);', b'StrNew("<define>");')
        backup = lib[:lib.index(b'U0 LexPush(')]
        backup += (HERE/"PromptDirectives.HC").read_bytes()
        metadata = hashes[hashes.index(b'U0 HashSrcFileSet('):hashes.index(b'CHashGeneric *HashPublic(')]
        metadata = metadata.replace(b'MStrPrint("FL:%s,%d",tmpf->full_name,line_num)',
                                    b'JvmLexSourceLink(tmpf->full_name,line_num)')
        math=(ROOT/'Src/KMath.HC').read_bytes()
        square=math[math.index(b'I64 SqrI64('):math.index(b'I64 DistSqrI64(')]
        ext_string = lib[lib.index(b'U8 *LexExtStr('):]
        helpers = (b'extern U8 *JvmLexSourceLink(U8 *,I64);\n'+stack+backup+push+metadata+ext_string+
                   (HERE/'PromptTypeState.HC').read_bytes()+square)
    methods = METHODS + (('LexSkipIfBody','PrsStreamBlk','LexExpression','LexFilePush','LexFilePop','LexBackupLastChar','LexIncludeStr','HashSrcFileSet','LexExtStr',
                           'PromptMakeDefine','PromptAttachDefine','PromptQueryDefine','PromptTypeResolve','PromptTypeInfo','PromptRecordNew','PromptRecordMember','PromptBorrowHash','SqrI64') if source_files else ())
    source.write_bytes(b'#define LEX_CALLER_SCRATCH 1\n#define TEXT_MODE 0\nextern U32 lex_zeros;\n'
        b'extern U8 *LexIncludeFileName(CCmpCtrl *cc,U8 *fbuf);\n'
        b'extern Bool LexSkipIfBody(CCmpCtrl *cc,I64 j,Bool break_on_else);\n'
        +front+helpers
        +get_char
        +implementation
        +chars[chars.index(b'U64 ToUpper('):chars.index(b'U8 *LstSub(')]
        +init[init.index(b'U0 CmpFillTables('):init.index(b'//From AsmInit.HC')]
        +(HERE/'LexState.HC').read_bytes())
    # Use the exact packed HCRT static data rather than Java character predicates.
    assets=work/'lex-tables'
    assets.mkdir()
    for name in TABLES:
        m=re.search(rb'\bchar_bmp_'+name.encode()+rb'\[16\]\s*=\s*\{([^}]+)\}', chars)
        words=[int(s.strip(),0) for s in m[1].split(b',')]
        (assets/f'{name}.bin').write_bytes(struct.pack('<16I',*words))
    imports={'Lex': f'{HOST}.Lex:(J)J', 'Free':f'{HOST}.free:(J)V',
        'MAlloc':f'{HEAP}.malloc:(JJ)J', 'CAlloc':f'{HEAP}.calloc:(JJ)J',
        'Pow10I64':f'{HOST}.pow10:(J)D', 'MemCpy':f'{HOST}.copy:(JJJ)J',
        'StrNew':'aiwnios/runtime/GuestStrings.strNew:(JJ)J', 'LexExcept':f'{HOST}.error:(JJ)V'}
    # Each unavailable service has its correct descriptor and reports its own name.
    stubs=['package aiwnios.runtime;','public final class LexUnavailable {']
    for name,sig in UNAVAILABLE.items():
        args,_,ret=sig.partition(':')
        ret=ret or 'J'
        imports[name]=f'aiwnios/runtime/LexUnavailable.{name}:({args}){ret}'
        params=', '.join(f'long a{i}' for i in range(len(args)))
        stubs.append(f'  public static {"long" if ret=="J" else "void"} {name}({params}) '
                     f'{{ throw new UnsupportedOperationException("plain lexer: {name}"); }}')
    stubs.append('}')
    stub=work/'LexUnavailable.java'
    stub.write_text('\n'.join(stubs)+'\n')
    if bindings:
        if not bindings.keys() <= UNAVAILABLE.keys() | {'LexExcept','JvmReadInclude','JvmLexSourceLink','JvmLexSourceDir','JvmLexAttachment','JvmLexForget','PrsClassNew','MemberAdd','MemberLstNew'}:
            raise ValueError('only unavailable lexer services and diagnostic hook may be rebound')
        imports.update(bindings)
    if source_files:
        for name in ('LexFilePop','LexIncludeStr','HashSrcFileSet','LexExtStr',
                     'PrsStreamBlk','LexSkipIfBody','LexExpression'):
            imports.pop(name)
        for name,sig in (('PrsKeyWord','J'),('COCInit','V'),('CirFreeAll','V'),
                         ('LexExpressionI64','J'),('ExeCmdLine','J')):
            imports[name]=f'HolyCLoop.{name}:(J){sig}'
    flags=[x for n,t in imports.items() for x in ('--import',f'{n}={t}')]
    for name in ('lex_zeros','cmp',*('char_bmp_'+n for n in TABLES)):
        flags+=['--data-import',f'{name}={HOST}.{name}:()J']
    run(sys.executable, ROOT/'tools/holyc-to-jvm.py','--module','--unsafe',*flags,
        binary,boot,source,','.join(methods),work/'HolyCLex.class')
    runtime=ROOT/'runtime/jvm/aiwnios/runtime'
    air=ROOT/'vendor/air/runtime/java/air/runtime'
    run(jdk/'bin/javac','--release','22','-cp',work,'-d',work,stub,HERE/'HolyCLexHost.java',
        *(runtime/(n+'.java') for n in ('GuestStrings','DataHeap')),
        *(air/(n+'.java') for n in ('NativeMemory','ModuleBlobs','StaticData')))

def native_rows(work, binary, boot, source):
    for name in ('Src','Doc','God','HCRT2.BIN','HCRT2.DBG.Z'):
        (work/name).symlink_to(boot/name)
    for name in ('Native.HC','LexState.HC'):
        shutil.copyfile(HERE/name,work/name)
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
            b'', (ROOT/'examples/holyc-jvm/module/Counter.HC').read_bytes(),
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
