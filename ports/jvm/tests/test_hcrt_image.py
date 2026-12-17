#!/usr/bin/env python3
"""Exercise the actual Cmp side output, not a rescan of staged HCRT files."""
import argparse
import hashlib
import os
from pathlib import Path
import sys
import shutil
import subprocess
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[3]))

from ports.jvm.tools.bootstrap import bootstrap, ROOT
from ports.jvm.tools.auto_hcrt import image_env

# Insert only into the isolated test tree, never the application's sources.
# A token scan sees an inactive service (Free) and misses the real macro edge.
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
I64 AotFixtureErased(I64 p) { return StrLen(p); }
I64 AotFixtureMemory(U8 *p) { return StrLen(p); }
I64 AotFixtureWalk(U8 **p) { I64 n=0; while (p) { n++; p=*p; } return n; }
I64 AotFixtureSlot(U8 **p) { return *p(I64 *); }
U0 AotFixtureWrite(U8 **p) { *p=NULL; }
U0 AotFixtureDrain(U8 **p) { U8 **q; while(p) { q=*p; Free(p); p=q; } }
I64 AotFixtureMeasure(U8 **p) { I64 n=0; while(p) { n+=MSize(p); p=*p; } return n; }
U0 AotFixtureDangling(U8 **p) { while(p) { Free(p); p=*p; } }
U0 AotFixtureAdvance(U8 **p) { U8 **q; while(p) { q=*p; Free(p); p=q+1; } }
I64 AotFixtureOffset(U8 **p) { I64 n=0; while(p) { n+=MSize(p+1); p=*p; } return n; }
I64 AotFixtureForge(U64 p) { return MSize(p); }
I64 AotFixtureCounter=11;
U8 AotFixtureOctets[3]={5,7,9};
I16 AotFixtureShort=-3;
class AotFixturePair { I64 first, second; };
AotFixturePair AotFixtureState;
I64 AotFixtureMember(AotFixturePair *p) { return p->second; }
extern class AotFixtureOpaque;
I64 AotFixtureOpaquePtr(AotFixtureOpaque *p) { return p!=NULL; }
class AotFixtureOverlay { union { I64 word; U8 *p; } };
I64 AotFixtureOverlayPtr(AotFixtureOverlay *p) { return p->word; }
U0 AotFixtureBump(I64 delta) {
    AotFixtureCounter+=delta;
    AotFixtureState.second=AotFixtureCounter;
}
I64 AotFixtureVia(I64 x=2) {
    if (x>0) AotFixtureBump(x);
    return AotFixtureState.second+AotFixtureOctets[2]+AotFixtureShort;
}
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
        "emit\tAotFixtureMemory\t1\tAotFixtureMemory\tStrLen",
        "skip\tAotFixtureErased\tAotFixtureErased\tmemory import without checked operands",
        "emit\tAotFixtureDrain\t2\tAotFixtureDrain\tFree",
        "emit\tAotFixtureMeasure\t2\tAotFixtureMeasure\tMSize",
        "skip\tAotFixtureDangling\tAotFixtureDangling\tunproven pointer cursor",
        "skip\tAotFixtureAdvance\tAotFixtureAdvance\tunproven pointer cursor",
        "skip\tAotFixtureOffset\tAotFixtureOffset\tunproven pointer cursor",
        "skip\tAotFixtureForge\tAotFixtureForge\tincompatible host import",
        "emit\tAotFixtureWalk\t2\tAotFixtureWalk\t",
        "skip\tAotFixtureSlot\tAotFixtureSlot\tunproven pointer cursor",
        "skip\tAotFixtureWrite\tAotFixtureWrite\tunproven pointer cursor",
        "emit\tAotFixtureRoot\t0\tAotFixtureLeaf,AotFixtureRoot\t",
        "skip\tAotFixtureEmpty\tAotFixtureEmpty\tvoid body has no observable effect",
    }<=set(lines) or "ref\tAotFixtureRoot\tFree" in lines:
        raise ValueError("Call edges do not match Cmp: "+repr([r for r in lines if "AotFixture" in r]))
    sym=(image/"symbols.tsv").read_text("ascii").splitlines()
    if any(row.startswith(("record\tAotFixtureOpaque\t","record\tAotFixtureOverlay\t")) for row in sym):
        raise ValueError("A forward or overlapping union gained a layout")
    required={
        "record\tAotFixturePair\t16\t2",
        "field\tAotFixturePair\tfirst\tI64\t0\t0\t8\t7\t0",
        "field\tAotFixturePair\tsecond\tI64\t0\t8\t8\t7\t0",
        "data\tAotFixtureCounter\tI64\t0\t7\t8\tbits\t11",
        "data\tAotFixtureShort\tI16\t0\t3\t2\tbits\t65533",
        "data\tAotFixtureState\tAotFixturePair\t0\t9\t16\tzero\t0",
        "data\tAotFixtureOctets\tU8i\t0\t2\t3\tzero\t0",
        "dim\tAotFixtureOctets\t3\t1",
        "init\tAotFixtureOctets\t0\t1\t5",
        "init\tAotFixtureOctets\t1\t1\t7",
        "init\tAotFixtureOctets\t2\t1\t9",
        "call\tAotFixtureVia\tAotFixtureBump\t(J)V",
        "call\tAotFixtureRoot\tAotFixtureLeaf\t(J)J",
        # The counter is used only transitively via the void callee.
        *("use\tAotFixtureVia\tAotFixture"+s for s in ("Counter","Short","State","Octets")),
    }
    if sym[0]!="AIWNIOS-AIR-SYMBOLS-1" or sym[-1]!="end" or not required<=set(sym):
        raise ValueError("Missing or invalid Cmp metadata: "+repr(required-set(sym)))
    abi=[line.split("\t") for line in sym if line.startswith("abi\tAotFixtureVia\t")]
    if len(abi)!=1 or abi[0][4:]!=["1","1","I64i:0:7","I64i:0:7:1:0:2"]:
        raise ValueError("AOT definition was not typed by Cmp: "+repr(abi))
    signed=(image/"HcrtAuto_AotFixtureVia.class").read_bytes()
    if (b"air/runtime/NativeMemory" in signed or b"aiwnios/runtime/LiveDataMemory$Checked" not in signed
            or b"aiwnios/runtime/HcrtSymbols" not in signed or b"global_AotFixtureCounter" not in signed):
        raise ValueError("Global relocation did not use the checked guest ABI")
    for rejected in ("AotFixtureErased","AotFixtureEmpty","AotFixtureRead","AotFixtureWrite","AotFixtureSlot","Free"):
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
          "typed global/array relocations and folded defaults captured; "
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
