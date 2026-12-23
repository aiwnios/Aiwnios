#!/usr/bin/env python3
"""Generate the x86-64 opcode table used by the HolyC assembler/disassembler.

Source of truth is Src/X64_ops.csv (one row per encoding variant).  The
`extract` subcommand builds that CSV from the legacy AO(...) calls that used
to live in Src/UAsmX64.HC; `generate` emits Src/X64Opcodes.HC, a declarative
HolyC table that both UAsmX64.HC (disassembler) and AsmX64.HC (assembler)
consume.  Generated output is committed, like Src/ArmImmTab.HC.

Usage:
  tools/gen_x64_opcodes.py extract   # rebuild CSV from the old AO table
  tools/gen_x64_opcodes.py generate  # regenerate Src/X64Opcodes.HC from CSV
"""
import argparse
import csv
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SRC = ROOT / "Src"
CSV = SRC / "X64_ops.csv"
EXTRA = SRC / "X64_ops_extra.csv"
OUT = SRC / "X64Opcodes.HC"

FIELDS = [
    "name", "aliases", "pf", "_0f", "po", "so", "flags", "mode",
    "op0", "op1", "op2", "op3", "vex", "vex_pp", "vex_w", "addi_reg", "source",
]

# The legacy table used suffixed names to dodge an arity check when a
# mnemonic had both a string form (arity 0/1) and a SIMD form (arity 2/3).
# The hash/parse name must stay distinct, but disassembly should print the
# canonical mnemonic.  See X86OPC_DISPLAY in UAsmX64.HC.
DISPLAY_NAMES = {
    "MOVSD2": "MOVSD",
    "CMPSD2": "CMPSD",
    "CMPSS2": "CMPSS",
    "IMUL2": "IMUL",
    "IMUL3": "IMUL",
    "VPERMQ2": "VPERMQ",
    "VPERMPD2": "VPERMPD",
}
DISPLAY_NAMES.update({("V" + k): ("V" + v) for k, v in DISPLAY_NAMES.items()
                      if not k.startswith("V")})

FLAG_NAMES = {
    "X86_OPCF_MODRM": "MODRM",
    "X86_OPCF_ADD_REG": "ADD_REG",
    "X86_OPCF_REXW": "REXW",
    "X86_OPCF_REX": "REX",
}

# Operand kinds that carry a second vararg (register number / EXT group).
VALUE_OPS = {
    "X86_OPERAND_EXT",
    "X86_OPERAND_CONST_R8", "X86_OPERAND_CONST_R16",
    "X86_OPERAND_CONST_R32", "X86_OPERAND_CONST_R64",
    "X86_OPERAND_CONST_Rx", "X86_OPERAND_CONST_IMM",
}
OPERAND_NAMES = {
    "X86_OPERAND_R8": "R8", "X86_OPERAND_RM8": "RM8",
    "X86_OPERAND_R16": "R16", "X86_OPERAND_RM16": "RM16",
    "X86_OPERAND_R32": "R32", "X86_OPERAND_RM32": "RM32",
    "X86_OPERAND_R64": "R64", "X86_OPERAND_RM64": "RM64",
    "X86_OPERAND_IMM8": "IMM8", "X86_OPERAND_IMM16": "IMM16",
    "X86_OPERAND_IMM32": "IMM32", "X86_OPERAND_IMM64": "IMM64",
    "X86_OPERAND_CONST_R8": "CONST_R8", "X86_OPERAND_CONST_R16": "CONST_R16",
    "X86_OPERAND_CONST_R32": "CONST_R32", "X86_OPERAND_CONST_R64": "CONST_R64",
    "X86_OPERAND_RMx": "RMx", "X86_OPERAND_Rx": "Rx",
    "X86_OPERAND_EXT": "EXT", "X86_OPERAND_CONST_IMM": "CONST_IMM",
    "X86_OPERAND_IMMx": "IMMx", "X86_OPERAND_CONST_Rx": "CONST_Rx",
    "X86_OPERAND_RXMM": "RXMM", "X86_OPERAND_RMXMM": "RMXMM",
    "X86_OPERAND_RMXMM128": "RMXMM128", "X86_OPERAND_RMXMM64": "RMXMM64",
    "X86_OPERAND_RMXMM32": "RMXMM32", "X86_OPERAND_RMM": "RMM",
    "X86_OPERAND_RMMM": "RMMM", "X86_OPERAND_REL8": "REL8",
    "X86_OPERAND_REL32": "REL32", "X86_OPERAND_M8": "M8",
    "X86_OPERAND_M16": "M16", "X86_OPERAND_M32": "M32",
    "X86_OPERAND_M64": "M64", "X86_OPERAND_ST0": "ST0",
    "X86_OPERAND_STi": "STi", "X86_OPERAND_FRM32": "FRM32",
    "X86_OPERAND_FRM64": "FRM64", "X86_OPERAND_FR": "FR",
    "X86_OPERAND_Mx": "Mx", "X86_OPERAND_SREG": "SREG",
    "X86_OPERAND_MOFF8": "MOFF8", "X86_OPERAND_MOFFx": "MOFFx",
    "X86_OPERAND_RMMM64": "RMMM64", "X86_OPERAND_M128": "M128",
}
REG_NAMES = {f"REG_R{i}": str(i) for i in range(16)}
REG_NAMES.update({"REG_RAX": "0", "REG_RCX": "1", "REG_RDX": "2",
                  "REG_RBX": "3", "REG_RSP": "4", "REG_RBP": "5",
                  "REG_RSI": "6", "REG_RDI": "7"})
