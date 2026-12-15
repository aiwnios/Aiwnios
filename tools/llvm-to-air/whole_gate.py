#!/usr/bin/env python3
"""Build stock TinyCC's host tcc executable through AIR, with no C-codegen fallback.

Example:
    python3 whole_gate.py --converter 'python3 /abs/to/llvm_to_air_object.py'

The converter is trusted build tooling. It receives INPUT.ll OUTPUT.o as its
last two arguments. Both paths are absolute; its cwd is the disposable TinyCC
build. Return nonzero with a diagnostic for ANY unsupported input. Exit zero
requires a Linux host ELF relocatable object at OUTPUT.o with the definition
inventory of INPUT.ll. The audit checks provenance/coverage and names, not
machine-code equivalence. Without --converter this collects IR and fails.
The helper c2str and configure probes may use host codegen but do not enter
the linked compiler. The guest runtime (libtcc1.a) is not part of this target.
"""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import sys
import tempfile


SYMBOL = r'(?:"(?:[^"\\]|\\[0-9A-Fa-f]{2})+"|[-a-zA-Z$._0-9]+)'


class GateError(Exception):
    pass


def exec_checked(argv, **kwargs):
    try:
        return subprocess.run(argv, check=True, **kwargs)
    except FileNotFoundError as e:
        raise GateError(f"command unavailable: {argv[0]}") from e
    except subprocess.CalledProcessError as e:
        detail = e.stderr.strip() if isinstance(e.stderr, str) else ""
        raise GateError(f"{shlex.join(argv)} exited {e.returncode}"
                        + (f": {detail}" if detail else "")) from e


def save(path, data):
    path.write_text(json.dumps(data, indent=2) + "\n")


def output_of(args):
    if args.count("-o") != 1 or args.index("-o") == len(args) - 1:
        raise GateError("unexpected compiler invocation: expected one '-o output'")
    name = args[args.index("-o") + 1]
    if Path(name).name != name or name.startswith("-"):
        raise GateError(f"unexpected compiler output path: {name}")
    return name


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def ir_name(spelling):
    if not spelling.startswith('"'):
        return spelling
    return re.sub(r"\\([0-9A-Fa-f]{2})", lambda m: chr(int(m[1], 16)), spelling[1:-1])


def ir_definitions(path):
    functions, data, aliases, local = set(), set(), set(), set()
    for line in path.read_text().splitlines():
        if line.startswith("define "):
            m = re.match(rf"define (.*?)@({SYMBOL})\(", line)
            if not m:
                raise GateError(f"could not audit IR definition: {line}")
            name = ir_name(m[2])
            functions.add(name)
            if re.search(r"\b(?:private|internal)\b", m[1]):
                local.add(name)
        elif line.startswith("@"):
            m = re.match(rf"@({SYMBOL})\s*=\s*(.*)", line)
            if not m:
                raise GateError(f"could not audit IR global: {line}")
            name, rhs = ir_name(m[1]), m[2]
            # LLVM's private constants and llvm.* metadata can be anonymous in ELF.
            # Internal named data and all external definitions still need symbols.
            if name.startswith("llvm.") or re.match(r"(?:private|external|extern_weak)\b", rhs):
                continue
            if re.match(r"(?:.*? )?(?:alias|ifunc)\b", rhs):
                aliases.add(name)
            elif re.match(r"(?:.*? )?(?:global|constant)\b", rhs):
                data.add(name)
            else:
                raise GateError(f"could not classify IR global: {line}")
            if rhs.startswith("internal "):
                local.add(name)
    return functions, data, aliases, local


def audit(ir, obj, readelf):
    if not obj.is_file():
        raise GateError("converter returned success but did not produce an object")
    elf = exec_checked([readelf, "-hW", str(obj)], capture_output=True, text=True).stdout
    if not re.search(r"^\s*Type:\s+REL\b", elf, re.M):
        raise GateError("converter output is not ELF relocatable")
    triple = re.search(r'^target triple = "([^"]+)"', ir.read_text(), re.M)
    machine = {"x86_64": "Advanced Micro Devices X86-64", "aarch64": "AArch64",
               "riscv64": "RISC-V"}.get(triple[1].split("-")[0]) if triple else None
    if machine is None or not re.search(rf"^\s*Machine:\s+{re.escape(machine)}\s*$", elf, re.M):
        raise GateError(f"ELF machine disagrees with IR triple: {triple[1] if triple else '(missing)'}")
    symbols = exec_checked([readelf, "-Ws", str(obj)], capture_output=True, text=True).stdout
    funcs, data, aliases, local = ir_definitions(ir)
    defined = {}
    for line in symbols.splitlines():
        m = re.match(r"\s*\d+:\s+[0-9a-fA-F]+\s+(?:0x[0-9a-fA-F]+|\d+)\s+(\S+)\s+(\S+)\s+\S+\s+(\S+)\s+(\S+)", line)
        if m and m[3] != "UND" and m[1] not in {"FILE", "SECTION"}:
            defined[m[4]] = (m[1], m[2])
    expected = funcs | data | aliases
    got_funcs = {name for name, (typ, _) in defined.items() if typ == "FUNC"}
    bad_types = {name for name in funcs if name in defined and defined[name][0] != "FUNC"}
    bad_types |= {name for name in data if name in defined and defined[name][0] not in {"OBJECT", "TLS", "COMMON"}}
    wrong_scope = {name for name in expected & defined.keys() if (defined[name][1] == "LOCAL") != (name in local)}
    unexpected = (got_funcs - expected) | {name for name, (_, bind) in defined.items()
                                           if bind != "LOCAL" and name not in expected}
    errors = []
    for label, names in (("missing definitions", expected - defined.keys()),
                         ("unexpected definitions", unexpected),
                         ("wrong ELF symbol type", bad_types),
                         ("wrong ELF symbol binding", wrong_scope)):
        if names:
            errors.append(f"{label}: {', '.join(sorted(names))}")
    if errors:
        raise GateError("; ".join(errors))
    return {"functions": len(funcs), "data": len(data), "aliases": len(aliases)}


