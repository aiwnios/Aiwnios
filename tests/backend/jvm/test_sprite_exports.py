#!/usr/bin/env python3
"""Compare original Talons mesh edit payloads through the live JVM prompt."""
import argparse
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile

from sprite_start import ROOT

HERE = Path(__file__).resolve().parent

SOURCE = b'''U8 *left_sprite=$IB,"Left",BI=2$;
U8 *right_sprite=$IB,"Right",BI=3$;
I64 *mx=Mat4x4TranslationEqu(Mat4x4IdentNew,6,-5,2);
U8 *weighted_sprite=SpriteInterpolate(0.375,left_sprite,right_sprite);
// The lowered remainder can put Tri a fraction of a fixed-point unit below 0.
U8 *seam_sprite=SpriteInterpolate(Tri(17./5.,1./5.),left_sprite,right_sprite);
U8 *start_sprite=SpriteInterpolate(0.,left_sprite,right_sprite);
I64 SpriteHash(U8 *p) {
  I64 n=SpriteSize(p),i;
  U64 h=0;
  for(i=0;i<n;i++) h=h*131+p[i];
  return h;
}
U8 *moved_sprite=SpriteTransform(weighted_sprite,mx);
'''

# Invoke on lines following the include: the Java compiler heap has already
# been retired, and both returned payloads must be valid in later commands.
EXPRESSIONS = (
    "SpriteSize(weighted_sprite)",
    "SpriteSize(moved_sprite)",
    "SpriteHash(weighted_sprite)",
    "SpriteHash(moved_sprite)",
    "SpriteHash(seam_sprite)",
    "SpriteHash(start_sprite)",
    "moved_sprite[0]",
    "(moved_sprite+9)(I32 *)[0]-(weighted_sprite+9)(I32 *)[0]",
)

def assets():
    data = (ROOT / "Demo/Games/Talons.HC").read_bytes().split(b"\0",1)[1]
    result = [SOURCE,b"\0"]
    found = set()
    while data:
        number, _, count, _ = struct.unpack_from("<IIII",data)
        if count>len(data)-16: raise ValueError("Invalid stock Talons sprite record")
        if number in (2,3):
            found.add(number)
            result.append(data[:16+count])
        data=data[16+count:]
    if found!={2,3}: raise ValueError("Missing stock Talons bird sprites")
    return b"".join(result)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("jar", type=Path)
    parser.add_argument("--native",type=Path,required=True)
    parser.add_argument("--boot",type=Path,required=True)
    parser.add_argument("--jdk",type=Path,required=True)
    args=parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="aiwn-sprite-prompt-") as directory:
        root=Path(directory)
        boot=root/"native"
        boot.mkdir()
        runtime=root/"jvm"
        runtime.mkdir()
        for name in ("Src","Doc","God","HCRT2.BIN","HCRT2.DBG.Z"):
            (boot/name).symlink_to((args.boot/name).resolve(strict=True))
        asset=assets()
        for path in (boot,runtime):
            (path/"TalonsMeshes.HC").write_bytes(asset)
        include='#include "T:/TalonsMeshes.HC";\n'
        native_probe=include+''.join(f'"sprite-result %d\\n",{e};\n' for e in EXPRESSIONS)
        (boot/"SpriteProbe.HC").write_text(native_probe+"ExitAiwnios(0);\n")
        env={k:v for k,v in os.environ.items() if not k.startswith("AIWN_")}
        env.update(SDL_VIDEODRIVER="dummy",SDL_AUDIODRIVER="dummy",
                   AIWN_BLOCK_BACKEND="1",AIWN_BLOCK_STRICT="1")
        native=subprocess.run([args.native.resolve(),"-F","-dc","SpriteProbe.HC"],cwd=boot,env=env,
                              stdin=subprocess.DEVNULL,check=True,capture_output=True,timeout=30)
        expected=re.findall(rb"^sprite-result (-?\d+)$",native.stdout,re.M)
        if len(expected)!=len(EXPRESSIONS) or expected[:2]!=[b"962",b"962"] or expected[-2:]!=[b"152",b"6"]:
            raise ValueError(f"Native sprite edit oracle failed: {native.stdout[-2000:]!r}")
        if expected[2]==expected[3]:
            raise ValueError("Native transform did not alter the interpolated model")
        if expected[4]!=expected[5]:
            raise ValueError("Native triangle-wave seam differed from the start pose")
        jar=args.jar.resolve()
        binaries=args.jdk.resolve()/"bin"
        subprocess.run([binaries/"javac","--release","24","-cp",jar,"-d",runtime,
                        HERE/"prompt/PromptOracle.java",HERE/"SpriteQueueOracle.java",HERE/"SpriteDrawOracle.java",
                        HERE/"SpriteResultOracle.java"],check=True,timeout=60)
        for suite in ("SpriteQueueOracle","SpriteDrawOracle","SpriteResultOracle"):
            subprocess.run([binaries/"java","-Xverify:all","--illegal-native-access=deny",
                            "-cp",f"{runtime}:{jar}",f"aiwnios.runtime.{suite}"],
                           cwd=runtime,env={"PATH":"","LC_ALL":"C"},check=True,timeout=30)
        cleanup='U0 ReleaseSprites(){Free(weighted_sprite);Free(moved_sprite);Free(seam_sprite);Free(start_sprite);Free(mx);}\nReleaseSprites;\n'
        commands=include+"".join(e+";\n" for e in EXPRESSIONS)+cleanup+"51;\n"
        java=subprocess.run([binaries/"java","-Xverify:all","--illegal-native-access=deny",
                             "-cp",f"{runtime}:{jar}","aiwnios.runtime.PromptOracle","--definitions"],
                            input=commands.encode(),cwd=runtime,env={"PATH":"","LC_ALL":"C"},
                            capture_output=True,timeout=30)
        got=re.findall(rb"ans=0x[0-9A-Fa-f]+=(-?\d+)",java.stdout)
        if (java.returncode or b"Compiler:" in java.stdout or got[:len(expected)]!=expected or got[-1:]!=[b"51"]):
            raise ValueError(f"Live sprite edit differs from native {expected!r}: "
                             f"{java.stdout[-1600:]!r} {java.stderr[-1600:]!r}")
        print("Original Talons mesh interpolation and matrix transform matched native:",
              [int(v) for v in expected], "and managed allocations were freed.")


if __name__=="__main__":
    main()
