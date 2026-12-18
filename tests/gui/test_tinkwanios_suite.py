#!/usr/bin/env python3
"""Headless Xvfb test runner for Tinkwanios's OSTestSuite.HC and game suite.

Why this runner exists separately from tests/workload/run.py:
  - tests/workload/run.py checks deep pixel-exact invariants for 4 core fixtures
    (raster, collision, editor, varoom).
  - This runner proves breadth across the integrated Tinkwanios game/app suite
    and misc/OSTestSuite.HC in one fast (~25s) Xvfb GUI session:
      1. Full JIT compilation of misc/OSTestSuite.HC (all 2,812 lines of helper
         and demo definitions) plus execution of its fast core checks (MD5,
         DocComment, SndWave, DC2Png, CompilerFix, RmParTest, HeapLog/MemRep/
         CPURep/SysRepLite, and LineSand screen saver registration).
      2. Live GUI launch, X11 framebuffer verification (non-blank multi-color
         rendering distinct from the shell), and clean Esc/Shift-Esc exit back
         to shell across 18 TempleOS & Tinkwanios games, apps, and demos.
"""
import argparse
from dataclasses import dataclass
import json
import os
from pathlib import Path
import shutil
import subprocess as sp
import sys
import tempfile
import time

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(ROOT / "tests"))
from harness_core import guest, guest_command, read_text, wait_for

W, H = 640, 480


@dataclass(frozen=True)
class GameCase:
    name: str
    cmd: str
    exit_key: str
    pre_key: str = ""
    # Sequence of navigation scan codes to press before confirming each popup
    # with CH_SPACE. Empty tuple means no startup popups.
    popup_nav: tuple[tuple[str, ...], ...] = ()
    settle_ms: int = 350


# Representative cross-section of newly ported Tinkwanios Apps, Demo/Games,
# /AfterEgypt trampoline, and Demo/Graphics. Each exits cleanly back to User.
GAME_CASES = (
    GameCase("tetris", '#include "::/Apps/Tetris/Tetris";', "CH_ESC", pre_key="CH_SPACE"),
    GameCase("minesweeper", '#include "::/Apps/Minesweeper/Run";', "CH_SHIFT_ESC", pre_key="CH_SPACE"),
    GameCase("sokoban", '#include "::/Apps/Sokoban/Run";', "CH_SHIFT_ESC", pre_key="CH_SPACE"),
    GameCase("solitaire", '#include "::/Apps/Solitaire/Run";', "CH_SHIFT_ESC", pre_key="CH_SPACE"),
    GameCase("wordle", '#include "::/Apps/Wordle/Run";', "CH_ESC"),
    GameCase("sudoku", '#include "::/Apps/Sudoku/Run";', "CH_ESC", pre_key="'H'"),
    GameCase("glowufos", '#include "::/Apps/GlowUFOs/GlowUFOs";', "CH_ESC", pre_key="CH_SPACE"),
    GameCase("scorch", '#include "::/Apps/Scorch/Scorch";', "CH_ESC", pre_key="CH_SPACE"),
    GameCase("cube", '#include "::/Apps/Cube/Cube";CubeGame(20,20);', "CH_SHIFT_ESC"),
    GameCase("cf2", '#include "::/Apps/CF2/CF2";', "CH_SHIFT_ESC", pre_key="CH_SPACE"),
    GameCase("birds", '#include "::/Apps/BirdsNBoats/Run";', "CH_SHIFT_ESC"),
    GameCase("spyhunt", '#include "::/Apps/SpyHunt/Run";', "CH_SHIFT_ESC", pre_key="CH_SPACE"),
    # White=Human (YES), Black=AI (RIGHT -> NO) so the 3D board renders
    # immediately and stays responsive to Shift-Esc while still exercising
    # multi-popup cursor navigation and BirthWait task_num sequencing.
    GameCase("chess", '#include "::/Apps/Chess/Run";', "CH_SHIFT_ESC",
             popup_nav=((), ("SC_CURSOR_RIGHT",))),
    GameCase("afteregypt", '#include "::/Apps/AfterEgypt/Run";', "CH_SHIFT_ESC", pre_key="CH_ESC"),
    GameCase("stadium", '#include "::/Demo/Games/Stadium/Stadium";', "CH_SHIFT_ESC"),
    GameCase("cards", '#include "::/Demo/Games/Cards/CardsDemo";', "CH_SHIFT_ESC"),
    GameCase("blackdiamond", '#include "::/Demo/Games/BlackDiamond";', "CH_SHIFT_ESC"),
    GameCase("life", '#include "::/Demo/Graphics/Life";', "CH_SHIFT_ESC"),
)
CASE_BY_NAME = {c.name: c for c in GAME_CASES}
# Curated fast CI subset: exercises OSTestSuite core checks + diverse games
# (2D puzzle, 3D chess w/ multi-popup, minesweeper, sokoban, AfterEgypt
# trampoline, and Demo/Games Stadium) in ~15-25s under Xvfb.
CI_CASE_NAMES = ("tetris", "chess", "minesweeper", "sokoban", "afteregypt", "stadium")


