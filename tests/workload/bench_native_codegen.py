#!/usr/bin/env python3
"""Compare native HolyC JIT backends with the same checksum-checked workloads."""
import argparse
import json
from pathlib import Path
import re
import shutil
import statistics
import subprocess
import tempfile
import time

ROOT = Path(__file__).resolve().parents[2]
LO, HI = -16, 47
OMIT = {5, 19}
DEFAULT = 0x923
ITERATIONS = 4_000_000


def weight(i):
    return ((i * 131 + 8329) ^ (i * 71 + 6029)) & 65535


def dense_source():
    cases = "".join(f"    case {i}: return {weight(i)};\n"
                    for i in range(LO, HI + 1) if i not in OMIT)
    return (f"I64 BenchDense(I64 i) {{\n  switch(i) {{\n{cases}"
            f"    default: return {DEFAULT};\n  }}\n  return -1;\n}}\n")


def checksum():
    table = [weight(i) if i not in OMIT else DEFAULT for i in range(LO, HI + 1)]
    x, total = 123, 0
    for _ in range(ITERATIONS):
        x = (x * 1664525 + 1013904223) & 0xFFFFFFFF
        total += table[(x >> 24) & 63]
    return total


def test_source(want):
    probes = [LO, HI, LO - 1, HI + 1, -0x8000000000000000, 0x7FFFFFFFFFFFFFFF, LO + (1 << 32),
              HI - (1 << 32), *sorted(OMIT)]
    checks = ""
    for i in probes:
        value = weight(i) if LO <= i <= HI and i not in OMIT else DEFAULT
        arg = "I64_MIN" if i == -0x8000000000000000 else str(i)
        checks += f"  if (BenchDense({arg})!={value}) return FALSE;\n"
    unbounded = "".join(f"    case {i}: return {weight(i)};\n" for i in range(16))
    checks += "".join(f"  if (BenchUnbounded({i})!={weight(i)}) return FALSE;\n" for i in range(16))
    return f"""
F64 compile_start=tS;
#include "dense.HC";
#include "CompileBatch.HC";
"NATIVE_BENCH_COMPILE %5.6f\\n",tS-compile_start;

I64 BenchUnbounded(I64 i)
{{
  switch [i] {{
{unbounded}  }}
  return -1;
}}

Bool CheckDispatch()
{{
{checks}  return TRUE;
}}

U0 RunDense()
{{
  I64 n,i;
  U64 x,sum;
  F64 t;
  if (!CheckDispatch) ExitAiwnios(2);
  for (n=0;n<6;n++) {{
    sum=0;
    x=123;
    t=tS;
    for (i=0;i<{ITERATIONS};i++) {{
      x=(x*1664525+1013904223)&0xFFFFFFFF;
      sum+=BenchDense(((x>>24)&63)-16);
    }}
    "NATIVE_BENCH_DENSE %d %d %5.6f\\n",n,sum,tS-t;
    if (sum!={want}) ExitAiwnios(3);
  }}
}}
RunDense;
ExitAiwnios;
"""


def run(backend, label, timeout, folder, want, disassemble):
    backend = backend.resolve()
    with tempfile.TemporaryDirectory(prefix="aiwn-native-codegen-") as tmp:
        drive = Path(tmp)
        for name in ("Src", "God", "Doc"):
            (drive / name).symlink_to(ROOT / name, target_is_directory=True)
        for name in ("HCRT2.BIN", "HCRT2.DBG.Z"):
            shutil.copyfile(backend / name, drive / name)
        (drive / "dense.HC").write_text(dense_source())
        (drive / "CompileBatch.HC").write_text("\n".join(
            f"U64 NativeCompile{i}(U64 x) {{if(x&{1+i%7}) return x*{i+13}; return x+{i};}}"
            for i in range(400)) + "\n")
        test = drive / "benchmark.HC"
        test.write_text(test_source(want))
        start = time.perf_counter()
        proc = subprocess.run([backend / "aiwnios", "-c", "-t", drive, test.name],
                              capture_output=True, timeout=timeout)
        wall_ms = (time.perf_counter() - start) * 1000
        log = proc.stdout.decode("utf-8", "replace") + proc.stderr.decode("utf-8", "replace")
        (folder / f"{label}.log").write_text(log)
        compiled = re.findall(r"NATIVE_BENCH_COMPILE ([0-9.]+)", log)
        rows = re.findall(r"NATIVE_BENCH_DENSE (\d+) (\d+) ([0-9.]+)", log)
        if proc.returncode or len(rows) != 6 or len(compiled) != 1 or any(
                int(i) != n or int(val) != want or float(sec) <= 0
                for n, (i, val, sec) in enumerate(rows)):
            raise RuntimeError(f"Native benchmark failed: {label}; see {folder / (label + '.log')}")
        if disassemble:
            (drive / "disassemble.HC").write_text('#include "dense.HC";\nUf("BenchDense");\nExitAiwnios;\n')
            d = subprocess.run([backend / "aiwnios", "-c", "-t", drive, "disassemble.HC"],
                               capture_output=True, timeout=timeout)
            (folder / f"{label}-native.asm").write_bytes(d.stdout + d.stderr)
        samples = [round(1000 * float(r[2]), 3) for r in rows]
        return dict(label=label, checksum=want, wall_ms=round(wall_ms, 2),
                    compile_400_ms=round(1000 * float(compiled[0]), 3),
                    dense_ms=samples, dense_warm_median_ms=statistics.median(samples[1:]))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--backend", action="append", required=True, metavar="NAME=BUILD_DIR",
                        help="Directory holding aiwnios, HCRT2.BIN and HCRT2.DBG.Z")
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--repeat", type=int, default=5)
    parser.add_argument("--timeout", type=int, default=45)
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    backends = []
    for arg in args.backend:
        label, sep, where = arg.partition("=")
        if not sep or not re.fullmatch(r"[a-zA-Z0-9_-]+", label):
            parser.error("--backend must be NAME=BUILD_DIR")
        backends.append((label, Path(where)))
    want = checksum()
    with (args.out / "results.jsonl").open("w") as log:
        for i in range(args.repeat):
            order = backends if i % 2 == 0 else list(reversed(backends))
            for label, backend in order:
                row = run(backend, f"{label}-{i+1}", args.timeout, args.out, want, not i)
                row["trial"] = i + 1
                print(json.dumps(row), file=log, flush=True)
                print(json.dumps(row), flush=True)


if __name__ == "__main__":
    main()
