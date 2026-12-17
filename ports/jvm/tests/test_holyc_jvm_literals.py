#!/usr/bin/env python3
"""Verify exact compiler-generated HolyC string bytes in JVM module storage."""
import argparse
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
    with tempfile.TemporaryDirectory(prefix="holyc-jvm-literal-test-") as name:
        d = Path(name)
        source = d / "Strings.HC"
        source.write_text(r"""
extern I64 CheckLiteral(U8 *p);
U8 *Name() { return "abc\0d\xFEf"; }
U8 *OtherName() { return "abc\0d\xFEf"; }
U8 *Tail() { return "prefix:suffix"+7; }
I64 IndexedRead(I64 i) { U8 *p="abc\0d\xFEf"; return p[i]; }
I64 PassLiteral() { return CheckLiteral("cat"); }
I64 RawName() { return "unsafe"(I64); }
""")
        for cls in ("Strings", "OtherStrings"):
            subprocess.run([*command, "--unsafe", "--import", "CheckLiteral=bridge/Inspect.check:(J)J",
                            source, "Name,OtherName,Tail,IndexedRead,PassLiteral",
                            d / f"{cls}.class"], check=True, timeout=60)
        missing = d / "Rejected.class"
        result = subprocess.run([*command, source, "RawName", missing], text=True,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
        assert result.returncode and "require" in result.stdout and not missing.exists(), result.stdout

        oracle, shim = d / "StringOracle.java", d / "Inspect.java"
        shim.write_text("""
package bridge;
import air.runtime.NativeMemory;
public class Inspect {
    public static long check(long p) {
        return NativeMemory.load(p,1)==99 && NativeMemory.load(p+1,1)==97 &&
               NativeMemory.load(p+2,1)==116 && NativeMemory.load(p+3,1)==0 ? 1 : 0;
    }
}
""")
        oracle.write_text("""
import air.runtime.NativeMemory;
class StringOracle {
    public static void main(String[] args) {
        int[] expected={97,98,99,0,100,254,102,0};
        long first=Strings.Name(), second=Strings.OtherName(), other=OtherStrings.Name();
        long tail=Strings.Tail();
        if (first==0 || second==0 || other==0 || first==second || first==other ||
            first!=Strings.Name() || other!=OtherStrings.Name() || second!=Strings.OtherName() ||
            tail!=Strings.Tail())
            throw new AssertionError("incorrect literal identity");
        for (int i=0; i<expected.length; i++) {
            long want=expected[i];
            if (NativeMemory.load(first+i,1)!=want || NativeMemory.load(second+i,1)!=want ||
                NativeMemory.load(other+i,1)!=want || Strings.IndexedRead(i)!=want)
                throw new AssertionError("incorrect literal byte at "+i);
        }
        String s="suffix";
        for (int i=0;i<s.length();i++)
            if (NativeMemory.load(tail+i,1)!=s.charAt(i))
                throw new AssertionError("incorrect literal interior address");
        if (NativeMemory.load(tail+s.length(),1)!=0)
            throw new AssertionError("missing string terminator");
        if (Strings.PassLiteral()!=1 || OtherStrings.PassLiteral()!=1)
            throw new AssertionError("incorrect literal passed to a Java import");
        System.out.println("HolyC JVM literal bytes, interior addresses and object identity verified");
    }
}
""")
        runtime = root / "vendor/air/runtime/java/air/runtime"
        subprocess.run(["javac", "-classpath", d, "-d", d, oracle, shim,
                        runtime / "NativeMemory.java", runtime / "TaskContext.java",
                        runtime / "StaticData.java", runtime / "ModuleBlobs.java"],
                       check=True, timeout=60)
        subprocess.run(["java", "-Xverify:all", "-classpath", d, "StringOracle"],
                       check=True, timeout=60)


if __name__ == "__main__":
    main()
