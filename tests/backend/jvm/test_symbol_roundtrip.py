#!/usr/bin/env python3
"""Compare global symbol access across bundled AOT and the live HolyC compiler."""
import argparse
import os
from pathlib import Path
import sys
import re
import shutil
import subprocess
import tempfile
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[3]))

from tools.jvm import bootstrap as probe

ROOT = probe.ROOT
HERE = Path(__file__).resolve().parent
FIXTURE = b"""
#ifdef STAGE1
public I64 LCount(I64 ch){return StrOcc("abracadabra",ch);}
public I64 LNested(I64 ch){return LCount(ch)+StrOcc("baa",ch);}
public I64 LEnd(I64 pos){U8 *s="abc";return s[pos];}
public I64 LEmpty(I64 pos){U8 *s="";return s[pos];}
public I64 LWrite(I64 pos){U8 *s="immutable";s[pos]='x';return s[pos];}
public U8 *LRaw(){return "address";}
public I64 LAdd(I64 x){return StrOcc("bad"+1,x);}
public I64 LInside(I64 x){U8 *s="A\\x00B";return s[x];}
public I64 VACount(...){return argc;}
public I64 VAFold(I64 seed,I64 n,I64 *v) {
    I64 i;
    for(i=0;i<n;++i)seed+=v[i];
    return seed;
}
public I64 VAChain(I64 seed,I64 n,I64 *v){return VAFold(seed,n,v);}
public I64 VARelay(I64 seed=3,...){return VAChain(seed,argc,argv);}
public I64 VAPair(...){return VACount(argc,argv);}
public I64 VALink(I64 n){return VARelay(n,-1,50,-1);}
public I64 VASkip(I64 i,...){return VAFold(0,argc-i,argv+i);}
public I64 VAMut(I64 *first,I64 n,I64 *v) {if(n)v[0]+=2;return *first;}
public I64 VAAlias(...){return VAMut(argv,argc,argv)+argv[0];}
public I64 VAMore(...){return VAChain(0,argc+1,argv);}
public I64 VABadRelay(I64 a){return VAMore(a);}
public I64 VAWordAt(I64 i,I64 n,I64 *v){return v[i];}
public I64 VAMixed(I64 index,...){return VAWordAt(index,argc,argv);}
public I64 VASum(I64 x=2,...){I64 n; for(n=0;n<argc;n++)x+=argv[n];return x;}
public I64 VARepeat(I64 x,...){return argv[0]-argv[1]+argv[0]+x;}
public F64 VAMul(F64 y=2.5,...){return y*argv[0](F64);}
public I64 VAWord(I64 index,...){return argv[index];}
public I64 VANonNull(...){return argv!=NULL;}
public I64 VARead(I64 index,...){return *argv[index](I64 *);}
public U0 VASet(I64 *dst,...){*dst=argv[0]+argv[1];}
public I64 VADirect(I64 n){return VASum(n,13,26);}
public I64 VANested(I64 x,...){return VASum(argv[0],13,26)+argv[1]+x;}
public I64 VAEmpty(I64 x,...){return VASum(x)+argc;}
public I64 VADefault(){return VASum();}
public I64 VAJoin(I64 x){return VARepeat(VASum(x,1),20,-8);}
public I64 VAMix(I64 i){return VAWord(i,-123,15.25,8);}
public F64 VADouble(F64 x){return VAMul(x,12.75);}
public I64 VABadIndex(I64 n){return VAWord(n,15);}
public I64 VANoTail(I64 n){return VAWord(n);}
public I64 VADeepIndex(I64 n){return VASum(VABadIndex(n),36);}
public I64 VADirectRead(I64 n){return VARead(0,n);}
public I64 VADirectSet(I64 *dst){VASet(dst,-10,61);return *dst;}
public I64 VAMax(){return VACount(1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16);}
public I64 VAOver(){return VACount(1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17);}
public I64 VALoop(I64 n){I64 x=0;while(n-->0)x=VASum(x,5,-4);return x;}
public I64 *VAEscape(...){return argv;}
public I64 HeapDispose(U8 *p) { I64 n=MSize(p); Free(p); return n; }
public I64 HeapOuter(U8 *p) { return HeapDispose(p)+1; }
public I64 HeapArena(CCmpCtrl *cc) {
    CirFreeAll(cc); RpnArenaFreeAll(cc); return cc->ir==NULL;
}
public I64 *OwnDirect(I64 bytes) { return CAlloc(bytes); }
public I64 *OwnInit(I64 n) { I64 *p=MAlloc(16); p[0]=n; p[1]=n+5; return p; }
public I64 *OwnChoice(I64 n) { if (n<0) return NULL; return CAlloc(n); }
public I64 *OwnOffset(I64 n) { I64 *p=MAlloc(16); return p+n; }
public I64 *OwnLeak(I64 *sink) { I64 *p=MAlloc(16); *sink=p; return p; }
public I64 *OwnOther(CTask *t) { return CAlloc(8,t); }
public I64 OwnUse(I64 n) { return *OwnInit(n); }
public I64 LinkRoundtripCounter;
public I64 LinkRoundtripBump(I64 delta) {
  LinkRoundtripCounter += delta;
  return LinkRoundtripCounter;
}
public I64 LinkRoundtripRead() { return LinkRoundtripCounter; }
public I64 PTCells[2];
public I64 *PTSelect(I64 *first,I64 *second,I64 index) {
    if (index<0) return NULL;
    return first+index;
}
public I64 *PTGlobal(I64 index) {return PTCells+index;}
public I64 *PTRaw(I64 number) {return number(I64 *);}
public I64 *PTLocal() {I64 value=7;return &value;}
public I64 *PTNullable(I64 *first) {return first;}
public I64 *PTZero() {return NULL;}
public I64 PTIndirect(I64 *first,I64 *second,I64 index) {
    return PTSelect(first,second,index)==second;
}
#endif
"""
# A compiled caller passes a checked vector, not 256 JVM parameters.
# Reject a longer literal pack rather than silently truncating its count.
for name, width in ((b"VAWide", 256), (b"VATooWide", 257)):
    FIXTURE += (b"\n#ifdef STAGE1\npublic I64 " + name + b"(){return VARelay(5,"
                + b",".join([b"1"] * width) + b");}\n#endif\n")
