#!/usr/bin/env python3
"""Read the actual HCRT AIR dependency closure and run a native/JVM queue differential."""
import argparse
from collections import defaultdict, deque
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[3]))

from ports.jvm.tools.bootstrap import ROOT, bootstrap


def inspect(log, details):
    bodies = defaultdict(list)
    current = None
    for line in log.splitlines():
        if not line.startswith("hcrt-deps: "):
            continue
        row = line[len("hcrt-deps: "):].split()
        if row[0] == "fn":
            offset, name, *counts = row[1:]
            current = (offset, tuple(map(int, counts)), [], [], [], [])
            bodies[name].append(current)
        elif row[0] == "end":
            current = None
        elif current is None:
            raise ValueError(f"unattached AIR census row: {line}")
        elif row[0] == "call":
            current[2].append((int(row[1]), int(row[2]), row[3], row[4]))
        elif row[0] == "address":
            current[3].append(row[1])
        elif row[0] == "emit":
            current[4].append(" ".join(row[1:]))
        elif row[0] == "blob":
            current[5].append((int(row[1]), int(row[2])))
    if len(bodies["TaskInit"]) != 1:
        raise ValueError("the fresh HCRT needs one identifiable TaskInit AOT body")
    offset, counts, calls, addresses, errors, payloads = bodies["TaskInit"][0]
    cir, values, blocks, args, frame, pins, asm, vararg = counts
    print(f"Actual HCRT TaskInit at native +0x{offset}: {cir} CIR nodes -> "
          f"{values} AIR values, {blocks} blocks, {args} params, {frame}-byte frame, "
          f"{pins} pins, {asm} asm bodies, varargs={vararg}.")
    for slot, nargs, kind, name in calls:
        closure = ("captured HCRT definition" if name in bodies else
                   "unresolved indirect" if name == "-" else "no captured AOT definition")
        print(f"  AIR value {slot:3d}: {name}/{nargs} ({kind}, {closure})")
    print("Other symbolic addresses:", ", ".join(sorted(set(addresses))))
    print("Literal blob length/alignment:", payloads)
    print("Untouched AIR -> JVM diagnostic:", "; ".join(errors))
    if [name for _, _, _, name in calls[:2]] != ["HeapCtrlInit", "HeapCtrlInit"] or not errors:
        raise ValueError("TaskInit startup shape changed")

    visited, missing, indirect, globals_, duplicate = set(), set(), set(), set(), set()
    queue = deque(["TaskInit"])
    while queue:
        name = queue.popleft()
        if name in visited:
            continue
        visited.add(name)
        if len(bodies[name]) > 1:
            duplicate.add(name)
        for _, _, deps, refs, _, _ in bodies[name]:
            globals_.update(refs)
            for slot, _, _, dest in deps:
                if dest == "-":
                    indirect.add((name, slot))
                elif dest in bodies:
                    queue.append(dest)
                else:
                    missing.add(dest)
    print(f"Conservative symbolic closure: {len(visited)} captured HCRT names, "
          f"{len(missing)} callees without a captured body, {len(indirect)} unresolved indirect "
          f"sites, {len(globals_)} other symbolic addresses.")
    if details:
        print("Local HCRT:", ", ".join(sorted(visited)))
        print("Callee bodies not captured:", ", ".join(sorted(missing)))
        print("Other symbolic addresses in closure:", ", ".join(sorted(globals_)))
        if duplicate:
            print("Multiple AOT bodies included conservatively:", ", ".join(sorted(duplicate)))
        if indirect:
            print("Unresolved indirect edges:", ", ".join(f"{n}:{i}" for n,i in sorted(indirect)))
    sys.stdout.flush()


