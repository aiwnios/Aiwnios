#!/usr/bin/env python3
"""Check E2K `-a` bounds-checker instrumentation, AiwnBoundsFail, and backtraces.

Run after -db: python3 check_bounds.py /path/to/aiwnios --hcrt /path/to/HCRT2.BIN
Optional AIWN_TEST_RUNNER supplies a command prefix for cross-toolchain testing.
"""
import argparse
import os
from pathlib import Path
import re
import resource
import shlex
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[3]

JIT_SOURCE = r"""
U0 TestClean() {
  U8 *p = MAlloc(5);
  I64 i;
  for (i = 0; i < 5; i++)
    p[i] = i + 1;
  U8 *q = MAlloc(16);
  (q + 6)(U32 *)[0] = 0x12345678;
  "CLEAN_OK:%d,%x\n", p[4], (q + 6)(U32 *)[0];
  Free(p);
  Free(q);
}

U0 LeafTailOOB(U8 *p) {
  p[5] = 99;
}

U0 MiddleFrame(U8 *p) {
  U0 (*leaf)(U8 *);
  leaf = &LeafTailOOB;
  (*leaf)(p);
}

U0 OuterFrame() {
  U8 *p = MAlloc(5);
  U0 (*mid)(U8 *);
  mid = &MiddleFrame;
  (*mid)(p);
  Free(p);
}

U0 TestCrossOOB() {
  U8 *p = MAlloc(5);
  (p + 3)(U32 *)[0] = 0x11223344;
  Free(p);
}

U0 TestUAF() {
  U8 *p = MAlloc(16);
  Free(p);
  p[0] = 77;
}

"ADDRS:%X,%X,%X\n", &LeafTailOOB, &MiddleFrame, &OuterFrame;
TestClean;
"---TAIL_OOB---\n";
OuterFrame;
"---CROSS_OOB---\n";
TestCrossOOB;
"---UAF---\n";
TestUAF;
"---UF_LEAF---\n";
Uf("LeafTailOOB");
"BOUNDS_JIT_DONE\n";
ExitAiwnios(0);
"""

AOT_MODULE = r"""#include "Src/KernelA.HH"
U8 *AotAllocBuf(I64 n) {
  U8 *p = MAlloc(n);
  I64 i;
  for (i = 0; i < n; i++)
    p[i] = i + 10;
  return p;
}
U0 AotFreeBuf(U8 *p) {
  Free(p);
}
U0 AotCallJit(U8 *p, U0 (*cb)(U8 *)) {
  (*cb)(p);
}
U0 AotFreeAndCallUaf(I64 n, U0 (*cb)(U8 *)) {
  U8 *f = MAlloc(n);
  Free(f);
  (*cb)(f);
}
U8 *b = AotAllocBuf(8);
if (b[0] != 10 || b[7] != 17)
  ExitAiwnios(91);
AotFreeBuf(b);
"AOT_BOUNDS_OK\n";
"""

AOT_AFTER = r"""
extern U8 *AotAllocBuf(I64 n);
extern U0 AotFreeBuf(U8 *p);
extern U0 AotCallJit(U8 *p, U0 (*cb)(U8 *));
extern U0 AotFreeAndCallUaf(I64 n, U0 (*cb)(U8 *));

U0 JitWriteTail(U8 *p) {
  p[5] = 42;
}

U0 JitWriteUaf(U8 *p) {
  p[0] = 55;
}

"AOT_ADDRS:%X,%X,%X,%X\n", &JitWriteTail, &JitWriteUaf, &AotCallJit, &AotFreeAndCallUaf;
U8 *a = AotAllocBuf(5);
"---AOT_TAIL---\n";
AotCallJit(a, &JitWriteTail);
AotFreeBuf(a);

"---AOT_UAF---\n";
AotFreeAndCallUaf(16, &JitWriteUaf);
"BOUNDS_AOT_DONE\n";
"""

AOT_RUN = 'if (!Load("BoundsMod.BIN"))\n  ExitAiwnios(92);\nExeFile("bounds_aot_after.HC");\nExitAiwnios(0);\n'

FRAME_RE = re.compile(r"^\s+#(\d+) 0x([0-9a-fA-F]+) \(([^)]+)\)\s*$", re.M)


