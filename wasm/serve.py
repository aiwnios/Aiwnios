#!/usr/bin/env python3
"""Static file server for WASM evidence runs.

Usage: python3 wasm/serve.py PORT ROOT [isolated|plain]

`isolated` sends COOP/COEP headers so SharedArrayBuffer / Atomics work;
`plain` does not.  All browser runs use DISPLAY=:99 (Xvfb), never :0.
"""
import http.server
import os
import sys

MODE = sys.argv[3] if len(sys.argv) > 3 else "plain"
ROOT = os.path.abspath(sys.argv[2])


class Handler(http.server.SimpleHTTPRequestHandler):
    def __init__(self, *args, **kwargs):
        super().__init__(*args, directory=ROOT, **kwargs)

    def end_headers(self):
        if MODE == "isolated":
            self.send_header("Cross-Origin-Opener-Policy", "same-origin")
            self.send_header("Cross-Origin-Embedder-Policy", "require-corp")
            # Chrome exposes the JS Self-Profiling API (`Profiler`) only to
            # documents that opt in via this policy (MDN: Profiler).
            self.send_header("Document-Policy", "js-profiling")
        # .zst assets are pre-compressed with zstd. Browsers have no
        # DecompressionStream('zstd'), but they do natively decode HTTP
        # Content-Encoding: zstd (Chromium 123+, Firefox 126+), so mark the
        # response instead of asking JavaScript to inflate it.
        if self.path.split("?", 1)[0].endswith(".zst") and \
                "zstd" in self.headers.get("Accept-Encoding", ""):
            self.send_header("Content-Encoding", "zstd")
            self.send_header("Vary", "Accept-Encoding")
        super().end_headers()

    def log_message(self, fmt, *args):
        pass

    def do_POST(self):
        """Save a file the page produced (e.g. the wasm HCRT image).

        The bootstrap page POSTs /__save/HCRT2.BIN after Cmp() writes it, so the
        build step can ship that artefact without a node build."""
        import urllib.parse
        path = urllib.parse.unquote(self.path)
        if not path.startswith('/__save/'):
            self.send_error(404)
            return
        rel = path[len('/__save/'):].lstrip('/')
        target = os.path.join(ROOT, rel)
        os.makedirs(os.path.dirname(target) or ROOT, exist_ok=True)
        length = int(self.headers.get('Content-Length', '0'))
        data = self.rfile.read(length)
        with open(target, 'wb') as f:
            f.write(data)
        sys.stderr.write('saved %s (%d bytes)\n' % (rel, len(data)))
        sys.stderr.flush()
        self.send_response(200)
        self.send_header('Content-Length', '0')
        self.end_headers()


http.server.HTTPServer(("127.0.0.1", int(sys.argv[1])), Handler).serve_forever()