REG_NAMES.update({f"REG_XMM{i}": str(i) for i in range(16)})
REG_NAMES.update({f"REG_ST{i}": str(i) for i in range(8)})

# Legacy mandatory prefixes -> VEX.pp (keys are the decimal strings used in CSV).
PP_FOR_PF = {"-1": "0", "102": "1", "243": "2", "242": "3"}


def split_args(body):
    parts, depth, instr, cur = [], 0, False, ""
    for c in body:
        if c == '"':
            instr = not instr
        if c == "(":
            depth += 1
        elif c == ")":
            depth -= 1
        if c == "," and depth == 0 and not instr:
            parts.append(cur.strip())
            cur = ""
        else:
            cur += c
    parts.append(cur.strip())
    return parts


def parse_ao_calls(path):
    src = []
    for line in path.read_text().splitlines():
        # Drop comments (including AO calls commented out in the old table).
        idx = line.find("//")
        src.append(line if idx < 0 else line[:idx])
    clean = "\n".join(src)
    calls = []
    pos = 0
    while True:
        m = re.search(r"\bAO\(", clean[pos:])
        if not m:
            break
        start = pos + m.start() + 3
        depth, i = 1, start
        while i < len(clean) and depth:
            if clean[i] == "(":
                depth += 1
            elif clean[i] == ")":
                depth -= 1
            i += 1
        parts = split_args(clean[start:i - 1])
        pos = i
        # Skip the function definition (first token is "U8 *name").
        if parts[0].startswith("U8 *"):
            continue
        calls.append(parts)
    return calls


def num(tok):
    tok = tok.strip()
    if tok.startswith("0x") or tok.startswith("0X"):
        return int(tok, 16)
    if re.fullmatch(r"0[0-7]+", tok) and len(tok) > 1:
        # HolyC/C octal: the old table had one accidental 070 for PSHUFLW.
        return int(tok, 8)
    return int(tok, 0)


def row_from_call(parts, source="legacy"):
    name = parts[0].strip('"')
    # Six historical AO calls omitted the `so` argument, shifting every
    # later field.  Restore so=-1 for them.
    if len(parts) >= 5 and parts[4].startswith("X86_OPCF_"):
        parts = parts[:4] + ["-1"] + parts[4:]
    pf, _0f, po, so, flags = parts[1:6]
    # A historical octal literal 070 meant 0x70, but landed in opcode bucket
    # 0x38 and was unreachable.  Record the intended opcode.
    if name.startswith("PSHUFLW") and num(po) == 0x38:
        po = "0x70"
    names = [n.strip() for n in name.split(",")]
    primary = names[0]
    aliases = "|".join(names[1:])
    flag_tokens = [FLAG_NAMES.get(f.strip(), f.strip())
                   for f in flags.split("|")]
    flag_str = "|".join(f for f in flag_tokens if f != "0")
    ops = ["", "", "", ""]
    idx, op = 6, 0
    while idx < len(parts) and op < 4:
        tok = parts[idx].strip()
        if not tok or tok == "0":
            break
        base = OPERAND_NAMES.get(tok, tok)
        if tok in VALUE_OPS and idx + 1 < len(parts):
            base += ":" + REG_NAMES.get(parts[idx + 1].strip(), parts[idx + 1].strip())
            idx += 2
        else:
            idx += 1
        ops[op] = base
        op += 1
    return {
        "name": primary, "aliases": aliases,
        "pf": str(num(pf)), "_0f": str(num(_0f)),
        "po": str(num(po)), "so": str(num(so)),
        "flags": flag_str,
        "op0": ops[0], "op1": ops[1], "op2": ops[2], "op3": ops[3],
        "vex": "-1", "vex_pp": "-1", "vex_w": "-1", "addi_reg": "-1",
        "source": source,
    }


