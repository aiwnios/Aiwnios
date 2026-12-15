#!/usr/bin/env python3
"""Use the same raster oracle on the WASM runtime's final Node canvas."""
import argparse
import json
from pathlib import Path
import shutil
import subprocess as sp

from run import HERE, ROOT, compare, expected, save_ppm, summarize


def run_case(site, out, case, timeout, air_jit_strict=False):
    utility = case == "utilities"
    fixture = "utilities" if utility else "raster"
    mount = f"{HERE / (fixture + '.HC')}:/Workload.HC"
    rgb_path = out / f"{case}.rgb"
    command = '#include "/Workload.HC";'
    markers = ["/UtilitiesPassed:yes"] if utility else ["/RasterReady:yes"]
    if not utility:
        command = "#define WORKLOAD_WASM\n" + command
    if case == "recolored":
        command = "#define WORKLOAD_RECOLOR\n" + command
        markers.append("/PaletteReady:yes")
    args = ["node", str(ROOT/"wasm/node_harness.js"), "--site", str(site),
            "--mount", mount, "--cmd", command, "--timeout", str(timeout),
            "--wait", "5"]
    if air_jit_strict:
        args += ["--air-jit-strict"]
    for marker in markers:
        args += ["--expect-file", marker]
    if not utility:
        args += ["--rgb", str(rgb_path)]
    with (out / f"{case}.log").open("wb") as log:
        proc = sp.run(args, stdout=log, stderr=sp.STDOUT, timeout=timeout+5)
    if proc.returncode:
        raise RuntimeError(f"Node guest exited {proc.returncode}; see {case}.log")
    if utility:
        return {}
    got, want = rgb_path.read_bytes(), expected(case == "recolored")
    if len(got) != len(want):
        raise RuntimeError(f"incorrect RGB buffer length: {len(got)}")
    if got != want:
        save_ppm(out/f"{case}-actual.ppm", got)
        save_ppm(out/f"{case}-expected.ppm", want)
        raise RuntimeError(str(compare(got, want)))
    rgb_path.unlink()
    return {**summarize(got), "different_pixels": 0}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--site", type=Path, default=ROOT/"build-wasm/site")
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--timeout", type=float, default=40)
    parser.add_argument("--air-jit-strict", action="store_true",
                        help="fail if AIR cannot emit any JIT function")
    args = parser.parse_args()
    if args.timeout <= 5 or not shutil.which("node"):
        parser.error("requires Node and a timeout above the five-second render window")
    args.out.mkdir(parents=True, exist_ok=True)
    if any(args.out.iterdir()):
        parser.error("use an empty output directory")
    failed = False
    with (args.out/"results.jsonl").open("w") as results:
        for case in ("standard", "recolored", "utilities"):
            try:
                row = {"case": case, "status": "pass", **run_case(args.site, args.out, case, args.timeout, args.air_jit_strict)}
            except (OSError, RuntimeError, sp.TimeoutExpired) as err:
                row = {"case": case, "status": "fail", "detail": str(err)}
                failed = True
            line = json.dumps(row, sort_keys=True)
            print(line, flush=True)
            print(line, file=results, flush=True)
    return int(failed)


if __name__ == "__main__":
    raise SystemExit(main())
