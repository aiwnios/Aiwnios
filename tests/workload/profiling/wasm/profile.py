#!/usr/bin/env python3
"""Run Aiwnios's Node harness and keep timing/attribution artifacts separate."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import subprocess
import time
from collections import Counter

def digest(path):
    if not path.is_file():
        return None
    with path.open('rb') as f:
        return {'sha256': hashlib.file_digest(f, 'sha256').hexdigest(),
                'file_bytes': path.stat().st_size}

def coverage(log):
    kinds = r'air-wasm-(aot|jit) (owned|fallback|rejected) ([^\r\n]*)'
    matches = re.findall(kinds, log)
    counts = Counter(f'{phase}/{state}' for phase, state, _ in matches)
    return {'counts': dict(counts),
            'records': [dict(phase=p, state=s, detail=d) for p,s,d in matches]}

def run(command, env, log, timeout):
    with log.open('wb') as f:
        start = time.perf_counter_ns()
        try:
            cp = subprocess.run(command, env=env, stdout=f, stderr=subprocess.STDOUT,
                                timeout=timeout, check=False)
            rc = cp.returncode
        except subprocess.TimeoutExpired:
            rc = None
        elapsed = time.perf_counter_ns() - start
    return {'argv': command, 'exit': rc, 'process_elapsed_ns': elapsed}


FEATURE_PROBE = r"""
const fs = require('node:fs');
const vm = require('node:vm');
const box = {window: {}};
vm.runInNewContext(fs.readFileSync(process.argv[1], 'utf8'), box, {timeout: 1000});
const features = {};
for (const [name, bytes] of Object.entries(box.window.FEATURE_WASM))
  features[name] = WebAssembly.validate(Buffer.from(bytes, 'base64'));
console.log(JSON.stringify({features, jspi_api: typeof WebAssembly.Suspending === 'function'
  && typeof WebAssembly.promising === 'function', v8: process.versions.v8, arch: process.arch}));
