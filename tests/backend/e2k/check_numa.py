#!/usr/bin/env python3
"""Check actual guest startup placement; never measure emulator performance."""
import argparse
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[3]
ROW = re.compile(r"^Aiwnios: e2k NUMA policy=(\w+) guest=(\d+) cpu=(-?\d+) "
                 r"node=(-?\d+) status=(\w+)$", re.MULTILINE)


def cpulist(s):
    out = set()
    for part in s.strip().split(","):
        if not part:
            continue
        a, delim, b = part.partition("-")
        out.update(range(int(a), int(b if delim else a) + 1))
    return out


def cpu_nodes(cpus):
    nodes = {}
    for path in Path("/sys/devices/system/node").glob("node[0-9]*/cpulist"):
        node = int(path.parent.name[4:])
        for cpu in cpus & cpulist(path.read_text()):
            assert cpu not in nodes, (cpu, nodes[cpu], node)
            nodes[cpu] = node
    return nodes


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("--hcrt", type=Path, required=True)
    parser.add_argument("--cpus", help="explicit Linux CPU list (default: up to four allowed CPUs)")
    parser.add_argument("--results", type=Path)
    parser.add_argument("--allow-fallback", action="store_true",
                        help="report inherited fallback, but do not claim pinned parity")
    args = parser.parse_args()
    allowed = os.sched_getaffinity(0)
    cpus = cpulist(args.cpus) if args.cpus else set(sorted(allowed)[:4])
    assert cpus and cpus <= allowed and len(cpus) <= 64, (cpus, allowed)
    nodes = cpu_nodes(cpus)
    assert args.allow_fallback or set(nodes) == cpus, (nodes, cpus)
    by_node = {}
    for cpu in sorted(nodes):
        by_node.setdefault(nodes[cpu], []).append(cpu)
    compact = [(cpu, n) for n, ids in sorted(by_node.items()) for cpu in ids]
    spread = [(cpu, n) for _, n, cpu in sorted((i, n, cpu)
              for n, ids in by_node.items() for i, cpu in enumerate(ids))]
    binary, hcrt = args.binary.resolve(strict=True), args.hcrt.resolve(strict=True)
    prefix = ["taskset", "-c", ",".join(map(str, sorted(cpus)))]
    prefix += shlex.split(os.environ.get("AIWN_TEST_RUNNER", ""))
    env = {k: v for k, v in os.environ.items()
           if not k.startswith(("AIR_", "AIWN_"))}
    env.update(AIWN_E2K_NUMA_TRACE="1", AIR_E2K_EDGES="stock",
               SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy",
               AIWN_BLOCK_STRICT="1", AIWN_BLOCK_BACKEND="1")
    if args.results:
        args.results.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="aiwn-e2k-numa-") as work:
        drive = Path(work)
        shutil.copyfile(hcrt, drive / "HCRT2.BIN")
        dbg = hcrt.with_name("HCRT2.DBG.Z")
        if dbg.is_file():
            shutil.copyfile(dbg, drive / dbg.name)
        for name in ("Src", "Doc", "God"):
            if (ROOT / name).is_dir():
                (drive / name).symlink_to(ROOT / name, target_is_directory=True)
        (drive / "NumaStartup.HC").write_text(
            '"NUMA_STARTUP_PASS workers=%d\\n",mp_cnt;\nExitAiwnios(0);\n')
        for mode, expected in (("off", None), ("compact", compact), ("spread", spread)):
            hello = subprocess.run([*prefix, str(binary), "-dFc", "-t", ".", "NumaStartup.HC"],
                                   cwd=drive, env=dict(env, AIWN_E2K_NUMA=mode),
                                   stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                   timeout=180, text=True, errors="replace")
            if args.results:
                (args.results / f"{mode}.log").write_text(hello.stdout)
            assert hello.returncode == 0, hello.stdout
            assert re.search(fr"^NUMA_STARTUP_PASS workers={len(cpus)}$", hello.stdout, re.M), hello.stdout
            rows = {int(g): (int(c), int(n), status)
                    for tag, g, c, n, status in ROW.findall(hello.stdout) if tag == mode}
            assert len(ROW.findall(hello.stdout)) == len(rows) == len(cpus), hello.stdout
            assert set(rows) == set(range(len(cpus))), (rows, cpus)
            if expected is None:
                assert set(rows.values()) == {(-1, -1, "inherited")}, rows
                print(f"PASS {mode}: {len(cpus)} cores, inherited placement", flush=True)
            else:
                mismatch = [(g, row) for g, row in rows.items()
                            if g >= len(expected) or row != (*expected[g], "pinned")]
                if mismatch:
                    assert args.allow_fallback and all(row == (-1,-1,"inherited")
                           for _, row in mismatch), (mode, expected, rows, hello.stdout)
                    print(f"FALLBACK {mode}: {len(mismatch)} of {len(rows)} not pinned", flush=True)
                else:
                    print(f"PASS {mode}: {expected}", flush=True)


if __name__ == "__main__":
    main()
