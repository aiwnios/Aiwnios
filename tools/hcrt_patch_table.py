#!/usr/bin/env python3
"""Minimal CBinFile helper for the CMake/Bazel ld.lld HCRT2.BIN LTO pipeline.

Subcommands:
  split <base.bin> <out-hdr-prefix.bin> <out-base-code.bin>
      Extract the 16-byte CBinFile header prefix (jmp, align, reserved, abi, org)
      and the raw payload (bytes [32 .. patch_table_offset)) for .hcrt.base.

  rewrite <base.bin> <hcrt_lto_syms.txt> <pass1.elf> <out-patch.bin>
      Redirect IET_REL32_EXPORT / IET_REL64_EXPORT entries for LTO'd functions
      to their linked addresses in <pass1.elf> and append IET_IMM_I64 entries
      for @__hcrt_slot_*.
"""
from pathlib import Path
import struct
import subprocess as sp
import sys

IET_END = 0
IET_HAS_OFFSET = set(range(2, 13)) | {28}
IET_IMM_I64 = 11
IET_REL32_EXPORT = 16
IET_REL64_EXPORT = 18
IET_ABS_ADDR = 20
IET_CODE_HEAP = 21
IET_ZEROED_CODE_HEAP = 22
IET_DATA_HEAP = 23
IET_ZEROED_DATA_HEAP = 24
CBIN_HEADER_SIZE = 32
VALID_ABIS = {b"X86\x00", b"OX86", b"ARM\x00", b"OARM", b"RV64", b"S390"}


def read_header(buf):
    if len(buf) < CBIN_HEADER_SIZE:
        raise RuntimeError("CBinFile too small")
    abi = buf[4:8]
    if abi not in VALID_ABIS:
        raise RuntimeError(f"unsupported CBinFile ABI: {abi!r}")
    endian = ">" if abi == b"S390" else "<"
    _, _, _, _, _, patch_off, file_size = struct.unpack_from(f"{endian}Hbb4sqqq", buf, 0)
    if patch_off < CBIN_HEADER_SIZE or file_size > len(buf) or file_size <= patch_off:
        raise RuntimeError(
            f"invalid CBinFile header: abi={abi!r} patch_off={patch_off} file_size={file_size}"
        )
    return endian, patch_off, file_size


def cmd_split(base_bin, out_hdr_prefix, out_code):
    buf = Path(base_bin).read_bytes()
    _, patch_off, _ = read_header(buf)
    Path(out_hdr_prefix).write_bytes(buf[:16])
    Path(out_code).write_bytes(buf[CBIN_HEADER_SIZE:patch_off])


def read_elf_syms(elf_path):
    p = sp.run(["nm", "--defined-only", "-n", str(elf_path)], check=True, text=True, capture_output=True)
    syms = {}
    for line in p.stdout.splitlines():
        parts = line.split()
        if len(parts) >= 3:
            syms[parts[2]] = int(parts[0], 16)
    return syms


def cmd_rewrite(base_bin, syms_txt, pass1_elf, out_patch, require_full=True):
    buf = Path(base_bin).read_bytes()
    endian, patch_off, file_size = read_header(buf)
    patch = buf[patch_off:file_size]

    defined_fns, slots = set(), []
    captured_cnt, declined_cnt = None, 0
    for line in Path(syms_txt).read_text().splitlines():
        parts = line.split("\t")
        if parts[0] == "meta" and len(parts) >= 3:
            captured_cnt, declined_cnt = int(parts[1]), int(parts[2])
        elif parts[0] == "fn" and len(parts) >= 2:
            defined_fns.add(parts[1])
        elif parts[0] == "slot" and len(parts) >= 4:
            slots.append((parts[1], parts[2], int(parts[3])))
        elif parts[0] == "slot" and len(parts) == 2:
            slots.append((parts[1], parts[1], 0))

    if require_full and declined_cnt != 0:
        raise RuntimeError(
            f"HCRT-LLVM-LTO coverage gate failed: {declined_cnt} AOT function(s) declined "
            f"(captured {captured_cnt}/{captured_cnt + declined_cnt}; expected 100%)"
        )

    elf_syms = read_elf_syms(pass1_elf)
    data_base = elf_syms["__hcrt_data_base"]
    if (data_base & 0xFFF) != 0:
        raise RuntimeError(f"__hcrt_data_base must be 4 KiB aligned, got {hex(data_base)}")

    out = bytearray()
    pos, n, redirected = 0, len(patch), 0
    while pos < n:
        et = patch[pos]
        if et == IET_END:
            break
        start = pos
        pos += 1
        val = struct.unpack_from(f"{endian}I", patch, pos)[0]
        pos += 4
        if et in IET_HAS_OFFSET:
            pos += 4
        end_str = patch.index(0, pos)
        name = patch[pos:end_str].decode("latin1")
        pos = end_str + 1

        if et in (IET_REL32_EXPORT, IET_REL64_EXPORT) and name in defined_fns:
            addr = elf_syms.get(f"__hcrt_fn_{name}")
            if addr is not None and addr >= data_base:
                out.append(et)
                out.extend(struct.pack(f"{endian}I", addr - data_base))
                out.extend(name.encode("latin1") + b"\x00")
                redirected += 1
            else:
                out.extend(patch[start:pos])
        elif et == IET_ABS_ADDR:
            end = pos + val * 4
            out.extend(patch[start:end])
            pos = end
        elif et in (IET_CODE_HEAP, IET_ZEROED_CODE_HEAP):
            end = pos + 4 + val * 8
            out.extend(patch[start:end])
            pos = end
        elif et in (IET_DATA_HEAP, IET_ZEROED_DATA_HEAP):
            dlen = struct.unpack_from(f"{endian}q", patch, pos)[0]
            end = pos + 8 + dlen + val * 8
            out.extend(patch[start:end])
            pos = end
        else:
            out.extend(patch[start:pos])

    if require_full and redirected != len(defined_fns):
        raise RuntimeError(
            f"HCRT-LLVM-LTO export gate failed: redirected {redirected}/{len(defined_fns)} exports"
        )

    for slot_sym, target_name, addend in slots:
        addr = elf_syms.get(f"__hcrt_slot_{slot_sym}")
        if addr is not None and addr >= data_base:
            out.append(IET_IMM_I64)
            out.extend(struct.pack(f"{endian}Ii", addr - data_base, addend))
            out.extend(target_name.encode("latin1") + b"\x00")

    out.append(IET_END)
    Path(out_patch).write_bytes(out)
    print(f"HCRT-LLVM-LTO: 100% ({redirected}/{len(defined_fns)} exports redirected, {len(slots)} slots)")


if __name__ == "__main__":
    if len(sys.argv) == 5 and sys.argv[1] == "split":
        cmd_split(sys.argv[2], sys.argv[3], sys.argv[4])
    elif len(sys.argv) == 6 and sys.argv[1] == "rewrite":
        cmd_rewrite(sys.argv[2], sys.argv[3], sys.argv[4], sys.argv[5])
    else:
        sys.exit("usage: hcrt_patch_table.py split|rewrite ...")
