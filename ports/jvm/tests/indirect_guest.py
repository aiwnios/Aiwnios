#!/usr/bin/env python3
"""Dispatch real HolyC bytecode to registered HolyC bytecode without native calls."""

import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[3]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("aiwnios", type=Path)
    parser.add_argument("boot_dir", type=Path)
    parser.add_argument("--jdk", type=Path, required=True)
    parser.add_argument("--module", action="store_true", help="use explicit module-level managed dispatch")
    args = parser.parse_args()
    here = Path(__file__).resolve().parent
    runtime = ROOT / "vendor/air/runtime"
    java = args.jdk / "bin/java"
    with tempfile.TemporaryDirectory(prefix="holyc-jvm-indirect-") as work:
        d = Path(work)
        exporter = [sys.executable, ROOT / "ports/jvm/tools/holyc-to-jvm.py", "--unsafe"]
        native = [args.aiwnios.resolve(), args.boot_dir.resolve(), here / "IndirectGuest.HC"]
        if args.module:
            denied = d / "Denied.class"
            bad = subprocess.run([*exporter, "--module", *native, "Dispatch", denied],
                                 timeout=60, capture_output=True, text=True)
            if bad.returncode == 0 or denied.exists() or "unbound JVM module call" not in bad.stderr:
                raise RuntimeError(f"Unmarked module call wasn't rejected: {bad.stderr}")
            subprocess.run([*exporter, "--module", "--managed-indirect", "Dispatch", *native,
                            "Dispatch,GuestWork,GuestOther", d / "IndirectGuest.class"],
                           timeout=60, check=True)
            disassembly = subprocess.check_output([args.jdk / "bin/javap", "-c",
                                                   d / "IndirectGuest.class"], text=True)
            if "NativeCalls.invokeManaged:" not in disassembly or "NativeCalls.invoke:" in disassembly:
                raise RuntimeError("Module does not use exclusively managed dispatch")
        else:
            for name in ("Dispatch", "GuestWork", "GuestOther"):
                subprocess.run([*exporter, *native, name, d / f"{name}.class"],
                               timeout=60, check=True)
        subprocess.run([args.jdk / "bin/javac", "--release", "22", "-cp", d, "-d", d,
                        here / "IndirectGuestOracle.java",
                        runtime / "java22/air/runtime/NativeCalls.java",
                        runtime / "java/air/runtime/TaskContext.java",
                        runtime / "java/air/runtime/NativeMemory.java"],
                       timeout=60, check=True)
        subprocess.run([java, "--illegal-native-access=deny", "-Xverify:all", "-cp", d,
                        "IndirectGuestOracle", *(["IndirectGuest"] if args.module else [])],
                       timeout=60, check=True)


if __name__ == "__main__":
    main()
