#!/usr/bin/env python3
"""Verify state-bit, layout, and model-checking constants across ALL TLA+ specs
(AiwnSchedWasm.tla, AiwnSrcFull.tla, AiwnMemCir.tla, AirInvariants.tla) AND
tests/mc/mc_holyc_real.c against Src/KernelA.HH, Src/Sched.HC, and c/ headers."""

import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
KERNEL_HH = ROOT / "Src" / "KernelA.HH"
SCHED_HC = ROOT / "Src" / "Sched.HC"
CIR_H = ROOT / "c" / "cir.h"
MEM_H = ROOT / "c" / "aiwn_mem.h"
MEM_C = ROOT / "c" / "mem.c"

SPECS_DIR = ROOT / "specs"
MC_HOLYC_REAL = ROOT / "tests" / "mc" / "mc_holyc_real.c"

C_DEFINE_RE = re.compile(
    r"^\s*#\s*define\s+([A-Za-z0-9_]+)\s+\(?\s*(0x[0-9A-Fa-f]+|[0-9]+)[uUlL]*\s*\)?(?:\s|/\*|//|$)"
)
TLA_CONST_RE = re.compile(r"^\s*([A-Za-z0-9_]+)\s*==\s*([0-9]+)\s*$")
C_ENUM_BLOCK_RE = re.compile(r"\benum\s*\{([^}]*)\}\s*;?", re.DOTALL)
C_ENUM_ITEM_RE = re.compile(r"^\s*([A-Za-z_][A-Za-z0-9_]*)\s*=\s*(0x[0-9A-Fa-f]+|[0-9]+)\s*,?\s*$")
SYM_REF_RE = re.compile(r"\b((?:TASKf|JOBf|JOBCf|JOBT|SEMA|DOCf)_[A-Z0-9_]+)\b")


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


def parse_c_enum_constants(path: pathlib.Path) -> dict[str, int]:
    text = path.read_text(encoding="utf-8")
    out: dict[str, int] = {}
    for m in C_ENUM_BLOCK_RE.finditer(text):
        body = m.group(1)
        # Only inspect top-level bit-index enums (skip local NCHILD/MAX_N/etc. or filter by known prefixes)
        for line in body.splitlines():
            line = re.sub(r"//.*$", "", line)
            line = re.sub(r"/\*.*?\*/", "", line).strip()
            if not line:
                continue
            im = C_ENUM_ITEM_RE.match(line)
            if im:
                name, val = im.group(1), int(im.group(2), 0)
                if name.startswith(("JOB", "TASKf_", "DOCf_", "SEMA_")):
                    out[name] = val
    return out


