"""Seeded differential execution of LLVM switch lowering on x86-64."""
import ctypes
import os
from pathlib import Path
import random
import shutil
import subprocess
import sys
import tempfile
import unittest


class GeneratedSwitches(unittest.TestCase):
    def test_seeded_case_tables(self):
        airc = os.environ.get("AIRC") or shutil.which("airc")
        if not airc:
            self.skipTest("set AIRC to the AIR compiler executable")
        rng = random.Random(0xA17)
        lines = ['target triple = "x86_64-unknown-linux-gnu"']
        fixtures = []
        for i in range(48):
            width = (8, 16, 32, 64)[i % 4]
            ty = f"i{width}"
            lo = -(1 << (width - 1))
            hi = -lo - 1
            cases = sorted({lo, hi, -1, 0} | {
                rng.randint(lo, hi) for _ in range(rng.randint(1, 22))
            })
            rng.shuffle(cases)
            name = f"dispatch_{i}"
            lines.extend([f"define i64 @{name}({ty} %tag) {{", "entry:",
                          f"  switch {ty} %tag, label %fallback ["])
            table = {}
            for j, key in enumerate(cases):
                lines.append(f"    {ty} {key}, label %case{j}")
                table[key] = rng.randrange(1 << 64)
            lines.append("  ]")
            for j, key in enumerate(cases):
                lines.extend([f"case{j}:", f"  ret i64 {table[key]}"])
            lines.extend(["fallback:", "  ret i64 0", "}"])
            fixtures.append((name, width, lo, hi, table))

        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            (d / "switch.ll").write_text("\n".join(lines))
            subprocess.run(
                [sys.executable, str(Path(__file__).with_name("llvm2air.py")),
                 "--airc", airc, str(d / "switch.ll"), str(d / "switch.o")],
                check=True, stdout=subprocess.DEVNULL,
            )
            subprocess.run(["cc", "-shared", str(d / "switch.o"), "-o", str(d / "switch.so")],
                           check=True)
            lib = ctypes.CDLL(str(d / "switch.so"))
            for name, width, lo, hi, table in fixtures:
                dispatch = getattr(lib, name)
                dispatch.argtypes = [getattr(ctypes, f"c_int{width}")]
                dispatch.restype = ctypes.c_uint64
                for tag in [*table, *(rng.randint(lo, hi) for _ in range(128))]:
                    self.assertEqual(dispatch(tag), table.get(tag, 0),
                                     f"{name} i{width} tag={tag}")


if __name__ == "__main__":
    unittest.main()
