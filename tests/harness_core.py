"""Shared POSIX host support for native, qemu-user, and Wine guest tests."""
from contextlib import contextmanager
import fcntl
import os
from pathlib import Path
import secrets
import shlex
import shutil
import signal
import socket
import subprocess as sp
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
BOOT_IMAGES = ("HCRT2.BIN", "HCRT2.DBG.Z")
BOOT_ASSETS = ("Src", "God", "Doc")
GUEST_CPU_LIMIT = 64
FATAL_LOG_MARKERS = ("ERROR:", "EXCEPT:", "Except:", "SIGSEGV", "AIWNIOS_throw")


def stage_drive(drive, boot, assets):
    """Create a fresh drive; copy writable boot images, link stock assets."""
    drive.mkdir(exist_ok=True, parents=True)
    for name in BOOT_IMAGES:
        shutil.copyfile(boot / name, drive / name)
    for name in BOOT_ASSETS:
        source = assets / name
        if not source.is_dir():
            raise FileNotFoundError(f"missing stock boot assets: {source}")
        (drive / name).symlink_to(source.resolve(), target_is_directory=True)


def boot_task(drive, guest_path, title):
    # The window task must start after Adam completes its startup hook.
    (drive / "HomeKeyPlugIns.HC").write_text(
        f'U0 HarnessEntry(I64) {{ ExeFile("{guest_path}"); }}\n'
        f'Spawn(&HarnessEntry,NULL,"{title}");\n', encoding="ascii")


def guest_command(args):
    """Resolve paths that would otherwise be relative to the temporary drive."""
    if args[:1] == ["--"]:
        args = args[1:]
    return [str(Path(a).resolve()) if not a.startswith("-") and Path(a).is_file()
            else a for a in args]


def guest(command, drive, log_path, *flags, video="dummy", debug=False):
    debug_flags = [] if debug else ["-d"]
    return guest_process([*command, *debug_flags, "-t", ".", *flags], drive, log_path, video)


@contextmanager
def guest_process(command, drive, log_path, video, **environment):
    """Run a guest and always reap its isolated process group on exit."""
    env = os.environ.copy()
    env.pop("WAYLAND_DISPLAY", None)
    env.pop("WAYLAND_SOCKET", None)
    if video == "dummy":
        env.pop("DISPLAY", None)
    env.update(SDL_VIDEODRIVER=video, SDL_RENDER_DRIVER="software", SDL_AUDIODRIVER="dummy")
    if video == "x11":
        # Some Xvfb builds expose a RandR CRTC mode (1280x1024) that disagrees
        # with the actual root window (640x480). SDL centers
        # SDL_WINDOWPOS_UNDEFINED windows within the reported display bounds,
        # which pushes the full-size guest frame partly off the root and breaks
        # framebuffer pixel checks. Use core X11 dimensions instead.
        env["SDL_VIDEO_X11_XRANDR"] = "0"
    env.update(environment)
    with log_path.open("wb") as log:
        proc = sp.Popen(command, cwd=drive,
                        env=env, stdout=log, stderr=sp.STDOUT, start_new_session=True)
        try:
            yield proc
        finally:
            # Descendants may survive the parent, but unrelated user apps or a
            # Wine server in another process group must not be touched.
            for sig in (signal.SIGTERM, signal.SIGKILL):
                try:
                    os.killpg(proc.pid, sig)
                except (ProcessLookupError, PermissionError):
                    # macOS returns EPERM when signaling a process group whose
                    # leader has already exited/become a zombie.
                    break
                time.sleep(0.05)
            proc.wait(timeout=5)


def wait_for(seconds, check, proc, interval=0.06):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline and proc.poll() is None:
        result = check()
        if result:
            return result
        time.sleep(interval)
    return None


def read_text(path):
    try:
        return path.read_text().strip()
    except OSError:
        return ""


def verify_clean_log(log_path):
    """Fail if the guest stdout/stderr log recorded any error or exception."""
    if not Path(log_path).is_file():
        return
    log_text = Path(log_path).read_text(encoding="latin1", errors="replace")
    for bad in FATAL_LOG_MARKERS:
        if bad in log_text:
            raise RuntimeError(f"guest log contains {bad}; see {log_path}")


def is_emulated_command(command):
    """Return True when the guest runs under an emulator or Wine wrapper."""
    for token in command[:2]:
        name = Path(token).name.lower()
        if name.startswith(("qemu-", "wine")):
            return True
    return False


def check_guest_mp_cnt(guest_mp_cnt, command):
    """Verify guest mp_cnt matches the host allowed CPU topology."""
    host_cpus = (
        len(os.sched_getaffinity(0))
        if hasattr(os, "sched_getaffinity")
        else (os.cpu_count() or 1)
    )
    expected = min(host_cpus, GUEST_CPU_LIMIT)
    if host_cpus > 1 and guest_mp_cnt <= 1:
        raise RuntimeError(
            f"GUI boot reported mp_cnt={guest_mp_cnt} with {host_cpus} host CPUs"
        )
    if not is_emulated_command(command) and guest_mp_cnt != expected:
        raise RuntimeError(
            f"GUI boot reported mp_cnt={guest_mp_cnt}, expected {expected} (host_cpus={host_cpus})"
        )
    return {"guest_mp_cnt": guest_mp_cnt, "host_cpus": host_cpus}


def _can_connect_x11(display_num):
    addrs = [f"/tmp/.X11-unix/X{display_num}"]
    if sys.platform.startswith("linux"):
        addrs.append(f"\0/tmp/.X11-unix/X{display_num}")
    for addr in addrs:
        if not addr.startswith("\0") and not os.path.exists(addr):
            continue
        sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        try:
            sock.connect(addr)
            return True
        except OSError:
            pass
        finally:
            sock.close()
    return False


