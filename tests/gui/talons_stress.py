#!/usr/bin/env python3
"""Exercise the actual Talons UI and check completed game frames and accepted keys."""
import argparse
import json
import os
from pathlib import Path
import random
import re
import shutil
import sys
import subprocess as sp
import time

CASES = {
    "roll-left": ("Left",),
    "roll-right": ("Right",),
    "pitch-up": ("Up",),
    "pitch-down": ("Down",),
    "reverse-roll": ("Right", "Left", "Left", "Right"),
    "reverse-pitch": ("Up", "Down", "Down", "Up"),
    "banked-pitch": ("Left", "Up", "Right", "Down"),
    "mixed": ("Left", "Right", "Up", "Down"),
}
KEYS = ("Left", "Right", "Up", "Down")
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from harness_core import ROOT, ensure_xvfb_isolation, guest, guest_command, stage_drive, wait_for


def instrument(data):
    # This file has TempleOS sprite assets appended after the text. Keep all
    # bytes intact and patch only specific unique code anchors in the test copy.
    def insert(old, new):
        nonlocal data
        if data.count(old) != 1:
            raise ValueError(f"Talons instrumentation anchor not unique: {old!r}")
        data = data.replace(old, new, 1)

    insert(b"U0 Core0Talons()\n", b"""I64 ts_frames,ts_flying,ts_keys[4],ts_sample;
U0 TalonsStressSample()
{
  U8 *s;
  ts_frames++;
  if (!game_tf)
    ts_flying++;
  if (!ts_sample || cnts.jiffies-ts_sample>=JIFFY_FREQ/4) {
    ts_sample=cnts.jiffies;
    s=MStrPrint("%d %d %d %d %d %1.6f %1.6f %d %d\\n",ts_frames,ts_keys[0],
          ts_keys[1],ts_keys[2],ts_keys[3],roll,pitch,!!game_tf,ts_flying);
    FileWrite("T:/TalonsState",s,StrLen(s));
    Free(s);
  }
}
U0 Core0Talons()
""")
    insert(b"  Refresh;\n}\n\n\nObj *FishFind", b"  Refresh;\n  TalonsStressSample;\n}\n\n\nObj *FishFind")
    for label, anchor in (
        ("panel-workers", b"  CalcNormals;\n  panel_head=NULL;\n"),
        ("panels-ready", b"  InitMap;\n"),
    ):
        marker = f'  FileWrite("T:/TalonsStage","{label}",{len(label)});\n'.encode()
        insert(anchor, anchor + marker)
    for label, anchor in (
        ("render-horizon", b"  DrawHorizon(dc);\n"),
        ("render-core0", b"    MPDrawIt(Fs,dc);\n"),
        ("render-workers", b"    while (mp.update_not_done_flags)\n"),
        ("render-terrain", b"    DrawTerrain(Fs,dc);\n"),
    ):
        if anchor in data:
            marker = f'  if (!ts_frames) FileWrite("T:/TalonsStage","{label}",{len(label)});\n'.encode()
            insert(anchor, marker + anchor)
    for idx, key in enumerate(("LEFT", "RIGHT", "UP", "DOWN")):
        old = f"\t\tcase SC_CURSOR_{key}:\n".encode()
        insert(old, old + f"\t\t  ts_keys[{idx}]++;\n".encode())
    insert(b"\nTalons;\n", b'\nTalons;\nFileWrite("T:/TalonsReturned","ok",2);\n')
    return data


def state(path):
    try:
        fields = path.read_text().split()
        if len(fields) == 9:
            return tuple(map(int, fields[:5])) + tuple(map(float, fields[5:7])) + tuple(map(int, fields[7:]))
    except (OSError, ValueError):
        pass
    return None


def xdo(*args, check=True):
    return sp.run(["xdotool", *map(str, args)], check=check, timeout=30,
                  stdout=sp.PIPE, stderr=sp.PIPE, text=True)


