"""Regression: an AIR switch must not fall through to its first taken edge."""
import ctypes
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

IR = """
target triple = "x86_64-unknown-linux-gnu"
define i64 @dispatch(i64 %tag) {
entry:
  switch i64 %tag, label %fallback [
    i64 1, label %first
    i64 42, label %shared
    i64 -1, label %shared
  ]
first:
  ret i64 11
shared:
  %r = phi i64 [ 77, %entry ], [ 77, %entry ]
  ret i64 %r
fallback:
  ret i64 91
}
"""


class SwitchLowering(unittest.TestCase):
    def test_taken_edges_and_default(self):
        airc = os.environ.get("AIRC") or shutil.which("airc")
        if not airc:
            self.skipTest("set AIRC to the AIR compiler executable")
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            (d / "switch.ll").write_text(IR)
            subprocess.run(
                [sys.executable, str(Path(__file__).with_name("llvm2air.py")),
                 "--airc", airc, str(d / "switch.ll"), str(d / "switch.o")],
                check=True, capture_output=True,
            )
            subprocess.run(["cc", "-shared", str(d / "switch.o"), "-o", str(d / "switch.so")],
                           check=True, capture_output=True)
            dispatch = ctypes.CDLL(str(d / "switch.so")).dispatch
            dispatch.argtypes = [ctypes.c_int64]
            dispatch.restype = ctypes.c_uint64
            self.assertEqual([dispatch(tag) for tag in (1, 42, -1, 0, 7)],
                             [11, 77, 77, 91, 91])


if __name__ == "__main__":
    unittest.main()
