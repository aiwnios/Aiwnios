"""The native LLVM reader must present the same lowering inputs."""
import os
from pathlib import Path
import tempfile
import unittest

from llvm2air import Lower, module

IR = """
target triple = "x86_64-unknown-linux-gnu"
define i64 @flow(i1 %flag, i64 %x) {
entry:
  br i1 %flag, label %left, label %right
left:
  %l = add i64 %x, -4
  br label %join
right:
  %r = sub i64 %x, -19
  br label %join
join:
  %pick = phi i64 [ %l, %left ], [ %r, %right ]
  switch i64 %pick, label %other [
    i64 0, label %zero
    i64 -1, label %zero
  ]
zero:
  ret i64 33
other:
  ret i64 %pick
}
define i1 @extended() {
entry:
  %c = fcmp oeq x86_fp80 0xK00000000000000000000, 0xK80000000000000000000
  ret i1 %c
}
"""


@unittest.skipUnless(os.environ.get("LLVM_SNAPSHOT"),"set LLVM_SNAPSHOT to the C++ LLVM reader")
class SnapshotParity(unittest.TestCase):
    def test_control_flow_and_extended_bits(self):
        with tempfile.TemporaryDirectory() as td:
            p=Path(td)/"test.ll"
            p.write_text(IR)
            ref=module(p)
            native=module(p,os.environ["LLVM_SNAPSHOT"])
            for name in ("flow","extended"):
                self.assertEqual(Lower(ref,ref.get_function(name)).finish(),
                                 Lower(native,native.get_function(name)).finish())
