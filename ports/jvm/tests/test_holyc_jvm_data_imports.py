#!/usr/bin/env python3
"""Verify real HolyC extern/import globals backed by JVM-owned memory."""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("aiwnios", type=Path)
    parser.add_argument("boot_dir", type=Path)
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[3]
    command = [sys.executable, root / "ports/jvm/tools/holyc-to-jvm.py", "--module",
               args.aiwnios.resolve(strict=True), args.boot_dir.resolve(strict=True)]
    with tempfile.TemporaryDirectory(prefix="holyc-jvm-data-test-") as name:
        d = Path(name)
        source = d / "HostData.HC"
        declarations = """
class Pair { I64 first, second; };
extern Pair HostPair;
import I64 *HostPointer;
extern I64 Twice(I64 i);
I64 ReadFirst() { return HostPair.first; }
I64 BumpSecond(I64 i) { HostPair.second+=Twice(i); return HostPair.second; }
I64 ReadPtr() { return *HostPointer; }
"""
        source.write_text(declarations)
        pair = ["--data-import", "HostPair=bridge/Data.pair:()J"]
        pointer = ["--data-import", "HostPointer=bridge/Data.pointer:()J"]
        twice = ["--import", "Twice=bridge/Data.twice:(J)J"]
        subprocess.run([*command, "--unsafe", *pair, *pointer, *twice, source,
                        "ReadFirst,BumpSecond,ReadPtr", d / "HostData.class"],
                       check=True, timeout=60)

        for extra, options, reason in [
                ("", pair, "--data-import requires --module and --unsafe"),
                ("", ["--unsafe"], "unbound JVM module address"),
                ("", ["--unsafe", "--data-import", "HostPair=bridge/Data.pair:(J)J"],
                 "address provider must have descriptor ()J"),
                ("", ["--unsafe", "--data-import", "Twice=bridge/Data.pair:()J"],
                 "requires an unrebound HolyC extern or import global"),
                ("", ["--unsafe", "--globals", "HostPair", *pair],
                 "cannot replace a selected HolyC global"),
                ("\nPair HostPair;", ["--unsafe", *pair],
                 "requires an unrebound HolyC extern or import global")]:
            source.write_text(declarations + extra)
            missing = d / "Rejected.class"
            result = subprocess.run([*command, *options, source, "ReadFirst", missing],
                                    text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                    env=dict(os.environ, AIWN_AIR_JVM_MODULE_DATA_IMPORTS=pair[1]),
                                    timeout=60)
            assert result.returncode and reason in result.stdout and not missing.exists(), result.stdout

        host, oracle = d / "Data.java", d / "DataOracle.java"
        host.write_text("""
package bridge;
public class Data {
    public static long pair, pointer;
    public static long pair() { return pair; }
    public static long pointer() { return pointer; }
    public static long twice(long x) { return x*2; }
}
""")
        oracle.write_text("""
import air.runtime.NativeMemory;
import bridge.Data;
class DataOracle {
    public static void main(String[] args) {
        long base=NativeMemory.allocate(32);
        try {
            long first=0x5EED123456789ABCL, second=41, pointed=-772;
            Data.pair=base;
            Data.pointer=base+16;
            NativeMemory.store(base,first,8);
            NativeMemory.store(base+8,second,8);
            NativeMemory.store(base+16,base+24,8);
            NativeMemory.store(base+24,pointed,8);
            for (long x=-128; x<=128; x++) {
                second+=x*2;
                if (HostData.ReadFirst()!=first || HostData.BumpSecond(x)!=second ||
                    HostData.ReadPtr()!=pointed || NativeMemory.load(base+8,8)!=second ||
                    NativeMemory.load(base+16,8)!=base+24)
                    throw new AssertionError("incorrect data import or relocation semantics: "+x);
            }
            NativeMemory.store(base+16,base,8);
            if (HostData.ReadPtr()!=first) throw new AssertionError("pointer cell not read again");
            System.out.println("HolyC JVM data providers verified: field offsets, writes and pointer cells");
        } finally {
            NativeMemory.free(base);
        }
    }
}
""")
        runtime = root / "vendor/air/runtime/java/air/runtime"
        subprocess.run(["javac", "-classpath", d, "-d", d, host, oracle,
                        runtime / "NativeMemory.java", runtime / "TaskContext.java"],
                       check=True, timeout=60)
        subprocess.run(["java", "-Xverify:all", "-classpath", d, "DataOracle"],
                       check=True, timeout=60)


if __name__ == "__main__":
    main()
