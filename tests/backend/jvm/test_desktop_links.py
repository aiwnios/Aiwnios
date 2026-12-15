#!/usr/bin/env python3
"""Check packaged desktop capabilities against native HCRT, including physical recovery."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import zipfile

HERE = Path(__file__).resolve().parent
# Golden inventory is deliberately test-only. Require review when a new
# name, effect, source, owner or descriptor enters the trusted cohort.
EXPECTED = {
    "DocCharDist HcrtCompiledDolDoc (JJJ)J DocRecalcLib.HC DOC_READ",
    "DocDel HcrtCompiledDolDoc (J)V DocNew.HC DOC_DESTROY",
    "DocNew HcrtCompiledDolDoc (JJ)J DocNew.HC DOC_CREATE",
    "IsPixCovered0 HcrtCompiledGraphics (JJJ)J GrAsm.HC PIXEL",
    "MsHardSet HcrtCompiledMouse (JJJJJ)V Mouse.HC POINTER_INPUT",
    "MsSet HcrtCompiledMouse (JJJJJ)V Mouse.HC POINTER_INPUT",
    "SleepUntil HcrtCompiledGraphics (J)V KMisc.HC SLEEP",
    "TaskDerivedValsUpdate HcrtCompiledGraphics (JJ)V KTask.HC TASK_UPDATE",
    "WinDerivedValsUpdate HcrtCompiledGraphics (J)V Display.HC WINDOW_LOCKED",
    "WinInside HcrtCompiledGraphics (JJJJ)J Display.HC WINDOW",
    "WinScrollNull HcrtCompiledGraphics (JJ)V Win.HC SCROLL",
    "WinScrollRestore HcrtCompiledGraphics (JJ)V Win.HC SCROLL",
}


def metadata(jar, jdk, work):
    image = work / "desktop"
    image.mkdir()
    with zipfile.ZipFile(jar) as bundle:
        records = bundle.read("hcrt-links.tsv").decode("ascii").splitlines()
        if records[0] != "AIWNIOS-DESKTOP-LINKS-1":
            raise ValueError("Missing versioned desktop link manifest")
        rows = [r.split("\t") for r in records[1:]]
        actual = {" ".join(row[:5]) for row in rows}
        if len(actual) != len(rows) or actual != EXPECTED:
            raise ValueError(f"Unreviewed desktop cohort or duplicates: {actual ^ EXPECTED}")
        for owner in {row[1] for row in rows}:
            if owner not in ("HcrtCompiledGraphics", "HcrtCompiledMouse", "HcrtCompiledDolDoc"):
                raise ValueError("Unapproved owner")
            (image/(owner+".class")).write_bytes(bundle.read(owner+".class"))
    sources = work / "sources.tsv"
    policy = work / "host.tsv"
    policy.write_bytes((HERE / "prompt/hcrt_environment.tsv").read_bytes() +
                       b"MsSet\thost-required\tfake platform boundary\n")
    sources.write_text("".join(f"{r[0]}\t{'Foreign.HC' if r[0]=='DocDel' else r[3]}\t1\n" for r in rows))
    # These methods have matching names, source unit and arities. One has the
    # wrong descriptor, one has an unreviewed call edge. Neither may link.
    fixture = work / "HcrtCompiledGraphics.java"
    fixture.write_text("""public class HcrtCompiledGraphics {
        public static long WinScrollNull(long a,long b) {return a+b;}
        public static void WinScrollRestore(long a,long b) {Math.abs(a);}
    }
