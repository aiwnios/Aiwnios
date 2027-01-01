#!/usr/bin/env python3
"""Exercise e2k stage 0, the self-hosted frontend, and both module loaders.

Usage: python3 check_frontend.py <aiwnios> [--hcrt /path/to/HCRT2.BIN]
AIWN_TEST_RUNNER may contain a QEMU wrapper command. The source checkout,
supplied executable and optional existing HCRT are always read-only.
"""
import argparse
import os
from pathlib import Path
import resource
import shlex
import shutil
import signal
import struct
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[3]
CASES = (
    "U0 Forbidden(){asm {NOP}}",
    "U0 Forbidden(){I64 reg x;}",
    "U0 Forbidden(){I64 noreg x;}",
    "U0 Forbidden(){I64 reg R0 x;}",
    "U0 Forbidden(){reg I64 x;}",
    "U0 Forbidden(){noreg I64 x;}",
    "U0 Forbidden(I64 reg x){}",
    "U0 Forbidden(reg I64 x){}",
    "U0 Forbidden(){I64 a,noreg b;}",
)
PROBE = r"""class ProbeFields { I64 reg; I64 noreg; };
I64 ProbeCalc(I64 x) {
  ProbeFields fields;
  fields.reg=x+2; fields.noreg=fields.reg+3;
  return fields.noreg+fields.reg;
}
if (ProbeCalc(12)!=31) ExitAiwnios(34);
"PASS: JIT fields\n";
ExitAiwnios(0);
"""
MODULE = r"""#include "Src/KernelA.HH"
I64 E2KProbe(I64 x,I64 a=7) {
  I64 n[3]; n[0]=x+1; n[1]=a; n[2]=9;
  return n[0]+n[1]+n[2];
}
if (E2KProbe(10)!=27) ExitAiwnios(49);
"PASS: AOT default argument\n";
"""


