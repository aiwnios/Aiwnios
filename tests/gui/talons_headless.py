#!/usr/bin/env python3
"""Run the real Talons game on SDL's dummy driver. No display server or PNGs."""
import argparse
import json
import math
import os
from pathlib import Path
import shutil
import subprocess as sp
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from harness_core import (
    ROOT,
    boot_task,
    check_guest_mp_cnt,
    ensure_xvfb_isolation,
    guest,
    guest_command,
    read_text as read,
    stage_drive,
    verify_clean_log,
)
from talons_stress import KEYS, instrument, state

# Expected signed attitude bounds in radians; retain controls' own wrapping.
CASES = {
    "roll": [("Left", 34, 5, -1), ("Right", 68, 5, 1)],
    # Pull nose UP ("Down" key in flight-sim controls) before pitching down so
    # forward flight climbs away from the terrain on slower 2-core / QEMU hosts.
    "pitch": [("Down", 30, 6, 1), ("Up", 60, 6, -1)],
    "banked": [("Left", 23, 5, -1), ("Down", 30, 6, 1),
               ("Right", 46, 5, 1), ("Up", 45, 6, None)],
}

FRAME_PROBE = r"""
I64 th_hash,th_terrain,th_x,th_y,th_z,th_blank_frames;
F64 th_roll,th_pitch;
Bool th_game_over;
U0 THProbeFrame()
{
  // Fingerprint the finished raster before Refresh yields to the input task.
  // Exclude HUD rows; no golden image, since map decoration is not identical.
  I64 px,py,h=0,terrain=0,c,first_c=-1;
  Bool uniform=TRUE;
  @FAULT@
  for (py=40;py<main_dc->height;py+=7)
    for (px=3;px<main_dc->width;px+=11) {
      c=main_dc->body[py*main_dc->width_internal+px];
      if (first_c<0)
        first_c=c;
      else if (c!=first_c)
        uniform=FALSE;
      h=(h*131+c)&0x7FFFFFFF;
      if (c==BLUE || c==LTGREEN || c==GREEN || c==DKGRAY)
        terrain++;
    }
  if (uniform)
    th_blank_frames++;
  th_hash=h;
  th_terrain=terrain;
  th_roll=roll;
  th_pitch=pitch;
  th_game_over=!!game_tf;
  th_x=x;
  th_y=y;
  th_z=z;
}
"""

DRIVER = r'''
I64 th_probe;
U0 THWrite(U8 *name,U8 *value)
{
  FileWrite(name,value,StrLen(value));
}

U0 THCheckpoint()
{
  U8 *name,*s;
  name=MStrPrint("T:/TalonsProbe%d",th_probe++);
  s=MStrPrint("%d %d %d %d %d %1.6f %1.6f %d %d %d %d %d %d %d %d\n",
    ts_frames,ts_keys[0],ts_keys[1],ts_keys[2],ts_keys[3],
    th_roll,th_pitch,th_game_over,ts_flying,th_hash,th_terrain,
    th_x,th_y,th_z,th_blank_frames);
  THWrite(name,s);
  Free(s);
  Free(name);
}

U0 THBurst(CTask *game,I64 phase,I64 key,I64 scan,I64 n,Bool drop_last)
{
  I64 i,wanted=ts_keys[key]+n,frames;
  U8 *name=MStrPrint("input-%d",phase);
  THWrite("T:/TalonsProgress",name);
  Free(name);
  for (i=0;i<n;i++) {
    if (!drop_last || i!=n-1)
      PostMsg(game,MSG_KEY_DOWN,0,scan,1<<JOBf_DONT_FILTER);
    Sleep(12);
  }
  while (ts_keys[key]<wanted)
    Sleep(1);
  frames=ts_frames;
  while (ts_frames<=frames)
    Sleep(1);
  THCheckpoint;
}

U0 THFeed(CTask *game)
{
  I64 frames;
  while (!ts_frames)
    Sleep(1);
  THCheckpoint;
  @BURSTS@
  THWrite("T:/TalonsProgress","restart");
  frames=ts_frames;
  PostMsg(game,MSG_KEY_DOWN,'\n',0,1<<JOBf_DONT_FILTER);
  while (ts_frames<=frames || th_roll || th_pitch || th_game_over)
    Sleep(1);
  THCheckpoint;
  THWrite("T:/TalonsProgress","escape");
  PostMsg(game,MSG_KEY_DOWN,CH_ESC,0,1<<JOBf_DONT_FILTER);
}
Seed(@SEED@);
{
  U8 *mp_s=MStrPrint("%d\n",mp_cnt);
  THWrite("T:/TalonsMpCnt",mp_s);
  Free(mp_s);
}
THWrite("T:/TalonsProgress","first-frame");
Spawn(&THFeed,Fs,"Talons headless input",,Fs);
Talons;
THWrite("T:/TalonsReturned","ok");
ExitAiwnios(0);
'''


