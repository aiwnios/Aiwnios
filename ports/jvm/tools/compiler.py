"""Compile the live HolyC front end, optionally with the persistent prompt."""
import re
import subprocess
import sys

from . import BOOT, ROOT, lexer, prompt_emit
from . import kernel_types as types

def annotate_aot_exceptions(root):
    """Preserve stock native execution and carry region starts/ends to AIR capture."""
    path = root / "Src/PrsStmt.HC"
    text = path.read_bytes()
    body = chunk(text, b"U0 PrsTryBlk(", b"I64 PrsStmtNext(")
    annotated = replace_one(body, b"  //Changed by nroot\n  RPNAddNew(cc,IC_ADDR_IMPORT,tmp_a_ent",
        b"  CCodeMisc *native_begin=COCMiscNew(cc,CMT_LABEL),*begin=COCMiscNew(cc,CMT_LABEL),"
        b"*native_end=COCMiscNew(cc,CMT_LABEL);\n"
        b"  native_begin->hi=1; begin->hi=2; begin->lo=lb_catch;\n"
        b"  lb_untry->hi=3; lb_untry->lo=lb_catch; native_end->hi=4; lb_catch->hi=5;\n"
        b"  RPNAddNew(cc,IC_LABEL,native_begin,0,FALSE);\n"
        b"  RPNAddNew(cc,IC_ADDR_IMPORT,tmp_a_ent")
    annotated = replace_one(annotated, b"  PrsStmt(cc,try_cnt+1);\n\n",
        b"  RPNAddNew(cc,IC_LABEL,begin,0,FALSE);\n  PrsStmt(cc,try_cnt+1);\n\n")
    annotated = replace_one(annotated, b"  RPNAddNew(cc,IC_JMP,lb_done,0,FALSE);",
        b"  RPNAddNew(cc,IC_LABEL,native_end,0,FALSE);\n  RPNAddNew(cc,IC_JMP,lb_done,0,FALSE);")
    text = replace_one(text, body, annotated)
    ret = chunk(text, b"\t\t  if (try_cnt) {", b"\t\t  if (Lex(cc)!=';')")
    before = (b"\t\t  if (try_cnt) {\n"
              b"\t\t    g_lb=COCMiscNew(cc,CMT_LABEL); g_lb->hi=1;\n"
              b"\t\t    RPNAddNew(cc,IC_LABEL,g_lb,0,FALSE);")
    after = (b"\t\t    g_lb=COCMiscNew(cc,CMT_LABEL); g_lb->hi=6;\n"
             b"\t\t    RPNAddNew(cc,IC_LABEL,g_lb,0,FALSE);\n"
             b"\t\t  }\n")
    ret_marked = replace_one(ret, b"\t\t  if (try_cnt) {", before)
    if not ret_marked.endswith(b"\t\t  }\n"):
        raise ValueError("HolyC return unwinding changed")
    path.write_bytes(replace_one(text, ret, ret_marked[:-len(b"\t\t  }\n")] + after))

HERE = BOOT / "loop"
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
    'CirAddScopeNode','CirNodeRawType','CirRPNNext','PrsStmtExpr','PrsTernary','PrsBranchlessChoice',
    'PrsClass','PrsBitMember','PrsMembers','PrsClassNew','LoopDataType','LoopRecordBytes','LoopFrameScalarBytes','LoopPrimitive','LoopBind','LoopExceptBuiltin','LoopExceptionLayout','LoopOpcode','LoopData','COCInit','COCMiscNew','COCGoToLabelFind','QueInit','QueIns',
    'HashStr','HashMix','HashIdx','HashFind','HashAdd','HashAddAfter','HashTableNew','CmpAddKw',
    'MemberFind','OptClassFwd','PrsKeyWord','PrsTryBlk','PrsWhile','PrsDoWhile','PrsIf','PrsFor','PrsStmtNext','PrsStmt','COCPush','COCPop','COCPopNoFree','COCAppend','PrsFunJoin','PrsFunNew','PrsType','PrsVarLst',
    'LexBackupLastChar','LexPush','LexPopRestore','LexPopNoRestore','MemberAdd','MemberLstNew',
    'MemberClassBaseFind','ManagedArrayDims','LoopFunction','LoopSignature','LoopVariable',
    'HashSingleTableFind','PushFirstSize','ImplicitFunCall','PrsSizeOf','PrsOffsetOf',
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


def build(work, binary, boot, jdk, air, prompt=False):
    extension = prompt_emit if prompt else None
    lexer_bindings={'MemberFind':f'{HOST}.MemberFind:(JJ)J','HashFind':f'{HOST}.HashFind:(JJJJ)J'}
    if extension:
        lexer_bindings['CmdLinePmt']=f'{extension.HOST}.nextPrompt:()J'
        lexer_bindings['LexExcept']=f'{extension.HOST}.parserError:(JJ)V'
        lexer_bindings['StrCmp']=f'{extension.HOST}.compare:(JJ)J'
        lexer_bindings['HashAdd']=f'{extension.HOST}.lexHashAdd:(JJ)V'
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
    # claiming a typed F64/narrow slot does not imply a native integer register.
    scalar=(b'tmpm->member_class->size==8 &&\n'
            b'           (RT_I64<=OptClassFwd(tmpm->member_class)->raw_type<=RT_U64 ||\n'
            b'            OptClassFwd(tmpm->member_class)->raw_type==RT_F64)')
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
    rpn_add=chunk(source,b'U0 RPNAdd(CCmpCtrl *cc',b'CHashClass *PushFirstSize(')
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
        chunk(source,b'CHashClass *PushFirstSize(',b'CCodeMisc *CodeMiscHashNew('),
        chunk(source,b'Bool LexConstFold(',b'U8 *LexExpression2BinEx('),
        b'extern U8 *MissingString(CCmpCtrl *cc);',
        chunk(source,b'U0 PrsBitMember(',b'// Free-list of CPrsStk'),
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
    run(sys.executable,ROOT/'ports/jvm/tools/holyc-to-jvm.py','--module','--unsafe',*flags,
        binary,boot,guest,','.join(methods),work/'HolyCLoop.class')
    runtime=ROOT/'ports/jvm/runtime/aiwnios/runtime'
    run(jdk/'bin/javac','--release','24','-cp',work,'-d',work,stub,HERE/'LoopHost.java',HERE/'LiveDataMemory.java',
        (ROOT/'ports/jvm/runtime/aiwnios/runtime/GuestExceptions.java'),
        HERE/'CirLoopLowering.java',HERE.parent/'expression/CirWordLowering.java',
        runtime/'GuestScheduler.java',runtime/'GuestJobs.java',runtime/'TaskDispatch.java',
        runtime/'ProgramLinker.java',
        air/'runtime/java/air/runtime/TaskContext.java',
        air/'runtime/java22/air/runtime/NativeCalls.java',
        air/'runtime/java24/air/runtime/AirWordClass.java')

    if extension:
        p=HERE.parent/'prompt'
        types.export(work,binary,boot)
        types.compile_guest(work,binary,boot,ROOT)
        run(jdk/'bin/javac','--release','24','-cp',work,'-d',work,p/'PromptHost.java',p/'GuestSymbols.java',work/'HcrtSymbols.java',p/'KernelTypes.java',p/'KernelExports.java',p/'DesktopLinks.java',p/'BoundedLinks.java',p/'KernelHost.java',
            *(runtime/(n+'.java') for n in ('GuestEnvironment','GuestHostIO','GuestDisplay','GuestWindow','GuestTerminal','JvmDisassembler','GuestNet','GuestMultiCore','HcrtDisk')))
