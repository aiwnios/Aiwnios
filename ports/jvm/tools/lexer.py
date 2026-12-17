"""Emit HolyCLex with the source lexer and the original bitmap tables."""
import re
import struct
import subprocess
import sys

from . import BOOT, ROOT

HERE = BOOT / "lexer"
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
        helpers = (b'extern U8 *JvmLexSourceLink(U8 *,I64);\n'+stack+backup+push+metadata+ext_string+b'extern U0 LexPrepare(CCmpCtrl *,CLexFile *,U8 *,I64);\n'+
                   (HERE/'PromptTypeState.HC').read_bytes()+square)
    methods = METHODS + (('LexSkipIfBody','PrsStreamBlk','LexExpression','LexFilePush','LexFilePop','LexBackupLastChar','LexIncludeStr','HashSrcFileSet','LexExtStr',
                           'PromptTypeResolve','PromptTypeInfo','PromptRecordNew','PromptRecordMember','PromptReflectType','PromptBorrowHash','PromptScanNew','PromptScanDel','SqrI64') if source_files else ())
    ct_defs = lex[lex.index(b'#define LEX_CT_ALNUM'):lex.index(b'U8 lex_ct[256];')]
    source.write_bytes(b'#define LEX_CALLER_SCRATCH 1\n#define TEXT_MODE 0\nextern U32 lex_zeros;\n'
        +ct_defs+b'extern U8 lex_ct[256];\n'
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
    bitmaps={}
    for name in (*TABLES, 'alpha_numeric_no_at'):
        m=re.search(rb'\bchar_bmp_'+name.encode()+rb'\[16\]\s*=\s*\{([^}]+)\}', chars)
        words=[int(s.strip(),0) for s in m[1].split(b',')]
        bitmaps[name]=words
        if name in TABLES:
            (assets/f'{name}.bin').write_bytes(struct.pack('<16I',*words))
    # Precompute the 256-byte lex_ct classification table matching LexCtInit() in Src/Lex.HC.
    ct_specs=(('alpha_numeric',1),('alpha_numeric_no_at',2),('dec_numeric',4),
              ('hex_numeric',8),('non_eol',16),('non_eol_white_space',32))
    lex_ct=bytearray(256)
    for c in range(256):
        mask=0
        w_idx,bit=c>>5,1<<(c&31)
        for name,flag in ct_specs:
            if bitmaps[name][w_idx]&bit:
                mask|=flag
        lex_ct[c]=mask
    (assets/'lex_ct.bin').write_bytes(bytes(lex_ct))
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
        imports['HashSingleTableFind']='HolyCLoop.HashSingleTableFind:(JJJJ)J'
        imports['QueInit']='HolyCLoop.QueInit:(J)V'
        for name in ('LexFilePop','LexIncludeStr','HashSrcFileSet','LexExtStr',
                     'PrsStreamBlk','LexSkipIfBody','LexExpression'):
            imports.pop(name)
        for name,sig in (('PrsKeyWord','J'),('COCInit','V'),('CirFreeAll','V'),
                         ('LexExpressionI64','J'),('ExeCmdLine','J')):
            imports[name]=f'HolyCLoop.{name}:(J){sig}'
    flags=[x for n,t in imports.items() for x in ('--import',f'{n}={t}')]
    for name in ('lex_zeros','cmp','lex_ct',*('char_bmp_'+n for n in TABLES)):
        flags+=['--data-import',f'{name}={HOST}.{name}:()J']
    run(sys.executable, ROOT/'ports/jvm/tools/holyc-to-jvm.py','--module','--unsafe',*flags,
        binary,boot,source,','.join(methods),work/'HolyCLex.class')
    runtime=ROOT/'ports/jvm/runtime/aiwnios/runtime'
    air=ROOT/'vendor/air/runtime/java/air/runtime'
    run(jdk/'bin/javac','--release','22','-cp',work,'-d',work,stub,HERE/'HolyCLexHost.java',
        *(runtime/(n+'.java') for n in ('GuestStrings','DataHeap')),
        *(air/(n+'.java') for n in ('NativeMemory','ModuleBlobs','StaticData')))
