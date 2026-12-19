#!/usr/bin/env python3
"""Verify x86-64 Tier-2 direct JIT call dispatch and T0->T2 stub patching.

Requires a native Linux x86-64 aiwnios binary and objdump. Bootstraps a fresh
guest image so HCRT/global state is not inherited from an earlier run.
"""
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
args.add_argument("--timeout", type=int, default=120)
a = args.parse_args()
binary = a.binary.resolve(strict=True)
here = Path(__file__).resolve().parent
src = here.parent.parent

fixture = r'''
I64 HotArith(I64 a,I64 b,I64 c,I64 d,I64 e,I64 f) {
  I64 t0=a*8+b*8;
  I64 t1=(c+10)+20+d*11;
  I64 t2=e*13+f*17;
  return t0+t1+t2+(a^b)+(c^d)+(e^f);
}
U0 WarmHot() {
  I64 i, want=1*8+2*8+(3+10)+20+4*11+5*13+6*17+(1^2)+(3^4)+(5^6);
  for(i=0;i<400;i++) if(HotArith(1,2,3,4,5,6)!=want) ExitAiwnios(91);
}
WarmHot;
I64 Caller(I64 n) {
  I64 i,s=0;
  for(i=0;i<n;i++) s+=HotArith(1,2,3,4,5,6);
  return s;
}
U0 CheckTierDirect() {
  I64 i, s=0;
  for(i=0;i<64;i++) s+=Caller(16);
  if(s != 64*16*281) ExitAiwnios(92);
  CHashFun *fh=HashFind("HotArith",Fs->hash_table,HTT_FUN);
  CHashFun *fc=HashFind("Caller",Fs->hash_table,HTT_FUN);
  U8 *hc=NULL,*cc=NULL; I64 hsz=0,csz=0,hpg=0,cpg=0;
  I64 hlvl=CL_TierLookup(fh->exe_addr,&hc,&hsz,&hpg);
  I64 clvl=CL_TierLookup(fc->exe_addr,&cc,&csz,&cpg);
  if(hlvl!=2 || clvl!=2 || !hc || !cc || hsz<=0 || csz<=0)
    ExitAiwnios(93);
  FileWrite("hotcode.bin",hc,hsz);
  FileWrite("callercode.bin",cc,csz);
  FileWrite("stub.bin",fh->exe_addr,16);
  FileWrite("hotaddr.bin",&hc,8);
  FileWrite("calleraddr.bin",&cc,8);
  U8 *stub=fh->exe_addr;
  FileWrite("stubaddr.bin",&stub,8);
  ExitAiwnios(0);
}
CheckTierDirect;
'''

with tempfile.TemporaryDirectory(prefix="tier-direct-") as name:
    d = Path(name)
    env = dict(os.environ, SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy")
    shutil.copytree(src / "Src", d / "Src")
    for f in ("Doc", "God"):
        (d / f).symlink_to(src / f)

    def run(argv):
        p = sp.run([str(binary), *argv], cwd=d, env=env, stdout=sp.PIPE,
                   stderr=sp.STDOUT, timeout=a.timeout)
        if p.returncode or b"Errs:0" not in p.stdout:
            raise RuntimeError(f"{argv}: {p.returncode}\n{p.stdout[-1400:]!r}")

    run(["-db"])
    (d / "Check.HC").write_text(fixture)
    p = sp.run([str(binary), "-dc", "Check.HC"], cwd=d, env=env,
               stdout=sp.PIPE, stderr=sp.STDOUT, timeout=a.timeout)
    if p.returncode or not (d / "stub.bin").exists():
        raise RuntimeError(f"Check.HC: {p.returncode}\n{p.stdout[-1400:]!r}")

    hot_addr, = struct.unpack("<Q", (d / "hotaddr.bin").read_bytes())
    caller_addr, = struct.unpack("<Q", (d / "calleraddr.bin").read_bytes())
    stub_addr, = struct.unpack("<Q", (d / "stubaddr.bin").read_bytes())
    stub = (d / "stub.bin").read_bytes()
    assert stub[0] == 0xE9 and stub[5:8] == b"\x90\x90\x90", stub.hex()
    disp, = struct.unpack("<i", stub[1:5])
    assert stub_addr + 5 + disp == hot_addr, (
        hex(stub_addr), disp, hex(hot_addr))
    dis = sp.check_output(
        ["objdump", "-D", "-b", "binary", "-m", "i386:x86-64", "-Mintel",
         f"--adjust-vma={caller_addr}", str(d / "callercode.bin")], text=True)
    targets = [int(x, 16) for x in re.findall(r"\bcall\s+0x([0-9a-fA-F]+)", dis)]
    assert hot_addr in targets and stub_addr not in targets, (
        [hex(x) for x in targets], hex(hot_addr), hex(stub_addr))
    print("TIER_DIRECT_PASS: stub E9 rel32 -> T2 body; resolved caller -> T2 body")
