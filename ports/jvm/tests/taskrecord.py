#!/usr/bin/env python3
"""Verify the actual HCRT #615 linked bytecode thunk, against a Java call recorder only."""
import argparse
import os
from pathlib import Path
import sys
import re
import shutil
import subprocess
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[3]))

from ports.jvm.tools.bootstrap import ROOT, PREFIX, bootstrap, inventory, table_literals


def capture_task_record(binary, root, classes, env):
    """Use a native HCRT build and capture the authentic #615 statement."""
    count = len(PREFIX)+6+len(table_literals(True))
    bootstrap(binary, root, env)
    baseline = inventory(root/"HCRT2.BIN", count)[-1]
    entry, refs = baseline[-1]
    if ("adam_task", 0, 11) not in refs:
        raise ValueError(f"unexpected native HCRT startup record {count}: {refs!r}")
    classes.mkdir(exist_ok=True)
    (classes/"request.txt").write_text(f"{entry:x}\n")
    log = bootstrap(binary, root, dict(env, AIWN_HCRT_TASK_RECORD="1",
                                       AIWN_HCRT_JVM_PROBE_DIR=str(classes)))
    if inventory(root/"HCRT2.BIN", count)[-1] != baseline:
        raise ValueError("native startup records changed between capture and baseline")
    expected = f"{entry:x} adam_task 0 TaskInit (JJ)J"
    got = re.findall(r"^hcrt-jvm: task-record ([^\r\n]+)$", log, re.M)
    name = f"HcrtInit{entry:x}"
    output = classes/(name+".class")
    if got != [expected] or not output.is_file():
        context = "\n".join(line for line in log.splitlines() if line.startswith("hcrt-jvm:"))
        raise ValueError(f"could not link native record {count} at {entry:#x}:\n{context}")
    print(f"Captured actual HCRT record {count} ({entry:#x}): {name}.run(long adamCell)", flush=True)
    return name


def execute(binary, jdks):
    binary = binary.resolve(strict=True)
    env = {k:v for k,v in os.environ.items() if not k.startswith("AIWN_")}
    env.update(SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy", AIWN_BLOCK_BACKEND="1",
               AIWN_BLOCK_STRICT="1", AIWN_CIR_LEGACY_OPT="0", AIWN_CIR_TYPED_LOCALS="1",
               AIWN_CIR_VALUE_ARGS="1")
    if not jdks:
        javac = shutil.which("javac")
        if not javac:
            raise ValueError("javac missing from PATH")
        jdks = [Path(javac).resolve().parents[1]]
    with tempfile.TemporaryDirectory(prefix="hcrt-task-record-") as tmp:
        root = Path(tmp)
        classes = root/"classes"
        shutil.copytree(ROOT/"Src", root/"Src")
        for name in ("Doc", "God"):
            (root/name).symlink_to(ROOT/name)
        name = capture_task_record(binary, root, classes, env)
        fixture = Path(__file__).parent/"task-record"
        source = ROOT/"vendor/air/runtime/java/air/runtime/NativeMemory.java"
        for jdk in jdks:
            sources = [source, fixture/"HcrtTaskRuntime.java", fixture/"TaskRecordOracle.java"]
            subprocess.run([jdk/"bin/javac", "-d", classes, *sources], check=True, timeout=60)
            bytecode = subprocess.check_output([jdk/"bin/javap", "-c", "-cp", classes, name],
                                               text=True, timeout=30)
            target = "aiwnios/runtime/HcrtTaskRuntime.taskInit:(JJ)J"
            if len(re.findall(r"invokestatic\s+#[0-9]+\s+// Method "+re.escape(target), bytecode)) != 1:
                raise ValueError("compiled HCRT thunk does not directly invoke the expected import")
            if bytecode.count("air/runtime/NativeMemory.load:(JI)J") != 2:
                raise ValueError("compiled HCRT thunk did not preserve the two original loads")
            subprocess.run([jdk/"bin/java", "-Xverify:all", "-cp", classes, "TaskRecordOracle", name],
                           check=True, timeout=60)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--run", type=Path, required=True, help="native Aiwnios built with AIWN_JVM_HCRT_PROBE=ON")
    parser.add_argument("--jdk", action="append", type=Path, help="JDK home (repeatable)")
    args = parser.parse_args()
    try:
        execute(args.run, args.jdk)
    except (OSError, ValueError, subprocess.SubprocessError) as e:
        raise SystemExit(str(e))
