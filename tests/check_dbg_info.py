#!/usr/bin/env python3
"""Verify HCRT2.DBG.Z debug info integrity (static + optional live runtime).

Usage:
  # Static validation of HCRT2.DBG.Z (native or wasm):
  python3 tests/check_dbg_info.py --dbg path/to/HCRT2.DBG.Z [--bin path/to/HCRT2.BIN] [--mode native|wasm]

  # Full static + live runtime verification (Uf, Man, CallerRep, SrcLineNum, SrcFileName):
  python3 tests/check_dbg_info.py --dbg path/to/HCRT2.DBG.Z --bin path/to/HCRT2.BIN \\
      --exe path/to/aiwnios [--root /path/to/repo] [--runner qemu-riscv64 ...]
"""

from __future__ import annotations

import argparse
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

HTT_FUN = 0x0040
HTT_HELP_FILE = 0x8000
CT_NONE = 1
CT_7_BIT = 2
CT_8_BIT = 3
ARC_BITS_MAX = 12

REQUIRED_FUNS = {
    "GrHLine": "GrBitMap.HC",
    "HashFind": "KHashA.HC",
    "Uf": "ADbg.HC",
    "Man": "FunSeg.HC",
    "CallerRep": "KDbg.HC",
    "SrcLineNum": "FunSeg.HC",
    "SrcFileName": "FunSeg.HC",
    "DbgInfoRead": "AIWNIOS_CodeGen.HC",
}


def detect_endian_and_expand(raw: bytes) -> tuple[str, bytes]:
    """Detect endianness of CArcCompress header and decompress TempleOS .Z buffer."""
    if len(raw) < 17:
        raise ValueError(f"HCRT2.DBG.Z too small ({len(raw)} bytes)")

    endian = None
    for candidate in ("<", ">"):
        comp_sz, exp_sz, ctype = struct.unpack_from(f"{candidate}QQB", raw, 0)
        if comp_sz == len(raw) and ctype in (CT_NONE, CT_7_BIT, CT_8_BIT) and 0 < exp_sz < 128 * 1024 * 1024:
            endian = candidate
            break
    if endian is None:
        le_hdr = struct.unpack_from("<QQB", raw, 0)
        be_hdr = struct.unpack_from(">QQB", raw, 0)
        raise ValueError(
            f"Unrecognized CArcCompress header (len={len(raw)}, le={le_hdr}, be={be_hdr})"
        )

    comp_sz, exp_sz, ctype = struct.unpack_from(f"{endian}QQB", raw, 0)
    hdr_sz = 17
    if ctype == CT_NONE:
        out = raw[hdr_sz : hdr_sz + exp_sz]
        if len(out) != exp_sz:
            raise ValueError(f"CT_NONE truncated: got {len(out)}, expected {exp_sz}")
        return endian, out

    min_bits = 7 if ctype == CT_7_BIT else 8
    min_table = 1 << min_bits
    free_idx = min_table
    next_bits = min_bits + 1
    free_limit = 1 << next_bits
    table_sz = 1 << ARC_BITS_MAX

    basecode_arr = [0] * table_sz
    ch_arr = [0] * table_sz
    head = [-1] * table_sz
    nxt = [-1] * table_sz
    cur_entry = -1
    next_entry = -1
    entry_used = True

    def entry_get():
        nonlocal free_idx, entry_used, cur_entry, next_entry, next_bits, free_limit
        if entry_used:
            i = free_idx
            entry_used = False
            cur_entry = next_entry
            if next_bits < ARC_BITS_MAX:
                next_entry = i
                i += 1
                if i == free_limit:
                    next_bits += 1
                    free_limit = 1 << next_bits
            else:
                while True:
                    i += 1
                    if i == free_limit:
                        i = min_table
                    if head[i] == -1:
                        break
                next_entry = i
                bc = basecode_arr[i]
                prev = -1
                cur = head[bc]
                while cur != -1:
                    if cur == i:
                        if prev == -1:
                            head[bc] = nxt[cur]
                        else:
                            nxt[prev] = nxt[cur]
                        break
                    prev = cur
                    cur = nxt[cur]
            free_idx = i

    entry_get()
    entry_used = True

    def read_bits(bit: int, width: int) -> int:
        idx = bit >> 3
        sh = bit & 7
        val = 0
        for k in range(5):
            if idx + k < len(raw):
                val |= raw[idx + k] << (8 * k)
        return (val >> sh) & ((1 << width) - 1)

    src_pos = hdr_sz * 8
    src_size = comp_sz * 8
    out = bytearray()

    lastcode = read_bits(src_pos, next_bits)
    src_pos += next_bits
    out.append(lastcode & 0xFF)
    entry_get()
    last_ch = lastcode & 0xFF

    while len(out) < exp_sz and src_pos + next_bits <= src_size:
        bc = read_bits(src_pos, next_bits)
        src_pos += next_bits
        stk = []
        if cur_entry == bc:
            stk.append(last_ch)
            code = lastcode
        else:
            code = bc
        while code >= min_table:
            stk.append(ch_arr[code])
            code = basecode_arr[code]
        stk.append(code)
        last_ch = code & 0xFF

        entry_used = True
        basecode_arr[cur_entry] = lastcode
        ch_arr[cur_entry] = last_ch
        nxt[cur_entry] = head[lastcode]
        head[lastcode] = cur_entry

        entry_get()
        while stk and len(out) < exp_sz:
            out.append(stk.pop())
        lastcode = bc

    if len(out) != exp_sz:
        raise ValueError(f"Decompression size mismatch: got {len(out)}, expected {exp_sz}")
    return endian, bytes(out)


