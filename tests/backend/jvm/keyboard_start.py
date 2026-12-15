"""Export the real keyboard handler and compare it with native boot offline."""
import re
import subprocess
import sys
from pathlib import Path
from taskinit_full import ROOT, body

HOST = "aiwnios/runtime/HcrtKeyboard"
TEXT = "aAz-09"
IMPORTS = {
    "MAlloc": "aiwnios/runtime/DataHeap.malloc:(JJ)J",
    "MemSet": f"{HOST}.memSet:(JJJ)J",
    "IsValidPtr": f"{HOST}.isValidPtr:(J)J",
    "__GetTicks": f"{HOST}.ticks:()J",
    "InteruptCore": f"{HOST}.requestInterrupt:(J)V",
    "__Sleep": f"{HOST}.sleepMillis:(J)V",
    "FifoI64Rem": f"{HOST}.fifoRemove:(JJ)J@2",
}
DATA = {
    "kbd": f"{HOST}.keyboard:()J", "cnts": f"{HOST}.counts:()J",
    "cpu_structs": f"{HOST}.cpu:()J", "sys_focus_task": f"{HOST}.focus:()J",
    "kb_mtx": f"{HOST}.keyLock:()J", "SYS_CTRL_ALT_FLAGS": f"{HOST}.breakFlags:()J",
    "NORMAL_KEY_SCAN_DECODE_TABLE": f"{HOST}.normal:()J",
    "SHIFT_KEY_SCAN_DECODE_TABLE": f"{HOST}.shift:()J",
    "CTRL_KEY_SCAN_DECODE_TABLE": f"{HOST}.control:()J",
    "keydev": "aiwnios/runtime/HcrtKernel.keydev:()J",
}


def prepare(binary, root, out, env):
    decls = b"""extern I64 kb_mtx;
extern U0 InteruptCore(I64);
extern U64 SYS_CTRL_ALT_FLAGS;
extern U8 NORMAL_KEY_SCAN_DECODE_TABLE[0x5a],SHIFT_KEY_SCAN_DECODE_TABLE[0x50],CTRL_KEY_SCAN_DECODE_TABLE[0x50];
"""
    checks = Path(__file__).with_name("KeyboardChecks.HC").read_bytes()
    source = out/"HcrtCompiledKeyboard.HC"
    source.write_bytes(b"\n".join([
        decls, body("Keyboard.HC", b"I64 Char2ScanCode(", b"U8 scan_code_map["),
        body("Keyboard.HC", b"U0 KbdInit(", b"I64 KbdMsgsQue("),
        body("Keyboard.HC", b"U0 KBCb(", b"SetKBCallback(&KBCb);"),
        body("Keyboard.HC", b"U0 CheckForKBData("),
        body("KMisc.HC", b"Bool LBEqu(", b"U16 EndianU16("),
        b"I64 FontKeyFlags() { return SCF_CTRL|SCF_ALT; }",
        b"Bool DispatchPop(I64 *value) { return FifoI64Rem(kbd.scan_code_fifo,value); }",
        body("KDataTypes.HC", b"CFifoI64 *FifoI64New(", b"U0 FifoI64Del("),
        body("KDataTypes.HC", b"Bool FifoI64Ins(", b"Bool FifoI64Peek(")
            .replace(b"Bool FifoI64Rem(", b"Bool GuestFifoI64Rem(",1),
        body("KTask.HC", b"Bool TaskValidate(", b"\nI64 TaskInit(").split(b"\n}\n", 1)[0]+b"\n}\n",
        checks]))
    methods = ("Char2ScanCode,ScanCode2Char,KbdInit,KBCb,FifoI64New,FifoI64Ins,"
               "GuestFifoI64Rem,TaskValidate,KbdBytes,KeyUpFlag,InputPop,KeyboardCheck,KeyboardJiffies,"
               "CheckForKBData,LBEqu,FontKeyFlags,DispatchPop")
    opts = [arg for option, imports in (("--import",IMPORTS),("--data-import",DATA))
            for n,v in imports.items() for arg in (option,f"{n}={v}")]
    subprocess.run([sys.executable, ROOT/"tools/holyc-to-jvm.py", "--unsafe", "--module", "--managed-indirect", "CheckForKBData", *opts,
                    binary, root, source, methods, out/"HcrtCompiledKeyboard.class"],
                   env=env, check=True, timeout=60)
    script = (b'U8 *keys="'+TEXT.encode("ascii")+b'";\n'+decls+checks+b'''
I64 i,sc,q,*slot=CAlloc(8);
KbdInit;
for(i=0;keys[i];i++) {
  sc=Char2ScanCode(keys[i]);
  KBCb(keys[i],sc);
  KBCb(keys[i],sc|SCF_KEY_UP);
}
while(InputPop(slot)) {
  q=*slot;
  "boot-key %016X %d\\n",q,ScanCode2Char(q);
}
"boot-keyboard %d %016X %d %d %d\\n",KeyboardCheck(0),KeyboardCheck(1),KeyboardCheck(3),KeyboardCheck(4),KeyboardCheck(5);
ExitAiwnios(0);
''')
    (root/"KeyboardOracle.HC").write_bytes(script)
    proc = subprocess.run([binary, "-F", "-dc", "KeyboardOracle.HC"], cwd=root, env=env,
                          capture_output=True, check=True, text=True, timeout=60)
    lines = re.findall(r"^boot-key(?:board)? [^\r\n]+$", proc.stdout, re.M)
    if len(lines) != 2*len(TEXT)+1 or not lines[-1].endswith(" 1 0 1"):
        raise ValueError(f"Native keyboard oracle failed: {proc.stdout[-1600:]}")
    return lines
