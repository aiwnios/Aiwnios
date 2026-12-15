"""Emit original HolyC sprite bodies and layout for the checked JVM subset."""
import re
import struct
import subprocess
import sys

from taskinit_full import ROOT, body

HOST = "aiwnios/runtime/HcrtGraphics"
BRIDGE = "aiwnios/runtime/HcrtSprite"

# These are original cases with their complete renderer dependencies present.
# The same generated table is checked against every element before rendering.
SUPPORTED = ("COLOR", "DITHER_COLOR", "THICK", "TRANSFORM_ON", "TRANSFORM_OFF",
             "SHIFT", "PT", "LINE", "POLYLINE", "BITMAP", "RECT", "MESH", "SHIFTABLE_MESH")


TRANSFORM = ("COLOR", "DITHER_COLOR", "THICK", "TRANSFORM_ON", "TRANSFORM_OFF",
             "SHIFT", "PT", "LINE", "POLYLINE", "MESH", "SHIFTABLE_MESH")


def stock_bitmaps():
    # The fixture reads the unmodified game's native DolDoc binary payloads.
    source = (ROOT / "Demo/Games/Talons.HC").read_bytes()
    data = source.split(b"\0", 1)[1]
    fixtures = {}
    while data:
        number, _, count, _ = struct.unpack_from("<IIII", data)
        if count > len(data)-16:
            raise ValueError("Malformed stock Talons attachment")
        if number in (7,8):
            fixtures[f"talons-bitmap-{number}.bin"] = data[16:16+count]
        data = data[16+count:]
    if len(fixtures) != 2:
        raise ValueError("Talons bitmap fixtures changed")
    return fixtures


