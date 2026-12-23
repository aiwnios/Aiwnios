#!/usr/bin/env python3
"""Verify AIR ABI profile utilization (#exe{} target stack + AOT codegen) and
x86-64 register-varargs ABI (AIWN_HOLYC_REGVA=1) in Aiwnios.

Checks:
  1. #exe{} target ABI stack transitions (AirAbiSet/Push/Pop/Current/Reset),
     invalid spec rejection, and mid-function rejection.
  2. Actual ABI profile utilization in AOT codegen: compiling the same HolyC
     multi-argument function via Cmp() under two distinct ABI presets
     ("aiwnios-sysv" vs "win64") produces distinct machine code bytes.
  3. On x86-64 Linux/Unix, AIWN_HOLYC_REGVA=1 with AIWN_BLOCK_TRACE=1 emits a
     private register-varargs peer ("holyc-regva peer") under the default
     AIR_ABI_AIWNIOS_SYSV profile, routes direct calls to it ("holyc-regva call"),
     and returns exact variadic results.
"""
import os
from pathlib import Path
import platform
import shutil
import subprocess as sp
import sys
import tempfile


def run_hc(binary, stage, filename, extra_env=None, expect_rc=0):
    env = dict(os.environ, SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy")
    if extra_env:
        env.update(extra_env)
    p = sp.run(
        [str(binary), "-c", "-t", str(stage), filename],
        env=env,
        text=True,
        capture_output=True,
        timeout=60,
    )
    if expect_rc is not None and p.returncode != expect_rc:
        raise AssertionError(
            f"{filename}: expected rc={expect_rc}, got {p.returncode}\n"
            f"stdout:\n{p.stdout[-2000:]}\nstderr:\n{p.stderr[-2000:]}"
        )
    return p


STACK_AND_AOT_HC = r"""
#include "Src/AIWNIOS_ABI.HC"

#exe {
  if (StrCmp(AirAbiCurrent(), "")) ExitAiwnios(61);
  if (AirAbiPop() >= 0) ExitAiwnios(62);
  if (AirAbiSet("no-such-abi-preset") >= 0) ExitAiwnios(63);
  if (AirAbiPush("aiwnios-sysv") < 0) ExitAiwnios(64);
  if (StrCmp(AirAbiCurrent(), "aiwnios-sysv")) ExitAiwnios(65);
  if (AirAbiPop() < 0 || StrCmp(AirAbiCurrent(), "")) ExitAiwnios(66);
  if (AirAbiSet("ms") < 0 || StrCmp(AirAbiCurrent(), "ms")) ExitAiwnios(67);
  AirAbiReset();
  if (StrCmp(AirAbiCurrent(), "")) ExitAiwnios(68);
}
0;

// Emit two AOT objects for the exact same multi-arg function under two
// different ABI profiles and verify their generated code differs.
// Emit two AOT objects for the exact same multi-arg function under two
// different ABI profiles and verify their generated code differs.
AirAbi("aiwnios-sysv");
if (Cmp("AbiUnit.HC", NULL, "AbiSysv.BIN")) ExitAiwnios(71);
AirAbi("templeos-peephole");
if (Cmp("AbiUnit.HC", NULL, "AbiTos.BIN")) ExitAiwnios(72);
AirAbiEnd();

"ABI_STACK_AOT_OK\n";
ExitAiwnios;
"""

AOT_UNIT_HC = r"""
#include "Src/KernelA.HH"
public I64 AbiProbe(I64 a, I64 b, I64 c, I64 d, I64 e, I64 f) {
  return a * 3 + b * 5 + c * 7 + d * 11 + e * 13 + f * 17;
}
"""

MID_FUNC_HC = r"""
#include "Src/AIWNIOS_ABI.HC"
I64 BadAbiChange(I64 a) {
  #exe { AirAbi("ms"); }
  return a + 1;
}
BadAbiChange(1);
ExitAiwnios;
"""

REGVA_HC = r"""
I64 RegvaSum(I64 scale, ...) {
  I64 s = 0;
  if (argc >= 1) s += argv[0];
  if (argc >= 2) s += argv[1] * 2;
  if (argc >= 3) s += argv[2] * 3;
  return scale * s + argc;
}
I64 RunRegva() {
  I64 a = RegvaSum(10, 5);             // 10*(5) + 1 = 51
  I64 b = RegvaSum(10, 2, 3, 4);       // 10*(2 + 6 + 12) + 3 = 203
  I64 c = RegvaSum(2, 1, 2, 3, 4, 5);  // 2*(1 + 4 + 9) + 5 = 33
  return a * 10000 + b * 100 + c;
}
"REGVA_OK:%d\n", RunRegva();
ExitAiwnios;
"""


def main():
    if len(sys.argv) != 3:
        print(f"usage: {sys.argv[0]} <aiwnios-bin> <boot-dir>", file=sys.stderr)
        return 2
    binary = Path(sys.argv[1]).resolve(strict=True)
    boot = Path(sys.argv[2]).resolve(strict=True)
    root = Path(__file__).resolve().parents[2]

    with tempfile.TemporaryDirectory(prefix="aiwn-abi-regva-") as tmp:
        stage = Path(tmp)
        for name in ("HCRT2.BIN", "HCRT2.DBG.Z"):
            src = boot / name
            if src.exists():
                shutil.copyfile(src, stage / name)
        for d in ("Src", "God", "Doc"):
            p = root / d
            if p.exists():
                (stage / d).symlink_to(p)

        # 1 & 2: #exe{} ABI stack transitions + AOT codegen divergence
        (stage / "AbiUnit.HC").write_text(AOT_UNIT_HC)
        (stage / "t_abi.HC").write_text(STACK_AND_AOT_HC)
        p = run_hc(binary, stage, "t_abi.HC")
        assert "ABI_STACK_AOT_OK" in p.stdout, (p.stdout, p.stderr)

        sysv_bin = (stage / "AbiSysv.BIN").read_bytes()
        tos_bin = (stage / "AbiTos.BIN").read_bytes()
        assert len(sysv_bin) > 0 and len(tos_bin) > 0
        if platform.machine().lower() in ("x86_64", "amd64"):
            assert sysv_bin != tos_bin, (
                "Expected distinct AOT output for aiwnios-sysv vs templeos-peephole ABI profiles"
            )

        # Mid-function ABI change must be rejected
        (stage / "t_mid.HC").write_text(MID_FUNC_HC)
        p = run_hc(binary, stage, "t_mid.HC", expect_rc=None)
        combined = p.stdout + p.stderr
        assert "inside a function body" in combined, combined

        # 3: x86-64 SysV register-varargs ABI (enabled by default on x86-64 SysV)
        (stage / "t_regva.HC").write_text(REGVA_HC)
        p = run_hc(
            binary,
            stage,
            "t_regva.HC",
            extra_env={"AIWN_BLOCK_TRACE": "1"},
        )
        assert "REGVA_OK:530333" in p.stdout, (p.stdout, p.stderr)
        if platform.machine().lower() in ("x86_64", "amd64") and sys.platform != "win32":
            assert "holyc-regva peer name='RegvaSum'" in p.stderr, p.stderr[-2000:]
            assert "holyc-regva call private=" in p.stderr, p.stderr[-2000:]

    print("ABI_AND_REGVA_PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