def read_cstr(data: bytes, pos: int) -> tuple[str, int]:
    end = data.find(0, pos)
    if end == -1:
        raise ValueError(f"Unterminated string at offset {pos}")
    return data[pos:end].decode("latin1"), end + 1


def parse_and_validate_dbg(dbg_path: Path, mode: str, bin_path: Path | None) -> dict:
    if not dbg_path.is_file():
        raise ValueError(f"Missing HCRT2.DBG.Z at {dbg_path}")
    raw = dbg_path.read_bytes()
    endian, data = detect_endian_and_expand(raw)
    # `.Z` CArcCompress archives use little-endian headers across all arches,
    # whereas `DbgInfoWrite` emits native-endian record words inside `data`
    # (big-endian on s390x). Detect payload endianness from the first record tag.
    if len(data) >= 8:
        (le_t,) = struct.unpack_from("<Q", data, 0)
        (be_t,) = struct.unpack_from(">Q", data, 0)
        valid_mask = HTT_FUN | HTT_HELP_FILE
        if not (le_t & valid_mask) and (be_t & valid_mask) and (be_t <= 0xFFFFFFFF):
            endian = ">"
        elif (le_t & valid_mask) and not (be_t & valid_mask) and (le_t <= 0xFFFFFFFF):
            endian = "<"

    bin_size = None
    if bin_path is not None:
        if not bin_path.is_file():
            raise ValueError(f"Missing HCRT2.BIN at {bin_path}")
        bin_size = bin_path.stat().st_size
        if bin_size <= 0:
            raise ValueError(f"Empty HCRT2.BIN at {bin_path}")

    pos = 0
    funs = {}
    help_files = []
    errors = []
    funs_with_lines = 0

    while pos < len(data):
        if pos + 8 > len(data):
            raise ValueError(f"Truncated record header at offset {pos}/{len(data)}")
        (typ,) = struct.unpack_from(f"{endian}Q", data, pos)
        pos += 8

        if typ & HTT_FUN:
            name, pos = read_cstr(data, pos)
            src_file, pos = read_cstr(data, pos)
            help_idx, pos = read_cstr(data, pos)
            if pos + 8 > len(data):
                raise ValueError(f"Truncated line span for {name}")
            min_line, max_line = struct.unpack_from(f"{endian}II", data, pos)
            pos += 8

            if not name:
                errors.append(f"Empty function name at offset {pos}")
            if not src_file or ("/" not in src_file and not src_file.endswith((".HC", ".HH"))):
                errors.append(f"{name}: invalid source file {src_file!r}")
            if min_line == 0 or max_line < min_line or max_line > 500000:
                errors.append(f"{name}: invalid line range {min_line}..{max_line}")
                break

            n_offs = max_line - min_line + 2
            if pos + 4 * n_offs + 8 > len(data):
                raise ValueError(f"Truncated line table for {name} (n_offs={n_offs})")
            offs = struct.unpack_from(f"{endian}{n_offs}I", data, pos)
            pos += 4 * n_offs
            stk_sz, var_cnt = struct.unpack_from(f"{endian}II", data, pos)
            pos += 8

            for _ in range(var_cnt):
                _vname, pos = read_cstr(data, pos)
                _vtype, pos = read_cstr(data, pos)
                if pos + 16 > len(data):
                    raise ValueError(f"Truncated var metadata for {name}")
                pos += 16

            if offs[0] != 0:
                errors.append(f"{name}: entry offset offs[0]={offs[0]} != 0")

            end_off = offs[-1]
            mid = offs[1:-1]
            if mode == "wasm":
                if end_off != 0:
                    errors.append(f"{name}: wasm end_off={end_off} != 0")
                bad_mid = [o for o in mid if o != 0]
                if bad_mid:
                    errors.append(
                        f"{name}: wasm has {len(bad_mid)} non-zero (garbage) line offsets (e.g. {bad_mid[:4]})"
                    )
            else:
                if end_off == 0:
                    errors.append(f"{name}: native end_off == 0")
                if bin_size is not None and end_off > bin_size:
                    errors.append(f"{name}: end_off={end_off} exceeds HCRT2.BIN size {bin_size}")
                bad_mid = [o for o in mid if o > end_off]
                if bad_mid:
                    errors.append(
                        f"{name}: {len(bad_mid)} out-of-bounds line offsets > end_off={end_off} (e.g. {bad_mid[:4]})"
                    )
                if any(o > 0 for o in mid):
                    funs_with_lines += 1

            funs[name] = {
                "file": src_file,
                "help_idx": help_idx,
                "min_line": min_line,
                "max_line": max_line,
                "end_off": end_off,
                "nonzero_lines": sum(1 for o in mid if o > 0),
                "stk_sz": stk_sz,
                "var_cnt": var_cnt,
            }
        elif typ & HTT_HELP_FILE:
            hfile, pos = read_cstr(data, pos)
            hidx, pos = read_cstr(data, pos)
            help_files.append((hfile, hidx))
        else:
            raise ValueError(f"Unknown record type {hex(typ)} at offset {pos - 8}")

    if pos != len(data):
        errors.append(f"Trailing bytes: parsed {pos} of {len(data)}")
    if len(funs) < 1000:
        errors.append(f"Too few functions in HCRT2.DBG.Z: {len(funs)} (expected >= 1000)")
    if len(help_files) < 5:
        errors.append(f"Too few help files in HCRT2.DBG.Z: {len(help_files)} (expected >= 5)")

    for req_name, req_file in REQUIRED_FUNS.items():
        if req_name not in funs:
            errors.append(f"Required function {req_name!r} missing from HCRT2.DBG.Z")
        elif req_file not in funs[req_name]["file"]:
            errors.append(
                f"Required function {req_name!r} has wrong file {funs[req_name]['file']!r} (expected *{req_file})"
            )

    if mode == "native" and len(funs) > 0:
        # E2K deliberately omits intermediate line offsets, so only require
        # line-level coverage when at least one function has intermediate lines.
        if funs_with_lines > 0:
            ratio = funs_with_lines / len(funs)
            if ratio < 0.70:
                errors.append(
                    f"Too few functions with intermediate line offsets: {funs_with_lines}/{len(funs)} ({ratio:.1%})"
                )

    if errors:
        preview = "\n  ".join(errors[:20])
        more = f"\n  ... and {len(errors) - 20} more" if len(errors) > 20 else ""
        raise AssertionError(f"HCRT2.DBG.Z validation failed ({len(errors)} errors):\n  {preview}{more}")

    return {
        "endian": "little" if endian == "<" else "big",
        "compressed_bytes": len(raw),
        "expanded_bytes": len(data),
        "n_funs": len(funs),
        "n_help": len(help_files),
        "funs_with_lines": funs_with_lines,
        "funs": funs,
    }


