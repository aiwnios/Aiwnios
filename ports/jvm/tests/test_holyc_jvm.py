#!/usr/bin/env python3
"""Check actual HolyC exports in a new JVM. Requires JDK 22+ and a C compiler."""
import argparse
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def run(cmd, **kwargs):
    return subprocess.run(cmd, check=True, timeout=60, **kwargs)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("aiwnios", type=Path)
    parser.add_argument("boot_dir", type=Path)
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[3]
    exporter = [sys.executable, root / "ports/jvm/tools/holyc-to-jvm.py",
                args.aiwnios.resolve(strict=True), args.boot_dir.resolve(strict=True)]
    with tempfile.TemporaryDirectory(prefix="holyc-jvm-test-") as name:
        d = Path(name)
        src = d / "Mod.HC"
        src.write_text("""
I64 ReadTask() { return Fs(); }
I64 ReadCpu() { return Gs(); }
I64 Sum(I64 n) {
    I64 i,s=0;
    for(i=1;i<=n;i++) s+=i;
    return s;
}
I64 Ops(I64 x) {
    switch(x) {
        case -4...-2: return x*3;
        case 11...13: return x^9;
        default: return x%7 + x/3;
    }
}
I8 Narrow(I64 x) { return x; }
F64 FloatResult() { return 1.5; }
I64 Bump(I64 *p) { *p+=1; return *p; }
I64 LocalArray(I64 seed) {
    I64 buf[4],i,s=0;
    for(i=0;i<4;i++) buf[i]=seed+i*3;
    for(i=0;i<4;i++) s+=buf[i];
    return s;
}
I64 CallHost(I64 (*fp)(I64 n),I64 x) { return (*fp)(x); }
I64 *Escape(I64 v) { I64 local=v; return &local; }
ExitAiwnios(81); // the export must compile, not execute, input statements
""")
        for method in ("Sum", "Ops", "Narrow", "FloatResult", "Bump", "LocalArray", "CallHost", "ReadTask", "ReadCpu"):
            unsafe = method in ("Bump", "LocalArray", "CallHost", "ReadTask", "ReadCpu")
            flag = ["--unsafe"] if unsafe else []
            run([*exporter, *flag, src, method, d / f"{method}.class"])

        for method, flag, reason in [
            ("Bump", [], "pointer parameters require --unsafe"),
            ("CallHost", [], "pointer parameters require --unsafe"),
            ("Escape", ["--unsafe"], "frame address use or escape"),
            ("Missing", [], "HolyC function not exported"),
        ]:
            out = d / "Rejected.class"
            p = subprocess.run([*exporter, *flag, src, method, out], text=True,
                               stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
            assert p.returncode and reason in p.stdout and not out.exists(), p.stdout

        c = d / "host.c"
        c.write_text("#include <stdint.h>\nint64_t hc_host_test(int64_t x) { return x*5-7; }\n")
        lib = d / "host.so"
        run([*shlex.split(os.environ.get("CC", "cc")), "-shared", "-fPIC", c, "-o", lib])
        java = d / "JvmHolyCOracle.java"
        java.write_text("""
import air.runtime.NativeCalls;
import air.runtime.TaskContext;
import air.runtime.NativeMemory;
import java.lang.foreign.Arena;
import java.lang.foreign.SymbolLookup;
import java.nio.file.Path;

class JvmHolyCOracle {
    public static void main(String[] args) {
        // The build host exports the real architecture-specific AIR immediates.
        // On x64 and AArch64 the source ABI has fixed offsets. RV64 computes
        // displacements from the native thread pointer at bootstrap instead.
        try {
            ReadTask.ReadTask();
            throw new AssertionError("Fs read without an installed task");
        } catch (IllegalStateException expected) {}
        String image = args[1];
        boolean x64 = image.equals("X86") || image.equals("OX86");
        if (x64 || image.equals("ARM") || image.equals("OARM")) {
            try (var task = TaskContext.enter(x64 ? 240 : 0, 42, x64 ? 248 : 8, -17)) {
                if (ReadTask.ReadTask() != 42 || ReadCpu.ReadCpu() != -17)
                    throw new AssertionError("HolyC Fs/Gs values");
            }
        }
        try (var arena = Arena.ofConfined()) {
            var lib = SymbolLookup.libraryLookup(Path.of(args[0]), arena);
            var f = lib.find("hc_host_test").orElseThrow();
            try {
                CallHost.CallHost(f.address(), 10);
                throw new AssertionError("unregistered address accepted");
            } catch (IllegalArgumentException expected) {}
            try (var registration = NativeCalls.register(f, "J:J")) {
                for (long x = -128; x <= 128; x++) {
                    long expected = x >= -4 && x <= -2 ? x*3
                                : x >= 11 && x <= 13 ? x^9 : x%7 + x/3;
                    if (Sum.Sum(x) != (x < 0 ? 0 : x*(x+1)/2) ||
                        Ops.Ops(x) != expected || Narrow.Narrow(x+256) != (byte)x ||
                        LocalArray.LocalArray(x) != 4*x+18 ||
                        CallHost.CallHost(f.address(), x) != 5*x-7) {
                        throw new AssertionError("incorrect result at "+x);
                    }
                }
            }
        }
        long p = NativeMemory.allocate(Long.BYTES);
        try {
            NativeMemory.store(p, 41L, Long.BYTES);
            if (Bump.Bump(p) != 42 || NativeMemory.load(p, Long.BYTES) != 42 ||
                FloatResult.FloatResult() != 1.5) throw new AssertionError("memory/float");
        } finally {
            NativeMemory.free(p);
        }
        System.out.println("HolyC JVM scalar, Fs/Gs, private frame, Unsafe and registered-call oracles passed");
    }
}
""")
        air = root / "vendor/air/runtime"
        run(["javac", "-classpath", d, "-d", d, java,
             air / "java/air/runtime/NativeMemory.java",
             air / "java/air/runtime/TaskContext.java",
             air / "java22/air/runtime/NativeCalls.java"])
        # CBinFile stores the producer's four-byte bin_signature at offset 4;
        # the verifier may run on a different architecture than the exporter.
        with (args.boot_dir / "HCRT2.BIN").open("rb") as hcrt:
            image = hcrt.read(8)[4:8].rstrip(b"\0").decode("ascii", "replace")
        run(["java", "-Xverify:all", "--enable-native-access=ALL-UNNAMED", "-classpath", d,
             "JvmHolyCOracle", lib, image])


if __name__ == "__main__":
    main()
