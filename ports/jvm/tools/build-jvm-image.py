#!/usr/bin/env python3
"""Build a self-contained, tested Aiwnios JVM boot image."""
import argparse
import os
from pathlib import Path
import shlex
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[3]
FLAGS = (
    "--heap", "--tables", "--strings", "--task-init", "--compiler-tables",
    "--compiler-init", "--keyboard", "--mouse", "--second-task", "--kmain",
)
MODES = {
    "desktop": (("--graphics", "--doldoc", "--welcome", "--guest-shell"), None),
    "editor": (("--graphics", "--doldoc"), "--guest-desktop-doldoc"),
    "prompt": (("--prompt", "--terminal"), "--prompt"),
}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--native", required=True, type=Path,
                        help="native Aiwnios executable with AIWN_JVM_HCRT_PROBE=ON")
    parser.add_argument("--jdk", required=True, type=Path, help="JDK home (24 or newer)")
    parser.add_argument("--output", required=True, type=Path, help="new .jar path")
    parser.add_argument("--mode", choices=MODES, default="desktop")
    args = parser.parse_args()
    native, jdk, output = (p.absolute() for p in (args.native, args.jdk, args.output))
    for executable in (native, jdk / "bin/java", jdk / "bin/javac"):
        if not executable.is_file() or not os.access(executable, os.X_OK):
            parser.error(f"not an executable: {executable}")
    if output.suffix != ".jar" or not output.parent.is_dir():
        parser.error("--output must be a .jar inside an existing directory")
    if os.path.lexists(output):
        parser.error(f"refusing to overwrite {output}")
    flags, launch = MODES[args.mode]
    result = subprocess.run(
        [sys.executable, "-m", "ports.jvm.tools.bootstrap", "--run", native,
         "--jdk", jdk, *FLAGS, *flags, "--bundle", output],
        cwd=ROOT, check=False,
    )
    if result.returncode:
        return result.returncode
    command = [jdk / "bin/java", "--illegal-native-access=deny", "-Xverify:all", "-jar", output]
    if launch:
        command.append(launch)
    print("Run:", shlex.join(map(str, command)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