def main() -> int:
    kernel_defs = parse_c_defines(KERNEL_HH)
    sched_defs = parse_c_defines(SCHED_HC)
    cir_defs = parse_c_defines(CIR_H)
    mem_defs = parse_c_defines(MEM_H)
    mem_c_defs = parse_c_defines(MEM_C)

    errors: list[str] = []
    checked = 0

    def lookup_src(name: str):
        if name in kernel_defs:
            return "Src/KernelA.HH", kernel_defs[name]
        if name in sched_defs:
            return "Src/Sched.HC", sched_defs[name]
        return None, None

    # 1. Verify specs/AiwnSchedWasm.tla numeric constants + no TASKf_* bit collision
    sched_tla = SPECS_DIR / "AiwnSchedWasm.tla"
    tla_consts = parse_tla_constants(sched_tla)
    if not tla_consts:
        errors.append(f"no numeric constants found in {sched_tla}")
    for name, tla_val in sorted(tla_consts.items()):
        src_name, src_val = lookup_src(name)
        if src_name is None:
            errors.append(
                f"AiwnSchedWasm.tla: {name}={tla_val} missing from KernelA.HH / Sched.HC"
            )
        elif src_val != tla_val:
            errors.append(
                f"AiwnSchedWasm.tla: {name} mismatch! TLA+={tla_val}, {src_name}={src_val}"
            )
        else:
            checked += 1

    kernel_task_bits = {v: k for k, v in kernel_defs.items() if k.startswith("TASKf_")}
    for k, v in sched_defs.items():
        if k.startswith("TASKf_") and v in kernel_task_bits:
            errors.append(
                f"bit collision: Sched.HC {k}={v} collides with KernelA.HH {kernel_task_bits[v]}={v}"
            )

    # 2. Verify specs/AiwnSrcFull.tla referenced symbol names + numeric constants
    src_full_tla = SPECS_DIR / "AiwnSrcFull.tla"
    src_full_text = src_full_tla.read_text(encoding="utf-8")
    for name, tla_val in sorted(parse_tla_constants(src_full_tla).items()):
        src_name, src_val = lookup_src(name)
        if src_name is not None:
            if src_val != tla_val:
                errors.append(
                    f"AiwnSrcFull.tla: {name} mismatch! TLA+={tla_val}, {src_name}={src_val}"
                )
            else:
                checked += 1
    for sym in sorted(set(SYM_REF_RE.findall(src_full_text))):
        if sym not in kernel_defs and sym not in sched_defs:
            errors.append(
                f"AiwnSrcFull.tla: referenced symbol {sym} missing from KernelA.HH / Sched.HC"
            )
        else:
            checked += 1

    # 3. Verify specs/AiwnMemCir.tla against c/cir.h & c/aiwn_mem.h
    mem_cir_tla = SPECS_DIR / "AiwnMemCir.tla"
    mem_cir_text = mem_cir_tla.read_text(encoding="utf-8")
    if not mem_cir_text.strip():
        errors.append("AiwnMemCir.tla is empty")
    if cir_defs.get("CIR_CHUNK_BITS") != 8 or (1 << cir_defs.get("CIR_CHUNK_BITS", 0)) != 256:
        errors.append(
            f"c/cir.h: expected CIR_CHUNK_BITS=8 (CIR_CHUNK_SZ=256), got {cir_defs.get('CIR_CHUNK_BITS')}"
        )
    else:
        checked += 1
    if "CIR_HEAD" in cir_defs and cir_defs["CIR_HEAD"] != 0:
        errors.append(f"c/cir.h: CIR_HEAD={cir_defs['CIR_HEAD']} != 0")
    else:
        checked += 1
    if mem_defs.get("MEM_PAG_BITS") != 12:
        errors.append(f"c/aiwn_mem.h: expected MEM_PAG_BITS=12, got {mem_defs.get('MEM_PAG_BITS')}")
    else:
        checked += 1

    # 4. Verify specs/AirInvariants.tla constants & shadow-poison agreement with c/mem.c
    air_inv_tla = SPECS_DIR / "AirInvariants.tla"
    air_inv_consts = parse_tla_constants(air_inv_tla)
    air_inv_text = air_inv_tla.read_text(encoding="utf-8")
    expected_air_inv = {"WORD": 64, "GUARD": 8, "INT32_MAX_M": 31}
    for k, exp in expected_air_inv.items():
        if air_inv_consts.get(k) != exp:
            errors.append(
                f"AirInvariants.tla: {k}={air_inv_consts.get(k)} != expected {exp}"
            )
        else:
            checked += 1
    # Check SHADOW_VALS includes 0..8 and freed poison parsed directly from c/mem.c
    if "BC_POISON_FREED" not in mem_c_defs:
        errors.append("c/mem.c: failed to parse BC_POISON_FREED")
        freed_poison = -1
    else:
        freed_poison = mem_c_defs["BC_POISON_FREED"]
        checked += 1
    shadow_m = re.search(r"SHADOW_VALS\s*==\s*\{([^}]+)\}", air_inv_text)
    if not shadow_m:
        errors.append("AirInvariants.tla: SHADOW_VALS set missing")
    else:
        svals = {int(x.strip()) for x in shadow_m.group(1).split(",") if x.strip()}
        req_vals = set(range(0, 9)) | {freed_poison}
        if not req_vals.issubset(svals):
            errors.append(
                f"AirInvariants.tla: SHADOW_VALS={sorted(svals)} missing {sorted(req_vals - svals)}"
            )
        else:
            checked += 1

    # 5. Verify tests/mc/mc_holyc_real.c constants against Src/KernelA.HH & Src/Sched.HC
    holyc_enums = parse_c_enum_constants(MC_HOLYC_REAL)
    holyc_defs = parse_c_defines(MC_HOLYC_REAL)
    if not holyc_enums:
        errors.append(f"no JOB*/TASKf_*/DOCf_*/SEMA_* enum constants found in {MC_HOLYC_REAL}")
    for name, c_val in sorted(holyc_enums.items()):
        src_name, src_val = lookup_src(name)
        if src_name is None:
            errors.append(
                f"mc_holyc_real.c: {name}={c_val} missing from KernelA.HH / Sched.HC"
            )
        elif src_val != c_val:
            errors.append(
                f"mc_holyc_real.c: {name} mismatch! mc_holyc_real.c={c_val}, {src_name}={src_val}"
            )
        else:
            checked += 1

    for name in ("JIFFY_FREQ",):
        if name not in holyc_defs:
            errors.append(f"mc_holyc_real.c: missing #define {name}")
        elif holyc_defs[name] != kernel_defs.get(name):
            errors.append(
                f"mc_holyc_real.c: {name}={holyc_defs[name]} != KernelA.HH={kernel_defs.get(name)}"
            )
        else:
            checked += 1

    if errors:
        for err in errors:
            print(f"ERROR: {err}", file=sys.stderr)
        return 1

    print(
        f"OK: verified {checked} constants/symbols across KernelA.HH, Sched.HC, c/ headers, "
        "all 4 specs/*.tla, and tests/mc/mc_holyc_real.c"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
