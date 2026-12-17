"""Emit original HolyC line, plot and bitmap primitives for the JVM graphics host."""
import re
import subprocess
import sys

from . import BOOT, ROOT
from .taskinit import body

HOST = "aiwnios/runtime/HcrtGraphics"
BRIDGE = "aiwnios/runtime/HcrtRaster"


def prepare(binary, root, out, env):
    globals_ = (ROOT / "Src/GrGlbls.HC").read_bytes().replace(b"} gr;", b"};\nextern CGrGlbls gr;")

    def emit(owner, parts, methods, imports, *opts):
        code = out / (owner + ".HC")
        code.write_bytes(b"\n".join((globals_, b"extern CTask *sys_winmgr_task; extern CTextGlbls text;", *parts)))
        bindings = [word for name, binding in imports.items() for word in ("--import", f"{name}={binding}")]
        subprocess.run([sys.executable, ROOT / "ports/jvm/tools/holyc-to-jvm.py", "--module", "--unsafe",
                        "--data-import", f"gr={HOST}.graphics:()J", *opts, *bindings,
                        binary, root, code, methods, out / (owner + ".class")],
                       timeout=60, check=True, env=env)

    emit("HcrtRasterLayout", (b"""
I64 RasterAbi(I64 field) {
  switch(field) {
    case 0: return sizeof(CDC);
    case 1: return offset(CDC.width);
    case 2: return offset(CDC.width_internal);
    case 3: return offset(CDC.height);
    case 4: return offset(CDC.flags);
    case 5: return offset(CDC.body);
    case 6: return offset(CDC.depth_buf);
    case 7: return offset(CDC.win_task);
    case 8: return offset(CDC.brush);
    case 9: return offset(CDC.r);
    case 10: return offset(CDC.transform);
    case 11: return offset(CGrGlbls.dc);
    case 12: return sizeof(CTask);
    case 13: return DCF_SCRN_BITMAP;
    case 14: return DCF_DONT_DRAW;
    case 15: return DCF_TRANSFORMATION;
    case 16: return offset(CDC.thick);
    case 17: return offset(CDC.dc_signature);
    case 18: return DCS_SIGNATURE_VAL;
    case 19: return DCF_SYMMETRY;
    case 20: return sizeof(CD3I32);
    case 21: return sizeof(CMeshTri);
    case 22: return offset(CMeshTri.nums);
    case 23: return offset(CDC.mem_task);
    case 24: return DCF_ALIAS;
  }
  return -1;
}
""",), "RasterAbi", {})

    emit("HcrtRasterCheck", (
        (BOOT / "Raster3DCheck.HC").read_bytes(),
    ), "Raster3DCheck,RasterTransform", {
        "DCFill": "HcrtCompiledGraphics.DCFill:(JJ)V",
        "GrLine3": "HcrtRaster3D.GrLine3:(JJJJJJJJJ)J",
        "GrLineFat3": "HcrtRaster3D.GrLineFat3:(JJJJJJJJJ)J",
        "DCSymmetrySet": "HcrtGameStorage.DCSymmetrySet:(JJJJJ)J",
    })

    emit("HcrtRasterDepth", (
        body("GrDC.HC", b"public I32 *DCDepthBufRst(", b"public CDC *DCCopy("),
    ), "DCDepthBufRst,DCDepthBufAlloc", {
        "MemSetU32": f"{HOST}.memSetU32:(JJJ)J",
        "MAlloc": "aiwnios/runtime/DataHeap.malloc:(JJ)J",
        "Free": f"{HOST}.free:(J)V",
    })

    emit("HcrtRasterClip", (
        body("GrPrimatives.HC", b"public Bool GrClamp(", b"Bool DCClipLine("),
    ), "GrClamp", {})
    emit("HcrtRasterDCClip", (
        body("GrPrimatives.HC", b"Bool DCClipLine(", b"public Bool GrPlot("),
    ), "DCClipLine", {
        "GrClamp": "HcrtRasterClip.GrClamp:(JJJJJJJ)J@1e",
        "ClipLine": "HcrtGameStorage.ClipLine:(JJJJJJJJ)J@f",
    })

    def managed_transform(source):
        # The compiler must not pass a private AIR frame through an opaque
        # target. The target's exact managed coordinate ABI borrows Java-
        # owned guest cells for this synchronous call instead.
        return re.sub(rb"\(\*dc->transform\)\(dc,",
                      b"JvmBorrowTransform(dc->transform,dc,", source)

    emit("HcrtRaster3D", (
        b"extern U0 JvmBorrowTransform(I64 target,CDC *dc,I64 *x,I64 *y,I64 *z);",
        body("GrMath.HC", b"public Bool Line(", b"#help_index"),
        body("GrPrimatives.HC", b"public Bool GrPlot(", b"\n/*\n//This is an easier"),
        managed_transform(body("GrPrimatives.HC", b"I64 GrFillSemiCircle(", b"Bool GrLinePlot(CDC")),
        managed_transform(body("GrPrimatives.HC", b"I64 GrLineFat3(", b"#help_index")),
        managed_transform(body("GrPrimatives.HC", b"public I64 GrBlot3(", b"#help_index")),
        body("GrBitMap.HC", b"public I64 GrPeek0(", b"#help_index"),
        body("GrBitMap.HC", b"public I64 GrBlot(", b"U8 *GrBitMap4ToBitMap8("),
        body("GrBitMap.HC", b"public I64 GrHLine("),
    ), ("Line,GrPlot,GrPlot1,GrPeek,GrFillSemiCircle,GrFillCircle,"
        "GrPlot3B,GrPlot3,GrLinePlot0,GrLineFat3,GrLine3,GrBlot3,GrPeek0,GrBlot,"
        "GrHLine,GrVLine"), {
        "AbsI64": "HcrtGameMath.AbsI64:(J)J",
        "SqrI64": "HcrtCompiledGraphics.SqrI64:(J)J",
        "DistSqrI64": "HcrtGameMath.DistSqrI64:(JJJJ)J",
        "DCReflect": "HcrtGameStorage.DCReflect:(JJJJ)V@e",
        "DCClipLine": "HcrtRasterDCClip.DCClipLine:(JJJJJJJ)J@1e",
        "SwapU16": "HcrtGameStorage.SwapU16:(JJ)V@3",
        "SwapI64": "HcrtGameStorage.SwapI64:(JJ)V@3",
        "RandU16": "HcrtGamePrimitives.RandU16:()J",
        "GrPlot0": "HcrtCompiledGraphics.GrPlot0:(JJJ)J",
        "GrRect": "HcrtCompiledGraphics.GrRect:(JJJJJ)J",
        "IsPixCovered0": "HcrtCompiledGraphics.IsPixCovered0:(JJJ)J",
        "JvmBorrowTransform": f"{BRIDGE}.borrowTransform:(JJJJJ)V@1c",
    }, "--managed-indirect", "Line",
       "--code-address", f"GrLinePlot0={HOST}.thinPlotHandle:()J",
       "--code-address", f"GrPlot3={HOST}.plot3Handle:()J",
       "--data-import", f"sys_winmgr_task={HOST}.manager:()J",
       "--data-import", "text=aiwnios/runtime/HcrtTaskRuntime.text:()J")
