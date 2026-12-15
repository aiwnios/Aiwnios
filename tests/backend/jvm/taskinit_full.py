#!/usr/bin/env python3
"""Compare standalone execution of the unchanged HolyC TaskInit on native and JVM."""

import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

from probe import ROOT


HERE = Path(__file__).resolve().parent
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
        (HERE / "TaskFullLayout.HC").read_bytes(),
        (HERE / "TaskPrefixChecks.HC").read_bytes(),
    ])


def results(output):
    return [l for l in output.splitlines() if l.startswith("task-full ")]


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
            (HERE / "TaskSecond.HC").read_bytes(),
            (HERE / "DynamicSpawn.HC").read_bytes(),
        ])
        methods += ",BreakLock,TaskQueIns,TaskQueRem,TaskQueInsChild,ScheduleInspect,SchedulePrepare,ScheduleLink,ScheduleRemoveChild,SecondTask,YieldBody,YieldNested"
        methods += ",DynamicParent,DynamicSpawnAndWait,DynamicChild,DynamicGrandchild,DynamicName,CancelParent,CancelChild,DetachedParent"
        imports += ["--import", "Yield=aiwnios/runtime/GuestScheduler.yieldTask:()V",
                    "--import", "Spawn=aiwnios/runtime/HcrtDynamicSpawn.spawn:(JJJJJJJ)J",
                    "--import", f"BreakUnlock={host}.breakUnlock:(J)J",
                    "--import", "MSize=aiwnios/runtime/DataHeap.msize:(J)J",
                    "--import", f"Free={host}.free:(J)V"]
    source.write_bytes(guest)
    subprocess.run([sys.executable, ROOT / "tools/holyc-to-jvm.py", "--unsafe", "--module",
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


def run(aiwnios, boot, jdk):
    root, aiwnios = boot.resolve(strict=True), aiwnios.resolve(strict=True)
    env = {k: v for k, v in os.environ.items() if not k.startswith("AIWN_")}
    env.update(SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy", AIWN_BLOCK_STRICT="1",
               AIWN_BLOCK_BACKEND="1")
    with tempfile.TemporaryDirectory(prefix="holyc-jvm-task-full-") as work:
        d = Path(work)
        for name in ("Src", "Doc", "God", "HCRT2.BIN", "HCRT2.DBG.Z"):
            (d / name).symlink_to(root / name)
        native_source = d / "TaskFullWithChecks.HC"
        native_source.write_bytes(unchanged())
        (d / "Main.HC").write_bytes((HERE / "TaskFullNative.HC").read_bytes())
        native = subprocess.run([aiwnios, "-F", "-dc", "Main.HC"], cwd=d, env=env,
                                stdin=subprocess.DEVNULL, capture_output=True,
                                text=True, timeout=60, check=True)
        reference = results(native.stdout)
        if len(reference) != 3:
            raise ValueError(f"Native TaskInit did not return in all three cases:\n{native.stdout}\n{native.stderr}")
        emit_module(aiwnios, root, d / "KernelTaskHarness.class", env, "aiwnios/runtime/TaskHost")
        host = ROOT / "runtime/jvm/aiwnios/runtime"
        air = ROOT / "vendor/air/runtime/java/air/runtime"
        java = jdk / "bin/java"
        subprocess.run([jdk / "bin/javac", "--release", "22", "-cp", d, "-d", d,
                        *(host / (n+".java") for n in ("DataHeap", "HeapBootstrap", "GuestStrings")),
                        *(air / (n+".java") for n in ("NativeMemory", "StaticData", "ModuleBlobs", "TaskContext")),
                        HERE / "TaskHost.java"],
                       timeout=60, check=True)
        deny = ["--illegal-native-access=deny"]
        if subprocess.run([java, *deny, "-version"], capture_output=True, timeout=10).returncode:
            deny = []
        jvm = subprocess.run([java, *deny, "-Xverify:all", "-cp", d, "aiwnios.runtime.TaskHost"],
                             timeout=60, text=True, stdout=subprocess.PIPE, check=True)
        if results(jvm.stdout) != reference:
            raise ValueError(f"TaskInit native/JVM mismatch:\n{reference!r}\n{jvm.stdout}")
        print(jvm.stdout, end="")
        print("Unchanged standalone TaskInit matched native output in all 3 cases; HCRT boot not run.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("aiwnios", type=Path)
    parser.add_argument("boot_dir", type=Path)
    parser.add_argument("--jdk", type=Path, required=True, help="JDK home (22+)")
    args = parser.parse_args()
    run(args.aiwnios, args.boot_dir, args.jdk)
