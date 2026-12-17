"""Emit original KMain and its live core dependencies, without native runtime code."""
import re
import subprocess
import sys
from . import BOOT, ROOT
from .taskinit import body

HOST="aiwnios/runtime/HcrtKernel"
COMPILER="aiwnios/runtime/HcrtCompilerStartup"
TASK="aiwnios/runtime/HcrtTaskRuntime"
DISK="aiwnios/runtime/HcrtDisk"

KEY_CALLBACKS={
    "KDInputFilterPutKey":2,"KDInputFilterPutS":1,"KDRawPutKey":2,"KDRawPutS":1,
    **{f"CtrlAlt{k}":1 for k in "CDFMNTVX"},
}

DECLS=b"""
extern I64 sys_semas[SEMA_SEMAS_NUM];
extern U64 SYS_CTRL_ALT_FLAGS;
extern U64 sys_font_std[256],sys_font_cyrillic[256];
"""

CORE_GLOBALS=[
    ("sys_semas","semas"),("sys_macro_head","macros"),("rev_bits_table","revBits"),
    ("set_bits_table","setBits"),("pow10_I64","pow10Table"),("scrncast","screencast"),
    ("dev","dev"),("dbg","debug"),("keydev","keydev"),("sys_progresses","progress"),
    ("sys_focus_task","focus"),("fp_update_ctrls","ctrls"),
]


def owner_queries(names):
    """Describe the very same --data-import slots used by KMain.
    The compiler resolves sizeof and &; no process pointer survives packaging.
    """
    for method,expr in (("KernelSize","sizeof({})"),("KernelCell","(&{})(I64)"),
                        ("KernelName",'"{}"(I64)')):
        cases="".join(f"case {i}: return {expr.format(n)};\n" for i,n in enumerate(names))
        yield f"I64 {method}(I64 i) {{ switch(i) {{ {cases}default: return 0; }} }}\n".encode("ascii")


def export_disk_layout(binary, root, out, env):
    subprocess.run([sys.executable, ROOT/"ports/jvm/tools/holyc-to-jvm.py", "--unsafe", "--module",
                    binary, root, BOOT/"DiskLayout.HC", "DiskLayout",
                    out/"HcrtDiskLayout.class"], env=env, check=True, timeout=60)