""")
    subprocess.run([jdk/"javac", "--release", "24", "-d", image, fixture], check=True, timeout=30)
    subprocess.run([jdk/"java", "-Xverify:all", "--illegal-native-access=deny", "-cp", jar,
                    "aiwnios.runtime.DesktopLinks", image, sources, policy],
                   cwd=work, check=True, timeout=30)
    checked = {r.split("\t")[0] for r in (image/"hcrt-links.tsv").read_text().splitlines()[1:]}
    if checked != {r[0] for r in rows if r[1] != "HcrtCompiledGraphics"} - {"MsSet", "DocDel"}:
        raise ValueError(f"Bad exclusion of host, foreign unit, descriptor or effect: {checked}")
    print("Desktop link metadata: host policy, foreign unit, descriptor, dependency exclusions OK")


def reference(native, boot, work):
    stage = work / "native"
    stage.mkdir()
    for name in ("Src", "Doc", "God", "HCRT2.BIN", "HCRT2.DBG.Z"):
        (stage/name).symlink_to((boot/name).resolve(strict=True))
    (stage/"LinksNative.HC").write_bytes(
        b"extern I64 ms_mtx;\n" + (HERE/"MouseChecks.HC").read_bytes() +
        b"\nMouseText(80,60); KbdInit; MsInit2; MsInit;\n"
        b"gr.win_z_buf=CAlloc(80*60*sizeof(U16));\n" +
        (HERE/"DesktopLinks.HC").read_bytes() + b"\nExitAiwnios(0);\n")
    env = {k:v for k,v in os.environ.items() if not k.startswith("AIWN_")}
    env.update(SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy", AIWN_BLOCK_STRICT="1",
               AIWN_BLOCK_BACKEND="1")
    cmd = subprocess.run([native, "-F", "-dc", "LinksNative.HC"], env=env, cwd=stage, check=True,
                         capture_output=True, timeout=60, text=True)
    records = [r for r in cmd.stdout.splitlines() if r.startswith("LINK ")]
    if len(records) != 7:
        raise ValueError("Incomplete native reference: "+cmd.stdout[-1200:])
    return records


def verify(jdk, jar, work, expected):
    shutil.copyfile(HERE/"DesktopLinks.HC", work/"DesktopLinks.HC")
    subprocess.run([jdk/"javac", "--release", "24", "-cp", jar, "-d", work,
                    HERE/"GraphicsShellWindowOracle.java", HERE/"prompt/DesktopLinkOracle.java"],
                   check=True, timeout=30)
    java = [jdk/"java", "-Xmx1g", "-XX:ActiveProcessorCount=3", "-Xverify:all",
            "--illegal-native-access=deny", "-XX:TieredStopAtLevel=1",
            f"-Dhcrt.registryFile={work/'guest.bin'}", "-cp", os.pathsep.join(map(str,(work,jar)))]
    subprocess.run([*java, "aiwnios.runtime.DesktopLinkOracle"], cwd=work, check=True, timeout=30)
    alsa = work / "alsa.conf"
    alsa.write_text('pcm.default { type null hint { show on description "Aiwnios test" } }\n')
    cmd = subprocess.run(["xvfb-run", "-a", "-n", "235", "-s",
                          "-screen 0 1280x960x24 -extension GLX -nolisten tcp -noreset",
                          "env", "PATH=", f"ALSA_CONFIG_PATH={alsa}", *java,
                          "GraphicsShellWindowOracle", "--desktop-links"],
                         cwd=work, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=120)
    actual = [r for r in cmd.stdout.splitlines() if r.startswith("LINK ")]
    if cmd.returncode or expected != actual:
        raise ValueError(f"Expected {expected}, observed {actual}: {cmd.stdout[-1800:]}")
    print("Desktop AIR links: 7/7 native traces, answer 85, four recovered rejections, answer 51")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("jar", type=Path)
    for name in ("native", "jdk", "boot"):
        parser.add_argument("--"+name, type=Path, required=True)
    args = parser.parse_args()
    jar = args.jar.resolve(strict=True)
    jdk = args.jdk.resolve(strict=True) / "bin"
    with tempfile.TemporaryDirectory(prefix="desktop-links-") as directory:
        work = Path(directory)
        metadata(jar, jdk, work)
        verify(jdk, jar, work, reference(args.native.resolve(strict=True), args.boot, work))


if __name__ == "__main__":
    main()