# Required by the native HCRT loader so the same fixture is callable there.
# The JVM linker must use the typed definition, not an explicit Java mapping.
DECLARATIONS = b"""
extern I64 LCount(I64 ch);
extern I64 LNested(I64 ch);
extern I64 LEnd(I64 pos);
extern I64 LEmpty(I64 pos);
extern I64 LWrite(I64 pos);
extern I64 LAdd(I64 x);
extern I64 LInside(I64 x);
extern I64 VACount(...);
extern I64 VARelay(I64 seed=3,...);
extern I64 VAPair(...);
extern I64 VALink(I64 n);
extern I64 VASkip(I64 i,...);
extern I64 VAAlias(...);
extern I64 VAMore(...);
extern I64 VABadRelay(I64 a);
extern I64 VAMixed(I64 index,...);
extern I64 VAOver();
extern I64 VAWide();
extern I64 VASum(I64 x=2,...);
extern I64 VARepeat(I64 x,...);
extern F64 VAMul(F64 y=2.5,...);
extern I64 VAWord(I64 index,...);
extern I64 VANonNull(...);
extern I64 VARead(I64 index,...);
extern U0 VASet(I64 *dst,...);
extern I64 VADirect(I64 n);
extern I64 VANested(I64 x,...);
extern I64 VAEmpty(I64 x,...);
extern I64 VADefault();
extern I64 VAJoin(I64 x);
extern I64 VAMix(I64 i);
extern F64 VADouble(F64 x);
extern I64 VABadIndex(I64 n);
extern I64 VANoTail(I64 n);
extern I64 VADeepIndex(I64 n);
extern I64 VADirectRead(I64 n);
extern I64 VADirectSet(I64 *dst);
extern I64 VAMax();
extern I64 VALoop(I64 n);
extern I64 HeapDispose(U8 *p);
extern I64 HeapOuter(U8 *p);
extern I64 HeapArena(CCmpCtrl *cc);
extern I64 *OwnDirect(I64 bytes);
extern I64 *OwnInit(I64 n);
extern I64 *OwnChoice(I64 n);
extern I64 LinkRoundtripCounter;
extern I64 LinkRoundtripBump(I64 delta);
extern I64 LinkRoundtripRead();
extern I64 PTCells[2];
extern I64 *PTSelect(I64 *first,I64 *second,I64 index);
extern I64 *PTGlobal(I64 index);
extern I64 *PTNullable(I64 *first);
extern I64 *PTZero();
extern I64 PTIndirect(I64 *first,I64 *second,I64 index);
"""
CASES = (
    ("VACount;", 0),
    ("VACount();", 0),
    ("VACount(3,-1,2.5);", 3),
    ("VASum();", 2),
    ("VASum(11);", 11),
    ("VASum(,4,-3);", 3),
    ("VASum(-1,17,50,-15);", 51),
    ("VARepeat(-13,31,-2);", 51),
    ("VAWord(0,-123,15.25,8);", -123),
    ("VAWord(1,-123,15.25,8);", 0x402e800000000000),
    ("VAWord(2,-123,15.25,8);", 8),
    ("VAMul(4.,12.75)==51.;", 1),
    ("VAMul(,4.)==10.;", 1),
    ("VARepeat(VASum(1,2),VAWord(0,20),-8);", 51),
    ("VANonNull();", 1),
    ("VADirect(12);", 51),
    ("VADeepIndex(0);", 51),
    ("VAMax();", 16),
    ("VAOver();", 17),
    ("VAWide();", 261),
    ("VARelay();", 3),
    ("VARelay(,-1,50,-1);", 51),
    ("VARelay(1," + ",".join(["1"]*50) + ");", 51),
    ("VACount(" + ",".join(["1"]*127) + ");", 127),
    ("VARelay(1,VASum(2,2)," + ",".join(["1"]*46) + ");", 51),
    ("VARelay(1,2,-3,51);", 51),
    ("VALink(3);", 51),
    ("VASkip(2,7,8,50,1);", 51),
    ("VAPair(1,2,3,4,5);", 2),
    ("VAMixed(1,0,15.25,-8);", 0x402e800000000000),
    ("VAAlias(24,7);", 52),
    ("VADirectSet(PTCells);", 51),
    ("PTCells[0];", 51),
    ("VANested(9,4,-1);", 51),
    ("VAEmpty(49,4,-1);", 51),
    ("VADefault();", 2),
    ("VAJoin(2);", 51),
    ("VAMix(0);", -123),
    ("VAMix(1);", 0x402e800000000000),
    ("VAMix(2);", 8),
    ("VADouble(4.)==51.;", 1),
    ("VALoop(1031);", 1031),
    ("LinkRoundtripCounter;", 0),
    ("LinkRoundtripBump(7);", 7),
    ("LinkRoundtripCounter;", 7),
    ("LinkRoundtripCounter=41;", 41),
    ("LinkRoundtripRead();", 41),
    ("LinkRoundtripBump(1);", 42),
    ("LinkRoundtripCounter;", 42),
    ("HeapDispose(NULL);", 0),
    ("HeapDispose(CAlloc(8));", 8),
    ("HeapOuter(CAlloc(9));", 73),
    ("HeapOuter(CAlloc(96));", 201),
    ("(PTCells[0]=CAlloc(sizeof(CCmpCtrl)))!=0;", 1),
    ("(PTCells[0](CCmpCtrl *)->ir=CAlloc(sizeof(CIRArray)))!=0;", 1),
    ("HeapArena(PTCells[0]);", 1),
    ("Free(PTCells[0]),51;", 51),
    ("(PTCells[0]=OwnInit(39))!=0;", 1),
    ("PTCells[0](I64 *)[1];", 44),
    ("Free(PTCells[0]),51;", 51),
    ("(PTCells[0]=OwnDirect(16))!=0;", 1),
    ("PTCells[0](I64 *)[1];", 0),
    ("Free(PTCells[0]),51;", 51),
    ("OwnChoice(-1)==NULL;", 1),
    ("LCount(97);", 5),
    ("LNested(97);", 7),
    ("LEnd(3);", 0),
    ("LEmpty(0);", 0),
    ("LAdd(98);", 0),
    ("LInside(0);", 65),
    ("LInside(1);", 0),
    ("LInside(2);", 66),
    ("PTCells[0]=0;", 0),
    ("StrPrintHex(PTCells,0xC0DE,4)==PTCells(U8 *)+4;", 1),
    ("PTCells[0];", int.from_bytes(b"C0DE","little")),
    ("StrPrintHex(PTCells,0x1234ABCD,8)==PTCells(U8 *)+8;", 1),
    ("PTCells[0];", int.from_bytes(b"1234ABCD","little")),
    ("PTCells[1]=37;", 37),
    ("PTSelect(PTCells,PTCells,1)==PTCells+1;", 1),
    ("PTSelect(PTCells,PTCells,-1)==NULL;", 1),
    ("PTNullable(NULL)==NULL;", 1),
    ("PTGlobal(1)==PTCells+1;", 1),
    ("PTIndirect(PTCells,PTCells,0);", 1),
    ("*PTGlobal(1);", 37),
    ("PTCells[0]=0x62636261;", 0x62636261),
    ("PTCells[1]=98;", 98),
    ("StrFirstOcc(PTCells,PTCells+1)==PTCells(U8 *)+1;", 1),
    ("StrLastOcc(PTCells,PTCells+1)==PTCells(U8 *)+3;", 1),
    ("PTCells[1]=100;", 100),
    ("StrFirstOcc(PTCells,PTCells+1)==NULL;", 1),
)


