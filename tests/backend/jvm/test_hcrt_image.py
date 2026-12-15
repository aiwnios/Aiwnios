#!/usr/bin/env python3
"""Exercise the actual Cmp side output, not a rescan of staged HCRT files."""
import argparse
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

from probe import bootstrap, ROOT
from prompt.auto_hcrt import image_env

# Insert only into the isolated test tree, never the application's sources.
# A token scan sees a missing service (Free) and misses the real macro edge.
FIXTURE = b'''
#ifdef STAGE1
I64 AotFixtureLeaf(I64 x) { return x * 7; }
#define AOT_FIXTURE_CALLEE AotFixtureLeaf
I64 AotFixtureRoot(I64 x) {
#ifdef AOT_FIXTURE_DISABLED
    Free(NULL);
#endif
    return AOT_FIXTURE_CALLEE(x) + 2;
}
U0 AotFixtureEmpty(I64 x) {}
I64 AotFixtureRead(I64 x) { return *x(I64 *); }
I64 AotFixtureWalk(U8 **p) { I64 n=0; while (p) { n++; p=*p; } return n; }
I64 AotFixtureSlot(U8 **p) { return *p(I64 *); }
U0 AotFixtureWrite(U8 **p) { *p=NULL; }
#endif
'''


def verify(binary, jdk, stage):
    for directory in ("Doc","God"):
        (stage/directory).symlink_to(ROOT/directory)
    shutil.copytree(ROOT/"Src",stage/"Src")
    with (stage/"Src"/"FULL_PACKAGE.HC").open("ab") as stream:
        stream.write(FIXTURE)
    env={k:v for k,v in os.environ.items() if not k.startswith("AIWN_")}
    env.update(SDL_VIDEODRIVER="dummy",SDL_AUDIODRIVER="dummy",
               AIWN_BLOCK_STRICT="1",AIWN_BLOCK_BACKEND="1",AIWN_CIR_LEGACY_OPT="0",
               AIWN_CIR_TYPED_LOCALS="1",AIWN_CIR_VALUE_ARGS="1")
    image=stage/"air-image"
    with tempfile.TemporaryDirectory(prefix="hcrt-control-") as directory:
        control=Path(directory)
        shutil.copytree(stage,control,dirs_exist_ok=True,symlinks=True)
        bootstrap(binary,control,env)
        digest=hashlib.sha256((control/"HCRT2.BIN").read_bytes()).digest()
        if (control/"air-image").exists() or list(control.rglob("*.class")):
            raise ValueError("Ordinary native bootstrap unexpectedly emitted JVM data")
    env.update(image_env(image))
    bootstrap(binary,stage,env)
    if hashlib.sha256((stage/"HCRT2.BIN").read_bytes()).digest()!=digest:
        raise ValueError("Enabling the AOT side output changed the native image")
    lines=(image/"image.tsv").read_text("ascii").splitlines()
    if not lines[-1].startswith("end\t") or not {
        "ref\tAotFixtureRoot\tAotFixtureLeaf",
        "emit\tAotFixtureWalk\t2\tAotFixtureWalk\t",
        "skip\tAotFixtureSlot\tAotFixtureSlot\tunproven pointer cursor",
        "skip\tAotFixtureWrite\tAotFixtureWrite\tunproven pointer cursor",
        "emit\tAotFixtureRoot\t0\tAotFixtureLeaf,AotFixtureRoot\t",
        "skip\tAotFixtureEmpty\tAotFixtureEmpty\tvoid body has no observable effect",
    }<=set(lines) or "ref\tAotFixtureRoot\tFree" in lines:
        raise ValueError("Call edges do not match Cmp: "+repr([r for r in lines if "AotFixture" in r]))
    for rejected in ("AotFixtureEmpty","AotFixtureRead","AotFixtureWrite","AotFixtureSlot","Free"):
        if (image/("HcrtAuto_"+rejected+".class")).exists():
            raise ValueError("Unexpected export: "+rejected)
    with tempfile.TemporaryDirectory(prefix="verify-aot-") as directory:
        smoke=Path(directory)
        shutil.copyfile(image/"HcrtAuto_AotFixtureRoot.class",smoke/"HcrtAuto_AotFixtureRoot.class")
        (smoke/"Verify.java").write_text("""
public final class Verify {
    public static void main(String[] args) {
        if (HcrtAuto_AotFixtureRoot.AotFixtureRoot(7L)!=51L) throw new AssertionError();
    }
}
""")
        subprocess.run([jdk/"bin/javac","-cp",".","Verify.java"],cwd=smoke,check=True,timeout=30)
        subprocess.run([jdk/"bin/java","-Xverify:all","--illegal-native-access=deny","-cp",".","Verify"],
                       cwd=smoke,env={"PATH":"","LC_ALL":"C"},check=True,timeout=30)
    print("Cmp AOT: identical native output with/without capture; no default JVM files; "
          "live macro call returned 51; read-only cursor accepted; unproven double-indirect "
          "loads/stores, inactive branch, empty body and unbounded read rejected.")


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--native",required=True,type=Path)
    parser.add_argument("--jdk",required=True,type=Path)
    args=parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="hcrt-cmp-image-") as tmp:
        verify(args.native.resolve(strict=True),args.jdk.resolve(strict=True),Path(tmp))


if __name__=="__main__":
    main()
