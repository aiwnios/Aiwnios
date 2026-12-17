#!/usr/bin/env python3
"""Exercise the Aiwnios shared JVM allocator from virtual threads."""

import argparse
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[3]


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--jdk", type=Path, required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="aiwn-jvm-shared-heap-") as work:
        subprocess.run([args.jdk / "bin/javac", "--release", "22", "-d", work,
                        ROOT / "ports/jvm/runtime/aiwnios/runtime/DataHeap.java",
                        Path(__file__).with_name("SharedHeapOracle.java")], check=True, timeout=30)
        subprocess.run([args.jdk / "bin/java", "-Xverify:all", "-cp", work,
                        "aiwnios.runtime.SharedHeapOracle"], check=True, timeout=30)
