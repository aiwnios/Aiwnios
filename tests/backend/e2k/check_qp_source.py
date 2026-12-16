#!/usr/bin/env python3
"""Compare guarded AOT QP generation with stock through real HolyC Cmp and Load."""
import argparse
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]


def verify(binary, hcrt):
    runner = shlex.split(os.environ.get("AIWN_TEST_RUNNER", ""))
    with tempfile.TemporaryDirectory(prefix="aiwn-e2k-qp-source-") as work:
        where = Path(work)
        for file in (hcrt, hcrt.with_name("HCRT2.DBG.Z")):
            shutil.copyfile(file, where / file.name)
        shutil.copytree(ROOT / "Src", where / "Src",
                        ignore=shutil.ignore_patterns("STAGE1.HC", "*.BIN", "*.BIN.Z"))
        for name in ("Doc", "God"):
            (where / name).mkdir()
        shutil.copyfile(HERE / "qp_source.HC", where / "Module.HC")
        (where / "Build.HC").write_text('if (Cmp("Module.HC",NULL,"Module.BIN")) '
                                      'ExitAiwnios(83);\nExitAiwnios(0);\n')
        (where / "Load.HC").write_text('Load("Module.BIN");\nExitAiwnios(84);\n')

        def run(name, env):
            out = subprocess.run([*runner, str(binary), "-dFc", name],
                                 cwd=where, env=env, timeout=360,
                                 stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                 text=True, errors="replace")
            if out.returncode or any(s in out.stdout for s in ("ERROR:", "AIR backend:")):
                raise SystemExit(f"{name} status={out.returncode}:\n{out.stdout[-2200:]}")
            return out.stdout

        common = dict(os.environ, AIWN_BLOCK_STRICT="1", AIWN_BLOCK_BACKEND="1",
                      AIWN_E2K_STATS="1", AIWN_E2K_UNROLL="0", AIWN_E2K_JIT_UNROLL="0",
                      AIWN_E2K_PACKED_BANKS="4", SDL_VIDEODRIVER="dummy",
                      SDL_AUDIODRIVER="dummy")
        for key in ("AIWN_BOOT_OVERRIDE", "AIWN_DUMP_IR", "AIWN_DUMP_IR_FN"):
            common.pop(key, None)
        for arm in ("0", "hard4"):
            env = dict(common, AIWN_E2K_PACKED=arm)
            text = run("Build.HC", env)
            if "Errs:0 " not in text:
                raise SystemExit(f"{arm}: compile failed\n{text[-2200:]}")
            marks = re.findall(r"^air-e2k-packed mode=aot fn=PackedSourceProbe (.*)$",
                               text, flags=re.MULTILINE)
            if arm == "0" and marks:
                raise SystemExit(f"stock unexpectedly generated QP: {marks}")
            if arm == "hard4":
                if len(marks) != 1:
                    raise SystemExit(f"no unique packed proof trace: {marks}")
                fields = dict(s.split("=") for s in marks[0].split())
                expected = dict(ops="4", bulk="4", peak_loads="4", peak_stores="2", spills="0")
                if any(fields.get(k) != v for k, v in expected.items()) or int(fields["dual"]) < 1:
                    raise SystemExit(f"missing independent QP issue: {marks[0]}")
                print(f"PASS: source AOT proof and paired QP: {marks[0]}", flush=True)
            out = run("Load.HC", env)
            if "PACK_HOLYC_SOURCE_PASS" not in out:
                raise SystemExit(f"{arm}: result mismatch:\n{out[-2000:]}")
            print(f"PASS: {arm} Cmp and Load agree on the 65-element loop", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("--hcrt", type=Path, required=True)
    args = parser.parse_args()
    verify(args.binary.resolve(strict=True), args.hcrt.resolve(strict=True))