LIVE_PROBE_HC = r"""
I64 dbg_failures = 0;

U0 CheckFun(U8 *name, U8 *expect_file) {
  CHashFun *hf = HashFind(name, Fs->hash_table, HTT_FUN);
  if (!hf) {
    "FAIL: HashFind(%s) == NULL\n", name;
    dbg_failures++;
    return;
  }
  if (!hf->exe_addr) {
    "FAIL: %s->exe_addr == NULL\n", name;
    dbg_failures++;
    return;
  }
  if (!hf->dbg_info) {
    "FAIL: %s->dbg_info == NULL\n", name;
    dbg_failures++;
    return;
  }
  if (!hf->src_link || !StrFind(expect_file, hf->src_link)) {
    "FAIL: %s->src_link=%s (expected %s)\n", name, hf->src_link, expect_file;
    dbg_failures++;
    return;
  }
  CDbgInfo *di = hf->dbg_info;
  if (di->min_line <= 0 || di->max_line < di->min_line) {
    "FAIL: %s bad min/max %d..%d\n", name, di->min_line, di->max_line;
    dbg_failures++;
    return;
  }
  U8 *start = di->body[0];
  U8 *end = di->body[di->max_line - di->min_line + 1];
  if (start != hf->exe_addr || end <= start) {
    "FAIL: %s bad code bounds start=%X end=%X exe=%X\n", name, start, end, hf->exe_addr;
    dbg_failures++;
    return;
  }
  I64 ln = SrcLineNum(hf->exe_addr);
  if (ln < di->min_line || ln > di->max_line) {
    "FAIL: SrcLineNum(%s)=%d out of %d..%d\n", name, ln, di->min_line, di->max_line;
    dbg_failures++;
  }
  U8 *fn = SrcFileName(hf->exe_addr, 0x100);
  if (!fn || !StrFind(expect_file, fn)) {
    "FAIL: SrcFileName(%s)=%s (expected %s)\n", name, fn, expect_file;
    dbg_failures++;
  }
  Free(fn);
  // Check an interior line offset if present
  I64 k, n = di->max_line - di->min_line + 1;
  for (k = 1; k < n; k++) {
    if (di->body[k]) {
      if (di->body[k] < start || di->body[k] > end) {
        "FAIL: %s body[%d]=%X out of [%X, %X]\n", name, k, di->body[k], start, end;
        dbg_failures++;
        break;
      }
      I64 iln = SrcLineNum(di->body[k]);
      if (iln < di->min_line || iln > di->max_line) {
        "FAIL: %s interior SrcLineNum=%d out of %d..%d\n", name, iln, di->min_line, di->max_line;
        dbg_failures++;
        break;
      }
      break;
    }
  }
  "FUN_OK:%s:%s:%d..%d:size=%d\n", name, hf->src_link, di->min_line, di->max_line, end - start;
}

U0 DbgProbeInner() {
  "=== CALLERREP_BEGIN ===\n";
  CallerRep;
  "=== CALLERREP_END ===\n";
}

I64 dbg_outer_done = 0;

U0 DbgProbeOuter() {
  DbgProbeInner;
  // Non-tail side effect so sibling TCO keeps DbgProbeOuter's frame live for CallerRep.
  dbg_outer_done++;
}

CheckFun("GrHLine", "GrBitMap.HC");
CheckFun("HashFind", "KHashA.HC");
CheckFun("Uf", "ADbg.HC");
CheckFun("Man", "FunSeg.HC");
CheckFun("CallerRep", "KDbg.HC");

// Verify Man("Uf") target lookup (HTG_SRC_SYM src_link format)
CHashSrcSym *man_sym = HashFind("Uf", Fs->hash_table, HTG_SRC_SYM);
if (!man_sym || !man_sym->src_link || StrNCmp(man_sym->src_link, "FL:", 3) || !StrFind("ADbg.HC", man_sym->src_link)) {
  "FAIL: Man(Uf) src_link invalid\n";
  dbg_failures++;
} else {
  "MAN_OK:Uf:%s\n", man_sym->src_link;
}

DbgProbeOuter;

"=== EXCEPT_BEGIN ===\n";
try { throw('D'); } catch { PutExcept; }
"=== EXCEPT_END ===\n";

"=== UF_HASHFIND_BEGIN ===\n";
Uf("HashFind");
"=== UF_HASHFIND_END ===\n";

"=== UF_GRHLINE_BEGIN ===\n";
Uf("GrHLine");
"=== UF_GRHLINE_END ===\n";

if (dbg_failures == 0)
  "LIVE_DBG_PASS\n";
else
  "LIVE_DBG_FAIL:%d\n", dbg_failures;
ExitAiwnios;
"""


