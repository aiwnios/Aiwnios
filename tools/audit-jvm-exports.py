#!/usr/bin/env python3
"""Compare the bundled native HCRT ABI against the *live* HolyC compiler.

No native executable is used by this audit. Its only inputs are the tested
image, the JDK, and the repository's PromptOracle source. Optionally require
specific symbols (or every visible native symbol) to have a checked binding.
"""
import argparse
from collections import Counter, defaultdict
from pathlib import Path
import re
import subprocess
import tempfile
from zipfile import ZipFile

ROOT = Path(__file__).resolve().parents[1]
# These are explicitly distinguished from ordinary missing HolyC bodies.
# Neither native port I/O nor privileged CPU/TLS mutation is a JVM target.
HARDWARE = {"InU8", "InU16", "InU32", "OutU8", "OutU16", "OutU32", "SetFs", "SetGs",
            "CoreAPSethTask", "InitCPUs", "MPIntsInit", "MPSetProfilerInt", "SpawnCore"}


def carrier(field):
    _, depth, raw, *_ = field.split(":")
    if depth != "0":
        return "J"
    return {"-2": "V", "-1": "V", "10": "D"}.get(raw, "J")


def inventory(jar, jdk):
    with ZipFile(jar) as archive:
        version, *lines = archive.read("hcrt-functions.tsv").decode("ascii").splitlines()
        if version not in {"AIWNIOS-HCRT-FUNCTIONS-1", "AIWNIOS-HCRT-FUNCTIONS-2"}:
            raise ValueError("Unexpected HCRT function ABI")
        # Generated AIR classes live in the default package. Do not count
        # bridges, host adapters or the per-record initializer classes as code.
        owners = [name[:-6] for name in archive.namelist()
                  if re.fullmatch(r"[a-zA-Z_]\w*\.class", name)
                  and not re.fullmatch(r"HcrtInit[0-9a-f]+\.class", name)]
    output = subprocess.run([jdk / "bin/javap", "-s", "-public", "-cp", jar, *owners],
                            check=True, capture_output=True, text=True, timeout=60).stdout
    methods = defaultdict(set)
    owner = method = None
    for line in output.splitlines():
        if match := re.search(r"\bclass (\w+) ", line):
            owner = match[1]
        elif match := re.match(r"  public static strictfp \w+ (\w+)\(", line):
            method = match[1]
        elif method and (match := re.match(r"    descriptor: (\S+)", line)):
            methods[method].add((owner, match[1]))
            method = None
    return lines, methods


def live(jar, jdk, commands):
    with tempfile.TemporaryDirectory(prefix="aiwn-jvm-exports-") as work:
        source = ROOT / "tests/backend/jvm/prompt/PromptOracle.java"
        subprocess.run([jdk / "bin/javac", "--release", "24", "-cp", jar, "-d", work, source],
                       check=True, cwd=work, timeout=60)
        run = subprocess.run([jdk / "bin/java", "--illegal-native-access=deny", "-Xverify:all",
                              "-Dhcrt.verifyExports=true", "-cp", f"{work}:{jar}",
                              "aiwnios.runtime.PromptOracle", "--session"],
                             input=commands, capture_output=True, text=True, timeout=60,
                             cwd=work, env={"PATH": "", "LC_ALL": "C"})
        if run.returncode or not re.search(r"^session \d+ 0 51$", run.stdout, re.M):
            raise ValueError(f"JVM symbol smoke failed: {run.stdout[-1800:]} {run.stderr[-1500:]}")
        bindings = {}
        for line in run.stderr.splitlines():
            if line.startswith("hcrt-bound "):
                _, name, descriptor, defaults = line.split(" ")
                if name in bindings:
                    raise ValueError("Duplicate JVM binding: " + name)
                bindings[name] = descriptor, defaults
        if not bindings:
            raise ValueError("No JVM bindings observed")
        return bindings


def report(lines, methods, bindings):
    rows = {}
    for line in lines:
        name, flags, attrs, argc, executable, result, *args = line.split("\t")
        flags, attrs = int(flags), int(attrs)
        if name in rows or len(args) != int(argc):
            raise ValueError("Malformed native HCRT entry: " + line)
        descriptor = "(" + "".join(map(carrier, args)) + ")" + carrier(result)
        defaults = "".join(str(int(arg.split(":")[3]) & 1) for arg in args)
        # AIR's live command ABI transports even U0 with an ignored J.
        managed = descriptor.replace(")V", ")J")
        visibility = "private" if flags & 0x800000 else "public" if flags & 0x1000000 else "visible"
        if name in bindings:
            if bindings[name] != (managed, defaults):
                raise ValueError(f"{name}: wanted {managed} defaults={defaults}, got {bindings[name]}")
            status = "bound"
        elif visibility == "private":
            status = "private"
        elif name in HARDWARE or attrs & 0x100:
            status = "hardware-or-cpu-context"
        elif flags & 0x40000000 or executable != "1":
            status = "unresolved-native"
        elif attrs & 0x4000:
            status = "variadic-abi"
        elif any(int(a.split(":")[3]) & 8 for a in args):
            status = "callback-abi"
        elif attrs & 0x1000:
            status = "unmapped-intrinsic"
        elif any(d == descriptor for _, d in methods[name]):
            status = "class-only-needs-binding"
        elif methods[name]:
            status = "class-only-wrong-descriptor"
        else:
            status = "no-emitted-method"
        declared = ",".join(owner + "." + name + d for owner, d in sorted(methods[name])) or "-"
        rows[name] = (name, visibility, status, descriptor, bindings.get(name, ("-",))[0], declared,
                      result, ",".join(args) or "-")
    unknown = bindings.keys() - rows.keys()
    if unknown:
        raise ValueError(f"JVM binding(s) absent from native HCRT: {sorted(unknown)}")
    return rows


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("jar", type=Path)
    parser.add_argument("--jdk", type=Path, required=True)
    parser.add_argument("--output", type=Path, help="write the complete per-symbol TSV")
    parser.add_argument("--require", action="append", default=[], metavar="NAME")
    parser.add_argument("--strict", action="store_true", help="fail if any non-private HCRT symbol is unbound")
    args = parser.parse_args()
    jar, jdk = args.jar.resolve(), args.jdk.resolve()
    lines, methods = inventory(jar, jdk)
    bindings = live(jar, jdk, "SqrI64(7)+2;\n")
    rows = report(lines, methods, bindings)
    for visibility in ("all", "public", "visible", "private"):
        selected = [r for r in rows.values() if visibility == "all" or r[1] == visibility]
        print(f"{visibility}: {sum(r[2] == 'bound' for r in selected)}/{len(selected)} bound")
    present = [name for name in rows if methods[name]]
    print(f"{len(present)} native names occur in AIR method tables, "
          f"{sum(name not in bindings for name in present)} of those remain unbound.")
    for status, count in sorted(Counter(row[2] for row in rows.values()).items()):
        print(f"{status}: {count}")
    if args.output:
        with args.output.open("x", encoding="ascii") as output:
            print("name\tvisibility\tstatus\tnative_descriptor\tbound_descriptor\tair_methods\tresult\targuments", file=output)
            for row in sorted(rows.values()):
                print(*row, sep="\t", file=output)
    required = set(args.require)
    if args.strict:
        required.update(name for name, row in rows.items() if row[1] != "private")
    missing = sorted(required - bindings.keys())
    if missing:
        raise SystemExit(f"{len(missing)} required HCRT bindings missing: {', '.join(missing[:16])}")


if __name__ == "__main__":
    main()
