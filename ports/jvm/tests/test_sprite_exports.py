#!/usr/bin/env python3
"""Compare stock DolDoc sprite rendering and Talons mesh edits with native."""
import argparse
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[3]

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


def sprite_records():
    cases = []
    for path in ("Doc/HelpIndex.DD", "AiwniosHelp/Main.DD"):
        data = (ROOT/path).read_bytes().split(b"\0", 1)[1]
        while data:
            number, _, count, _ = struct.unpack_from("<IIII", data)
            if not 0 < count <= len(data)-16:
                raise ValueError(f"Invalid DolDoc attachment in {path}")
            # Keep the second image's negative coordinates on the canvas.
            x, y = (320, 104) if number == 2 else (64, 24)
            cases.append((f"{path}#{number}", data[16:16+count], x, y))
            data = data[16+count:]
    if len(cases) != 3:
        raise ValueError("Stock HelpIndex/Main sprite records changed")

    def point(tag, x, y):
        return struct.pack("<Bii", tag, x, y)

    # Selected text, literal %, DolDoc offsets, tabs and multiline boxes.
    cases.append(("text", b"\x01\x0f" + point(27|128, 0, 0) + b"100% $SX,2$Hi\n\tBye\0"
                  + point(28, 0, 35) + b"A\tB\nC\0\0", 12, 12))
    # Eight 3-bit directions exercise both byte crossings; no steps is valid.
    directions = sum(k << (3*k) for k in range(8)).to_bytes(3, "little")
    cases.append(("packed", b"\x01\x0c" + struct.pack("<Biii", 9, 8, 2, 2) + directions
                  + struct.pack("<Biii", 9, 0, 12, 12) + b"\0", 68, 56))
    cases.append(("fill-not", b"\x01\x05" + struct.pack("<Bi10i", 11, 5, 0, 0, 8, 0, 8, 8, 0, 8, 0, 0)
                  + point(22, 3, 3) + b"\0", 32, 32))
    return cases


def check_records(native, boot, env, binaries, jar, runtime):
    cases = sprite_records()
    lines = ["GrInit1;GrInit2;GrSetUpTables;", "CDC *canvas=DCNew(640,192,Fs); U8 *sprite;"]
    for i, (_, payload, x, y) in enumerate(cases):
        (boot/f"S{i}.bin").write_bytes(payload)
        lines += [f'sprite=FileRead("S{i}.bin");',
                  '"sprite-info %d %d\\n",SpriteTypeMask(sprite),SpriteSize(sprite);']
        for op in ("Sprite3", "Sprite3B"):
            lines += [f"DCFill(canvas,7);{op}(canvas,{x},{y},0,sprite);",
                      f'FileWrite("S{i}-{op}.bin",canvas->body,640*192);']
        lines.append("Free(sprite);")
    lines.append("DCDel(canvas);ExitAiwnios(0);")
    (boot/"Graphics.HC").write_text("\n".join(lines)+"\n")
    proc = subprocess.run([native, "-F", "-dc", "Graphics.HC"], cwd=boot, env=env,
                          stdin=subprocess.DEVNULL, capture_output=True, timeout=30)
    rows = re.findall(rb"^sprite-info (\d+) (\d+)$", proc.stdout, re.M)
    if proc.returncode or len(rows) != len(cases):
        raise ValueError(f"Native sprite render failed: {proc.stdout[-1600:]!r} {proc.stderr[-1200:]!r}")
    records = []
    for i, ((name, data, x, y), (mask, size)) in enumerate(zip(cases, rows)):
        if int(size) != len(data):
            raise ValueError(f"Native sprite size mismatch for {name}")
        for op in ("Sprite3", "Sprite3B"):
            frame = (boot/f"S{i}-{op}.bin").read_bytes()
            if len(frame) != 640*192 or frame.count(7) == len(frame):
                raise ValueError(f"Missing native sprite pixels for {name}/{op}")
        records.append(f"{i} {x} {y} {int(mask)} {name}")
    (boot/"cases.txt").write_text("\n".join(records)+"\n")
    proc = subprocess.run([binaries/"java", "-Xverify:all", "--illegal-native-access=deny",
                           "-cp", f"{runtime}:{jar}", "aiwnios.runtime.SpriteRecordsOracle"],
                          cwd=boot, env={"PATH":"", "LC_ALL":"C"}, capture_output=True, timeout=60)
    if proc.returncode:
        raise ValueError(f"JVM sprite render failed: {proc.stdout[-1200:]!r} {proc.stderr[-3000:]!r}")
    print(f"{2*len(cases)} PAL8 frames matched native, including stock HelpIndex and Main; "
          "record lengths, masks and malformed inputs checked.")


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
                        HERE/"SpriteResultOracle.java",HERE/"SpriteRecordsOracle.java"],check=True,timeout=60)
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
        check_records(args.native.resolve(), boot, env, binaries, jar, runtime)


if __name__=="__main__":
    main()