def run_live_verification(
    exe: Path,
    bin_path: Path,
    dbg_path: Path,
    repo_root: Path,
    runner: list[str],
    timeout_s: int,
) -> None:
    exe = exe.resolve()
    bin_path = bin_path.resolve()
    dbg_path = dbg_path.resolve()
    repo_root = repo_root.resolve()
    if not exe.is_file():
        raise ValueError(f"Missing executable {exe}")
    with tempfile.TemporaryDirectory(prefix="aiwn_dbg_test_") as tmp:
        stage = Path(tmp)
        shutil.copy2(bin_path, stage / "HCRT2.BIN")
        shutil.copy2(dbg_path, stage / "HCRT2.DBG.Z")
        for d in ("Src", "God", "Doc"):
            src = repo_root / d
            if src.exists():
                dst = stage / d
                try:
                    os.symlink(src, dst)
                except OSError:
                    shutil.copytree(src, dst)
        probe = stage / "dbg_probe.HC"
        probe.write_text(LIVE_PROBE_HC, encoding="utf-8")

        cmd = [*runner, str(exe), "-d", "-F", "-c", "-t", str(stage), "dbg_probe.HC"]
        env = os.environ.copy()
        env.setdefault("SDL_VIDEODRIVER", "dummy")
        proc = subprocess.run(
            cmd,
            cwd=stage,
            env=env,
            stdin=subprocess.DEVNULL,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            timeout=timeout_s,
            check=False,
        )
        out = proc.stdout.decode("latin1", errors="replace").replace("\r", "")
        if proc.returncode != 0:
            raise AssertionError(
                f"Live dbg probe exited with {proc.returncode}:\n{out[-4000:]}"
            )
        if "LIVE_DBG_PASS" not in out:
            raise AssertionError(f"Live dbg probe did not emit LIVE_DBG_PASS:\n{out[-4000:]}")
        if "FAIL:" in out:
            fails = [ln for ln in out.splitlines() if "FAIL:" in ln]
            raise AssertionError("Live dbg probe reported failures:\n" + "\n".join(fails))

        # Verify CallerRep resolved our probe functions.
        m_cr = re.search(r"=== CALLERREP_BEGIN ===(.*?)=== CALLERREP_END ===", out, re.S)
        if not m_cr:
            raise AssertionError("Missing CallerRep section in live output")
        cr_text = m_cr.group(1)
        if "DbgProbeInner" not in cr_text or "DbgProbeOuter" not in cr_text:
            raise AssertionError(
                f"CallerRep did not resolve DbgProbeInner/DbgProbeOuter:\n{cr_text}"
            )

        # Verify PutExcept backtrace had no bare '&' or '.&' symbols.
        m_ex = re.search(r"=== EXCEPT_BEGIN ===(.*?)=== EXCEPT_END ===", out, re.S)
        if not m_ex:
            raise AssertionError("Missing Except section in live output")
        for line in m_ex.group(1).splitlines():
            if "Except:" in line and re.search(r"&[\s:]|\.&", line):
                raise AssertionError(f"Bare '&' symbol in exception backtrace: {line!r}")

        # Verify Uf("HashFind") and Uf("GrHLine") emitted disassembly + Code Size.
        for label, sym in (("UF_HASHFIND", "HashFind"), ("UF_GRHLINE", "GrHLine")):
            m_uf = re.search(rf"=== {label}_BEGIN ===(.*?)=== {label}_END ===", out, re.S)
            if not m_uf:
                raise AssertionError(f"Missing {label} section in live output")
            uf_text = m_uf.group(1)
            if f"&{sym}+0x0000" not in uf_text and f"{sym}" not in uf_text:
                raise AssertionError(f"Uf({sym!r}) missing symbol header:\n{uf_text[:500]}")
            m_sz = re.search(r"Code Size:([0-9A-Fa-f]+)", uf_text)
            if not m_sz or int(m_sz.group(1), 16) == 0:
                raise AssertionError(f"Uf({sym!r}) missing non-zero Code Size:\n{uf_text[-500:]}")