def prepare(binary,root,out,env):
    code=out/"KernelMain.HC"
    data={name:f"{HOST}.{method}:()J" for name,method in CORE_GLOBALS}
    data.update(text=f"{TASK}.text:()J",blkdev=f"{TASK}.blkdev:()J")
    checks=(BOOT / "KernelChecks.HC").read_bytes()
    code.write_bytes(b"\n".join([
        DECLS,body("KMain.HC",b"U0 SysGlblsInit(",b"\nKMain;"),
        body("FULL_PACKAGE.HC",b"U8 *AStrNew(",b"U8 *AMAlloc("),
        body("FULL_PACKAGE.HC",b"U8 *ACAlloc(",b"U8 *MAllocIdent("),
        body("FULL_PACKAGE.HC",b"U0 SwapI64(",b'#include "CQue.HC"'),
        (ROOT/"Src/CQue.HC").read_bytes(),
        b"extern U0 JvmStartUserTerminal();\n#define User JvmStartUserTerminal",
        body("KeyDev.HC",b"U0 KeyDevRem("),
        body("Display.HC",b"U0 WinDerivedValsUpdate(",b"Bool WinInside("),
        b"#define PAUSE JvmSpinHint;\nextern U0 JvmSpinHint();",
        body("KTask.HC",b"U0 TaskDerivedValsUpdate(",b"I64 ExeCmdLine("),
        body("KExcept.HC",b"Bool BreakLock(",b"\n//BreakUnlock"),
        body("KMisc.HC",b"F64 tS(",b"Bool Blink("),
        body("KMisc.HC",b"U0 ProgressBarsRst(",b"public U0 ZeroClass("),
        body("Win.HC",b"U0 ProgressBarsRegTf(",b"#define PROGRESS_BAR_HEIGHT"),
        body("KMisc.HC",b"Bool LBEqu(",b"U16 EndianU16("),
        body("StrA.HC",b"U64 ToUpper(",b"U8 *LstSub("),
        body("KDefine.HC",b"U0 SysDefinesLoad(",b"U8 *Color2Str("),
        body("KHashA.HC", b"I64 HashStr(", b"CHash *HashFind("),
        body("KHashA.HC", b"CHash *HashSingleTableFind(", b"CHash **HashBucketFind("),
        *owner_queries(data),checks]).replace(b'HashFind("ST_COLORS",Fs->hash_table,HTT_DEFINE_STR)',
                        b'HashSingleTableFind("ST_COLORS",Fs->hash_table,HTT_DEFINE_STR)'))
    methods=["KMain","SysGlblsInit","SysGrInit","AStrNew","ACAlloc","SwapI64","QueInit","QueIns","QueRem",
             "KeyDevRem","KeyDevAdd","CtrlAltCBSet","KeyDevInit","TaskDerivedValsUpdate","WinDerivedValsUpdate",
             "BreakLock","tS","ProgressBarsRst","ProgressBarsRegTf","LBEqu","ToUpper","SysDefinesLoad",
             "KernelSize","KernelCell","KernelName","KernelInspect","KernelCallbackExercise","KernelCurrentFont","HashStr","HashMix","HashIdx","HashSingleTableFind",*KEY_CALLBACKS]
    imports={
        "JvmSpinHint":f"{HOST}.pause:()V", "RegWrite":f"{HOST}.registryWrite:(JJ[J)J",
        "JvmStartUserTerminal":f"{HOST}.startUserTerminal:()V", "Msg":f"{HOST}.message:(JJJJ)V",
        "Now":f"{HOST}.now:()J", "Pow10":f"{HOST}.pow10:(D)D",
        "__GetTicksHP":"aiwnios/runtime/GuestHostIO.ticksMicros:()J",
        "CAlloc":"aiwnios/runtime/DataHeap.calloc:(JJ)J", "Free":f"{HOST}.free:(J)V",
        "MemSet":f"{HOST}.memSet:(JJJ)J", "StrCpy":f"{HOST}.strCpy:(JJ)J",
        "StrNew":"aiwnios/runtime/GuestStrings.strNew:(JJ)J",
        "DefineLstLoad":f"{COMPILER}.defineList:(JJ)J",
        "BreakUnlock":f"{TASK}.breakUnlock:(J)J",
        "IsRaw":f"{HOST}.isRaw:()J", "Mute":f"{HOST}.mute:(J)J", "IsMute":f"{HOST}.isMute:()J",
        "BlkDevsInitAll":f"{DISK}.blkDevsInitAll:()V", "DskChg":f"{DISK}.dskChg:(J)V",
        "HomeSet":f"{DISK}.homeSet:(J)V", "Cd":f"{DISK}.cd:(JJ)J",
        "MsInit2":"aiwnios/runtime/HcrtMouse.init2:()V",
        "MsInit":"aiwnios/runtime/HcrtMouse.init:()V",
        "KbdInit":"aiwnios/runtime/HcrtKeyboard.init:()V",
        "StrCmp":f"{HOST}.strCmp:(JJ)J",
    }
    data.update(adam_task=f"{COMPILER}.adamField:()J",sys_font_std=f"{HOST}.font:()J",
                sys_font_cyrillic=f"{HOST}.auxFont:()J",SYS_CTRL_ALT_FLAGS=f"{HOST}.breakFlags:()J")
    addresses={name:f"{HOST}.{name}:()J" for name in KEY_CALLBACKS}
    opts=[word for option,mapping in (("--import",imports),("--data-import",data),("--code-address",addresses))
          for n,v in mapping.items() for word in (option,f"{n}={v}")]
    subprocess.run([sys.executable, ROOT/"ports/jvm/tools/holyc-to-jvm.py", "--unsafe","--module",
                    "--managed-indirect","TaskDerivedValsUpdate,KernelCallbackExercise",
                    *opts,binary,root,code,",".join(methods),out/"HcrtCompiledKernel.class"],
                   env=env,check=True,timeout=60)
    export_disk_layout(binary, root, out, env)
    native=root/"KernelOracle.HC"
    native.write_bytes(DECLS+checks+b'''
KMain;
I64 i;
for(i=0;i<18;i++) "boot-kmain %d %d\\n", i, KernelInspect(i);
"boot-kmain 18 %d\\n", KernelCallbackExercise;
I64 sc=Char2ScanCode('f')|SCF_ALT|SCF_CTRL;
I64 *word=CAlloc(8);
U64 *font=text.font;
KBCb('f',sc);
CheckForKBData;
Bool skipped=text.font==text.aux_font || text.font==font;
Bool key_one=FifoI64Rem(kbd.scan_code_fifo,word) && *word==sc;
KBCb('f',sc);
CheckForKBData;
"boot-kmain 19 %d\\n",!skipped && key_one && text.font==font &&
  FifoI64Rem(kbd.scan_code_fifo,word) && *word==sc && !FifoI64Rem(kbd.scan_code_fifo,word);
ExitAiwnios(0);
''')
    run=subprocess.run([binary,"-F","-dc","KernelOracle.HC"],cwd=root,env=env,
                       capture_output=True,text=True,check=True,timeout=60)
    rows=re.findall(r"^boot-kmain [^\r\n]+$",run.stdout,re.M)
    if len(rows)!=20:
        raise ValueError(f"Native KMain oracle could not execute: {run.stdout[-1800:]}")
    return rows
