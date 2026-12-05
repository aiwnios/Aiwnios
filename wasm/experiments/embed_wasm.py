#!/usr/bin/env python3
"""Refresh embedded WASM bytes in synchronous browser harnesses.

Usage: python3 wasm/embed_wasm.py page.html module.wasm [page.html module.wasm ...]
Only the generated decode('...') payload is replaced; harness logic is untouched.
"""
import base64
from pathlib import Path
import re
import sys

if len(sys.argv) < 3 or len(sys.argv) % 2 != 1:
    raise SystemExit("usage: embed_wasm.py HTML WASM [HTML WASM ...]")
for html_name, wasm_name in zip(sys.argv[1::2], sys.argv[2::2]):
    html = Path(html_name)
    payload = base64.b64encode(Path(wasm_name).read_bytes()).decode("ascii")
    text = html.read_text()
    text, count = re.subn(r"const (u8|bytes) = decode\('[A-Za-z0-9+/=]*'\);",
                          lambda m: f"const {m.group(1)} = decode('{payload}');", text)
    if count != 1:
        raise RuntimeError(f"{html}: expected one embedded payload, found {count}")
    html.write_text(text)
    print(f"{html}: embedded {len(Path(wasm_name).read_bytes())} bytes from {wasm_name}")
