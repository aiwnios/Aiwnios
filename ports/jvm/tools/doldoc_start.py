"""Export real plaintext DolDoc structure, edit, recalculation and saving."""
import hashlib
import re
import subprocess
import sys
from . import BOOT, NATIVE, ROOT
from .taskinit import body

HOST = "aiwnios/runtime/HcrtDolDoc"
HEAP = "aiwnios/runtime/DataHeap"
DOCS = (BOOT / "DolDocChecks.HC")
STYLE = (BOOT / "DolDocStyle.HC")
WELCOME_HASH = (BOOT / "DolDocWelcomeHash.HC")
SHELL = (BOOT / "DolDocShell.HC")


def source_markup_tables(binary, root, env, globs):
    script=root/"DolDocTablesNative.HC"
    script.write_bytes(globs+(NATIVE / script.name).read_bytes())
    run=subprocess.run([binary,"-F","-dc",script.name],cwd=root,env=env,capture_output=True,check=True,timeout=60)
    fields=re.findall(rb"^doc-ft (\d+) (-?\d+) (-?\d+)$",run.stdout,re.M)
    entries=re.findall(rb"^doc-hash (\d+) (-?\d+) ([A-Za-z0-9_]{1,63})$",run.stdout,re.M)
    counts=re.findall(rb"^doc-end (\d+)$",run.stdout,re.M)
    if len(counts)!=1 or len(fields)!=int(counts[0]) or len(entries)<80 or len(entries)!=sum(
            line.startswith(b"doc-hash ") for line in run.stdout.splitlines()):
        raise ValueError(f"Incomplete native markup dictionary: {run.stdout[-2000:]!r}")
    code=[b"extern U0 JvmUnsupportedDocLayout();"
          b"U0 JvmDocMarkupTables() { CHashGeneric *e; doldoc.hash=HashTableNew(512);"
          b"if (!doldoc.hash) JvmUnsupportedDocLayout;"]
    for i, df, tf in map(lambda field:tuple(map(int,field)),fields):
        code.append(b"doldoc.dft_de_flags[%d]=%d; doldoc.dft_type_flags[%d]=%d;" % (i,df,i,tf))
    for typ,val,label in entries:
        code.append(b'e=CAlloc(sizeof(CHashGeneric)); e->str=StrNew("%s");'
                    b'e->type=%s; e->user_data0=%s; HashAdd(e,doldoc.hash);' % (label,typ,val))
    code.append(b"}")
    return b"\n".join(code)

def terminal_source():
    # Keep both the startup code and the live border/scroll controls in the
    # guest. Temporary aggregate addresses cannot escape an AIR stack frame.
    def scroll_scratch(source):
        return (source.replace(b"  CD3I64 saved_scroll;",b"  CD3I64 *saved_scroll=CAlloc(sizeof(CD3I64));")
               .replace(b",&saved_scroll",b",saved_scroll").rstrip()[:-1]+b"  Free(saved_scroll);\n}\n")
    drive_attr=body("DskDrv.HC",b"U8 blkdev_text_attr[",b"U0 DrvRep(")
    arrays,method=drive_attr.split(b"U8 DrvTextAttrGet(")
    # These are constant palettes. AIR does not carry file-static arrays in
    # this export, so let HolyC select their original indexed values.
    for name in (b"blkdev_text_attr",b"drv_text_attr"):
        values=re.search(name+rb"\[.*?\]=\{([^}]*)",arrays)[1].split(b",")
        palette=b"U8 "+name+b"(I64 i) { switch(i) {"+b"".join(
                    b"case %d: return %s;" % (i,v) for i,v in enumerate(values))+b"} return BLACK; }"
        method=re.sub(name+rb"\[([^\]]+)\]",name+rb"(\1)",method)
        if name==b"blkdev_text_attr": palettes=palette
        else: palettes+=palette
    return b"\n".join((
        body("DskDrv.HC",b"CDrv *DrvChk(",b"CDrv *Let2Drv("),
        palettes,b"U8 DrvTextAttrGet("+method,
        body("KMisc.HC",b"Bool IsRaw(",b"Bool SingleUser("),
        body("DocNew.HC",b"public CDocEntry *DocEntryCopy(",b"U0 DocRemSoftNewLines("),
        body("DocFile.HC",b"public U0 DocInsDoc(",b'#help_index "DolDoc/Compiler'),
        body("DocFile.HC",b"public Bool DocType(",b'#help_index "DolDoc/File"'),
        body("DocDblBuf.HC",b"public CDoc *DocDisplay(",b"public CDoc *DocDblBufStart("),
        scroll_scratch(body("DocRecalcLib.HC",b"U0 DocBorderLstDraw(",b"public U0 DocTop(")),
        scroll_scratch(body("DocRecalcLib.HC",b"U0 DocUpdateTaskDocs(")),
        body("DocForm.HC",b"U0 DocDataFmt(",b"U0 DocDataScan("),
        body("DocEd.HC",b"U8 *EdOverStrikeCB(",b"public Bool DocEd("),
        body("CtrlsA.HC",b"public CCtrl *CtrlFindUnique(",b"U0 CtrlsUpdate("),
        body("CtrlsA.HC",b"U0 DrawWinScroll(",b"U0 DrawViewAnglesCtrl("),
        body("DocTerm.HC",b"public CDoc *DocBorderNew(",b'#help_index "DolDoc"'),
        body("FULL_PACKAGE.HC",b"U0 UserStartUp()",b"PaletteSetStd;"),
        body("KTask.HC",b"U0 UserCmdLine(",b"CTask *User("),
        (BOOT / "DolDocTerminal.HC").read_bytes(),
    ))


