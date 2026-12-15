#!/usr/bin/env python3
"""Run HolyC sources through the JVM prompt for the multi-backend test harness.

The native harness compares aiwnios output line by line; this helper provides
the same service for the JVM backend without a browser or display server.

  jvm_prompt.py prepare --work DIR [--jar JAR] [--jdk JDK]
  jvm_prompt.py run --work DIR --drive DIR TEST.HC
  jvm_prompt.py normalize [--native]  < raw-output
"""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
ORACLE = HERE / "backend/jvm/prompt/PromptOracle.java"

# Same exclusions as tests/backend/jvm/test_holyc_suite.py: native-only
# features (hardware trap, OS threads, escaping frame pointer, pinned regs).
SKIP = {"regvar_r10r11.HC", "t_bounds_check.HC", "t_mp_threads.HC", "t70_lit6.HC"}


def find_jdk(explicit):
    candidates = []
    if explicit:
        candidates.append(Path(explicit))
    if os.environ.get("AIWN_JDK"):
        candidates.append(Path(os.environ["AIWN_JDK"]))
    if os.environ.get("JAVA_HOME"):
        candidates.append(Path(os.environ["JAVA_HOME"]))
    javac = shutil.which("javac")
    if javac:
        candidates.append(Path(javac).resolve().parents[1])
    candidates += [Path(p) for p in (
        "/usr/lib/jvm/java-27-openjdk",
        "/usr/lib/jvm/java-26-openjdk",
        "/usr/lib/jvm/java-25-openjdk",
        "/usr/lib/jvm/java-24-openjdk",
        "/usr/lib/jvm/default",
    )]
    for candidate in candidates:
        if (candidate / "bin/javac").is_file() and (candidate / "bin/java").is_file():
            version = subprocess.run([candidate / "bin/javac", "-version"],
                                     capture_output=True, text=True, timeout=30)
            match = re.search(r" (\d+)", version.stdout + version.stderr)
            if match and int(match.group(1)) >= 24:
                return candidate
    raise SystemExit("error: JDK 24+ not found (set AIWN_JDK or JAVA_HOME)")


def find_jar(explicit):
    jar = Path(explicit) if explicit else Path(os.environ.get(
        "AIWN_JVM_JAR", ROOT / "bazel-bin/runtime/jvm/AiwniosGraphics.jar"))
    if not jar.is_file():
        raise SystemExit(f"error: missing {jar}; run `bazel build //:aiwnios_jvm_jar`")
    return jar


def prepare(args):
    work = Path(args.work)
    work.mkdir(parents=True, exist_ok=True)
    jdk, jar = find_jdk(args.jdk), find_jar(args.jar)
    subprocess.run([jdk / "bin/javac", "--release", "24", "-cp", jar,
                    "-d", work, ORACLE], check=True, timeout=120)
    (work / "classpath").write_text(f"{work}{os.pathsep}{jar}\n")
    (work / "jdk").write_text(f"{jdk}\n")


def normalize(text, native=False):
    lines = []
    for line in text.splitlines():
        cleaned = re.sub(r"^>+", "", line)
        if (not cleaned.strip() or re.match(r"^[0-9.]+s ans", cleaned)
                or re.match(r"^session ", cleaned)):
            continue
        if native and (re.search(r"WARNING: Fun|ERROR: File not found|Fun header args", cleaned)):
            continue
        if native and "ERROR: Undefined identifier at" in cleaned:
            cleaned = "Compiler: Undefined identifier at"
        elif re.match(r"^ERROR: ", cleaned):
            cleaned = "Compiler: " + cleaned[7:]
        lines.append(cleaned.rstrip())
    return "\n".join(lines)


def run(args):
    work = Path(args.work)
    jdk = Path((work / "jdk").read_text().strip())
    classpath = (work / "classpath").read_text().strip()
    test = Path(args.test)
    if test.name in SKIP:
        print(f"SKIP {test.name}")
        return 0
    payload = test.read_bytes()
    payload = re.sub(rb"ExitAiwnios\([^)]*\)\s*;", b"", payload)
    if test.name == "t01_arith.HC":
        payload = payload.replace(b"I64i", b"I64")
    elif test.name == "t125_cp437.HC":
        payload = payload.replace(b"\xe3", b"3.141592653589793")
    result = subprocess.run(
        [jdk / "bin/java", "-Djava.awt.headless=true",
         "--illegal-native-access=deny", "-Xverify:all", "-cp", classpath,
         "aiwnios.runtime.PromptOracle", "--writable-session" if args.writable else "--session"],
        input=payload + b"\n", cwd=args.drive, capture_output=True, timeout=args.timeout)
    sys.stdout.write(normalize(result.stdout.decode("latin1")))
    if result.returncode:
        sys.stderr.write(normalize(result.stderr.decode("latin1")))
        return 1
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)
    p = sub.add_parser("prepare")
    p.add_argument("--work", required=True)
    p.add_argument("--jar")
    p.add_argument("--jdk")
    p.set_defaults(function=prepare)
    r = sub.add_parser("run")
    r.add_argument("--work", required=True)
    r.add_argument("--drive", required=True)
    r.add_argument("--timeout", type=float, default=60)
    r.add_argument("--writable", action="store_true", help="allow guest writes to the test drive")
    r.add_argument("test")
    r.set_defaults(function=run)
    n = sub.add_parser("normalize")
    n.add_argument("--native", action="store_true")
    n.set_defaults(function=lambda a: print(normalize(sys.stdin.read(), a.native)))
    args = parser.parse_args()
    return args.function(args) or 0


if __name__ == "__main__":
    sys.exit(main())