def vex_rows(rows):
    """Derive VEX-encoded forms from legacy SSE rows.

    VEX.128.pp.0F maps the legacy mandatory prefix into pp and prefixes the
    mnemonic with V.  vvvv is 1111 (destructive two-operand form) and R/X/B
    come from the REX bits at encode time.  The legacy `so` field is reused
    for the VEX map (1/2/3) so the decode bucket stays disjoint from legacy
    0F38/0F3A buckets.
    """
    out = []
    for r in rows:
        if r["vex"] != "-1":
            continue
        pf = r["pf"]
        if pf not in PP_FOR_PF:
            continue
        ops = [r[f"op{i}"] for i in range(4)]
        has_vec = any(o.startswith("RXMM") or o.startswith("RMXMM")
                      or o in ("RMM", "RMMM", "RMMM64", "RMXMM")
                      for o in ops if o)
        if not has_vec or "|EXT" in r["flags"] or any(o.startswith("EXT") for o in ops):
            continue
        if r["_0f"] == "15" and r["so"] == "-1":  # 0F map
            vex, po, so = "1", r["po"], "-1"
        elif r["_0f"] == "15" and num(r["po"]) == 0x38:  # 0F38
            vex, po, so = "2", r["so"], "-1"
        elif r["_0f"] == "15" and num(r["po"]) == 0x3a:  # 0F3A
            vex, po, so = "3", r["so"], "-1"
        else:
            continue
        flags = [f for f in r["flags"].split("|") if f and f != "REXW"]
        v = dict(r)
        v["name"] = "V" + r["name"]
        v["aliases"] = "|".join("V" + a for a in r["aliases"].split("|") if a)
        v["pf"] = "-1"
        v["_0f"] = "15"
        v["po"] = po
        v["so"] = so
        v["flags"] = "|".join(flags)
        v["vex"] = vex
        v["vex_pp"] = PP_FOR_PF[pf]
        v["vex_w"] = "1" if "REXW" in r["flags"].split("|") else "-1"
        v["source"] = "vex-generated"
        out.append(v)
    return out


