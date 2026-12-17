"""Export the real guest graphics initialization and frame update path."""
import re
import subprocess
import sys
from . import BOOT, NATIVE, ROOT
from .taskinit import body

HOST = "aiwnios/runtime/HcrtGraphics"
HEAP = "aiwnios/runtime/DataHeap"
TASK = "aiwnios/runtime/HcrtTaskRuntime"
DISPLAY = "aiwnios/runtime/GuestDisplay"

DATA = {
    "gr": "graphics", "gr_palette_std": "stdPalette", "gr_cur_palette": "currentPalette",
    "sys_winmgr_task": "manager", "sys_task_being_scrn_updated": "drawingTask",
    "winmgr": "winmgr", "old_ms": "oldMouse", "jvm_single_ms": "clickOrigin",
    "music": "music", "ac": "autoComplete", "sys_cur_submenu_entry": "menuEntry", "ode_alloced_factor": "odeFactor", "fp_set_std_palette": "setStdPalette",
}
CODE = {"PaletteSetStd": 0, "DCTransform": 4, "DCLighting": 5, "SCRoutine": 1, "GraphicsMenuOverlay": 1}

DECLS = b"""
extern I64 JvmGraphicsCPUs();
#define mp_cnt JvmGraphicsCPUs()
extern U0 JvmAPWait();
#define PAUSE JvmGraphicsSpin;
extern U0 JvmGraphicsSpin();
extern I64 sys_semas[SEMA_SEMAS_NUM];
extern U0 (*fp_update_ctrls)(CTask *);

extern CCPU cpu_structs[64];
extern CWinMgrGlbls winmgr;
extern F64 ode_alloced_factor;
extern U0 (*fp_set_std_palette)();
extern CBGR48 gr_cur_palette[COLORS_NUM];
extern U0 __GrPaletteColorSet(I64,CBGR48);
extern I64 ScreenUpdateInProgress();
extern U0 UpdateScreen(U8 *,I64,I64,I64);
extern Bool GrUpdateScrn();
extern Bool GrScreenSaverUpdate();
extern U0 GrSetTextBaseSize(I64,I64);
extern U0 GrUpdateTextModeText();
extern U0 DrawCtrls(CTask *task);
extern U0 DocUpdateTaskDocs(CTask *task);
extern U0 JvmUnsupportedOde(CTask *task);
extern U0 SCRoutine(I64 unused);
extern U0 SpawnCore(U0(*fp)(I64),CCPU *,I64);
extern CTask *adam_task;
extern U0 DrawWindowNew();
extern I64 __GetTicksHP();
extern I64 __GetTicks();
extern CMsStateGlbls old_ms;
extern CD3I64 jvm_single_ms;
extern U0 CheckForKBData();
extern U0 JvmUnsupportedMedia();
extern U0 JvmDesktopPoll();
extern I64 JvmGraphicsSample();
extern U0 JvmGraphicsInput(I64,I64,I64);
extern U0 GraphicsWriteSample();
extern U0 DrawMenu(CDC *);
extern U8 *ScanCode2KeyName(I64);
extern U0 GraphicsMenuOverlay(CDC *);
extern I64 JvmGraphicsMax(I64,I64);
extern CMenuEntry *sys_cur_submenu_entry;

extern U0 WinMgrStart();
extern I64 WinMgrRenderFrame();
extern I64 JvmGraphicsExecute(U8 *);



"""


def strip_try(source, head, end):
    """Keep the original success body; absent kernel unwinding fails closed."""
    a = source.index(head)
    b = source.index(b"catch {", a)
    c = source.index(end, b)
    return source[:a] + source[a:b].replace(b"try {", b"{", 1).replace(b"try\n", b"\n", 1) + source[c:]



def source_menu(binary,root,env):
    # Parse the fixed boot document with the actual HolyC MenuFile at build time.
    script=root/"GraphicsMenuDump.HC"
    script.write_bytes((NATIVE / script.name).read_bytes())
    result=subprocess.check_output([binary,"-F","-dc",script.name],cwd=root,env=env,stderr=subprocess.STDOUT,
                                   timeout=40)
    metadata=re.findall(rb"^guest-menu-state (\d+) (\d+)$",result,re.M)
    if len(metadata)!=1:
        raise ValueError(f"Unable to build the guest menu: {result[-3000:]!r}")
    flags,attr=map(int,metadata[0])
    if not 0<=attr<=255:
        raise ValueError("Invalid native menu text attribute")
    rows=re.findall(rb"^guest-menu (-?\d+) (-?\d+) (-?\d+) (-?\d+) ([01]) ([A-Za-z0-9_]{1,31})$",
                    result,re.M)
    if len(rows)!=sum(row.startswith(b"guest-menu ") for row in result.splitlines()) or not rows:
        raise ValueError("Malformed native menu graph")
    stmts=[b"if (!m) return NULL;",b"CMenuEntry **top=&m->sub,**tail=NULL,*entry;",
           b"m->task=task; m->flags=%d; m->attr=%d;" % (flags,attr)]
    top_count=0
    for parent,code,arg1,arg2,is_dir,name in rows:
        parent,code,arg1,arg2,is_dir=map(int,(parent,code,arg1,arg2,is_dir))
        stmts.append(b'entry=CAlloc(sizeof(CMenuEntry),task); if (!entry) {MenuDel(m);return NULL;}'
                     b'StrCpy(entry->name,"%s");' % name)
        stmts.append(b'entry->msg_code=%d; entry->arg1=%d; entry->arg2=%d; entry->dir=%d;' %
                     (code,arg1,arg2,is_dir))
        if parent==-1 and is_dir:
            stmts.append(b"*top=entry; top=&entry->next; tail=&entry->sub;")
            top_count+=1
        elif parent==top_count-1 and parent>=0 and not is_dir:
            stmts.append(b"*tail=entry; tail=&entry->next;")
        else:
            raise ValueError("Unexpected nesting in the native boot menu")
    if result.splitlines().count(b"guest-menu-end %d" % top_count)!=1:
        raise ValueError("Incomplete native menu graph")
    return (b"CMenu *GraphicsMenuLoad(CTask *task) {\nCMenu *m=CAlloc(sizeof(CMenu),task);\n"+
            b"\n".join(stmts)+b"\nreturn m;\n}\n")