def link_source():
    # Keep the stock link/checkbox branch and the indirect callback. The
    # read-only boot volume has no file editor, so both link modes use a
    # modal Servant. Never run expressions or macro source from a document.
    run=body("DocRun.HC",b"public I64 DocEntryRun(")
    run=run[:run.index(b"  if (!exited)")] + b"""
  if (!JvmTerminalActive || doc!=DocPut || doc_e==doc)
    return JvmUnsupportedLink(doc,doc_e);
  if (!exited && doc_e->de_flags & DOCEF_CHECK_COLLAPSABLE) {
""" + run[run.index(b"      doc_e->de_flags^="):run.index(b"    }\n  }\n  try {")] + b"""
  }
""" + run[run.index(b"    if (ch==CH_SPACE)"):run.index(b"      if (doc_e->de_flags & DOCEF_LEFT_EXP)")] + b"""
    }
""" + run[run.index(b"  doc->cmd_U8=CH_SPACE;"):].replace(b"er_done:",b"")
    click=body("DocTerm.HC",b"I64 EdLeftClickLink(",b"I64 TermRightClickLink(")
    click=click[:click.index(b"    if (doc_e->de_flags")] + b"""
    res=PopUpEd(st,Fs);
""" + click[click.index(b"    Free(st);"):]
    return b"\n".join((body("DocLink.HC",b"public U8 *DocEntryLink(",b"Bool DocFileEd("),click,run))


