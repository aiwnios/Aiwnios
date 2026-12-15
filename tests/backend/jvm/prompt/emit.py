"""Offline cross-export of the original HCRT terminal and statement routines."""
from pathlib import Path
import re

HERE=Path(__file__).resolve().parent
HOST='aiwnios/runtime/PromptHost'


def unit(root,work,chunk,replace_one):
    kt=(root/'Src/KTask.HC').read_bytes()
    cmain=(root/'Src/CMain.HC').read_bytes()
    misc=(root/'Src/CMisc.HC').read_bytes()
    # Keep ExeCmdLine's title handling, timing, call, and result publication.
    # Java's private-frame check stays intact: use guest heap for its output slot.
    execute=chunk(kt,b'I64 ExeCmdLine(',b'U0 SrvTaskCont(')
    execute=replace_one(execute,b'I64 res=0,type,',b'I64 *result_type=CAlloc(8);\n  I64 res=0,')
    execute=replace_one(execute,b'LexStmt2Bin(cc,&type,',b'LexStmt2Bin(cc,result_type,')
    execute=replace_one(execute,b'if (type==RT_I0)',b'if (*result_type==RT_I0)')
    execute=replace_one(execute,b'else if (type==RT_F64)',b'else if (*result_type==RT_F64)')
    # Fs->answer is a word even when ExeCmdLine invokes an F64 target.
    # Marshal that invocation through the existing typed JVM symbol table.
    execute=replace_one(execute,b'imachine=machine_code;\n\tres=(*imachine)();',
        b'if(*result_type==RT_F64) res=PromptInvokeFloat(machine_code);'
        b' else {imachine=machine_code; res=(*imachine)();}')
    # JVM literals own their data in a separate durable guest heap. The
    # statement's managed code token can always be retired after execution.
    execute=replace_one(execute,b'      if (!(cc->flags&CCF_HAS_MISC_DATA))\n\tFree(machine_code);',
                        b'      PromptRelease(machine_code);')
    execute=replace_one(execute,b'Free(old_task_title);',b'Free(old_task_title);\n  Free(result_type);')
    # Preserve the actual statement parser and append-return logic. The only
    # compiler boundary is our managed replacement for the native COCCompile.
    stmt=replace_one(chunk(cmain,b'U8 *LexStmt2Bin(',b'CAOT *CmpJoin('),
                     b'COCCompile(cc,&size,NULL,_type)',b'PromptCompile(cc,_type)')
    prompt=misc[misc.index(b'U8 *CmdLinePmt()'):]
    # A JVM exception region replaces the native setjmp/longjmp lowering.
    # Preserve the actual loop, queue operations, try body and catch body.
    user=chunk(kt,b'U0 UserTaskCont(',b'U0 SrvCmdLine(')
    a=b'    try {\n'
    c=b'    } catch {\n'
    end=b'    }\n  } while (cont);'
    if any(user.count(anchor)!=1 for anchor in (a,c,end)):
        raise ValueError('UserTaskCont exception structure changed')
    start=user.index(a)
    catch=user.index(c)
    tail=user.index(end)
    body=user[start+len(a):catch]
    body=replace_one(body,b'      cont=Bt(&cc->flags,CCf_PMT);',b'      Bool cont=Bt(&cc->flags,CCf_PMT);')
    catch_body=user[catch+len(c):tail]
    user=user[:start]+b'    cont=PromptTry(cc);\n'+user[tail+len(b'    }\n'):]
    user=replace_one(user,b'  CDoc *doc;\n',b'')
    parts=(b'Bool PromptTryBody(CCmpCtrl *cc) {\n'+body+b'  return cont;\n}\n'
        b'U0 PromptCatch() {\n  CDoc *doc;\n'+catch_body+b'}\n'+user)
    stmt=replace_one(stmt,b'  COCInit(cc);\n#endif',b'  CirFreeAll(cc);\n  COCInit(cc);\n#endif')
    chars=(root/'Src/StrA.HC').read_bytes()
    bits=re.search(rb'\bchar_bmp_white_space\[16\]\s*=\s*\{([^}]+)\}',chars)[1]
    import struct
    (work/'prompt-bitmap.bin').write_bytes(struct.pack('<16I',*(int(x.strip(),0) for x in bits.split(b','))))
    decl=b"""
extern U8 *PromptCompile(CCmpCtrl *cc,I64 *type);
extern U0 PromptRelease(U8 *code);
extern I64 PromptInvokeFloat(U8 *code);
extern Bool PromptTry(CCmpCtrl *cc);
extern I64 PromptFunctionSlot(U8 *name);
extern U0 PromptInstallFunction(CCmpCtrl *cc,U8 *name,Bool float_tail,Bool forward);
extern I64 PromptAllocateGlobal(U8 *name,I64 width,I64 extent,I64 raw,Bool f64);
extern U0 PromptInstallGlobal(CCmpCtrl *cc);
extern U0 AOTSwitchSection(CCmpCtrl *cc,I64 section);
extern U0 AOTStoreCodeBuf(CCmpCtrl *cc,U8 *src,I64 bytes);
"""
    return b'\n'.join([decl,stmt,execute,prompt,parts,(HERE/'PromptState.HC').read_bytes(),
                       (HERE/'PromptDefinitions.HC').read_bytes()])


METHODS=('LexStmt2Bin','ExeCmdLine','CmdLinePmt','PromptActive','PromptInitValue','PromptAnswer',
         'UserTaskCont','PromptTryBody','PromptCatch','PromptConfigure','PromptCompilerExcept',
         'PromptCatchExcept','PromptTestQueue','PromptRestoreTitle',
         'PrsGlblVarLst','PromptBindSymbol')
IMPORTS={
    'StrCmp':f'{HOST}.compare:(JJ)J',
    'PromptCompile':f'{HOST}.compileStatement:(JJ)J',
    'PromptRelease':f'{HOST}.releaseStatement:(J)V',
    'PromptInvokeFloat':f'{HOST}.invokeFloatStatement:(J)J',
    'PromptTry':f'{HOST}.tryIteration:(J)J',
    'PromptFunctionSlot':f'{HOST}.functionSlot:(J)J',
    'PromptInstallFunction':f'{HOST}.installFunction:(JJJJ)V',
    'PromptAllocateGlobal':f'{HOST}.allocateGlobal:(JJJJJ)J',
    'PromptArrayExtent':f'{HOST}.arrayExtent:(J)J',
    'PromptInstallGlobal':f'{HOST}.installGlobal:(J)V',
    'PromptInitBits':f'{HOST}.initBits:(JJ)J',
    'PromptStatic':f'{HOST}.allocateStatic:(JJ)J',
    'CmpCtrlNew':f'{HOST}.newContext:(JJJ)J',
    'CmpCtrlDel':f'{HOST}.deleteContext:(J)V',
    'DocUnlock':f'{HOST}.rejectDocUnlock:(J)J',
    'PutExcept':f'{HOST}.putExcept:(J)V',
    'LexExcept':f'{HOST}.parserError:(JJ)V',
    'throw':f'{HOST}.compilerThrow:(JJ)V',
    'StrCpy':f'{HOST}.copyString:(JJ)J',
    'tS':f'{HOST}.seconds:()D',
    'GetStr':f'{HOST}.getStr:(JJJ)J',
    'DirCur':f'{HOST}.noDirectory:(JJ)J',
    'Print':f'{HOST}.print:(J[J)V',
    'AOTStoreCodeU8':f'{HOST}.rejectStore:(JJ)V',
    'AOTStoreCodeBuf':f'{HOST}.rejectBuffer:(JJJ)V',
}
