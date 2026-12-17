#!/usr/bin/env python3
"""Compare a real CPU0 HolyC job and exercise multi-CPU managed workers on Linux/Xvfb."""
import argparse
import os
from pathlib import Path
import sys
import shutil
import subprocess
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[3]))

from ports.jvm.tools import bootstrap as probe

HERE = Path(__file__).resolve().parent


def reference(native, work):
    stage = work / "native"
    stage.mkdir()
    shutil.copytree(probe.ROOT / "Src", stage / "Src")
    for folder in ("Doc", "God"):
        (stage / folder).symlink_to(probe.ROOT / folder, target_is_directory=True)
    env = {k:v for k,v in os.environ.items() if not k.startswith("AIWN_")}
    env.update(SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy", AIWN_BLOCK_BACKEND="1",
               AIWN_BLOCK_STRICT="1", AIWN_CIR_LEGACY_OPT="0", AIWN_CIR_TYPED_LOCALS="1",
               AIWN_CIR_VALUE_ARGS="1")
    probe.bootstrap(native, stage, env)
    source = (HERE / "JobsCPU0.HC").read_bytes()
    if not source.endswith(b"JobCheck;\n"):
        raise ValueError("Unexpected queue fixture entry point")
    (stage / "RunJobs.HC").write_bytes(source.removesuffix(b"JobCheck;\n") +
        b'"JOB %d %d\\n",Fs==Gs->seth_task,JobCheck;\nExitAiwnios(0);\n')
    run = subprocess.run([native, "-F", "-dc", "RunJobs.HC"], env=env, cwd=stage,
                         capture_output=True, timeout=30, check=True, text=True)
    if "JOB 0 85" not in run.stdout.splitlines():
        raise ValueError("Native CPU0 queue result: " + run.stdout[-1200:])
    print("Native CPU0: producer is not Seth, consumer is Seth, result 85")


def verify(jdk, jar, work):
    for fixture in ("JobsCPU0.HC", "JobsCPU1.HC"):
        shutil.copyfile(HERE / fixture, work / fixture)
    subprocess.run([jdk / "javac", "--release", "24", "-cp", jar, "-d", work,
                    HERE / "GraphicsShellWindowOracle.java", HERE / "GuestJobsOracle.java"],
                   check=True, timeout=30)
    java = [jdk / "java", "-Xmx1g", "-XX:ActiveProcessorCount=3", "-Xverify:all",
            "--illegal-native-access=deny", "-XX:TieredStopAtLevel=1",
            f"-Dhcrt.registryFile={work/'guest.bin'}", "-cp", os.pathsep.join(map(str, (work, jar)))]
    subprocess.run([*java, "aiwnios.runtime.GuestJobsOracle"], cwd=work, check=True, timeout=30)
    alsa = work / "alsa.conf"
    alsa.write_text('pcm.default { type null hint { show on description "Aiwnios test" } }\n')
    for cpus in (1, 2):
        cmd = subprocess.run(["xvfb-run", "-a", "-n", "215", "-s",
                              "-screen 0 1280x960x24 -extension GLX -nolisten tcp -noreset",
                              "env", "PATH=", f"ALSA_CONFIG_PATH={alsa}", *java,
                              f"-Daiwnios.mpCnt={cpus}", "GraphicsShellWindowOracle", "--job-queue"],
                             cwd=work, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=120)
        if (cmd.returncode or "Stock JobQue on Adam returned 85" not in cmd.stdout or
                (cpus > 1 and "32 remote JobQue round trips returned 88" not in cmd.stdout)):
            raise ValueError(f"JVM {cpus}-CPU queue: " + cmd.stdout[-12000:])
        print(cmd.stdout[cmd.stdout.index("QUEUE_TRACE"):].strip())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("jar", type=Path)
    parser.add_argument("--native", type=Path, required=True)
    parser.add_argument("--jdk", type=Path, required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="guest-job-queue-") as directory:
        work = Path(directory)
        reference(args.native.resolve(strict=True), work)
        verify(args.jdk.resolve(strict=True) / "bin", args.jar.resolve(strict=True), work)


if __name__ == "__main__":
    main()