def prepare(source, case, seed, fault=None):
    data = instrument(source)
    entry = b'\nTalons;\nFileWrite("T:/TalonsReturned","ok",2);\n'
    if data.count(entry) != 1:
        raise ValueError("could not find the Talons test entry point")
    fault_code = {
        "freeze": "if (ts_keys[0]>=6) while (TRUE) Sleep(10);",
        "blank": "MemSet(main_dc->body,LTCYAN,main_dc->width_internal*main_dc->height);",
    }.get(fault, "")
    definition = b"U0 Core0Talons()\n"
    sample = b"  Refresh;\n  TalonsStressSample;\n"
    if data.count(definition) != 1 or data.count(sample) != 1:
        raise ValueError("could not find the Talons frame probe")
    data = data.replace(definition, FRAME_PROBE.replace("@FAULT@", fault_code).encode("ascii")
                        + definition, 1)
    data = data.replace(sample, b"  THProbeFrame;\n  TalonsStressSample;\n  Refresh;\n", 1)
    bursts = "\n  ".join(
        f"THBurst(game,{i},{KEYS.index(key)},SC_CURSOR_{key.upper()},{count},"
        f"{'TRUE' if fault == 'drop' and not i else 'FALSE'});"
        for i, (key, count, _, _) in enumerate(CASES[case])
    )
    hook = DRIVER.replace("@BURSTS@", bursts).replace("@SEED@", str(seed))
    return data.replace(entry, hook.encode("ascii"), 1)


def checkpoints(drive, count):
    rows = []
    for i in range(count):
        fields = read(drive / f"TalonsProbe{i}").split()
        if len(fields) != 15:
            break
        try:
            rows.append(tuple(map(int, fields[:5])) + tuple(map(float, fields[5:7]))
                        + tuple(map(int, fields[7:])))
        except ValueError:
            break
    return rows


def capture_x11_stats():
    """Capture the X11 root PPM and check color diversity / non-blank pixels."""
    cmd = ["magick", "import"] if shutil.which("magick") else ["import"]
    res = sp.run([*cmd, "-window", "root", "-depth", "8", "ppm:-"],
                 capture_output=True, timeout=5)
    if res.returncode != 0 or not res.stdout.startswith(b"P6\n"):
        return None
    parts = res.stdout.split(b"\n", 3)
    if len(parts) < 4:
        return None
    rgb = parts[3]
    samples = [rgb[i:i + 3] for i in range(0, len(rgb), 39)]
    colors = len(set(samples))
    non_white = sum(1 for px in samples if px != b"\xff\xff\xff")
    return colors, non_white


def verify(case, samples):
    if len(samples) != len(CASES[case]) + 2:
        return "missing-checkpoints"
    if samples[0][0] < 1 or any(samples[0][1:5]):
        return "invalid-initial-state"
    if not any(s[10] > 30 for s in samples[:-1]):
        return "no-changing-terrain"
    if any(s[14] > 0 for s in samples):
        return "blank-raster-flicker"
    for plan, before, after in zip(CASES[case], samples, samples[1:]):
        key, count, axis, direction = plan
        expected = [0] * len(KEYS)
        expected[KEYS.index(key)] = count
        if [b - a for a, b in zip(before[1:5], after[1:5])] != expected:
            return "wrong-key-count"
        if after[0] <= before[0] or after[8] <= before[8] or after[7]:
            return "no-live-flight"
        if not all(map(math.isfinite, after[5:7])):
            return "invalid-attitude"
        # Each banked pitch changes pitch by cos(roll); do not expect the same
        # absolute angle as in straight flight.
        if direction is not None:
            threshold = 0.35 if case == "banked" else 1.2
            if direction * after[axis] < threshold:
                return "wrong-attitude"
        elif abs(after[axis] - before[axis]) < 0.35:
            return "wrong-attitude"
        if after[9] == before[9]:
            return "stale-raster"
        if after[11:14] == before[11:14]:
            return "no-forward-movement"
    before, after = samples[-2:]
    if (after[0] <= before[0] or after[1:5] != before[1:5] or after[8] <= before[8]
            or abs(after[5]) > 1e-5 or abs(after[6]) > 1e-5 or after[7]):
        return "restart-did-not-reset"
    return "pass"