"""

def feature_probe(node, flags, source):
    if not source.is_file():
        return None
    cp = subprocess.run([node, *flags, '-e', FEATURE_PROBE, str(source)],
                        text=True, capture_output=True, timeout=10)
    if cp.returncode:
        return {'error': cp.stderr, 'exit': cp.returncode}
    return json.loads(cp.stdout)

def api_summary(path):
    if not path.is_file():
        return None
    data = json.loads(path.read_text())
    kinds = {}
    for e in data['events']:
        key = f'{e["scope"]}/{e["op"]}/{e["outcome"]}'
        count, nanos, size = kinds.get(key, (0, 0, 0))
        kinds[key] = count+1, nanos+e['elapsed_ns'], size+(e['input_bytes'] or 0)
    return {'scope': data['scope'], 'dropped': data['dropped'],
            'events': {k: {'calls': n, 'inclusive_ns': t, 'input_bytes': b}
                       for k, (n,t,b) in kinds.items()}}

def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--repo', required=True, type=Path)
    p.add_argument('--out', required=True, type=Path)
    p.add_argument('--site', required=True, type=Path)
    p.add_argument('--node', default='node')
    p.add_argument('--node-flag', action='append', default=[])
    p.add_argument('--mode', choices=['baseline','api','cpu-profile'], default='baseline')
    p.add_argument('--jit', choices=['mir','air','air-strict'], required=True)
    aot = p.add_mutually_exclusive_group()
    aot.add_argument('--aot-run', type=Path, help='profile_aot.py run.json to verify against the exact site image')
    aot.add_argument('--aot-trace', type=Path, help='unverified trace (prefer --aot-run)')
    p.add_argument('--timeout', type=float, default=45)
    p.add_argument('--check-jit-bench', action='store_true', help='require the known checksums for all 12 fixture samples')
    p.add_argument('harness_args', nargs=argparse.REMAINDER)
    a = p.parse_args()
    args = a.harness_args[1:] if a.harness_args[:1] == ['--'] else a.harness_args
    if any(x in {'--air-jit', '--air-jit-strict', '--site'} for x in args):
        p.error('use --jit and --site on profile.py, not in harness_args')
    if a.check_jit_bench and not any(arg.startswith('/JitBenchResult:') for arg in args):
        args += ['--expect-file', '/JitBenchResult:']
    a.out = a.out.resolve()
    a.out.mkdir(parents=True, exist_ok=False)
    a.site = a.site.resolve()
    harness = a.repo.resolve()/'wasm'/'node_harness.js'
    env = os.environ.copy()
    env.pop('AIWN_WASM_TEST_AIR_STRICT', None)
    env.pop('AIWN_WASM_PROFILE_OUT', None)
    command = [a.node, *a.node_flag]
    if a.mode == 'api':
        env['AIWN_WASM_PROFILE_OUT'] = str(a.out/'wasm-api.json')
        command += ['-r', str(Path(__file__).with_name('wasm-timing.cjs').resolve())]
    if a.mode == 'cpu-profile':
        command += ['--cpu-prof', '--cpu-prof-dir', str(a.out)]
    command += [str(harness), '--site', str(a.site)]
    if a.jit != 'mir':
        command += ['--air-jit']
    if a.jit == 'air-strict':
        command += ['--air-jit-strict']
    command += args
    meta = {
        'schema': 1, 'profile_mode': a.mode, 'jit_requested': a.jit,
        'host': platform.platform(), 'affinity': sorted(os.sched_getaffinity(0))
            if hasattr(os, 'sched_getaffinity') else None,
        'node': subprocess.check_output([a.node,'--version'], text=True).strip(),
        'harness': digest(harness),
        'host_feature_probes': feature_probe(a.node, a.node_flag, harness.with_name('features_data.js')),
        'artifacts': {name: digest(a.site/name) for name in
           ['aiwnios.js','aiwnios.wasm','HCRT2.BIN','HCRT2.BIN.zst','HCRT2.DBG.Z','assets.pack.zst']},
    }
    meta.update(run(command, env, a.out/'node.log', a.timeout))
    meta['api_summary'] = api_summary(a.out/'wasm-api.json')
    meta['cpu_profiles'] = sorted(path.name for path in a.out.glob('*.cpuprofile'))
    log = (a.out/'node.log').read_text(errors='replace')
    meta['jit_trace'] = coverage(log)
    meta['guest_markers'] = [
        {'name': name, 'value': float(value)} for name, value in
        re.findall(r'(?m)^.*?\bBENCH_MARK[ \t]+(\S+)[ \t]+(\d+(?:\.\d+)?)[ \t]*$', log)]
    jit_bench = {}
    bench_conflict = False
    for phase, sample, crc, elapsed in re.findall(
            r'(?m)^(?:[^\n]*?VERIFIED /JitBenchResult: )?([01]) ([0-5]) (\d+) (\d+\.\d+)$', log):
        key = int(phase), int(sample)
        value = {'phase': key[0], 'sample': key[1],
                 'checksum': int(crc), 'guest_seconds': float(elapsed)}
        if key in jit_bench and jit_bench[key] != value:
            bench_conflict = True
        jit_bench[key] = value
    meta['jit_bench_samples'] = sorted(jit_bench.values(), key=lambda row: (row['phase'],row['sample']))
    if a.check_jit_bench:
        expected = [3107389038, 179819131]
        meta['jit_bench_verified'] = not bench_conflict and len(jit_bench) == 12 and all(
            row['checksum'] == expected[row['phase']] for row in jit_bench.values())
    meta['harness_summary'] = re.findall(r'(?m)^.*?\bDONE \([^\r\n]+$', log)
    meta['backend_proof'] = re.findall(r'(?m)^.*?\bVERIFIED AIR table entries [^\r\n]+$', log)
    if a.aot_run:
        original = json.loads(a.aot_run.read_text())
        if (a.site/'HCRT2.BIN').is_file():
            observed = digest(a.site/'HCRT2.BIN')['sha256']
        else:
            expanded = subprocess.run(
                ['zstd', '-q', '-d', '-c', str(a.site/'HCRT2.BIN.zst')],
                check=True, capture_output=True).stdout
            observed = hashlib.sha256(expanded).hexdigest()
        expected = (original.get('hcrt2') or {}).get('sha256')
        meta['aot_run_match'] = {
            'site_raw_sha256': observed, 'expected_raw_sha256': expected,
            'exact_image_match': observed == expected, 'run': str(a.aot_run.resolve()),
            'requested': original.get('backend_requested'),
            'validated': original.get('validation', {}).get('exit') == 0,
            'ownership_trace': original.get('trace', {}).get('counts', {}),
            'trace_enabled': original.get('trace_enabled'),
        }
    if a.aot_trace:
        meta['aot_trace'] = {'file': digest(a.aot_trace),
            **coverage(a.aot_trace.read_text(errors='replace'))}
    (a.out/'run.json').write_text(json.dumps(meta, indent=2)+'\n')
    print(f'{a.out}/run.json: rc={meta["exit"]}, {meta["jit_trace"]["counts"]}')
    match = meta.get('aot_run_match')
    proof_ok = match is None or (match['exact_image_match'] and match['validated'])
    return 0 if meta['exit'] == 0 and meta.get('jit_bench_verified', True) and proof_ok else 1

if __name__ == '__main__':
    raise SystemExit(main())
