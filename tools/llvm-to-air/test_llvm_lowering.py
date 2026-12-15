"""Integration tests for scalar intrinsics, relocations and SysV va_list."""
import ctypes
import os
from pathlib import Path
import random
import shutil
import subprocess
import sys
import tempfile
import unittest

IR = """
target datalayout = "e-m:e-p:64:64-i64:64-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%pair = type { i8, [2 x i32] }
@data = internal global [2 x %pair] [
  %pair { i8 1, [2 x i32] [i32 101, i32 102] },
  %pair { i8 2, [2 x i32] [i32 201, i32 202] }
]
define i32 @read_tail() {
  %v = load i32, ptr getelementptr ([2 x %pair], ptr @data, i64 0, i64 1, i32 1, i64 1)
  ret i32 %v
}
define i64 @tail_offset() {
  %v = sub i64 ptrtoint (ptr getelementptr ([2 x %pair], ptr @data, i64 0, i64 1, i32 1, i64 1) to i64), ptrtoint (ptr @data to i64)
  ret i64 %v
}
"""

VA = """
#include <stdarg.h>
long sum_args(int ni, int nf, ...) {
    va_list ap, saved;
    va_start(ap, nf);
    va_copy(saved, ap);
    long out = 0;
    for (int i = 0; i < ni; ++i) out += va_arg(ap, int);
    for (int i = 0; i < nf; ++i) out += (long)(4 * va_arg(ap, double));
    if (ni) out -= va_arg(saved, int);
    va_end(saved);
    va_end(ap);
    return out;
}
"""
CALLER = """
long sum_args(int, int, ...);
int main(void) {
    return sum_args(0, 0) != 0 ||
           sum_args(1, 1, 7, 0.25) != 1 ||
           sum_args(7, 10, 1,2,3,4,5,6,7,
                    0.25,0.5,0.75,1.,1.25,1.5,1.75,2.,2.25,2.5) != 82;
}
"""

JUMP = """
#include <setjmp.h>
extern void bounce(void *);
long bounce_test(long seed) {
    jmp_buf env;
    volatile long live = seed;
    int captured = setjmp(env);
    if (captured) return live + captured;
    live += 100;
    bounce(env);
    return -1;
}
"""
JUMP_CALLER = """
#include <setjmp.h>
void bounce(void *env) { longjmp(*(jmp_buf *)env, 7); }
long bounce_test(long);
int main(void) { return bounce_test(11) != 118 || bounce_test(-45) != 62; }
"""


