#!/usr/bin/env python3
"""Verify the saver is presented by the JVM desktop and responds to real input."""
import argparse
from pathlib import Path
import subprocess as sp
import sys
import tempfile
import time

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[3] / "workload"))
from run import ROOT, await_shell, await_value, capture, guest_process, save_ppm


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--jar", required=True, type=lambda s: Path(s).resolve(strict=True))
    args = parser.parse_args()
    out = Path(tempfile.mkdtemp(prefix="tinkwanios-screensaver-jvm."))
    print(f"JVM screen saver artifacts: {out}", flush=True)
    keyboard = out / "keys"
    sp.run(["cc", ROOT / "tests/workload/gui_input_x11.c", "-lX11", "-lXtst", "-o", keyboard],
           check=True)
    command = [ROOT / "ports/jvm/tools/bazel_jvm.sh", "run", args.jar]
    with guest_process(command, out, out / "guest.log", "x11", XDG_STATE_HOME=str(out)) as proc:
        def send(action):
            sp.run([keyboard, str(proc.pid), action], check=True, timeout=10)

        def saver_frame():
            frame = capture()
            if frame and frame.count(b"\0") > len(frame) * .995 and b"\xff\xff\xff" in frame:
                return frame
            return None

        await_shell(proc, 70, ">", stock=True)
        send("focus")
        send(":SetScreenSaverTimeout(1);")
        save_ppm(out / "idle.ppm", await_value(proc, 12, "default screen saver frame", saver_frame))
        send("Shift_L")
        save_ppm(out / "restored.ppm", await_shell(proc, 5, ">", stock=True))
        send(":SetScreenSaverTimeout(0);")
        deadline = time.monotonic() + 4
        while time.monotonic() < deadline:
            if proc.poll() is not None or saver_frame():
                raise RuntimeError("desktop did not stay visible with screen saver disabled")
            time.sleep(.15)
        # Register a normal live-compiled HolyC callback. Confirm it runs in
        # the manager and reaches the presented frame, not just the setter.
        (out / "SaverProbe.HC").write_text(
            'U0 SaverProbe(CDC *dc,I64 frame) { DCFill(dc,RED); }\n'
            'gr.fp_draw_ss=&SaverProbe; SetScreenSaverTimeout(1);\n', encoding="ascii")
        send(':#include "T:/SaverProbe.HC";')

        def callback_frame():
            frame = capture()
            return frame if frame and frame.count(b"\xaa\0\0") > len(frame) * .33 else None

        save_ppm(out / "callback.ppm", await_value(proc, 12, "registered HolyC save callback", callback_frame))
        send("Shift_L")
        await_shell(proc, 5, ">", stock=True)
        send(":SetScreenSaverTimeout(0); gr.fp_draw_ss=0;")
        print("PASS: default and live HolyC screen saver frames, real keyboard wake, disable")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