def method_only(binary, root, env):
    # The whole KTask file assumes the surrounding HCRT globals. Select the
    # bytes of the actual function body, without hand-writing a test version.
    source = (ROOT/"Src/KTask.HC").read_bytes()
    start = source.index(b"I64 TaskInit(")
    end = source.index(b"\nU0 CallPooPoo()", start)
    (root/"TaskOnly.HC").write_bytes(source[start:end])
    attempt = subprocess.run([sys.executable, ROOT/"ports/jvm/tools/holyc-to-jvm.py", "--unsafe", "--module",
                              binary, root, root/"TaskOnly.HC", "TaskInit", root/"KernelTask.class"],
                             env=env, capture_output=True, text=True, timeout=60)
    if attempt.returncode == 0 or (root/"KernelTask.class").exists() or "unbound JVM module call" not in attempt.stderr:
        raise ValueError(f"unexpected standalone TaskInit emission result:\n{attempt.stdout}{attempt.stderr}")
    print(f"Normal module exporter rejected the unchanged TaskInit body: {attempt.stderr.strip()}", flush=True)


def execute(binary, jdks, details):
    binary = binary.resolve(strict=True)
    env = {k:v for k,v in os.environ.items() if not k.startswith("AIWN_")}
    env.update(SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy", AIWN_BLOCK_BACKEND="1",
               AIWN_BLOCK_STRICT="1", AIWN_CIR_LEGACY_OPT="0", AIWN_CIR_TYPED_LOCALS="1",
               AIWN_CIR_VALUE_ARGS="1")
    with tempfile.TemporaryDirectory(prefix="hcrt-taskinit-") as tmp:
        root = Path(tmp)
        queue_files = Path(__file__).parent
        shutil.copytree(ROOT/"Src", root/"Src")
        for name in ("Doc", "God"):
            (root/name).symlink_to(ROOT/name)
        log = bootstrap(binary, root, dict(env, AIWN_HCRT_TASK_CENSUS="1"))
        inspect(log, details)
        method_only(binary, root, env)
        shutil.copy(queue_files/"TaskQueueNative.HC", root/"TaskQueueNative.HC")
        result = subprocess.run([binary, "-F", "-dc", "TaskQueueNative.HC"], cwd=root,
                                env=env, stdin=subprocess.DEVNULL, capture_output=True,
                                text=True, errors="replace", timeout=60, check=True)
        snapshots = re.findall(r"^task-queue [0-6] [0-3] -?[0-9]+ -?[0-9]+$", result.stdout, re.M)
        if len(snapshots) != 28:
            raise ValueError("native queue oracle did not emit all phases:\n"+result.stdout[-3000:])
        (root/"snapshots.txt").write_text("\n".join(snapshots)+"\n")
        subprocess.run([sys.executable, ROOT/"ports/jvm/tools/holyc-to-jvm.py", "--unsafe", "--module",
                        binary, root, ROOT/"Src/CQue.HC", "QueInit,QueIns,QueInsRev,QueRem",
                        root/"KernelQueue.class"], env=env, check=True, timeout=60)
        if not jdks:
            javac = shutil.which("javac")
            if not javac:
                raise ValueError("javac missing from PATH")
            jdks = [Path(javac).resolve().parents[1]]
        for jdk in jdks:
            subprocess.run([jdk/"bin/javac", "-cp", root, "-d", root,
                            ROOT/"vendor/air/runtime/java/air/runtime/NativeMemory.java",
                            queue_files/"TaskQueueOracle.java"], check=True, timeout=60)
            subprocess.run([jdk/"bin/java", "-Xverify:all", "-cp", root, "TaskQueueOracle",
                            root/"snapshots.txt"], check=True, timeout=60)
        print("TaskInit itself was inspected, never executed on JVM.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--run", type=Path, required=True, help="native Aiwnios built with AIWN_JVM_HCRT_PROBE=ON")
    parser.add_argument("--jdk", action="append", type=Path, help="JDK home (repeatable)")
    parser.add_argument("--details", action="store_true", help="show closure symbol names and unresolved sites")
    args = parser.parse_args()
    try:
        execute(args.run, args.jdk, args.details)
    except (OSError, ValueError, subprocess.SubprocessError) as e:
        raise SystemExit(str(e))
