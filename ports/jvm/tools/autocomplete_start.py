"""AOT compile the original completion index, worker and query code."""
import re
import subprocess
import sys
import zipfile
from . import ROOT
from .taskinit import body

HOST = "aiwnios/runtime/HcrtComplete"
GFX = "aiwnios/runtime/HcrtGraphics"


def editor():
    # Build matching from the kernel's own set of link types. A file may
    # refer to a source symbol (MN), never a process/host address (AD/AI).
    types = body("DocInit.HC",b'DefineLstLoad("ST_LINK_TYPES",',b');').split(b',',1)[1]
    cvt=body("DocLink.HC",b"public I64 EdLinkCvt(",b"public Bool DocLinkChk(")
    cvt=cvt[:cvt.index(b"  if (!link_st")] + b"  if (!link_st || !*link_st) return -1;\n"+cvt[cvt.index(b"  st=StrNew("):]
    cvt=cvt.replace(b'DefineMatch(st,"ST_LINK_TYPES",',b'LstMatch(st,'+types+b',')
    # Reuse the caller's addressable slots on the one level of indirection.
    # All published source records below are normalized FL: links.
    cvt=cvt[:cvt.index(b"\tif (tmph=HashFind")] + b"""
        tmph=HashFind(filename2,Fs->hash_table,HTG_SRC_SYM);
        Free(st);
        if (!tmph || !tmph->src_link || tmph->src_link[0]!='F' ||
            tmph->src_link[1]!='L' || tmph->src_link[2]!=':') return -1;
        return EdLinkCvt(tmph->src_link,_filename,_needle_str,_num,edf_dof_flags);
      case LK_FILE:
      case LK_PLAIN:
        break;
""" + cvt[cvt.index(b"      case LK_FILE_LINE:"):cvt.index(b"      case LK_FILE_ANCHOR:")] + b"""
      default:
        res=-1;
    }
  } else
    filename2=st;
  if (res>=0) filename=StrNew(filename2);
""" + cvt[cvt.index(b"  Free(st);\n  if (_filename)"):]
    cvt=cvt.replace(b"      case LK_DOC_LINE:\n",b"")
    # Read-only DocFileEd: one guest terminal already exists in this
    # servant. Keep its rendering/ownership; use DocLoad rather than swapping
    # a separate writable file editor into the parent.
    file_ed=body("DocLink.HC",b"Bool DocFileEd(",b"#define DFT_ADDR_LINK_BIN_SIZE")
    file_ed=file_ed[:file_ed.index(b"  CDocEntry *doc_e;")]+b"""
  CDoc *doc=DocPut;
  U8 *src;
  Bool res=FALSE;
  if (!doc || !filename || edf_dof_flags) return FALSE;
  I64 *size=CAlloc(sizeof(I64));
  if (!(src=JvmACReadDocument(filename,size))) {Free(size);return FALSE;}
  if (type==LK_PLAIN || type==LK_PLAIN_LINE || JvmACPlain(filename))
    doc->flags|=DOCF_PLAIN_TEXT_TABS;
  if (type==LK_PLAIN_LINE) type=LK_FILE_LINE;
  doc->max_entries=I64_MAX;
  doc->desc='Edit';
  DocLoad(doc,src,*size);
  Free(size);
  Free(src);
  res=TRUE;
""" + file_ed[file_ed.index(b"\tswitch (type)"):file_ed.index(b"\t  case LK_FILE_ANCHOR:")]+file_ed[
    file_ed.index(b"\t  default:\n\t    DocCenter"):file_ed.index(b"      if (edf_dof_flags&EDF_WAS_WRITE)")] + b"""
  View;
  return res;
}
"""
    ed=body("DocEd.HC",b"public Bool Ed(",b"public Bool Plain(")
    ed=ed[:ed.index(b"  U8 *filename")] + b"""
  I64 *slots=CAlloc(3*sizeof(I64)),kind;
  Bool res=FALSE;
  kind=EdLinkCvt(link_st,slots,slots+1,slots+2,edf_dof_flags);
  if (kind>=0)
    res=DocFileEd(kind,slots[0],slots[1],slots+2,edf_dof_flags);
  Free(slots[0]);
  Free(slots[1]);
  Free(slots);
  return res;
}
"""
    up=body("DocEd.HC",b"public I64 PopUpEd(")
    fmt=re.search(rb'st=MStrPrint\("([^\n]+)",filename\);',up)[1]
    command=fmt.replace(rb'\"%Q\"',b'args[0]')
    if b'%' in command or b'Ed(' not in command:
        raise ValueError("Unexpected editor popup expression")
    up=up.replace(b'U8 *st=MStrPrint("'+fmt+b'",filename);',
                  b'I64 *st=CAlloc(2*sizeof(I64)); st[0]=&JvmACEditor; st[1]=filename;')
    return b"\n".join((
        b"""extern U8 *JvmACReadDocument(U8 *name,I64 *length);
extern Bool JvmACPlain(U8 *name);
extern U32 char_bmp_white_space[16];
CHashTable *JvmACSources(U8 *p,CHashTable *table) {
  CHashTable *head;
  CHashSrcSym *sym;
  if (p) {
    table=HashTableNew(2048);
    table->next=Fs->hash_table->next;
    Fs->hash_table->next=table;
    while (*p) {
      sym=CAlloc(sizeof(CHashSrcSym));
      sym->type=HTT_HELP_FILE;
      sym->str=StrNew(p);
      p+=StrLen(p)+1;
      sym->src_link=StrNew(p);
      p+=StrLen(p)+1;
      HashAdd(sym,table);
    }
    return table;
  }
  for (head=Fs->hash_table;head;head=head->next) {
    if (head->next==table && table) {
      head->next=table->next;
      HashTableDel(table);
      break;
    }
  }
  return NULL;
}""",
        body("StrA.HC",b"U64 ToUpper(",b"U8 *LstSub("),
        body("StrA.HC",b"I64 LstMatch(",b"I64 Spaces2Tabs("),
        body("StrA.HC",b"U8 *StrLastOcc(",b"U8 *StrLastRem("),
        body("StrScan.HC",b"I64 Str2I64(",b"F64 Str2F64("),
        body("DocFind.HC",b"public Bool DocGoToLine(",b"public Bool DocFind("),
        body("DocRecalcLib.HC",b"public U0 DocCenter(",b"public U0 DocBottom("),
        cvt,file_ed,ed,b"I64 JvmACEditor(I64 *args) {return "+command+b"}",up,
        body("ACFill.HC",b"U0 ACMan("),
    ))


