"""Generate checked desktop drawing exports directly from the HCRT sources."""
import re
import subprocess
import sys
from . import ROOT
from .taskinit import body

HOST = "aiwnios/runtime/HcrtGraphics"
BRIDGE = "aiwnios/runtime/HcrtRaster"


def prepare(binary, root, out, env):
    globals_ = (ROOT / "Src/GrGlbls.HC").read_bytes().replace(b"} gr;", b"};\nextern CGrGlbls gr;")
    transform = body("GrPrimatives.HC", b"public Bool GrEllipse3(", b"public Bool GrRegPoly3(")
    transform += body("GrComposites.HC", b"public Bool GrArrow3(", b"#help_index")
    transform += body("GrMath.HC", b"public Bool DCSymmetry3Set(", b"public U0 DCReflect(")
    transform += body("GrPrimatives.HC", b"public Bool Gr2Bezier3(", b"public I64 GrFillTri0(")
    transform += body("GrPrimatives.HC", b"public Bool Gr2Bezier(", b"I64 GrLineFat3(")
    transform = re.sub(rb"\(\*dc->transform\)\(dc,", b"JvmBorrowTransform(dc->transform,dc,", transform)
    polar = out / "HcrtPolar.HC"
    polar.write_bytes(body("KMath.HC", b"public U0 R2P(", b"F64 Abs("))
    subprocess.run([sys.executable, ROOT / "ports/jvm/tools/holyc-to-jvm.py", "--module", "--unsafe",
                    "--import", f"Arg={BRIDGE}.argument:(DD)D", "--import", "Cos=java/lang/Math.cos:(D)D",
                    "--import", "Sin=java/lang/Math.sin:(D)D", binary, root, polar, "R2P,P2R",
                    out / "HcrtPolar.class"], timeout=60, check=True, env=env)
    # Rotated sprites temporarily install a matrix in the CDC. Never leak
    # an AIR private frame through that field or through a lighting callback:
    # use a scoped, shared drawing buffer for each original local matrix.
    rotated = body("GrSpritePlot.HC", b"public U0 Sprite3Mat4x4B(", b"public U0 SpriteExtents(")
    assert rotated.count(b"I64 r[16]") == 4 and rotated.count(b"new_m[16]") == 1
    rotated = rotated.replace(b"I64 r[16]", b"I64 *r=JvmDrawAlloc(128)").replace(
        b"new_m[16]", b"*new_m=JvmDrawAlloc(128)")
    source = out / "HcrtDrawing.HC"
    source.write_bytes(b"\n".join((
        globals_, b"extern I64 *JvmDrawAlloc(I64);", rotated,
        b"extern CTask *sys_winmgr_task; extern CTextGlbls text;",
        b"extern U0 JvmBorrowTransform(I64 target,CDC *dc,I64 *x,I64 *y,I64 *z);",
        body("GrMath.HC", b"public Bool Ellipse(", b"public Bool RegPoly("),
        body("GrPrimatives.HC", b"public Bool GrLine(", b"public Bool GrCircle("),
        body("GrComposites.HC", b"public U0 GrBorder(", b"public Bool GrArrow3("),
        body("GrPrimatives.HC", b"public Bool GrEllipse(", b"public Bool GrRegPoly("),
        body("GrMath.HC", b"public Bool Bezier2(", b"public Bool ClipLine("),
        transform,
        body("GrBitMap.HC", b"I64 GrRayLenMinus(", b"public I64 GrHLine("),
        body("GrPrimatives.HC", b"class CFFRay", b"I64 GrFillSemiCircle("),
    )))
    # Callback addresses live in HcrtGraphics, not in this generated class.
    callbacks = {"GrLinePlot0": "thinPlotHandle", "GrLinePlot": "circlePlotHandle", "GrPlot3": "plot3Handle"}
    code = source.read_bytes()
    for name in callbacks:
        code = b"extern I64 Jvm" + name.encode() + b"();\n" + code.replace(
            b"&" + name.encode(), b"Jvm" + name.encode() + b"()")
    # Restrict the original flood stack to its actual allocation. Free
    # through the call scope even when an imported guest routine throws.
    assert code.count(b"f[1].x=") == 2
    code = code.replace(b"f[1].x=", b"if(f-f_dc>=0x7FFFF) JvmFloodOverflow(); f[1].x=")
    code = code.replace(b"MAlloc(sizeof(CFFRay)", b"JvmDrawAlloc(sizeof(CFFRay)")
    code = code.replace(b"MAlloc(sizeof(CD3I32)", b"JvmDrawAlloc(sizeof(CD3I32)")
    source.write_bytes(b"extern U0 JvmFloodOverflow();\n"+code)
    imports = {
        **{"Jvm" + name: f"{HOST}.{handle}:()J" for name, handle in callbacks.items()},
        "JvmDrawAlloc": "aiwnios/runtime/HcrtSprite.drawAlloc:(J)J",
        "MemCpy": "aiwnios/runtime/HcrtSprite.copy:(JJJ)J",
        "Mat4x4IdentEqu": "HcrtMatrixProduct.Mat4x4IdentEqu:(J)J",
        "Mat4x4MulMat4x4Equ": "HcrtMatrixProduct.Mat4x4MulMat4x4Equ:(JJJ)J",
        "Mat4x4TranslationAdd": "HcrtMatrixRotation.Mat4x4TranslationAdd:(JJJJ)J",
        **{"Mat4x4Rot" + axis: f"HcrtMatrixRotation.Mat4x4Rot{axis}:(JD)J" for axis in "XYZ"},
        "Sprite3": "HcrtSpriteRaster.Sprite3:(JJJJJJ)V",
        "DCReflect": "HcrtGameStorage.DCReflect:(JJJJ)V@e",
        "R2P": "HcrtPolar.R2P:(JJDD)V@3",
        "Cos": "java/lang/Math.cos:(D)D",
        "Sin": "java/lang/Math.sin:(D)D",
        "Ceil": "java/lang/Math.ceil:(D)D",
        "Abs": "HcrtGamePrimitives.Abs:(D)D",
        "Circle": "HcrtGamePrimitives.Circle:(JJJJJJJDD)J",
        "Line": "HcrtRaster3D.Line:(JJJJJJJJJJ)J",
        "D3I32Dist": "HcrtVectorMath.D3I32Dist:(JJ)D",
        "AbsI64": "HcrtGameMath.AbsI64:(J)J",
        "GrPeek": "HcrtRaster3D.GrPeek:(JJJ)J",
        "GrLine3": "HcrtRaster3D.GrLine3:(JJJJJJJJJ)J",
        "DCClipLine": "HcrtRasterDCClip.DCClipLine:(JJJJJJJ)J@1e",
        "JvmBorrowTransform": f"{BRIDGE}.borrowTransform:(JJJJJ)V@1c",
        "IsPixCovered0": "HcrtCompiledGraphics.IsPixCovered0:(JJJ)J",
        "DistSqrI64": "HcrtGameMath.DistSqrI64:(JJJJ)J",
        "RandU16": "HcrtGamePrimitives.RandU16:()J",
        "JvmFloodOverflow": f"{BRIDGE}.floodOverflow:()V",
        "Free": "aiwnios/runtime/HcrtSprite.drawFree:(J)V",
    }
    opts = [word for name, binding in imports.items() for word in ("--import", f"{name}={binding}")]
    methods = ("Bezier2,Bezier3,BSpline2,BSpline3,Gr2BSpline3,Gr3BSpline3,Gr2Bezier3,Gr3Bezier3,"
               "Gr2Bezier,Gr3Bezier,Gr2BSpline,Gr3BSpline,"
               "DCSymmetry3Set,Sprite3Mat4x4B,Sprite3XB,Sprite3YB,Sprite3ZB,GrArrow3,GrLine,GrBorder,Ellipse,GrEllipse,GrEllipse3,GrCircle3,"
               "GrRayLenMinus,GrRayLen,GrFloodFillRay,GrFloodFill")
    subprocess.run([sys.executable, ROOT / "ports/jvm/tools/holyc-to-jvm.py", "--module", "--unsafe",
                    "--managed-indirect", "Ellipse,Bezier2,Bezier3",
                    "--data-import", f"gr={HOST}.graphics:()J",
                    "--data-import", f"sys_winmgr_task={HOST}.manager:()J",
                    "--data-import", "text=aiwnios/runtime/HcrtTaskRuntime.text:()J",
                    *opts, binary, root, source, methods, out / "HcrtDrawing.class"],
                   timeout=60, check=True, env=env)


    # Keep the original result handling, strings and decision loops. Only the
    # actual modal presentation and terminal write cross the host boundary.
    modal = body("DocPopUp.HC", b"public Bool PopUpOk(", b"U8 *PopUpGetStr2(").replace(b"$WW,0$", b"")
    keys = body("StrB.HC", b"Bool YorN(", b"U0 Help(")
    keys = re.sub(rb'(?m)^([ \t]*)("[^"]*");', rb'\1JvmPromptWrite(\2);', keys)
    source = out / "HcrtGameModal.HC"
    source.write_bytes(b"extern U0 JvmPromptWrite(U8*);\n" + keys + modal)
    services = {
        "JvmPromptWrite": f"{HOST}.promptWrite:(J)V",
        "GetChar": "HcrtGameInput.GetChar:(JJJ)J",
        "ToUpper": f"{HOST}.promptUpper:(J)J",
        "PopUp1": f"{HOST}.popupOne:(JJJJ)J",
        "PopUp2": f"{HOST}.popupTwo:(JJJJJJ)J",
    }
    opts = [word for name, binding in services.items() for word in ("--import", f"{name}={binding}")]
    subprocess.run([sys.executable, ROOT / "ports/jvm/tools/holyc-to-jvm.py", "--module", "--unsafe", *opts,
                    binary, root, source, "PopUpOk,PopUpCancelOk,PopUpNoYes,PressAKey,YorN,AreYouSure",
                    out / "HcrtGameModal.class"], timeout=60, check=True, env=env)

    # Keep the original scheduler waits. The host can close the desktop,
    # even with no key in the queue, while the guest is yielded.
    messages = body("Message.HC", b"I64 FlushMsgs(", b"I64 ScanChar(")
    messages = messages.replace(b"    Yield;", b"    JvmCheckDesktop; Yield;")
    source = out / "HcrtGameMessages.HC"
    source.write_bytes(b"extern U0 JvmCheckDesktop();\n" + messages)
    subprocess.run([sys.executable, ROOT / "ports/jvm/tools/holyc-to-jvm.py", "--module", "--unsafe",
                    "--import", "ScanMsg=HcrtCompiledGraphics.ScanMsg:(JJJJ)J@3",
                    "--import", "Yield=aiwnios/runtime/GuestScheduler.yieldTask:()V",
                    "--import", f"JvmCheckDesktop={HOST}.desktopPoll:()V", binary, root, source,
                    "FlushMsgs,GetMsg", out / "HcrtGameMessages.class"],
                   timeout=60, check=True, env=env)
    # Mark pointer parameters borrowed at the module boundary. Private
    # locals cannot escape to a stored callback or a different task.
    source = out / "HcrtKeyScan.HC"
    source.write_bytes(body("Message.HC", b"I64 ScanChar(", b"Bool ScanKey("))
    subprocess.run([sys.executable, ROOT / "ports/jvm/tools/holyc-to-jvm.py", "--module", "--unsafe",
                    "--import", "ScanMsg=HcrtCompiledGraphics.ScanMsg:(JJJJ)J@3",
                    "--import", "GetMsg=HcrtGameMessages.GetMsg:(JJJJ)J@3",
                    binary, root, source, "ScanChar", out / "HcrtKeyScan.class"],
                   timeout=60, check=True, env=env)