def run(where, *args, extra=None, rejected=False):
    env = dict(os.environ, AIWN_BLOCK_STRICT="1", AIWN_BLOCK_BACKEND="1",
               SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy")
    for option in ("AIWN_BOOT_OVERRIDE", "AIWN_DUMP_IR", "AIWN_DUMP_IR_FN"):
        env.pop(option, None)
    if extra:
        env.update(extra)
    result = subprocess.run([*runner, binary, *args], cwd=where, env=env,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            text=True, errors="replace", timeout=600)
    # Stage-0 ParseErr aborts before a guest handler exists. The self-hosted
    # compiler can catch this error and return status 0, so require its text.
    ok = (0, -signal.SIGABRT, 128 + signal.SIGABRT) if rejected else (0,)
    if result.returncode not in ok or (not rejected and any(
            x in result.stdout for x in ("ERROR:", "Unresolved Reference:",
                                        "AIR backend:", "ERR:"))):
        raise SystemExit(f"{args} status={result.returncode}:\n{result.stdout[-1800:]}")
    return result.stdout


def require(s, fragment):
    if fragment not in s:
        raise SystemExit(f"missing {fragment!r}:\n{s[-1300:]}")


def check_syntax(where, stage0):
    for case in CASES:
        if stage0:
            override = ("import U0 ExitAiwnios(I64i code);\n" +
                        case.replace("I64 ", "I64i ") + "\nExitAiwnios(84);")
            out = run(where, "-db", extra={"AIWN_BOOT_OVERRIDE": override},
                      rejected=True)
        else:
            (where / "Bad.HC").write_text(case + "\nExitAiwnios(84);\n")
            out = run(where, "-dFc", "Bad.HC", rejected=True)
        kind = "Inline assembly is" if "asm" in case else "Explicit reg/noreg variables are"
        require(out, f"{kind} unavailable on e2k")
    print(f"PASS: {'stage-0' if stage0 else 'self-hosted'} rejected {len(CASES)} unsupported forms",
          flush=True)


def check_thin(where):
    fixture = (ROOT / "tests/backend/thin_cir_bootstrap.HC").read_text()
    for legacy in ("0", "1"):
        out = run(where, "-db",
                  extra=dict(AIWN_BOOT_OVERRIDE=fixture, AIWN_DUMP_IR="1",
                             AIWN_DUMP_IR_FN="ThinValue", AIWN_CIR_LEGACY_OPT=legacy))
        for token in ("FN[ThinValue]", "I64:3\n", "I64:7\n", "FRAME("):
            require(out, token)
        if "I64:10\n" in out or "IREG(" in out:
            raise SystemExit(f"e2k legacy={legacy} did not force thin CIR:\n{out}")
    print("PASS: thin CIR forced under both legacy option settings", flush=True)


def extend_module(image, name):
    """Add data records only. Leave machine code and initializer offsets intact."""
    patch, size = struct.unpack_from("<QQ", image, 16)
    if size < len(image) and len(image) >= size + 24:
        magic, jcnt, jrec = struct.unpack_from("<QQQ", image, len(image) - 24)
        if magic == 0x31464C544A524941 and size + jcnt * jrec + 24 == len(image):
            image = image[:size]
    if image[2:8] != b"\x0c\x00E2K\x00" or size != len(image) or not 32 <= patch < size:
        raise SystemExit("not a page-aligned E2K image")
    pad = (-patch) & 7
    site = patch + pad - 32
    symbol = name.encode() + b"\0"
    # IET_REL32_EXPORT, ordinary IMM_I64 import, and alternating 4-aligned
    # [upper-32 LE, lower-32 LE] internal (35) and external (34) literals.
    records = (struct.pack("<BI", 16, site) + symbol +
               struct.pack("<BIi", 11, site + 16, -3) + symbol +
               struct.pack("<BIi", 35, site + 4, site + 31) + b"\0" +
               struct.pack("<BIi", 34, site + 28, -12) + symbol +
               struct.pack("<BIi", 34, site + 36, 7) + symbol +
               struct.pack("<BIi", 35, site + 44, site + 1) + b"\0" +
               # Absolute sites are U32; DATA_HEAP includes initial bytes
               # then one U32-site/I32-offset pair per reference.
               struct.pack("<BIBI", 20, 1, 0, site + 56) +
               struct.pack("<BIBQ", 23, 2, 0, 8) + b"abcdefgh" +
               struct.pack("<IiIi", site + 64, 0, site + 72, 3) +
               struct.pack("<BIBi", 21, 2, 0, 24) +
               struct.pack("<IiIi", site + 96, 0, site + 104, 5) +
               struct.pack("<BIi", 35, site + 84, site + 5) + b"\0")
    body = image[:patch] + bytes(pad + 112)
    out = bytearray(body + records + image[patch:])
    struct.pack_into("<QQ", out, 16, len(body), len(out))
    struct.pack_into("<Q", out, patch + pad + 56, site + 27)
    return out


def check_selfhost(where):
    shutil.copytree(ROOT / "Src", where / "Src",
                    ignore=shutil.ignore_patterns("STAGE1.HC", "*.BIN", "*.BIN.Z"))
    for name in ("Doc", "God"):
        if (ROOT / name).is_dir():
            (where / name).symlink_to(ROOT / name, target_is_directory=True)
    hcrt = where / "HCRT2.BIN"
    if args.hcrt:
        shutil.copyfile(args.hcrt, hcrt)
    else:
        require(run(where, "-db"), "Errs:0")
    image = hcrt.read_bytes()
    (where / "Probe.HC").write_text(PROBE)
    require(run(where, "-dFc", "Probe.HC"), "PASS: JIT fields")
    (where / "Module.HC").write_text(MODULE)
    (where / "Build.HC").write_text('Cmp("Module.HC",NULL,"Module.BIN"); ExitAiwnios(0);\n')
    (where / "Load.HC").write_text('if (!Load("Module.BIN")) ExitAiwnios(36);\n'
                                   'ExitAiwnios(0);\n')
    require(run(where, "-dFc", "Build.HC"), "Errs:0")
    require(run(where, "-dFc", "Load.HC"), "PASS: AOT default argument")
    print("PASS: JIT members, AOT compile and reload in a fresh process", flush=True)
    check_syntax(where, False)
    hcrt.write_bytes(extend_module(image, "E2kCHostReloc"))
    # Keep the real module's IET_MAIN after the synthetic mix. Success
    # requires LoadPass2 to consume those records as precisely as LoadPass1.
    module = (where / "Module.BIN").read_bytes()
    (where / "TestReloc.BIN").write_bytes(extend_module(module, "E2kHCReloc"))
    shutil.copyfile(ROOT / "tests/backend/e2k/reloc.HC", where / "Reloc.HC")
    output = run(where, "-dFc", "Reloc.HC")
    require(output, "PASS: AOT default argument")
    require(output, "PASS: split literals C+HC")
    print("PASS: mixed relocations in C and HolyC loaders", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("--hcrt", type=Path, help="reuse a previously built matching E2K image")
    args = parser.parse_args()
    binary = args.binary.resolve(strict=True)
    runner = shlex.split(os.environ.get("AIWN_TEST_RUNNER", ""))
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    with tempfile.TemporaryDirectory(prefix="aiwn-e2k-frontend-") as work:
        where = Path(work)
        check_thin(where)
        check_syntax(where, True)
        check_selfhost(where)