def popup():
    # Fixed format commands do not need a second compiler. Keep the dialog
    # statement as guest source, passing its arguments in a job owned by
    # the waiting parent. No source text is evaluated by the Java host.
    definition=body("ACFill.HC",b"U0 ACDPopUpDef(",b"U0 ACDDef(")
    fmt=re.search(rb'buf=MStrPrint\("([^\n]+)",st,num\);',definition)[1]
    command=fmt.replace(rb'\"%s\"',b'args[0]').replace(b'%d',b'args[1]')
    if b'%' in command or b'View;' not in command:
        raise ValueError("Unexpected dictionary popup expression")
    definition=definition.replace(b'U8 *buf;',b'I64 *buf;').replace(
        b'buf=MStrPrint("'+fmt+b'",st,num);',
        b'buf=CAlloc(3*sizeof(I64)); buf[0]=&JvmACAction; buf[1]=st; buf[2]=num;')
    # TaskExe's slot for the dynamic source is lowered to a managed CALL
    # here, matching JobRunOne's existing callback ABI.
    task=body("Job.HC",b"CJob *TaskExe(",b"CJob *TaskText(")
    task=task.replace(b'res->job_code=JOBT_EXE_STR;',b'res->job_code=JOBT_CALL;').replace(
        b'res->aux_str=StrNew(data,adam_task);',b'res->addr=*data(I64 *); res->fun_arg=data+sizeof(I64);')
    pop=body("Job.HC",b"I64 PopUp(",b"I64 PopUpPrint(").replace(
        b'JobResScan(tmpc,&res);',b'while (!JobResScan(tmpc,&res)) Yield;')
    pop=pop.replace(b"  CTask *task=Spawn(",b"  if (!JvmACRoom) return DOCM_CANCEL;\n  CTask *task=Spawn(")
    view=body("DocGet.HC",b"U0 EdUndoFilter(",b'#help_index "DolDoc/Input').replace(
        b'I64 ch,sc;',b'I64 ch,*sc=CAlloc(sizeof(I64));').replace(
        b'GetKey(&sc,TRUE)',b'GetKey(sc,TRUE)').replace(b'while (sc&',b'while (*sc&').replace(
        b'if (_sc) *_sc=sc;',b'if (_sc) *_sc=*sc; Free(sc);')
    return b"\n".join((
        b"""#define PAUSE JvmGraphicsSpin;
extern U0 JvmGraphicsSpin();
extern Bool JvmACRoom();
extern U0 JvmACDocPrint(CDoc *doc,U8 *format,I64 first=0,I64 second=0);
// This projection operates only on the read-only virtual boot volume.
CFile *FOpen(U8 *path,U8 *mode,I64 cnt=0,CTask *heap=NULL) {
  CFile *f;
  U8 *fd;
  if (cnt || !mode || *mode!='r' || mode[1] || !(fd=VFsFOpen(path,FALSE))) return NULL;
  f=CAlloc(sizeof(CFile),heap);
  f->flags=FF_VIRT;
  f->fd=fd;
  return f;
}
U0 FClose(CFile *f) { if (f) { VFsFClose(f->fd); Free(f); } }
""",
        body("DskCFile.HC",b"Bool FBlkRead(",b"  CDrv *dv=f->dv;")+b"  return FALSE;\n}",
        body("ACFill.HC",b"public U8 *ACDDefGet(",b"U0 ACDPopUpDef(").replace(
            b"In(s+",b"JvmACInputKeys(s+").replace(b"DocPrint(",b"JvmACDocPrint("),
        body("Message.HC",b"I64 FlushMsgs(",b"I64 ScanChar(").replace(
            b"res=0,arg1,arg2;",b"res=0;").replace(b"ScanMsg(&arg1,&arg2,",b"ScanMsg(NULL,NULL,"),
        b"""I64 GetKey(I64 *scan=NULL,Bool echo=FALSE,Bool raw_cursor=FALSE) {
  I64 *words=CAlloc(2*sizeof(I64)),ch;
  GetMsg(words,words+1,1<<MSG_KEY_DOWN);
  ch=*words;
  if (scan) *scan=words[1];
  if (echo && !(words[1]&SCF_KEY_DESC)) DocPutKey(DocPut,ch,words[1]);
  Free(words);
  return ch;
}""",view,
        body("DocEd.HC",b"public Bool View(",b'#help_index "DolDoc"'),
        b"I64 JvmACAction(I64 *args) {"+command+b" return 0; }",
        body("KTask.HC",b"U0 SrvTaskCont(",b"U0 UserTaskCont("),
        body("KTask.HC",b"U0 SrvCmdLine(",b"U0 UserCmdLine(").replace(b"  DocTermNew;",b"  JvmACTerminal;"),
        task,pop,definition,editor(),
        body("ACFill.HC",b"U0 ACDDef(",b"U0 ACMan(").replace(b"In(s+",b"JvmACInputKeys(s+"),
    ))