def run(args, folder, case, seed, fault=None):
    drive = folder / "drive"
    target = drive / "Demo/Games/Talons.HC"
    stage_drive(drive, args.boot, args.assets)
    target.parent.mkdir(parents=True)
    target.write_bytes(prepare((args.assets / "Demo/Games/Talons.HC").read_bytes(),
                               case, seed, fault))
    boot_task(drive, "T:/Demo/Games/Talons.HC", "Talons headless game")
    phase, last, last_move = "boot", None, 0
    start = phase_start = time.monotonic()
    x11_stats = None
    last_x11_capture = 0.0
    has_capture = args.video == "x11" and fault is None and bool(shutil.which("import") or shutil.which("magick"))
    log_path = folder / "run.log"
    with guest(args.command, drive, log_path, video=args.video) as proc:
        while proc.poll() is None:
            now = time.monotonic()
            stage = read(drive / "TalonsProgress")
            if stage and stage != phase:
                phase, phase_start = stage, now
            if (has_capture
                    and (x11_stats is None or x11_stats[0] < 4 or x11_stats[1] < 500)
                    and (drive / "TalonsProbe0").exists()
                    and now - last_x11_capture >= 0.2):
                last_x11_capture = now
                x11_stats = capture_x11_stats()
            current = state(drive / "TalonsState")
            if current is not None and (last is None or current[0] != last[0]):
                last, last_move = current, now
            limit = args.start_timeout if phase in ("boot", "first-frame", "restart") else args.timeout
            if now - phase_start >= limit:
                if phase.startswith("input-"):
                    result = "input-timeout" if now - last_move < 1 else "frame-stall"
                else:
                    result = phase + "-timeout"
                break
            time.sleep(0.025)
        else:
            result = ("exited-before-return" if proc.returncode == 0 else "process-failed")
            if proc.returncode == 0 and read(drive / "TalonsReturned") == "ok":
                result = verify(case, checkpoints(drive, len(CASES[case]) + 2))
    mp_info = {}
    if fault is None and result == "pass":
        try:
            verify_clean_log(log_path)
            mp_raw = read(drive / "TalonsMpCnt")
            if not mp_raw:
                raise RuntimeError("missing T:/TalonsMpCnt")
            mp_info = check_guest_mp_cnt(int(mp_raw), args.command)
            if x11_stats is not None and (x11_stats[0] < 4 or x11_stats[1] < 500):
                raise RuntimeError(f"X11 Talons capture blank/monochrome: {x11_stats}")
        except (RuntimeError, ValueError) as exc:
            result = f"verify-failed: {exc}"
    return dict(case=case, seed=seed, fault=fault, result=result, phase=phase,
                exit_code=proc.returncode, seconds=round(time.monotonic() - start, 2),
                samples=checkpoints(drive, len(CASES[case]) + 2), last_state=last,
                startup_stage=read(drive / "TalonsStage"),
                x11_stats=x11_stats, **mp_info)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--assets", default=ROOT, type=Path)
    p.add_argument("--boot", required=True, type=Path, help="directory with fresh target HCRT2.BIN/DBG")
    p.add_argument("--out", type=Path, help="new directory for logs and results (default: temporary)")
    p.add_argument("--case", action="append", choices=CASES)
    p.add_argument("--trials", type=int, default=1)
    p.add_argument("--start-timeout", type=float, default=40, help="boot and restart timeout in seconds")
    p.add_argument("--timeout", type=float, default=15, help="input phase and exit watchdog in seconds")
    p.add_argument("--video", choices=("dummy", "x11"), default="dummy",
                   help="SDL video driver (default: dummy; x11 auto-isolates under xvfb-run)")
    p.add_argument("--xvfb-ready", action="store_true", help=argparse.SUPPRESS)
    p.add_argument("--self-test", action="store_true", help="also prove the watchdog detects injected faults")
    p.add_argument("command", nargs=argparse.REMAINDER, help="-- RUNNER [ARGS] EXECUTABLE")
    args = p.parse_args()
    args.command = guest_command(args.command)
    if not args.command or min(args.trials, args.timeout, args.start_timeout) <= 0:
        p.error("provide a command and positive test limits")
    if args.video == "x11":
        rc = ensure_xvfb_isolation(
            Path(__file__).resolve(),
            sys.argv[1:],
            "-screen 0 1280x1024x24",
            xvfb_ready=args.xvfb_ready,
            display_num=99,
            error_fn=p.error,
        )
        if rc is not None:
            return rc
    args.assets, args.boot = args.assets.resolve(), args.boot.resolve()
    if args.out:
        args.out.mkdir(parents=True)
    else:
        args.out = Path(tempfile.mkdtemp(prefix="talons-headless-"))
    print(f"Talons headless reports: {args.out.resolve()}", flush=True)
    tests = [(case, 5801 + trial, None, "pass")
             for trial in range(args.trials) for case in (args.case or CASES)]
    if args.self_test:
        tests += [("roll", 5801, "drop", "input-timeout"),
                  ("roll", 5801, "freeze", "frame-stall"),
                  ("roll", 5801, "blank", "no-changing-terrain")]
    failed = False
    with (args.out / "results.jsonl").open("w") as log:
        for i, (case, seed, fault, expected) in enumerate(tests):
            row = run(args, args.out / f"{i+1:02d}-{case}{'-'+fault if fault else ''}", case, seed, fault)
            row["expected"] = expected
            print(json.dumps(row), file=log, flush=True)
            print(f"{case}{'/'+fault if fault else ''}: {row['result']} (expected {expected}, "
                  f"{row['seconds']}s)", flush=True)
            if row["result"] != expected:
                print(f"  exit_code={row.get('exit_code')} samples={row.get('samples')} "
                      f"last_state={row.get('last_state')} "
                      f"stage={row.get('startup_stage')!r}", flush=True)
                glog = args.out / f"{i+1:02d}-{case}{'-'+fault if fault else ''}" / "run.log"
                if glog.exists():
                    for gl in glog.read_text(errors="replace").splitlines()[-30:]:
                        print(f"  guest: {gl}", flush=True)
            failed |= row["result"] != expected
    return int(failed)


if __name__ == "__main__":
    raise SystemExit(main())
