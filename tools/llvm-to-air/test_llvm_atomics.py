"""Compile a C compare-exchange through LLVM IR and execute AIR machine code."""
import ctypes
import os
from pathlib import Path
import shutil
import subprocess as sp
import tempfile
from concurrent.futures import ThreadPoolExecutor
import unittest

from llvm2air import Lower, module

SOURCE = r"""
#define FN(N, T)                                                          \
int cmp##N(T *p, T *expected, T desired) {                                 \
    return __atomic_compare_exchange_n(p, expected, desired, 0,           \
                                       __ATOMIC_SEQ_CST, __ATOMIC_ACQUIRE);\
}
FN(8, unsigned char)
FN(16, unsigned short)
FN(32, unsigned int)
FN(64, unsigned long long)
unsigned long long increment(unsigned long long *p) {
    unsigned long long expected = 0;
    for (;;) {
        if (__atomic_compare_exchange_n(p, &expected, expected+1, 1,
                                        __ATOMIC_RELAXED, __ATOMIC_RELAXED))
            return expected;
    }
}
"""

class AtomicTests(unittest.TestCase):
    def test_native_c_compare_exchange(self):
        airc = os.environ.get("AIRC") or shutil.which("airc")
        clang = shutil.which(os.environ.get("CLANG", "clang"))
        if not airc or not clang:
            self.skipTest("requires clang and AIRC")
        with tempfile.TemporaryDirectory() as d:
            root=Path(d)
            src,ir,asm,lib=(root/name for name in ("cas.c","cas.ll","cas.S","cas.so"))
            src.write_text(SOURCE)
            sp.run([clang,"-O1","-S","-emit-llvm",src,"-o",ir],check=True)
            with ir.open("a") as out:
                out.write("""
define i64 @crossblock(ptr %p, i8 %expected, i8 %desired) {
entry:
  %pair = cmpxchg ptr %p, i8 %expected, i8 %desired acq_rel acquire, align 1
  br label %result
result:
  %old = extractvalue { i8, i1 } %pair, 0
  %ok = extractvalue { i8, i1 } %pair, 1
  %bits = zext i8 %old to i64
  %result_with_status = select i1 %ok, i64 256, i64 0
  %joined = or i64 %bits, %result_with_status
  ret i64 %joined
}
""")
            m=module(ir,os.environ.get("LLVM_SNAPSHOT"))
            for fn in m.functions:
                if fn.is_declaration: continue
                air,_=Lower(m,fn).finish()
                self.assertEqual(air.count("atomic_cas"),1)
                self.assertNotIn(" = call ",air)
            sp.run(["python3",Path(__file__).with_name("llvm2air.py"),ir,asm,"--airc",airc],
                   check=True,capture_output=True,text=True)
            sp.run(["cc","-shared",asm,"-o",lib],check=True)
            so=ctypes.CDLL(str(lib))
            for n,T in [(8,ctypes.c_uint8),(16,ctypes.c_uint16),
                        (32,ctypes.c_uint32),(64,ctypes.c_uint64)]:
                run=getattr(so,f"cmp{n}")
                run.argtypes=[ctypes.POINTER(T),ctypes.POINTER(T),T]
                run.restype=ctypes.c_int
                val,expected=T((1<<n)-2),T(1)
                self.assertEqual(run(ctypes.byref(val),ctypes.byref(expected),7),0)
                self.assertEqual(expected.value,(1<<n)-2)
                self.assertEqual(val.value,(1<<n)-2)
                self.assertEqual(run(ctypes.byref(val),ctypes.byref(expected),7),1)
                self.assertEqual(val.value,7)
            x=ctypes.c_uint64()
            so.increment.argtypes=[ctypes.POINTER(ctypes.c_uint64)]
            so.increment.restype=ctypes.c_uint64
            def increments(_):
                return [so.increment(ctypes.byref(x)) for _ in range(2500)]
            with ThreadPoolExecutor(max_workers=4) as pool:
                got=sorted(v for batch in pool.map(increments,range(4)) for v in batch)
            self.assertEqual(got,list(range(10000)))
            self.assertEqual(x.value,10000)
            so.crossblock.argtypes=[ctypes.POINTER(ctypes.c_uint8),ctypes.c_uint8,ctypes.c_uint8]
            so.crossblock.restype=ctypes.c_uint64
            byte=ctypes.c_uint8(255)
            self.assertEqual(so.crossblock(ctypes.byref(byte),1,7),255)
            self.assertEqual(so.crossblock(ctypes.byref(byte),255,7),511)
            self.assertEqual(byte.value,7)

if __name__=="__main__":
    unittest.main()
