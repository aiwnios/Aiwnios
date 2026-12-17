#!/usr/bin/env python3
"""Compare standalone execution of the unchanged HolyC TaskInit on native and JVM."""

import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[3]))

from ports.jvm.tools import ROOT
from ports.jvm.tools.taskinit import emit_module, unchanged


HERE = Path(__file__).resolve().parent
def results(output):
    return [l for l in output.splitlines() if l.startswith("task-full ")]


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
        host = ROOT / "ports/jvm/runtime/aiwnios/runtime"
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