def export(binary, root, out, env, markup=False):
    code = out/"DolDoc.HC"
    write=body("DocFile.HC",b"public Bool DocWrite(",b'#help_index "DolDoc"')
    write=write.replace(b"I64 size;", b"I64 *size;").replace(b"buf=DocSave(doc,&size);",
        b"size=CAlloc(sizeof(I64));\n  buf=DocSave(doc,size);")
    write=write.replace(b"buf,size,0",b"buf,*size,0").replace(b"  Free(buf);",b"  Free(size); Free(buf);")
    put=body("DocPutS.HC",b"CDocEntry *DocPutS(",b"public CDocEntry *DocPrint(")
    keys=body("DocPutKey.HC",b"public U0 DocPutKey(",b"Bool KDDocPutKey(")
    regular=keys.index(b"  } else {\n    doc_ce=doc->cur_entry;")
    save=keys[keys.index(b"\tcase CH_CTRLS:"):keys.index(b"\tcase CH_CTRLT:")]
    unlock=keys[keys.index(b"  if (unlock)\n    DocUnlock(doc);"):]
    bs_start=keys.index(b"\tcase CH_BACKSPACE:",keys.index(b"\tcase CH_CTRLG:",regular))
    backspace=keys[bs_start:keys.index(b"\tcase CH_CTRLI:",bs_start)]
    keys=keys[:regular]+b"  } else if (!(sc&SCF_ALT)) switch (ch) {\n"+save+backspace+b"  }\n"+unlock
    keys=re.sub(rb'KeyDescSet\("[^"]+"(?:,st)?\);',b'JvmUnsupportedDocLayout;',keys)
    edit=body("DocChar.HC",b"U0 EdCharDel(",b"U0 EdLineDel(").replace(
        b'DocPrint(doc,"%s",doc->dollar_buf);',b"JvmUnsupportedDocLayout;")
    edit=edit.replace(b"DocEntryNewTag(doc,doc_ce,&ch)",b"JvmDocEntryNewChar(doc,doc_ce,ch)")
    edit=b"""CDocEntry *JvmDocEntryNewChar(CDoc *doc,CDocEntry *entry,I64 ch) {
        U8 *word=CAlloc(2,doc->mem_task);
        CDocEntry *made;
        *word=ch;
        made=DocEntryNewTag(doc,entry,word);
        Free(word);
        return made;
    }
    """+edit
    docnew=body("DocNew.HC",b"public CDoc *DocNew(")
    recalc=body("DocRecalc.HC",b"I64 DocWordWrapDel(")
    index=recalc.index(b"public Bool DocRecalc(")
    main=recalc[index:]
    decl_start=main.index(b"  I64 i,ii")
    decl_end=main.index(b"  if (!doc",decl_start)
    fields={
        b"I64":b"i ii j k x x0 y y0 D d2 col col2 best_col best_d xx yy zz num_entries i_jif cur_u8_attr"
               b" tmp_u32_attr cursor_y left_margin right_margin y_plot_top y_plot_bottom top left bottom right"
               b" width height scroll_x scroll_y pix_top pix_left",
        b"CDocEntry *":b"doc_e doc_e2 best_doc_e next_clear_found added_cursor",
        b"CDocBin *":b"tmpb", b"CDocSettings *":b"s",
        b"Bool":b"del_doc_e skipped_update tree_collapsed same_win more find_cursor blink_flag full_refresh unlock clear_holds",
        b"CTask *":b"win_task mem_task", b"CDC *":b"dc", b"U8 *":b"bptr ptr",
        b"U8":b"ch", b"U32 *":b"u32_ptr hl", b"I32 *":b"depth_buf", b"CWinScroll *":b"vss hss",
        b"CHashDefineStr *":b"tmph",
    }
    declarations=b" ".join(t+b" "+name+b";" for t,names in fields.items() for name in names.split())
    state=b"class CJvmDocRecalcScratch { "+declarations+b" CDocSettings retired_settings; U8 buf[STR_LEN]; };\n"
    main=main[:decl_start]+b"  F64 cur_time=tS;\n"+main[decl_end:]
    add_after=b"  if (!doc || doc->doc_signature!=DOC_SIGNATURE_VAL) return FALSE;"
    main=main.replace(add_after,add_after+b"""
  CJvmDocRecalcScratch *jvm_state=CAlloc(sizeof(CJvmDocRecalcScratch));
  if (!jvm_state) JvmUnsupportedDocLayout;
  best_d=I64_MAX;
  cursor_y=I64_MIN;
  full_refresh=TRUE;
""",1)
    main=main.replace(b"        return FALSE; //Bail-out",b"        {Free(jvm_state);return FALSE;} //Bail-out")
    main=main.replace(b"\treturn FALSE; //Bail-out",b"\t{Free(jvm_state);return FALSE;} //Bail-out")
    main=main.replace(b"    DocUnlock(doc);\n    return FALSE;",b"    DocUnlock(doc);\n    Free(jvm_state);\n    return FALSE;",1)
    main=main.replace(b"  win_task=doc->win_task;",b"""  if (!(doc->flags & (DOCF_PLAIN_TEXT|DOCF_PLAIN_TEXT_TABS)) ||
      !(doc->flags & DOCF_NO_CURSOR) ||
      recalc_flags&~(RECALCG_MASK|RECALCF_HAS_CURSOR) ||
      (recalc_flags&RECALCG_MASK)>RECALCt_TO_SCRN)
    JvmUnsupportedDocLayout;
  win_task=doc->win_task;""",1)
    # Recalc propagates an entry's settings to the next entry or document
    # header. A deleted current entry cannot be the backing storage for s.
    deletion=b"\t  DocEntryDel(doc,doc_e);"
    if main.count(deletion)!=1: raise ValueError("HolyC recalc entry retirement changed")
    main=main.replace(deletion,b"""          if (s==&doc_e->settings) {
            MemCpy(&jvm_state->retired_settings,s,sizeof(CDocSettings));
            s=&jvm_state->retired_settings;
          }
          DocEntryDel(doc,doc_e);""")
    local=list(name for names in fields.values() for name in names.split())+[b"buf"]
    # Do not rewrite member names, literals or comments when binding locals.
    tokens=rb"""//[^\n]*|/\*[\s\S]*?\*/|"(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*'|"""
    local_refs=rb'(?<!->)(?<![\w\.])\b('+b"|".join(local)+rb')\b'
    main=re.sub(tokens+local_refs,lambda m:b"jvm_state->"+m[1] if m[1] else m[0],main)
    main=main.replace(b"  return TRUE;",b"  Free(jvm_state);\n  return TRUE;")
    bin_label=b'MStrPrint("<%d>",jvm_state->doc_e->bin_num)'
    if not markup:
        main=main.replace(bin_label,b'JvmUnsupportedDocString')
    main=re.sub(rb'StrPrint\(jvm_state->buf,"[^"]+",[^;\n]+\);',b'JvmUnsupportedDocLayout;',main)
    if b"StrPrint(" in main.replace(bin_label,b"") or b"return TRUE;" not in main:
        raise ValueError("Unexpected rich formatter or return")
    # Keep the entire original type switch and its internal labels in its
    # own direct method; both halves use the same bounded temporary state.
    start=main.index(b"    switch (jvm_state->doc_e->type_u8)")
    finish=main.index(b"\n    if (jvm_state->doc_e->de_flags & DOCEF_HAS_BORDER)",start)
    item=b"U0 JvmDocRecalcItem(CDoc *doc,I64 recalc_flags,F64 cur_time,CJvmDocRecalcScratch *jvm_state) {\n"
    item+=main[start:finish]+b"\n}\n"
    main=main[:start]+b"    JvmDocRecalcItem(doc,recalc_flags,cur_time,jvm_state);\n"+main[finish:]
    finish=main.index(b"  if (jvm_state->full_refresh) {\n    if (doc->cur_entry==doc")
    tail=b"Bool JvmDocRecalcTail(CDoc *doc,I64 recalc_flags,CJvmDocRecalcScratch *jvm_state) {\n"+main[finish:]
    main=main[:finish]+b"  return JvmDocRecalcTail(doc,recalc_flags,jvm_state);\n}\n"
    recalc=recalc[:index]+state+item+tail+main
    doc_globs = body("MakeDoc.HC",b"public class CDolDocGlbls",b"MemSet(&doldoc").replace(
        b"} doldoc;",b"};\nextern CDolDocGlbls doldoc;")
    gr_globs=(ROOT/"Src/GrGlbls.HC").read_bytes().replace(b"} gr;",b"};\nextern CGrGlbls gr;")
    bitmaps=("zero_cr_nl_cursor","zero_tab_cr_nl_cursor","zero_tab_cr_nl_cursor_dollar",
             "displayable","white_space","safe_dollar","printable","alpha_numeric")
    def bitmap_words(name):
        values=re.findall(rb"0x[0-9A-Fa-f]+|\b\d+\b",body("StrA.HC",f"  char_bmp_{name}[16]=".encode(),b"},"))[1:]
        if len(values)!=16:
            raise ValueError(f"Unexpected size of source bitmap {name}: {values!r}")
        return b"\n".join(f"char_bmp_{name}[{i}]=".encode()+value+b";" for i,value in enumerate(values))
    bmp=b"U0 JvmDocBitmaps() {\n"+b"\n".join(bitmap_words(n) for n in bitmaps)+b"\n}"
    graphics_text=body("GrTextBase.HC",b"Bool TextLenAttrStr(",b"public U0 TextBorder(")
    graphics_text=graphics_text[:graphics_text.index(b"\n}",graphics_text.index(b"Bool TextLenAttr("))+2]
    graphics_text=graphics_text.replace(b"MinI64(",b"JvmDocMin(")
    if markup:
        parser=body("DocPlain.HC",b"CDocEntry *PrsDollarCmd(",b"U0 DocEntryToggle(")
        end=parser.index(b"  } catch {")
        parser=parser[:end]+b"  }\n  return doc_e;\n}\n"
        # Markup accepts literal fields only, never compiler macros. This
        # also keeps the reader independent of the interactive prompt's
        # __DIR__/__CMD_LINE__ state when parsing from a servant task.
        parser=parser.replace(b"  try {",b"  cc->flags|=CCF_NO_DEFINES;\n  {",1)
        parser=parser.replace(b"      j=PrsDocFlags(cc,&doc_e->de_flags,&doc_e->type);",
                              b"      j=PrsDocFlags(cc,&doc_e->de_flags,&doc_e->type);"
                              b"\n      if (!(doc->flags&DOCF_BORDER_DOC)) JvmDocViewerFlags(st,i,doc_e->de_flags);")
        parser=parser.replace(b"j=PrsDocFlagSingle(cc,&doc_e->de_flags,&doc_e->type,TRUE);",
                              b"j=PrsDocFlagSingle(cc,&doc_e->de_flags,&doc_e->type,TRUE);"
                              b"\n\tif (!(doc->flags&DOCF_BORDER_DOC)) JvmDocViewerFlags(st,i,doc_e->de_flags);")
        parser=parser.replace(b"    } else {\npd_err:",
                              b"      JvmDocViewerBounds(st,doc_e);\n    } else {\npd_err:")
        parser=(b"extern U0 JvmDocViewerFlags(U8 *,I64,I64);"
                b" extern U0 JvmDocViewerBounds(U8 *,CDocEntry *);\n")+parser
        # LEN describes the payload, not the format suffix. Reserve enough
        # storage for literal decoration ("..." on the scrolling task title)
        # even when ExeCmdLine fills all STR_LEN-1 payload characters.
        parser=parser.replace(b"doc_e->tag=MAlloc(doc_e->len+doc_e->min_col+2,",
                              b"doc_e->tag=MAlloc(doc_e->len+doc_e->min_col+2+StrLen(doc_e->aux_str),")
        parser=parser.replace(b"Bsf(de_flags)",b"JvmDocBsf(de_flags)")
        # Keep the stock tag formatting for trees and checkboxes.
        parser=body("DocPlain.HC",b"I64 PrsDocFlagSingle(",b"U8 *Doc2PlainText(")+parser
        parser=b"extern I64 JvmDocBsf(I64);\n"+source_markup_tables(binary,root,env,doc_globs)+b"\n"+parser
        lex_ext=body("LexLib.HC",b"U8 *LexExtStr(")
        fileload=body("DocFile.HC",b"public U0 DocLoad(",b"public U8 *DocSave(")
        # Binary entries are supplied only by the packaged boot media.
        # Nonterminal viewer inputs keep their original no-binary contract.
        bins=body("DocBin.HC",b"CDocBin *DocBinFindNum(",b"CDocBin *DocBinFindTag(")+body(
            "DocBin.HC",b"U0 DocBinsValidate(",b"I64 DocBinPtrRst(")
        fileload=fileload.replace(b"    DocBinsValidate(doc);",
            b"    if (JvmTerminalActive) DocBinsValidate(doc); else JvmViewerCheckNoBins(doc);")
        fileload=b"extern U0 JvmViewerCheckNoBins(CDoc *);\n"+fileload
        # The regular document module is close to the bytecode backend's
        # 128-method limit. Keep the bin ring in its own stock HolyC module.
        bin_src=out/"DolDocBin.HC"
        # Lower the constant color table directly from the guest initializer;
        # no host copy of the lexer, hash lookup or highlighted text.
        colors=body("DocHighlight.HC",b"highlight_hash_type_colors[",b"};").split(b"=",1)[1]
        colors=b"\n".join(b"case %d: return "%n+color.strip()+b";"
                          for n,color in enumerate(colors.split(b",")))
        highlight=body("DocHighlight.HC",b"U32 *DocHighlight(").replace(
            b"highlight_hash_type_colors[HashTypeNum(tmph)]",b"JvmDocColor(HashTypeNum(tmph))")
        bin_src.write_bytes(b"\n".join((bins,b"extern CTask *adam_task; extern I64 JvmDocBsf(I64);",
            body("KHashB.HC",b"I64 HashTypeNum(",b"I64 HashVal(").replace(b"Bsf(",b"JvmDocBsf("),
            b"U32 JvmDocColor(I64 n) { switch(n) {",colors,b"} return 0; }",highlight)))
        subprocess.run([sys.executable,ROOT/"ports/jvm/tools/holyc-to-jvm.py","--module","--unsafe",
            "--import","DocLock=HcrtCompiledDolDoc.DocLock:(J)J",
            "--import","DocUnlock=HcrtCompiledDolDoc.DocUnlock:(J)J",
            "--import","QueRem=HcrtCompiledDolDoc.QueRem:(J)V",
            "--import","StrNew=aiwnios/runtime/GuestStrings.strNew:(JJ)J",
            "--import",f"MAlloc={HEAP}.objectPart:(JJ)J","--import",f"JvmDocBsf={HOST}.firstBit:(J)J",
            "--import","HashFind=HcrtCompiledGraphics.HashFind:(JJJJ)J",
            "--data-import","adam_task=aiwnios/runtime/HcrtGraphics.adamField:()J",
            "--data-import",f"char_bmp_alpha_numeric={HOST}.bitmap7:()J",
            "--import",f"Free={HOST}.free:(J)V",binary,root,bin_src,
            "DocBinFindNum,DocBinsValidate,DocBinDel,DocHighlight,HashTypeNum,JvmDocColor",out/"HcrtDocBin.class"],
            env=env,check=True,timeout=60)
        fileload=fileload.replace(b"  I64 size=0;\n  CDirContext *dirc;",b"  I64 *size=CAlloc(sizeof(I64));")
        fileload=fileload.replace(b"FileRead(name2,&size,&doc->file_attr)",b"FileRead(name2,size,&doc->file_attr)")
        fileload=fileload.replace(b"    if (dirc=DirContextNew(name2)) {\n      DocLoad(doc,src,size);\n      DirContextDel(dirc);\n    }",
                                  b"    DocLoad(doc,src,*size);")
        fileload=fileload.replace(b"  Free(name2);",b"  Free(name2);Free(size);")
        extra=(parser+b"\n"+lex_ext+b"\n"+fileload+b"\n"+
               (BOOT / "DolDocMarkup.HC").read_bytes()+WELCOME_HASH.read_bytes()+b"\n"+terminal_source())
        recalc=recalc.replace(b"  if (!(doc->flags & (DOCF_PLAIN_TEXT|DOCF_PLAIN_TEXT_TABS)) ||\n      !(doc->flags & DOCF_NO_CURSOR) ||",
                              b"""  if ((!JvmTerminalActive && !(doc->flags & DOCF_NO_CURSOR) &&
       (recalc_flags!=RECALCt_NORMAL || doc->head.next!=doc || doc->head.last!=doc)) ||""")
        # A regular recalculation with an empty ring never reaches the cursor
        # or item renderer. Keep the restrictions on every nonempty layout.
        # File masks operate on guest bytes, but checking the viewer path is
        # still mandatory at the desktop boundary before scanning it.
        match=body("DskStrA.HC",b"Bool FilesFindMatch(",b"U8 *DirNameAbs(")
        start=b"  I64 tn_len=StrLen(_test_name)"
        if match.count(start)!=1: raise ValueError("HolyC file mask changed")
        masks=b"\n".join([
            b"extern U0 JvmCheckViewerPath(U8*,I64);",
            body("StrA.HC",b"I64 StrOcc(",b"I64 Spaces2Tabs("),
            body("StrA.HC",b"U8 *StrFirstRem(",b"U8 *StrFind("),
            body("StrA.HC",b"Bool WildMatch("),
            match.replace(start,b"  JvmCheckViewerPath(_test_name,fuf_flags);\n"+start)])
    else:
        extra=masks=b""
    controls=body("DocRecalcLib.HC",b"public U0 DocBottom(",b"public Bool DocHighlightCursor(")
    # This API is a document clear command even in the shell's plain-text view.
    # Insert the same real DOCT_CLEAR entry rather than interpreting a format
    # string in plaintext or deleting the Java view's text independently.
    old=b'  if (clear_holds)\n    DocPrint(doc,"$$CL+H$$");\n  else\n    DocPrint(doc,"$$CL$$");'
    if old not in controls: raise ValueError("HolyC DocClear command changed")
    controls=controls.replace(old,b"""  CDocEntry *command=DocEntryNewBase(doc,DOCT_CLEAR);
  if (clear_holds)
    command->de_flags|=DOCEF_HOLD;
  DocInsEntry(doc,command);""")
    code.write_bytes(b"\n".join([
        b"extern Bool JvmTerminalActive(); extern CBlkDevGlbls blkdev; extern I64 __GetTicks();\n",
        doc_globs,gr_globs,bmp,b"extern I64 JvmDocMin(I64,I64);",graphics_text,
        masks,body("StrA.HC",b"U8 *StrUtil(",b"U8 *StrFirstOcc("),
        b"extern CWinMgrGlbls winmgr;\nextern I64 LexGetChar(CCmpCtrl *);\n",
        (ROOT/"Src/CQue.HC").read_bytes(),
        body("KMisc.HC",b"Bool LBEqu(",b"U16 EndianU16("),
        body("KExcept.HC",b"Bool BreakLock(",b"\n//BreakUnlock"),
        body("DocNew.HC",b"public Bool DocLock(",b"public I64 DocEntrySize("),
        body("DocNew.HC",b"U0 DocUndoDel(",b"U0 DocUndoCntSet("),
        body("DocNew.HC",b"U0 DocRemSoftNewLines(",b"public I64 DocSize("),
        b"extern I64 JvmUnsupportedLink(CDoc *,CDocEntry *);"
        b"extern U8 *JvmUnsupportedDocString(); extern U0 JvmUnsupportedDocLayout();",
        link_source() if markup else b"I64 EdLeftClickLink(CDoc *doc,CDocEntry *entry) {return JvmUnsupportedLink(doc,entry);}",
        docnew,put,write,recalc,keys,edit,
        body("DocFile.HC",b"Bool DocCaptureUndo(",b"U0 DocUndoRestore("),
        body("DocFile.HC",b"public U8 *DocSave(",b"public Bool DocWrite("),
        body("DocDblBuf.HC",b"public CDoc *DocPut(",b"public CDoc *DocDisplay("),
        body("DocForm.HC",b"U0 DocFormFwd(",b"U0 DocDataFmt("),
        body("DocRecalcLib.HC",b"public U0 DocTop(",b"public U0 DocCenter("),
        body("DocRecalcLib.HC",b"I64 DocCharDist(",b"U0 DocBorderLstDraw("),
        controls,(BOOT / "GameDocCheck.HC").read_bytes(),
        DOCS.read_bytes(),STYLE.read_bytes(),extra,
        b"extern Bool JvmShellOpen(); extern U8 *JvmShellNewline(); extern U0 JvmACFill(I64 sc,I64 ch);",
        body("DocGet.HC",b"public U8 *DocScanLine(",b"U8 *DocGetStr2("),
        SHELL.read_bytes(),
    ]))
    methods = [
        "QueIns","QueInsRev","QueRem","QueInit","LBEqu","DocLock","DocUnlock","IsEditableText",
        "DocEntryNewBase","DocEntryNewTag","DocEntryDel","DocUndoDel","DocRemSoftNewLines","DocInsEntry",
        "DocRst","DocDel","DocNew","DocPutS","DocWrite","DocSave","DocPut","DocFormFwd","DocFormBwd",
        "DocTop","DocCharDist","DocBottom","DocClear","DocCursor","DocDelToEntry","DocDelToNum","GameDocCheck","EdLeftClickLink","DocRecalc","JvmDocRecalcItem","JvmDocRecalcTail","DocWordWrapDel","DocRecalcXY","DocSplitTag","DocWordWrapAdd","DocTmpAttr",
        "JvmDocLayout","JvmDocExercise","JvmDocBitmaps","JvmDocDefaults","StrUtil","BreakLock",
        "DocPutKey","ChkDollarBufSize","EdCharIns","EdCharDel","DocCaptureUndo","JvmDocEntryNewChar",
        "JvmDocAttach","JvmDocDetach","JvmDocPaint","JvmDocMessage","TextLenAttr","TextLenAttrStr","JvmDocStyleGeometry",
        "DocScanLine","JvmDocShellAttach","JvmDocShellDetach","JvmDocShellRead","JvmDocShellLine","JvmDocShellEnd","JvmDocShellPutS",
    ]
    imports={
        # Both DataHeap allocators supply zeroed bytes. Live constructor
        # scopes record partial objects and fail before generated null access.
        "CAlloc":f"{HEAP}.objectPart:(JJ)J","MAlloc":f"{HEAP}.objectPart:(JJ)J",
        "Free":f"{HOST}.free:(J)V","MemCpy":f"{HOST}.copy:(JJJ)J",
        "StrLen":f"{HOST}.length:(J)J","StrCmp":f"{HOST}.compare:(JJ)J",
        "StrCpy":f"{HOST}.stringCopy:(JJ)J",
        "StrNew":"aiwnios/runtime/GuestStrings.strNew:(JJ)J",
        "BreakUnlock":"aiwnios/runtime/HcrtTaskRuntime.breakUnlock:(J)J",
        "Yield":"aiwnios/runtime/GuestScheduler.yieldTask:()V",
        "IsCmdLineMode":f"{HOST}.isCmdLineMode:()J","PutS2":"aiwnios/runtime/GuestHostIO.putS:(J)V",
        "__GetTicks":"aiwnios/runtime/GuestHostIO.ticksMillis:()J",
        "tS":f"{HOST}.seconds:()D","Blink":"HcrtCompiledGraphics.Blink:(D)J",
        "Char2KeyName":"HcrtCompiledGraphics.Char2KeyName:(JJ)J",
        "ToUpper":f"{HOST}.upper:(J)J","MSize":f"{HOST}.allocSize:(J)J",
        "JvmUnsupportedLink":f"{HOST}.unsupportedLink:(JJ)J",
        "FileWrite":f"{HOST}.write:(JJJJJ)J",
        "TextBorder":"HcrtCompiledGraphics.TextBorder:(JJJJJJJ)V",
        "SqrI64":"HcrtCompiledGraphics.SqrI64:(J)J",
        "TextChar":"HcrtCompiledGraphics.TextChar:(JJJJJ)J",
        "WinHorz":"HcrtCompiledGraphics.WinHorz:(JJJ)J","WinVert":"HcrtCompiledGraphics.WinVert:(JJJ)J",
        "DCAlias":"HcrtCompiledGraphics.DCAlias:(JJ)J","DCDel":"HcrtCompiledGraphics.DCDel:(J)V",
        "DCRst":"HcrtCompiledGraphics.DCRst:(J)V",
        "ScanMsg":"HcrtCompiledGraphics.ScanMsg:(JJJJ)J",
        "AbsI64":"java/lang/Math.abs:(J)J",
        "JvmShellOpen":f"{HOST}.shellOpen:()J",
        "JvmACFill":"HcrtAutoComplete.JvmACFill:(JJ)V",
        "JvmShellNewline":f"{HOST}.shellNewline:()J",
    }
    # Closed branches for markup, sprites, data binds, complete editor UI and forms.
    unbound = {
        "DocEntryRun":(4,"J"),"DocDataScan":(2,"V"),"DocBinDel":(2,"V"),"DocBinsValidate":(1,"V"),"PrsDollarCmd":(2,"J"),
        "DocForm":(5,"J"),"Doc2PlainText":(2,"J"),"DocBorderLstDraw":(1,"V"),
        "DocDataFmt":(3,"V"),
        "MusicSettingsRst":(0,"V"),"DocHighlight":(4,"J"),"FilesFindMatch":(3,"J"),"Sprite3":(6,"V"),
        "DCDepthBufAlloc":(1,"J"),"SpriteTypeMask":(1,"J"), "DocBinFindNum":(2,"J"),
    }
    imports.update({name:f"{HOST}.unsupported{arity}{result}:({'J'*arity}){result}"
                    for name,(arity,result) in unbound.items()})
    imports.update({
        "MAllocIdent":f"{HOST}.cloneAllocation:(JJ)J",
        "AStrNew":f"{HOST}.unsupported1J:(J)J","StrOcc":f"{HOST}.occurrences:(JJ)J",
        "Spaces2Tabs":f"{HOST}.unsupported2J:(JJ)J","JvmDocMin":"java/lang/Math.min:(JJ)J",
        "WinToTop":"HcrtCompiledGraphics.WinToTop:(JJ)J",
        "TextLenStr":"HcrtCompiledGraphics.TextLenStr:(JJJJJJ)J",
        "HashFind":"HcrtCompiledGraphics.HashFind:(JJJJ)J",
        "JvmUnsupportedDocString":f"{HOST}.unsupported0J:()J",
        "JvmUnsupportedDocLayout":f"{HOST}.unsupported0V:()V",
        "Mat4x4RotX":f"{HOST}.unsupportedJD:(JD)J","Mat4x4RotY":f"{HOST}.unsupportedJD:(JD)J",
        "Mat4x4RotZ":f"{HOST}.unsupportedJD:(JD)J",
        "Mat4x4IdentEqu":"HcrtCompiledGraphics.Mat4x4IdentEqu:(J)J",
    })
    address={"EdLeftClickLink":f"{HOST}.leftClick:()J"}
    indirect=["DocRecalc","DocPutKey"]
    if markup:
        imports.update({"DocHighlight":"HcrtDocBin.DocHighlight:(JJJJ)J",
                        "DocBinFindNum":"HcrtDocBin.DocBinFindNum:(JJ)J",
                        "DocBinsValidate":"HcrtDocBin.DocBinsValidate:(J)V",
                        "DocBinDel":"HcrtDocBin.DocBinDel:(JJ)V",
                        "SpriteTypeMask":"aiwnios/runtime/HcrtSprite.typeMask:(J)J",
                        "Sprite3":"aiwnios/runtime/HcrtSprite.plot:(JJJJJJ)V"})
        imports.pop("DocEntryRun")
        imports["PopUpEd"]="HcrtAutoComplete.PopUpEd:(JJJ)J"
        methods.extend(("DocEntryRun","DocEntryLink"))
        indirect.append("DocEntryRun")
        imports.pop("PrsDollarCmd")
        imports.pop("StrOcc")
        imports.pop("FilesFindMatch")
        methods.extend(("StrOcc","StrFirstRem","StrLastOcc","StrLastRem","WildMatch","FilesFindMatch"))
        methods.extend(("JvmDocReadOnly","JvmDocViewerFlags","JvmDocViewerBounds","JvmDocMarkupTables","JvmDocFreeMarkupTables","PrsDollarCmd","PrsDocFlags","PrsDocFlagSingle",
                        "LexExtStr","DocLoad","DocRead","JvmDocLiteral","JvmDocReleaseLex","JvmDocAssertNoBins","JvmDocVerifyRead","JvmDocWelcomeHash"))
        imports.update({
            "CmpCtrlNew":f"{HOST}.newLex:(JJJ)J","CmpCtrlDel":f"{HOST}.closeLex:(J)V",
            "JvmDocRejectedMarkup":f"{HOST}.rejectedMarkup:(J)V",
            "JvmDocBsf":f"{HOST}.firstBit:(J)J","Lex":f"{HOST}.lex:(J)J","LexGetChar":"HolyCLex.LexGetChar:(J)J",
            "LexExpressionI64":f"{HOST}.literal:(J)J","LexExpression":f"{HOST}.literal:(J)J",
            "DefineMatch":f"{HOST}.unsupported3J:(JJJ)J","DocBinPtrRst":f"{HOST}.unsupported2J:(JJ)J",
            "DocDataScan":f"{HOST}.unsupported2V:(JJ)V","StrMatch":f"{HOST}.unsupported2J:(JJ)J",
            "HashTableNew":"HcrtCompiledGraphics.HashTableNew:(JJ)J","HashAdd":"HcrtCompiledGraphics.HashAdd:(JJ)V",
            "FileRead":f"{HOST}.readMarkup:(JJJ)J","FileNameAbs":f"{HOST}.readonlyPath:(JJ)J",
            "JvmViewerCheckNoBins":f"{HOST}.checkNoBinary:(J)V","JvmCheckViewerPath":f"{HOST}.checkViewerPath:(JJ)V",
            "DocBorderLstDraw":f"{HOST}.unsupported1V:(J)V",
        })
    data={n:f"{HOST}.{m}:()J" for n,m in {
        "doldoc":"docState","gr":"graphics","winmgr":"winmgr","cnts":"counts","blkdev":"blkdev",
        "text":"text",
    }.items()}
    data.update(music="aiwnios/runtime/HcrtGraphics.music:()J",
                sys_focus_task="aiwnios/runtime/HcrtGraphics.focus:()J")
    data.update({f"char_bmp_{n}":f"{HOST}.bitmap{i}:()J" for i,n in enumerate(bitmaps)})
    if markup:
        callbacks=["EdFilterCB","EdOverStrikeCB","EdDollarCB","EdMoreCB","EdDollarTypeCB",
                   "DrawWinScroll","WinDerivedScrollValsUpdate","LeftClickHWinScroll","LeftClickVWinScroll","WheelChangeWinScroll"]
        methods.extend(callbacks)
        methods.extend(("JvmDocTermDetach","JvmDocTermInspect","DefineSub","DocUpdateTaskDocs","DocDisplay","DocBorder",
                        "TermRightClickLink","DocTermNew","DocBorderNew","UserStartUp","UserCmdLine","WinScrollsInit","CtrlFindUnique",
                        "DocBorderLstDraw","DocDataFmt","DocEntryCopy","DocInsDoc","DocType","Type","IsRaw",
                        "DrvChk","Drv2Let","Let2Let","Let2BlkDevType","DrvTextAttrGet","blkdev_text_attr","drv_text_attr"))
        indirect.extend(("LeftClickHWinScroll","LeftClickVWinScroll","WheelChangeWinScroll"))
        address.update({name:f"{HOST}.{name}:()J" for name in callbacks+["TermRightClickLink"]})
        for name in ("DocBorderLstDraw","DocDataFmt"):
            imports.pop(name)
        imports.update({
            "WinScrollNull":"HcrtCompiledGraphics.WinScrollNull:(JJ)V",
            "WinScrollRestore":"HcrtCompiledGraphics.WinScrollRestore:(JJ)V",
            "WinZBufUpdate":"HcrtCompiledGraphics.WinZBufUpdate:()V",
            "TaskDerivedValsUpdate":"HcrtCompiledGraphics.TaskDerivedValsUpdate:(JJ)V",
            "GrRect":"HcrtCompiledGraphics.GrRect:(JJJJJ)J",
            "MenuDel":"HcrtCompiledGraphics.MenuDel:(J)V",
            "MenuFile":f"{HOST}.menuFile:(JJJ)J",
            "UserTaskCont":f"{HOST}.userTaskCont:()V",
            "DocPrint":f"{HOST}.docPrint:(JJ[J)J",
            "StrPrint":f"{HOST}.strPrint:(JJ[J)J",
            "MStrPrint":f"{HOST}.mStrPrint:(J[J)J",
            "StrMatch":f"{HOST}.strMatch:(JJ)J",
            "JvmTerminalActive":f"{HOST}.terminalActive:()J",
            "Bsr":f"{HOST}.lastBit:(J)J","EndianI64":"java/lang/Long.reverseBytes:(J)J",
            "DocDump":f"{HOST}.unsupported2V:(JJ)V","DocGR":f"{HOST}.unsupported2V:(JJ)V",
            "throw":"aiwnios/runtime/HcrtGraphics.fail:(JJ)V",
        })
    opts=[word for flag,items in (("--import",imports),("--data-import",data),("--code-address",address))
          for n,m in items.items() for word in (flag,f"{n}={m}")]
    subprocess.run([sys.executable,ROOT/"ports/jvm/tools/holyc-to-jvm.py","--module","--unsafe","--managed-indirect",",".join(indirect),*opts,
                    binary,root,code,",".join(methods),out/"HcrtCompiledDolDoc.class"],
                    env=env,check=True,timeout=60)


