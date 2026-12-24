"""Export real HolyC record layout at image-build time, with no native addresses."""
import os
from pathlib import Path
import re
import subprocess

from . import BOOT, NATIVE
RESOURCE = "kernel-types.tsv"

def export_functions(work, lines):
    """Describe the entries visible to HashFind, not just public source declarations.
    name, hash flags, function flags, argc, has-target, return, args...
    type = class:stars:raw[:member-flags:has-zero-default].
    """
    helpers = {b"JVMTypeOracle", b"JVMConstOracle", b"JVMAllTypes",
               b"JVMInspectType", b"JVMInspectFunctions"}
    name = rb"[A-Za-z_][A-Za-z_0-9]*"
    result = name + rb":[0-9]+:-?[0-9]+"
    argument = result + rb":[0-9]+:[01]:(?:-?[0-9]+|-)"
    functions = {}
    for line in lines:
        if not line.startswith(b"hcrt-fn "):
            continue
        _, symbol, flags, attrs, argc, target, ret, *args = line.split()
        if symbol in helpers:
            continue
        if (not re.fullmatch(name, symbol) or symbol in functions or
                not flags.isdigit() or not attrs.isdigit() or target not in (b"0", b"1") or
                int(argc) != len(args) or not re.fullmatch(result, ret) or
                any(not re.fullmatch(argument, a) for a in args)):
            raise ValueError(f"Bad native function metadata: {line!r}")
        functions[symbol] = b"\t".join((symbol, flags, attrs, argc, target, ret, *args))
    if not {b"Mat4x4IdentEqu", b"GrCircle", b"Fs", b"SqrI64"} <= functions.keys():
        raise ValueError("Incomplete native HCRT function inventory")
    (work / "hcrt-functions.tsv").write_bytes(b"AIWNIOS-HCRT-FUNCTIONS-2\n" +
            b"\n".join(functions[k] for k in sorted(functions)) + b"\n")
    return functions


def export_string_defaults(work, lines, functions):
    """Short printable string-literal default arguments of HCRT pointer params.

    Non-null pointer defaults cannot cross the native/JVM address boundary, so
    hcrt-functions.tsv leaves them as '-'. Projected HcrtKernel bodies need the
    literal text to reproduce call sites such as Dir() -> Dir(".",FALSE).
    """
    rows = {}
    for line in lines:
        if not line.startswith(b"hcrt-dft-str "):
            continue
        parts = line.split(b" ", 3)
        if len(parts) != 4 or not parts[2].isdigit() or not parts[3]:
            raise ValueError(f"Bad native string default: {line!r}")
        name, index, text = parts[1], int(parts[2]), parts[3]
        if (name not in functions or index >= len(functions[name].split(b"\t")) - 6
                or (name, index) in rows or len(text) > 255
                or any(b < 0x20 or b > 0x7E for b in text)):
            raise ValueError(f"Invalid native string default: {line!r}")
        rows[(name, index)] = text
    (work / "hcrt-string-defaults.tsv").write_bytes(
        b"AIWNIOS-HCRT-STRING-DEFAULTS-1\n" +
        b"".join(name + b"\t" + str(index).encode("ascii") + b"\t" + text + b"\n"
                for (name, index), text in sorted(rows.items())))
    return rows


