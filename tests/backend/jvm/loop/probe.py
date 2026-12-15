#!/usr/bin/env python3
"""Compile fresh HolyC function files with loops in an already running JVM."""
import argparse
import importlib.util
import os
from pathlib import Path
import random
import re
import select
import shutil
import subprocess
import sys
import tempfile

HERE=Path(__file__).resolve().parent
ROOT=HERE.parents[3]
AIR_ROOT=ROOT/'vendor/air'
HOST='aiwnios/runtime/LoopHost'
LEX='aiwnios/runtime/HolyCLexHost'
HEAP='aiwnios/runtime/DataHeap'
METHODS=(
    'CirAt','CirAddChunk','CirChunkAlloc','CirInit','CirOrderEnsure','CirEmit',
    'CirOrderInsert','CirOrderRemove','CirOrderRebuild','CirNew','CirNewHead',
    'CirArg1Cls','CirSetArg1Cls','CirArg2Cls','CirSetArg2Cls','CirInsAfter',
    'CirInsBefore','CirRem','CirFreeAll','LexConstFold',
    'FoldArenaOK','CirPush2','CirPush3','CirPop2','RpnAlloc',
    'NewImmI64','NewImmI64Raw','IsPtrNode','RpnArenaFreeAll','RPNDel','DerefType',
    'AddrOfType','RPNPtrWidth','AssignRawTypeToNode','ICNext','RPNAdd','RPNAddNew',
    'PushOpers','PrsPush','PrsPush2','PrsPush3','PrsPop','PrsPop2','PrsPop3',
    'PrsExpression','ExpressionSize','ExpressionTypes','ExpressionEOF',
    'ExpressionCount','ExpressionNode','ExpressionOpcode',
    'PrsClass','PrsMembers','PrsClassNew','LoopDataType','LoopRecordBytes','LoopFrameScalarBytes','LoopPrimitive','LoopBind','LoopExceptBuiltin','LoopExceptionLayout','LoopOpcode','LoopData','COCInit','COCMiscNew','COCGoToLabelFind','QueInit','QueIns',
    'HashStr','HashMix','HashIdx','HashFind','HashAdd','HashAddAfter','HashTableNew','CmpAddKw',
    'MemberFind','OptClassFwd','PrsKeyWord','PrsTryBlk','PrsWhile','PrsDoWhile','PrsIf','PrsFor','PrsStmtNext','PrsStmt','COCPush','COCPop','COCPopNoFree','COCAppend','PrsFunJoin','PrsFunNew','PrsType','PrsVarLst',
    'LexBackupLastChar','LexPush','LexPopRestore','LexPopNoRestore','MemberAdd','MemberLstNew',
    'MemberClassBaseFind','ManagedArrayDims','LoopFunction','LoopSignature','LoopVariable',
    'HashSingleTableFind','ImplicitFunCall','PrsSizeOf','PrsOffsetOf',
)
UNAVAILABLE={
    'AiwnAddrImportFinish': 'JJ:V', 'CodeMiscHashNew':'JJ',
    'throw':'JJ:V',
    'PrsAsmBlk':'JJ','LexExpressionI64':'J','PrsNoWarn':'J:V','PrsPutStr':'J:V',
    'PrsSwitch':'JJ:V',
    'PrsGlblVarLst':'JJJJJ:V','LexWarn':'JJ:V',
    'AOTStoreCodeU64':'JJ:V','AOTSwitchSection':'JJ:V','PrsDotDotDot':'JJJ:V','PrsStaticInit':'JJJ:V',
    'LexExtStr':'JJJ','DefineMatch':'JJJ','LexExpression':'J','ClassMemberLstDel':'J:V',
    'UnusedExternWarning':'JJ:V','GetOption':'J','MemberLstDel':'J:V','MemberLstCmp':'JJJ',
    'MissingString':'J',
}


def run(*cmd,**kwargs):
    return subprocess.run(cmd, check=True, timeout=90, **kwargs)


def chunk(data,start,end):
    return data[data.index(start):data.index(end,data.index(start))]


def replace_one(src, old, new):
    if src.count(old)!=1:
        raise ValueError(f'JVM scalar profile needs updating: {old!r}')
    return src.replace(old,new)