def reference(binary,root,env):
    script=root/"DolDocNativeOracle.HC"
    script.write_bytes(STYLE.read_bytes()+(BOOT / "GameDocCheck.HC").read_bytes()+
                       (NATIVE / script.name).read_bytes().replace(b"ExitAiwnios(0);",
                           b'"Native DolDoc controls %d\\n",GameDocCheck;\nExitAiwnios(0);'))
    run=subprocess.run([binary,"-F","-dc",script.name],cwd=root,env=env,capture_output=True,
                       encoding="utf-8",check=True,timeout=60)
    if "Native DolDoc writes 2" not in run.stdout.splitlines():
        raise ValueError(f"Native DolDoc write failed: {run.stdout[-2000:]}")
    checked=[]
    for kind,name,expected in (
        ("write","DolDocSaved.txt",b"al(EDIT)pha $$ literal\nbeta\tsecond\n"),
        ("key","DolDocEditor.txt",b"alxpha $$ literal\nbeta\tsecond\n"),
    ):
        data=(root/name).read_bytes()
        if data!=expected:
            raise ValueError(f"Unexpected native DocWrite content: {data!r}")
        checked.append(f"boot-doldoc-{kind} {len(data)} {hashlib.sha256(data).hexdigest()}")
    style=re.findall(r"^Native DolDoc style ([0-9A-F]{16})$",run.stdout,re.M)
    if len(style)!=1 or style[0]=="0000000000000000":
        raise ValueError(f"Native styled layout was not verified: {run.stdout[-2000:]}")
    checked.append(f"boot-doldoc-style {style[0]}")
    controls=re.findall(r"^Native DolDoc controls (\d+)$",run.stdout,re.M)
    if controls!=["15"]:
        raise ValueError(f"Native DolDoc cursor and clear parity fixture failed: {controls!r}")
    checked.append(f"boot-doldoc-controls {controls[0]}")
    return checked


