#!/usr/bin/env python3
"""Exercise captured call entries in a fresh x86-64 Linux guest bootstrap."""
import argparse
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess as sp
import tempfile

args = argparse.ArgumentParser(description=__doc__)
args.add_argument("binary", type=Path)
args.add_argument("--backend", choices=("air", "cranelift"), required=True)
a = args.parse_args()
binary = a.binary.resolve(strict=True)
here = Path(__file__).resolve().parent
src = here.parent.parent
air = a.backend == "air"
defs = (here / "known_call_entry.HC").read_text()
load = '''U0 LoadCheck() {
 I64 n; U8 *buf=FileRead("Module.BIN.Z",&n);
 if(!buf || n<8) ExitAiwnios(84);
 if(buf[4]=='X'&&buf[5]=='8'&&buf[6]=='6') {
  buf[4]='T'; buf[5]='O'; buf[6]='S'; buf[7]='B'; FileWrite("Module.BIN.Z",buf,n);
 }
 Free(buf); if(!Load("Module.BIN.Z")) ExitAiwnios(85);
} LoadCheck; ExitAiwnios(0);
'''

# Publishing the test SO's normal SysV function address forces a real distant
# target. No production compile flags, mocked allocator or generated stubs.
far_host = '''#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
static int64_t farmix(int64_t x) { return x*7+3; }
__attribute__((constructor)) static void save_target(void) {
 FILE *f=fopen(getenv("KC_TEST_FILE"),"wb");
 uintptr_t p=(uintptr_t)&farmix;
 if(!f || fwrite(&p,sizeof p,1,f)!=1 || fclose(f)!=0) abort();
}
'''

for flag in (0, 1):
    with tempfile.TemporaryDirectory(prefix="cir-known-") as name:
        d = Path(name)
        env = dict(os.environ, AIWN_CIR_LEGACY_OPT="0", AIWN_CIR_TYPED_LOCALS="1",
                   AIWN_CIR_KNOWN_CALLS=str(flag), AIWN_BLOCK_STRICT=str(int(air)),
                   AIWN_BLOCK_BACKEND=str(int(air)), SDL_VIDEODRIVER="dummy",
                   SDL_AUDIODRIVER="dummy")

        def run(argv, expected, extra=None):
            p = sp.run([binary, *argv], cwd=d, env=env | (extra or {}),
                       stdout=sp.PIPE, stderr=sp.STDOUT, timeout=90)
            if p.returncode or expected.encode() not in p.stdout:
                raise RuntimeError(f"{argv}: {p.returncode}\n{p.stdout[-1400:]!r}")

        def calls(filename):
            dis = sp.check_output(["objdump", "-D", "-b", "binary", "-m",
                                   "i386:x86-64", "-Mintel", d/filename], text=True)
            return re.findall(r"\bcall\s+(\S+)", dis.split("\tret")[0])

        shutil.copytree(src/"Src", d/"Src")
        for f in ("Doc", "God"):
            (d/f).symlink_to(src/f)
        run(["-db"], "Errs:0")
        (d/"Jit.HC").write_text(defs + '''
KCTest; FileWrite("direct.bin",&KCDirect,128);
FileWrite("dynamic.bin",&KCDynamic,128); ExitAiwnios(0);
''')
        run(["-dc", "Jit.HC"], "KNOWN_CALL_OK")
        direct, dynamic = calls("direct.bin"), calls("dynamic.bin")
        assert len(direct) == len(dynamic) == 1, (direct, dynamic)
        assert direct[0].startswith("0x") == bool(flag or not air), direct
        assert not dynamic[0].startswith("0x"), dynamic
        shutil.copyfile(here/"known_call_rebind.HC", d/"Rebind.HC")
        run(["-dc", "Rebind.HC"], "REBIND_OK")
        (d/"Module.HC").write_text('#include "Src/KernelA.HH"\n' + defs + '\nKCTest;\n')
        (d/"Build.HC").write_text('Cmp("Module.HC",NULL,NULL); ExitAiwnios(0);\n')
        (d/"Load.HC").write_text(load)
        run(["-dc", "Build.HC"], "Errs:0")
        run(["-dc", "Load.HC"], "KNOWN_CALL_OK")
        if air and flag:
            (d/"far.c").write_text(far_host)
            sp.run(["cc", "-O2", "-fPIC", "-shared", d/"far.c", "-o", d/"far.so"], check=True)
            shutil.copyfile(here/"known_call_far.HC", d/"Far.HC")
            preload = str(d/"far.so") + (":" + env["LD_PRELOAD"] if env.get("LD_PRELOAD") else "")
            run(["-dc", "Far.HC"], "FAR_CALL_OK",
                dict(LD_PRELOAD=preload, KC_TEST_FILE=str(d/"KCAddr.bin")))
            entry, = struct.unpack("<Q", (d/"KCAddr.bin").read_bytes())
            assert (b"\xff\x25\0\0\0\0" + struct.pack("<Q", entry)) in (d/"far.bin").read_bytes()
        print(f"{a.backend} flag={flag}: fresh HCRT, JIT, call shape, extern rebinding, loaded AOT"
              + (", far-target veneer" if air and flag else "") + " passed", flush=True)