def trial(args, out, case, seed):
    drive = out / "drive"
    target = drive / "Demo/Games/Talons.HC"
    stage_drive(drive, args.boot, args.assets)
    target.parent.mkdir(parents=True)
    target.write_bytes(instrument((args.assets / "Demo/Games/Talons.HC").read_bytes()))
    health, returned = drive / "TalonsState", drive / "TalonsReturned"

    def window():
        names = xdo("search", "--onlyvisible", "--name", "^AIWNIOS", check=False)
        return names.stdout.split()[-1] if names.stdout.split() else None

    def focus_window():
        w = window()
        if w and xdo("windowfocus", w, check=False).returncode == 0:
            return w
        return None

    def snapshot(w, name):
        cmd = ["magick", "import"] if shutil.which("magick") else ["import"]
        try:
            sp.run([*cmd, "-window", w, str(out / name)], timeout=4,
                   stdout=sp.DEVNULL, stderr=sp.DEVNULL, check=False)
        except (OSError, sp.TimeoutExpired):
            pass

    def record(w, label, rows):
        snapshot(w, "last.png")
        stage = drive / "TalonsStage"
        return {"result": label, "samples": rows, "exit_code": proc.poll(),
                "last_state": state(health),
                "stage": stage.read_text() if stage.exists() else None}

    def progressing(previous):
        cur = state(health)
        return cur if cur and cur[0] > previous[0] else None

    with guest(args.command, drive, out / "run.log",
               video=os.environ.get("SDL_VIDEODRIVER", "x11"), debug=True) as proc:
        try:
            w = wait_for(args.start_timeout, window, proc)
            if not w:
                return {"result": "no-window", "exit_code": proc.poll()}
            time.sleep(args.shell_wait)
            w = wait_for(args.start_timeout, focus_window, proc)
            if not w:
                return {"result": "no-focusable-window", "exit_code": proc.poll()}
            xdo("type", "--clearmodifiers", "--delay", "15", '#include "Demo/Games/Talons.HC";')
            xdo("key", "Return")
            first = wait_for(args.start_timeout, lambda: state(health), proc)
            if not first:
                return record(w, "no-game-frame", [])
            snapshot(w, "start.png")
            rng = random.Random(seed)
            keys = CASES[case]
            samples, prev = [], first
            for phase in range(args.phases):
                if prev[7]:
                    # A dive can legitimately hit terrain. Restart the actual
                    # game before the next phase so it exercises live rendering.
                    xdo("key", "Return")
                    resumed = wait_for(args.stall_seconds,
                                       lambda: (s if (s := progressing(prev)) and
                                                s[8] > prev[8] else None), proc)
                    if resumed is None:
                        return record(w, "restart-did-not-resume-flight", samples)
                    prev = resumed
                key = rng.choice(keys) if case == "mixed" else keys[phase % len(keys)]
                idx = KEYS.index(key) + 1
                delays = (args.delay, args.delay * 2)
                if args.hold:
                    xdo("keydown", key)
                    try:
                        time.sleep(args.hold)
                    finally:
                        xdo("keyup", key)
                else:
                    xdo("key", "--delay", delays[phase % len(delays)],
                        "--repeat", args.presses, key)
                cur = wait_for(args.stall_seconds,
                               lambda: (s if (s := progressing(prev)) and
                                        s[idx] - prev[idx] >= args.presses * .85 else None),
                               proc)
                if cur is None:
                    cur = state(health)
                    samples.append((key, cur))
                    why = ("process-exit" if proc.poll() is not None else
                           "frame-stall" if not cur or cur[0] == prev[0] else "input-loss")
                    xdo("key", "Escape", check=False)
                    did_return = bool(wait_for(3, returned.exists, proc))
                    result = record(w, why, samples)
                    result["escape_returned"] = did_return
                    return result
                samples.append((key, cur))
                if cur[8] == prev[8]:
                    return record(w, "no-live-flight", samples)
                prev = cur
            # A separate post-burst progress check plus normal game cleanup.
            if not wait_for(args.stall_seconds, lambda: progressing(prev), proc):
                return record(w, "post-input-stall", samples)
            snapshot(w, "after.png")
            xdo("key", "Escape")
            if not wait_for(args.stall_seconds, returned.exists, proc):
                return record(w, "escape-did-not-return", samples)
            # Let SDL close its window before the next process uses the same
            # X display. A hard kill is still available for an unresponsive app.
            xdo("key", "Alt+F4", check=False)
            try:
                proc.wait(timeout=2)
            except sp.TimeoutExpired:
                pass
            return {"result": "pass", "samples": samples, "initial_state": first}
        except (sp.SubprocessError, OSError) as exc:
            return {"result": "harness-error", "error": str(exc), "exit_code": proc.poll()}


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--assets", default=ROOT, type=Path)
    p.add_argument("--boot", required=True, type=Path)
    p.add_argument("--out", required=True, type=Path, help="new directory for trial logs")
    p.add_argument("--case", choices=CASES, action="append")
    p.add_argument("--trials", default=2, type=int)
    p.add_argument("--phases", default=4, type=int)
    p.add_argument("--presses", default=50, type=int)
    p.add_argument("--delay", default=28, type=int, help="milliseconds between key events")
    p.add_argument("--hold", default=0, type=float,
                   help="hold each key for this many seconds instead of tapping; "
                        "--presses is the expected repeat count")
    p.add_argument("--seed", default=5801, type=int)
    p.add_argument("--start-timeout", default=60, type=float)
    p.add_argument("--shell-wait", default=2, type=float)
    p.add_argument("--stall-seconds", default=12, type=float)
    p.add_argument("--xvfb-ready", action="store_true", help=argparse.SUPPRESS)
    p.add_argument("command", nargs=argparse.REMAINDER, help="-- RUNNER [ARGS] EXECUTABLE")
    args = p.parse_args()
    args.command = guest_command(args.command)
    if not args.command or min(args.trials, args.phases, args.presses, args.delay) < 1 or args.hold < 0:
        p.error("provide a command and positive test counts/delay")
    if os.environ.get("SDL_VIDEODRIVER", "x11") == "x11":
        rc = ensure_xvfb_isolation(
            Path(__file__).resolve(),
            sys.argv[1:],
            "-screen 0 640x480x24 -noreset -extension GLX",
            xvfb_ready=args.xvfb_ready,
            error_fn=p.error,
        )
        if rc is not None:
            return rc
    args.assets, args.boot = args.assets.resolve(), args.boot.resolve()
    args.out.mkdir(parents=True)
    failures = 0
    with (args.out / "results.jsonl").open("w") as results:
        for index in range(args.trials):
            for case in args.case or CASES:
                directory = args.out / f"{index + 1:02d}-{case}"
                seed = args.seed + index
                row = {"trial": index + 1, "case": case, "seed": seed,
                       **trial(args, directory, case, seed)}
                print(text := json.dumps(row), flush=True)
                print(text, file=results, flush=True)
                failures += row["result"] != "pass"
    return int(bool(failures))


if __name__ == "__main__":
    raise SystemExit(main())
