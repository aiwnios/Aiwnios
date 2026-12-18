"""Shared POSIX host support for native, qemu-user, Wine and JVM guest tests."""
from contextlib import contextmanager
import os
from pathlib import Path
import shutil
import signal
import subprocess as sp
import time

ROOT = Path(__file__).resolve().parents[1]
BOOT_IMAGES = ("HCRT2.BIN", "HCRT2.DBG.Z")
BOOT_ASSETS = ("Src", "God", "Doc")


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
                except ProcessLookupError:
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