def main() -> int:
    ap = argparse.ArgumentParser(description="Validate HCRT2.DBG.Z debug info")
    ap.add_argument("--dbg", required=True, type=Path, help="Path to HCRT2.DBG.Z")
    ap.add_argument("--bin", type=Path, default=None, help="Path to HCRT2.BIN")
    ap.add_argument("--exe", type=Path, default=None, help="Path to aiwnios binary for live check")
    ap.add_argument("--mode", choices=("native", "wasm"), default="native")
    ap.add_argument(
        "--root",
        type=Path,
        default=Path(__file__).resolve().parent.parent,
        help="Repo root containing Src/, God/, Doc/",
    )
    ap.add_argument(
        "--runner",
        nargs=argparse.REMAINDER,
        default=[],
        help="Optional emulator prefix (must be last; e.g. --runner qemu-riscv64 -L ...)",
    )
    ap.add_argument("--timeout", type=int, default=45, help="Live probe timeout in seconds")
    args = ap.parse_args()

    stats = parse_and_validate_dbg(args.dbg, args.mode, args.bin)
    print(
        f"DBG_STATIC_PASS ({args.mode}, {stats['endian']}-endian): "
        f"{stats['n_funs']} funs ({stats['funs_with_lines']} with line maps), "
        f"{stats['n_help']} help files, "
        f"{stats['compressed_bytes']} -> {stats['expanded_bytes']} bytes"
    )

    if args.exe is not None:
        if args.bin is None:
            raise SystemExit("--exe requires --bin HCRT2.BIN")
        run_live_verification(
            args.exe, args.bin, args.dbg, args.root, args.runner, args.timeout
        )
        print("DBG_LIVE_PASS: Uf/Man/CallerRep/SrcLineNum/SrcFileName/PutExcept verified")

    return 0


if __name__ == "__main__":
    sys.exit(main())
