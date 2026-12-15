"""Lower real C vector loads/bitops/stores through AIR, not native LLVM code."""
import ctypes
import os
from pathlib import Path
import shutil
import subprocess as sp
import tempfile
import unittest

from llvm2air import Lower, module

SOURCE = """
typedef unsigned char vec __attribute__((vector_size(16), aligned(1)));
void vector_xor(vec *dst, const vec *left, const vec *right) {
    *dst = *left ^ *right;
}
void vector_and(vec *dst, const vec *left, const vec *right) {
    *dst = *left & *right;
}
void vector_or(vec *dst, const vec *left, const vec *right) {
    *dst = *left | *right;
}
"""

class VectorTests(unittest.TestCase):
    def test_native_c_vector(self):
        airc = os.environ.get("AIRC") or shutil.which("airc")
        clang = shutil.which(os.environ.get("CLANG", "clang"))
        if not airc or not clang:
            self.skipTest("requires clang and AIRC")
        with tempfile.TemporaryDirectory() as d:
            root=Path(d)
            src,ir,asm,lib=(root/name for name in ("vec.c","vec.ll","vec.S","vec.so"))
            src.write_text(SOURCE)
            sp.run([clang,"-O1","-S","-emit-llvm",src,"-o",ir],check=True)
            m=module(ir,os.environ.get("LLVM_SNAPSHOT"))
            for fn in m.functions:
                if fn.is_declaration: continue
                air,_=Lower(m,fn).finish()
                self.assertEqual(air.count("v128_bin_mem"),1)
                self.assertNotIn(" = call ",air)
            rejected=root/"volatile.ll"
            rejected.write_text(ir.read_text().replace("load <", "load volatile <"))
            bad=module(rejected,os.environ.get("LLVM_SNAPSHOT"))
            with self.assertRaises(NotImplementedError):
                Lower(bad,next(f for f in bad.functions if not f.is_declaration)).finish()
            sp.run(["python3",Path(__file__).with_name("llvm2air.py"),ir,asm,"--airc",airc],
                   check=True,capture_output=True,text=True)
            sp.run(["cc","-shared",asm,"-o",lib],check=True)
            so=ctypes.CDLL(str(lib))
            for name,op in (("and",int.__and__),("or",int.__or__),("xor",int.__xor__)):
                run=getattr(so,"vector_"+name)
                run.argtypes=[ctypes.c_void_p]*3
                run.restype=None
                for d in range(0,40,3):
                    for left in range(0,40,3):
                        src=bytes((17*i+d+7*left)&255 for i in range(64))
                        expect=bytearray(src)
                        expect[d:d+16]=bytes(op(a,b) for a,b in zip(src[left:left+16],src[21:37]))
                        buf=(ctypes.c_ubyte*64).from_buffer_copy(src)
                        p=ctypes.addressof(buf)
                        run(p+d,p+left,p+21)
                        self.assertEqual(bytes(buf),expect)

if __name__=="__main__":
    unittest.main()