def prepare(binary, root, out, env):
    # The desktop distribution has a read-only boot drive. Bundle the exact
    # source corpus used by FULL_PACKAGE, not a list of example completions.
    with zipfile.ZipFile(out/"ac-source.zip", "w", zipfile.ZIP_DEFLATED) as files:
        for path in sorted((ROOT/"Src").rglob("*")):
            if path.suffix in (".HC",".HH") and path.is_file():
                files.write(path, str(path.relative_to(ROOT)))
        files.write(ROOT/"Src/ACWords.DATA","Src/ACWords.DATA")
        for folder in ("Doc","AiwniosHelp"):
            for path in sorted((ROOT/folder).rglob("*.DD")):
                if path.is_file():
                    files.write(path, str(path.relative_to(ROOT)))
    values=re.findall(rb"0x[0-9A-Fa-f]+|\b\d+\b",body("StrA.HC",b"  char_bmp_alpha_numeric[16]=",b"},"))[1:]
    if len(values)!=16:
        raise ValueError("Unexpected HolyC identifier bitmap")
    bitmap=b"\n".join(f"char_bmp_alpha_numeric[{n}]=".encode()+v+b";" for n,v in enumerate(values))
    startup=body("FULL_PACKAGE.HC",b'  ACInit("',b'\n')
    init=body("ACInit.HC",b"public U0 ACDWordsLoad(")
    # FileRead writes through the size pointer. Use an addressable guest cell
    # rather than taking the address of a JVM local.
    init=init.replace(b"I64 size;",b"I64 size,*length=CAlloc(8);").replace(
        b"ACD_WORD_FILENAME,&size)) {",b"ACD_WORD_FILENAME,length)) {\n    size=*length;").replace(
        b"    Free(in_start);\n  }",b"    Free(in_start);\n  }\n  Free(length);")
    init=init.replace(b"  try {",b"  {").replace(b"  } catch\n    Fs->catch_except=TRUE;",b"  }")
    task=body("ACTask.HC",b"U0 ACDDictWordsAdd(")
    task=task.replace(b"I64 i,data_col;",b"I64 i,data_col,*cursor=CAlloc(8);").replace(
        b"doc_e,&data_col);",b"doc_e,cursor);\n  data_col=*cursor;\n  Free(cursor);")
    task=task.replace(b"I64 ch,scan_code=0,last_scan_code=0;",b"I64 *ch=CAlloc(8),scan_code=0,last_scan_code=0;").replace(
        b"ScanMsg(&ch,",b"ScanMsg(ch,").replace(b"(ch==CH_ESC||ch==CH_SHIFT_ESC)",b"(*ch==CH_ESC||*ch==CH_SHIFT_ESC)")
    task=task.replace(b'MemCmp(ac.cur_word,', b'JvmACPrefixCmp(ac.cur_word,')
    task=task.replace(b"  DocTermNew;",b"  JvmACTerminal;").replace(b"      '' CH_SPACE;",b"      DocPutKey(doc,CH_SPACE,0);")
    # Print through the AC task's DolDoc, using the original formatting.
    task=task.replace(b"if (i) '\\n';",b'if (i) JvmACPrint("\\n");')
    task=re.sub(rb'(?m)^([ \t]*)("(?:[^"\\]|\\.)*"(?:,[^;\n]+)?)\s*;',rb'\1JvmACPrint(\2);',task)
    # For symbol names, the AOT source metadata admits only [A-Za-z_]\w*.
    # This restricted alphabet cannot require %$Q quote/dollar escaping.
    task=task.replace(b'%$$Q',b'%s')
    from . import training_start
    task, extras, im, da, cb=training_start.install(task)
    task=task.replace(b"  I64 *ch=CAlloc(8),scan_code",b"  I64 *ch=JvmACKey,scan_code")
    help_keys=body("DocPutKey.HC",b'if (sc&SCF_SHIFT)\n\t\t\tEd("::/Doc/About',b"\n\t\t    }").replace(b'Ed("',b'PopUpEd("').replace(b'.Z");',b'.Z",Fs);')
    src=out/"AutoComplete.HC"
    src.write_bytes(b"\n".join((
        b"""extern CAutoCompleteGlbls ac;
extern CAutoCompleteDictGlbls acd;
extern CTask *adam_task;
extern CTask *sys_focus_task;
extern U32 char_bmp_alpha_numeric[16];
extern I64 JvmACMax(I64 x,I64 y);
extern U0 JvmACTerminal();
extern I64 *JvmACKey();
extern U0 JvmACPrint(U8 *format,I64 first=0,I64 second=0);
extern U8 *JvmACNextFile();
extern U0 JvmACStartFiles(U8 *mask,I64 flags);
extern U0 JvmACXTalk(CTask *t,U8 *s);
extern U0 JvmACType(U8 *path,I64 flags);
// Do not read past the end of a word if it is shorter than the query.
I64 JvmACPrefixCmp(U8 *left,U8 *right,I64 n) {
  while (n-->0)
    if (*left++!=*right++) return 1;
  return 0;
}
I64 JvmACBytes() { return sizeof(CAutoCompleteDictGlbls); }
CDirEntry *FilesFind(U8 *mask,I64 flags=0) {
  CDirEntry *first=NULL,*last,*d;
  U8 *name;
  JvmACStartFiles(mask,flags);
  while (name=JvmACNextFile) {
    d=CAlloc(sizeof(CDirEntry)); d->full_name=name;
    if (first) last->next=d; else first=d;
    last=d;
  }
  return first;
}
U0 JvmACInputKeys(U8 *suffix) {
  while (*suffix) TaskMsg(Fs,NULL,MSG_KEY_DOWN,*suffix++,0,0);
}
""",
        body("DskDirA.HC",b"U0 DirEntryDel(",b"U0 DirTreeDel2("),
        body("KDataTypes.HC",b"U0 LinkedLstDel(",b"U8 *LinkedLstCopy("),
        body("KHashB.HC",b"U0 HashDel(",b"I64 HashTablePurge("),
        body("FULL_PACKAGE.HC",b"U8 *AStrNew(",b"U8 *MAllocIdent("),
        body("StrB.HC",b"U8 *MStrUtil(",b"U0 GetOutOfDollar("),
        body("Keyboard.HC",b"I64 KbdMsEvtTime(",b"I64 kb_mtx="),
        body("KTask.HC",b"U0 DeathWait(",b"Bool Kill(").replace(b"XTalk(",b"JvmACXTalk("),
        popup(),
        task.replace(b"MaxI64(",b"JvmACMax(").replace(b'      Type("::/Doc/StandBy.DD",0);',b'      JvmACType("::/Doc/StandBy.DD",0);'),
        init,
        b"U0 JvmACStart() {",bitmap,
        body("ACInit.HC",b"acd.has_words=",b"public U0 ACDWordsLoad("), startup,b"}",
        b"""U0 JvmACFill(I64 sc,I64 ch) {
  if (sc.u8[0]==SC_F1 && !(sc&(SCF_CTRL|SCF_ALT|SCF_KEY_DESC))) {
""", help_keys, b"""
    return;
  }
  if (!AutoComplete(ON)) return;
  if (SC_F1<=sc.u8[0]<=SC_F10) {
    if (sc&SCF_SHIFT) ACMan(sc.u8[0]-SC_F1+1,Fs);
    else ACFillIn(sc.u8[0]-SC_F1+1);
  }
  else if ('0'<=ch<='9') {
    if (sc&SCF_SHIFT) ACDDef(ch-'0',Fs);
    else ACDFillin(ch-'0');
  }
}
U0 JvmACFinished() {
  ac.task=NULL;
  Free(ac.cur_word); ac.cur_word=NULL;
  ac.num_fillins=acd.num_fillins=0;
}
U0 JvmACEnd() {
  AutoComplete;
  Free(ac.cur_word); ac.cur_word=NULL;
  HashTableDel(ac.hash_table); ac.hash_table=NULL;
  Free(acd.word_lst); acd.word_lst=NULL;
}
I64 JvmACInspect(I64 n) {
  switch(n) {
  case 0: return ac.num_words;
  case 1: return acd.num_words;
  case 2: return ac.task;
  case 3: return ac.cur_word;
  case 4: return ac.num_fillins;
  case 5: return acd.num_fillins;
  }
  return 0;
}
""",
    )))
    methods=("JvmACFill,JvmACFinished,JvmACStart,JvmACEnd,JvmACPrefixCmp,JvmACInspect,JvmACBytes,FilesFind,DirTreeDel,DirEntryDel,"
             "HashDel,HashTableDel,AStrNew,AMAlloc,ACAlloc,MStrUtil,KbdMsEvtTime,DeathWait,"
             "FOpen,FBlkRead,FClose,ACDDefGet,ACDDefsGet,ACDDefsPut,ACDDef,ACDPopUpDef,"
             "FlushMsgs,GetMsg,GetKey,EdUndoFilter,DocGetKey,View,JvmACAction,SrvTaskCont,SrvCmdLine,TaskExe,PopUp,"
             "JvmACEditor,JvmACSources,EdLinkCvt,Ed,DocFileEd,PopUpEd,DocCenter,DocGoToLine,ACMan,"
             "ToUpper,LstMatch,StrOcc,StrLastOcc,Str2I64,LinkedLstDel,ACDWordPtAt,ACDFillin,ACFillIn,JvmACInputKeys,ACDDictWordsAdd,ACDocRst,ACSkipCrap,"
             "ACPriorWordInStr,ACFillInAdd,ACPutChoices,ACTaskNormal,ACTaskEndCB,ACTask,AutoComplete,"
             "ACDWordsLoad,ACHashAdd,ACSingleFileAdd,ACMainFileLstTraverse,ACInit")
    imports={
        "JvmACRoom":f"{HOST}.room:()J",
        "JvmACReadDocument":f"{HOST}.readDocument:(JJ)J","JvmACPlain":f"{HOST}.plain:(J)J",
        "VFsFOpen":f"{HOST}.open:(JJ)J","VFsFClose":f"{HOST}.close:(J)V",
        "VFsFSeek":f"{HOST}.seek:(JJ)J","VFsFBlkRead":f"{HOST}.read:(JJJJ)J",
        "JvmACDocPrint":f"{HOST}.docPrint:(JJJJ)V","JvmGraphicsSpin":f"{GFX}.pause:()V",
        "BreakUnlock":"aiwnios/runtime/HcrtTaskRuntime.breakUnlock:(J)J",
        "JobResScan":"HcrtCompiledJobs.JobResScan:(JJ)J@2",
        "FileFind":f"{HOST}.fileFound:(JJJ)J","FileRead":f"{HOST}.fileRead:(JJJ)J",
        "JvmACStartFiles":f"{HOST}.startFiles:(JJ)V","JvmACNextFile":f"{HOST}.nextFile:()J",
        "JvmACTerminal":f"{HOST}.attach:()V","JvmACKey":f"{HOST}.key:()J",
        "JvmACPrint":f"{HOST}.print:(JJJ)V","JvmACType":f"{HOST}.type:(JJ)V",
        "StrICmp":f"{HOST}.ignoreCase:(JJ)J",
        "DrvTextAttrGet":"HcrtCompiledDolDoc.DrvTextAttrGet:(J)J",
        "Kill":f"{HOST}.kill:(JJJ)J","Spawn":f"{HOST}.spawn:(JJJJJJJ)J",
        "Free":f"{GFX}.free:(J)V","CAlloc":f"{HOST}.allocate:(JJ)J","MAlloc":f"{HOST}.allocate:(JJ)J",
        "MemCpy":f"{GFX}.memCpy:(JJJ)J","StrLen":f"{GFX}.strLen:(J)J", "StrCpy":f"{GFX}.strCpy:(JJ)J",
        "StrCmp":f"{GFX}.strCmp:(JJ)J","StrNew":f"{HOST}.strNew:(JJ)J",
        "tS":f"{GFX}.seconds:()D","JvmACMax":"java/lang/Math.max:(JJ)J",
        "Yield":"aiwnios/runtime/GuestScheduler.yieldTask:()V","Sleep":"HcrtGamePrimitives.Sleep:(J)V",
        "Exit":f"{GFX}.settingsExit:()V",
    }
    for name,sig in {"HashFind":"(JJJJ)J","HashAdd":"(JJ)V","HashTableNew":"(JJ)J","TaskValidate":"(J)J",
                     "DocPut":"(J)J","DocLock":"(J)J","DocUnlock":"(J)J","TaskMsg":"(JJJJJJ)J",
                     "WinZBufUpdate":"()V","WinHorz":"(JJJ)J","WinVert":"(JJJ)J","WinToTop":"(JJ)J",
                     "LBEqu":"(JJJ)J","BreakLock":"(J)J","JobDel":"(J)V","Suspend":"(JJ)J","JobsHndlr":"(JJ)J",
                     "TaskRstAwaitingMsg":"(J)V","QueIns":"(JJ)V","ScanMsg":"(JJJJ)J"}.items():
        imports[name]=f"HcrtCompiledGraphics.{name}:{sig}"
    for name,sig in {"DocLoad":"(JJJ)V","DocPutKey":"(JJJ)V","DocRecalc":"(JJ)J","StrUtil":"(JJ)J","DocRst":"(JJ)V","DocScanLine":"(JJJJ)J","DocCursor":"(JJ)J"}.items():
        imports[name]=f"HcrtCompiledDolDoc.{name}:{sig}"
    for name,sig in {"Move":"(JJ)J","TaskWait":"(JJ)V","JvmACXTalk":"(JJ)V","ClassMemberLstDel":"(J)V",
                     "Tabs2Spaces":"(J)J","ScaleIndent":"(JD)J"}.items():
        arity = "JD" if sig=="(JD)J" else str(len(sig)-3)+sig[-1]
        imports[name]=f"aiwnios/runtime/HcrtDolDoc.unsupported{arity}:{sig}"
    data={"char_bmp_white_space":"aiwnios/runtime/HcrtDolDoc.bitmap4:()J","ac":f"{GFX}.autoComplete:()J","acd":f"{HOST}.dictionary:()J",
          "char_bmp_alpha_numeric":f"{HOST}.bitmap:()J","adam_task":f"{GFX}.adamField:()J",
          "sys_focus_task":f"{GFX}.focus:()J", "cnts":f"{GFX}.counts:()J",
          "kbd":"aiwnios/runtime/HcrtKeyboard.keyboard:()J","ms_hard":"aiwnios/runtime/HcrtMouse.hardware:()J",
          "text":"aiwnios/runtime/HcrtTaskRuntime.text:()J"}
    callbacks={"JvmACEditor":f"{HOST}.editorToken:()J","SrvCmdLine":f"{HOST}.serverToken:()J","JvmACAction":f"{HOST}.actionToken:()J",
               "ACTask":f"{HOST}.startToken:()J","ACTaskEndCB":f"{HOST}.endToken:()J"}
    methods+=','+','.join(extras)
    imports.update(im);data.update(da);callbacks.update(cb)
    opts=[word for flag,table in (("--import",imports),("--data-import",data),("--code-address",callbacks))
          for n,m in table.items() for word in (flag,f"{n}={m}")]
    subprocess.run([sys.executable,ROOT/"ports/jvm/tools/holyc-to-jvm.py","--module","--unsafe",*opts,
                    binary,root,src,methods,out/"HcrtAutoComplete.class"],timeout=60,check=True,env=env)