def capture_x11():
    """Capture the 640x480 root X11 framebuffer via ImageMagick."""
    cmd = ["magick", "import"] if shutil.which("magick") else ["import"]
    res = sp.run([*cmd, "-window", "root", "-depth", "8", "rgb:-"],
                 capture_output=True, timeout=5)
    if res.returncode != 0 or len(res.stdout) != W * H * 3:
        return None
    return res.stdout


def frame_stats(rgb):
    """Sample stride-aligned pixels to check color richness and non-blank content."""
    samples = [rgb[i:i + 3] for i in range(0, len(rgb), 39)]
    colors = len(set(samples))
    non_white = sum(1 for px in samples if px != b"\xff\xff\xff")
    return colors, non_white


def save_ppm(path, rgb):
    path.write_bytes(f"P6\n{W} {H}\n255\n".encode("ascii") + rgb)


def stage_suite_drive(drive, boot, assets):
    """Prepare a fresh isolated T: drive with boot images and runtime assets."""
    drive.mkdir(parents=True, exist_ok=True)
    for name in ("HCRT2.BIN", "HCRT2.DBG.Z"):
        shutil.copyfile(boot / name, drive / name)
    for name in ("Src", "God", "Doc", "Apps", "AfterEgypt", "Demo", "misc"):
        src = assets / name
        if not src.exists():
            raise FileNotFoundError(f"missing runtime asset directory: {src}")
        (drive / name).symlink_to(src.resolve(), target_is_directory=True)
    # OSTestSuite.HC references "::/Misc/..."; repo uses lowercase "misc/" to
    # prevent git case-collisions on Windows/macOS checkouts.
    (drive / "Misc").symlink_to((assets / "misc").resolve(), target_is_directory=True)


def build_suite_defs(drive, assets):
    """Stage OSTestSuite.HC without its top-level auto-run footer so we can
    JIT-compile all 2,812 lines of upstream suite definitions and invoke a fast
    curated subset inside the live GUI session."""
    src = (assets / "misc/OSTestSuite.HC").read_text(encoding="latin1")
    marker = "Fs->task_end_cb=&SuiteKillCB;"
    if marker not in src:
        raise ValueError("unexpected misc/OSTestSuite.HC footer; missing SuiteKillCB marker")
    head = src.split(marker, 1)[0]
    (drive / "OSTestSuiteDefs.HC").write_text(head, encoding="latin1")