def export(work, binary, boot):
    stage = work / "native-type-oracle"
    stage.mkdir()
    for name in ("Src", "Doc", "God", "HCRT2.BIN", "HCRT2.DBG.Z"):
        (stage / name).symlink_to((boot / name).resolve())
    # JVMConstOracle copies scalar literals only. For the HCRT window,
    # scan-code, signed minimum and raster flag families, ask the compiler for
    # their evaluated integers, not the host language or a second parser.
    header = (boot / "Src/KernelA.HH").read_bytes()
    names = re.findall(rb"(?m)^#define[ \t]+((?:WIG|SCF|ROP)_[A-Z0-9_]+|I(?:8|16|32|64)_MIN|GR_Z_ALL|GR_SCALE|TEXT_ROWS|TEXT_COLS)[ \t]+", header)
    computed = b"".join(b'"literal ' + name + b' %d\\n",' + name + b';\n' for name in sorted(set(names)))
    oracle = (NATIVE / "KernelTypeOracle.HC").read_bytes()
    (stage / "KernelTypeOracle.HC").write_bytes(oracle.replace(b"// JVM_COMPUTED_CONSTANTS", computed))
    env = {k: v for k, v in os.environ.items() if not k.startswith("AIWN_")}
    env.update(SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy",
               AIWN_BLOCK_BACKEND="1", AIWN_BLOCK_STRICT="1")
    run = subprocess.run([binary, "-F", "-dc", "KernelTypeOracle.HC"], cwd=stage,
                         stdin=subprocess.DEVNULL, capture_output=True, env=env, timeout=30)
    if run.returncode:
        raise ValueError(f"Native JVM type oracle failed: {run.stdout[-1500:]!r} {run.stderr[-1500:]!r}")
    functions = export_functions(work, run.stdout.splitlines())
    export_string_defaults(work, run.stdout.splitlines(), functions)
    sources = {}
    pattern = rb"hcrt-src ([A-Za-z_]\w*) FL:(?:[A-Za-z]:|::)/Src/([A-Za-z_][A-Za-z0-9_]*\.(?:HC|HH)),(\d+)"
    for line in run.stdout.splitlines():
        match = re.fullmatch(pattern, line)
        if match and match[1] in functions:
            sources[match[1]] = (match[2], match[3])
    (work / "hcrt-sources.tsv").write_bytes(
        b"\n".join(b"\t".join((name, *sources[name])) for name in sorted(sources)) + b"\n")
    rows = []
    identifiers = re.compile(rb"[A-Za-z_][A-Za-z_0-9]*|-")
    literal_names = re.compile(rb"[A-Za-z_\x80-\xff][A-Za-z_0-9\x80-\xff]{0,143}")
    literal_values = re.compile(rb"[+-]?(?:0[xX][A-Fa-f0-9]{1,16}|[0-9]{1,20})|\(0[xX][A-Fa-f0-9]{1,16}\(F64\)\)")
    numbers = re.compile(rb"-?[0-9]+")
    indexes = {b"record": (6, (1, 5)), b"member": (11, (1, 2, 3)), b"dim": (5, (1, 2))}
    for line in run.stdout.splitlines():
        p = line.split()
        if not p:
            continue
        if p[0] == b"literal":
            if len(p) == 3 and literal_names.fullmatch(p[1]) and literal_values.fullmatch(p[2]):
                # Preserve guest source bytes while keeping the image resource ASCII.
                rows.append(p if p[1].isascii() else [b"literal-bytes",p[1].hex().encode("ascii"),p[2]])
            continue
        if p[0] == b"callback":
            t = rb"[A-Za-z_]\w*:[0-4]:-?[0-9]+"
            if (len(p) < 5 or not p[3].isdigit() or len(p) != 5+int(p[3]) or
                    not all(identifiers.fullmatch(v) for v in p[1:3]) or
                    not re.fullmatch(t, p[4]) or
                    not all(re.fullmatch(t+rb":[0-9]+", arg) for arg in p[5:])):
                raise ValueError(f"Bad native callback metadata: {line!r}")
            rows.append(p)
            continue
        if p[0] not in indexes:
            continue
        count, names = indexes[p[0]]
        if len(p) != count or any(not (identifiers if i in names else numbers).fullmatch(x)
                                  for i, x in enumerate(p[1:], 1)):
            raise ValueError(f"Unexpected native class metadata: {line!r}")
        rows.append(p)
    records = {p[1] for p in rows if p[0] == b"record"}
    if not {b"CTask", b"CDC", b"CDoc"} <= records:
        raise ValueError("Kernel type oracle missed required public runtime classes")
    # Keep per-class declaration order for genuine MemberAdd linked/tree order.
    # Hash bucket enumeration order is not meaningful.
    rows.sort(key=lambda p: p[1])
    (work / RESOURCE).write_bytes(b"AIWNIOS-KERNEL-TYPES-1\n" + b"\n".join(b"\t".join(p) for p in rows) + b"\n")
    # Link Cmp's AOT side output against the ABI from this native image.
    import sys
    subprocess.run([sys.executable,Path(__file__).with_name("auto_hcrt.py"),binary,boot,work],
                   check=True,timeout=180,env=env)


def compile_guest(work, binary, boot, root):
    import sys
    imports = {
        "HashFind": "HolyCLoop.HashFind:(JJJJ)J",
        "PrsClassNew": "HolyCLoop.PrsClassNew:()J",
        "PrsFunNew": "HolyCLoop.PrsFunNew:()J",
        "HashAdd": "HolyCLoop.HashAdd:(JJ)V",
        "MemberLstNew": "HolyCLoop.MemberLstNew:(J)J",
        "MemberAdd": "HolyCLoop.MemberAdd:(JJJJ)V",
        "MemberFind": "HolyCLoop.MemberFind:(JJ)J",
        "StrNew": "aiwnios/runtime/GuestStrings.strNew:(JJ)J",
        "CAlloc": "aiwnios/runtime/DataHeap.calloc:(JJ)J",
        "UnixNow": "aiwnios/runtime/GuestHostIO.unixNow:()J",
    }
    methods = ["JvmKernelDeclareType", "JvmKernelScalar", "JvmKernelAddMember",
               "JvmKernelAddDim", "JvmKernelFirstDim", "JvmKernelSetBase",
               "JvmKernelCallback", "JvmKernelCallbackArg", "JvmKernelInspectMember", "JvmKernelBindLiteral"]
    # Use the guest's YearStartDate in the high word of CDate for the Unix epoch.
    def body(unit, start):
        src = (boot / "Src" / unit).read_bytes()
        first = src.index(start)
        return src[first:src.index(b"\n}", first) + 2] + b"\n"
    guest = work / "KernelTypes.HC"
    date = body("KDate.HC", b"CDate Unix2CDate(")
    if date.count(b'Str2Date("1/1/1970")') != 1:
        raise ValueError("Unexpected Unix2CDate epoch")
    guest.write_bytes(body("KDate.HC", b"I64 YearStartDate(")
                      + date.replace(b'Str2Date("1/1/1970")', b'(YearStartDate(1970)<<32)')
                      + body("KDate.HC", b"CDate Now(")
                      + (BOOT / "prompt/KernelTypes.HC").read_bytes())
    methods += ["YearStartDate", "Unix2CDate", "Now"]
    args = [sys.executable, root / "ports/jvm/tools/holyc-to-jvm.py", "--module", "--unsafe",
            "--data-import", "cmp=aiwnios/runtime/HolyCLexHost.cmp:()J"]
    for name, binding in imports.items():
        args.extend(("--import", f"{name}={binding}"))
    subprocess.run([*args, binary, boot, guest, ",".join(methods),
                    work / "HolyCKernelTypes.class"], check=True, timeout=60)
