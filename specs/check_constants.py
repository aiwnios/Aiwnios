#!/usr/bin/env python3
"""Verify that state-bit constants in specs/AiwnSchedWasm.tla match Src/KernelA.HH
and Src/Sched.HC."""

import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
KERNEL_HH = ROOT / "Src" / "KernelA.HH"
SCHED_HC = ROOT / "Src" / "Sched.HC"
TLA_SPEC = ROOT / "specs" / "AiwnSchedWasm.tla"

C_DEFINE_RE = re.compile(r"^\s*#\s*define\s+([A-Za-z0-9_]+)\s+([0-9]+|0x[0-9A-Fa-f]+)\b")
TLA_CONST_RE = re.compile(r"^\s*([A-Za-z0-9_]+)\s*==\s*([0-9]+)\s*$")


def parse_c_defines(path: pathlib.Path) -> dict[str, int]:
    out: dict[str, int] = {}
    with path.open("rb") as f:
        for raw in f:
            line = raw.decode("latin1")
            m = C_DEFINE_RE.match(line)
            if m:
                out[m.group(1)] = int(m.group(2), 0)
    return out


def parse_tla_constants(path: pathlib.Path) -> dict[str, int]:
    out: dict[str, int] = {}
    with path.open("r", encoding="utf-8") as f:
        for line in f:
            m = TLA_CONST_RE.match(line)
            if m:
                out[m.group(1)] = int(m.group(2), 10)
    return out


def main() -> int:
    kernel_defs = parse_c_defines(KERNEL_HH)
    sched_defs = parse_c_defines(SCHED_HC)
    tla_consts = parse_tla_constants(TLA_SPEC)

    if not tla_consts:
        print(f"ERROR: no numeric constants found in {TLA_SPEC}", file=sys.stderr)
        return 1

    # Check every numeric constant in the TLA+ spec against KernelA.HH / Sched.HC.
    checked = 0
    errors = []
    for name, tla_val in sorted(tla_consts.items()):
        if name in kernel_defs:
            src_name, src_val = "Src/KernelA.HH", kernel_defs[name]
        elif name in sched_defs:
            src_name, src_val = "Src/Sched.HC", sched_defs[name]
        else:
            errors.append(f"{name}: present in TLA+ ({tla_val}) but missing from KernelA.HH / Sched.HC")
            continue

        if src_val != tla_val:
            errors.append(f"{name}: mismatch! TLA+={tla_val}, {src_name}={src_val}")
        else:
            checked += 1

    # Ensure WASM-specific TASKf_* bits in Sched.HC do not collide with KernelA.HH TASKf_* bits.
    kernel_task_bits = {
        v: k for k, v in kernel_defs.items() if k.startswith("TASKf_")
    }
    for k, v in sched_defs.items():
        if k.startswith("TASKf_") and v in kernel_task_bits:
            errors.append(
                f"bit collision: Sched.HC {k}={v} collides with KernelA.HH {kernel_task_bits[v]}={v}"
            )

    if errors:
        for err in errors:
            print(f"ERROR: {err}", file=sys.stderr)
        return 1

    print(f"OK: verified {checked} state-bit constants across KernelA.HH, Sched.HC, and AiwnSchedWasm.tla")
    return 0


if __name__ == "__main__":
    sys.exit(main())
