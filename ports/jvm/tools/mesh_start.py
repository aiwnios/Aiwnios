"""Emit original HolyC triangle, convex polygon and indexed mesh raster."""
import re
import subprocess
import sys

from . import BOOT, ROOT
from .taskinit import body

HOST = "aiwnios/runtime/HcrtGraphics"


def prepare(binary, root, out, env):
    gfx = (ROOT / "Src/GrGlbls.HC").read_bytes().replace(b"} gr;", b"};\nextern CGrGlbls gr;")

    def emit(owner, source, methods, imports, *opts):
        code = out / (owner + ".HC")
        code.write_bytes(gfx + b"\n" + source)
        args = [word for name,binding in imports.items() for word in ("--import", f"{name}={binding}")]
        subprocess.run([sys.executable, ROOT / "ports/jvm/tools/holyc-to-jvm.py", "--module", "--unsafe",
                        "--data-import", f"gr={HOST}.graphics:()J", *args, *opts,
                        binary, root, code, methods, out / (owner + ".class")],
                       timeout=60, check=True, env=env)

    emit("HcrtRasterTriangle", body("GrPrimatives.HC", b"public I64 GrFillTri0("), "GrFillTri0", {
        "AbsI64": "HcrtGameMath.AbsI64:(J)J",
        "SwapI64": "HcrtGameStorage.SwapI64:(JJ)V@3",
        "GrHLine": "HcrtRaster3D.GrHLine:(JJJJJJ)J",
        "GrVLine": "HcrtRaster3D.GrVLine:(JJJJJJ)J",
    })
    mesh = body("GrComposites.HC", b"public I64 Gr3Mesh(", b"#help_index")
    # Only Sprite3 passes a freshly allocated vertex copy. Read each point
    # before overwriting it, retain the shared lifetime for managed lighting,
    # and leave the separate reflected buffer untouched. Public Gr3Mesh must
    # still preserve its caller's input.
    owned = mesh
    for old, new in (
        (b"public I64 Gr3Mesh(", b"I64 JvmSpriteMesh("),
        (b"dst=pt=MAlloc(sizeof(CD3I32)*vertex_cnt);", b"dst=pt=p;"),
        (b"Free(pt);", b""),
        (b"dst=pt_sym=MAlloc(", b"dst=pt_sym=JvmDrawAlloc("),
        (b"Free(pt_sym);", b"JvmDrawFree(pt_sym);"),
    ):
        if owned.count(old) != 1:
            raise ValueError("Gr3Mesh scratch ownership changed")
        owned = owned.replace(old, new)
    program = (
        b"extern U8 *JvmDrawAlloc(I64 size); extern U0 JvmDrawFree(U8 *p);\n"
        + body("GrComposites.HC", b"public I64 GrFillPoly3(", b"public I64 GrRectB(")
        + mesh + owned
    )
    program = (b"extern U0 JvmBorrowTransform(I64 target,CDC *dc,I64 *x,I64 *y,I64 *z);\n"
               b"extern U0 JvmBorrowLighting(I64 target,CDC *dc,CD3I32 *a,CD3I32 *b,CD3I32 *c,CColorROPU32 color);\n"
               + re.sub(rb"\(\*dc->transform\)\(dc,", b"JvmBorrowTransform(dc->transform,dc,", program))
    program = re.sub(rb"\(\*dc->lighting\)\(dc,", b"JvmBorrowLighting(dc->lighting,dc,", program)
    emit("HcrtRasterMesh", program, "GrFillPoly3,Gr3Mesh,JvmSpriteMesh", {
        "JvmDrawAlloc": "aiwnios/runtime/HcrtSprite.drawAlloc:(J)J",
        "JvmDrawFree": "aiwnios/runtime/HcrtSprite.drawFree:(J)V",
        "DCReflect": "HcrtGameStorage.DCReflect:(JJJJ)V@e",
        "GrFillTri0": "HcrtRasterTriangle.GrFillTri0:(JJJJ)J@e",
        "MAlloc": "aiwnios/runtime/DataHeap.malloc:(JJ)J",
        "Free": f"{HOST}.free:(J)V",
        "JvmBorrowTransform": "aiwnios/runtime/HcrtRaster.borrowTransform:(JJJJJ)V@1c",
        "JvmBorrowLighting": "aiwnios/runtime/HcrtRaster.borrowLighting:(JJJJJJ)V@1c",
    })
    emit("HcrtRasterRectangle", body("GrComposites.HC", b"public I64 GrRect3(", b"public U0 GrBorder("),
        "GrRect3", {"GrFillPoly3": "HcrtRasterMesh.GrFillPoly3:(JJJ)J@4"})

    emit("HcrtMeshCheck", (BOOT / "MeshRasterCheck.HC").read_bytes(),
        "MeshRasterCheck", {
            "DCFill": "HcrtCompiledGraphics.DCFill:(JJ)V",
            "GrFillPoly3": "HcrtRasterMesh.GrFillPoly3:(JJJ)J@4",
            "GrRect3": "HcrtRasterRectangle.GrRect3:(JJJJJJ)J",
            "DCSymmetrySet": "HcrtGameStorage.DCSymmetrySet:(JJJJJ)J",
            "Gr3Mesh": "HcrtRasterMesh.Gr3Mesh:(JJJJJ)J@14",
        })
