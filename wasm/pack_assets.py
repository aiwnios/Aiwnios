#!/usr/bin/env python3
"""Pack runtime filesystem assets (Src, Doc, Community, Demo, God, PersonalMenu.DD)
into a single zstd-compressed archive (assets.pack.zst) for the WebAssembly
runtime, keeping aiwnios.wasm small (~1-2 MB instead of 62 MB).

Binary layout (before zstd):
  4B  magic = b'APAK'
  4B  u32 LE file count
  For each file:
    2B  u16 LE UTF-8 path length (leading '/', e.g. '/Src/KernelA.HH')
    NB  UTF-8 path bytes
    4B  u32 LE file byte length
    MB  file bytes

Compression uses the `zstd` CLI at level 19 for one deterministic code path
shared with the HCRT2.BIN.zst step in wasm/build.sh; the WASM build already
requires a zstd binary.
"""
import os
import shutil
import struct
import subprocess
import sys

DEFAULT_ENTRIES = [
    "Src",
    "Doc",
    "AiwniosHelp",
    "Apps",
    "AfterEgypt",
    "DolNet",
    "Community",
    "Demo",
    "God",
    "misc/OSTestSuite.HC",
    "PersonalMenu.DD",
    "HSNotes.DD",
]


def collect_files(root, entries):
    files = []
    for entry in entries:
        full = os.path.join(root, entry)
        if os.path.isfile(full):
            files.append(("/" + entry, full))
        elif os.path.isdir(full):
            for dirpath, dirnames, filenames in os.walk(full):
                dirnames.sort()
                filenames.sort()
                for fn in filenames:
                    if fn.endswith(".orig") or fn == "STAGE1.HC":
                        continue
                    p = os.path.join(dirpath, fn)
                    rel = "/" + os.path.relpath(p, root).replace(os.sep, "/")
                    files.append((rel, p))
    return files


def main():
    if len(sys.argv) < 3:
        sys.exit(f"Usage: {sys.argv[0]} <repo-root> <out.pack.zst> [entries...]")
    if shutil.which("zstd") is None:
        sys.exit("pack_assets.py: the zstd CLI is required for assets.pack.zst")
    root = os.path.abspath(sys.argv[1])
    out_path = os.path.abspath(sys.argv[2])
    entries = sys.argv[3:] or DEFAULT_ENTRIES
    files = collect_files(root, entries)

    raw_total = 0
    with open(out_path, "wb") as out:
        proc = subprocess.Popen(["zstd", "-19", "-q", "-c"], stdin=subprocess.PIPE,
                                stdout=out)
        try:
            w = proc.stdin.write
            w(b"APAK")
            w(struct.pack("<I", len(files)))
            for vpath, fpath in files:
                pb = vpath.encode("utf-8")
                with open(fpath, "rb") as f:
                    data = f.read()
                raw_total += len(data)
                w(struct.pack("<H", len(pb)))
                w(pb)
                w(struct.pack("<I", len(data)))
                w(data)
        finally:
            proc.stdin.close()
        rc = proc.wait()
    if rc != 0:
        sys.exit(f"pack_assets.py: zstd failed with exit code {rc}")

    zst_size = os.path.getsize(out_path)
    print(
        f"Packed {len(files)} files: {raw_total / 1048576:.2f} MiB raw -> "
        f"{zst_size / 1048576:.2f} MiB zstd-19 ({out_path})"
    )


if __name__ == "__main__":
    main()
