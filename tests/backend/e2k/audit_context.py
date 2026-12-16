#!/usr/bin/env python3
"""Check an unstripped dynamic e2k executable and optional runtime evidence.

Static checks cover the main ELF, not its DSOs or runtime-generated code.
Dynamic checks cover observed *ordinary* Linux syscalls, not fast traps.
Use strace -f -n -o trace on an e2k machine or the MCST QEMU plugin. Never
feed x86 host strace output for an emulated run to this target-ABI checker.
"""
import argparse
from collections import Counter
import os
import re
import subprocess
import sys

# MCST Linux UAPI asm/unistd.h, asm/e2k_syswork.h (e2k64 trap 3).
FORBIDDEN = {
    226: "e2k_sigsetjmp", 227: "e2k_longjmp", 230: "e2k_longjmp2",
    252: "set_backtrace", 253: "get_backtrace", 254: "access_hw_stacks",
    # The e2k port must not enter the platform's binary translation services.
    260: "el_binary",
    369: "setcontext", 370: "makecontext", 371: "swapcontext", 372: "freecontext",
}
# syswork(FLUSH_CMD_CACHES) is permitted; unknown kinds require review.
CACHE_FLUSH = 8
API = re.compile(
    r"_*(?:libc_)?(?:(?:sig)?(?:set|long)jmp(?:2|_chk)?|"
    r"(?:get|set|make|swap|free)context(?:_e2k)?|(?:get|set)_backtrace|"
    r"backtrace(?:_symbols(?:_fd)?)?|access_hw_stacks|(?:sys_)?el_binary|"
    r"(?:fast_sys_)?(?:getcontext|set_return)|pthread_(?:exit|cancel)|"
    r"Unwind_\w+|e2k_(?:sigsetjmp|longjmp2?))$"
)
CHAIN = re.compile(r"%(?:pcs(?:p|htp)|ps(?:p|htp)|cr[01])(?:[._]|\b)", re.I)
CALL = re.compile(r"call\s+%ctpr([1-3]),\s*wbs\s*=\s*(0x[0-9a-f]+|[0-9]+)$")
# strace -n or -f -n -o. Require numeric syscall IDs even if the kernel or
# strace version renders unsupported entries as syscall_0x... .
STRACE = re.compile(r"\s*(?:(?:(\d+)|\[pid\s+(\d+)\])\s+)?\[\s*(\d+)\]\s+(.+)")
RESUMED = re.compile(r"<\.\.\. (\w+) resumed>")
RESULT = re.compile(r"\)\s+=\s+(\S+)")
SPAWN = {"clone", "clone3", "fork", "vfork"}


def require(ok, message):
    if not ok:
        raise ValueError(message)


def check_native_elf(elf):
    with open(elf, "rb") as f:
        ident = f.read(64)
    require(len(ident) == 64 and ident[:7] == b"\x7fELF\x02\x01\x01"
            and int.from_bytes(ident[18:20], "little") == 175,
            "expected native little-endian e2k64 ELF (no x86 translation)")


def check_binary(elf, prefix):
    check_native_elf(elf)
    env = dict(os.environ, LC_ALL="C")
    symbols = subprocess.check_output([prefix + "nm", "-S", elf], text=True, env=env)
    start = end = None
    blocked = set()
    for line in symbols.splitlines():
        fields = line.split()
        if len(fields) < 2:
            continue
        name = fields[-1].split("@")[0]
        if API.fullmatch(name):
            blocked.add(name)
        if name == "air_e2k_gateway" and len(fields) == 4:
            start = int(fields[0], 16)
            end = start + int(fields[1], 16)
    require(start is not None and end > start, "need unstripped air_e2k_gateway with size")
    function = ""
    addr = -1
    gates = []
    returns = 0
    target_ok = False
    require(start % 4096 == 0 and end - start <= 0xdc0, "unsafe gateway placement")
    with subprocess.Popen([prefix + "objdump", "-d", elf], text=True, env=env,
                          stdout=subprocess.PIPE) as process:
        for line in process.stdout:
            op = line.strip()
            if not op:
                continue
            if not target_ok and "file format elf64-e2k" in op:
                target_ok = True
            if op.endswith(">:"):
                function = op.split("<", 1)[-1][:-2]
                continue
            if op.endswith(":") and re.fullmatch(r"[a-f\d]+:", op):
                addr = int(op[:-1], 16)
                continue
            # Explicit trap instructions anywhere in a dynamically linked
            # program need review. The syscall() wrapper lives in libc.
            if (("%p" in op or "%cr" in op) and CHAIN.search(op)) or op.startswith("sdisp "):
                blocked.add(f"{function}: {op}")
            if not start <= addr < end:
                continue
            if re.match(r"call\b", op):
                match = CALL.fullmatch(op)
                if not match or function != "air_e2k_native_thunk":
                    blocked.add(f"unexpected call in {function}: {op}")
                else:
                    gates.append((int(match[1]), int(match[2], 0)))
            if re.match(r"return\b", op):
                returns += 1
                if op != "return %ctpr3" or function not in (
                        "air_e2k_guest_leave", "air_e2k_native_thunk", "air_e2k_guest_longjmp"):
                    blocked.add(f"unexpected return in {function}: {op}")
        require(not process.wait(), "objdump failed")
    require(target_ok, "not an e2k64 ELF or unsupported objdump format")
    require(not blocked, "forbidden or unreviewed host path: " + "; ".join(sorted(blocked)))
    require(gates in ([(1, 8), (2, 8)], [(2, 12), (1, 8), (2, 8)]) and returns == 3,
            f"gateway shape changed: CTPRs={gates}, native returns={returns}")
    print(f"PASS main ELF: {end-start} gateway bytes, native call sites={len(gates)}, "
          f"native return sites={returns}, no direct context APIs, SDISP or chain access")


