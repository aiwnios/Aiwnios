#!/usr/bin/env python3
"""Compare the bounded JVM host heap with real c/mem.c, through HolyC output."""
import argparse
import os
from pathlib import Path
import shlex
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
    parser.add_argument("build_dir", type=Path, help="CMake build containing c/generated.h")
    parser.add_argument("--air-runtime", type=Path, default=ROOT / "vendor/air",
                        help="AIR source tree with managed-call registration")
    parser.add_argument("--jdk", type=Path, help="JDK home (22+), otherwise use PATH")
    args = parser.parse_args()
    native = args.aiwnios.resolve(strict=True)
    boot = args.boot_dir.resolve(strict=True)
    generated = args.build_dir.resolve(strict=True) / "c"
    runtime = args.air_runtime.resolve(strict=True) / "runtime"
    java = args.jdk / "bin/java" if args.jdk else "java"
    javac = args.jdk / "bin/javac" if args.jdk else "javac"
    with tempfile.TemporaryDirectory(prefix="aiwnios-jvm-data-heap-") as directory:
        work = Path(directory)
        oracle = work / "native"
        run(*shlex.split(os.environ.get("CC", "clang")), "-I", ROOT / "c",
            "-I", generated, "-Wno-incompatible-pointer-types", "-Wno-int-conversion",
            "-Wno-compare-distinct-pointer-types", "-Wno-address-of-packed-member",
            "-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections", "-O2",
            ROOT / "c/mem.c", ROOT / "c/cque.c", HERE / "data_heap_native.c", "-o", oracle)
        with (work / "native.tsv").open("w") as out:
            run(oracle, stdout=out)
        for method in ("HeapAllocCall", "HeapUnaryCall", "HeapMetadata", "HeapTaskLink", "HeapTaskField"):
            run(sys.executable, ROOT / "ports/jvm/tools/holyc-to-jvm.py", "--unsafe", native, boot,
                HERE / "DataHeap.HC", method, work / (method + ".class"))
        run(javac, "--release", "22", "-cp", work, "-d", work,
            ROOT / "ports/jvm/runtime/aiwnios/runtime/DataHeap.java",
            runtime / "java/air/runtime/NativeMemory.java",
            runtime / "java22/air/runtime/NativeCalls.java",
            HERE / "DataHeapOracle.java")
        run(java, "-Xverify:all", "-cp", work, "DataHeapOracle", work / "native.tsv")


if __name__ == "__main__":
    main()