def compile_unit(state, args, name, record):
    inputs = [arg for arg in args if arg.endswith(".c") and not arg.startswith("-")]
    if len(inputs) != 1 or Path(inputs[0]).with_suffix(".o").name != name:
        raise GateError("unexpected compile command (expected one matching C source)")
    output = Path(name).resolve()
    output.unlink(missing_ok=True)
    ir = Path(state["units"]) / f"{name}.ll"
    argv = [state["clang"], *args]
    argv[argv.index("-c")] = "-S"
    argv[argv.index("-o") + 1] = str(ir)
    argv.extend(["-emit-llvm", f'-O{state["opt"]}', "-fno-vectorize",
                 "-fno-slp-vectorize", "-fno-discard-value-names"])
    record.update(source=inputs[0], llvm=argv, ir=str(ir))
    exec_checked(argv)
    if not state["converter"]:
        raise GateError("no AIR converter configured (use --converter); LLVM IR captured")
    with tempfile.TemporaryDirectory(prefix=f".{name}-", dir=state["units"]) as temp:
        candidate = Path(temp) / name
        command = [*state["converter"], str(ir), str(candidate)]
        record["converter"] = command
        conversion = subprocess.run(command, capture_output=True, text=True)
        if conversion.stdout.strip():
            record["converter_stdout"] = conversion.stdout
        if conversion.stderr.strip():
            record["converter_stderr"] = conversion.stderr
        if conversion.returncode:
            detail=conversion.stderr.strip()
            raise GateError(f"{shlex.join(command)} exited {conversion.returncode}"
                            + (f": {detail}" if detail else ""))
        record["symbols"] = audit(ir, candidate, state["readelf"])
        os.replace(candidate, output)
    record["sha256"] = digest(output)


def link(state, args, record):
    # Fixed stock Linux link shape. In particular no C source, arbitrary linker
    # scripts, response files or unexpected objects/archives can enter the link.
    if args[:4] != ["-o", "tcc", "tcc.o", "libtcc.a"] or any(
        flag not in {"-lm", "-ldl", "-lpthread", "-pthread", "-s", "-g"}
        for flag in args[4:]
    ):
        raise GateError(f"unexpected final link plan: {shlex.join(args)}")
    ar = state["ar"]
    members = exec_checked([ar, "t", "libtcc.a"], capture_output=True, text=True).stdout.splitlines()
    if not members or len(members) != len(set(members)):
        raise GateError("empty archive or duplicate archive members")
    ledger = Path(state["units"])
    objs = {"tcc.o", *members}
    compiled = {p.name[:-5] for p in ledger.glob("*.o.json")}
    if compiled != objs:
        raise GateError(f"link/compile object inventory mismatch: compile={sorted(compiled)}, link={sorted(objs)}")
    for name in sorted(objs):
        if not re.fullmatch(r"[a-zA-Z0-9_.-]+\.o", name):
            raise GateError(f"unexpected object name {name}")
        unit = json.loads((ledger / f"{name}.json").read_text())
        if unit.get("status") != "ok" or digest(Path(name)) != unit.get("sha256"):
            raise GateError(f"{name} has no matching successful AIR conversion")
        if name != "tcc.o":
            archived = exec_checked([ar, "p", "libtcc.a", name], capture_output=True).stdout
            if hashlib.sha256(archived).hexdigest() != unit["sha256"]:
                raise GateError(f"archive member differs from audited AIR object: {name}")
    record["audited_objects"] = sorted(objs)
    runtime = Path(__file__).with_name("c2air_float_runtime.c")
    native = ledger.parent / "air-float-runtime.o"
    exec_checked([state["clang"], "-O2", "-frounding-math", "-ffp-contract=off",
                  "-c", str(runtime), "-o", str(native)])
    record["runtime"] = {"source":str(runtime), "sha256":digest(native)}
    exec_checked([state["clang"], "-no-pie", *args, str(native), "-lm"])


