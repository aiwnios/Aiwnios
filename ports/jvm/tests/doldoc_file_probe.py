#!/usr/bin/env python3
"""Compare the standalone local DolDoc viewer with native HolyC and exercise rejected paths."""
import argparse
import os
from pathlib import Path
import sys
import re
import shutil
import subprocess
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[3]))

from ports.jvm.tools import NATIVE
from ports.jvm.tools.doldoc_start import WELCOME_HASH
from ports.jvm.tools.bootstrap import ROOT, bootstrap

HERE = Path(__file__).resolve().parent
FIXTURE = ROOT / "Doc/CompilerOverview.DD"

RENDER = b"""
Fs->display_doc=Fs->put_doc=welcome_doc;
Fs->win_inhibit&=~(WIF_SELF_DOC|WIF_SELF_CTRLS);
WinToTop(Fs);
WinZBufUpdate;
sys_focus_task=Fs;
gr.dc->win_task=Fs;
PaletteSetStd;
// Draw the Docs of the original Adam task, rather than its manager wallpaper.
sys_winmgr_task=NULL;
GrUpdateTaskWin(Fs);
sys_winmgr_task=Fs;
GrUpdateTextBG;
GrUpdateTextFG;
FileWrite("NativeViewerFrame.bin",gr.dc2->body,640*480);
Fs->display_doc=Fs->put_doc=NULL;
DocDel(welcome_doc);
"""


def native_reference(binary, work):
    env = {k:v for k,v in os.environ.items() if not k.startswith("AIWN_")}
    env.update(SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy", AIWN_BLOCK_BACKEND="1",
               AIWN_BLOCK_STRICT="1", AIWN_CIR_LEGACY_OPT="0", AIWN_CIR_TYPED_LOCALS="1",
               AIWN_CIR_VALUE_ARGS="1")
    shutil.copytree(ROOT / "Src", work / "Src")
    for folder in ("Doc", "God"):
        (work / folder).symlink_to(ROOT / folder)
    bootstrap(binary, work, env)
    script = work / "LocalDolDocNative.HC"
    source = (NATIVE / "DolDocWelcomeNative.HC").read_bytes()
    source = source.replace(b"Start.DD", FIXTURE.name.encode("ascii"))
    script.write_bytes(WELCOME_HASH.read_bytes() + source.replace(b"DocDel(welcome_doc);", RENDER))
    run = subprocess.run([binary, "-F", "-dc", script.name], cwd=work, env=env,
                         check=True, capture_output=True, timeout=60, text=True)
    match = re.findall(r"^boot-doldoc-open 25 6 [0-9A-F]{16}$", run.stdout, re.M)
    if len(match)!=1:
        raise ValueError(f"Native CompilerOverview.DD failed: {run.stdout[-2000:]}")
    pixels = (work / "NativeViewerFrame.bin").read_bytes()
    palette_source = (ROOT / "Src/GrPalette.HC").read_text().split("public CBGR48 gr_palette_std",1)[1]
    palette_source = palette_source.split("public CBGR48 gr_palette_gray",1)[0]
    palette = [bytes((int(value,16)>>offset & 65535)//257 for offset in (32,16,0))
               for value in re.findall(r"0x[0-9A-Fa-f]+",palette_source)]
    if len(palette)!=16 or len(pixels)!=640*480 or len(set(pixels))<4:
        raise ValueError("Incomplete native viewer framebuffer")
    rgb = work / "native-viewer.rgb"
    rgb.write_bytes(b"".join(palette[pixel&15] for pixel in pixels))
    return match[0], rgb


def verify(binary, jdk, image, work):
    if not os.environ.get("DISPLAY"):
        raise ValueError("Run the live DolDoc oracle on an X11 display or through xvfb-run")
    n = work / "native"
    n.mkdir()
    expected, rgb = native_reference(binary,n)
    java, javac = (jdk/"bin"/name for name in ("java","javac"))
    classes = work / "classes"
    classes.mkdir()
    subprocess.run([javac,"-cp",image,"-d",classes,*(HERE/name for name in (
        "GraphicsExternalDocumentOracle.java","GraphicsWelcomeWindowOracle.java"))],
        check=True, timeout=30)
    # No compiler in PATH and no project content in the working directory.
    run = work / "viewer"
    run.mkdir()
    contents = FIXTURE.read_bytes()
    sample = run / "compiler overview.dD"
    sample.write_bytes(contents)
    sample.chmod(0o444)
    sibling = run / "Doc" / "Asm.DD"
    sibling.parent.mkdir()
    sibling.write_bytes(b"UNRELATED SIBLING; DO NOT OPEN\n")
    env = {key:os.environ[key] for key in ("DISPLAY","XAUTHORITY","LIBGL_ALWAYS_SOFTWARE",
           "__EGL_VENDOR_LIBRARY_FILENAMES") if key in os.environ}
    env.update(PATH="", LC_ALL="C", NO_AT_BRIDGE="1")
    base = [java,"--illegal-native-access=deny","-Xverify:all"]
    options = [*base,"-cp",f"{classes}{os.pathsep}{image}"]
    for entry,args in (("GraphicsExternalDocumentOracle",[sample.name,rgb,expected]),
                       ("GraphicsWelcomeWindowOracle",[])):
        subprocess.run([*options,entry,*args], cwd=run, env=env, check=True, timeout=50)
    if sample.read_bytes()!=contents or sibling.read_bytes()!=b"UNRELATED SIBLING; DO NOT OPEN\n":
        raise ValueError("The read-only viewer unexpectedly modified its host input")
    if set(run.rglob("*"))!={sample,sibling.parent,sibling}:
        raise ValueError("The read-only viewer unexpectedly wrote to the input directory")

    (run/"directory.DD").mkdir()
    (run/"alias.DD").symlink_to(sample)
    for name,data in (("other.txt",contents),("large.DD",b"X"*65537),
                      ("binary.DD",b"report\0binary"),("active.DD",b'$MA,"Macro",LM="1+2;"$'),
                      ("page.DD",b"$PL,0$"),("unclosed.DD",b"$FG,4"),("unknown.DD",b"$UNKNOWN_DD_TEST$")):
        (run/name).write_bytes(data)
    for name,message in (("missing.DD","NoSuchFileException"),
                         ("directory.DD","requires a regular .DD file"),
                         ("alias.DD","requires a regular .DD file"),
                         ("other.txt","requires a local .DD file"),
                         ("large.DD","exceeds 64 KiB"),
                         ("binary.DD","binary attachments are not supported"),
                         ("active.DD","Unsupported DolDoc viewer tag or flags: MA"),
                         ("page.DD","Unsupported DolDoc viewer tag or flags: PL"),
                         ("unclosed.DD","Unterminated DolDoc command"),
                         ("unknown.DD","Malformed DolDoc markup")):
        rejected = subprocess.run([*base,"-jar",image,"--guest-desktop-open",name],
                                  cwd=run, env=env, capture_output=True, text=True, timeout=20)
        if rejected.returncode==0 or message not in rejected.stderr:
            raise ValueError(f"{name} did not fail as expected:\n{rejected.stderr[-3000:]}")
        print(f"guest-local-doldoc rejected {name}: {message}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--native",type=Path,required=True)
    parser.add_argument("--jdk",type=Path,required=True)
    parser.add_argument("--jar",type=Path,required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="aiwn-jvm-local-doldoc-") as work:
        verify(args.native.resolve(strict=True),args.jdk.resolve(strict=True),
               args.jar.resolve(strict=True),Path(work))


if __name__=="__main__":
    main()
