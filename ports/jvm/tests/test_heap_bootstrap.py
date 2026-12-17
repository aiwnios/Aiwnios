#!/usr/bin/env python3
"""Compare both generated JVM HeapCtrlInit calls with the native x64 layout."""
import argparse
import os
from pathlib import Path
import shlex
import subprocess
import tempfile


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]


def run(*cmd, **kwargs):
    return subprocess.run(cmd, check=True, timeout=60, **kwargs)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("airc", type=Path, help="AIR CLI with the JVM unsafe profile")
    parser.add_argument("build_dir", type=Path, help="native x86-64 build containing c/generated.h")
    parser.add_argument("--air-runtime", type=Path, default=ROOT / "vendor/air",
                        help="AIR source tree containing the managed-call runtime")
    parser.add_argument("--jdk", type=Path, help="JDK home (22+), otherwise use PATH")
    args = parser.parse_args()
    airc = args.airc.resolve(strict=True)
    generated = args.build_dir.resolve(strict=True) / "c"
    runtime = args.air_runtime.resolve(strict=True) / "runtime"
    java = args.jdk / "bin/java" if args.jdk else "java"
    javac = args.jdk / "bin/javac" if args.jdk else "javac"
    with tempfile.TemporaryDirectory(prefix="aiwnios-jvm-heap-bootstrap-") as directory:
        work = Path(directory)
        oracle = work / "native"
        run(*shlex.split(os.environ.get("CC", "clang")), "-I", ROOT / "c",
            "-I", generated, "-Wno-incompatible-pointer-types", "-Wno-int-conversion",
            "-Wno-compare-distinct-pointer-types", "-Wno-address-of-packed-member",
            "-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections", "-O2",
            ROOT / "c/mem.c", ROOT / "c/cque.c", HERE / "heap_bootstrap_native.c", "-o", oracle)
        with (work / "native.tsv").open("w") as out:
            run(oracle, stdout=out)
        run(airc, "emit", "jvm-unsafe", HERE / "HeapBootstrap.air", work / "HeapInit.class")
        host = ROOT / "ports/jvm/runtime/aiwnios/runtime"
        run(javac, "--release", "22", "-cp", work, "-d", work,
            host / "DataHeap.java", host / "HeapBootstrap.java",
            runtime / "java22/air/runtime/NativeCalls.java",
            HERE / "HeapBootstrapOracle.java")
        deny = ["--illegal-native-access=deny"]
        if subprocess.run([java, *deny, "-version"], capture_output=True, timeout=10).returncode:
            deny = []
        run(java, *deny, "-Xverify:all", "-cp", work,
            "aiwnios.runtime.HeapBootstrapOracle", work / "native.tsv")


if __name__ == "__main__":
    main()
