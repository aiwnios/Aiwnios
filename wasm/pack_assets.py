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

Large optional game data (such as /Community/TOOM/freedoom1.wad) is stored as a
0-byte placeholder in assets.pack.gz so FileFind()/Dir see it immediately, while
the actual gzipped payload is served lazily on first read from lazy/.
"""
import gzip
import os
import struct
import sys

# Large optional assets fetched on demand on first read instead of blocking boot.
LAZY_PLACEHOLDER_PATHS = {
    "/Community/TOOM/freedoom1.wad",
}
# Non-TempleOS host documentation omitted from the browser runtime pack.
SKIP_PATHS = {
    "/Community/CPM/bdsc-guide.pdf",
}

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
    files = [
        (rel, p) for (rel, p) in collect_files(root, entries)
        if rel not in SKIP_PATHS
    ]

    raw_total = 0
    with open(out_path, "wb") as raw_out:
        with gzip.GzipFile(filename="", mode="wb", fileobj=raw_out,
                           compresslevel=9, mtime=0) as gz:
            w = gz.write
            w(b"APAK")
            w(struct.pack("<I", len(files)))
            for vpath, fpath in files:
                pb = vpath.encode("utf-8")
                if vpath in LAZY_PLACEHOLDER_PATHS:
                    data = b""
                else:
                    with open(fpath, "rb") as f:
                        data = f.read()
                raw_total += len(data)
                w(struct.pack("<H", len(pb)))
                w(pb)
                w(struct.pack("<I", len(data)))
                w(data)

    gz_size = os.path.getsize(out_path)
    print(
        f"Packed {len(files)} files: {raw_total / 1048576:.2f} MiB raw -> "
        f"{gz_size / 1048576:.2f} MiB gzip-9 ({out_path})"
    )


if __name__ == "__main__":
    main()
