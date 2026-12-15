"""Lower an f80 probe with FloatLowering, assemble AIR output, and execute it.

This tests the bridge independently of full TinyCC LLVM import coverage.
Usage: python float_tests/air_smoke.py /path/to/airc
"""
import pathlib
import subprocess as sp
import sys
import tempfile

from llvmlite import binding as llvm

ROOT = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from llvm2air import Lower, to_asm  # noqa: E402


IR = """
declare x86_fp80 @strtold(ptr, ptr)
declare x86_fp80 @ldexpl(x86_fp80, i32)
declare float @strtof(ptr, ptr)
declare double @strtod(ptr, ptr)
define i64 @air_float_probe(ptr %text, ptr %out) {
entry:
    %x = call x86_fp80 @strtold(ptr %text, ptr null)
    %q = call x86_fp80 @ldexpl(x86_fp80 %x, i32 1)
    %r = fsub x86_fp80 %q, 0xK40008000000000000000
    store x86_fp80 %r, ptr %out
    %v = load x86_fp80, ptr %out
    %ok = fcmp oeq x86_fp80 %v, 0xK3FC18000000000000000
    %result = zext i1 %ok to i64
    ret i64 %result
}

define i64 @air_float_phi(i64 %rounds) {
entry:
    br label %header
header:
    %a = phi x86_fp80 [ 0xK3FFF8000000000000001, %entry ], [ %b, %step ]
    %b = phi x86_fp80 [ 0xK3FFF8000000000000000, %entry ], [ %a, %step ]
    %n = phi i64 [ %rounds, %entry ], [ %next, %step ]
    %end = icmp eq i64 %n, 0
    br i1 %end, label %done, label %step
step:
    %next = sub i64 %n, 1
    br label %header
done:
    %ok = fcmp ogt x86_fp80 %a, %b
    %v = zext i1 %ok to i64
    ret i64 %v
}

define i64 @air_float_scalar(ptr %input) {
entry:
    %f = call float @strtof(ptr %input, ptr null)
    %d = call double @strtod(ptr %input, ptr null)
    %scale = fmul float %f, 2.0
    %extended = fpext float %scale to double
    %twice = fmul double %d, 2.0
    %same = fcmp oeq double %extended, %twice
    %bits = bitcast float %scale to i32
    %bits64 = zext i32 %bits to i64
    %both = select i1 %same, i64 %bits64, i64 0
    ret i64 %both
}
"""

DRIVER = """
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
extern uint64_t air_float_probe(const char *, unsigned char *);
extern uint64_t air_float_phi(uint64_t);
extern uint64_t air_float_scalar(const char *);
int main(void)
{
    unsigned char out[16];
    memset(out, 0xcc, sizeof(out));
    if (air_float_probe("0x1.0000000000000002p0", out) != 1)
        return 1;
    long double d = 0;
    memcpy(&d, out, 10);
    if (d != 0x1p-62L || out[10] != 0xcc)
        return 2;
    if (air_float_probe("1", out) != 0)
        return 3;
    for (uint64_t i = 0; i < 10; ++i)
        if (air_float_phi(i) != (i % 2 == 0))
            return 4;
    if (air_float_scalar("0x1.000002p0") != 0x40000001)
        return 5;
    return 0;
}
"""


def main():
    module = llvm.parse_assembly(IR)
    module.verify()
    with tempfile.TemporaryDirectory() as d:
        path = pathlib.Path(d)
        (path / "driver.c").write_text(DRIVER)
        output = []
        for fn in module.functions:
            if fn.is_declaration:
                continue
            source, symbols = Lower(module, fn).finish()
            raw, rel = path / (fn.name + ".bin"), path / (fn.name + ".rel")
            (path / "probe.air").write_text(source)
            sp.run([sys.argv[1], "emit-reloc", "x64-sysv", path / "probe.air", raw, rel],
                   check=True)
            output.append(to_asm(fn.name, fn.linkage.name, raw.read_bytes(),
                                 [r.split() for r in rel.read_text().splitlines()[1:]],
                                 symbols, frozenset()))
        stack_note = '.section .note.GNU-stack,"",@progbits'
        joined = "\n".join(line for asm in output for line in asm.splitlines() if line != stack_note)
        (path / "probe.s").write_text(joined + "\n" + stack_note + "\n")
        for cc in ("gcc", "clang"):
            sp.run([cc, "-O2", "-frounding-math", "-ffp-contract=off", "-no-pie",
                    path / "driver.c", path / "probe.s", ROOT / "c2air_float_runtime.c",
                    "-lm", "-o", path / "check"], check=True)
            sp.run([path / "check"], check=True)
            print(f"{cc}: PASS (AIR -> strtold -> ldexpl -> sub -> store/load -> fcmp; loop-carried f80 PHI swap; scalar f32/f64)")


if __name__ == "__main__":
    main()
