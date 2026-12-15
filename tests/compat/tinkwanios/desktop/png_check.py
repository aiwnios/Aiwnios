"""Check real encoded pixels and palette, including multiple deflate blocks."""
import struct
import zlib


def read_png(path):
    data = path.read_bytes()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError(f"{path.name}: PNG signature")
    p, chunks = 8, {}
    while p < len(data):
        n, kind = struct.unpack_from(">I4s", data, p)
        payload = data[p + 8:p + 8 + n]
        crc, = struct.unpack_from(">I", data, p + 8 + n)
        if zlib.crc32(kind + payload) != crc or kind in chunks:
            raise ValueError(f"{path.name}: invalid chunk {kind!r}")
        chunks[kind] = payload
        p += 12 + n
    if tuple(chunks) != (b"IHDR", b"PLTE", b"IDAT", b"IEND") or chunks[b"IEND"]:
        raise ValueError(f"{path.name}: unexpected chunk order or end")
    w, h = struct.unpack_from(">II", chunks[b"IHDR"])
    if chunks[b"IHDR"][8:] != bytes((8, 3, 0, 0, 0)):
        raise ValueError(f"{path.name}: not indexed 8-bit PNG")
    rows = zlib.decompress(chunks[b"IDAT"])
    if len(rows) != (w + 1) * h or any(rows[::w + 1]):
        raise ValueError(f"{path.name}: row layout or filters")
    return w, h, rows, chunks[b"PLTE"]


def check_png(drive):
    w, h, rows, palette = read_png(drive / "Wide.PNG")
    if (w, h) != (640, 480) or rows[1:3] != bytes((4, 11)) or rows[-1] != 0:
        raise ValueError("Wide.PNG: visible index mapping")
    if len(palette) != 48 or palette[12:15] != bytes((245, 54, 14)):
        raise ValueError("Wide.PNG: live palette did not survive encoding")
    w, h, rows, _ = read_png(drive / "Fancy.PNG")
    if (w, h) != (128, 96) or not all(c in rows for c in (1, 10, 4)):
        raise ValueError("Fancy.PNG: missing glyph foreground or borders")