def _run_in_private_xvfb(script_path, argv, screen, display_num=99):
    """Spawn a race-free private Xvfb with flock + socket check and run script_path."""
    with tempfile.TemporaryDirectory(prefix="aiwn-xvfb-") as tmpdir:
        auth_file = Path(tmpdir) / "Xauthority"
        auth_file.touch(mode=0o600)
        err_file = Path(tmpdir) / "xvfb.log"
        xvfb_proc = None
        lock_path = Path(f"/tmp/aiwn-xvfb-alloc-{os.getuid()}.lock")
        chosen = None
        try:
            with lock_path.open("a+") as lock_fd:
                fcntl.flock(lock_fd, fcntl.LOCK_EX)
                xvfb_env = os.environ.copy()
                for var in ("DISPLAY", "WAYLAND_DISPLAY", "WAYLAND_SOCKET"):
                    xvfb_env.pop(var, None)
                xvfb_env["XAUTHORITY"] = str(auth_file)
                cookie = secrets.token_hex(16)
                cand = max(99, int(display_num or 99))
                for _ in range(64):
                    while (
                        os.path.exists(f"/tmp/.X{cand}-lock")
                        or os.path.exists(f"/tmp/.X11-unix/X{cand}")
                    ):
                        cand += 1
                    sp.run(
                        ["xauth", "-f", str(auth_file), "source", "-"],
                        input=f"add :{cand} . {cookie}\n",
                        text=True,
                        check=True,
                        stdout=sp.DEVNULL,
                        stderr=sp.PIPE,
                    )
                    with err_file.open("wb") as err_stream:
                        xvfb_proc = sp.Popen(
                            ["Xvfb", f":{cand}", *shlex.split(screen), "-nolisten", "tcp"],
                            env=xvfb_env,
                            stdout=sp.DEVNULL,
                            stderr=err_stream,
                            start_new_session=True,
                        )
                    deadline = time.monotonic() + 5.0
                    ready = False
                    while time.monotonic() < deadline:
                        if _can_connect_x11(cand) and xvfb_proc.poll() is None:
                            ready = True
                            break
                        if xvfb_proc.poll() is not None:
                            break
                        time.sleep(0.02)
                    if ready:
                        chosen = cand
                        break
                    if xvfb_proc.poll() is None:
                        xvfb_proc.terminate()
                        xvfb_proc.wait(timeout=3)
                    xvfb_proc = None
                    cand += 1
                if chosen is None:
                    detail = err_file.read_text(errors="replace").strip()
                    raise RuntimeError(f"failed to start private Xvfb: {detail}")
            child_env = os.environ.copy()
            for var in ("WAYLAND_DISPLAY", "WAYLAND_SOCKET"):
                child_env.pop(var, None)
            child_env["DISPLAY"] = f":{chosen}"
            child_env["XAUTHORITY"] = str(auth_file)
            child_env["SDL_VIDEODRIVER"] = "x11"
            child_env["SDL_AUDIODRIVER"] = "dummy"
            return sp.call(
                [sys.executable, "-B", str(script_path), "--xvfb-ready", *argv],
                env=child_env,
            )
        finally:
            if xvfb_proc is not None and xvfb_proc.poll() is None:
                xvfb_proc.terminate()
                try:
                    xvfb_proc.wait(timeout=3)
                except sp.TimeoutExpired:
                    xvfb_proc.kill()
                    xvfb_proc.wait(timeout=3)


def ensure_xvfb_isolation(
    script_path,
    argv,
    screen,
    *,
    xvfb_ready=False,
    allow_headed=True,
    display_num=None,
    error_fn=None,
):
    """Re-exec inside an isolated Xvfb session unless explicitly headed.

    Returns an integer exit code when a child Xvfb session ran, or None
    when execution should proceed in the current process.
    """
    fail = error_fn if error_fn is not None else lambda msg: (_ for _ in ()).throw(RuntimeError(msg))
    if not xvfb_ready:
        if allow_headed and os.getenv("AIWN_HEADED") == "1" and os.getenv("DISPLAY"):
            os.environ["SDL_VIDEODRIVER"] = "x11"
            os.environ["SDL_AUDIODRIVER"] = "dummy"
            return None
        if shutil.which("Xvfb") and shutil.which("xauth"):
            return _run_in_private_xvfb(script_path, argv, screen, display_num or 99)
        if not (shutil.which("xvfb-run") and shutil.which("xauth")):
            fail("GUI X11 cases require Xvfb/xvfb-run and xauth (or AIWN_HEADED=1 with an active DISPLAY)")
        xvfb_env = os.environ.copy()
        for var in ("DISPLAY", "WAYLAND_DISPLAY", "WAYLAND_SOCKET"):
            xvfb_env.pop(var, None)
        xvfb_env["SDL_VIDEODRIVER"] = "x11"
        xvfb_env["SDL_AUDIODRIVER"] = "dummy"
        cmd = ["xvfb-run"]
        if display_num is not None:
            cmd += ["-n", str(display_num)]
        cmd += [
            "-a",
            "-s",
            screen,
            sys.executable,
            "-B",
            str(script_path),
            "--xvfb-ready",
            *argv,
        ]
        return sp.call(cmd, env=xvfb_env)
    if not os.getenv("DISPLAY"):
        fail("missing Xvfb DISPLAY")
    os.environ["SDL_VIDEODRIVER"] = "x11"
    os.environ["SDL_AUDIODRIVER"] = "dummy"
    return None