def intercepted(state_path, args):
    state = json.loads(Path(state_path).read_text())
    # GNU make may query the driver without requesting an output.
    if args in (["--version"], ["-dumpmachine"], ["-dumpversion"]):
        exec_checked([state["clang"], *args])
        return 0
    name = output_of(args)
    record = {"original": [state["clang"], *args], "status": "failed"}
    try:
        if name == "c2str.exe" and sorted(args) == sorted(["-DC2STR", "conftest.c", "-o", "c2str.exe"]):
            exec_checked([state["clang"], *args])
        elif "-c" in args and name.endswith(".o"):
            compile_unit(state, args, name, record)
        elif name == "tcc":
            link(state, args, record)
        else:
            raise GateError(f"unexpected compiler command: {shlex.join(args)}")
        record["status"] = "ok"
        return 0
    except (GateError, OSError) as exc:
        record["error"] = str(exc)
        print(f"AIR gate [{name}]: {exc}", file=sys.stderr)
        return 1
    finally:
        save(Path(state["units"]) / f"{name}.json", record)


def build(options):
    source = options.source.resolve()
    out = options.out.resolve()
    script = Path(__file__).resolve()
    if sys.platform != "linux" or options.jobs < 1:
        raise GateError("supported host: Linux, with at least one make job")
    out.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="tinycc-", dir=out))
    units = work / "units"
    units.mkdir()
    src = work / "src"
    src.mkdir()
    revision = exec_checked(["git", "-C", str(source), "rev-parse", "HEAD"],
                            capture_output=True, text=True).stdout.strip()
    # Export only committed source. Never copy old outputs or mutate user's clone.
    archive = exec_checked(["git", "-C", str(source), "archive", revision],
                           capture_output=True).stdout
    exec_checked(["tar", "-xf", "-", "-C", str(src)], input=archive)
    state = {
        "clang": shutil.which(options.clang) or options.clang,
        "ar": shutil.which("ar") or "ar",
        "readelf": shutil.which("readelf") or "readelf",
        "converter": shlex.split(options.converter) if options.converter else [],
        "opt": options.opt,
        "units": str(units),
        "tinycc_revision": revision,
    }
    statefile = work / "gate.json"
    save(statefile, state)
    print(f"AIR gate: {work}", flush=True)
    env = {k: v for k, v in os.environ.items()
           if k not in {"CC", "CFLAGS", "CPPFLAGS", "LDFLAGS", "AR", "MAKEFLAGS", "MFLAGS"}}
    exec_checked(["./configure", f'--cc={state["clang"]}', "--enable-static"],
                 cwd=src, env=env)
    cc = shlex.join([sys.executable, str(script), "--internal-cc", str(statefile)])
    make_args = [f"CC={cc}", f'AR={state["ar"]}', "ONE_SOURCE=no", "tcc"]
    plan = exec_checked(["make", "-n", *make_args], cwd=src, env=env,
                        capture_output=True, text=True)
    (work / "make-plan.txt").write_text(plan.stdout)
    result = subprocess.run(["make", "-k", f"-j{options.jobs}", *make_args], cwd=src, env=env)
    rows = [json.loads(p.read_text()) for p in sorted(units.glob("*.o.json"))]
    passed = sum(row["status"] == "ok" for row in rows)
    linked = not result.returncode and (src / "tcc").is_file() and (units / "tcc.json").is_file()
    if not linked:
        (src / "tcc").unlink(missing_ok=True)
    save(work / "summary.json", {"linked": linked, "units_passed": passed,
                                 "units_attempted": len(rows), "units": rows})
    print(f"AIR gate: {passed}/{len(rows)} units passed; {'linked stock tcc' if linked else 'no tcc linked'}")
    return 0 if linked else 1


def main():
    if len(sys.argv) > 2 and sys.argv[1] == "--internal-cc":
        return intercepted(sys.argv[2], sys.argv[3:])
    parser = argparse.ArgumentParser(description=__doc__)
    root = Path(__file__).resolve().parent
    parser.add_argument("--source", type=Path, default=root / "tinycc")
    parser.add_argument("--out", type=Path, default=root / "build" / "whole-gate")
    parser.add_argument("--converter", help="quoted converter command; must generate an AIR object per TU")
    parser.add_argument("--clang", default="clang")
    parser.add_argument("--opt", choices=["0", "1", "2"], default="1")
    parser.add_argument("-j", "--jobs", type=int, default=min(4, os.cpu_count() or 1))
    return build(parser.parse_args())


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (GateError, OSError) as exc:
        print(f"AIR gate: {exc}", file=sys.stderr)
        sys.exit(1)
