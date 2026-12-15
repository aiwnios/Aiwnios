"""Regression tests for the fail-closed TinyCC guest compiler build driver."""

import json
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import sys
import tempfile
import unittest

import whole_gate

ROOT = Path(__file__).resolve().parent


@unittest.skipUnless(sys.platform == "linux" and all(shutil.which(x) for x in
                     ("git", "tar", "clang", "make", "ar", "readelf")),
                     "requires the Linux TinyCC build toolchain")
class WholeGate(unittest.TestCase):
    def test_missing_handler_fails_closed(self):
        source = os.environ.get("TINYCC_SOURCE")
        if not source:
            self.skipTest("set TINYCC_SOURCE to an unmodified TinyCC Git checkout")
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp)
            handler = path / "incomplete.py"
            handler.write_text(
                "import sys\n"
                "print('missing handler: llvm.memcpy', file=sys.stderr)\n"
                "raise SystemExit(29)\n"
            )
            p = subprocess.run(
                [sys.executable, str(ROOT / "whole_gate.py"), "--source", source,
                 "--out", temp, "-j", "2",
                 "--converter", shlex.join([sys.executable, str(handler)])],
                capture_output=True, text=True,
            )
            self.assertEqual(p.returncode, 1, p.stdout + p.stderr)
            work, = path.glob("tinycc-*")
            summary = json.loads((work / "summary.json").read_text())
            self.assertGreater(summary["units_attempted"], 1)
            self.assertEqual(summary["units_passed"], 0)
            for unit in summary["units"]:
                self.assertEqual(unit["status"], "failed")
                self.assertIn("exited 29", unit["error"])
                self.assertTrue(Path(unit["ir"]).is_file())
            self.assertIn("missing handler: llvm.memcpy", p.stderr)
            self.assertIn("-o tcc tcc.o libtcc.a", (work / "make-plan.txt").read_text())
            self.assertFalse(summary["linked"])
            self.assertFalse((work / "units" / "tcc.json").exists())
            self.assertFalse((work / "src" / "tcc").exists())
            self.assertFalse((work / "src" / "libtcc.a").exists())
            self.assertEqual(list((work / "src").glob("*.o")), [])

    def test_successful_converter_cannot_silently_drop_a_function(self):
        with tempfile.TemporaryDirectory() as temp:
            ir = Path(temp) / "probe.ll"
            obj = Path(temp) / "probe.o"
            src = Path(temp) / "probe.c"
            cc = shutil.which("clang")
            triple = subprocess.check_output([cc, "-dumpmachine"], text=True).strip()
            ir.write_text(f'target triple = "{triple}"\n'
                          'define i32 @keep() { ret i32 1 }\n'
                          'define i32 @dropped() { ret i32 2 }\n')
            src.write_text("int keep(void) { return 1; }\n")
            subprocess.run([cc, "-c", src, "-o", obj], check=True)
            with self.assertRaisesRegex(whole_gate.GateError, "missing definitions: dropped"):
                whole_gate.audit(ir, obj, shutil.which("readelf"))


    def test_link_rejects_replaced_archive_member(self):
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp)
            clang, ar = map(shutil.which, ("clang", "ar"))
            for name, body in (("tcc", "int f(void); int main(void) { return f(); }"),
                               ("unit", "int f(void) { return 0; }")):
                (path / f"{name}.c").write_text(body)
                cmd = [clang, "-c", f"{name}.c", "-o", f"{name}.o"]
                subprocess.run(cmd, check=True, cwd=path)
                whole_gate.save(path / f"{name}.o.json", {
                    "status": "ok", "sha256": whole_gate.digest(path / f"{name}.o")
                })
            archive = [ar, "rcs", "libtcc.a", "unit.o"]
            subprocess.run(archive, check=True, cwd=path)
            state = {"ar": ar, "clang": clang, "units": temp}
            wd = Path.cwd()
            os.chdir(path)
            try:
                args = ["-o", "tcc", "tcc.o", "libtcc.a"]
                record = {}
                whole_gate.link(state, args, record)
                self.assertEqual(record["audited_objects"], ["tcc.o", "unit.o"])
                subprocess.run(["./tcc"], check=True)
                Path("tcc").unlink()
                original = Path("unit.o").read_bytes()
                Path("unit.c").write_text("int f(void) { return 1; }")
                subprocess.run(cmd, check=True)
                subprocess.run(archive, check=True)
                Path("unit.o").write_bytes(original)
                with self.assertRaisesRegex(whole_gate.GateError, "archive member differs"):
                    whole_gate.link(state, args, {})
                self.assertFalse(Path("tcc").exists())
            finally:
                os.chdir(wd)


if __name__ == "__main__":
    unittest.main()
