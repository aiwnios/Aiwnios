"""Export HolyC circle raster and task sleep primitives for the desktop."""
from pathlib import Path
import subprocess
import sys
from taskinit_full import ROOT, body

HOST = "aiwnios/runtime/HcrtGraphics"


def prepare(binary, root, out, env):
    source = out/"Circle.HC"
    globals_ = (ROOT/"Src/GrGlbls.HC").read_bytes().replace(b"} gr;",b"};\nextern CGrGlbls gr;")
    sleep = body("KMisc.HC",b"U0 Sleep(",b"F64 Ona2Freq(")
    assert sleep.count(b"  Yield;") == 2
    before, after = sleep.rsplit(b"  Yield;",1)
    sleep = before + b"  JvmWaitTicks(Fs->wake_jiffy);" + after
    source.write_bytes(b"\n".join((
        globals_, b"extern CTask *sys_winmgr_task;\nextern U0 JvmWaitTicks(I64);", sleep,
        body("GrMath.HC",b"public Bool Circle(",b"public Bool Ellipse("),
        body("GrPrimatives.HC",b"Bool GrPlot1(",b"public I64 GrPeek("),
        body("GrPrimatives.HC",b"Bool GrLinePlot(",b"public Bool GrLine("),
        body("GrPrimatives.HC",b"public Bool GrCircle(",b"public Bool GrEllipse("),
        Path(__file__).with_name("CircleRaster.HC").read_bytes(),
        body("KMathB.HC",b"#define LIN_CONGRUE_A",b"I64 Seed("),
        Path(__file__).with_name("GameRandomCheck.HC").read_bytes(),
        body("KMath.HC",b"F64 Abs(",b"F64 Trunc("),
        body("KMath.HC",b"F64 Wrap(",b"F64 D3Norm("),
        Path(__file__).with_name("GameMathCheck.HC").read_bytes(),
        b"I64 CirclePixels(CDC *dc) {return dc->body;}",
        b"""
I64 SleepCheck(Bool idle)
{
  U32 old_flags=Fs->task_flags;
  I64 before=__GetTicks,old_wake=Fs->wake_jiffy,result;
  if(idle) LBts(&Fs->task_flags,TASKf_IDLE);
  else LBtr(&Fs->task_flags,TASKf_IDLE);
  Sleep(15);
  result=(Bt(&Fs->task_flags,TASKf_IDLE)==idle)
    +2*(Fs->wake_jiffy>=before+15)
    +4*(__GetTicks>=Fs->wake_jiffy);
  Fs->task_flags=old_flags;
  Fs->wake_jiffy=old_wake;
  return result;
}
""",
    )))
    methods = "Circle,GrPlot1,GrLinePlot,GrCircle,CircleRaster,CirclePixels,Sleep,SleepCheck,RandI16,RandU16,RandI32,RandU32,RandI64,RandU64,Rand,GameRandomCheck,Abs,Wrap,GameMathCheck"
    imports = {
        "__GetTicks":"aiwnios/runtime/GuestHostIO.ticksMillis:()J",
        "Yield":"aiwnios/runtime/GuestScheduler.yieldTask:()V",
        "JvmWaitTicks":f"{HOST}.waitUntilTicks:(J)V",
        "GrBlot":f"{HOST}.unsupportedBrush:(JJJJ)J",
        "GrBlot3":f"{HOST}.unsupportedBrush3:(JJJJJ)J",
        "GrPlot0":"HcrtCompiledGraphics.GrPlot0:(JJJ)J",
        "IsPixCovered0":"HcrtCompiledGraphics.IsPixCovered0:(JJJ)J",
        "Ceil":"java/lang/Math.ceil:(D)D",
        "Cos":"java/lang/Math.cos:(D)D",
        "Sin":"java/lang/Math.sin:(D)D",
    }
    opts = [word for name,target in imports.items() for word in ("--import",f"{name}={target}")]
    subprocess.run([sys.executable,ROOT/"tools/holyc-to-jvm.py","--module","--unsafe",
                    "--managed-indirect","Circle","--code-address",f"GrLinePlot={HOST}.circlePlotHandle:()J",
                    "--data-import",f"gr={HOST}.graphics:()J","--data-import",f"sys_winmgr_task={HOST}.manager:()J",
                    *opts,binary,root,source,methods,out/"HcrtGamePrimitives.class"],
                    timeout=60,check=True,env=env)