def emit_holyc_driver(cases, run_suite_phase, with_x11):
    """Generate the HomeKeyPlugIns.HC driver executed once the GUI starts."""
    suite_block = ""
    if run_suite_phase:
        # Redirect suite output through a temporary User task and record explicit
        # pass/fail markers so the Python host verifies real results, not silence.
        suite_block = r'''
  // Phase 1: Compile full OSTestSuite definitions in Adam & run curated fast checks.
  AdamFile("T:/OSTestSuiteDefs.HC",FALSE);
  FileWrite("T:/SuiteCompiled","OK",2);

  CTask *suite_task=User;
  XTalkWait(suite_task,"DocMax;\n");
  XTalkWait(suite_task,"DoMD5;DoDocComment;DoSndWave;DoDC2Png;\n");
  XTalkWait(suite_task,"DoCompilerFixCheck;\n");
  XTalkWait(suite_task,"TSFile(\"::/Demo/Compiler/RmParTest\",100);\n");
  XTalkWait(suite_task,"HeapLog(ON);U8 *ht=MAlloc(64);HeapLogSizeRep;Free(ht);\n");
  XTalkWait(suite_task,"MemRep;CPURep(TRUE);SysRepLite;\n");
  XTalkWait(suite_task,"I64 ssz=0;U8 *sbuf=DocSave(DocPut,&ssz);if (sbuf) {FileWrite(\"T:/SuiteOutput.DD\",sbuf,ssz);Free(sbuf);}\n");
  XTalkWait(suite_task,"FileWrite(\"T:/SuiteInnerDone\",\"OK\",2);\n");
  while (!FileFind("T:/SuiteInnerDone")) Sleep(20);
  DeathWait(&suite_task,TRUE);

  // Exercise ScreenSaver registration & LineSand callback without waiting 12s.
  AdamFile("/Demo/ScreenSavers/LineSand.HC");
  SetScreenSaverTimeout(1);
  if (gr.scrn_saver_timeout!=1) ExitAiwnios(2);
  SetScreenSaverTimeout(0);
  FileWrite("T:/SuitePhaseDone","PASS",4);
'''

    game_blocks = []
    for idx, case in enumerate(cases):
        escaped_cmd = case.cmd.replace("\\", "\\\\").replace('"', '\\"')
        if case.popup_nav:
            # Wait for each popup by distinct task_num via BirthWait without
            # calling DeathWait(&task->popup_task) between consecutive popups
            # (the next popup can overwrite task->popup_task before DeathWait
            # runs, which would otherwise deadlock waiting on the new popup).
            launch = (
                f'  task=User("{escaped_cmd}\\n");\n'
                f'  p_num=-1;\n'
            )
            for nav_keys in case.popup_nav:
                launch += (
                    '  p_num=BirthWait(&task->popup_task,p_num);\n'
                    '  p_task=task->popup_task;\n'
                    '  Sleep(150);\n'
                )
                for sc in nav_keys:
                    launch += (
                        f'  PostMsgWait(p_task,MSG_KEY_DOWN_UP,0,{sc});\n'
                        '  Sleep(80);\n'
                    )
                launch += '  PostMsgWait(p_task,MSG_KEY_DOWN_UP,CH_SPACE,0);\n'
            launch += '  DeathWait(&task->popup_task);\n'
        else:
            launch = (
                f'  task=User;\n'
                f'  XTalkWait(task,"{escaped_cmd}\\n");\n'
            )
        pre = (
            f'  PostMsgWait(task,MSG_KEY_DOWN_UP,{case.pre_key},0);\n'
            f'  Sleep(250);\n'
        ) if case.pre_key else ""
        if with_x11:
            sync = (
                f'  FileWrite("T:/Ready_{idx}","1",1);\n'
                f'  while (!FileFind("T:/Ack_{idx}")) Sleep(20);\n'
            )
        else:
            sync = '  Sleep(100);\n'
        game_blocks.append(
            f'  // Game case {idx}: {case.name}\n'
            f'{launch}'
            f'  Sleep({case.settle_ms});\n'
            f'{pre}'
            f'{sync}'
            f'  PostMsgWait(task,MSG_KEY_DOWN_UP,{case.exit_key},0);\n'
            f'  DeathWait(&task,TRUE);\n'
            f'  FileWrite("T:/Done_{idx}","1",1);\n'
        )

    return f'''// Automated Tinkwanios OSTestSuite & game-suite driver.
U0 TinkSuiteDriver(I64)
{{
  CTask *task,*p_task;
  I64 p_num;
  // Wait briefly for desktop shell initialization before taking baseline frame.
  Sleep(200);
  FileWrite("T:/BootReady","1",1);
{suite_block}
{"".join(game_blocks)}
  // Confirm a fresh User shell still compiles and executes after all exits.
  task=User;
  XTalkWait(task,"FileWrite(\\"T:/ShellRecovered\\",\\"OK\\",2);\\n");
  while (!FileFind("T:/ShellRecovered")) Sleep(20);
  DeathWait(&task,TRUE);
  FileWrite("T:/SuiteAllDone","PASS",4);
  ExitAiwnios(0);
}}
Spawn(&TinkSuiteDriver,NULL,"TinkSuiteDriver");
'''