def add_primitive_views(state):
    """Populate HolyC's packed integer union views from the original kernel declarations."""
    header=(ROOT/'Src/KernelA.HH').read_bytes()
    blocks=re.findall(rb'^([IU](?:16|32|64))i union \1\s*\{([^}]*)\};',header,re.M)
    if {typ for typ,_ in blocks}!={b'I16',b'U16',b'I32',b'U32',b'I64',b'U64'}:
        raise ValueError('Incomplete native integer union declarations')
    code=[b'CMemberLst *view; CHashClass *view_owner;']
    for owner,members in blocks:
        code.append(b'view_owner=cmp.internal_types[RT_'+owner+b'-RT_I0];')
        fields=re.findall(rb'^\s*([IU](?:8|16|32))i?\s+([iu](?:8|16|32))\[(\d+)\];',members,re.M)
        if len(fields)!=len(members.strip().splitlines()):
            raise ValueError(f'Unexpected integer view declarations for {owner!r}')
        for target,name,extent in fields:
            width,count=int(target[1:])//8,int(extent)
            if width*count!=int(owner[1:])//8:
                raise ValueError(f'Invalid integer union view width for {owner!r}.{name!r}')
            code.append((b'view=MemberLstNew(REG_UNDEF); view->str=StrNew("%s");'
                         b' view->member_class=cmp.internal_types[RT_%s-RT_I0];'
                         b' view->offset=0; view->size=%d; view->dim.total_cnt=%d;'
                         b' view->dim.next=CAlloc(sizeof(CArrayDim));'
                         b' view->dim.next->cnt=%d; view->dim.next->total_cnt=1;'
                         b' MemberAdd(cc,view,view_owner,PRS1B_NULL); view_owner->member_cnt++;')
                         % (name,target,width*count,count,count))
    return replace_one(state,b'  // JVM_PRIMITIVE_VIEWS',b'  '+b'\n  '.join(code))


