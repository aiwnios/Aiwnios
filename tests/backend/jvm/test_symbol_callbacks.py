#!/usr/bin/env python3
"""Compare synchronous callbacks with native HolyC; verify deferred JVM jobs separately."""
import argparse
import os
from pathlib import Path
import sys
import shutil
import subprocess
import tempfile
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[3]))

from tools.jvm import bootstrap as probe
from prompt.probe import persistent_cases

ROOT = probe.ROOT
HERE = Path(__file__).resolve().parent
FIXTURE = b"""
#ifdef STAGE1
public I64 CBAsk(I64 (*cb)(I64 x),I64 y) {return (*cb)(y)+4;}
public F64 CBMix(F64 (*cb)(F64 x,I64 z),F64 y) {return (*cb)(y,2)+2.5;}
public I64 CBNow(U0 (*cb)()) {(*cb)();return 88;}
public I64 CBBoth(I64 (*first)(I64 x),I64 (*second)(I64 x)) {return (*first)(7)+(*second)(8);}
public I64 CBEscape(I64 (*cb)(I64 x)) {return cb+1;}
public I64 CBStore(I64 (*cb)(I64 x),I64 *p) {*p=cb;return 1;}
public I64 CBVarBridge(I64 (*cb)(I64 x),I64 y,...) {
 I64 delta=0;
 if (argc) delta=argv[0];
 return (*cb)(y)+argc+delta;
}
public I64 CBPack(I64 (*fn)(I64 x,...),I64 n) {return (*fn)(n,-4,40,1);}
public I64 CBEmpty(I64 (*fn)(I64 x,...),I64 n) {return (*fn)(n);}
public I64 CBPass(I64 (*f)(I64 x,...),I64 x) {return CBPack(f,x);}
public I64 CBNone(I64 (*fn)(...)) {return (*fn)(2,-13,15.25);}
public I64 CBAgain(I64 (*fn)(I64 x,...),I64 y,...) {
 return (*fn)(y,argc,argv[0])+argv[1];
}
public I64 CBVAWrite(I64 (*fn)(I64 x,...),I64 *p) {*p=fn;return 0;}
public I64 CBWrongShape(I64 (*fn)(I64 x,...),I64 y) {return CBAsk(fn,y);}
public I64 CBVABits(I64 (*fn)(I64 x,...),I64 y) {return (*fn)(y,15.25);}
public I64 CBVAChoice(I64 (*a)(I64 x,...),I64 (*b)(I64 x,...),I64 y) {
 I64 (*fn)(I64 x,...);
 if(y>0) fn=a;else fn=b;
 return (*fn)(y,10,-1);
}
public I64 CBField(I64 (*cb)(I64 x),I64 y) {return (*cb)(y.i32[1]);}
public I64 CBPartial(I64 (*cb)(I64 x),I64 y) {return (*cb)(y)+(&cb)(U8 *)[1];}
public I64 CBAlias(I64 (*left)(I64 x),I64 (*right)(I64 x),I64 y) {
  I64 (*visit)(I64 x);
  if(y>0) visit=left;else visit=right;
  return (*visit)(y);
}
public I64 CBLocal(I64 (*left)(I64 x),I64 y) {
  I64 (*visit)(I64 x);visit=left;
  return (*visit)(y);
}
public I64 CBBad(I64 (*left)(I64 x),I64 y) {
  I64 (*visit)(I64 x);visit=left;
  if(y<3) visit=y;
  return (*visit)(y);
}
public I64 CBHalf(I64 (*left)(I64 x),I64 y) {
  I64 (*visit)(I64 x);
  if(y>0) visit=left;
  return (*visit)(y);
}
public I64 CBWrong(I64 (*left)(I64 x),I64 (*right)(U64 x),I64 y) {
  I64 (*visit)(I64 x);
  if(y>0) visit=left;else visit=right;
  return (*visit)(y);
}
#endif
"""
DECLARATIONS = b"""
extern I64 CBPack(I64 (*fn)(I64 x,...),I64 n);
extern I64 CBEmpty(I64 (*fn)(I64 x,...),I64 n);
extern I64 CBPass(I64 (*f)(I64 x,...),I64 x);
extern I64 CBNone(I64 (*fn)(...));
extern I64 CBAgain(I64 (*fn)(I64 x,...),I64 y,...);
extern I64 CBVABits(I64 (*fn)(I64 x,...),I64 y);
extern I64 CBVAChoice(I64 (*a)(I64 x,...),I64 (*b)(I64 x,...),I64 y);
extern I64 CBField(I64 (*cb)(I64 x),I64 y);
extern I64 CBAlias(I64 (*left)(I64 x),I64 (*right)(I64 x),I64 y);
extern I64 CBLocal(I64 (*left)(I64 x),I64 y);
extern I64 CBAsk(I64 (*cb)(I64 x),I64 y);
extern F64 CBMix(F64 (*cb)(F64 x,I64 z),F64 y);
extern I64 CBNow(U0 (*cb)());
extern I64 CBBoth(I64 (*first)(I64 x),I64 (*second)(I64 x));
extern I64 CBVarBridge(I64 (*cb)(I64 x),I64 y,...);
"""
CASES = [
    ("I64 CmpCB(I64 a,I64 b){return a-b;}", None),
    ("I64 ar[5];", None),
    ("I64 TrialCB(){ar[0]=4;ar[1]=0;ar[2]=9;ar[3]=3;ar[4]=1;QSortI64(ar,5,&CmpCB);"
     "return ar[0]*10000+ar[1]*1000+ar[2]*100+ar[3]*10+ar[4];}", None),
    ("TrialCB;", 1349),
    ("Bool PlotCB(U8 *aux,I64 x,I64 y,I64 z){*aux=*aux+1;return *aux<3;}", None),
    ("U8 px[2];", None),
    ("Circle(px,0,0,0,4,&PlotCB);", 0), ("px[0];", 3), ("px[0]=0;", 0),
    ("Ellipse(px,0,0,0,4,3,&PlotCB);", 0), ("px[0];", 3),
    ("Bool NestedCB(U8 *aux,I64 x,I64 y,I64 z){*aux=*aux+1;return TrialCB()==1349 && *aux<3;}", None),
    ("px[0]=0;", 0), ("Circle(px,0,0,0,4,&NestedCB);", 0), ("px[0];", 3),
    ("I64 NextCB(I64 i){return i+1;}", None),
    ("CBAsk(&NextCB,37);", 42),
    ("px[0]=0;", 0), ("RegPoly(px,0,0,0,4,4,4,&NestedCB);", 0), ("px[0];", 3),
    ("Bool CoordCB(U8 *aux,I64 x,I64 y,I64 z){*aux=*aux+x*10+y+z;return x>2;}", None),
    ("px[0]=0;", 0), ("RegPoly(px,0,0,1,4,4,4,&CoordCB);", 0), ("px[0];", 90),
    ("I64 PrevCB(I64 i){return i-1;}", None),
    ("CBAlias(&NextCB,&PrevCB,7);", 8),
    ("CBAlias(&NextCB,&PrevCB,-7);", -8),
    ("CBField(&NextCB,0x0000002900000000);", 42),
    ("CBLocal(&NextCB,41);", 42),
    ("U0 NowCB(){px[0]=15;return;}", None),
    ("CBNow(&NowCB);", 88), ("px[0];", 15),
    ("CBBoth(&NextCB,&NextCB);", 17),
    ("CBVarBridge(&NextCB,10);", 11), ("CBVarBridge(&NextCB,10,20,30);", 33),
    ("I64 LiveSum(I64 x,...){I64 i;for(i=0;i<argc;++i)x+=argv[i];return x;}", None),
    ("I64 LiveCount(I64 x,...){return x+argc;}", None),
    ("I64 LiveZero(...){return argc;}", None),
    ("I64 LiveBits(I64 x,...){return argv[0];}", None),
    ("CBPack(&LiveSum,14);", 51), ("CBEmpty(&LiveSum,51);", 51),
    ("CBPass(&LiveSum,14);", 51), ("CBAgain(&LiveSum,3,44,2);", 51),
    ("CBNone(&LiveZero);", 3), ("CBVABits(&LiveBits,1);", 0x402e800000000000),
    ("I64 LiveNested(I64 x,...){return CBPack(&LiveCount,x)+argv[0]+argc;}", None),
    ("CBPack(&LiveNested,49);", 51),
    ("CBVAChoice(&LiveSum,&LiveCount,42);", 51),
    ("CBVAChoice(&LiveSum,&LiveCount,-7);", -5),
]


