#!/usr/bin/env python3
"""TempleOS workloads, including automated RGB checks on the presented SDL window."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import sys
import subprocess as sp
import tempfile

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
from harness_core import ROOT, boot_task, guest, guest_command, stage_drive, wait_for
W, H = 640, 480
# TempleOS standard 16-color RGB values, not sampled from the renderer.
PALETTE = tuple(bytes.fromhex(c) for c in (
    "000000 0000aa 00aa00 00aaaa aa0000 aa00aa aa5500 aaaaaa "
    "555555 5555ff 55ff55 55ffff ff5555 ff55ff ffff55 ffffff"
).split())


def expected(recolor=False):
    """Analytic oracle. No generated screenshot is accepted as its own baseline."""
    palette = list(PALETTE)
    if recolor:
        palette[12] = bytes.fromhex("ee8822")
    rgb = bytearray(palette[8] * (W * H))

    def rect(x, y, w, h, color):
        x1, x2 = max(x, 0), min(x+w, W)
        stripe = palette[color] * (x2-x1)
        for row in range(max(y, 0), min(y+h, H)):
            i = (row*W+x1)*3
            rgb[i:i+len(stripe)] = stripe

    for n in range(16):
        rect(n*40, 0, 40, 128, n)
    rect(-11, 150, 29, 30, 14)
    rect(622, 460, 30, 30, 3)
    rect(100, 180, 180, 160, 1)
    rect(116, 200, 10, 25, 12)
    rect(135, 203, 18, 16, 10)
    rect(120, 350, 261, 1, 15)
    for n in range(52):
        rect(320+n*5, 150+n*5, 4, 3, 1+n%15)
    return bytes(rgb)


def save_ppm(path, rgb):
    path.write_bytes(f"P6\n{W} {H}\n255\n".encode() + rgb)


def capture():
    # Capture the isolated 640x480 Xvfb display, not the guest backing buffer.
    # The only window is the unscaled SDL display; no window manager or PNG.
    cmd = ["magick", "import"] if shutil.which("magick") else ["import"]
    result = sp.run([*cmd, "-window", "root", "-depth", "8",
                    "rgb:-"], capture_output=True, timeout=5)
    if result.returncode:
        return None
    if len(result.stdout) != W * H * 3:
        raise ValueError(f"expected a {W}x{H} RGB frame; got {len(result.stdout)} bytes")
    return result.stdout


def compare(got, want):
    count, first = 0, None
    for i in range(0, len(want), 3):
        if got[i:i+3] != want[i:i+3]:
            count += 1
            if first is None:
                p = i//3
                first = {"xy": [p%W, p//W], "actual": got[i:i+3].hex(),
                         "expected": want[i:i+3].hex()}
    return {"different_pixels": count, "first": first}


def summarize(rgb):
    return {"sha256": hashlib.sha256(rgb).hexdigest(), "pixels": W*H}


def await_value(proc, seconds, what, check):
    result = wait_for(seconds, check, proc)
    if result is not None:
        return result
    if proc.poll() is not None:
        raise RuntimeError(f"guest exited {proc.returncode} while awaiting {what}")
    raise RuntimeError(f"timed out: {what}")


def exact_frame(proc, timeout, folder, name, recolor):
    want = expected(recolor)
    last = None

    def check():
        nonlocal last
        last = capture()
        return last if last == want else None

    try:
        rgb = await_value(proc, timeout, name, check)
    except RuntimeError as err:
        save_ppm(folder / (name + "-expected.ppm"), want)
        if last is not None:
            save_ppm(folder / (name + "-actual.ppm"), last)
            raise RuntimeError(f"{err}: {compare(last, want)}") from err
        raise
    return {**summarize(rgb), "different_pixels": 0}


def band(rgb, color, x1, y1, x2, y2):
    return bytes(rgb[(y*W+x)*3:(y*W+x)*3+3] == color
                 for y in range(y1, y2) for x in range(x1, x2))


def raster(proc, drive, folder, seconds):
    await_value(proc, seconds, "raster fixture", lambda: (drive/"RasterReady").exists())
    standard = exact_frame(proc, seconds, folder, "standard", False)
    (drive/"PaletteNext").touch()
    await_value(proc, seconds, "palette change", lambda: (drive/"PaletteReady").exists())
    recolored = exact_frame(proc, seconds, folder, "recolored", True)
    (drive/"RasterDone").touch()
    return {"standard": standard, "recolored": recolored}


def collision(proc, drive, folder, seconds):
    def moving_circles(previous=None, previous_count=None):
        rgb = capture()
        if rgb is None:
            return None
        ink = band(rgb, PALETTE[4], 20, 64, 620, 458)
        count = ink.count(1)
        if not 1800 < count < 3400:
            return None
        if previous is not None:
            if abs(count - previous_count) > previous_count * 0.2:
                return None
            if sum(a != b for a, b in zip(previous, ink)) < 180:
                return None
        return ink, count, rgb

    before, initial_red, _ = await_value(proc, seconds, "Collision red circles", moving_circles)
    _, moved_red, rgb = await_value(proc, seconds, "Collision movement",
                                    lambda: moving_circles(before, initial_red))
    save_ppm(folder/"collision.ppm", rgb)
    (drive/"CollisionDone").touch()
    return {"red_pixels_before": initial_red, "red_pixels_after": moved_red}


def sprite(proc, drive, folder, seconds):
    def measure():
        rgb = capture()
        if rgb is None:
            return None
        ink = band(rgb, PALETTE[7], 90, 100, 550, 385)
        rows = [ink[i:i+460].count(1) for i in range(0, len(ink), 460)]
        count = sum(rows)
        # The source asset has a blue eye set into the grey head. Exclude
        # similarly sized grey portions of the boot UI from the first sample.
        eye = band(rgb, PALETTE[1], 170, 140, 320, 325).count(1)
        if not (15000 < count < 34000 and 4 <= eye <= 70):
            return None
        y = 100 + sum(i*n for i, n in enumerate(rows)) / count
        return y, count, rgb

    def initial():
        result = measure()
        return result if result and 190 < result[0] < 233 else None

    y, before, rgb = await_value(proc, seconds, "ElephantWalk sprite", initial)
    save_ppm(folder/"sprite-before.ppm", rgb)
    (drive/"SpriteDown").touch()

    def moved():
        result = measure()
        return (result if result and 20 < result[0]-y < 46
                and abs(result[1]-before) < before * 0.2 else None)

    moved_y, after, rgb = await_value(proc, seconds, "sprite moved down", moved)
    save_ppm(folder/"sprite.ppm", rgb)
    (drive/"SpriteDone").touch()
    return {"sprite_pixels_before": before, "sprite_pixels_after": after,
            "vertical_shift": round(moved_y-y, 2)}


def editor(proc, drive, folder, seconds):
    # The first lines should occupy several separated text rows. Do not count
    # the title bar, the cursor or the desktop as evidence of document drawing.
    def rendered():
        rgb = capture()
        if rgb is None:
            return None
        ink = band(rgb, PALETTE[0], 24, 16, 216, 80)
        rows = [ink[y:y+192].count(1) for y in range(0, len(ink), 192)]
        return rgb if sum(4 <= n <= 135 for n in rows) >= 14 else None

    rgb = await_value(proc, seconds, "editor text rendered", rendered)
    save_ppm(folder/"editor.ppm", rgb)
    (drive/"EditorInput").touch()

    def saved():
        try:
            return (drive/"Editor.DD").read_bytes() == EDITOR_AFTER
        except FileNotFoundError:
            return False

    try:
        await_value(proc, seconds, "edited file saved", saved)
    except RuntimeError as err:
        actual = (drive/"Editor.DD").read_bytes()
        (folder/"editor-actual.txt").write_bytes(actual)
        raise RuntimeError(f"{err}: {actual[:120]!r}") from err

    def line(frame, y):
        return band(frame, PALETTE[0], 24, y, 240, y+8)

    def updated():
        frame = capture()
        if frame is None:
            return None
        changed = sum(a != b for a, b in zip(line(rgb, 16), line(frame, 16)))
        return frame if changed >= 40 and line(frame, 32) == line(rgb, 32) else None

    changed = await_value(proc, seconds, "edited line repainted", updated)
    save_ppm(folder/"editor-edited.ppm", changed)
    (drive/"EditorDone").touch()
    return {"saved_bytes": len(EDITOR_AFTER), "first_line_repainted": True}


def varoom(proc, drive, folder, seconds):
    def rendered():
        rgb = capture()
        if rgb is None:
            return None
        colors = len({rgb[i:i+3] for i in range(0, len(rgb), 21)})
        return (rgb, colors) if colors >= 8 else None

    first, colors = await_value(proc, seconds, "Varoom first frame", rendered)
    save_ppm(folder/"varoom-before.ppm", first)

    def animated():
        rgb = capture()
        if rgb is None:
            return None
        diff = sum(1 for i in range(0, len(first), 21) if rgb[i:i+3] != first[i:i+3])
        return (rgb, diff) if diff >= 100 else None

    second, diff = await_value(proc, seconds, "Varoom animated frame", animated)
    save_ppm(folder/"varoom.ppm", second)
    (drive/"VaroomDone").touch()
    return {**summarize(second), "unique_colors": colors, "changed_samples": diff}


EDITOR_BEFORE = b"First line of the editor fixture\nSecond line has different text\nThird line survives saving\n"
# A DolDoc save persists the cursor after the newly typed Z.
EDITOR_AFTER = b"Z\x05" + EDITOR_BEFORE
TESTS = {"raster": raster, "collision": collision, "editor": editor, "sprite": sprite, "varoom": varoom, "utilities": None}


def run(args, folder, name):
    handler = TESTS[name]
    folder.mkdir()
    with tempfile.TemporaryDirectory(prefix="aiwn-workload-") as temp:
        drive = Path(temp)
        stage_drive(drive, args.boot, args.assets)
        source = (HERE / (name + ".HC")).read_bytes()
        game_file = {"collision": "Collision.HC", "sprite": "ElephantWalk.HC",
                     "varoom": "Varoom.HC"}.get(name)
        if game_file:
            folder_path = Path("Demo/Games") / game_file
            (drive / folder_path.parent).mkdir(parents=True)
            shutil.copyfile(args.assets / folder_path, drive / folder_path)
        elif name == "editor":
            (drive/"Editor.DD").write_bytes(EDITOR_BEFORE)
        if handler:
            (drive/"Workload.HC").write_bytes(source)
            boot_task(drive, "T:/Workload.HC", "Workload")
        else:
            (drive/"Workload.HC").write_bytes(source+b"\nExitAiwnios(0);\n")
        flags = [] if handler else ["-c", "Workload.HC"]
        with guest(args.command, drive, folder/"guest.log", *flags,
                   video=args.video_driver if handler else "dummy") as proc:
            try:
                result = handler(proc, drive, folder, args.timeout) if handler else {}
            except RuntimeError:
                if handler and proc.poll() is None:
                    shot = capture()
                    if shot is not None:
                        save_ppm(folder/"last.ppm", shot)
                raise
            if proc.wait(timeout=args.timeout):
                raise RuntimeError(f"guest exited {proc.returncode}")
            marker = {"utilities": "UtilitiesPassed", "collision": "CollisionReturned",
                      "editor": "EditorReturned", "sprite": "SpriteReturned",
                      "varoom": "VaroomReturned"}.get(name)
            if marker and not (drive/marker).is_file():
                raise RuntimeError(f"missing guest marker: {marker}")
            return {"case": name, "status": "pass", **result}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--assets", type=Path, default=ROOT)
    parser.add_argument("--boot", type=Path, required=True)
    parser.add_argument("--case", action="append", choices=TESTS)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--timeout", type=float, default=30)
    parser.add_argument("--xvfb-ready", action="store_true", help=argparse.SUPPRESS)
    parser.add_argument("--video-driver", choices=("x11", "windows"), default="x11")
    parser.add_argument("command", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    args.command = guest_command(args.command)
    if not args.command:
        parser.error("provide the binary or runner after --")
    if args.timeout <= 0:
        parser.error("--timeout must be positive")
    args.assets = args.assets.resolve()
    cases = args.case or list(TESTS)
    if len(set(cases)) != len(cases):
        parser.error("duplicate --case")
    if any(TESTS[c] for c in cases):
        if not (shutil.which("import") or shutil.which("magick")):
            parser.error("GUI cases require ImageMagick")
        if not args.xvfb_ready:
            if shutil.which("xvfb-run") and shutil.which("xauth"):
                return sp.call(["xvfb-run", "-a", "-n", "120",
                                "-s", "-screen 0 640x480x24 -noreset -extension GLX",
                                sys.executable, "-B", str(HERE/"run.py"),
                                "--xvfb-ready", *sys.argv[1:]])
            if not os.getenv("DISPLAY"):
                parser.error("GUI cases require Xvfb and xauth (or an active DISPLAY)")
        if not os.getenv("DISPLAY"):
            parser.error("missing Xvfb DISPLAY")
    args.out.mkdir(parents=True, exist_ok=True)
    if any((args.out/c).exists() for c in cases):
        parser.error("use an output directory without previous runs of these cases")
    failed = False
    for case in cases:
        try:
            result = run(args, args.out/case, case)
        except (RuntimeError, ValueError, OSError, sp.TimeoutExpired) as err:
            result = {"case": case, "status": "fail", "detail": str(err)}
            failed = True
        line = json.dumps(result, sort_keys=True)
        print(line, flush=True)
        with (args.out/"results.jsonl").open("a") as out:
            out.write(line + "\n")
    return int(failed)


if __name__ == "__main__":
    raise SystemExit(main())
