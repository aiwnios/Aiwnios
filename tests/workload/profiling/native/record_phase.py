#!/usr/bin/env python3
"""Record one guest phase into a fresh output directory with perf --control."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import select
import signal
import subprocess as sp
import time

HANDSHAKE = ('PMUReady', 'PMUGo', 'PMUDone', 'PMUStop')


def digest(path):
    with path.open('rb') as f:
        return {'size': path.stat().st_size,
                'sha256': hashlib.file_digest(f, 'sha256').hexdigest()}


def wait_for(path, p, timeout):
    deadline = time.monotonic() + timeout
    while not path.is_file():
        if p.poll() is not None:
            raise RuntimeError(f'guest exited {p.returncode} before {path.name}')
        if time.monotonic() >= deadline:
            raise TimeoutError(f'timed out waiting for {path.name}')
        time.sleep(0.001)


def event(cmdw, ackr, message, timeout):
    os.write(cmdw, message.encode() + b'\n')
    deadline = time.monotonic() + timeout
    data = b''
    while not data.endswith((b'\n', b'\0')):
        left = deadline - time.monotonic()
        if left <= 0 or not select.select([ackr], [], [], left)[0]:
            raise TimeoutError(f'no perf acknowledgement for {message}')
        chunk = os.read(ackr, 128)
        if not chunk:
            raise RuntimeError(f'perf exited before acknowledging {message}')
        data += chunk
    if data.strip(b'\n\0') != b'ack':
        raise RuntimeError(f'unexpected perf acknowledgement {data!r}')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--drive', type=Path, required=True, help='fresh, staged guest drive')
    parser.add_argument('--out', type=Path, required=True)
    parser.add_argument('--target', required=True)
    parser.add_argument('--backend', required=True)
    parser.add_argument('--phase', required=True)
    parser.add_argument('--cpu', type=int)
    parser.add_argument('--event', action='append', dest='events')
    parser.add_argument('--frequency', type=int, default=997)
    parser.add_argument('--timeout', type=float, default=60, help='seconds per barrier')
    parser.add_argument('--input', action='append', default=[], type=Path,
                        help='hash input file; relative to drive')
    parser.add_argument('--result', action='append', default=[], type=Path,
                        help='require and hash output file; relative to drive')
    parser.add_argument('--env', action='append', default=[], metavar='KEY=VALUE',
                        help='set and record non-secret guest configuration')
    parser.add_argument('command', nargs=argparse.REMAINDER)
    args = parser.parse_args()
    args.command = args.command[1:] if args.command[:1] == ['--'] else args.command
    if not args.command:
        parser.error('specify -- COMMAND [ARG...]')
    if args.timeout <= 0 or args.frequency <= 0:
        parser.error('timeout and frequency must be positive')
    if args.cpu is not None and args.cpu not in os.sched_getaffinity(0):
        parser.error(f'CPU {args.cpu} is not in this process affinity mask')
    drive, out = args.drive.resolve(), args.out.resolve()
    if not drive.is_dir() or any((drive / name).exists() for name in HANDSHAKE):
        parser.error('requires a staged drive without old PMU handshake files')
    if any((drive / path).exists() for path in args.result):
        parser.error('requires a staged drive without old result files')
    overrides = dict(pair.split('=', 1) for pair in args.env)
    env = dict(os.environ, LC_ALL='C')
    env.update(overrides)
    events = args.events or ['cycles:u']
    version = sp.check_output(['perf', '--version'], text=True).strip()
    out.mkdir(parents=True, exist_ok=False)
    manifest = dict(schema=1, target=args.target, backend=args.backend, phase=args.phase,
                    perf=version, host=platform.platform(), host_cpu=platform.machine(),
                    affinity=sorted(os.sched_getaffinity(0)), cpu=args.cpu,
                    events=events, frequency=args.frequency, env=overrides, drive=str(drive),
                    guest_command=args.command,
                    inputs={str(path): digest(drive / path) for path in args.input},
                    status='incomplete')
    cmdr, cmdw = os.pipe()
    ackr, ackw = os.pipe()
    base = ['taskset', '-c', str(args.cpu)] if args.cpu is not None else []
    cmd = base + ['perf', 'record', '-D', '-1', '--control', f'fd:{cmdr},{ackw}',
                  '--call-graph', 'fp', '--user-callchains', '-F', str(args.frequency)]
    for name in events:
        cmd.extend(['-e', name])
    cmd.extend(['-o', str(out / 'samples.perf'), '--', *args.command])
    manifest['perf_command'] = cmd
    try:
        with (out / 'guest.log').open('wb') as log:
            p = sp.Popen(cmd, pass_fds=(cmdr, ackw), cwd=drive, env=env,
                         stdout=log, stderr=sp.STDOUT, start_new_session=True)
            try:
                wait_for(drive / 'PMUReady', p, args.timeout)
                event(cmdw, ackr, 'enable', args.timeout)
                start = time.monotonic_ns()
                (drive / 'PMUGo').touch(exist_ok=False)
                wait_for(drive / 'PMUDone', p, args.timeout)
                manifest['handshake_wall_ns'] = time.monotonic_ns() - start
                event(cmdw, ackr, 'disable', args.timeout)
                (drive / 'PMUStop').touch(exist_ok=False)
                if p.wait(timeout=args.timeout):
                    raise RuntimeError(f'perf or guest exited {p.returncode}')
            finally:
                if p.poll() is None:
                    try:
                        os.killpg(p.pid, signal.SIGKILL)
                    except ProcessLookupError:
                        pass
                    p.wait()
        if (drive / 'ProfileFuncs').is_file():
            (out / 'ProfileFuncs').write_bytes((drive / 'ProfileFuncs').read_bytes())
        manifest['results'] = {str(path): digest(drive / path) for path in args.result}
        manifest['capture'] = digest(out / 'samples.perf')
        manifest['status'] = 'complete'
    except Exception as e:
        manifest['error'] = str(e)
        raise
    finally:
        for fd in (cmdr, cmdw, ackr, ackw):
            os.close(fd)
        (out / 'manifest.json').write_text(json.dumps(manifest, indent=2) + '\n')


if __name__ == '__main__':
    main()
