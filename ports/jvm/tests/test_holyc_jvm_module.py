#!/usr/bin/env python3
"""Verify one pure JVM class built from linked HolyC functions and globals."""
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

    with tempfile.TemporaryDirectory(prefix="holyc-jvm-module-test-") as name:
        d = Path(name)
        source = d / "Counter.HC"
        declarations = """
U64 Cookie = 0x8123456712345678;
I64 Add(I64 x) { Counter+=x; return Counter; }
I64 TwiceThrough(I64 x) { Add(x); return Add(x); }
I64 Get() { return Counter; }
U64 GetCookie() { return Cookie; }
"""
        exports = "Get,TwiceThrough,Add,GetCookie"
        for class_name, initial_decl in [
                ("CounterMod", "I64 Counter;"),
                ("SeededMod", "I64 Counter = 7+35;")]:
            source.write_text(initial_decl + declarations)
            subprocess.run([*command, "--globals", "Counter,Cookie", source,
                            exports, d / f"{class_name}.class"], check=True, timeout=60)

        source.write_text("""
extern I64 Even(I64 n);
I64 Odd(I64 n) { if(n<=0) return 0; return Even(n-1); }
I64 Even(I64 n) { if(n<=0) return 1; return Odd(n-1); }
""")
        subprocess.run([*command, source, "Odd,Even", d / "Parity.class"],
                       check=True, timeout=60)

        source.write_text("""
I64 Counter=3+4;
U0 PutFirst() { Counter=Counter*10+1; }
U0 PutSecond() { Counter=Counter*10+2; return; }
U0 Replay() { PutFirst(); PutSecond(); }
U0 Empty() {}
I64 Add(I64 x) { Counter+=x; return Counter; }
I64 Get() { return Counter; }
""")
        for class_name, initializers in [("Startup", "PutFirst,Empty,PutSecond,PutFirst"),
                                         ("ReverseStartup", "PutSecond,PutFirst")]:
            subprocess.run([*command, "--globals", "Counter", "--initialize", initializers,
                            source, "Get,Replay,Empty,PutSecond,PutFirst", d / f"{class_name}.class"],
                           check=True, timeout=60)
        for initializer, reason in [("Add", "requires zero parameters"),
                                    ("Omitted", "selected module method names")]:
            missing = d / "Rejected.class"
            result = subprocess.run([*command, "--globals", "Counter", "--initialize", initializer,
                                     source, "Get,Add", missing], text=True, stdout=subprocess.PIPE,
                                    stderr=subprocess.STDOUT, timeout=60)
            assert result.returncode and reason in result.stdout and not missing.exists(), result.stdout

        floats = d / "FloatLink.HC"
        floats.write_text("""
F64 HalfStep(I64 n) { return ToF64(n)/2+0.125; }
F64 AddStep(I64 n) { return HalfStep(n)+0.25; }
""")
        subprocess.run([*command, floats, "AddStep,HalfStep", d / "FloatLink.class"],
                       check=True, timeout=60)

        host_source = d / "HostCaller.HC"
        host_declarations = """
extern I64 HostDouble(I64 n);
import U0 HostNote(I64 n);
I64 F(I64 n) { return HostDouble(n)+1; }
U0 Note(I64 n) { HostNote(n); }
I64 NoteThenBranch(I64 n) {
    HostNote(n);
    if (n<0) return 7;
    return n+1;
}
"""
        host_source.write_text(host_declarations)
        double_import = "HostDouble=bridge/Host.twice:(J)J"
        note_import = "HostNote=bridge/Host.record:(J)V"
        subprocess.run([*command, "--import", double_import, "--import", note_import,
                        host_source, "F,Note,NoteThenBranch", d / "HostCaller.class"], check=True, timeout=60)
        host = d / "Host.java"
        host.write_text("""
package bridge;
public class Host {
    public static long last, count;
    public static long twice(long x) { return 2*x; }
    public static void record(long x) { last=x; count++; }
}
""")
        for extra, options, exports, reason in [
                ("", [], "F", "unbound JVM module call"),
                ("", ["--import", "HostDouble=bridge/Host.twice:(D)J"], "F", "import signature"),
                ("", ["--import", "HostNote=bridge/Host.record:(J)J"], "Note", "import signature"),
                ("\nI64 BadBranch(I64 n) { HostNote(n); if (HostNote(n+1)) return n+2; return 0; }",
                 ["--import", note_import], "BadBranch", "JVM void call result is used as a value"),
                ("", ["--import", "NotDeclared=bridge/Host.twice:(J)J"], "F",
                 "requires an unrebound HolyC extern or import function"),
                ("\nI64 HostDouble(I64 n) { return n*3; }", ["--import", double_import], "F",
                 "requires an unrebound HolyC extern or import function"),
                ("\nI64 HostDouble(I64 n) { return n*3; }", ["--import", double_import],
                 "F,HostDouble", "cannot replace a selected HolyC method")]:
            host_source.write_text(host_declarations + extra)
            missing = d / "Rejected.class"
            result = subprocess.run([*command, *options, host_source, exports, missing],
                                    text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                    env=dict(os.environ, AIWN_AIR_JVM_MODULE_IMPORTS=double_import),
                                    timeout=60)
            assert result.returncode and reason in result.stdout and not missing.exists(), result.stdout

        for declaration, extra, names, globals_, reason in [
            ("I64 Counter=3;", "", "TwiceThrough,Get", "Counter",
             "unbound JVM module call"),
            ("I64 Counter=3;", "", "Add,Get", "Missing",
             "missing or rebound HolyC global"),
            ("I64 Seed(I64 n) { return n+3; } I64 Counter=Seed(10);", "",
             "Get", "Counter", "not a folded integer constant"),
            ("I64 Counter;", "\nCounter=13;\n", "Get", "Counter",
             "executable top-level HolyC statements"),
        ]:
            source.write_text(declaration + declarations + extra)
            missing = d / "Rejected.class"
            result = subprocess.run([*command, "--globals", globals_, source, names, missing],
                                    text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                    timeout=60)
            assert result.returncode and reason in result.stdout and not missing.exists(), result.stdout

        java = d / "JvmHolyCModuleOracle.java"
        java.write_text("""
class JvmHolyCModuleOracle {
    public static void main(String[] args) throws Exception {
        if (Startup.Get()!=7121 || Startup.Get()!=7121 || ReverseStartup.Get()!=721 ||
            Startup.class.getMethod("PutFirst").getReturnType()!=void.class ||
            Startup.class.getMethod("PutSecond").getReturnType()!=void.class)
            throw new AssertionError("incorrect ordered HolyC class initialization");
        Startup.Replay();
        if (Startup.Get()!=712112 || ReverseStartup.Get()!=721)
            throw new AssertionError("incorrect void call or repeated startup");
        long a=0, b=42;
        for (long x=-128; x<=128; x++) {
            double fractional=x*0.5+0.125;
            if (Double.doubleToRawLongBits(FloatLink.AddStep(x)) !=
                Double.doubleToRawLongBits(fractional+0.25))
                throw new AssertionError("incorrect typed HolyC F64 call/bit payload at "+x);
            long y=x*0x1100000000000001L;
            HostCaller.Note(y);
            if (HostCaller.F(y)!=2*y+1 || bridge.Host.last!=y)
                throw new AssertionError("incorrect explicit Java import at "+x);
            if (HostCaller.NoteThenBranch(y)!=(y<0?7:y+1) || bridge.Host.last!=y ||
                bridge.Host.count!=2*(x+129))
                throw new AssertionError("void call dropped or spilled at branch "+x);
            if (CounterMod.Get()!=a || SeededMod.Get()!=b ||
                CounterMod.GetCookie()!=0x8123456712345678L ||
                SeededMod.GetCookie()!=0x8123456712345678L ||
                Parity.Even(x+128)!=1-(x&1) || Parity.Odd(x+128)!=(x&1)) {
                throw new AssertionError("incorrect state at "+x);
            }
            a+=2*x; b+=2*x;
            if (CounterMod.TwiceThrough(x)!=a || SeededMod.TwiceThrough(x)!=b)
                throw new AssertionError("incorrect linked call at "+x);
        }
        System.out.println("HolyC JVM calls, imports, shared globals and ordered initialization verified");
    }
}
""")
        subprocess.run(["javac", "-classpath", d, "-d", d, host, java], check=True, timeout=60)
        subprocess.run(["java", "-Xverify:all", "-classpath", d, "JvmHolyCModuleOracle"],
                       check=True, timeout=60)


if __name__ == "__main__":
    main()
