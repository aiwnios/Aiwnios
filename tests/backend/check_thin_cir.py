#!/usr/bin/env python3
"""Run a direct stage-0 HolyC regression and check the pre-backend CIR dump."""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

p = argparse.ArgumentParser(description=__doc__)
p.add_argument("binary", type=Path)
p.add_argument("--backend", choices=["air", "cranelift", "mir"], default="air")
args = p.parse_args()
binary = args.binary.resolve(strict=True)
fixture = Path(__file__).with_name("thin_cir_bootstrap.HC").read_text()
env = dict(os.environ, AIWN_BOOT_OVERRIDE=fixture, AIWN_DUMP_IR="1",
           AIWN_DUMP_IR_FN="ThinValue", SDL_VIDEODRIVER="dummy",
           SDL_AUDIODRIVER="dummy", AIWN_BLOCK_BACKEND=str(int(args.backend == "air")),
           AIWN_BLOCK_STRICT=str(int(args.backend == "air")))
with tempfile.TemporaryDirectory(prefix="aiwn-thin-cir-") as scratch:
    for legacy in ("0", "1"):
        env["AIWN_CIR_LEGACY_OPT"] = legacy
        result = subprocess.run([binary, "-db"], cwd=scratch, env=env,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                text=True, errors="replace", timeout=30)
        dump = result.stdout
        if result.returncode or "FN[ThinValue]" not in dump:
            raise SystemExit(f"{args.backend}/{legacy} failed ({result.returncode}):\n{dump}")
        thin = legacy == "0" and args.backend != "mir"
        expected = ("I64:3\n", "I64:7\n", "FRAME(") if thin else ("I64:10\n", "IREG(")
        absent = ("I64:10\n", "IREG(") if thin else ("I64:3\n", "I64:7\n")
        if not all(x in dump for x in expected) or any(x in dump for x in absent):
            raise SystemExit(f"{args.backend}/{legacy} unexpected CIR:\n{dump}")
print(f"PASS: {args.backend} bootstrap fixture and pre-backend CIR in both configurations.")
