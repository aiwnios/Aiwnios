#!/usr/bin/env python3
"""Compare standalone CLIF-to-Wasm exports with HolyC execution and a host oracle."""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

from bench_native_codegen import DEFAULT, HI, LO, OMIT, ROOT, dense_source, weight

NODE_CHECK = r"""
const assert = require('node:assert/strict');
const fs = require('node:fs');
const module_ = new WebAssembly.Module(fs.readFileSync(process.argv[1]));
assert.deepEqual(WebAssembly.Module.imports(module_), []);
const { run } = new WebAssembly.Instance(module_).exports;
for (const [args, expected] of JSON.parse(process.argv[2])) {
    assert.equal(run(...args.map(BigInt)), BigInt(expected), args.join(', '));
}
"""


def export(build, drive, name, source, selector, cases=None, native_marker=None):
    if not source.endswith("\n"):
        source += "\n"
    (drive / f"{name}.HC").write_text(source + "ExitAiwnios;\n")
    artifact = drive / f"{name}.wasm"
    env = dict(os.environ, AIWN_CL_WASM_FUNCTION=selector, AIWN_CL_WASM_OUTPUT=str(artifact))
    proc = subprocess.run(
        [build / "aiwnios", "-c", "-t", drive, f"{name}.HC"], env=env,
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace", timeout=15,
    )
    if proc.returncode:
        raise RuntimeError(proc.stdout[-4000:])
    if native_marker and native_marker not in proc.stdout:
        raise RuntimeError(proc.stdout[-4000:])
    if cases is None:
        if artifact.exists() or f"Cranelift WASM export rejected {selector}:" not in proc.stdout:
            raise RuntimeError("expected an explicit rejection without an artifact\n" + proc.stdout[-2000:])
    else:
        if not artifact.is_file() or proc.stdout.count(f"Cranelift WASM exported {selector}\n") != 1:
            raise RuntimeError(proc.stdout[-4000:])
        # Strings preserve 64-bit values through JSON/JS's Number boundary.
        exact_cases = [(list(map(str, args)), str(expected)) for args, expected in cases]
        subprocess.run(["node", "-e", NODE_CHECK, artifact, json.dumps(exact_cases)], check=True)
    print(f"{name}: {'rejected as expected' if cases is None else f'{len(cases)} vectors, {artifact.stat().st_size} bytes'}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build_dir", type=Path)
    parser.add_argument("--out", type=Path, help="copy verified WASM files here")
    args = parser.parse_args()
    build = args.build_dir.resolve()
    with tempfile.TemporaryDirectory(prefix="aiwn-cranelift-wasm-export-") as tmp:
        drive = Path(tmp)
        for name in ("Src", "God", "Doc"):
            (drive / name).symlink_to(ROOT / name, target_is_directory=True)
        for name in ("HCRT2.BIN", "HCRT2.DBG.Z"):
            shutil.copyfile(build / name, drive / name)

        values = [*range(LO - 1, HI + 2), -(1 << 63), (1 << 63) - 1, LO + (1 << 32), HI - (1 << 32)]
        dense = [([i], weight(i) if LO <= i <= HI and i not in OMIT else DEFAULT) for i in values]
        # Self-hosted JIT source identities are the first emitted IR line.
        export(build, drive, "dense", dense_source() + '"DENSE_RESULT %d\\n",BenchDense(5);',
               "__stmt_2", dense, native_marker=f"DENSE_RESULT {DEFAULT}")

        loop_source = """I64 LoopMix(I64 n,I64 a,I64 b) {
  while (n>0) {
    I64 next=a+b;
    a=b;
    b=next;
    n--;
  }
  return a^b;
}
"LOOP_RESULT %d\\n",LoopMix(5,1,2);
"""
        def mix(n, a, b):
            for _ in range(max(n, 0)):
                a, b = b, (a + b) & ((1 << 64) - 1)
            x = (a ^ b) & ((1 << 64) - 1)
            return x - (1 << 64) if x >= 1 << 63 else x

        inputs = [(0, 0, 0), (1, 2, 9), (5, 1, 2), (20, 7, 42), (-10, -1, 0),
                  (30, 1 << 62, (1 << 63) - 1), (100, 19, -6)]
        export(build, drive, "loop", loop_source, "__stmt_2",
               [(row, mix(*row)) for row in inputs], native_marker=f"LOOP_RESULT {mix(5, 1, 2)}")
        export(build, drive, "pointer", "I64 ReadPointer(I64 *p) {\n  return *p;\n}\n",
               "__stmt_2")
        if args.out:
            args.out.mkdir(parents=True, exist_ok=True)
            for artifact in drive.glob("*.wasm"):
                shutil.copyfile(artifact, args.out / artifact.name)


if __name__ == "__main__":
    main()