def prepare(binary, root, out, env):
    code = out / "GraphicsKernel.HC"
    checks = (BOOT / "GraphicsKernelChecks.HC").read_bytes()
    graphics = (ROOT / "Src/GrGlbls.HC").read_bytes().replace(b"} gr;",b"};\nextern CGrGlbls gr;")
    values = re.findall(rb"0x[0-9A-Fa-f]+", body("GrPalette.HC",b"public CBGR48 gr_palette_std",b"public CBGR48 gr_palette_gray"))
    if len(values) != 16:
        raise ValueError("Unexpected original VGA palette shape")
    pal_init = b"U0 GraphicsLoadPalette() {\n" + b"\n".join(
        b"gr_palette_std[%d]=%s;" % (i,n) for i,n in enumerate(values)) + b"\n}"
    screen = body("GrScrn.HC", b"U0 GrUpdateTaskODEs(", b"U0 GrFixZoomScale(")
    screen = strip_try(screen, b"  try\n    ODEsUpdate(", b"  sys_task_being_scrn_updated=NULL;")
    screen = strip_try(screen, b"  try {\n    if (!Bt(", b"  sys_task_being_scrn_updated=NULL;")
    screen = strip_try(screen, b"  try {\n    winmgr.ode_time", b"  winmgr.last_ode_time")
    screen = screen.replace(b"  CD3I64 saved_scroll;", b"  CD3I64 *saved_scroll=MAlloc(sizeof(CD3I64));")
    screen = screen.replace(b"task,&saved_scroll",b"task,saved_scroll").replace(
        b"WinScrollRestore(task,saved_scroll);",b"WinScrollRestore(task,saved_scroll);")
    screen = screen.replace(b"  sys_task_being_scrn_updated=NULL;\n}\n\nU0 GrUpdateTasks",
                            b"  Free(saved_scroll);\n  sys_task_being_scrn_updated=NULL;\n}\n\nU0 GrUpdateTasks")
    jobs = body("Job.HC",b"#define JOB_DONE",b"I64 PopUp(")
    jobs = jobs.replace(b"      try\n\t      tmpc->res=(*tmpc->addr)(tmpc->fun_arg);\n      catch\n\tFs->catch_except=TRUE;",
                        b"      tmpc->res=(*tmpc->addr)(tmpc->fun_arg);")
    jobs = jobs.replace(b"      try\n\t      tmpc->res=ExePrint(\"%s\",tmpc->aux_str);\n      catch\n\tFs->catch_except=TRUE;",
                        b"      tmpc->res=JvmGraphicsExecute(tmpc->aux_str);")
    if jobs.count(b"try") or b"JvmGraphicsExecute" not in jobs:
        raise ValueError("Original job exception boundaries changed")
    pointer = body("WinMgr.HC",b"I64 WinQueIPMsgs(",b"U0 WinCalcIdles(")
    # Give the function-local static its own bounded cell in the live JVM image.
    pointer = pointer.replace(b"  static CD3I64 single_ms={0,0,0};\n",b"").replace(b"single_ms",b"jvm_single_ms")
    wm_sleep = body("WinMgr.HC",b"I64 WinMgrSleep(",b"CDoc *WinCursorPosSet(")
    # Idle media contributes no output. Reject active media instead of skipping it.
    a = wm_sleep.index(b"    if (scrncast.record")
    b = wm_sleep.index(b"    winmgr.updates++;",a)
    wm_sleep = wm_sleep[:a]+(
        b"    if (scrncast.record || scrncast.dc || music.cur_song || music.cur_song_task) JvmUnsupportedMedia();\n"
    )+wm_sleep[b:]
    wm_sleep=wm_sleep.replace(b"  CheckForKBData;",b"  JvmDesktopPoll;\n  CheckForKBData;")
    # Render the differential sample as HolyC before the original frame call.
    wm_sleep=wm_sleep.replace(b"    timeout_val=WinMgrRenderFrame;",
                              b"    if (JvmGraphicsSample) GraphicsWriteSample;\n    timeout_val=WinMgrRenderFrame;")
    wm_task=body("WinMgr.HC",b"U0 WinMgrTaskLoop(",b"U0 WinMgrTask(")
    # Managed errors leave the worker and are never masked as a guest Beep.
    wm_task=wm_task.replace(b"    try {\n",b"    {\n",1)
    wm_task=wm_task.replace(
        b"    } catch {\n      Beep;\n      Fs->catch_except=TRUE;\n      task=Fs;\n    }\n",b"    }\n",1)
    wm_task=wm_task.replace(b"      if (0) //TODO TRUE?\n\tTaskKillDying;\n",b"")
    if b"try {" in wm_task or b"} catch" in wm_task: raise ValueError("Unexpected WinMgrTask catch")
    menu = body("Menu.HC",b"U0 DrawMenu(")
    menu = re.sub(rb'GrPrint\(([^;\n]+),"%s",([^;\n]+)\);',rb'GrPutS(\1,\2);',menu)
    if b"GrPrint" in menu:
        raise ValueError("Unexpected menu format")
    names = body("Keyboard.HC",b"U8 *Char2KeyName(",b"U0 KbdBuildSC(")
    names = names.replace(b"U8 buf[STR_LEN]",b"U8 *buf=CAlloc(STR_LEN)")
    names = re.sub(rb'CatPrint\(buf,("[^"]+")\);',rb'StrCpy(buf+StrLen(buf),\1);',names)
    names = names.replace(b"return StrNew(buf);",b"return buf;")
    if b"CatPrint" in names or b"buf[STR_LEN]" in names:
        raise ValueError("Unexpected key name buffer or format")
    rect = body("GrBitMap.HC",b"public I64 GrRect(",b"I64 GrRayLenMinus(")
    rect = rect.replace(b"  CTask *win_task;",b"  CTask *win_task;\n  U16 swap_color;")
    rect = rect.replace(b"SwapU16(&color.c0,&color.c1);",
                        b"{swap_color=color.c0; color.c0=color.c1; color.c1=swap_color;}")
    bitmap = body("StrA.HC",b"  char_bmp_printable[16]=",b"},")
    bitmap_values=re.findall(rb"0x[0-9A-Fa-f]+|\b0\b",bitmap)
    if len(bitmap_values)!=16:
        raise ValueError("Unexpected native printable character table")
    bitmap_init = b"U0 GraphicsPrintableInit() {\n"+b"\n".join(
        b"char_bmp_printable[%d]=%s;" % (i,n) for i,n in enumerate(bitmap_values))+b"\n}"
    code.write_bytes(b"\n".join([
        DECLS,graphics,pal_init,bitmap_init,names,menu,rect,
        body("Menu.HC",b"U0 MenuDelSub(",b"I64 MenuEntryWidth("),source_menu(binary,root,env),
        body("GrBitMap.HC",b"public I64 GrPutChar(",b"I64 GrVPutS("),
        body("GrAsm.HC",b"Bool IsPixCovered0(",b"U0 GrRopEquU8NoClipping("),
        body("KMathB.HC",b"U64 CeilU64(",b"\n}")+b"\n}\n",
        # TaskInit and the thread-local Fs/Gs binding precede this entry, just
        # as for Spawn. Publish the stock AP identity, then let the same HolyC
        # JobsHndlr/JobRunOne consume the queue and park between notifications.
        b"U0 SCRoutine(I64 unused) {"+
        body("FULL_PACKAGE.HC",b"  Fs->task_signature=TASK_SIGNATURE_VAL;",b"  CoreAPSethTask;")+
        b"while (TRUE) { JobsHndlr(0); JvmAPWait; }}",
        body("FULL_PACKAGE.HC",b"U0 InitCPUs(",b"\nInitCPUs;"),
        (ROOT/"Src/CQue.HC").read_bytes(),
        body("Job.HC",b"U0 JobDel(",b"U0 JobQueDel("),
        body("Job.HC",b"U0 TaskRstAwaitingMsg(",b"CJob *TaskExe("),
        body("Job.HC",b"CJob *TaskMsg(",b"Bool JobResScan("),jobs,
        body("Message.HC",b"I64 ScanMsg(",b"I64 FlushMsgs("),
        body("KTask.HC",b"Bool Suspend(",b"\n}")+b"\n}\n",

        b"U0 ODEsUpdate(CTask *task) {"
        b"if(task->next_ode==&task->next_ode) task->last_ode_time=0;"
        b"else if(!Bt(&task->win_inhibit,WIf_SELF_ODE)) JvmUnsupportedOde(task);"
        b"}",
        b"extern F64 JvmGraphicsSeconds(); extern U0 GraphicsFixtureSetup();",
        b"U0 GraphicsInitManager(CTask *root) {"
        b"winmgr.fps=WINMGR_FPS;winmgr.ideal_refresh_tS=winmgr.last_refresh_tS=JvmGraphicsSeconds;"
        b"winmgr.t=CAlloc(sizeof(CWinMgrTimingGlbls));"
        b"winmgr.t->last_calc_idle_time=winmgr.last_refresh_tS;ode_alloced_factor=0.75;"
        b"GraphicsFixtureSetup;}",
        b"U0 GraphicsOpen() { DrawWindowNew; }",

        body("GrInitA.HC",b"U0 GrInit1(",b"\nGrInit1;"),
        body("GrInitB.HC",b"U0 GrSetUpTables(",b"\nGrInit2;"),
        body("GrPalette.HC",b"public U0 GrPaletteColorSet(",b"public CBGR48 gr_palette_std"),
        body("GrPalette.HC",b"public U0 GrPaletteSet("),
        body("GrDC.HC",b"#define\tGR_SCALE",b"#help_index \"Graphics/Device Contexts\""),
        body("GrDC.HC",b"public U0 DCFill(",b"public I64 DCSize("),
        body("GrAsm.HC",b"U0 GrRopEquU8NoClipping("),
        body("GrBitMap.HC",b"public Bool GrPlot0(",b"public I64 GrPeek0("),
        body("GrTextBase.HC",b"Bool TextChar(",b"Bool TextLenAttrStr("),
        body("GrTextBase.HC",b"public U0 TextBorder("),
        body("CtrlsA.HC",b"U0 DrawCtrls(",b"U0 DrawWinScroll("),
        body("Display.HC",b"U0 WinDerivedValsUpdate(",b"Bool WinInside("),
        body("Display.HC",b"Bool WinInside(",b"\n}")+b"\n}\n",
        body("Win.HC",b"public U0 WinScrollNull(",b"U0 DrawMs("),
        body("Win.HC",b"public Bool WinHorz(",b"public U0 WinTileHorz("),
        pointer,wm_sleep,wm_task,
        body("WinMgr.HC",b"CDoc *WinCursorPosSet(",b"U0 WinMgrStart("),
        body("Win.HC",b"I64 WinOnTopWindows(",b"public Bool WinHorz("),
        body("Sched.HC",b"U0 TaskQueIns(",b"U0 TaskQueInsChild("),
        body("DocDblBuf.HC",b"public CDoc *DocPut(",b"public CDoc *DocDblBufStart("),
        body("DocNew.HC",b"public Bool DocLock(",b"Bool IsEditableText("),
        body("Menu.HC",b"CTask *MenuTask(",b"CMenuEntry *sys_cur_submenu_entry=NULL;"),
        body("Menu.HC",b"I64 MenuEntryWidth(",b"public CMenu *MenuPush(").replace(b"MaxI64(",b"JvmGraphicsMax("),
        body("WinMgr.HC",b"U0 WinCalcIdles(",b"I64 WinMgrSleep("),
        body("Win.HC",b"U0 WinMsUpdate(",b"I64 WinOnTopWindows("),
        body("Keyboard.HC",b"I64 KbdMsgsQue(",b"I64 KbdMsEvtTime("),
        body("KDataTypes.HC",b"U0 FifoI64Flush(",b"I64 FifoI64Cnt("),
        body("CtrlsA.HC",b"Bool CtrlInsideRect(",b"U0 DrawCtrls("),
        body("KMisc.HC",b"U0 SleepUntil(",b"U0 Sleep("),
        body("WinMgr.HC",b"U0 WinMgrStart(",b"U0 WinMgrTaskLoop("),
        body("KMisc.HC",b"F64 tS(",b"Bool Blink("),
        body("KTask.HC",b"U0 TaskDerivedValsUpdate(",b"I64 ExeCmdLine("),
        body("KMisc.HC",b"Bool Blink(",b"U0 SleepUntil("),
        body("KMisc.HC",b"Bool LBEqu(",b"U16 EndianU16("),
        body("KExcept.HC",b"Bool BreakLock(",b"\n//BreakUnlock"),
        body("KMath.HC",b"I64 ClampI64(",b"#ifdef BOOTSTRAP"),
        body("KMath.HC",b"I64 SqrI64(",b"public U0 R2P("),
        body("KMathB.HC",b"F64 Clamp(",b"U64 ClampU64("),
        body("KMathB.HC",b"F64 Max(",b"/*F64 Pow10I64("),
        body("KMathB.HC",b"I64 AbsI64(",b"\n}").split(b"\n}",1)[0]+b"\n}",
        body("KMathB.HC",b"#define LIN_CONGRUE_A",b"I32 RandI32("),
        body("KHashA.HC",b"I64 HashStr(",b"CHash **HashBucketFind("),
        body("KHashA.HC",b"U0 HashAdd(",b"extern U0 HashDel("),
        body("KHashB.HC",b"CHashTable *HashTableNew(",b"\nU0 HashDel("),
        body("KHashB.HC",b"I64 HashLstAdd(",b"I64 FramePtr("),
        body("KTask.HC",b"Bool TaskValidate(",b"\nI64 TaskInit(").split(b"\n}\n",1)[0]+b"\n}\n",
        screen, body("GrScrn.HC",b"U0 GrFixZoomScale(",b"U8 term_colors["),
        body("GrScrn.HC",b"Bool GrUpdateScrn("), checks,
        (BOOT / "GraphicsMenuChecks.HC").read_bytes(),
    ]))
    methods = [
        "TaskMsg","TaskRstAwaitingMsg","JobDel","Suspend","JobRunOne","JobsHndlr",
        "ScanMsg","GraphicsJobsCheck","QueIns","QueRem","InitCPUs","SCRoutine","QueInit","GraphicsOpen","GraphicsInitManager","GraphicsFixtureSetup",
        "GraphicsLoadPalette","GrInit1","GrInit2","GrSetUpTables","WinZBufFill","WinZBufUpdate",
        "GrPaletteColorSet","GrPaletteColorGet","GrPaletteSet","PaletteSetStd",
        "Mat4x4MulXYZ","DCTransform","Mat4x4IdentEqu","Mat4x4NormSqr65536","DCLighting",
        "DCFill","DCRst","DCAlias","DCNew","DCDel","GrRopEquU8NoClipping","GrPlot0",
        "TextChar","TextLenStr","TextBorder","TextRect","DrawCtrls","WinDerivedValsUpdate",
        "WinScrollNull","WinScrollRestore","WinHorz","WinVert","WinMgrRenderFrame","WinMgrStart",
        "WinMgrSleep","WinCalcIdles","WinQueIPMsgs","WinMsUpdate","WinRefocus","WinMgrTaskLoop",
        "WinInside","WinCursorPosSet","WinKeyNavMenu","WinOnTopWindows","WinToTop",
        "TaskQueIns","TaskQueRem","DocPut","DocDisplay","DocLock","DocUnlock","LBEqu","MenuTask","MenuEntryWidth",
        "GraphicsPrintableInit","Char2KeyName","ScanCode2KeyName","DrawMenu","GrRect","GrPutChar","GrPutS",
        "IsPixCovered0","CeilU64","GraphicsMenuOverlay","GraphicsMenuLoad","MenuDel","MenuDelSub","GraphicsMenuFixture",
        "KbdMsgsQue","FifoI64Flush","CtrlInsideRect","CtrlInside","SleepUntil","GrScaleZoom","tS","TaskDerivedValsUpdate","Blink","BreakLock","ClampI64","Clamp",
        "Max","SqrI64","DistSqrI64","AbsI64","RandU16","HashStr","HashMix","HashIdx","HashFind",
        "HashSingleTableFind","HashAdd","HashTableNew","HashLstAdd","HashDefineLstAdd","TaskValidate",
        "ODEsUpdate","GrUpdateTaskODEs","GrUpdateTaskWin","GrUpdateTasks","GrFixZoomScale","GrZoomInScrn",
        "GrUpdateTextBG","GrUpdateTextFG","DCBlotColor8","GrUpdateScrn",
        "GraphicsBytes","GraphicsInspect","GraphicsWriteSample","GraphicsSpawnedSetup","GraphicsSpawnedCleanup","GraphicsInitOldMouse","GraphicsDrainJobs",
    ]
    imports = {
        "CAlloc":f"{HEAP}.calloc:(JJ)J","MAlloc":f"{HEAP}.malloc:(JJ)J",
        "Free":f"{HOST}.free:(J)V","MemSet":f"{HOST}.memSet:(JJJ)J",
        "MemSetU16":f"{HOST}.memSetU16:(JJJ)J","MemSetU32":f"{HOST}.memSetU32:(JJJ)J",
        "MemCpy":f"{HOST}.memCpy:(JJJ)J","StrCmp":f"{HOST}.strCmp:(JJ)J",
        "StrNew":"aiwnios/runtime/GuestStrings.strNew:(JJ)J",
        "DefineLstLoad":f"{HOST}.defineList:(JJ)J","BreakUnlock":f"{TASK}.breakUnlock:(J)J",
        "Spawn":"aiwnios/runtime/HcrtDynamicSpawn.spawn:(JJJJJJJ)J",
        "Yield":"aiwnios/runtime/GuestScheduler.yieldTask:()V",
        "Exit":f"{HOST}.unsupportedExit:()V",
        "JvmGraphicsExecute":f"{HOST}.unsupportedCommand:(J)J",
        "JvmGraphicsSpin":f"{HOST}.pause:()V","JvmGraphicsSeconds":f"{HOST}.seconds:()D",
        "DrawWindowNew":f"{DISPLAY}.drawWindowNew:()V","__GetTicks":"aiwnios/runtime/GuestHostIO.ticksMillis:()J",
        "CheckForKBData":"aiwnios/runtime/HcrtKeyboard.checkForKbData:()V",
        "ScanCode2Char":"aiwnios/runtime/HcrtKeyboard.decode:(J)J",
        "FifoI64Rem":"aiwnios/runtime/HcrtKeyboard.fifoRemove:(JJ)J@2",
        "MsUpdate":"aiwnios/runtime/HcrtMouse.applyPosition:(JJJJJ)V",
        "JvmUnsupportedMedia":f"{HOST}.unsupportedMedia:()V","JvmDesktopPoll":f"{HOST}.desktopPoll:()V",
        "JvmGraphicsSample":f"{HOST}.sampleEnabled:()J","JvmGraphicsInput":f"{HOST}.focusInput:(JJJ)V",
        "Char2ScanCode":"aiwnios/runtime/HcrtKeyboard.encode:(JJ)J","StrCpy":f"{HOST}.strCpy:(JJ)J",
        "JvmGraphicsMax":"java/lang/Math.max:(JJ)J","StrLen":f"{HOST}.strLen:(J)J","DocRecalc":f"{HOST}.recalcDocument:(JJ)J",
        "Kill":f"{HOST}.unsupportedKill:(JJJ)J",
        "__GetTicksHP":"aiwnios/runtime/GuestHostIO.ticksMicros:()J",
        "JvmGraphicsCPUs":"aiwnios/runtime/GuestScheduler.cpuCount:()J",
        "JvmAPWait":f"{HOST}.waitForWork:()V",
        "SpawnCore":f"{HOST}.spawnCore:(JJJ)V","throw":f"{HOST}.fail:(JJ)V",
        "IsCmdLineMode2":f"{HOST}.isCmdLineMode2:()J",
        "TermSize":f"{HOST}.termSize:(JJ)V@3","GrUpdateTextModeText":f"{HOST}.textMode:()V",
        "GrSetTextBaseSize":f"{HOST}.setTerminalSize:(JJ)V",
        "GrScreenSaverUpdate":"HcrtScreenSaver.GrScreenSaverUpdate:()J",
        "ScreenUpdateInProgress":f"{DISPLAY}.screenUpdateInProgress:()J",
        "UpdateScreen":f"{DISPLAY}.updateScreen:(JJJJ)V","__GrPaletteColorSet":f"{DISPLAY}.paletteColorSet:(JJ)V",
        "IsValidPtr":f"{HOST}.isValidPtr:(J)J","LowPass1":f"{HOST}.lowPass:(DDDD)D",
        "JvmUnsupportedOde":f"{HOST}.unsupportedOde:(J)V","DocUpdateTaskDocs":f"{HOST}.drawDocument:(J)V",
    }
    data = {n:f"{HOST}.{m}:()J" for n,m in DATA.items()}
    data.update(char_bmp_printable=f"{HOST}.printable:()J",sys_semas="aiwnios/runtime/HcrtKernel.semas:()J",
                scrncast="aiwnios/runtime/HcrtKernel.screencast:()J",
                ms="aiwnios/runtime/HcrtMouse.mouse:()J",ms_last="aiwnios/runtime/HcrtMouse.last:()J",
                ms_hard="aiwnios/runtime/HcrtMouse.hardware:()J",
                kbd="aiwnios/runtime/HcrtKeyboard.keyboard:()J",
                fp_update_ctrls="aiwnios/runtime/HcrtKernel.ctrls:()J",
                cnts=f"{HOST}.counts:()J",sys_focus_task=f"{HOST}.focus:()J",
                text=f"{TASK}.text:()J",adam_task=f"{HOST}.adamField:()J",
                target_fps=f"{HOST}.targetFps:()J",cpu_structs=f"{HOST}.cpu:()J")
    callbacks = {n:f"{HOST}.{n}:()J" for n in CODE}
    opts = [word for flag, imports in (("--import",imports),("--data-import",data),("--code-address",callbacks))
            for n,m in imports.items() for word in (flag,f"{n}={m}")]
    subprocess.run([sys.executable, ROOT/"ports/jvm/tools/holyc-to-jvm.py", "--unsafe","--module",
                    "--managed-indirect","DrawCtrls,GrUpdateTaskWin,GrUpdateScrn,TaskDerivedValsUpdate,JobRunOne,CtrlInside,WinMgrTaskLoop",*opts,
                    binary,root,code,",".join(methods),out/"HcrtCompiledGraphics.class"],
                   env=env,check=True,timeout=60)
    # Build these from the same kernel and state as JobRunOne.  Graphics
    # already fills a whole class, so the producer is a second module.
    queue = out/"QueueKernel.HC"
    queue.write_bytes(DECLS + body("Job.HC",b"CJob *JobQue(",b"CTask *SpawnQue(")
                      + body("Job.HC",b"Bool JobResScan(",b"U0 TaskWait("))
    bindings = {key:imports[key] for key in ("StrNew", "Yield", "throw", "BreakUnlock", "JvmGraphicsSpin", "JvmGraphicsCPUs")}
    bindings.update(CAlloc="aiwnios/runtime/PromptHost.allocateJob:(JJ)J",
                    MPAwake=f"{HOST}.awake:(J)V", QueInit="HcrtCompiledGraphics.QueInit:(J)V",
                    QueRem="HcrtCompiledGraphics.QueRem:(J)V", QueIns="HcrtCompiledGraphics.QueIns:(JJ)V",
                    JobDel="HcrtCompiledGraphics.JobDel:(J)V", BreakLock="HcrtCompiledGraphics.BreakLock:(J)J")
    queue_opts = [word for flag, pairs in (("--import",bindings),
                  ("--data-import",{key:data[key] for key in ("cpu_structs","adam_task")}))
                  for n,m in pairs.items() for word in (flag,f"{n}={m}")]
    subprocess.run([sys.executable, ROOT/"ports/jvm/tools/holyc-to-jvm.py", "--unsafe","--module",*queue_opts,
                    binary,root,queue,"JobQue,JobResScan",out/"HcrtCompiledJobs.class"],
                   env=env,check=True,timeout=60)
    # The scanner writes one I64 synchronously. Declare that sole borrowed
    # argument to AIR so JobResGet's local never escapes its private frame.
    wait = out/"QueueWait.HC"
    wait.write_bytes(DECLS + body("Job.HC",b"I64 JobResGet(",b"U0 TaskWait("))
    subprocess.run([sys.executable, ROOT/"ports/jvm/tools/holyc-to-jvm.py", "--unsafe","--module",
                    "--import","JobResScan=HcrtCompiledJobs.JobResScan:(JJ)J@2",
                    "--import",f"Yield={imports['Yield']}",
                    binary,root,wait,"JobResGet",out/"HcrtCompiledJobWait.class"],
                   env=env,check=True,timeout=60)
    # Keep the optional saver in its own class, sharing the live HolyC
    # graphics state. The task import is the existing JVM scheduler boundary.
    saver = out / "ScreenSaverKernel.HC"
    saver.write_bytes(b"extern CGrGlbls gr;\n" +
                      body("Keyboard.HC", b"I64 KbdMsEvtTime(", b"I64 kb_mtx=") +
                      (ROOT / "Src/GrScreenSaver.HC").read_bytes())
    projection = {
        "DCNew": "HcrtCompiledGraphics.DCNew:(JJJJ)J",
        "DCFill": "HcrtCompiledGraphics.DCFill:(JJ)V",
        "GrPutS": "HcrtCompiledGraphics.GrPutS:(JJJJ)J",
        "GrPaletteGet": "HcrtGameSettings.GrPaletteGet:(J)V",
        "GrPaletteSet": "HcrtCompiledGraphics.GrPaletteSet:(J)V",
        "PaletteSetStd": "HcrtCompiledGraphics.PaletteSetStd:()V",
        "TaskValidate": "HcrtCompiledGraphics.TaskValidate:(J)J",
        "RandU16": "HcrtCompiledGraphics.RandU16:()J",
        "Kill": f"{HOST}.settingsKill:(JJJ)J",
    }
    opts = [word for flag, pairs in (("--import", projection), ("--data-import", {
            name: data[name] for name in ("gr", "kbd", "ms_hard", "cnts", "target_fps", "adam_task")
        })) for name, target in pairs.items() for word in (flag, f"{name}={target}")]
    subprocess.run([sys.executable, ROOT/"ports/jvm/tools/holyc-to-jvm.py", "--unsafe", "--module",
                    "--managed-indirect", "GrScreenSaverUpdate", *opts, binary, root, saver,
                    "KbdMsEvtTime,SetScreenSaverTimeout,GrScreenSaverDefault,GrScreenSaverUpdate",
                    out/"HcrtScreenSaver.class"], env=env, check=True, timeout=60)
    from .circle_start import prepare as prepare_circle
    prepare_circle(binary,root,out,env)
    from .matrix_start import prepare as prepare_matrix
    prepare_matrix(binary,root,out,env)
    from .raster3d_start import prepare as prepare_raster
    prepare_raster(binary,root,out,env)
    from .drawing_start import prepare as prepare_drawing
    prepare_drawing(binary,root,out,env)
    from .mesh_start import prepare as prepare_mesh
    prepare_mesh(binary,root,out,env)
    from .sprite_start import prepare as prepare_sprite
    prepare_sprite(binary,root,out,env)
    from .settings_start import prepare as prepare_settings
    prepare_settings(binary,root,out,env)
    from .game_input_start import prepare as prepare_game_input
    prepare_game_input(binary,root,out,env)