def verify(binary, jdk, work):
    source = work / "fixture"
    source.mkdir()
    shutil.copytree(ROOT / "Src", source / "Src")
    for name in ("Doc","God","runtime","examples","tools","c","vendor","Demo"):
        (source / name).symlink_to(ROOT / name, target_is_directory=True)
    for name, additions in (("FULL_PACKAGE.HC", FIXTURE), ("KernelA.HH", DECLARATIONS)):
        with (source / "Src" / name).open("ab") as stream:
            stream.write(additions)
    env = {k:v for k,v in os.environ.items() if not k.startswith("AIWN_")}
    env.update(SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy", AIWN_BLOCK_BACKEND="1",
               AIWN_BLOCK_STRICT="1", AIWN_CIR_LEGACY_OPT="0", AIWN_CIR_TYPED_LOCALS="1",
               AIWN_CIR_VALUE_ARGS="1")
    probe.bootstrap(binary, source, env)
    jar = work / "Fixture.jar"
    probe.ROOT = source
    try:
        probe.run(binary, [jdk], False, ROOT / "vendor/air",
                  ROOT / "runtime/jvm/aiwnios/runtime/DataHeap.java", False, True, True,
                  task_init=True, second_task=True, compiler_tables=True, compiler_init=True,
                  bundle=jar, keyboard=True, mouse=True, kmain=True, graphics=True,
                  doldoc=True, welcome=True, guest_shell=True)
    finally:
        probe.ROOT = ROOT
    with zipfile.ZipFile(jar) as image:
        for name in ("CBAsk","CBMix","CBNow","CBBoth","CBVarBridge","QSortI64","Circle","Ellipse","Bezier2","Bezier3",
                     "Line","RegPoly","CBField","CBAlias","CBLocal",
                     "CBPack","CBEmpty","CBNone","CBPass","CBAgain","CBVABits","CBVAChoice"):
            if "aiwnios/runtime/HcrtSymbols".encode() not in image.read(f"HcrtAuto_{name}.class"):
                raise AssertionError(f"Missing typed adapter: {name}")
        for name in ("CBEscape","CBStore","CBPartial","CBHalf","CBBad","CBWrong","CBVAWrite","CBWrongShape"):
            if f"HcrtAuto_{name}.class" in image.namelist():
                raise AssertionError(f"Unproven callback escape: {name}")
    subprocess.run([jdk / "bin/javac","--release","24","-cp",jar,"-d",work,
                    HERE / "prompt/PromptOracle.java", HERE / "prompt/CallbackOracle.java",
                    HERE / "GuestJobsOracle.java", HERE / "prompt/JobCallbackOracle.java"],
                   check=True, timeout=60)
    java = [jdk / "bin/java","-Xverify:all","--illegal-native-access=deny",
            "-cp",os.pathsep.join(map(str,(work,jar)))]
    options = dict(cwd=work,env={"PATH":"","LC_ALL":"C"})
    for oracle in ("CallbackOracle", "GuestJobsOracle", "JobCallbackOracle"):
        subprocess.run([*java, "aiwnios.runtime." + oracle], **options, check=True, timeout=60)
    options.update(stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.PIPE)
    persistent_cases(binary,source,env,[*java,"aiwnios.runtime.PromptOracle"],options,
                     "callback-image",CASES,b"session 34 0 -5\ndefinitions 15")


if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--native",type=Path,required=True)
    parser.add_argument("--jdk",type=Path,required=True)
    args=parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="aiwn-jvm-symbol-callbacks-") as directory:
        verify(args.native.resolve(strict=True),args.jdk.resolve(strict=True),Path(directory))
