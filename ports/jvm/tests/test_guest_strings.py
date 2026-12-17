#!/usr/bin/env python3
"""Compare the managed StrNew import to StrNew in native HCRT."""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]


def run(*cmd, **kwargs):
    return subprocess.run(cmd, check=True, timeout=60, **kwargs)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("aiwnios", type=Path, help="native AIR-capable x86-64 Linux binary")
    parser.add_argument("boot_dir", type=Path, help="matching self-hosted HCRT and boot files")
    parser.add_argument("--air-runtime", type=Path, default=ROOT / "vendor/air",
                        help="AIR tree containing the checked ModuleBlobs runtime")
    parser.add_argument("--blob-emitter", type=Path, help="also test blobs emitted by AIR emit_jvm_blobs")
    parser.add_argument("--jdk", type=Path, help="JDK home (22+), otherwise use PATH")
    args = parser.parse_args()
    native = args.aiwnios.resolve(strict=True)
    boot = args.boot_dir.resolve(strict=True)
    java = args.jdk / "bin/java" if args.jdk else "java"
    javac = args.jdk / "bin/javac" if args.jdk else "javac"
    env = {k: v for k, v in os.environ.items() if not k.startswith("AIWN_")}
    env.update(SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy", AIWN_BLOCK_STRICT="1",
               AIWN_BLOCK_BACKEND="1")
    with tempfile.TemporaryDirectory(prefix="aiwnios-jvm-strnew-") as directory:
        work = Path(directory)
        for name in ("Src", "Doc", "God", "HCRT2.BIN", "HCRT2.DBG.Z"):
            (work / name).symlink_to(boot / name)
        for name in ("StrNew.HC", "StrNewNative.HC"):
            shutil.copyfile(HERE / name, work / name)
        result = run(native, "-F", "-dc", "StrNewNative.HC", cwd=work, env=env,
                     stdin=subprocess.DEVNULL, capture_output=True, text=True)
        rows = re.findall(r"^str-new (?:\d+ ?)+$", result.stdout, re.M)
        if len(rows) != 4:
            raise RuntimeError("native StrNew oracle failed:\n" +
                               result.stdout[-2000:] + result.stderr[-2000:])
        oracle = work / "native.tsv"
        oracle.write_text("\n".join(rows) + "\n", encoding="ascii")
        run(sys.executable, ROOT / "ports/jvm/tools/holyc-to-jvm.py", "--unsafe", "--module",
            "--import", "StrNew=aiwnios/runtime/GuestStrings.strNew:(JJ)J",
            native, boot, HERE / "StrNew.HC", "CopyGuestCString", work / "StrCopy.class", env=env)
        if args.blob_emitter:
            run(args.blob_emitter.resolve(strict=True), cwd=work)
        runtime = args.air_runtime.resolve(strict=True) / "runtime/java/air/runtime"
        host = ROOT / "ports/jvm/runtime/aiwnios/runtime"
        run(javac, "--release", "22", "-cp", work, "-d", work,
            host / "DataHeap.java", host / "GuestStrings.java",
            runtime / "ModuleBlobs.java", runtime / "StaticData.java", runtime / "NativeMemory.java",
            HERE / "GuestStringsOracle.java")
        deny = ["--illegal-native-access=deny"]
        if subprocess.run([java, *deny, "-version"], capture_output=True, timeout=10).returncode:
            deny = []
        run(java, *deny, "-Xverify:all", "-cp", work, "aiwnios.runtime.GuestStringsOracle", oracle)


if __name__ == "__main__":
    main()