def prepare(binary, root, out, env):
    for name,payload in stock_bitmaps().items():
        (out / name).write_bytes(payload)
    gfx = (ROOT / "Src/GrGlbls.HC").read_bytes().replace(b"} gr;", b"};\nextern CGrGlbls gr;")

    def emit(owner, source, methods, imports):
        code = out / (owner + ".HC")
        code.write_bytes(gfx + b"\n#define GR_SCALE (1<<32)\n"
                         + body("Gr.HH", b"public class CSprite\n") + b"\n" + source)
        args = [word for name, binding in imports.items() for word in ("--import", f"{name}={binding}")]
        subprocess.run([sys.executable, ROOT / "tools/holyc-to-jvm.py", "--module", "--unsafe",
                        "--data-import", f"gr={HOST}.graphics:()J", *args,
                        binary, root, code, methods, out / (owner + ".class")],
                       timeout=60, check=True, env=env)

    sizes = body("SpriteNew.HC", b"I64 sprite_elem_base_sizes[", b"I64 SpriteElemQuedBaseSize(")
    rows = re.findall(rb"sizeof\((\w+)\),\s*//(SPT_\w+)", sizes)
    if len(rows) != 30:
        raise ValueError("Unexpected native sprite ABI table")
    cases = b"\n".join(b"case "+op+b": return sizeof("+kind+b");" for kind,op in rows)
    enabled = b"\n".join(b"case SPT_"+op.encode()+b": return 1;" for op in SUPPORTED if op not in ("BITMAP","POLYLINE","MESH","SHIFTABLE_MESH"))
    transform = b"\n".join(b"case SPT_"+op.encode()+b": return 1;" for op in TRANSFORM)
    emit("HcrtSpriteLayout", b"""
I64 SpriteElementBase(I64 type) {
  switch(type) {
""" + cases + b"""
  }
  return 0;
}
I64 SpriteMode(I64 type) {
  switch(type) {
    case SPT_BITMAP: return 2;
    case SPT_POLYLINE: return 3;
    case SPT_MESH: return 4;
    case SPT_SHIFTABLE_MESH: return 5;
""" + enabled + b"""
  }
  return 0;
}
I64 SpriteTransformable(I64 type) {
  switch(type) {
""" + transform + b"""
  }
  return 0;
}
I64 SpriteAbi(I64 field) {
  switch(field) {
    case 0: return SPG_TYPE_MASK;
    case 1: return offset(CSpritePtWH.width);
    case 2: return offset(CSpritePtWH.height);
    case 3: return offset(CSpriteNumU8s.num);
    case 4: return sizeof(CD2I32);
    case 5: return offset(CSprite.start);
    case 6: return sizeof(CGrSym);
    case 7: return offset(CSpriteMeshU8s.vertex_cnt);
    case 8: return offset(CSpriteMeshU8s.tri_cnt);
    case 9: return offset(CSpritePtMeshU8s.vertex_cnt);
    case 10: return offset(CSpritePtMeshU8s.tri_cnt);
  }
  return -1;
}
""", "SpriteElementBase,SpriteMode,SpriteTransformable,SpriteAbi", {})

    plot = body("GrSpritePlot.HC", b"public U0 Sprite3(", b"public U0 Sprite3Mat4x4B(")
    first, rest = plot.split(b"    switch (tmpg->type&SPG_TYPE_MASK) {\n", 1)
    handlers, last = rest.split(b"    }\n    if (just_one_elem) break;", 1)
    entries = re.split(rb"(?=      case SPT_\w+:|      start:)", handlers)
    cases = []
    for entry in entries:
        name = re.match(rb"      case SPT_(\w+):", entry)
        if name and name[1].decode() in SUPPORTED:
            cases.append(entry)
    if len(cases) != len(SUPPORTED):
        raise ValueError("Original HolyC sprite renderer layout changed")
    plot = first + b"    switch (tmpg->type&SPG_TYPE_MASK) {\n" + b"".join(cases) + b"    }\n    if (just_one_elem) break;" + last
    # Only these two Sprite3 handlers own mutable point copies. Do not
    # route caller-owned geometry to the in-place Gr3Mesh specialization.
    for field in (b"mu", b"pmu"):
        count = b"tmpg->" + field + b".vertex_cnt"
        if (plot.count(b"p2=p=MAlloc(" + count + b"*sizeof(CD3I32));") != 1 or
                plot.count(b"Gr3Mesh(dc," + count + b",p,") != 1):
            raise ValueError("Sprite3 mesh copy changed")
    if plot.count(b"Gr3Mesh(") != 2 or plot.count(b"Free(p);") != 2:
        raise ValueError("Unexpected Sprite3 mesh call")
    plot = (b"extern U8 *JvmDrawAlloc(I64 size); extern U0 JvmDrawFree(U8 *p);\n"
            + plot.replace(b"p2=p=MAlloc(", b"p2=p=JvmDrawAlloc(")
                  .replace(b"Free(p);", b"JvmDrawFree(p);"))
    emit("HcrtSpriteRaster", body("GrMath.HC",b"public U0 DCThickScale(",b"public I64 *Mat4x4TranslationEqu(")
         + b"\n" + plot, "DCThickScale,Sprite3,Sprite3B", {
            "MemCpy": f"{BRIDGE}.copy:(JJJ)J@3",
            "CAlloc": "aiwnios/runtime/DataHeap.calloc:(JJ)J",
            "JvmDrawAlloc": f"{BRIDGE}.drawAlloc:(J)J",
            "JvmDrawFree": f"{BRIDGE}.drawFree:(J)V",
            "Free": f"{HOST}.free:(J)V",
            "GrPlot3": "HcrtRaster3D.GrPlot3:(JJJJ)J",
            "GrLine3": "HcrtRaster3D.GrLine3:(JJJJJJJJJ)J",
            "GrBlot3": "HcrtRaster3D.GrBlot3:(JJJJJ)J",
            "GrRect3": "HcrtRasterRectangle.GrRect3:(JJJJJJ)J",
            "Gr3Mesh": "HcrtRasterMesh.JvmSpriteMesh:(JJJJJ)J",
            "SpriteElemSize": f"{BRIDGE}.elementSize:(J)J",
         })

    queue = body("SpriteEd.HC", b"CSprite *Sprite2SpriteQue(", b"U0 SpriteEdUpdate(")
    queue = queue.replace(b"sprite_elem_base_sizes[SPT_END]", b"sizeof(CSpriteBase)")
    # Sprite2SpriteQue only builds temporary nodes for SpriteTransform. Its
    # reverse conversion and SpriteInterpolate allocate serialized results.
    nodes, result = queue.split(b"U8 *SpriteQue2Sprite(", 1)
    if nodes.count(b"CAlloc(") != 1 or nodes.count(b"MAlloc(") != 1:
        raise ValueError("Sprite queue allocation sites changed")
    nodes = nodes.replace(b"CAlloc(", b"JvmQueueNode(").replace(b"MAlloc(", b"JvmQueueNode(")
    queue = b"extern U8 *JvmQueueNode(I64 bytes);\n" + nodes + b"U8 *SpriteQue2Sprite(" + result
    transform_que = body("SpriteEd.HC", b"U0 SpriteTransformQue(", b"I64 SpriteQueSelCnt(")
    first, rest = transform_que.split(b"      switch (tmpg->type&SPG_TYPE_MASK) {\n", 1)
    handlers, last = rest.rsplit(b"      }\n", 1)
    # Keep the original transform for every covered element, including
    # its intentional LINE-to-PT fallthrough. The guard checks this set.
    selected = []
    for entry in re.split(rb"(?=\tcase SPT_\w+:)",handlers):
        name = re.match(rb"\tcase SPT_(\w+):",entry)
        if name and name[1].decode() in TRANSFORM:
            selected.append(entry)
    transform_que = first + b"      switch (tmpg->type&SPG_TYPE_MASK) {\n" + b"".join(selected) + b"      }\n" + last
    sprite_size = body("SpriteNew.HC", b"public I64 SpriteSize(", b"I64 SpriteTypeMask(")
    sprite_size = sprite_size.replace(b"sprite_elem_base_sizes[SPT_END]", b"sizeof(CSpriteBase)")
    edits = b"\n".join((
        sprite_size,
        (ROOT / "Src/CQue.HC").read_bytes(),
        body("KMisc.HC", b"Bool LBEqu(", b"U16 EndianU16("),
        queue,
        transform_que,
        body("SpriteEd.HC", b"I64 SpriteQueSelAll(", b"Bool SpriteEdText("),
        body("KDataTypes.HC", b"U0 QueDel(", b"CQue *QueCopy("),
        body("SpriteEd.HC", b"public U8 *SpriteTransform("),
        body("GrSpritePlot.HC", b"public U8 *SpriteInterpolate("),
    ))
    for old in (b"Free(tmpq);", b"Free(head);"):
        if edits.count(old) != 1:
            raise ValueError("Sprite queue cleanup sites changed")
        edits = edits.replace(old, b"JvmQueue" + old)
    edits = b"extern U0 JvmQueueFree(U8 *node);\n" + edits
    # Only result storage can be local to a caller with a non-escape proof.
    for site, count in ((b"res=dst=MAlloc(size);", 1), (b"res=MAlloc(i);", 2)):
        if edits.count(site) != count:
            raise ValueError("Sprite result allocation sites changed")
        edits = edits.replace(site, site.replace(b"MAlloc(", b"JvmResult("))
    edits = b"extern U8 *JvmResult(I64 bytes);\n" + edits
    emit("HcrtSpriteEdit", edits,
         "SpriteSize,Sprite2SpriteQue,SpriteQue2Sprite,SpriteTransformQue,SpriteQueSelAll,QueDel,SpriteTransform,SpriteInterpolate,QueInit,QueIns,QueRem,LBEqu", {
            "MemCpy": f"{BRIDGE}.copy:(JJJ)J",
            "JvmQueueNode": f"{BRIDGE}.queueNode:(J)J",
            "JvmResult": f"{BRIDGE}.result:(J)J",
            "JvmQueueFree": f"{BRIDGE}.freeQueueNode:(J)V",
            "Mat4x4MulXYZ": "HcrtMatrixProduct.Mat4x4MulXYZ:(JJJJ)V@e",
            "Mat4x4NormSqr65536": "HcrtMatrixProduct.Mat4x4NormSqr65536:(J)J",
            "SpriteElemSize": f"{BRIDGE}.elementSize:(J)J",
            "throw": f"{BRIDGE}.fail:(JJ)V",
         })