def reference(binary, root, env):
    import hashlib
    from .sprite_start import sprite_fixtures
    for name,payload in sprite_fixtures().items():
        (root / name).write_bytes(payload)
    script = root / "GraphicsOracle.HC"
    script.write_bytes(body("Job.HC",b"CJob *TaskMsg(",b"Bool JobResScan(")+body("WinMgr.HC",b"U0 WinMgrStart(",b"U0 WinMgrTaskLoop(")+
        body("WinMgr.HC",b"I64 WinMgrRenderFrame(",b"I64 WinMgrSleep(")+
        (BOOT / "GraphicsKernelChecks.HC").read_bytes().replace(
            b"    JvmGraphicsInput(code,words[0],words[1]);\n",b"") +
        (BOOT / "CircleRaster.HC").read_bytes() +
        (BOOT / "GameRandomCheck.HC").read_bytes() +
        (BOOT / "GameMathCheck.HC").read_bytes() +
        (BOOT / "GameSettingsCheck.HC").read_bytes() +
        (BOOT / "Raster3DCheck.HC").read_bytes() +
        (BOOT / "MeshRasterCheck.HC").read_bytes() +
        (NATIVE / "DeviceCheck.HC").read_bytes() + b'''
InitCPUs;
GrInit1;
GrInit2;
GrSetUpTables;
GraphicsFixtureSetup;
DrawWindowNew;
PaletteSetStd;
GraphicsWriteSample;
WinMgrRenderFrame;
FileWrite("GraphicsFrameA.bin",gr.scrn_image->body,640*480);
KBCb('f',Char2ScanCode('f')|SCF_ALT|SCF_CTRL);
CheckForKBData;
GraphicsWriteSample;
WinMgrRenderFrame;
FileWrite("GraphicsFrameB.bin",gr.scrn_image->body,640*480);
I64 i;
"boot-graphics-jobs %d\\n", GraphicsJobsCheck;
CDC *circle_frame=DCNew(64,64,Fs);
DCFill(circle_frame,BLACK);
CircleRaster(circle_frame);
FileWrite("GraphicsCircle.bin",circle_frame->body,64*64);
DCDel(circle_frame);
CDC *raster_frame=DCNew(64,64,Fs);
raster_frame->transform=&RasterTransform;
DCDepthBufAlloc(raster_frame);
"boot-graphics-raster3d %d\\n",Raster3DCheck(raster_frame);
FileWrite("GraphicsRaster3D.bin",raster_frame->body,64*64);
FileWrite("GraphicsRasterDepth.bin",raster_frame->depth_buf,4*64*64);
DCDel(raster_frame);
CDC *mesh_frame=DCNew(64,64,Fs);
DCDepthBufAlloc(mesh_frame);
"boot-graphics-mesh %d\\n",MeshRasterCheck(mesh_frame);
FileWrite("GraphicsMesh.bin",mesh_frame->body,64*64);
FileWrite("GraphicsMeshDepth.bin",mesh_frame->depth_buf,4*64*64);
DCDel(mesh_frame);
"boot-graphics-device %d\\n",DeviceCheck;
CDC *sprite_frame=DCNew(64,64,Fs);
U8 *claw7=FileRead("talons-bitmap-7.bin"),*claw8=FileRead("talons-bitmap-8.bin");
DCFill(sprite_frame,BLACK);
DCSymmetrySet(sprite_frame,29,0,29,1);
sprite_frame->flags|=DCF_SYMMETRY;
Sprite3B(sprite_frame,16,34,0,claw7);
Sprite3B(sprite_frame,31,9,0,claw8);
U8 *curves=FileRead("sprite-curves.bin");
Sprite3B(sprite_frame,0,0,0,curves);
Free(curves);
FileWrite("GraphicsSprite.bin",sprite_frame->body,64*64);
Free(claw7);Free(claw8);DCDel(sprite_frame);
"boot-graphics-settings %d\\n",GameSettingsCheck;
"boot-graphics-random %d %d %d\\n",GameRandomCheck(1),GameRandomCheck(-37),GameRandomCheck(0x123456789abcdef0);
"boot-graphics-math %016X %016X %016X %016X\\n",GameMathCheck(0),GameMathCheck(1),GameMathCheck(2),GameMathCheck(3);
I64 matrix[16],mx=0x500000000,my=0x400000000,mz=-0x300000000;
Mat4x4IdentEqu(matrix);
Mat4x4RotX(matrix,pi/2); Mat4x4RotY(matrix,pi/4); Mat4x4RotZ(matrix,-pi/2);
Mat4x4MulXYZ(matrix,&mx,&my,&mz);
"boot-graphics-matrix %d %d %d %d %d %d\\n",matrix[0],matrix[5],matrix[10],mx,my,mz;

for(i=0;i<9;i++) "boot-graphics %d %d\\n", i, GraphicsInspect(i);
KBCb('f',Char2ScanCode('f')|SCF_ALT|SCF_CTRL);
CheckForKBData;
extern CMenuEntry *sys_cur_submenu_entry;
Fs->cur_menu=MenuFile("::/Doc/EdPullDown.DD");
sys_focus_task=Fs;
CDC *menu_frame=DCNew(GR_WIDTH,GR_HEIGHT,Fs);
DCFill(menu_frame,BLUE);
ms.pos.x=1; ms.pos.y=FONT_HEIGHT+1;
DrawMenu(menu_frame);
if (sys_cur_submenu_entry && sys_cur_submenu_entry->arg1==CH_CTRLS) {
  "guest-menu-selection 1\\n";
  FileWrite("GraphicsMenuFrame.bin",menu_frame->body,640*480);
}
ExitAiwnios(0);
''')
    run = subprocess.run([binary,"-F","-dc",script.name],cwd=root,env=env,
                         capture_output=True,text=True,check=True,timeout=60)
    jobs = re.findall(r"^boot-graphics-jobs [^\r\n]+$",run.stdout,re.M)
    if jobs != ["boot-graphics-jobs 5"]:
        raise ValueError(f"Native TaskMsg did not restore its lock and deliver both events: {jobs!r}")
    values = re.findall(r"^boot-graphics [^\r\n]+$",run.stdout,re.M)
    if len(values) != 9:
        raise ValueError(f"Native reference did not execute real graphics startup:\n{run.stdout[-2000:]}")
    frames = [(root / f"GraphicsFrame{s}.bin").read_bytes() for s in ("A","B")]
    if any(len(frame) != 640*480 for frame in frames) or frames[0] == frames[1]:
        raise ValueError("Native oracle did not render two distinct 640×480 images")
    if "guest-menu-selection 1" not in run.stdout.splitlines():
        raise ValueError(f"Native pulldown menu failed to select the original Save command: {run.stdout[-2000:]}")
    menu=(root / "GraphicsMenuFrame.bin").read_bytes()
    if len(menu)!=640*480 or not {1,14}.issubset(set(menu)):
        raise ValueError("Native oracle did not draw the full active pulldown")
    circle=(root / "GraphicsCircle.bin").read_bytes()
    if len(circle)!=64*64 or not {0,4,14}.issubset(set(circle)):
        raise ValueError("Native circle did not draw both colored arcs")
    random = re.findall(r"^boot-graphics-random -?\d+ -?\d+ -?\d+$",run.stdout,re.M)
    if len(random)!=1 or len(set(random[0].split()[1:]))!=3:
        raise ValueError(f"Native task RNG did not produce three seeded results: {random!r}")
    math = re.findall(r"^boot-graphics-math (?:[0-9A-F]{16} ){3}[0-9A-F]{16}$",run.stdout,re.M)
    if len(math)!=1: raise ValueError("Native HolyC math returned no binary64 checks")
    matrix = re.findall(r"^boot-graphics-matrix (?:-?\d+ ){5}-?\d+$",run.stdout,re.M)
    if len(matrix)!=1: raise ValueError("Native HolyC matrix oracle did not run")
    settings = re.findall(r"^boot-graphics-settings \d+$",run.stdout,re.M)
    if settings!=["boot-graphics-settings 31"]:
        raise ValueError(f"Native nested HolyC settings did not restore all fields: {settings!r}")
    raster = (root / "GraphicsRaster3D.bin").read_bytes()
    depth = (root / "GraphicsRasterDepth.bin").read_bytes()
    raster_result = re.findall(r"^boot-graphics-raster3d (\d+)$",run.stdout,re.M)
    if len(raster)!=4096 or len(depth)!=16384 or len(set(raster))<6 or len(raster_result)!=1:
        raise ValueError(f"Native raster/transform/depth checks did not render: {raster_result!r}")
    mesh = (root / "GraphicsMesh.bin").read_bytes()
    mesh_depth = (root / "GraphicsMeshDepth.bin").read_bytes()
    mesh_result = re.findall(r"^boot-graphics-mesh (\d+)$",run.stdout,re.M)
    if len(mesh)!=4096 or len(mesh_depth)!=16384 or len(set(mesh))<3 or len(mesh_result)!=1:
        raise ValueError(f"Native mesh fixture did not draw: {mesh_result!r}")
    mesh_proof=f"boot-graphics-mesh {mesh_result[0]} {hashlib.sha256(mesh+mesh_depth).hexdigest()}"
    if "boot-graphics-device 9" not in run.stdout.splitlines():
        raise ValueError("Native device allocator did not preserve aliases and depth")
    sprite = (root / "GraphicsSprite.bin").read_bytes()
    if len(sprite)!=4096 or len(set(sprite))<2:
        raise ValueError("Native fixture did not render the stock Talons bitmap sprites")
    if not {10,13}.issubset(sprite):
        raise ValueError("Native fixture did not render the circle and ellipse sprites")
    sprite_proof=f"boot-graphics-sprite {hashlib.sha256(sprite).hexdigest()}"
    raster_proof=f"boot-graphics-raster3d {raster_result[0]} {hashlib.sha256(raster+depth).hexdigest()}"
    return [f"boot-graphics-frame {i} {hashlib.sha256(frame).hexdigest()}"
            for i,frame in enumerate(frames)] + values + jobs + random + math + matrix + [raster_proof, mesh_proof, "boot-graphics-device 9", sprite_proof, f"boot-graphics-circle {hashlib.sha256(circle).hexdigest()}"] + settings + [
                            f"boot-graphics-menu {hashlib.sha256(menu).hexdigest()}"]
