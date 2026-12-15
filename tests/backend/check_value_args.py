#!/usr/bin/env python3
"""Check ordinary and virtual argument homes in the bootstrap, JIT, and loaded AOT."""
import argparse
import os
from pathlib import Path
import re
import subprocess
import tempfile

p = argparse.ArgumentParser(description=__doc__)
p.add_argument("binary", type=Path)
p.add_argument("--backend", choices=["air", "cranelift"], required=True)
p.add_argument("--out", type=Path, help="retain boot images and native code dumps here")
a = p.parse_args()
binary = a.binary.resolve(strict=True)
here = Path(__file__).resolve().parent
src = here.parent.parent
enabled = {
    "VAEntry": 0x3, "VAMerge": 0x7, "VACall": 0x3, "VAStack": 0xff,
    "VAPointer": 0x3, "VAUnsigned": 0x1,
}
must_stay_homed = {
    "VAEscape", "VANoreg", "VANarrow", "VADefault", "VAVararg", "VAOverlay", "VAAsm",
}

def verify_storage(log, mode, *, aot=False):
    actual = {
        name: int(mask, 16)
        for name, mask in re.findall(r"^value-cir: (VA\w+) ([0-9a-f]{16})$", log, re.M)
    }
    expected = enabled | ({"VALoop": 0x3} if aot else {})
    for name, mask in expected.items():
        assert actual.get(name, 0) == (mask if mode else 0), (name, mode, actual)
    assert not (actual.keys() & must_stay_homed), actual

def run(d, mode):
    env = dict(os.environ, AIWN_CIR_VALUE_ARGS=str(mode),
               AIWN_CIR_VALUE_ARGS_TRACE="1", AIWN_CIR_TYPED_LOCALS="0",
               AIWN_CIR_LEGACY_OPT="0", SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy",
               AIWN_BLOCK_STRICT=str(int(a.backend == "air")),
               AIWN_BLOCK_BACKEND=str(int(a.backend == "air")))
    def check(label, argv, needle=None, extra=None):
        proc = subprocess.run([binary, *argv], cwd=d, env=env | (extra or {}),
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=90)
        out = proc.stdout.decode(errors="replace")
        (d / f"{label}.log").write_text(out)
        if proc.returncode or (needle and needle not in out):
            raise SystemExit(f"{a.backend}/{mode} {argv}: {proc.returncode}\n{out[-2000:]}")
        return out

    boot_source = (here / "value_args_boot.HC").read_text()
    verify_storage(check("stage0", ["-db"], extra={"AIWN_BOOT_OVERRIDE": boot_source}), mode)
    for f in ("Src", "Doc", "God"):
        (d / f).symlink_to(src / f)
    check("boot", ["-db"], "Errs:0")

    kernels = (here / "value_args_kernels.HC").read_text()
    dump = ["VACheck;"]
    if a.out:
        for name in sorted(enabled.keys() | must_stay_homed | {"VALoop"}):
            dump.append(f'FileWrite("{name}.bin",&{name},512);')
    (d / "Jit.HC").write_text(kernels + "\n" + "\n".join(dump) + "\nExitAiwnios(0);\n")
    check("jit", ["-dc", "Jit.HC"], "VALUE_ARGS_OK")

    (d / "Module.HC").write_text('#include "Src/KernelA.HH"\n' + kernels + "\nVACheck;\n")
    (d / "Build.HC").write_text('Cmp("Module.HC",NULL,NULL);\nExitAiwnios(0);\n')
    verify_storage(check("aot", ["-dc", "Build.HC"], "Errs:0"), mode, aot=True)
    (d / "LoadIt.HC").write_text('''U0 Go() {
 I64 n; U8 *buf=FileRead("Module.BIN.Z",&n);
 if(!buf || n<8) ExitAiwnios(84);
 if((buf[4]=='X'&&buf[5]=='8'&&buf[6]=='6')||(buf[4]=='A'&&buf[5]=='R'&&buf[6]=='M')) {
  buf[4]='T'; buf[5]='O'; buf[6]='S'; buf[7]='B'; FileWrite("Module.BIN.Z",buf,n);
 }
 Free(buf); if(!Load("Module.BIN.Z")) ExitAiwnios(85);
} Go; ExitAiwnios(0);
''')
    check("aot-run", ["-dc", "LoadIt.HC"], "VALUE_ARGS_OK")
    print(f"{a.backend} value-args={mode}: stage-0, HCRT, JIT, loaded AOT passed", flush=True)

for mode in (0, 1):
    if a.out:
        d = a.out.resolve() / f"{a.backend}-{mode}"
        d.mkdir(parents=True)
        run(d, mode)
    else:
        with tempfile.TemporaryDirectory(prefix="cir-value-args-") as name:
            run(Path(name), mode)
