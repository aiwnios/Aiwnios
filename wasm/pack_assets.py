#!/usr/bin/env python3
"""Pack runtime filesystem assets (Src, Doc, Community, Demo, God, PersonalMenu.DD)
into a single gzip-compressed archive (assets.pack.gz) for the WebAssembly
runtime, keeping aiwnios.wasm small (~1-2 MB instead of 62 MB).

Binary layout (before gzip):
  4B  magic = b'APAK'
  4B  u32 LE file count
  For each file:
    2B  u16 LE UTF-8 path length (leading '/', e.g. '/Src/KernelA.HH')
    NB  UTF-8 path bytes
    4B  u32 LE file byte length
    MB  file bytes
"""
import gzip
import os
import struct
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
        sys.exit(f"Usage: {sys.argv[0]} <repo-root> <out.pack.gz> [entries...]")
    root = os.path.abspath(sys.argv[1])
    out_path = os.path.abspath(sys.argv[2])
    entries = sys.argv[3:] or DEFAULT_ENTRIES
    files = collect_files(root, entries)

    raw_total = 0
    with gzip.open(out_path, "wb", compresslevel=6) as gz:
        gz.write(b"APAK")
        gz.write(struct.pack("<I", len(files)))
        for vpath, fpath in files:
            pb = vpath.encode("utf-8")
            with open(fpath, "rb") as f:
                data = f.read()
            raw_total += len(data)
            gz.write(struct.pack("<H", len(pb)))
            gz.write(pb)
            gz.write(struct.pack("<I", len(data)))
            gz.write(data)

    gz_size = os.path.getsize(out_path)
    print(
        f"Packed {len(files)} files: {raw_total / 1048576:.2f} MiB raw -> "
        f"{gz_size / 1048576:.2f} MiB gzipped ({out_path})"
    )


if __name__ == "__main__":
    main()