def write_csv(rows):
    with CSV.open("w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=FIELDS, lineterminator="\n")
        w.writeheader()
        w.writerows(rows)


def read_csv():
    with CSV.open(newline="") as f:
        rows = list(csv.DictReader(f))
    if EXTRA.exists():
        with EXTRA.open(newline="") as f:
            rows += list(csv.DictReader(f))
    # Drop exact duplicates (the legacy table had DPPSS/FUCOMP/MOVSD2
    # entered twice).  Keep the first occurrence so ordering is stable.
    seen, unique = set(), []
    for r in rows:
        key = tuple(r.get(k, "") for k in FIELDS if k != "source")
        if key in seen:
            continue
        seen.add(key)
        unique.append(r)
    return unique


def hc_operand(op):
    if not op:
        return "0"
    if ":" in op:
        typ, val = op.split(":", 1)
        val = val.strip()
        if val.isdigit():
            return f"X86_OPERAND_{typ}|{int(val)}<<8"
        return f"X86_OPERAND_{typ}|{val}"
    return f"X86_OPERAND_{op}"


def validate(rows):
    """Catch table shapes that would throw ARITYMISSAMATCH in HolyC.

    AORow() checks that all rows sharing a hash name have the same arity.
    Violations abort UAsmInit() during bootstrap, so fail generation instead.
    Same-name variants with different arity are only legal when they use
    distinct internal names (the DISPLAY_NAMES map then fixes the printed
    mnemonic).
    """
    by_name = {}
    for r in rows:
        arity = sum(1 for i in range(4)
                    if r[f"op{i}"] and not r[f"op{i}"].startswith("EXT"))
        by_name.setdefault(r["name"], set()).add(arity)
    bad = {n: a for n, a in by_name.items() if len(a) > 1}
    if bad:
        raise SystemExit("conflicting arities for names: %s" % bad)


def write_hc(rows):
    n = len(rows)
    cols = {k: [] for k in
            ("name", "disp", "pf", "_0f", "po", "so", "flags", "mode", "ops",
             "vex", "vex_pp", "vex_w", "addi")}
    for r in rows:
        names = r["name"]
        if r["aliases"]:
            names += "," + r["aliases"].replace("|", ",")
        cols["name"].append('"%s"' % names)
        primary = r["name"].split(",")[0]
        cols["disp"].append('"%s"' % DISPLAY_NAMES.get(primary, primary))
        cols["pf"].append(str(r["pf"]))
        cols["_0f"].append(str(r["_0f"]))
        cols["po"].append(str(r["po"]))
        cols["so"].append(str(r["so"]))
        cols["flags"].append("|".join("X86_OPCF_" + f for f in r["flags"].split("|") if f) or "0")
        m = r.get("mode", "").strip()
        cols["mode"].append("X86_MODF_" + m if m else "0")
        for i in range(4):
            cols["ops"].append(hc_operand(r[f"op{i}"]))
        cols["vex"].append(str(r["vex"]))
        cols["vex_pp"].append(str(r["vex_pp"]))
        cols["vex_w"].append(str(r["vex_w"]))
        cols["addi"].append(r["addi_reg"] if r["addi_reg"] not in ("", None) else "-1")

    # Flat arrays: HolyC's initializer compiler mishandles large arrays of
    # struct aggregates with nested braces (it emitted a bare RET and the
    # backend reported "return underflow").  Flat typed arrays compile fine.
    lines = [
        "// GENERATED FILE -- DO NOT EDIT.",
        "// Regenerate with: tools/gen_x64_opcodes.py generate",
        f"// Source of truth: Src/X64_ops.csv + Src/X64_ops_extra.csv ({n} rows after dedup).",
        "",
    ]
    for cname, ctype, vals in (
        ("name", "U8 *", cols["name"]),
        ("op_disp_name", "U8 *", cols["disp"]),
        ("pf", "I16", cols["pf"]),
        ("esc", "I16", cols["_0f"]),
        ("po", "I16", cols["po"]),
        ("so", "I16", cols["so"]),
        ("flags", "I32", cols["flags"]),
        ("mode", "U8", cols["mode"]),
        ("ops", "U16", cols["ops"]),
        ("vex", "I8", cols["vex"]),
        ("vex_pp", "I8", cols["vex_pp"]),
        ("vex_w", "I8", cols["vex_w"]),
        ("addi", "I8", cols["addi"]),
    ):
        count = n * 4 if cname == "ops" else n
        lines.append(f"{ctype} x86_op_{cname}[{count}]={{")
        for i in range(0, len(vals), 12):
            lines.append("  " + ",".join(vals[i:i + 12]) + ",")
        lines.append("};")
        lines.append("")
    lines += [f"#define X86_OPCODE_ROWS_CNT {n}", ""]
    OUT.write_text("\n".join(lines))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("cmd", choices=("extract", "generate", "all"))
    args = ap.parse_args()
    if args.cmd in ("extract", "all"):
        legacy = [row_from_call(c) for c in parse_ao_calls(SRC / "UAsmX64.HC")]
        # The historical table duplicated IMM8 (9 and 21); the effective value
        # was 21, which is what X86_OPERAND_IMM8 means in the generated header.
        rows = legacy + vex_rows(legacy)
        write_csv(rows)
        print(f"extracted {len(legacy)} legacy rows + {len(rows)-len(legacy)} VEX rows -> {CSV}")
    if args.cmd in ("generate", "all"):
        rows = read_csv()
        validate(rows)
        write_hc(rows)
        print(f"generated {OUT} ({len(rows)} rows)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