def check_records(calls, work):
    for nr, name in FORBIDDEN.items():
        require(not calls[nr], f"forbidden {name} (e2k syscall {nr}) x{calls[nr]}")
    require(calls[228] == sum(work.values()), "missing syswork operation IDs")
    for op in work:
        require(op == CACHE_FLUSH, f"unreviewed e2k_syswork({op})")
    require(calls[1] or calls[300], "missing e2k exit or exit_group; wrong ABI or partial log")
    print(f"PASS ordinary e2k syscalls: total={sum(calls.values())}, "
          f"unique={len(+calls)}, cache flushes={calls[228]}, forbidden=0")


def check_plugin(lines):
    calls, work = Counter(), Counter()
    end = False
    for line in lines:
        if "air-e2k-audit " not in line:
            continue
        match = re.fullmatch(r"air-e2k-audit (nr|syswork|end) (\d+) (\d+)", line.strip())
        require(match and not end, "malformed or concatenated plugin report")
        kind, key, value = match[1], int(match[2]), int(match[3])
        if kind == "end":
            require(key == sum(calls.values()) and not value, "partial or unknown plugin records")
            end = True
        else:
            (calls if kind == "nr" else work)[key] += value
    require(end, "incomplete plugin log")
    check_records(calls, work)


def check_strace(lines):
    calls, work = Counter(), Counter()
    # strace -f interleaves threads. A child can run and even exit before
    # the parent's clone resumes. Reconcile TIDs only at EOF, not per line.
    expected, ended = set(), set()
    last, pending = {}, {}
    for i, line in enumerate(lines, 1):
        m = STRACE.fullmatch(line.rstrip())
        require(m, f"unrecognised trace line {i}; use native strace -f -n -o")
        # A trace without -f has no TID prefix. It can prove a single
        # thread only: a successful clone still needs a matching child.
        tid, nr, op = int(m[1] or m[2] or 0), int(m[3]), m[4]
        if not expected:
            expected.add(tid)
        require(tid not in ended, f"record after TID exit at line {i}")
        if re.fullmatch(r"\+\+\+ exited with \d+ \+\+\+", op):
            # exit_group may kill a worker in its last syscall (e.g. futex).
            # Its marker repeats that number, not necessarily exit_group.
            require(tid not in pending and last.get(tid) == nr,
                    f"unmatched TID exit at line {i}")
            ended.add(tid)
            continue
        if re.fullmatch(r"--- SIG\w+(?: .*)? ---", op):
            last.setdefault(tid, nr)
            continue
        resumed = RESUMED.match(op)
        if resumed:
            name = resumed[1]
            require(pending.pop(tid, None) == (nr, name),
                    f"unmatched syscall resume at line {i}")
        else:
            call = re.match(r"(\w+)\((.*)", op)
            require(call and tid not in pending, f"unexpected syscall at line {i}")
            name, args = call[1], call[2]
            last[tid] = nr
            if op.endswith("<unfinished ...>"):
                pending[tid] = (nr, name)
        if tid not in pending:
            result = RESULT.search(op)
            require(result, f"missing syscall result at line {i}")
            if name in SPAWN and re.fullmatch(r"[1-9]\d*", result[1]):
                child = int(result[1])
                require(child not in expected, f"duplicate child TID at line {i}")
                expected.add(child)
        # Count once, on entry. The resumed line never starts a new call.
        if resumed:
            continue
        require(not API.fullmatch(name), f"forbidden traced API: {name}")
        if nr in (1, 300) or name in ("exit", "exit_group"):
            require(nr == {"exit": 1, "exit_group": 300}.get(name), "not an e2k syscall trace")
        calls[nr] += 1
        if nr == 228:
            op = args.split(",", 1)[0].strip()
            work[CACHE_FLUSH if op == "FLUSH_CMD_CACHES" else int(op, 0)] += 1
    require(not pending, "unfinished syscall at end of native strace log")
    require(ended and ended == expected == set(last),
            "incomplete native strace log: TID starts and exits differ")
    check_records(calls, work)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", nargs="?")
    parser.add_argument("--trace-only", action="store_true",
                        help="audit a dependency-only control such as test_x11_context.c")
    parser.add_argument("--prefix", default="", help="e.g. /opt/bin/e2k-linux-")
    parser.add_argument("--strace", help="native e2k strace -f -n -o output")
    parser.add_argument("--plugin", help="stderr from MCST QEMU with context_plugin.c")
    args = parser.parse_args()
    if args.trace_only:
        if args.elf or not (args.strace or args.plugin):
            parser.error("--trace-only requires a trace and no ELF")
        print("Dependency trace only: no main ELF checked")
    elif not args.elf:
        parser.error("provide a matching unstripped ELF or specify --trace-only")
    else:
        check_binary(args.elf, args.prefix)
    for path, check in ((args.plugin, check_plugin), (args.strace, check_strace)):
        if path:
            with open(path, encoding="utf-8", errors="replace") as log:
                check(log)


if __name__ == "__main__":
    try:
        main()
    except (ValueError, OSError, subprocess.SubprocessError) as error:
        sys.exit(f"FAIL: {error}")