def verify(binary, jdk, work):
    source = work / "fixture"
    source.mkdir()
    shutil.copytree(ROOT / "Src", source / "Src")
    for name in ("Doc", "God", "runtime", "examples", "tools", "c", "vendor", "Demo"):
        (source / name).symlink_to(ROOT / name, target_is_directory=True)
    for name, additions in (("FULL_PACKAGE.HC", FIXTURE), ("KernelA.HH", DECLARATIONS)):
        with (source / "Src" / name).open("ab") as stream:
            stream.write(additions)
    env = {k: v for k, v in os.environ.items() if not k.startswith("AIWN_")}
    env.update(SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy",
               AIWN_BLOCK_BACKEND="1", AIWN_BLOCK_STRICT="1",
               AIWN_CIR_LEGACY_OPT="0", AIWN_CIR_TYPED_LOCALS="1", AIWN_CIR_VALUE_ARGS="1")
    probe.bootstrap(binary, source, env)
    expected = [answer for _, answer in CASES]
    native = source / "LinkRoundtrip.HC"
    native.write_text("".join(
        f'"link %d\\n",ExePutS2("{snippet}");\n' for snippet, _ in CASES
    ) + "ExitAiwnios(0);\n")
    reference = subprocess.run([binary, "-F", "-dc", native.name], cwd=source, env=env,
                               stdin=subprocess.DEVNULL, capture_output=True,
                               check=True, timeout=30)
    native_values = [int(x) for x in re.findall(rb"(?m)^link (-?[0-9]+)$", reference.stdout)]
    if native_values != expected:
        raise AssertionError(f"Native fixture: expected {expected}, got {native_values}")

    jar = work / "Fixture.jar"
    # Run the ordinary probe/bundle path against a private copy of Src.
    # No test-only options or symbol names are added to the compiler or runner.
    probe.ROOT = source
    try:
        probe.run(binary, [jdk], False, ROOT / "vendor/air",
                  ROOT / "runtime/jvm/aiwnios/runtime/DataHeap.java", False, True, True,
                  task_init=True, second_task=True, compiler_tables=True, compiler_init=True,
                  bundle=jar, keyboard=True, mouse=True, kmain=True, graphics=True,
                  doldoc=True, welcome=True, guest_shell=True)
    finally:
        probe.ROOT = ROOT
    subprocess.run([jdk / "bin/javac", "--release", "24", "-cp", jar, "-d", work,
                    HERE / "prompt/PromptOracle.java", HERE / "prompt/BorrowOracle.java",
                    HERE / "prompt/VariadicOracle.java"],
                   check=True, timeout=60)
    subprocess.run([jdk / "bin/java", "-Xverify:all", "--illegal-native-access=deny",
                    "-cp", os.pathsep.join(map(str, (work, jar))), "aiwnios.runtime.BorrowOracle"],
                   cwd=work, env={"PATH": "", "LC_ALL": "C"}, check=True, timeout=60)
    subprocess.run([jdk / "bin/java", "-Xverify:all", "--illegal-native-access=deny",
                    "-cp", os.pathsep.join(map(str, (work, jar))), "aiwnios.runtime.VariadicOracle"],
                   cwd=work, env={"PATH": "", "LC_ALL": "C"}, check=True, timeout=60)
    prompt = subprocess.run([jdk / "bin/java", "-Xverify:all", "--illegal-native-access=deny",
                             "-cp", os.pathsep.join(map(str, (work, jar))),
                             "aiwnios.runtime.PromptOracle", "--session"],
                            input="".join(s + "\n" for s, _ in CASES).encode(),
                            cwd=work, env={"PATH": "", "LC_ALL": "C"},
                            capture_output=True, check=True, timeout=60)
    jvm_values = [int(x) for x in re.findall(rb"ans=0x[0-9a-fA-F]+=(-?[0-9]+)", prompt.stdout)]
    if jvm_values != native_values or f"session {len(CASES)} 0 {expected[-1]}".encode() not in prompt.stdout:
        raise AssertionError(f"AOT/JIT shared storage: expected {native_values}; "
                             f"JVM output {prompt.stdout!r}; {prompt.stderr[-500:]!r}")
    faults = subprocess.run([jdk / "bin/java", "-Xverify:all", "--illegal-native-access=deny",
                             "-cp", os.pathsep.join(map(str, (work, jar))),
                             "aiwnios.runtime.PromptOracle", "--session"],
                            input=b"LWrite(0);\nLEnd(4);\nLEnd(-1);\nLCount(97);\n",
                            cwd=work, env={"PATH": "", "LC_ALL": "C"},
                            capture_output=True, timeout=60)
    if (faults.returncode or b"session 1 3 5" not in faults.stdout or
            faults.stdout.count(b"Read-only HCRT data symbol")!=1 or
            faults.stdout.count(b"Access outside checked HCRT operands")!=2):
        raise AssertionError(f"Literal mutation/bounds recovery: {faults.stdout!r} {faults.stderr[-500:]!r}")
    # The *live* adapter flattens the tail into a JVM descriptor. Its limit
    # applies to fixed and extra words together. Both malformed signatures
    # and a nested bounds fault must leave subsequent expressions runnable.
    calls = [
        "VACount(" + ",".join(["1"] * 128) + ");",
        "VARelay(1," + ",".join(["1"] * 127) + ");",
        "VARelay(1," + ",".join(["1"] * 126) + ");",
        "VABadRelay(2);",
        "VARelay(1,50);",
    ]
    limits = subprocess.run([jdk / "bin/java", "-Xverify:all", "--illegal-native-access=deny",
                             "-cp", os.pathsep.join(map(str, (work, jar))),
                             "aiwnios.runtime.PromptOracle", "--session"],
                            input=("\n".join(calls) + "\n").encode(),
                            cwd=work, env={"PATH": "", "LC_ALL": "C"},
                            capture_output=True, check=True, timeout=60)
    if (b"session 2 3 51" not in limits.stdout or
            re.findall(rb"ans=0x[0-9a-fA-F]+=(-?[0-9]+)", limits.stdout) != [b"127", b"51"] or
            b"Unsupported CIR operand count" not in limits.stdout or
            b"Unsupported indirect or oversized variadic call" not in limits.stdout or
            b"Guest varargs: Access outside checked HCRT operands" not in limits.stdout):
        raise AssertionError(f"Variadic bounds/recovery: {limits.stdout!r} {limits.stderr[-500:]!r}")
    with zipfile.ZipFile(jar) as image:
        if "HcrtAuto_VATooWide.class" in image.namelist():
            raise AssertionError("Truncated oversized checked argument vector")
        rows = (line.split("\t") for line in
                image.read("hcrt-auto.tsv").decode("ascii").splitlines()[1:])
        exports = {name: (owner, state) for name, owner, state, _ in rows}
        for name in ("LinkRoundtripBump", "LinkRoundtripRead", "PTSelect", "PTIndirect",
                     "StrPrintHex", "LCount", "LNested", "LEnd", "LEmpty", "LWrite", "LAdd", "LInside",
                     "PTNullable", "PTGlobal", "PTZero", "VACount", "VASum", "VARepeat",
                     "VAMul", "VAWord", "VANonNull", "VARead", "VASet",
                     "VADirect", "VANested", "VAEmpty", "VADefault", "VAJoin",
                     "VAMix", "VADouble", "VABadIndex", "VALoop", "VANoTail", "VADeepIndex",
                     "VARelay", "VAChain", "VAFold", "VAPair", "VALink", "VASkip", "VAAlias",
                     "VAMixed", "VABadRelay", "VAMore", "VAOver", "VAWide",
                     "VADirectRead", "VADirectSet", "VAMax"):
            owner, state = exports.get(name, ("", "missing"))
            if state != "emitted" or owner + ".class" not in image.namelist():
                raise AssertionError(f"{name} must come from the AOT image, got {state}")
        for name in ("PTRaw","PTLocal","VAEscape","LRaw"):
            if "HcrtAuto_"+name+".class" in image.namelist():
                raise AssertionError(f"Unproven pointer result escaped: {name}")
        for name in ("HeapDispose","HeapOuter","HeapArena"):
            owner,state=exports.get(name,("", "missing"))
            if (state!="emitted" or b"freeOwned" not in image.read(owner+".class") or
                    name!="HeapArena" and b"sizeOwned" not in image.read(owner+".class")):
                raise AssertionError(f"Unverified heap dependency: {name}")
        for name in ("OwnInit","OwnDirect","OwnChoice"):
            owner,state=exports.get(name,("", "missing"))
            if state!="emitted" or b"allocateResult" not in image.read(owner+".class"):
                raise AssertionError(f"Unverified constructor: {name}")
        for name in ("OwnOffset","OwnLeak","OwnOther","OwnUse"):
            if "HcrtAuto_"+name+".class" in image.namelist():
                raise AssertionError(f"Unproven allocation escape: {name}")
    print(f"AOT/JIT shared data, pointer results and varargs: {len(CASES)} values match the native prompt.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--native", type=Path, required=True)
    parser.add_argument("--jdk", type=Path, required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="aiwn-jvm-symbol-roundtrip-") as directory:
        verify(args.native.resolve(strict=True), args.jdk.resolve(strict=True), Path(directory))


if __name__ == "__main__":
    main()
