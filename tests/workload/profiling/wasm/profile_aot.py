#!/usr/bin/env python3
"""Measure a fresh native -db producing HCRT Wasm, not the C toolchain build."""
import argparse
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import time
from profile import coverage, digest

def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--repo', required=True, type=Path)
    p.add_argument('--emitter', required=True, type=Path)
    p.add_argument('--out', required=True, type=Path)
    p.add_argument('--backend', required=True, choices=['mir','air-strict'])
    p.add_argument('--trace', action='store_true', help='diagnostic run; do not time against untraced MIR')
    p.add_argument('--timeout', type=float, default=30)
    a = p.parse_args()
    a.repo, a.emitter, a.out = (v.resolve() for v in (a.repo, a.emitter, a.out))
    a.out.mkdir(parents=True, exist_ok=False)
    stage = a.out/'stage'
    stage.mkdir()
    shutil.copytree(a.repo/'Src', stage/'Src')
    env = os.environ.copy()
    for key in ('AIWN_AIR_WASM_AOT_STRICT', 'AIWN_AIR_WASM_AOT','AIWN_AIR_WASM_AOT_TRACE'):
        env.pop(key, None)
    env['AIWN_AIR_WASM_AOT_STRICT'] = '1' if a.backend == 'air-strict' else '0'
    env['AIWN_AIR_WASM_AOT'] = env['AIWN_AIR_WASM_AOT_STRICT']
    if a.trace:
        env['AIWN_AIR_WASM_AOT_TRACE'] = '1'
    logpath = a.out/'aot.log'
    with logpath.open('wb') as log:
        begin = time.perf_counter_ns()
        try:
            rc = subprocess.run([a.emitter, '-db'], cwd=stage, env=env, stdout=log,
                                stderr=subprocess.STDOUT, timeout=a.timeout).returncode
        except subprocess.TimeoutExpired:
            rc = None
        elapsed = time.perf_counter_ns()-begin
    log = logpath.read_text(errors='replace')
    image = stage/'HCRT2.BIN'
    result = {'schema':1, 'backend_requested':a.backend, 'trace_enabled':a.trace,
              'emitter':digest(a.emitter), 'exit':rc, 'process_elapsed_ns':elapsed,
              'zero_errors':bool(re.search(r'^Errs:0 ', log, re.M)),
              'hcrt2':digest(image), 'trace': coverage(log)}
    cmd = ['python3', str(a.repo/'wasm'/'extract_bundle.py'), '--check-hcrt']
    if a.trace and a.backend == 'air-strict':
        cmd += ['--require-air-log', str(logpath)]
    cmd += [str(image)]
    check = subprocess.run(cmd, capture_output=True, text=True)
    result['validation'] = {'exit': check.returncode, 'stdout': check.stdout, 'stderr': check.stderr}
    (a.out/'run.json').write_text(json.dumps(result, indent=2)+'\n')
    print(f'{a.out}/run.json: {elapsed/1e9:.3f}s: {check.stdout.strip()}')
    return 0 if rc == 0 and result['zero_errors'] and check.returncode == 0 else 1

if __name__ == '__main__':
    raise SystemExit(main())
