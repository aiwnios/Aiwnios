#!/usr/bin/env python3
"""Check packaged desktop capabilities against native HCRT, including physical recovery."""
import argparse
import hashlib
import re
import sys
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import zipfile

HERE = Path(__file__).resolve().parent
BOOT = HERE.parents[2] / "ports/jvm/runtime/boot"
# Golden inventory is deliberately test-only. Require review when a new
# name, effect, source, owner or descriptor enters the trusted cohort.
EXPECTED = {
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
        projected = bundle.read("HcrtBounded_DolDoc.class")
        if b"air/runtime/NativeMemory" in projected or b"aiwnios/runtime/GuestArena" in projected or b"aiwnios/runtime/BoundedLinks" not in projected:
            raise ValueError("Unbounded or GuestArena memory import in projected class")
        stat = [v.split("\t") for v in bundle.read("hcrt-auto.tsv").decode("ascii").splitlines()[1:]]
        fingerprint = "heap:" + hashlib.sha256(projected).hexdigest()
        if {v[0] for v in stat if v[1:] == ["HcrtBounded_DolDoc","emitted",fingerprint]} != {"DocNew","DocDel","ChkDollarBufSize","DocRst"}:
            raise ValueError("Bounded automatic links do not match projected class")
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
    policy.write_bytes((BOOT / "prompt/hcrt_environment.tsv").read_bytes() +
                       b"MsSet\thost-required\tfake platform boundary\n")
    sources.write_text("".join(f"{r[0]}\t{'Foreign.HC' if r[0]=='MsHardSet' else r[3]}\t1\n" for r in rows))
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
    if checked != {r[0] for r in rows if r[1] != "HcrtCompiledGraphics"} - {"MsSet", "MsHardSet"}:
        raise ValueError(f"Bad exclusion of host, foreign unit, descriptor or effect: {checked}")
    print("Desktop link metadata: host policy, foreign unit, descriptor, dependency exclusions OK")


def reference(native, boot, work):
    stage = work / "native"
    stage.mkdir()
    for name in ("Src", "Doc", "God", "HCRT2.BIN", "HCRT2.DBG.Z"):
        (stage/name).symlink_to((boot/name).resolve(strict=True))
    (stage/"LinksNative.HC").write_bytes(
        b"extern I64 ms_mtx;\n" + (BOOT / "MouseChecks.HC").read_bytes() +
        b"\nMouseText(80,60); KbdInit; MsInit2; MsInit;\n"
        b"gr.win_z_buf=CAlloc(80*60*sizeof(U16));\n" +
        (HERE/"DesktopLinks.HC").read_bytes() + b"\nExitAiwnios(0);\n")
    env = {k:v for k,v in os.environ.items() if not k.startswith("AIWN_")}
    env.update(SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy", AIWN_BLOCK_STRICT="1",
               AIWN_BLOCK_BACKEND="1")
    cmd = subprocess.run([native, "-F", "-dc", "LinksNative.HC"], env=env, cwd=stage, check=True,
                         capture_output=True, timeout=60, text=True)
    records = [r for r in cmd.stdout.splitlines() if r.startswith("LINK ")]
    if len(records) != 12:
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
    print("Desktop AIR links: 12/12 native traces, answer 85, five recovered rejections, answer 51")


def generic_record(native, boot, jdk, jar, work):
    """No record, module or method name from this fixture occurs in the linker."""
    probe = work / "fresh"
    probe.mkdir()
    source = probe / "Fresh.HC"
    source.write_text("""public CQue *AtlasNode(I64 n) {
  CQue *r=CAlloc(sizeof(CQue));
  CQue *child=CAlloc(sizeof(CQue));
  child->last=r;
  child->next=n;
  r->next=child;
  return r;
}
public U0 AtlasRelease(CQue *r) {
  Free(r->next);
  Free(r);
}
""")
    exporter = HERE.parents[2] / "ports/jvm/tools/holyc-to-jvm.py"
    env = {k:v for k,v in os.environ.items() if not k.startswith("AIWN_")}
    env.update(SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy", AIWN_BLOCK_STRICT="1",
               AIWN_BLOCK_BACKEND="1")
    subprocess.run([sys.executable, exporter, "--module", "--unsafe",
                    "--import", "CAlloc=aiwnios/runtime/DataHeap.objectPart:(JJ)J",
                    "--import", "Free=aiwnios/runtime/HcrtDolDoc.free:(J)V",
                    native, boot, source, "AtlasNode,AtlasRelease", probe/"HcrtCompiledProbe.class"],
                   cwd=probe, env=env, check=True, timeout=60)
    # Supply an extra ABI fixture to the packaged linker, not the class name
    # or handle in the prompt. The implementation is real Cmp/AIR bytecode.
    with zipfile.ZipFile(jar) as bundle:
        (probe/"hcrt-functions.tsv").write_bytes(bundle.read("hcrt-functions.tsv") +
            b"AtlasNode\t16777280\t32768\t1\t1\tCQue:1:9\tI64i:0:7:0:0:-\n"
            b"AtlasRelease\t16777280\t32768\t1\t1\tU0:0:-1\tCQue:1:9:0:0:-\n")
        (probe/"hcrt-auto.tsv").write_bytes(bundle.read("hcrt-auto.tsv") +
            b"AtlasNode\t-\tcompiler-rejected\tprobe\nAtlasRelease\t-\tblocked-dependency\tprobe\n")
    (probe/"sources.tsv").write_text("AtlasNode\tFresh.HC\t1\nAtlasRelease\tFresh.HC\t8\n")
    subprocess.run([jdk/"javac", "--release", "24", "-cp", jar, "-d", probe,
                    HERE/"prompt/PromptOracle.java"], check=True, timeout=30)
    java = [jdk/"java", "-Xverify:all", "--illegal-native-access=deny",
            "-cp", os.pathsep.join(map(str,(probe,jar)))]
    subprocess.run([*java, "aiwnios.runtime.BoundedLinks", probe, probe/"sources.tsv",
                    BOOT / "prompt/hcrt_environment.tsv"], cwd=probe, check=True, timeout=30)
    result = subprocess.run([*java, "aiwnios.runtime.PromptOracle", "--session"], cwd=probe,
                            input=b"CQue *r=AtlasNode(28);\nr->next->last==r;\nr->next->next(I64);\n"
                                  b"AtlasRelease(r);\nAtlasRelease(r);\n21*2+9;\n",
                            capture_output=True, check=True, timeout=30)
    if (re.findall(rb"ans=0x[0-9a-fA-F]+=(-?[0-9]+)",result.stdout) != [b"1",b"28",b"0",b"51"]
            or b"Bounded guest: Unknown guest record" not in result.stdout
            or b"session 4 1 51" not in result.stdout):
        raise AssertionError(result.stdout)
    print("New two-allocation AIR record: nested pointers, release and recovery OK")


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
        generic_record(args.native.resolve(strict=True),args.boot.resolve(strict=True),jdk,jar,work)
        verify(jdk, jar, work, reference(args.native.resolve(strict=True), args.boot, work))


if __name__ == "__main__":
    main()
