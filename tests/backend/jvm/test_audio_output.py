#!/usr/bin/env python3
"""Exercise the actual Java Sound device route without audible output (Linux and Xvfb)."""
from array import array
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent


def pcm_notes(raw):
    samples = array("h")
    samples.frombytes(raw)
    if sys.byteorder == "big":
        samples.byteswap()
    start = None
    notes = []
    for i, sample in enumerate((*samples, 0)):
        if sample and start is None:
            start = i
        if not sample and start is not None:
            waveform = samples[start:i]
            transitions = sum(a < 0 <= b for a, b in zip(waveform, waveform[1:]))
            if len(waveform) < 400 or set(waveform) != {-8192, 8192}:
                raise AssertionError("Unexpected speaker PCM")
            notes.append((len(waveform) / 48, 48000 * transitions / len(waveform)))
            start = None
    return notes


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("jar", type=Path)
    parser.add_argument("--jdk", type=Path, required=True)
    args = parser.parse_args()
    jar = args.jar.resolve(strict=True)
    jdk = args.jdk.resolve(strict=True) / "bin"
    with tempfile.TemporaryDirectory(prefix="aiwn-jvm-audio-") as directory:
        work = Path(directory)
        subprocess.run([jdk / "javac", "--release", "24", "-cp", jar, "-d", work,
                        HERE / "GraphicsShellWindowOracle.java"], check=True, timeout=30)
        pcm = work / "speaker.raw"
        alsa = work / "asound.conf"
        alsa.write_text(f"""pcm.default {{
    type file
    slave.pcm {{ type null }}
    file "{pcm}"
    format "raw"
    hint {{ show on description "Aiwnios test recorder" }}
}}
""")
        run = subprocess.run(["xvfb-run", "-a", "-n", "191", "-s", "-screen 0 1280x960x24 -extension GLX -nolisten tcp -noreset", "env", "PATH=",
                              f"ALSA_CONFIG_PATH={alsa}", jdk / "java", "--illegal-native-access=deny",
                              "-Xverify:all", "-cp", os.pathsep.join(map(str, (work, jar))),
                              "GraphicsShellWindowOracle", "--audio", work / "proof"],
                             cwd=work, capture_output=True, timeout=65, text=True)
        if run.returncode:
            raise RuntimeError(run.stdout[-3500:] + run.stderr[-3500:])
        raw = pcm.read_bytes()
        if not 0 < len(raw) < 2 * 48000 * 12:
            raise AssertionError(f"Unexpected audio capture length: {len(raw)}")
        notes = pcm_notes(raw)
        if len(notes) != 3:
            raise AssertionError(f"Expected Beep and two notes, but not the muted one: {notes}")
        for (duration, hz), (length_lo, length_hi, pitch) in zip(
                notes, [(425, 690, 494), (55, 170, 880), (55, 170, 523)], strict=True):
            if not length_lo < duration < length_hi or abs(hz - pitch) > 22:
                raise AssertionError(f"Timing or pitch mismatch: {notes}")
        print(f"Captured Beep and two notes from Java Sound (ms, Hz): {notes}; muted note absent.")


if __name__ == "__main__":
    main()
