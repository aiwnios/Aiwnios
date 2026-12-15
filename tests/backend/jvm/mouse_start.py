"""Export the real mouse handler and prepare an offline native reference scenario."""
import re
import subprocess
import sys
from pathlib import Path
from taskinit_full import ROOT, body

HOST = "aiwnios/runtime/HcrtMouse"
SDL_EVENTS = (
    (0,48,110,0,0,0,0,0), (1,610,492,1,0,0,0,0), (3,0,0,0,-3,0,0,0),
    (0,1600,-30,0,0,0,0,0), (1,20,25,3,0,0,0,1), (0,20,25,0,0,17,-23,1),
    (2,20,25,1,0,0,0,1), (2,20,25,3,0,0,0,0),
)


def sdl_reference(root):
    # Execute the native SDL callback with controlled SDL
    # events offline. No C helper/library is packaged into the Java image.
    windows = (ROOT/"c/windows.c").read_text()
    start = windows.index("static int SDLCALL MSCallback(")
    src = root/"MouseSdlOracle.c"
    src.write_text(r'''#include <stdint.h>
#include <stdio.h>
#define SDLCALL
#define SDL_BUTTON_LEFT 1
#define SDL_MOUSEMOTION 0
#define SDL_MOUSEBUTTONDOWN 1
#define SDL_MOUSEBUTTONUP 2
#define SDL_MOUSEWHEEL 3
typedef struct { int type; struct { int x,y,button; } button;
    struct { int y; } wheel; struct { int x,y,xrel,yrel; } motion; } SDL_Event;
static struct { int x,y,w,h; } view_port={8,16,1280,960};
static int relative_mode,ms_cb=1;
static int SDL_GetRelativeMouseMode(void) { return relative_mode; }
#define SetWriteNP(x) ((void)0)
#define FFI_CALL_TOS_4(f,x,y,z,s) printf("%lld %lld %lld %lld\n",(long long)(x),(long long)(y),(long long)(z),(long long)(s))
''' + windows[start:windows.index("void SetMSCallback(", start)] + r'''
int main(void) {
    int events[][8] = {
''' + ",".join("{"+",".join(map(str,e))+"}" for e in SDL_EVENTS) + r'''
    };
    for (unsigned i=0;i<sizeof events/sizeof events[0];i++) {
      int *e=events[i]; relative_mode=e[7];
      SDL_Event event={e[0],{e[1],e[2],e[3]},{e[4]},{e[1],e[2],e[5],e[6]}};
      MSCallback(0,&event);
    }
}
''')
    exe = root/"MouseSdlOracle"
    subprocess.run(["cc", "-std=c11", src, "-o", exe], check=True, timeout=30)
    log = subprocess.check_output([exe], text=True, timeout=10)
    outputs = [tuple(map(int,row.split())) for row in log.splitlines()]
    if len(outputs) != len(SDL_EVENTS) or any(len(row)!=4 for row in outputs):
        raise ValueError(f"Native SDL reference incomplete: {log}")
    return outputs


def prepare(binary, root, out, env):
    decls = b"extern I64 ms_mtx;\n"
    checks = Path(__file__).with_name("MouseChecks.HC").read_bytes()
    source = out/"HcrtCompiledMouse.HC"
    source.write_bytes(b"\n".join([
        decls, body("Mouse.HC", b"U0 GridInit(", b"U0 MsHardHndlr("),
        body("Mouse.HC", b"U0 MsHardSet(", b"U0 KbdMsRst("),
        body("Mouse.HC", b"U0 MsInit2(", b"I64 ms_mtx="),
        # Bind the pause operation to the Java host.
        b"extern U0 JvmMouseSpinWait();\n#define PAUSE JvmMouseSpinWait;\n",
        body("Mouse.HC", b"U0 HMSSet4(", b"SetMSCallback(&HMSSet4);"),
        body("KDataTypes.HC", b"CFifoU8 *FifoU8New(", b"U0 FifoU8Del("),
        body("KMath.HC", b"I64 ClampI64(", b"I64 SqrI64(").split(b"\n}\n",1)[0]+b"\n}\n",
        body("KMath.HC", b"I64 SqrI64(", b"I64 DistSqrI64("),
        body("KMath.HC", b"F64 Trunc(", b"I64 SignI64("),
        body("KMisc.HC", b"Bool LBEqu(", b"U16 EndianU16("),
        checks]))
    methods = ("GridInit,MsUpdate,MsSet,MsInit,MsHardSpeedSet,MsHardSetPre,MsHardSetPost,"
               "MsHardSet,MsInit2,HMSSet4,FifoU8New,ClampI64,SqrI64,Trunc,LBEqu,MouseSize,MouseText,MouseRead")
    imports = {"JvmMouseSpinWait":f"{HOST}.pause:()V", "MAlloc":"aiwnios/runtime/DataHeap.malloc:(JJ)J",
               "MemSet":f"{HOST}.memSet:(JJJ)J", "MemCpy":f"{HOST}.memCpy:(JJJ)J"}
    data = {"text":"aiwnios/runtime/HcrtTaskRuntime.text:()J",
            "cnts":"aiwnios/runtime/HcrtKeyboard.counts:()J",
            "kbd":"aiwnios/runtime/HcrtKeyboard.keyboard:()J"}
    for var, method in (("ms","mouse"),("ms_last","last"),("ms_grid","grid"),
                        ("ms_hard","hardware"),("ms_hard_last","hardwareLast"),("ms_mtx","mutex")):
        data[var] = f"{HOST}.{method}:()J"
    opts = [arg for option, imports in (("--import",imports),("--data-import",data))
            for n,v in imports.items() for arg in (option,f"{n}={v}")]
    subprocess.run([sys.executable, ROOT/"tools/holyc-to-jvm.py", "--unsafe", "--module", *opts,
                    binary, root, source, methods, out/"HcrtCompiledMouse.class"],
                   env=env, check=True, timeout=60)
    # Native reference uses the same source and fixed display dimensions as
    # the fixture. KMain normally creates the display and runs both inits.
    events = sdl_reference(root)
    event_code = b"\n".join(
        b'HMSSet4(%d,%d,%d,%d);\n"boot-mouse";\nfor(j=0;j<17;j++) " %%d",MouseRead(j);\n"\\n";'%event
        for event in events)
    (root/"MouseOracle.HC").write_bytes(decls+checks+b'''
I64 j;
MouseText(80,60);
KbdInit;
MsInit2;
MsInit;
'''+event_code+b'\nExitAiwnios(0);\n')
    proc = subprocess.run([binary, "-F", "-dc", "MouseOracle.HC"], cwd=root, env=env,
                          capture_output=True, check=True, text=True, timeout=60)
    lines = re.findall(r"^boot-mouse [^\r\n]+$", proc.stdout,re.M)
    if len(lines) != len(events) or any(len(row.split()) != 18 for row in lines):
        raise ValueError(f"Native mouse oracle failed: {proc.stdout[-1800:]}")
    paired = []
    for event,line in zip(events,lines,strict=True):
        paired.extend(("boot-mouse-sdl "+" ".join(map(str,event)),line))
    return paired
