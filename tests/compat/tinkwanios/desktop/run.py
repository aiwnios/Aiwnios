#!/usr/bin/env python3
"""Stage and exercise Tinkwanios-specific HolyC on a fresh native T: drive."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
sys.path.insert(0, str(ROOT / "tests"))
from harness_core import ensure_xvfb_isolation, guest, read_text, verify_clean_log, wait_for
from png_check import check_png

PIN = "bbdf1b8c97066ffe209e8e0a47f75a27dbf5f9a1"
ASSETS = ("Adam", "Apps", "Community", "Demo", "Doc", "God", "Misc", "TinkwaniosHelp",
          "MakeHome.HC")


def verify_upstream(path):
    head = subprocess.check_output(["git", "-C", path, "rev-parse", "HEAD"], text=True).strip()
    if head != PIN or subprocess.check_output(
        ["git", "-C", path, "status", "--porcelain", "--untracked-files=no"]
    ).strip():
        raise SystemExit(f"Tinkwanios assets must come from the clean pinned revision {PIN}")
    # Do not silently use a different upstream script than the one in Aiwnios.
    if (path / "Misc/OSTestSuite.HC").read_bytes() != (HERE.parent / "OSTestSuite.HC").read_bytes():
        raise SystemExit("OSTestSuite.HC differs from the vendored fixture")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", required=True, type=lambda s: Path(s).resolve(strict=True))
    parser.add_argument("--boot", required=True, type=Path, help="directory with the native HCRT2.BIN/DBG images")
    parser.add_argument("--upstream", type=Path, help="existing clean pinned Tinkwanios checkout")
    parser.add_argument("--out", type=Path, help="parent directory for the new drive and log")
    parser.add_argument("--video", default="dummy", help="use x11 under Xvfb for graphical execution")
    parser.add_argument("--timeout", type=int, help="seconds (default: 900 for exact desktop, 30 otherwise)")
    parser.add_argument("--compile-probe", action="store_true",
                        help="old command-line diagnostic, without starting the window manager")
    parser.add_argument("--xvfb-ready", action="store_true", help=argparse.SUPPRESS)
    args = parser.parse_args()
    args.timeout = args.timeout if args.timeout is not None else (900 if args.upstream and not args.compile_probe else 30)
    if args.timeout <= 0 or args.compile_probe and not args.upstream:
        parser.error("--timeout must be positive and --compile-probe needs --upstream")
    if args.video == "x11":
        rc = ensure_xvfb_isolation(
            HERE / "run.py",
            sys.argv[1:],
            "-screen 0 640x480x24 -noreset -extension GLX",
            xvfb_ready=args.xvfb_ready,
            error_fn=parser.error,
        )
        if rc is not None:
            return rc
    if args.upstream:
        verify_upstream(args.upstream)
    out = Path(tempfile.mkdtemp(prefix="tinkwanios-desktop.", dir=args.out))
    drive = out / "drive"
    drive.mkdir()
    for name in ("HCRT2.BIN", "HCRT2.DBG.Z"):
        shutil.copyfile(args.boot / name, drive / name)
    # Copy files to isolate all guest writes from the input trees.
    for name in ("Src", "God", "Doc"):
        shutil.copytree(ROOT / name, drive / name)
    if args.upstream:
        for name in ASSETS:
            p = args.upstream / name
            if p.is_dir():
                shutil.copytree(p, drive / name, dirs_exist_ok=True)
            elif p.is_file():
                shutil.copyfile(p, drive / name)
    compat = drive / "TinkwaniosCompat"
    compat.mkdir()
    for source in HERE.glob("*.HC"):
        shutil.copyfile(source, compat / source.name)

    load = 'AdamFile("T:/TinkwaniosCompat/Load.HC",FALSE);\n'
    if args.upstream and not args.compile_probe:
        # Use the pinned MakeMenu/AppMenu sources, not an Aiwnios menu or
        # empty substitute. This stages only into the private guest drive.
        (drive / "MakePinnedMenu.HC").write_text(
            '#define personal_menu_file "T:/PersonalMenu.DD.Z"\n'
            '#include "T:/Misc/AppMenu.HC";\n'
            'ExitAiwnios(0);\n', encoding="ascii")
        with guest([args.binary], drive, out / "menu.log", "-c", "MakePinnedMenu.HC") as proc:
            valid = proc.wait(timeout=45) == 0 and (drive / "PersonalMenu.DD.Z").is_file()
        if not valid:
            print(f"Pinned AppMenu did not build the compressed menu; see {out / 'menu.log'}")
            return 1
        (drive / "HomeKeyPlugIns.HC").write_text(
            '#include "T:/TinkwaniosCompat/Load.HC";\n' +
            (HERE / "Progress.HC").read_text(encoding="ascii"), encoding="ascii")
        (drive / "RunTinkwanios.HC").write_text(
            '#include "T:/Misc/OSTestSuite.HC";\n'
            'FileWrite("T:/TinkDesktopComplete","PASS",4);\n', encoding="ascii")
        return run_desktop(args, out, drive)
    if args.upstream:
        body = '#include "T:/Misc/OSTestSuite.HC";\n"TINK_DESKTOP_COMPLETE\\n";\n'
        expected = b"TINK_DESKTOP_COMPLETE"
    else:
        (drive / "Unpacked.txt").write_text("plain\n")
        # No decompression is performed by the file-existence checks.
        (drive / "Packed.txt.Z").write_text("filename fixture\n")
        body = '#include "T:/TinkwaniosCompat/Smoke.HC";\n'
        expected = b"TINK_DESKTOP_COMPAT_PASS"
    (drive / "RunTinkwanios.HC").write_text(load + body + "ExitAiwnios(0);\n")
    env = dict(os.environ, SDL_VIDEODRIVER=args.video, SDL_RENDER_DRIVER="software",
               SDL_AUDIODRIVER="dummy", LC_ALL="C")
    env.pop("WAYLAND_DISPLAY", None)
    env.pop("WAYLAND_SOCKET", None)
    if args.video == "dummy":
        env.pop("DISPLAY", None)
    log = out / "run.log"
    print(f"Tinkwanios drive and log: {out}", flush=True)
    try:
        with log.open("wb") as stream:
            result = subprocess.run([args.binary, "-dc", "-t", ".", "RunTinkwanios.HC"],
                                    cwd=drive, env=env, stdout=stream, stderr=subprocess.STDOUT,
                                    timeout=args.timeout)
    except subprocess.TimeoutExpired:
        print(f"Tinkwanios did not complete in {args.timeout}s")
        return 1
    data = log.read_bytes()
    print(data.decode("latin1"), end="")
    if result.returncode or expected not in data.splitlines():
        return 1
    try:
        verify_clean_log(log)
    except RuntimeError as err:
        print(err, file=sys.stderr)
        return 1
    if not args.upstream:
        try:
            check_png(drive)
        except (OSError, ValueError) as err:
            print(f"Encoded image oracle failed: {err}")
            return 1
    return 0


def run_desktop(args, out, drive):
    log = out / "run.log"
    print(f"Tinkwanios drive and log: {out}", flush=True)
    with guest([args.binary], drive, log, video=args.video) as proc:
        wait_for(args.timeout, lambda: read_text(drive / "TinkDesktopComplete") == "PASS", proc)
        status = read_text(drive / "TinkDesktopComplete")
        progress = read_text(drive / "TinkDesktopProgress")
        print(f"Last observed suite progress: {progress or '(before first milestone)'}")
        if status != "PASS":
            failure = read_text(drive / "TinkDesktopFailure")
            if failure:
                print(failure)
            if args.video == "x11" and proc.poll() is None:
                screenshot = shutil.which("magick") or shutil.which("import")
                if screenshot:
                    command = [screenshot, "import"] if Path(screenshot).name == "magick" else [screenshot]
                    subprocess.run([*command, "-window", "root", out / "last.png"],
                                   timeout=5, check=False)
            print(f"Exact suite did not complete (guest status: {proc.poll()}); see {log}")
            return 1
        code = proc.wait(timeout=10)
        try:
            verify_clean_log(log)
        except RuntimeError as err:
            print(err, file=sys.stderr)
            return 1
        return int(code != 0)


if __name__ == "__main__":
    raise SystemExit(main())