def check(ok, message, text=""):
    if not ok:
        raise SystemExit(f"{message}\n{text[-2500:]}")


def require(text, *tokens):
    for token in tokens:
        check(token in text, f"missing {token!r}", text)


def require_re(text, pattern):
    m = re.search(pattern, text, re.M)
    check(m is not None, f"missing pattern {pattern!r}", text)
    return m


def section(text, start_marker, end_marker):
    require(text, start_marker, end_marker)
    return text.split(start_marker, 1)[1].split(end_marker, 1)[0]


def frames(text):
    return [(int(idx), int(pc, 16), sym) for idx, pc, sym in FRAME_RE.findall(text)]


def check_in_fn(pc, fn_base, label, text):
    check(fn_base <= pc < fn_base + 0x2000,
          f"{label} pc=0x{pc:x} not inside [0x{fn_base:x}, 0x{fn_base + 0x2000:x})",
          text)


def check_jit(out):
    addr_m = require_re(out, r"^ADDRS:([0-9a-fA-F]+),([0-9a-fA-F]+),([0-9a-fA-F]+)\s*$")
    leaf_addr, mid_addr, outer_addr = (int(g, 16) for g in addr_m.groups())

    clean = out.split("---TAIL_OOB---\n", 1)[0]
    require_re(clean, r"^CLEAN_OK:5,12345678\s*$")
    check("AIWN BOUNDS:" not in clean, "unexpected bounds error in TestClean", clean)

    tail = section(out, "---TAIL_OOB---\n", "---CROSS_OOB---\n")
    hdr = require_re(
        tail,
        r"AIWN BOUNDS: heap-buffer-overflow at 0x[0-9a-fA-F]+ "
        r"\(width=1, bad_off=\+0, shadow=0x05\) in [^ ]+ \(0x([0-9a-fA-F]+)\)",
    )
    bt = frames(tail)
    check(len(bt) >= 4 and [f[0] for f in bt[:4]] == [0, 1, 2, 3],
          f"expected #0..#3 backtrace in TAIL_OOB, got {bt}", tail)
    check(bt[0][1] == int(hdr.group(1), 16),
          f"#0 pc 0x{bt[0][1]:x} != faulting ra 0x{int(hdr.group(1), 16):x}", tail)
    check_in_fn(bt[0][1], leaf_addr, "LeafTailOOB", tail)
    check_in_fn(bt[1][1], mid_addr, "MiddleFrame", tail)
    check_in_fn(bt[2][1], outer_addr, "OuterFrame", tail)
    check(any(sym in ("ExeCmdLine", "CmdLine", "CallPooPoo") for _, _, sym in bt),
          f"missing HCRT host caller in backtrace {bt}", tail)

    cross = section(out, "---CROSS_OOB---\n", "---UAF---\n")
    require_re(
        cross,
        r"AIWN BOUNDS: heap-buffer-overflow at 0x[0-9a-fA-F]+ "
        r"\(width=4, bad_off=\+2, shadow=0x05\) in [^ ]+ \(0x[0-9a-fA-F]+\)",
    )
    check(len(frames(cross)) >= 2, "expected multi-frame backtrace in CROSS_OOB", cross)

    uaf = section(out, "---UAF---\n", "---UF_LEAF---\n")
    require_re(
        uaf,
        r"AIWN BOUNDS: heap-use-after-free at 0x[0-9a-fA-F]+ "
        r"\(width=1, bad_off=\+0, shadow=0xfd\) in [^ ]+ \(0x[0-9a-fA-F]+\)",
    )
    check(len(frames(uaf)) >= 2, "expected multi-frame backtrace in UAF", uaf)

    uf_leaf = section(out, "---UF_LEAF---\n", "BOUNDS_JIT_DONE\n")
    require_re(uf_leaf, r"<__air_e2k_bounds_fail(?:@slot)?>")
    print("PASS: E2K JIT -a bounds checks, AIR_BOUNDS_CHECK emission, and multi-frame backtraces", flush=True)