class LoweringTests(unittest.TestCase):
    def setUp(self):
        self.airc = os.environ.get("AIRC") or shutil.which("airc")
        if not self.airc:
            self.skipTest("set AIRC to the AIR compiler executable")
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.d = Path(temp.name)

    def convert(self, ir):
        subprocess.run(
            [sys.executable, str(Path(__file__).with_name("llvm2air.py")),
             "--airc", self.airc, str(ir), str(self.d / "air.o")],
            check=True,
        )

    def test_constant_addresses_and_integer_minmax(self):
        ir = IR
        for op in ("smin", "smax", "umin", "umax"):
            for w in (8,16,32,64):
                t = f"i{w}"
                ir += f"""
declare {t} @llvm.{op}.{t}({t}, {t})
define {t} @{op}{w}({t} %a, {t} %b) {{
  %r = call {t} @llvm.{op}.{t}({t} %a, {t} %b)
  ret {t} %r
}}
"""
        p = self.d / "in.ll"
        p.write_text(ir)
        self.convert(p)
        lib = self.d / "air.so"
        subprocess.run(["cc", "-shared", str(self.d / "air.o"), "-o", str(lib)], check=True)
        so = ctypes.CDLL(str(lib))
        self.assertEqual(so.read_tail(),202)
        self.assertEqual(so.tail_offset(),20)
        rng = random.Random(199)
        for op in ("smin", "smax", "umin", "umax"):
            for w in (8,16,32,64):
                fn = getattr(so, f"{op}{w}")
                typ = getattr(ctypes, f"c_{'u' if op[0]=='u' else ''}int{w}")
                fn.argtypes = [typ,typ]
                fn.restype = typ
                mask = (1<<w)-1
                values = [0,1,mask,1<<(w-1),(1<<(w-1))-1]
                pairs = [(a,b) for a in values for b in values]
                pairs += [(rng.getrandbits(w),rng.getrandbits(w)) for _ in range(64)]
                ref = min if op.endswith("min") else max
                for a,b in pairs:
                    self.assertEqual(fn(a,b),ref(typ(a).value,typ(b).value),(op,w,a,b))

    def test_variadic_gp_xmm_and_stack_overflow(self):
        cc = shutil.which("clang")
        if not cc:
            self.skipTest("clang required to produce LLVM IR")
        src, ir, caller = (self.d / n for n in ("callee.c","in.ll","caller.c"))
        src.write_text(VA)
        caller.write_text(CALLER)
        subprocess.run([cc,"-O0","-S","-emit-llvm",str(src),"-o",str(ir)],check=True)
        self.convert(ir)
        runtime = Path(__file__).with_name("c2air_float_runtime.c")
        subprocess.run(["cc", "-frounding-math", "-ffp-contract=off", str(caller),
                        str(self.d / "air.o"), str(runtime), "-lm", "-o", str(self.d / "run")],
                       check=True)
        subprocess.run([str(self.d / "run")],check=True)

    def test_many_cross_block_values_and_bit_intrinsics(self):
        ir = ['target triple = "x86_64-unknown-linux-gnu"',
              'declare i64 @llvm.ctpop.i64(i64)', 'declare i64 @llvm.bswap.i64(i64)',
              'declare i64 @llvm.abs.i64(i64, i1 immarg)',
              'declare i64 @llvm.fshl.i64(i64, i64, i64)',
              'declare i64 @llvm.fshr.i64(i64, i64, i64)',
              'define i64 @many(ptr %src) {', 'entry:']
        for i in range(96):
            ir += [f'  %p{i} = getelementptr i64, ptr %src, i64 {i}',
                   f'  %v{i} = load i64, ptr %p{i}']
        ir += ['  br label %sum','sum:']
        last='0'
        for i in range(96):
            ir += [f'  %s{i} = add i64 {last}, %v{i}']
            last=f'%s{i}'
        ir += [f'  ret i64 {last}', '}']
        for op in ('ctpop','bswap','abs','fshl','fshr'):
            args={'abs':', i1 false','fshl':', i64 %y, i64 %k',
                  'fshr':', i64 %y, i64 %k'}.get(op,'')
            ir += [f'define i64 @{op}(i64 %x, i64 %y, i64 %k) {{',
                   f'  %v = call i64 @llvm.{op}.i64(i64 %x{args})','  ret i64 %v','}']
        p=self.d/'in.ll'
        p.write_text('\n'.join(ir))
        self.convert(p)
        lib=self.d/'air.so'
        subprocess.run(["cc","-shared",str(self.d/"air.o"),"-o",str(lib)],check=True)
        so=ctypes.CDLL(str(lib))
        U=ctypes.c_uint64
        so.many.argtypes=[ctypes.POINTER(U)]
        so.many.restype=U
        vec=(U*96)(*range(200,296))
        self.assertEqual(so.many(vec),sum(vec))
        rng=random.Random(827)
        mask=(1<<64)-1
        for op in ('ctpop','bswap','abs','fshl','fshr'):
            fn=getattr(so,op)
            fn.argtypes=[U,U,U]
            fn.restype=U
            for k in range(129):
                x,y=rng.getrandbits(64),rng.getrandbits(64)
                s=k%64
                expected={'ctpop':x.bit_count(),
                          'bswap':int.from_bytes(x.to_bytes(8,'little'),'big'),
                          'abs':abs(ctypes.c_int64(x).value),
                          'fshl':(x<<s)|(y>>(64-s)),
                          'fshr':(x<<(64-s))|(y>>s)}[op]&mask
                self.assertEqual(fn(x,y,k),expected,(op,x,y,k))

    def test_setjmp_resumes_air_body(self):
        cc=shutil.which("clang")
        if not cc:self.skipTest("clang required to produce LLVM IR")
        src, ir, caller = (self.d/n for n in ("callee.c","in.ll","caller.c"))
        src.write_text(JUMP)
        caller.write_text(JUMP_CALLER)
        subprocess.run([cc,"-O1","-S","-emit-llvm",str(src),"-o",str(ir)],check=True)
        self.convert(ir)
        subprocess.run(["cc","-pie",str(caller),str(self.d/"air.o"),"-o",str(self.d/"run")],
                       check=True)
        subprocess.run([str(self.d/"run")],check=True)

    def test_relative_load_and_mixed_argument_classes(self):
        p=self.d/'in.ll'
        p.write_text("""
target triple = "x86_64-unknown-linux-gnu"
declare ptr @llvm.load.relative.i64(ptr, i64)
define i64 @relative(ptr %base, i64 %offs){
  %v = call ptr @llvm.load.relative.i64(ptr %base, i64 %offs)
  %r = ptrtoint ptr %v to i64
  ret i64 %r
}
define i64 @mixed(i64 %left, double %d, i64 %right){
  %bits = bitcast double %d to i64
  %x = xor i64 %left, %right
  %r = xor i64 %bits, %x
  ret i64 %r
}
""")
        self.convert(p)
        lib=self.d/'air.so'
        subprocess.run(["cc","-shared",str(self.d/"air.o"),"-o",str(lib)],check=True)
        so=ctypes.CDLL(str(lib))
        so.mixed.argtypes=[ctypes.c_uint64,ctypes.c_double,ctypes.c_uint64]
        so.mixed.restype=ctypes.c_uint64
        self.assertEqual(so.mixed(0x75,-0.0,0x151),0x8000000000000000^0x75^0x151)
        so.relative.argtypes=[ctypes.c_void_p,ctypes.c_int64]
        so.relative.restype=ctypes.c_uint64
        buf=(ctypes.c_int32*3)(-4,9,-7)
        base=ctypes.addressof(buf)+4
        for offset,expected in ((-4,-4),(0,9),(4,-7)):
            self.assertEqual(so.relative(base,offset),base+expected)


if __name__ == "__main__":
    unittest.main()
