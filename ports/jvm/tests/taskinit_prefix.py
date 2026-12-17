#!/usr/bin/env python3
"""Execute the first part of the original TaskInit in Java and native Aiwnios."""

import argparse
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[3]))

from ports.jvm.tools import ROOT


HERE = Path(__file__).resolve().parent
METHODS = ("TaskInitPrefix,JobCtrlInit,QueInit,HashTableNew,TaskBytes,TaskInspect,"
           "DataHandle,CodeHandle,ExpectedCount")


def original_prefix():
    src = ROOT / "Src"
    task = (src / "KTask.HC").read_bytes()
    task = task[task.index(b"I64 TaskInit("):]
    stop = b"/*\n  if (!stk_size)\n"
    prefix, end = task.split(stop, 1)
    if b"HashTableNew(TASK_HASH_TABLE_SIZE,task);" not in prefix or b"MAlloc(stk_size,task)" not in end:
        raise ValueError("the original TaskInit prefix boundary changed")
    prefix = prefix.replace(b"I64 TaskInit(", b"I64 TaskInitPrefix(", 1)

    def cut(file, start, end):
        body = (src / file).read_bytes()
        first = body.index(start)
        return body[first:body.index(end, first)]

    return b"\n".join([
        (src / "CQue.HC").read_bytes(),
        cut("Job.HC", b"U0 JobCtrlInit(", b"\nU0 TaskRst"),
        cut("KHashB.HC", b"CHashTable *HashTableNew(", b"\nU0 HashDel("),
        prefix,
        b"  return task;\n}\n",
        (ROOT / "ports/jvm/runtime/boot/TaskPrefixChecks.HC").read_bytes(),
    ])


def run(aiwnios, boot, jdk):
    root = boot.resolve(strict=True)
    aiwnios = aiwnios.resolve(strict=True)
    env = {k: v for k, v in os.environ.items() if not k.startswith("AIWN_")}
    env.update(SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy", AIWN_BLOCK_STRICT="1",
               AIWN_BLOCK_BACKEND="1")
    with tempfile.TemporaryDirectory(prefix="holyc-jvm-task-prefix-") as work:
        d = Path(work)
        for name in ("Src", "Doc", "God", "HCRT2.BIN", "HCRT2.DBG.Z"):
            (d / name).symlink_to(root / name)
        source = d / "TaskPrefix.HC"
        source.write_bytes(original_prefix())
        (d / "Main.HC").write_text(
            '#include "TaskPrefix.HC"\n'
            'CTask *test_t=CAlloc(TaskBytes());\n'
            'TaskInitPrefix(test_t,0);\n'
            '"task-prefix %d %d\\n",TaskInspect(test_t),ExpectedCount;\n'
        )
        native = subprocess.run([aiwnios, "-F", "-dc", "Main.HC"], cwd=d, env=env,
                                stdin=subprocess.DEVNULL, capture_output=True,
                                text=True, timeout=60, check=True)
        matches = re.findall(r"^task-prefix (\d+) (\d+)$", native.stdout, re.M)
        if len(matches) != 1 or matches[0][0] != matches[0][1] or int(matches[0][0]) < 22:
            raise ValueError("native TaskInit prefix did not pass:\n" + native.stdout[-2000:] +
                             native.stderr[-2000:])
        subprocess.run([sys.executable, ROOT / "ports/jvm/tools/holyc-to-jvm.py", "--unsafe", "--module",
                        "--import", "HeapCtrlInit=aiwnios/runtime/TaskPrefixOracle.heapCtrlInit:(JJJ)J",
                        "--import", "CAlloc=aiwnios/runtime/DataHeap.calloc:(JJ)J",
                        aiwnios, root, source, METHODS, d / "KernelTask.class"],
                       env=env, timeout=60, check=True)
        host = ROOT / "ports/jvm/runtime/aiwnios/runtime"
        air = ROOT / "vendor/air/runtime/java/air/runtime"
        subprocess.run([jdk / "bin/javac", "--release", "22", "-cp", d, "-d", d,
                        host / "DataHeap.java", host / "HeapBootstrap.java",
                        air / "NativeMemory.java", HERE / "TaskPrefixOracle.java"],
                       timeout=60, check=True)
        java = jdk / "bin/java"
        deny = ["--illegal-native-access=deny"]
        if subprocess.run([java, *deny, "-version"], capture_output=True, timeout=10).returncode:
            deny = []
        subprocess.run([java, *deny, "-Xverify:all", "-cp", d,
                        "aiwnios.runtime.TaskPrefixOracle", matches[0][0]], timeout=60, check=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("aiwnios", type=Path)
    parser.add_argument("boot_dir", type=Path, help="directory with the native HCRT build")
    parser.add_argument("--jdk", type=Path, required=True, help="JDK home (22+)")
    args = parser.parse_args()
    run(args.aiwnios, args.boot_dir, args.jdk)
