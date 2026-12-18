#!/usr/bin/env python3
"""TempleOS workloads, including automated RGB checks on the presented SDL or JVM window."""
import argparse
import base64
import hashlib
import io
import json
import os
from pathlib import Path
import re
import shutil
import sys
import subprocess as sp
import tempfile
import time
import zipfile

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
from harness_core import ROOT, boot_task, guest, guest_command, guest_process, stage_drive, wait_for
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
    # The only window is the unscaled guest display; no window manager or PNG.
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


def collision(proc, drive, folder, seconds, *, prompt_row=4, stock=False):
    def circles():
        rgb = capture()
        if rgb is None:
            return None
        # The desktop shell runs Collision inside a window, unlike WinMax.
        windowed = drive is None and not stock
        area = (224, 8*prompt_row, 632, 8*(prompt_row+23)) if windowed else (20, 64, 620, 458)
        ink = band(rgb, PALETTE[4], *area)
        count = ink.count(1)
        minimum = 1250 if stock else (1500 if windowed else 1800)
        if not minimum < count < 3400:
            return None
        # Stock AutoComplete's standby text can exceed the red threshold
        # on its own. Require ink and motion below the pane, not in its text.
        motion = ink[len(ink)//2:] if stock else ink
        if stock and motion.count(1) < 180:
            return None
        return motion, count, rgb

    before, initial_red, first = await_value(proc, seconds, "Collision red circles", circles)
    save_ppm(folder/"collision-before.ppm", first)

    def moving_circles():
        nonlocal before, initial_red
        sample = circles()
        if sample is None:
            return None
        motion, count, rgb = sample
        if abs(count - initial_red) > initial_red * 0.2:
            # A partially drawn opening frame can pass the ink floor.
            # Compare motion only after two similarly populated frames.
            before, initial_red = motion, count
            save_ppm(folder/"collision-before.ppm", rgb)
            return None
        if sum(a != b for a, b in zip(before, motion)) < 180:
            return None
        return sample

    _, moved_red, rgb = await_value(proc, seconds, "Collision movement", moving_circles)
    save_ppm(folder/"collision.ppm", rgb)
    if drive is not None:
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
    def scene_ok(rgb):
        # Lower viewport excluding bottom-right minimap and right popup area.
        lower = b"".join(rgb[(y*W)*3:(y*W+480)*3] for y in range(140, H))
        road_dkgray = lower.count(PALETTE[8])
        shoulder_red = lower.count(PALETTE[4])
        shoulder_white = lower.count(PALETTE[15])
        sky_ltcyan = rgb.count(PALETTE[11])
        ground_yellow = rgb.count(PALETTE[14])
        blank_white = rgb.count(PALETTE[15])
        return (
            blank_white < W * H * 0.4
            and road_dkgray >= 30000
            and shoulder_red >= 40
            and shoulder_white >= 40
            and sky_ltcyan >= 6000
            and ground_yellow >= 15000
        ), {
            "road_dkgray": road_dkgray,
            "shoulder_red": shoulder_red,
            "shoulder_white": shoulder_white,
            "sky_ltcyan": sky_ltcyan,
            "ground_yellow": ground_yellow,
            "blank_white": blank_white,
        }

    def rendered():
        rgb = capture()
        if rgb is None:
            return None
        colors = len({rgb[i:i+3] for i in range(0, len(rgb), 21)})
        ok, _ = scene_ok(rgb)
        if not ok or colors < 8:
            return None
        return (rgb, colors)

    first, colors = await_value(proc, seconds, "Varoom first frame", rendered)
    save_ppm(folder/"varoom-before.ppm", first)

    # Verify multi-frame stability across 15 consecutive frames: zero blank/white
    # flicker frames, persistent 3D road and red/white shoulders, and live motion.
    frames = [first]
    max_diff = 0
    for idx in range(15):
        time.sleep(0.08)
        rgb = capture()
        if rgb is None:
            raise RuntimeError(f"Varoom frame {idx} capture failed")
        ok, metrics = scene_ok(rgb)
        if not ok:
            save_ppm(folder/f"varoom-flicker-{idx}.ppm", rgb)
            raise RuntimeError(f"Varoom flicker/missing road at frame {idx}: {metrics}")
        diff = sum(1 for i in range(0, len(first), 21) if rgb[i:i+3] != first[i:i+3])
        if diff > max_diff:
            max_diff = diff
        frames.append(rgb)

    if max_diff < 100:
        def animated():
            frame = rendered()
            if frame is None:
                return None
            rgb, _ = frame
            diff = sum(1 for i in range(0, len(first), 21) if rgb[i:i+3] != first[i:i+3])
            return (rgb, diff) if diff >= 100 else None

        second, max_diff = await_value(proc, seconds, "Varoom animated frame", animated)
    else:
        second = frames[-1]

    save_ppm(folder/"varoom.ppm", second)
    extra = {}
    if drive is not None:
        mp_file = drive/"VaroomMpCnt"
        mp_raw = await_value(proc, seconds, "Varoom mp_cnt", lambda: mp_file.read_text().strip() if mp_file.is_file() else None)
        guest_mp_cnt = int(mp_raw)
        host_cpus = len(os.sched_getaffinity(0)) if hasattr(os, "sched_getaffinity") else (os.cpu_count() or 1)
        if host_cpus > 1 and guest_mp_cnt <= 1:
            raise RuntimeError(f"GUI boot reported mp_cnt={guest_mp_cnt} with {host_cpus} host CPUs")
        extra["guest_mp_cnt"] = guest_mp_cnt
        extra["host_cpus"] = host_cpus
        (drive/"VaroomDone").touch()
    return {**summarize(second), "unique_colors": colors, "changed_samples": max_diff, "stable_frames": len(frames), **extra}


EDITOR_BEFORE = b"First line of the editor fixture\nSecond line has different text\nThird line survives saving\n"
# A DolDoc save persists the cursor after the newly typed Z.
EDITOR_AFTER = b"Z\x05" + EDITOR_BEFORE
TESTS = {"raster": raster, "collision": collision, "editor": editor, "sprite": sprite, "varoom": varoom, "utilities": None}


# The JAR boots straight into an interactive desktop. It has no native
# HomeKeyPlugIns startup hook or FileWrite handshake. Drive the real prompt
# via XTest and look for the stock FontStd glyphs in the presented frame.
GLYPHS = tuple(int(h, 16) for h in re.findall(rb"0x([\da-fA-F]{16})",
                                              (ROOT/"Src/FontStd.HC").read_bytes())[:256])
INK = (1 << 56)-1  # Reserve scanline 7 for underlining on clickable text.


def await_shell(proc, seconds, text, *, find_row=False, stock=False, column=None, ac=False, underline=False,
                absent=False):
    background = PALETTE[7 if ac else 15]

    def glyph(rgb, col, row):
        start = (8*row*W + 8*col)*3
        return sum(1 << (y*8+x) for y in range(7 if underline or ac else 8) for x in range(8)
                   if rgb[(i := start+(W*y+x)*3):i+3] != background)

    glyphs = [GLYPHS[ord(c)] & (INK if underline or ac else -1) for c in text]
    # The answer follows the time and hex value. The number of timer digits
    # can vary, and a game may clear the document before returning.
    if column is not None:
        cols = (column,)
    elif stock:
        # The maximized stock terminal shows a drive prompt at the left
        # and a compact result line below it (not the legacy test pane).
        cols = (4,) if text.startswith(">") else range(16, 56)
    else:
        cols = (28,) if text == ">" else range(51, 58)

    def shown():
        rgb = capture()
        if rgb:
            for row in (range(2, 59) if stock else range(4, 30)):
                for col in cols:
                    if all(glyph(rgb, col+n, row) == target for n, target in enumerate(glyphs)):
                        if absent:
                            return None
                        return row if find_row else rgb
            if absent:
                return rgb
        return None

    condition = "dismissed popup " if absent else "visible shell "
    return await_value(proc, seconds, condition + text, shown)


def talons(proc, folder, seconds):
    def flight(previous=None):
        rgb = capture()
        if not rgb:
            return None
        # Ignore the menu, border and clock. DrawHorizon fills the sky LTCYAN.
        scene = b"".join(rgb[(y*W+64)*3:(y*W+576)*3] for y in range(64, 400))
        sky = sum(scene[i:i+3] == PALETTE[11] for i in range(0, len(scene), 3))
        if scene != previous and sky > 4000:
            return rgb, scene, sky
        return None

    first, scene, before = await_value(proc, seconds, "Talons sky", flight)
    save_ppm(folder/"talons-before.ppm", first)
    second, _, after = await_value(proc, seconds, "Talons movement", lambda: flight(scene))
    save_ppm(folder/"talons.ppm", second)
    return {"sky_before": before, "sky_after": after}


def training_test(proc, seconds, send, folder):
    def panel(column, label):
        return await_shell(proc, seconds, label, column=column, ac=True, stock=True)

    for name, keys, col, label in (
        ("ctrl", ["Control_L"], 42, "Edit/Autocomplete"),
        ("alt", ["Alt_L"], 41, "Edit/Undo"),
        ("ctrl-alt", ["Control_L", "Alt_L"], 51, "Break"),
        ("ctrl-shift", ["Control_L", "Shift_L"], 58, "Definition"),
    ):
        for key in keys:
            send("+"+key)
        try:
            save_ppm(folder/("training-"+name+".ppm"), panel(col, label))
        finally:
            for key in reversed(keys):
                send("-"+key)
        panel(71, "StandBy")
    return {"training": ["ctrl", "alt", "ctrl-alt", "ctrl-shift"]}


def desktop(proc, name, keys, folder, seconds, completion=False, popups=False, training=False):
    def send(action):
        sp.run([keys, str(proc.pid), action], check=True, timeout=10)

    def startup_ready():
        if not (folder/"guest.log").exists():
            return None
        log = (folder/"guest.log").read_text(errors="replace")
        if "boot-guest-startup " in log:
            return ("stock",)
        if "boot-doldoc-open " in log:
            return ("legacy",)
        return None

    stock = await_value(proc, seconds, "desktop startup", startup_ready)[0] == "stock"
    prompt_row = await_shell(proc, seconds, ">", find_row=True, stock=stock)
    send("focus")
    time.sleep(0.2)
    result = {}
    if name == "shell" and completion:
        # Physical shortcut from Src/DocPutKey.HC. Check both the worker's
        # suggestion and the inserted suffix on the focused terminal.
        send("=DocNe")
        def choices():
            return await_shell(proc, seconds, "F01 DocNew", stock=stock, column=51, ac=True)

        save_ppm(folder/"choices.ppm", choices())
        if popups:
            send("Ctrl+Shift+F1")
            save_ppm(folder/"source.ppm", await_shell(proc, seconds, "DocNew(U8 *filename", stock=True, column=14))
            send("Escape")
            # The autocomplete pane remains visible behind the source popup.
            # Seeing F01 DocNew alone does not mean Ctrl+F1 reaches the shell.
            await_shell(proc, seconds, "DocNew(U8 *filename", stock=True, column=14, absent=True)
            choices()
            result["source"] = "DocNew"

        send("Ctrl+F1")
        save_ppm(folder/"completed.ppm", await_shell(proc, seconds, ">DocNew", stock=stock))
        for _ in "DocNew":
            send("BackSpace")
        result["completion"] = "DocNew"
        if popups:
            send("=Computer")
            await_shell(proc, seconds, "Word:Computer", stock=True, column=51, ac=True)
            send("Ctrl+Shift+0")
            save_ppm(folder/"definition.ppm", await_shell(proc, seconds, "One who computes.", stock=True, column=5))
            send("Escape")
            await_shell(proc, seconds, "One who computes.", stock=True, column=5, absent=True)
            await_shell(proc, seconds, "Word:Computer", stock=True, column=51, ac=True)
            for _ in "Computer":
                send("BackSpace")
            result["definition"] = "Computer"
        if training:
            result.update(training_test(proc, seconds, send, folder))
        if popups:
            # Open Quick Start using the actual guest cursor and link callback.
            send("click:168,52")
            save_ppm(folder/"quick-start.ppm", await_shell(proc, seconds, "The cmd line feeds", stock=True, column=1))
            send("Escape")
            time.sleep(.6)
            result["quick_start"] = "CmdLineOverview.DD"
            send("F1")
            save_ppm(folder/"help.ppm", await_shell(proc, seconds, "Keyboard Ctrls",
                     stock=True, column=4, underline=True))
            send("Escape")
            time.sleep(.6)
            result["help"] = "HelpIndex.DD"
            send("+Shift_L")
            try:
                send("F1")
            finally:
                send("-Shift_L")
            save_ppm(folder/"about.ppm", await_shell(proc, seconds, "Websites:", stock=True, column=1))
            send("Escape")
            time.sleep(.6)
            result["about"] = "AboutTempleOS.DD"
            # Main.DD exercises stock syntax highlighting and an embedded
            # binary sprite. Confirm large filled regions, not just its text.
            send("click:348,52")
            guide = await_shell(proc, seconds, "Welcome to the sexiest HolyC", stock=True, column=3)
            save_ppm(folder/"guide.ppm", guide)
            banner = b"".join(guide[(row*W+9)*3:(row*W+365)*3] for row in range(106, 169))
            if any(sum(banner[i:i+3] == PALETTE[c] for i in range(0, len(banner), 3)) < 500
                   for c in (9, 10, 13)):
                raise AssertionError("Main.DD banner is missing filled regions")
            send("Escape")
            time.sleep(.6)
            result["guide"] = "AiwniosHelp/Main.DD"
    if name == "shell":
        # Enter the device bindings through live HolyC, not from the GUI event bridge.
        send(":I64 ProbeDevices(){MsUpdate(64,72,137,0,0);CheckForKBData;SndFreq(0);return ms.presnap.z;}")
        send(":ProbeDevices;")
        await_shell(proc, seconds, "=137", stock=stock)
        result["device_probe"] = 137
        send(':#include "T:/VfsProbe.HC";')
        send(":ProbeVfs;")
        await_shell(proc, seconds, "=139", stock=stock)
        result["vfs_probe"] = 139
        send(':#include "T:/JvmSound.HC";')
        send(":ProbeSound;")
        await_shell(proc, seconds, "=143", stock=stock)
        result["sound_probe"] = 143
    send(":95-10;")
    save_ppm(folder/"boot.ppm", await_shell(proc, seconds, "=85", stock=stock))
    if name != "shell":
        send(f':#include "T:/Demo/Games/{GAMES[name]}";')
        if name == "talons":
            result = talons(proc, folder, seconds)
            send("Right")
            time.sleep(0.4)
        elif name == "collision":
            result = collision(proc, None, folder, seconds, prompt_row=prompt_row, stock=stock)
        else:
            result = TESTS[name](proc, None, folder, seconds)
        send("Escape")
        await_shell(proc, seconds, ">", stock=stock)
        if name == "talons":
            send(":roll!=0;")
            await_shell(proc, seconds, "=1", stock=stock)
    send(":21*2+9;")
    save_ppm(folder/"shell.ppm", await_shell(proc, seconds, "=51", stock=stock))
    send("close")
    return result


def verify_desktop(log, name):
    lines = log.read_text().splitlines()
    if "boot-doldoc-open 17 3 3F68CE431B80E93B" not in lines and not any(
            re.fullmatch(r"boot-guest-startup \d+ 3 \d+ \d+ \d+ \d+", line) for line in lines):
        raise RuntimeError("no formatted DolDoc proof")
    body = next((line.split()[1] for line in lines if line.startswith("boot-guest-shell-doc ")), "")
    text = base64.b64decode(body, validate=True).decode()
    if "Compiler:" in text or "Except:" in text or not re.search(r">21\*2\+9;\n[^\n]*=51\n", text):
        raise RuntimeError(f"guest did not recover its shell: {text!r}")
    if name == "talons" and not re.search(r">roll!=0;\n[^\n]*=1\n", text):
        raise RuntimeError(f"Right did not change Talons roll: {text!r}")


GAMES = {"collision": "Collision.HC", "sprite": "ElephantWalk.HC",
         "varoom": "Varoom.HC", "talons": "Talons.HC"}
JVM_CASES = ("shell", "collision", "talons", "varoom")


def run(args, folder, name):
    folder.mkdir()
    log = folder/"guest.log"
    with tempfile.TemporaryDirectory(prefix="aiwn-workload-") as temp:
        drive = Path(temp)
        if name in GAMES and not args.bundled:
            path = Path("Demo/Games") / GAMES[name]
            (drive / path.parent).mkdir(parents=True)
            shutil.copyfile(args.assets / path, drive / path)
        if args.jar:
            if name == "shell":
                shutil.copyfile(HERE/"JvmSound.HC", drive/"JvmSound.HC")
                (drive/"VfsProbe.TXT").write_bytes(b"JVM")
                (drive/"VfsProbe.HC").write_text(
                    'I64 ProbeVfs(){I64 n;U8 *p=FileRead("T:/VfsProbe.TXT",&n);'
                    'I64 ok=p && n==3 && *p==74;Free(p);'
                    'CDirEntry *d=FilesFind("T:/VfsProbe*.TXT");'
                    'ok=ok && d && !d->next && FileFind("T:/VfsProbe.TXT");DirTreeDel(d);return 139*ok;}\n'
                )
            options = os.getenv("JAVA_TOOL_OPTIONS", "") + " -Dhcrt.graphicsShellVerify=true"
            command = [ROOT/"ports/jvm/tools/bazel_jvm.sh", "run", args.jar]
            run_guest = guest_process(command, drive, log, "x11", XDG_STATE_HOME=temp,
                                      JAVA_TOOL_OPTIONS=options)
        else:
            handler = TESTS[name]
            stage_drive(drive, args.boot, args.assets)
            source = (HERE / (name + ".HC")).read_bytes()
            if name == "editor":
                (drive/"Editor.DD").write_bytes(EDITOR_BEFORE)
            if handler:
                (drive/"Workload.HC").write_bytes(source)
                boot_task(drive, "T:/Workload.HC", "Workload")
            else:
                (drive/"Workload.HC").write_bytes(source+b"\nExitAiwnios(0);\n")
            flags = [] if handler else ["-c", "Workload.HC"]
            run_guest = guest(args.command, drive, log, *flags,
                              video=args.video_driver if handler else "dummy")
        with run_guest as proc:
            try:
                if args.jar:
                    with zipfile.ZipFile(args.jar) as image:
                        completion = "HcrtAutoComplete.class" in image.namelist()
                        popups = "boot/ACDefs.DATA" in image.namelist()
                        training = "aiwnios/runtime/HcrtTraining.class" in image.namelist()
                    result = desktop(proc, name, args.keys, folder, args.timeout, completion, popups, training)
                else:
                    result = handler(proc, drive, folder, args.timeout) if handler else {}
                if proc.wait(timeout=args.timeout):
                    raise RuntimeError(f"guest exited {proc.returncode}")
            except (RuntimeError, sp.SubprocessError):
                if (args.jar or handler) and proc.poll() is None:
                    shot = capture()
                    if shot is not None:
                        save_ppm(folder/"last.ppm", shot)
                raise
            if args.jar:
                verify_desktop(log, name)
                return {"case": name, "status": "pass", "shell_answer": 51, **result}
            marker = {"utilities": "UtilitiesPassed", "collision": "CollisionReturned",
                      "editor": "EditorReturned", "sprite": "SpriteReturned",
                      "varoom": "VaroomReturned"}.get(name)
            if marker and not (drive/marker).is_file():
                raise RuntimeError(f"missing guest marker: {marker}")
            return {"case": name, "status": "pass", **result}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--assets", type=Path, default=ROOT)
    target = parser.add_mutually_exclusive_group(required=True)
    target.add_argument("--boot", type=Path, help="directory with the native boot images")
    target.add_argument("--jar", type=Path, help="run an executable Aiwnios JAR in a private Xvfb")
    parser.add_argument("--case", action="append", choices=sorted(set(TESTS).union(JVM_CASES)))
    parser.add_argument("--bundled", action="store_true",
                        help="verify boot/drive-t.zip in --jar and run game cases from an empty directory")
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--timeout", type=float)
    parser.add_argument("--xvfb-ready", action="store_true", help=argparse.SUPPRESS)
    parser.add_argument("--video-driver", choices=("x11", "windows"), default="x11")
    parser.add_argument("command", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    args.command = guest_command(args.command)
    if args.jar:
        args.jar = args.jar.resolve()
        if not args.jar.is_file() or args.command or args.video_driver != "x11":
            parser.error("--jar needs an existing JAR, X11 and no native runner")
        if args.bundled:
            with zipfile.ZipFile(args.jar) as image:
                if "boot/drive-t.zip" not in image.namelist():
                    parser.error("--bundled JAR is missing boot/drive-t.zip")
                with zipfile.ZipFile(io.BytesIO(image.read("boot/drive-t.zip"))) as drive_zip:
                    entries = set(drive_zip.namelist())
            required = ("Src/KMain.HC", "Doc/HelpIndex.DD", "God/Vocab.DD",
                        "Demo/Games/Collision.HC", "Demo/Games/Talons.HC")
            missing = [p for p in required if p not in entries]
            if missing:
                parser.error("--bundled boot/drive-t.zip is missing: " + ", ".join(missing))
    elif args.bundled:
        parser.error("--bundled requires --jar")
    elif not args.command:
        parser.error("provide the binary or runner after --")
    if args.timeout is None:
        args.timeout = 90 if args.jar else 30
    if args.timeout <= 0:
        parser.error("--timeout must be positive")
    args.assets = args.assets.resolve()
    supported = JVM_CASES if args.jar else TESTS
    cases = args.case or (JVM_CASES if args.jar else list(TESTS))
    if any(c not in supported for c in cases):
        parser.error("supported cases for this target: " + ", ".join(supported))
    if len(set(cases)) != len(cases):
        parser.error("duplicate --case")
    if args.jar or any(TESTS[c] for c in cases):
        if not (shutil.which("import") or shutil.which("magick")):
            parser.error("GUI cases require ImageMagick")
        if not args.xvfb_ready:
            if os.getenv("AIWN_HEADED") == "1" and os.getenv("DISPLAY"):
                pass
            elif shutil.which("xvfb-run") and shutil.which("xauth"):
                xvfb_env = os.environ.copy()
                for var in ("DISPLAY", "WAYLAND_DISPLAY", "WAYLAND_SOCKET"):
                    xvfb_env.pop(var, None)
                xvfb_env["SDL_VIDEODRIVER"] = "x11"
                xvfb_env["SDL_AUDIODRIVER"] = "dummy"
                return sp.call(["xvfb-run", "-n", "120", "-a",
                                "-s", "-screen 0 640x480x24 -noreset -extension GLX",
                                sys.executable, "-B", str(HERE/"run.py"),
                                "--xvfb-ready", *sys.argv[1:]], env=xvfb_env)
            else:
                if args.jar:
                    parser.error("--jar requires xvfb-run and xauth for keyboard input")
                if not os.getenv("DISPLAY"):
                    parser.error("GUI cases require Xvfb and xauth (or AIWN_HEADED=1 with an active DISPLAY)")
        if not os.getenv("DISPLAY"):
            parser.error("missing Xvfb DISPLAY")
    args.out.mkdir(parents=True, exist_ok=True)
    if any((args.out/c).exists() for c in cases):
        parser.error("use an output directory without previous runs of these cases")
    with tempfile.TemporaryDirectory(prefix="aiwn-gui-") as tools:
        if args.jar:
            args.keys = Path(tools)/"keys"
            sp.run(["cc", HERE/"gui_input_x11.c", "-lX11", "-lXtst", "-o", args.keys], check=True)
        return run_cases(args, cases)


def run_cases(args, cases):
    failed = False
    for case in cases:
        try:
            result = run(args, args.out/case, case)
        except (RuntimeError, ValueError, OSError, sp.SubprocessError) as err:
            result = {"case": case, "status": "fail", "detail": str(err)}
            failed = True
        line = json.dumps(result, sort_keys=True)
        print(line, flush=True)
        with (args.out/"results.jsonl").open("a") as out:
            out.write(line + "\n")
    return int(failed)


if __name__ == "__main__":
    raise SystemExit(main())
