#!/usr/bin/env python3
"""Exercise the actual native desktop's screen-saver frame and input paths."""
import argparse
from pathlib import Path
import shutil
import sys
import tempfile

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[3]))
from harness_core import ROOT, boot_task, guest, read_text, stage_drive, wait_for


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", required=True, type=lambda s: Path(s).resolve(strict=True))
    parser.add_argument("--boot", required=True, type=Path)
    parser.add_argument("--video", default="dummy")
    args = parser.parse_args()
    out = Path(tempfile.mkdtemp(prefix="tinkwanios-screensaver."))
    drive = out / "drive"
    stage_drive(drive, args.boot, ROOT)
    shutil.copyfile(HERE / "ScreenSaver.HC", drive / "ScreenSaver.HC")
    boot_task(drive, "T:/ScreenSaver.HC", "Tinkwanios Screen Saver")
    log = out / "run.log"
    print(f"Screen saver artifacts: {out}", flush=True)
    with guest([args.binary], drive, log, video=args.video) as proc:
        result = wait_for(35, lambda: read_text(drive / "ScreenSaverResult"), proc)
        if result == "PASS":
            print("PASS: real frames, keyboard and mouse wake, worker cleanup, palette restore, disable")
            return 0
    print(f"Screen saver did not pass: {result!r} (see {log})")
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