def await_marker(timeout, check, proc):
    """Wait for a guest-side marker, re-checking once if the guest exited cleanly
    between poll intervals (e.g. final game -> ShellRecovered -> ExitAiwnios(0))."""
    return wait_for(timeout, check, proc) or check()


def run_suite(args):
    if args.case:
        cases = [CASE_BY_NAME[c] for c in args.case]
    elif args.suite == "ci":
        cases = [CASE_BY_NAME[c] for c in CI_CASE_NAMES]
    else:
        cases = list(GAME_CASES)
    if args.mode == "suite":
        cases = []
    run_suite_phase = args.mode in ("all", "suite")
    with_x11 = args.video == "x11"

    out = args.out
    owns_out = out is None
    if owns_out:
        out = Path(tempfile.mkdtemp(prefix="tinkwanios-suite-"))
    else:
        out.mkdir(parents=True, exist_ok=True)

    try:
        drive = out / "drive"
        stage_suite_drive(drive, args.boot, args.assets)
        if run_suite_phase:
            build_suite_defs(drive, args.assets)
        (drive / "HomeKeyPlugIns.HC").write_text(
            emit_holyc_driver(cases, run_suite_phase, with_x11), encoding="ascii")

        log = out / "guest.log"
        t0 = time.monotonic()
        results = []
        with guest(args.command, drive, log, video=args.video) as proc:
            boot_ok = await_marker(args.timeout, lambda: (drive / "BootReady").exists(), proc)
            if not boot_ok:
                raise RuntimeError(f"guest did not reach BootReady (rc={proc.poll()}); see {log}")

            baseline = capture_x11() if with_x11 else None

            if run_suite_phase:
                if not await_marker(args.timeout, lambda: (drive / "SuitePhaseDone").read_text() == "PASS"
                                    if (drive / "SuitePhaseDone").exists() else False, proc):
                    raise RuntimeError(f"OSTestSuite phase timed out or failed (rc={proc.poll()}); see {log}")
                suite_out = (drive / "SuiteOutput.DD").read_text(encoding="latin1", errors="replace")
                for must in ("MD5: ok", "DocComment: ok", "SndWave: ok", "DC2Png: ok"):
                    if must not in suite_out:
                        raise RuntimeError(f"OSTestSuite output missing {must!r}; got:\n{suite_out[-1200:]}")
                for bad in ("FAIL", "skipped --"):
                    if bad in suite_out:
                        raise RuntimeError(f"OSTestSuite output reported {bad!r}; got:\n{suite_out[-1200:]}")
                row = {"case": "ostestsuite_core", "status": "pass",
                       "compiled": (drive / "SuiteCompiled").exists()}
                results.append(row)
                print(json.dumps(row), flush=True)

            for idx, case in enumerate(cases):
                if with_x11:
                    if not await_marker(args.timeout, lambda i=idx: (drive / f"Ready_{i}").exists(), proc):
                        shot = capture_x11()
                        if shot is not None:
                            save_ppm(out / f"{case.name}-start-timeout.ppm", shot)
                        raise RuntimeError(f"{case.name} failed to start (rc={proc.poll()}); see {log}")
                    rgb = capture_x11()
                    if rgb is None:
                        raise RuntimeError(f"{case.name}: X11 capture failed")
                    colors, non_white = frame_stats(rgb)
                    if args.save_frames:
                        save_ppm(out / f"{case.name}.ppm", rgb)
                    if colors < 3 or non_white < 500 or (baseline is not None and rgb == baseline):
                        save_ppm(out / f"{case.name}-blank.ppm", rgb)
                        raise RuntimeError(
                            f"{case.name}: blank or stale frame (colors={colors}, non_white={non_white})")
                    (drive / f"Ack_{idx}").write_text("1")
                if not await_marker(args.timeout, lambda i=idx: (drive / f"Done_{i}").exists(), proc):
                    if with_x11:
                        shot = capture_x11()
                        if shot is not None:
                            save_ppm(out / f"{case.name}-hung.ppm", shot)
                    raise RuntimeError(f"{case.name} did not exit cleanly (rc={proc.poll()}); see {log}")
                row = {"case": case.name, "status": "pass"}
                if with_x11:
                    row["colors"] = colors
                    row["non_white_samples"] = non_white
                results.append(row)
                print(json.dumps(row), flush=True)

            if not await_marker(args.timeout, lambda: (drive / "SuiteAllDone").exists(), proc):
                raise RuntimeError(f"shell recovery did not finish (rc={proc.poll()}); see {log}")
            code = proc.wait(timeout=10)
            if code != 0:
                raise RuntimeError(f"guest exited with status {code}; see {log}")

        log_text = log.read_text(encoding="latin1", errors="replace")
        for bad in ("ERROR:", "Except:", "SIGSEGV", "AIWNIOS_throw"):
            if bad in log_text:
                raise RuntimeError(f"guest log contains {bad}; see {log}")

        summary = {"status": "pass", "cases": len(results),
                   "seconds": round(time.monotonic() - t0, 2), "out": str(out)}
        if not owns_out:
            (out / "results.json").write_text(json.dumps({"summary": summary, "results": results}, indent=2))
        print(json.dumps(summary), flush=True)
        return 0
    finally:
        if owns_out:
            shutil.rmtree(out, ignore_errors=True)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--assets", type=Path, default=ROOT)
    p.add_argument("--boot", type=Path, required=True, help="directory containing HCRT2.BIN and HCRT2.DBG.Z")
    p.add_argument("--out", type=Path, help="output directory for drive/logs (default: temp dir)")
    p.add_argument("--suite", choices=("all", "ci"), default="all",
                   help="preset game selection: 'ci' (fast curated subset) or 'all' (all 19 cases)")
    p.add_argument("--mode", choices=("all", "suite", "games"), default="all")
    p.add_argument("--case", action="append", choices=sorted(CASE_BY_NAME))
    p.add_argument("--timeout", type=float, default=15.0, help="per-phase watchdog timeout in seconds")
    p.add_argument("--video", choices=("x11", "dummy"), default="x11")
    p.add_argument("--save-frames", action="store_true", help="save captured PPM frame for each game")
    p.add_argument("--xvfb-ready", action="store_true", help=argparse.SUPPRESS)
    p.add_argument("command", nargs=argparse.REMAINDER, help="-- EXECUTABLE")
    args = p.parse_args()
    args.command = guest_command(args.command)
    if not args.command:
        p.error("provide the aiwnios executable after --")
    args.assets = args.assets.resolve()
    args.boot = args.boot.resolve()

    if args.video == "x11":
        if not (shutil.which("import") or shutil.which("magick")):
            p.error("X11 mode requires ImageMagick (import or magick)")
        if not args.xvfb_ready:
            # Always spawn a fresh headless Xvfb with DISPLAY/WAYLAND stripped
            # so this suite never pops up a visible window on a developer desktop.
            if not (shutil.which("xvfb-run") and shutil.which("xauth")):
                p.error("X11 mode requires xvfb-run and xauth for headless isolation")
            env = os.environ.copy()
            env.pop("DISPLAY", None)
            env.pop("WAYLAND_DISPLAY", None)
            env.pop("WAYLAND_SOCKET", None)
            env["SDL_VIDEODRIVER"] = "x11"
            env["SDL_AUDIODRIVER"] = "dummy"
            return sp.call([
                "xvfb-run", "-a", "-s", "-screen 0 640x480x24 -noreset -extension GLX",
                sys.executable, "-B", str(HERE / "test_tinkwanios_suite.py"),
                "--xvfb-ready", *sys.argv[1:],
            ], env=env)
        if not os.getenv("DISPLAY"):
            p.error("missing X11 DISPLAY inside Xvfb")
        os.environ["SDL_VIDEODRIVER"] = "x11"
        os.environ["SDL_AUDIODRIVER"] = "dummy"

    return run_suite(args)


if __name__ == "__main__":
    raise SystemExit(main())
