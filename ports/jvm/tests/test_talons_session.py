#!/usr/bin/env python3
"""Exercise physical restart, game RegWrite and RegExe in a new JVM under Linux/Xvfb."""
import argparse
import os
from pathlib import Path
import signal
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("jar", type=Path)
    parser.add_argument("--jdk", type=Path, required=True)
    parser.add_argument("--checkout", type=Path, default=HERE.parents[2])
    args = parser.parse_args()
    jar = args.jar.resolve(strict=True)
    jdk = args.jdk.resolve(strict=True) / "bin"
    checkout = args.checkout.resolve(strict=True)
    if not (checkout / "Demo/Games/Talons.HC").is_file():
        raise ValueError("The checkout must contain the original Talons.HC")
    with tempfile.TemporaryDirectory(prefix="aiwn-jvm-talons-session-") as directory:
        work = Path(directory)
        subprocess.run([jdk / "javac", "--release", "24", "-cp", jar, "-d", work,
                        HERE / "GraphicsShellWindowOracle.java", HERE / "GuestRegistryOracle.java"],
                       check=True, timeout=30)
        cp = os.pathsep.join(map(str, (work, jar)))
        subprocess.run([jdk / "java", "-Xverify:all", "-cp", cp, "aiwnios.runtime.GuestRegistryOracle",
                        work / "test" / "registry.bin"], check=True, timeout=15)
        alsa = work / "asound.conf"
        alsa.write_text('pcm.default { type null hint { show on description "Aiwnios test" } }\n')
        registry = work / "session" / "registry.bin"
        for phase in ("clock", "save", "restore"):
            command = ["xvfb-run", "-a", "-n", "191", "-s",
                                  "-screen 0 1280x960x24 -extension GLX -nolisten tcp -noreset",
                                  "env", "PATH=", f"ALSA_CONFIG_PATH={alsa}", jdk / "java",
                                  f"-Dhcrt.registryFile={registry}", "--illegal-native-access=deny",
                                  "-Xverify:all", "-cp", cp, "GraphicsShellWindowOracle", f"--talons-{phase}"]
            with subprocess.Popen(command, cwd=checkout, stdout=subprocess.PIPE,
                                  stderr=subprocess.PIPE, start_new_session=True, text=True) as proc:
                try:
                    output, error = proc.communicate(timeout=230)
                except subprocess.TimeoutExpired:
                    os.killpg(proc.pid, signal.SIGKILL)
                    output, error = proc.communicate()
                    raise RuntimeError(f"Talons {phase} timed out:\n" + output[-4000:] + error[-3000:]) from None
                if proc.returncode:
                    raise RuntimeError(output[-4000:] + error[-3000:])
            for line in output.splitlines():
                if line.startswith("stock-talons"):
                    print(line)


if __name__ == "__main__":
    main()