def welcome_reference(binary,root,env):
    script=root/"DolDocWelcomeNative.HC"
    script.write_bytes(WELCOME_HASH.read_bytes()+(NATIVE / script.name).read_bytes())
    run=subprocess.run([binary,"-F","-dc",script.name],cwd=root,env=env,capture_output=True,check=True,timeout=60)
    match=re.findall(rb"^boot-doldoc-open \d+ \d+ [0-9A-F]{16}$",run.stdout,re.M)
    if len(match)!=1:
        raise ValueError(f"Native Start.DD failed: {run.stdout[-2000:]!r}")
    return match[0].decode("ascii")


def prepare_welcome_media(binary,root,out,jdk,with_prompt):
    import shutil
    if not with_prompt:
        from . import lexer as lex
        work=root/"jvm-welcome-lexer"
        work.mkdir()
        lex.build(work,binary,root,jdk)
        for path in (work/"HolyCLex.class",work/"aiwnios/runtime/LexUnavailable.class",
                     *(work/"lex-tables").glob("*.bin")):
            target=out/path.relative_to(work)
            target.parent.mkdir(parents=True,exist_ok=True)
            shutil.copyfile(path,target)
    boot=out/"boot"
    boot.mkdir(exist_ok=True)
    shutil.copyfile(ROOT/"Doc/Start.DD",boot/"Start.DD")
