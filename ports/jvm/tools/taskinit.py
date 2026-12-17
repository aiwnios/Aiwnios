"""Emit the HolyC task and scheduler module for the boot image."""
import subprocess
import sys

from . import BOOT, ROOT

METHODS = "TaskInit,JobCtrlInit,QueInit,HashTableNew,Seed,Layout,TaskInspect,ExpectedCount"
EXTERNALS = b"extern CBlkDevGlbls blkdev;\nextern CTextGlbls text;\nextern CCntsGlbls cnts;\n"


def body(file, start, end=None):
    contents = (ROOT / "Src" / file).read_bytes()
    first = contents.index(start)
    return contents[first:contents.index(end, first) if end else len(contents)]


def unchanged():
    return b"\n".join([
        (ROOT / "Src" / "CQue.HC").read_bytes(),
        body("Job.HC", b"U0 JobCtrlInit(", b"\nU0 TaskRst"),
        body("KHashB.HC", b"CHashTable *HashTableNew(", b"\nU0 HashDel("),
        body("KMathB.HC", b"I64 Seed(", b"I64 AbsI64("),
        body("KTask.HC", b"I64 TaskInit(", b"\nU0 CallPooPoo()"),
        (BOOT / "TaskFullLayout.HC").read_bytes(),
        (BOOT / "TaskPrefixChecks.HC").read_bytes(),
    ])


def emit_module(aiwnios, boot, destination, env, host, scheduler=False):
    """Emit the unchanged guest bodies with explicitly chosen Java host bindings."""
    source = destination.with_suffix(".HC")
    guest = EXTERNALS + unchanged()
    methods = METHODS
    imports = []
    if scheduler:
        guest += b"\n".join([
            body("Sched.HC", b"Bool BreakLock(", b"\n//Ditto"),
            body("Sched.HC", b"U0 TaskQueIns("),
            (BOOT / "TaskSecond.HC").read_bytes(),
            (BOOT / "DynamicSpawn.HC").read_bytes(),
        ])
        methods += ",BreakLock,TaskQueIns,TaskQueRem,TaskQueInsChild,ScheduleInspect,SchedulePrepare,ScheduleLink,ScheduleRemoveChild,SecondTask,YieldBody,YieldNested"
        methods += ",DynamicParent,DynamicSpawnAndWait,DynamicChild,DynamicGrandchild,DynamicName,CancelParent,CancelChild,DetachedParent"
        imports += ["--import", "Yield=aiwnios/runtime/GuestScheduler.yieldTask:()V",
                    "--import", "Spawn=aiwnios/runtime/HcrtDynamicSpawn.spawn:(JJJJJJJ)J",
                    "--import", f"BreakUnlock={host}.breakUnlock:(J)J",
                    "--import", "MSize=aiwnios/runtime/DataHeap.msize:(J)J",
                    "--import", f"Free={host}.free:(J)V"]
    source.write_bytes(guest)
    subprocess.run([sys.executable, ROOT / "ports/jvm/tools/holyc-to-jvm.py", "--unsafe", "--module",
                    "--data-import", f"text={host}.text:()J",
                    "--data-import", f"blkdev={host}.blkdev:()J",
                    "--data-import", f"cnts={host}.counts:()J",
                    "--import", f"HeapCtrlInit={host}.heapCtrlInit:(JJJ)J",
                    "--import", "CAlloc=aiwnios/runtime/DataHeap.calloc:(JJ)J",
                    "--import", "MAlloc=aiwnios/runtime/DataHeap.malloc:(JJ)J",
                    "--import", f"DrvTextAttrGet={host}.driveTextAttr:(J)J",
                    "--import", "StrNew=aiwnios/runtime/GuestStrings.strNew:(JJ)J",
                    *imports, aiwnios, boot, source, methods, destination],
                   env=env, timeout=60, check=True)