def check_aot(out):
    require_re(out, r"^AOT_BOUNDS_OK\s*$")
    addr_m = require_re(out, r"^AOT_ADDRS:([0-9a-fA-F]+),([0-9a-fA-F]+),([0-9a-fA-F]+),([0-9a-fA-F]+)\s*$")
    jit_tail, jit_uaf, aot_call, aot_uaf = (int(g, 16) for g in addr_m.groups())

    tail = section(out, "---AOT_TAIL---\n", "---AOT_UAF---\n")
    require_re(
        tail,
        r"AIWN BOUNDS: heap-buffer-overflow at 0x[0-9a-fA-F]+ "
        r"\(width=1, bad_off=\+0, shadow=0x05\) in [^ ]+ \(0x[0-9a-fA-F]+\)",
    )
    bt_tail = frames(tail)
    check(len(bt_tail) >= 3 and [f[0] for f in bt_tail[:3]] == [0, 1, 2],
          f"expected #0..#2 backtrace in AOT_TAIL, got {bt_tail}", tail)
    check_in_fn(bt_tail[0][1], jit_tail, "JitWriteTail", tail)
    check_in_fn(bt_tail[1][1], aot_call, "AotCallJit", tail)

    uaf = section(out, "---AOT_UAF---\n", "BOUNDS_AOT_DONE\n")
    require_re(
        uaf,
        r"AIWN BOUNDS: heap-use-after-free at 0x[0-9a-fA-F]+ "
        r"\(width=1, bad_off=\+0, shadow=0xfd\) in [^ ]+ \(0x[0-9a-fA-F]+\)",
    )
    bt_uaf = frames(uaf)
    check(len(bt_uaf) >= 3 and [f[0] for f in bt_uaf[:3]] == [0, 1, 2],
          f"expected #0..#2 backtrace in AOT_UAF, got {bt_uaf}", uaf)
    check_in_fn(bt_uaf[0][1], jit_uaf, "JitWriteUaf", uaf)
    check_in_fn(bt_uaf[1][1], aot_uaf, "AotFreeAndCallUaf", uaf)
    print("PASS: E2K AOT+JIT -a shadow-arena bounds checks and cross-module backtraces", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("--hcrt", type=Path, required=True)
    args = parser.parse_args()
    command = [*shlex.split(os.environ.get("AIWN_TEST_RUNNER", "")),
               str(args.binary.resolve(strict=True)), "-a", "-dFc"]
    env = dict(os.environ, AIWN_BLOCK_STRICT="1", AIWN_BLOCK_BACKEND="1",
               SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy")
    for key in ("AIWN_BOOT_OVERRIDE", "AIWN_DUMP_IR", "AIWN_DUMP_IR_FN"):
        env.pop(key, None)
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    with tempfile.TemporaryDirectory(prefix="aiwn-e2k-bounds-") as work:
        where = Path(work)
        hcrt = args.hcrt.resolve(strict=True)
        shutil.copyfile(hcrt, where / hcrt.name)
        dbg = hcrt.with_name("HCRT2.DBG.Z")
        if dbg.is_file():
            shutil.copyfile(dbg, where / dbg.name)
        shutil.copytree(ROOT / "Src", where / "Src",
                        ignore=shutil.ignore_patterns("STAGE1.HC", "*.BIN", "*.BIN.Z"))
        for name in ("Doc", "God"):
            if (ROOT / name).is_dir():
                (where / name).symlink_to(ROOT / name, target_is_directory=True)

        def run(name, source):
            (where / name).write_text(source)
            result = subprocess.run([*command, name], cwd=where, env=env, timeout=300,
                                    stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                    text=True, errors="replace")
            check(result.returncode == 0 and not any(s in result.stdout for s in
                  ("ERROR:", "Unresolved Reference:", "AIR backend:", "ERR:")),
                  f"{name} status={result.returncode}", result.stdout)
            return result.stdout

        check_jit(run("bounds_jit.HC", JIT_SOURCE))
        (where / "BoundsMod.HC").write_text(AOT_MODULE)
        require(run("BuildBoundsMod.HC",
                    'if (Cmp("BoundsMod.HC",NULL,"BoundsMod.BIN")) '
                    'ExitAiwnios(90);\nExitAiwnios(0);\n'),
                "Errs:0")
        (where / "bounds_aot_after.HC").write_text(AOT_AFTER)
        check_aot(run("bounds_aot_run.HC", AOT_RUN))


if __name__ == "__main__":
    main()
