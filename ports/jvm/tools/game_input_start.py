"""Export the real HolyC keyboard message wait for the JVM graphical terminal."""
import subprocess
import sys
from . import ROOT
from .taskinit import body

HOST = "aiwnios/runtime/HcrtGraphics"


def replace_once(source, old, new):
    if source.count(old)!=1:
        raise ValueError(f"Original game input source changed: {old!r}")
    return source.replace(old,new)


def prepare(binary,root,out,env):
    code=out/"GameInput.HC"
    scan=body("Message.HC",b"Bool ScanKey(",b"I64 GetKey(")
    scan=replace_once(scan,b"  I64 ch=0,sc=0;\n  if (ScanMsg(&ch,&sc,1<<MSG_KEY_DOWN)) {",
        b"""  I64 *words=CAlloc(2*sizeof(I64)),ch,sc;
  Bool found=ScanMsg(words,words+1,1<<MSG_KEY_DOWN)!=MSG_NULL;
  ch=words[0]; sc=words[1]; Free(words);
  if (found) {""")
    scan=replace_once(scan,b"PutKey(ch,sc);",b"JvmGameEcho(ch);")
    key=body("Message.HC",b"I64 GetKey(",b"I64 GetChar(")
    start=key.index(b"  I64 ch,sc,bl;")
    end=key.index(b"  if (echo)",start)
    # Choose the original interactive message wait, not the native raw
    # terminal/debugger polling branches. The host can also close the window.
    key=key[:start]+b"""  I64 *words=CAlloc(2*sizeof(I64)),ch,sc;
  while (!ScanKey(words,words+1,FALSE)) {
    if (!JvmGameInputOpen) {
      Free(words);
      if (_scan_code) *_scan_code=0;
      return CH_ESC;
    }
    LBts(&(Fs->task_flags),TASKf_IDLE);
    LBts(&(Fs->task_flags),TASKf_AWAITING_MSG);
    Yield;
    LBtr(&(Fs->task_flags),TASKf_IDLE);
  }
  ch=words[0]; sc=words[1]; Free(words);
"""+key[end:]
    key=replace_once(key,b"PutKey(ch,sc);",b"JvmGameEcho(ch);")
    get=body("Message.HC",b"I64 GetChar(",b"U8 *GetStr(")
    get=replace_once(get,b'"$$PT$$%c$$FG$$",ch1;',b"JvmGameEcho(ch1);")
    code.write_bytes(b"extern Bool JvmGameInputOpen(); extern U0 JvmGameEcho(I64);\n"+scan+key+get)
    imports = {
        "CAlloc":"aiwnios/runtime/DataHeap.calloc:(JJ)J", "Free":f"{HOST}.free:(J)V",
        "ScanMsg":"HcrtCompiledGraphics.ScanMsg:(JJJJ)J",
        "Yield":"aiwnios/runtime/GuestScheduler.yieldTask:()V",
        "JvmGameInputOpen":f"{HOST}.applicationInputOpen:()J",
        "JvmGameEcho":f"{HOST}.applicationEcho:(J)V",
    }
    opts=[word for name,target in imports.items() for word in ("--import",f"{name}={target}")]
    subprocess.run([sys.executable,ROOT/"ports/jvm/tools/holyc-to-jvm.py","--module","--unsafe",*opts,
                    binary,root,code,"ScanKey,GetKey,GetChar",out/"HcrtGameInput.class"],
                   timeout=60,check=True,env=env)