def build(work,binary,boot,jdk,prompt=False):
    extension=None
    if prompt:
        spec=importlib.util.spec_from_file_location('prompt_emit',HERE.parent/'prompt/emit.py')
        extension=importlib.util.module_from_spec(spec)
        spec.loader.exec_module(extension)
    # Reuse the same source lexer and bitmap preparation as the lexer oracle.
    spec=importlib.util.spec_from_file_location('lexer_probe',HERE.parent/'lexer/probe.py')
    lexer=importlib.util.module_from_spec(spec)
    spec.loader.exec_module(lexer)
    lexer_bindings={'MemberFind':f'{HOST}.MemberFind:(JJ)J','HashFind':f'{HOST}.HashFind:(JJJJ)J'}
    if extension:
        lexer_bindings['CmdLinePmt']=f'{extension.HOST}.nextPrompt:()J'
        lexer_bindings['LexExcept']=f'{extension.HOST}.parserError:(JJ)V'
        lexer_bindings['StrCmp']=f'{extension.HOST}.compare:(JJ)J'
        lexer_bindings['HashAdd']=f'{HOST}.HashAdd:(JJ)V'
        lexer_bindings['PrsClassNew']=f'{HOST}.PrsClassNew:()J'
        lexer_bindings['MemberAdd']=f'{HOST}.MemberAdd:(JJJJ)V'
        lexer_bindings['MemberLstNew']=f'{HOST}.MemberLstNew:(J)J'
        lexer_bindings['JvmReadInclude']=f'{extension.HOST}.readInclude:(JJJ)V'
        lexer_bindings['JvmLexSourceLink']=f'{extension.HOST}.sourceLink:(JJ)J'
        lexer_bindings['JvmLexSourceDir']=f'{extension.HOST}.sourceDirectory:(J)J'
        lexer_bindings['JvmLexAttachment']=f'{extension.HOST}.attachmentToken:(JJJJ)J'
        lexer_bindings['JvmLexForget']=f'{extension.HOST}.forgetAttachments:(J)V'
    lexer.build(work,binary,boot,jdk,bindings=lexer_bindings)
    source=(ROOT/'Src/AIWNIOS_PrsExp.HC').read_bytes()
    header=(ROOT/'Src/CompilerA.HH').read_bytes()
    stack=(ROOT/'Src/PrsLib.HC').read_bytes()
    stmt=(ROOT/'Src/PrsStmt.HC').read_bytes()
    if_body=chunk(stmt,b'U0 PrsIf(',b'U0 PrsWhile(')
    if_body=replace_one(if_body,b'CPrsStk stk,*old; //IC_BR_ZERO consumes an item\n  stk.ptr=0,stk.ptr2=0,stk.ptr3=0;',
        b'CPrsStk *stk=CAlloc(sizeof(CPrsStk)),*old;')
    if_body=if_body.replace(b'FALSE,&stk)',b'FALSE,stk)').replace(b'cc->ps=&stk;',b'cc->ps=stk;')
    if_body=replace_one(if_body,b'cc->ps=old;\n',b'cc->ps=old;\n  Free(stk);\n')
    # Project the real try/catch parser's platform-dependent setjmp/longjmp
    # plumbing to CIR ranges. Native PrsStmt and PrsTryBlk stay untouched.
    tr=chunk(stmt,b'U0 PrsTryBlk(',b'I64 PrsStmtNext(')
    tr_header=chunk(tr,b'  CCodeMisc',b'  lb_catch=COCMiscNew')
    tr=replace_one(tr,tr_header,b'  CCodeMisc *lb_catch,*lb_done,*lb_begin,*lb_check;\n')
    tr=replace_one(tr,chunk(tr,b'  lb_untry=COCMiscNew',b'  PrsStmt(cc,try_cnt+1);'),
        b'  lb_begin=COCMiscNew(cc,CMT_LABEL);\n'
        b'  lb_check=COCMiscNew(cc,CMT_LABEL);\n'
        b'  lb_begin->hi=1; lb_begin->lo=lb_catch;\n'
        b'  lb_check->hi=2;\n'
        b'  RPNAddNew(cc,IC_LABEL,lb_begin,0,FALSE);\n')
    tr=replace_one(tr,chunk(tr,b'  RPNAddNew(cc,IC_LABEL,lb_untry',b'  RPNAddNew(cc,IC_JMP,lb_done'),
        b'')
    tr=replace_one(tr,chunk(tr,b'  RPNAddNew(cc,IC_ADDR_IMPORT,tmp_end_catch',b'  RPNAddNew(cc,IC_LABEL,lb_done'),
        b'  RPNAddNew(cc,IC_LABEL,lb_check,0,FALSE);\n')
    ss=stmt[stmt.index(b'I64 PrsStmtNext('):]
    ss=replace_one(ss,chunk(ss,b'\t\t  if (try_cnt) {',b"\t\t  if (Lex(cc)!=';')"),
        b'\t\t  if (try_cnt) {\n'
        b'\t\t    g_lb=COCMiscNew(cc,CMT_LABEL);\n'
        b'\t\t    g_lb->hi=3;\n'
        b'\t\t    RPNAddNew(cc,IC_LABEL,g_lb,0,FALSE);\n'
        b'\t\t  }\n') # Native SysUntry runs before evaluating the return expression.
    ss=replace_one(ss,b"    cc->stmt_lvl++;",
        b'    if (cc->stmt_lvl>=128) LexExcept(cc,"HolyC statement nesting exceeds 128");\n    cc->stmt_lvl++;')
    kh=(ROOT/'Src/KHashA.HC').read_bytes()
    lxl=(ROOT/'Src/LexLib.HC').read_bytes()
    prs_var=(ROOT/'Src/PrsVar.HC').read_bytes()
    var=prs_var[prs_var.index(b'U0 PrsVarLst('):]
    var=replace_one(var,b'''tmpm->member_class=PrsType(cc,&tmpc1,&mode,tmpm,&tmpm->str,
	    &tmpm->fun_ptr,NULL,&tmpm->dim,0);''',b'''ManagedDeclScratch *scratch=CAlloc(sizeof(ManagedDeclScratch));
      scratch->klass=tmpc1; scratch->mode=mode;
      tmpm->member_class=PrsType(cc,&scratch->klass,&scratch->mode,tmpm,&tmpm->str,
            &tmpm->fun_ptr,NULL,&tmpm->dim,0);
      tmpc1=scratch->klass; mode=scratch->mode;
      Free(scratch);''')
    # Keep the original reg/noreg parser hints. The live JVM has no
    # native named registers, so the lookahead must not consume any name.
    register_match=b'DefineMatch(cc->cur_str,"ST_U64_REGS")'
    if var.count(register_match)!=2:
        raise ValueError("HolyC register hint lookahead changed")
    var=var.replace(register_match,b'(-1)')
    # In this target AIR virtual slots carry the actual JVM value type;
    # claiming a typed F64 slot does not imply a native integer register.
    scalar=(b'tmpm->member_class->size==8 && '
            b'RT_I64<=OptClassFwd(tmpm->member_class)->raw_type<=RT_U64')
    if var.count(scalar)!=2:
        raise ValueError('HolyC local/argument slot classification changed')
    var=var.replace(scalar,b'(RT_I8<=OptClassFwd(tmpm->member_class)->raw_type<=RT_U64 || '
        b'OptClassFwd(tmpm->member_class)->raw_type==RT_F64)')
    a=var.index(b'machine_code=LexExpression2Bin(cc,&type);')
    b=var.index(b'cc->flags|=old_flags2&CCF_HAS_MISC_DATA;',a)
    if extension:
        # Inline the original statement parser in the bounded guest module.
        nw=chunk(stmt,b'U0 PrsNoWarn(',b'U0 PrsPutStr(').split(b'{',1)[1].rsplit(b'}',1)[0]
        ss=replace_one(ss,b'PrsNoWarn(cc);',nw.replace(b'tmpm',b'no_warn_member'))
        # Managed defaults and statics use the ordinary expression parser,
        # but their storage must survive the end of the compiler context.
        var=var[:a]+b'tmpm->dft_val=PromptInitValue(cc,tmpc2,NULL,NULL,0);\n'+var[b:]
        var=replace_one(var,b"tmpc->member_cnt<=CIR_VALUE_ARG_LIMIT && cc->token!='=' &&",
                        b"tmpc->member_cnt<=CIR_VALUE_ARG_LIMIT &&")
        # Keep the original implicit argc/argv members. They are counted
        # only in the lowered body, never as user-supplied fixed arguments.
        variadic=chunk(prs_var,b'U0 PrsDotDotDot(',b'U0 PrsVarLst(').split(b'{',1)[1].rsplit(b'}',1)[0]
        variadic=variadic.replace(b'CMemberLst *tmpm;',b'').replace(b'tmpf',b'tmpc')
        for n,label in enumerate((b'argc',b'argv')):
            marker=b'tmpm->str=StrNew("'+label+b'");'
            variadic=replace_one(variadic,marker,marker+b'\n  tmpm->cir_local_id=CIR_VALUE_ARG_BIAS+tmpc->member_cnt+'+str(n).encode()+b';')
        var=replace_one(var,b'PrsDotDotDot(cc,tmpc,_reg);',variadic)
        start=var.index(b'case PRS1B_STATIC_LOCAL_VAR:')
        stop=var.index(b'case PRS1B_LOCAL_VAR:',start)
        var=var[:start]+b"""case PRS1B_STATIC_LOCAL_VAR:
          if(mode&PRSF_UNION) LexExcept(cc,"Static unions are not supported");
          tmpm->static_data=PromptStatic(cc,i);
          LexPopNoRestore(cc);
          if(cc->token=='=') {
            Lex(cc);
            PromptInitValue(cc,tmpc2,&tmpm->dim,tmpm->static_data,0);
          }
          break;
        """+var[stop:]
        var=(b'extern I64 PromptInitBits(CCmpCtrl *cc,Bool floating);\n'
             b'extern U8 *PromptStatic(CCmpCtrl *cc,I64 bytes);\n'
             b'extern I64 PromptInitValue(CCmpCtrl *cc,CHashClass *type,CArrayDim *dim,U8 *dst,I64 depth);\n'+var)
    else:
        var=var[:a]+b'LexExcept(cc,"Source default arguments not bound in the scalar JVM profile");\n'+var[b:]
    join=chunk(stmt,b'CHashFun *PrsFunJoin(',b'U0 PrsFun(')
    if join.count(b'&UndefinedExtern')!=2:
        raise ValueError('function join linkage sites changed')
    join=join.replace(b'&UndefinedExtern',b'0')
    fun=replace_one(chunk(stack,b'CHashFun *PrsFunNew(',b'U0 COCInit('),b',Fs)',b',NULL)')
    pt=replace_one(chunk(prs_var,b'CHashClass *PrsType(',b'U0 PrsDotDotDot('),
        b'PrsArrayDims(cc,mode,tmpad);',b'ManagedArrayDims(cc,mode,tmpad);')
    pt=replace_one(pt,b'ptr_stars_cnt=0;\n  while (cc->token',
        b"if(cc->token=='(') LexExcept(cc,\"Function pointer declarators not bound in the scalar JVM profile\");"
        b'\n  ptr_stars_cnt=0;\n  while (cc->token')
    stack_prefix=stack[:stack.index(b'CHashFun *PrsFunNew(')]
    stack_prefix=replace_one(stack_prefix,b'*(PTR_STARS_NUM+1),Fs)',b'*(PTR_STARS_NUM+1),NULL)')
    # Guard the original fixed 255-entry guest stacks. Each buffer counts from
    # one, with entry zero reserved; never write into the next guest field.
    for suffix in (b'',b'2',b'3'):
        push=b'ps->stk'+suffix+b'[++ps->ptr'+suffix+b']=val;'
        pop=b'return ps->stk'+suffix+b'[ps->ptr'+suffix+b'--];'
        stack_prefix=replace_one(stack_prefix,push,
            b"if(ps->ptr"+suffix+b">=254) throw('Compiler'); "+push)
        stack_prefix=replace_one(stack_prefix,pop,
            b"if(ps->ptr"+suffix+b"<1) throw('Compiler'); "+pop)
    parser=chunk(source,b'Bool PrsExpression(',b'U0 ParserTest(')
    # Keep the original cast syntax/type parser. The JVM target still
    # requires cross-method scratch to belong to the managed guest heap.
    parser=replace_one(parser,b'tmpc=PrsType(cc,&tmpc,&mode,NULL,NULL,&ic_fun,NULL,&tmpad,0);',
        b'ManagedDeclScratch *cast=CAlloc(sizeof(ManagedDeclScratch));\n'
        b'              cast->klass=tmpc; cast->mode=mode;\n'
        b'              tmpc=PrsType(cc,&cast->klass,&cast->mode,NULL,NULL,&cast->fun_ptr,NULL,&cast->dim,0);\n'
        b'              ic_fun=cast->fun_ptr; tmpad.next=cast->dim.next; Free(cast);')
    if extension:
        # Managed calls carry the same explicit empty pack for F; and F().
        a=parser.index(b'#ifdef TARGET_RISCV',parser.index(b'implicit_call:'))
        b=parser.index(b'#endif',a)
        parser=parser[:a]+parser[a+len(b'#ifdef TARGET_RISCV'):parser.index(b'#else',a)]+parser[b+len(b'#endif'):]
        # Keep the original token concatenation; put its length output in
        # managed storage rather than lend a private caller frame address.
        parser=replace_one(parser,b'misc->str=LexExtStr(cc,&str_len);\n\t  misc->st_len=str_len;',
            b'I64 *literal_len=CAlloc(sizeof(I64));\n'
            b'          misc->str=LexExtStr(cc,literal_len);\n'
            b'          misc->st_len=*literal_len; Free(literal_len);')
    else:
        parser=replace_one(parser,b'misc->str=LexExtStr(cc,&str_len);',b'misc->str=MissingString(cc);')
    # Preserve the typed cast as its own node for the runtime word lowering.
    # Otherwise the original frontend folds casts into the operand class and
    # loses whether the use was a storage reinterpretation or a temporary.
    rpn_add=chunk(source,b'U0 RPNAdd(CCmpCtrl *cc',b'//start_idx is the first argument')
    cast_start=rpn_add.index(b'    CHashClass *hcls=rpn->ic_class;')
    cast_finish=rpn_add.index(b'    rpn->imm_i64=0;',cast_start)
    rpn_add=rpn_add[:cast_start]+rpn_add[cast_finish:]
    rpn_add=replace_one(rpn_add,b'cast_done:;',
                         b'// Managed AIR applies the original typed cast as a separate node.')
    if extension:
        # A JVM static is a stable managed guest address like a global, not
        # an executable native relocation. Keep the local symbol's type and dim.
        start=parser.index(b'// A static local is')
        end=parser.index(b'} else if(0<=cc->local_var_entry->reg<REG_NONE)',start)
        parser=parser[:start]+b"""rpn=RPNAddNew(cc,IC_IMM_I64,cc->local_var_entry->static_data,
                                    cmp.internal_types[RT_I64-RT_I0]);
                rpn->length=JVM_GLOBAL_LITERAL;
                rpn=RPNAddNew(cc,IC_DEREF,0,cc->local_var_entry->member_class);
            """+parser[end:]
        # Keep the real global lvalue lowering, marking only the resolved
        # address from a guest symbol bound to the session's checked heap.
        parser=replace_one(parser,b"""cc->hash_entry(CHashGlblVar*)->data_addr,
		      cmp.internal_types[RT_I64-RT_I0],
		      );""",b"""cc->hash_entry(CHashGlblVar*)->data_addr,
		      cmp.internal_types[RT_I64-RT_I0],
		      );
                rpn->length=JVM_GLOBAL_LITERAL;""")
    # Keep the original range sorter and switch parser. Cross-method
    # scratch lives on the guest heap, not in private JVM frame storage.
    control=b''
    if extension:
        switch=chunk(stmt,b'class CSubSwitch',b'U0 PrsNoWarn(')
        switch=replace_one(switch,b'*tail,anchor;',b'*tail,*anchor;')
        switch=replace_one(switch,b'tail=&anchor;',b'anchor=tail=CAlloc(sizeof(CSwitchCase));')
        switch=replace_one(switch,b'return anchor.next;',b'tail=anchor->next; Free(anchor); return tail;')
        switch=replace_one(switch,b'CSubSwitch head,',b'CSubSwitch *head=CAlloc(sizeof(CSubSwitch)),')
        switch=switch.replace(b'&head',b'head').replace(b'head.last',b'head->last').replace(b'head.next',b'head->next')
        switch=replace_one(switch,b'  if (!dft_found)',b'  Free(head);\n  if (!dft_found)')
        switch=replace_one(switch,b'SwapI64(&k_start,&k_end);',b'{ i=k_start; k_start=k_end; k_end=i; }')
        # String statements resolve to the same checked KCAL slots as
        # normal live calls. No import relocation or native address.
        puts=chunk(stmt,b'U0 PrsPutStr(',b'U0 PrsStreamBlk(')
        puts=replace_one(puts,b'tmpf=CodeMiscHashNew(cc,tmpf);',
            b'if(!(tmpf->type&HTT_FUN) || !tmpf->exe_addr) LexExcept(cc,"Missing managed output function");')
        puts=puts.replace(b'RPNAddNew(cc,IC_ADDR_IMPORT,tmpf,cmp.internal_types[RT_PTR-RT_I0],FALSE);',
            b'RPNAddNew(cc,IC_IMM_I64,tmpf->exe_addr,tmpf,FALSE)->length=0x4B43414C;')
        puts=replace_one(puts,b'cm->str=LexExtStr(cc,&st_len);\n      cm->st_len=st_len;',
            b'I64 *literal_len=CAlloc(sizeof(I64)); cm->str=LexExtStr(cc,literal_len);\n'
            b'      cm->st_len=*literal_len; Free(literal_len);')
        control=b'\n'.join([(HERE/'LoopConstant.HC').read_bytes(),switch,puts])
    guest=work/'LoopCompiler.HC'
    guest.write_bytes(b'\n'.join([b'#define JVM_SOURCE_FILES 1' if extension else b'',
        b'#define JVM_GLOBAL_LITERAL 0x474C4F42\n'
        b'extern CPrsStk *prs_stk_free;\nextern I64 aiwn_static_cnt;'
        b'\nextern U0 AiwnAddrImportFinish(CCmpCtrl *cc,CIRNode *n);',
        chunk(header,b'class CIntermediateStruct',b'extern CHashClass *PrsClassNew('),
        b'extern CIntermediateStruct intermediate_code_table[IC_ICS_NUM];',
        chunk(header,b'class CIRChunk {',b'//Added by Nroot\nextern U0 RPNDel'),
        b'\n'.join(l for l in header.splitlines() if l.startswith(b'#define PEF_')),
        stack_prefix,
        chunk(source,b'U0 CirInsAfter(',b'extern CIRNode *DumpRPN('),
        chunk(source,b'CIRNode *ICNext(',b'static I64 aiwn_static_cnt'),
        rpn_add,
        chunk(source,b'I64 ImplicitFunCall(',b'CCodeMisc *CodeMiscHashNew('),
        chunk(source,b'Bool LexConstFold(',b'U8 *LexExpression2BinEx('),
        b'extern U8 *MissingString(CCmpCtrl *cc);',
        chunk(source,b'U0 PrsMembers(',b'// Free-list of CPrsStk'),
        (HERE/'LoopDecl.HH').read_bytes(),
        parser,
        (HERE.parent/'fold/FoldState.HC').read_bytes(),
        (HERE.parent/'expression/ExpressionState.HC').read_bytes(),
        (ROOT/'Src/CQue.HC').read_bytes(),
        chunk(stack,b'U0 COCInit(',b'CCodeMisc *COCMiscNew('),
        chunk(stack,b'CCodeMisc *COCMiscNew(',b'I64 COCFloatConstFind('),
        if_body,
        chunk(stmt,b'U0 PrsWhile(',b'U0 PrsFor('),
        chunk(stmt,b'U0 PrsFor(',b'class CSubSwitch'),
        control, tr, ss,
        chunk(kh,b'I64 HashStr(',b'CHash **HashBucketFind('),
        chunk(kh,b'U0 HashAdd(',b'extern U0 HashDel('),
        kh[kh.index(b'U0 HashAddAfter('):],
        chunk((ROOT/'Src/KHashB.HC').read_bytes(),b'CHashTable *HashTableNew(',b'U0 HashDel('),
        chunk((ROOT/'Src/CInit.HC').read_bytes(),b'U0 CmpAddKw(',b'U0 CmpLoadDefines('),
        chunk((ROOT/'Src/LexLib.HC').read_bytes(),b'CMemberLst *MemberFind(',b'CMemberLst *MemberClassBaseFind('),
        chunk((ROOT/'Src/OptLib.HC').read_bytes(),b'CHashClass *OptClassFwd(',b'\n}\n')+b"\n}\n",
        b'extern U0 ManagedArrayDims(CCmpCtrl *cc,I64 mode,CArrayDim *dim);',
        b'extern U0 AOTSwitchSection(CCmpCtrl *cc,I64 section);',
        fun,chunk(stmt,b'CHashClass *PrsClass(',b'CHashFun *PrsFunJoin('),join, pt, var,
        chunk(lxl,b'U0 LexBackupLastChar(',b'I64 MemberMetaData('),
        chunk(lxl,b'CMemberLst *MemberClassBaseFind(',b'Bool  MemberLstCmp('),
        add_primitive_views((HERE/'LoopState.HC').read_bytes()),
        extension.unit(ROOT,work,chunk,replace_one) if extension else b'',
    ]))
    init=(ROOT/'Src/CInit.HC').read_bytes()
    table=chunk(init,b'CIntermediateStruct intermediate_code_table[',b'\n};')
    counts=re.findall(rb'^\s*\{IS_([012V])_ARG,',table,re.M)
    (work/'expression-argc.bin').write_bytes(bytes(3 if b==b'V' else int(b) for b in counts))
    imports={
        'StrCmp': f'{HOST}.compare:(JJ)J', 'StrLen': f'{HOST}.length:(J)J',
        'MAllocIdent': f'{HOST}.cloneAllocation:(JJ)J',
        'HashSrcFileSet': f'{HOST}.sourceLink:(JJJ)V',
        'AOTStoreCodeU8At':f'{HOST}.unsupportedBytes:(JJ[J)V',
        'PrintWarn':f'{HOST}.unsupportedWarning:(J[J)V',
        'CAlloc': f'{HEAP}.calloc:(JJ)J', '__CAlloc': f'{HEAP}.calloc:(JJ)J',
        'MAlloc': f'{HEAP}.malloc:(JJ)J', 'Free': f'{LEX}.free:(J)V',
        'MemCpy': f'{LEX}.copy:(JJJ)J', 'MemSet': f'{HOST}.fill:(JJJ)J',
        'Lex': f'{HOST}.Lex:(J)J', 'LexExcept': f'{HOST}.LexExcept:(JJ)V',
        'MStrPrint': f'{HOST}.unsupportedFormat:(J[J)J',
        'StrNew':'aiwnios/runtime/GuestStrings.strNew:(JJ)J',
    }
    stubs=['package aiwnios.runtime;','public final class LoopUnavailable {']
    for name,sig in UNAVAILABLE.items():
        args,_,ret=sig.partition(':')
        ret=ret or 'J'
        java_name='throw_' if name=='throw' else name
        imports[name]=f'aiwnios/runtime/LoopUnavailable.{java_name}:({args}){ret}'
        params=', '.join(f'long a{i}' for i in range(len(args)))
        stubs.append(f'  public static {"long" if ret=="J" else "void"} {java_name}({params}) '
                     f'{{ throw new UnsupportedOperationException("plain function: {name}"); }}')
    stubs.append('}')
    stub=work/'LoopUnavailable.java'
    stub.write_text('\n'.join(stubs)+'\n')
    if extension:
        for name in ('PrsGlblVarLst','PrsPutStr','PrsSwitch','LexExpressionI64'):
            del imports[name]
        imports['LexExtStr']='HolyCLex.LexExtStr:(JJJ)J'
        imports.update(extension.IMPORTS)
    flags=[x for n,t in imports.items() for x in ('--import',f'{n}={t}')]
    flags+=['--data-import',f'cmp={LEX}.cmp:()J']
    for name in ('intermediate_code_table','prs_stk_free','aiwn_asm_sym_name','aiwn_static_cnt'):
        flags+=['--data-import',f'{name}={HOST}.{name}:()J']
    if extension:
        flags+=['--data-import',f'char_bmp_white_space={extension.HOST}.bitmap:()J',
                '--managed-indirect','ExeCmdLine']
    methods=METHODS
    if extension:
        # Keep the existing 128-method module limit. The prompt does not
        # call the standalone EOF query or the unused arena-free alias.
        methods=tuple(m for m in methods if m not in ('ExpressionEOF','RpnArenaFreeAll'))
        methods+=('QueRem','LexExpressionI64','PrsSwitchSort','PrsSwitch','PrsPutStr')+extension.METHODS
    run(sys.executable,ROOT/'tools/holyc-to-jvm.py','--module','--unsafe',*flags,
        binary,boot,guest,','.join(methods),work/'HolyCLoop.class')
    runtime=ROOT/'runtime/jvm/aiwnios/runtime'
    run(jdk/'bin/javac','--release','24','-cp',work,'-d',work,stub,HERE/'LoopHost.java',HERE/'LiveDataMemory.java',
        (ROOT/'runtime/jvm/aiwnios/runtime/GuestExceptions.java'),
        HERE/'CirLoopLowering.java',HERE.parent/'expression/CirWordLowering.java',
        HERE/'LiveCompilerTaskOracle.java',HERE/'LiveArrayOracle.java',HERE/'LiveRecordOracle.java',HERE/'LiveImportsOracle.java',HERE/'LiveFloatOracle.java',HERE/'LiveFloatMemoryOracle.java',HERE/'LiveNarrowOracle.java',HERE/'LiveExceptionOracle.java',runtime/'GuestScheduler.java',runtime/'TaskDispatch.java',
        runtime/'ProgramLinker.java',
        AIR_ROOT/'runtime/java/air/runtime/TaskContext.java',
        AIR_ROOT/'runtime/java22/air/runtime/NativeCalls.java',
        AIR_ROOT/'runtime/java24/air/runtime/AirWordClass.java')

    if extension:
        p=HERE.parent/'prompt'
        spec=importlib.util.spec_from_file_location('kernel_types',p/'kernel_types.py')
        types=importlib.util.module_from_spec(spec)
        spec.loader.exec_module(types)
        types.export(work,binary,boot)
        types.compile_guest(work,binary,boot,ROOT)
        run(jdk/'bin/javac','--release','24','-cp',work,'-d',work,p/'PromptHost.java',p/'PromptOracle.java',p/'KernelTypes.java',p/'KernelExports.java',p/'DesktopLinks.java',
            *(runtime/(n+'.java') for n in ('GuestEnvironment','GuestHostIO','GuestDisplay','GuestWindow','GuestTerminal')))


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
    sample=(ROOT/'examples/holyc-jvm/live/NumberTools.HC').read_text()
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
    array_src=(ROOT/'examples/holyc-jvm/live/ArrayTools.HC').read_bytes()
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
    record_src=(ROOT/'examples/holyc-jvm/live/RecordTools.HC').read_bytes()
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
    imports_src=(ROOT/'examples/holyc-jvm/live/ImportedScore.HC').read_bytes()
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
    float_src=(ROOT/'examples/holyc-jvm/live/FloatTools.HC').read_bytes()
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
    mem_src=(ROOT/'examples/holyc-jvm/live/FloatMemory.HC').read_bytes()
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
    narrow_src=(ROOT/'examples/holyc-jvm/live/NarrowTools.HC').read_bytes()
    cast_src=(ROOT/'examples/holyc-jvm/live/NarrowCasts.HC').read_bytes()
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
        build(work,b,boot,jdk)
        compare(work,b,boot,jdk)
        compare_exceptions(work,b,boot,jdk)
