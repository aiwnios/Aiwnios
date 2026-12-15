#!/usr/bin/env python3
"""Emit data-only ELF assembly for a Clang LLVM TU used by the AIR frontend."""

import argparse
import os
from pathlib import Path
import re
import subprocess
import tempfile

SYMBOL = r"[-A-Za-z$._][-A-Za-z$._0-9]*"
GLOBAL = re.compile(rf"^@({SYMBOL}) = (.*)", re.MULTILINE)
FUNCTION = re.compile(rf"^define ([^@\n]*)@({SYMBOL})\(", re.MULTILINE)
ASSEMBLER_SYMBOL = re.compile(rf"^\s*\.(globl|global|hidden)\s+({SYMBOL})(?:\s|$)")
SECTION = re.compile(r"^\s*\[\s*\d+\]\s+\S+\s+\S+\s+\S+\s+\S+\s+([0-9a-fA-F]+)\s+\S+\s+(\S+)", re.MULTILINE)


def run(*args, capture=False):
    return subprocess.run(args, check=True, text=True, capture_output=capture).stdout


def verify_data_object(obj, readelf="readelf"):
    """Fail if an ELF symbol or section carries executable content."""
    header = run(readelf, "-h", obj, capture=True)
    if not re.search(r"^\s*Type:\s+REL\b", header, re.MULTILINE):
        raise ValueError(f"{obj}: expected a relocatable ELF object")
    for line in run(readelf, "-Ws", obj, capture=True).splitlines():
        fields = line.split()
        if len(fields) >= 7 and fields[0].removesuffix(":").isdigit():
            if fields[3] in ("FUNC", "IFUNC", "GNU_IFUNC") and fields[6] != "UND":
                raise ValueError(f"{obj}: defined function: {line.strip()}")
    sections = SECTION.findall(run(readelf, "-SW", obj, capture=True))
    for size, flags in sections:
        if int(size, 16) and "X" in flags:
            raise ValueError(f"{obj}: nonempty executable section")


def emit_data(source, output, *, extract="llvm-extract", llc="llc",
              assembler="clang-23", readelf="readelf"):
    """Emit assembly to concatenate with the AIR functions of the SAME TU.

    The extraction tool promotes original local symbols so its optimizer keeps
    them. Restore locality in the assembly, without changing the names seen by
    the AIR code. Function addresses in data stay as assembler relocations.
    """
    ir = source.read_text()
    globals_ = dict(GLOBAL.findall(ir))
    functions = FUNCTION.findall(ir)
    if len(functions) != len(re.findall(r"^define\b", ir, re.MULTILINE)):
        raise ValueError(f"{source}: unsupported function name or header")
    if len(globals_) != len(re.findall(r"^@.*? = ", ir, re.MULTILINE)):
        raise ValueError(f"{source}: unsupported global name or duplicate declaration")
    if re.search(r"^module asm\b", ir, re.MULTILINE):
        raise ValueError(f"{source}: module assembly cannot be verified as data")
    if any(re.match(r"^(?:(?:\w+) )*(?:alias|ifunc|appending)\b", value)
           for value in globals_.values()):
        raise ValueError(f"{source}: aliases, ifuncs and appending globals unsupported")
    locals_data = {name for name, value in globals_.items()
                   if value.startswith(("internal ", "private "))}
    locals_all = locals_data | {name for head, name in functions
                                if re.search(r"\b(?:internal|private)\b", head)}

    with tempfile.TemporaryDirectory() as tmp:
        stripped = Path(tmp) / "data.ll"
        raw = Path(tmp) / "data.s"
        check_asm = Path(tmp) / "check.s"
        obj = Path(tmp) / "check.o"
        run(extract, "--delete", "--rfunc=.*", "--keep-const-init", "-S", source,
            "-o", stripped)
        stripped_ir = stripped.read_text()
        if re.search(r"^define\b", stripped_ir, re.MULTILINE):
            raise ValueError(f"{source}: a function definition survived extraction")
        defined = {name for name, value in globals_.items()
                   if not re.match(r"^(?:external|extern_weak)\b", value)}
        missing = defined - dict(GLOBAL.findall(stripped_ir)).keys()
        if missing:
            raise ValueError(f"{source}: extraction lost globals: {sorted(missing)}")
        run(llc, "-O0", "--filetype=asm", stripped, "-o", raw)
        assembly = []
        for line in raw.read_text().splitlines():
            if re.match(r"^\s*\.(?:file|ident|addrsig|addrsig_sym)\b", line):
                continue
            symbol = ASSEMBLER_SYMBOL.match(line)
            if symbol and symbol[2] in locals_all:
                if symbol[1] in ("globl", "global") and symbol[2] in locals_data:
                    assembly.append(f"\t.local\t{symbol[2]}")
                continue
            assembly.append(line)
        check_asm.write_text("\n".join(assembly) + "\n")
        triple = re.search(r'^target triple = "([^"]+)"', ir, re.MULTILINE)
        target = ["--target=" + triple[1]] if triple else []
        run(assembler, *target, "-c", "-x", "assembler", check_asm, "-o", obj)
        verify_data_object(obj, readelf)
        output.write_bytes(check_asm.read_bytes())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("-o", type=Path, required=True)
    parser.add_argument("--llvm-extract", default=os.environ.get("LLVM_EXTRACT", "llvm-extract"))
    parser.add_argument("--llc", default=os.environ.get("LLC", "llc"))
    parser.add_argument("--assembler", default=os.environ.get("CLANG", "clang-23"))
    parser.add_argument("--readelf", default=os.environ.get("READELF", "readelf"))
    args = parser.parse_args()
    emit_data(args.source, args.o, extract=args.llvm_extract, llc=args.llc,
              assembler=args.assembler, readelf=args.readelf)


if __name__ == "__main__":
    main()
