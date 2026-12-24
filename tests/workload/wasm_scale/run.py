#!/usr/bin/env python3
"""Matched, fixed-work Aiwnios Wasm worker scaling on Linux."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import random
import re
import statistics
import subprocess
import time

PATTERN = re.compile(r"VERIFIED /WasmScaleResult: WASM_SCALE "
                     r"([0-9]+) (-?[0-9]+) (-?[0-9]+) (-?[0-9]+) (-?[0-9]+) "
                     r"([0-9.]+) ([0-9.]+) ([0-9.]+)")
MASK = (1 << 64) - 1


def expected(work):
    assert work % 2048 == 0
    total = 0
    for x in range(1, 2049):
        for _ in range(8):
            x ^= (x << 13) & MASK
            x ^= x >> 7
            x ^= (x << 17) & MASK
        total += x & 0x7fffffff
    return total * (work // 2048)


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--node', default='node')
    p.add_argument('--harness', type=Path, required=True)
    p.add_argument('--air', type=Path, required=True)
    p.add_argument('--mir', type=Path, required=True)
    p.add_argument('--out', type=Path, required=True)
    p.add_argument('--cores', nargs='+', type=int, default=[1, 2, 4, 8, 16, 32])
    p.add_argument('--repeats', type=int, default=3)
    p.add_argument('--timeout', type=int, default=60)
    p.add_argument('--aot-fixture', action='store_true',
                   help='Run ScaleWorker embedded in each backend’s HCRT, rather than JIT it')
    args = p.parse_args()
    cpus = sorted(os.sched_getaffinity(0))
    if args.repeats < 1 or args.timeout < 1 or len(set(args.cores)) != len(args.cores) or \
       min(args.cores) < 1 or max(args.cores) > min(len(cpus), 128):
        p.error(f'invalid trial shape or core count; allowed CPUs: {cpus}')
    args.out.mkdir(parents=True, exist_ok=False)
    exe = str(Path(args.node).resolve()) if Path(args.node).is_file() else args.node
    image = {"air": args.air.resolve(), "mir": args.mir.resolve()}
    fixture = Path(__file__).with_name('worker_scale.HC').resolve()
    hcrt_name = 'HCRT2.BIN.gz' if (image['air'] / 'HCRT2.BIN.gz').exists() else 'HCRT2.BIN.zst'
    pack_name = 'assets.pack.gz' if (image['air'] / 'assets.pack.gz').exists() else 'assets.pack.zst'
    artifacts = {m: {n: sha(d/n) for n in ('aiwnios.js', 'aiwnios.wasm',
                                           hcrt_name, pack_name)}
                 for m,d in image.items()}
    for name in ('aiwnios.js', 'aiwnios.wasm', pack_name):
        if artifacts['air'][name] != artifacts['mir'][name]:
            p.error(f'unmatched {name} between targets')
    info = dict(cpus=cpus, node=subprocess.check_output([exe, '--version'], text=True).strip(),
                sites=artifacts, fixture_sha256=sha(fixture),
                harness_sha256=sha(args.harness), aot_fixture=args.aot_fixture,
                work=1<<25, warm_work=1<<20, seed=1948, host=os.uname().nodename)
    (args.out/'inputs.json').write_text(json.dumps(info, indent=2)+'\n')
    warm_check, check = expected(info['warm_work']), expected(info['work'])
    rng = random.Random(info['seed'])
    runs = {}
    with (args.out/'samples.jsonl').open('w', buffering=1) as log:
        for i in range(args.repeats):
            levels = args.cores.copy()
            rng.shuffle(levels)
            for n in levels:
                modes = ['mir', 'air']
                rng.shuffle(modes)
                for mode in modes:
                    opts = ['--cmd', 'RunScale;'] if args.aot_fixture else [
                        '--mount', f'{fixture}:/WasmScale.HC',
                        '--cmd', '#include "/WasmScale.HC"; RunScale;']
                    cmd = ['taskset', '-c', ','.join(map(str, cpus[:n])), exe,
                           str(args.harness.resolve()), '--site', str(image[mode]),
                           '--cores', str(n), '--threads', '1', '--quiet',
                           '--timeout', str(args.timeout), '--finish-file', '/WasmScaleResult',
                           '--expect-file', '/WasmScaleResult:WASM_SCALE', *opts]
                    if mode == 'air':
                        cmd.append('--air-jit-strict')
                    env = dict(os.environ, AIWN_WASM_TEST_AIR_STRICT='0')
                    start = time.perf_counter()
                    path = args.out/f'{i}-{n}-{mode}.log'
                    with path.open('w') as dest:
                        try:
                            code = subprocess.run(cmd, stdout=dest, stderr=subprocess.STDOUT,
                                                  timeout=args.timeout+5, env=env).returncode
                        except subprocess.TimeoutExpired:
                            code = 124
                    wall = time.perf_counter()-start
                    matches = PATTERN.findall(path.read_text(errors='replace'))
                    row = dict(trial=i, cores=n, backend=mode, exit=code, process_s=wall,
                               log=path.name, timing_valid=False)
                    if code == 0 and len(matches) == 1:
                        seen, warm, *checks = map(int,matches[0][:5])
                        times = [float(t)/1e6 for t in matches[0][5:]]
                        row.update(guest_cores=seen, warm_sum=warm, sums=checks,
                                   guest_s=times)
                        if (seen == n and warm == warm_check and checks == [check]*3
                                and all(0<t<args.timeout for t in times)):
                            row.update(timing_valid=True, median_s=statistics.median(times))
                            runs.setdefault((n,mode),[]).append((i,row['median_s']))
                    print(json.dumps(row), file=log)
                    print(json.dumps(row), flush=True)
    print('cores backend valid median_s speedup_vs_1')
    for n in sorted(args.cores):
        for mode in ('mir','air'):
            ts=[t for _,t in runs.get((n,mode),[])]
            base=[t for _,t in runs.get((1,mode),[])]
            med=statistics.median(ts) if ts else None
            ratio=statistics.median(base)/med if base and med else None
            print(n,mode,len(ts),med,ratio)


if __name__ == '__main__':
    main()
