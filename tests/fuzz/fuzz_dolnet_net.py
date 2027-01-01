#!/usr/bin/env python3
"""Network + protocol fuzzer for DolNet v2, HolyCGI, and HolyIRC under Aiwnios -a ASan.

CLI:
  python3 tests/fuzz/fuzz_dolnet_net.py <aiwnios_bin> <stage_dir> [--iters N]

Waves:
  1. HTTP/1.1 parser & chunked body decoder (smuggling, dup CL at #35+, hex overflow, NULs, etc.)
  2. HolyCGI endpoints (/cgi/admin, /cgi/comment, /cgi/doc/*) + traversal + long query params
  3. WebSocket /ws/echo (malformed RFC 6455 frames, RSV, >125B control, huge lengths, truncated)
  4. HTTPS TLS 1.3 (mutated ClientHellos, CCS floods, plaintext alerts, bad AEAD tags, truncation)
  5. QUIC v1 UDP (<1200B probes, >=1200B garbage Initial/Handshake/1-RTT/coalesced, huge varints)
  6. HolyIRC client shim (Aiwnios2.HC + WsClientHandshake + AiwniosRecvFrom) vs malicious WS server
"""

import argparse
import base64
import hashlib
import http.client
import json
import os
import random
import socket
import ssl
import struct
import subprocess
import sys
import threading
import time

SERVER_HC_TMPL = r'''#include "/DolNet/Demo.HC"
#include "/DolNet/HolyCGI/DolNetV2.HC"

U0 RunDolNetFuzzServer() {
  CDolApp *app = DemoBuildApp("DolNet");
  I64 p_http, p_https, p_quic;
  U8 pbuf[128];
  F64 deadline;

  HolyCgiMount(app, "DolNet");
  AppInitTlsSelfSigned(app, "http/1.1");
  p_quic  = AppBindQuic(app, "127.0.0.1", 0);
  p_http  = AppBindHttp(app, "127.0.0.1", 0);
  p_https = AppBindHttps(app, "127.0.0.1", 0);
  StrPrint(pbuf, "%d %d %d\n", p_http, p_https, p_quic);
  FileWrite("dolnet_fuzz_ports.txt", pbuf, StrLen(pbuf));
  "DOLNET_FUZZ_READY http=%d https=%d quic=%d\n", p_http, p_https, p_quic;

  deadline = tS + __DEADLINE__;
  while (tS < deadline && !FileFind("dolnet_fuzz_stop.txt")) {
    AppPoll(app, 10);
  }
  AppStop(app);
  "DOLNET_FUZZ_STOPPED\n";
  ExitAiwnios(0);
}
RunDolNetFuzzServer;
'''

HOLYIRC_CLIENT_HC = r'''#include "/Community/HolyIRC/CrossNetShims/Aiwnios2.HC"

I64 RunHolyIrcFuzzClient() {
  U8 *txt;
  I64 sz, port = 0, cases = 0, i, n, ok_cnt = 0;
  CAiwniosSock *s;
  U8 buf[256];
  CNetAddr *na;
  U8 *p;

  txt = FileRead("irc_fuzz_cfg.txt", &sz);
  if (!txt || sz <= 0) {
    "HOLYIRC_FUZZ_NO_CFG\n";
    return 1;
  }
  p = txt;
  while (*p >= '0' && *p <= '9') { port = port * 10 + (*p - '0'); p++; }
  while (*p == ' ' || *p == '\n' || *p == '\r') p++;
  while (*p >= '0' && *p <= '9') { cases = cases * 10 + (*p - '0'); p++; }
  Free(txt);

  for (i = 0; i < cases; i++) {
    s = AiwniosSocket(0, 0);
    if (!s || s->os_sock < 0) {
      if (s) Free(s);
    } else {
      na = NetAddrNew("127.0.0.1", port);
      n = NetConnectTimeout(s->os_sock, na, 2000);
      NetAddrDel(na);
      if (n >= 0) {
        NetSetOpt(s->os_sock, NET_OPT_NODELAY, 1);
        NetSetOpt(s->os_sock, NET_OPT_NONBLOCK, 1);
        MemSet(&s->io, 0, sizeof(CDolIo));
        s->io.sock = s->os_sock;
        if (AiwniosUpgradeWs(s, "127.0.0.1", "/irc", "text.ircv3.net")) {
          ok_cnt++;
          n = AiwniosRecvFrom(s, buf, 128, 0, NULL, 0);
          n = AiwniosRecvFrom(s, buf, 128, 0, NULL, 0);
          if (n > 0) AiwniosSendTo(s, "PONG :test\r\n", 12, 0, NULL, 0);
          // Test tiny buffer edge case
          AiwniosRecvFrom(s, buf, 0, 0, NULL, 0);
        }
      }
      AiwniosClose(s);
    }
  }
  "HOLYIRC_FUZZ_CLIENT_DONE cases=%d upgraded=%d\n", cases, ok_cnt;
  ExitAiwnios(0);
}
RunHolyIrcFuzzClient;
'''


def check_no_asan_errors(text, label):
    bad_markers = [
        "AIWN BOUNDS",
        "AddressSanitizer",
        "Segmentation fault",
        "SIGSEGV",
        "SIGABRT",
        "SIGBUS",
        "out-of-bounds",
        "[0]::",
    ]
    for marker in bad_markers:
        if marker in text:
            lines = [ln for ln in text.splitlines() if marker in ln]
            preview = "\n  ".join(lines[:5])
            raise AssertionError(f"{label} triggered {marker}:\n  {preview}")


def raw_send_recv(host, port, payload, use_tls=False, timeout=0.15):
    data = b""
    try:
        sock = socket.create_connection((host, port), timeout=timeout)
        sock.settimeout(timeout)
        if use_tls:
            ctx = ssl.create_default_context()
            ctx.check_hostname = False
            ctx.verify_mode = ssl.CERT_NONE
            ctx.minimum_version = ssl.TLSVersion.TLSv1_3
            sock = ctx.wrap_socket(sock, server_hostname="localhost")
        sock.sendall(payload)
        try:
            data = sock.recv(4096)
        except (socket.timeout, OSError, ssl.SSLError):
            pass
        sock.close()
    except (socket.timeout, OSError, ssl.SSLError):
        pass
    return data


def ws_upgrade(host, port, use_tls=False, timeout=2.0):
    raw_sock = socket.create_connection((host, port), timeout=timeout)
    raw_sock.settimeout(timeout)
    if use_tls:
        ctx = ssl.create_default_context()
        ctx.check_hostname = False
        ctx.verify_mode = ssl.CERT_NONE
        ctx.minimum_version = ssl.TLSVersion.TLSv1_3
        sock = ctx.wrap_socket(raw_sock, server_hostname="localhost")
    else:
        sock = raw_sock
    key = base64.b64encode(os.urandom(16)).decode()
    exp_acc = base64.b64encode(
        hashlib.sha1((key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode()).digest()
    ).decode()
    sock.sendall(
        f"GET /ws/echo HTTP/1.1\r\nHost: localhost\r\nUpgrade: websocket\r\n"
        f"Connection: Upgrade\r\nSec-WebSocket-Key: {key}\r\nSec-WebSocket-Version: 13\r\n\r\n".encode()
    )
    resp = b""
    while b"\r\n\r\n" not in resp and len(resp) < 4096:
        chunk = sock.recv(4096)
        if not chunk:
            break
        resp += chunk
    if b"101 Switching Protocols" not in resp or exp_acc.encode() not in resp:
        sock.close()
        return None
    return sock


def fuzz_http1_wave(host, port, rng, count):
    # Targeted HTTP/1.1 smuggling, header overflow, NUL, chunked overflow payloads
    targeted = [
        # TE + CL smuggling
        b"POST /api/echo HTTP/1.1\r\nHost: a\r\nTransfer-Encoding: chunked\r\nContent-Length: 4\r\n\r\n0\r\n\r\n",
        # Duplicate conflicting Content-Length (early)
        b"POST /api/echo HTTP/1.1\r\nHost: a\r\nContent-Length: 5\r\nContent-Length: 10\r\n\r\nhello",
        # Duplicate conflicting Content-Length at header #35 (tests overflow list check!)
        (
            b"POST /api/echo HTTP/1.1\r\nHost: a\r\nContent-Length: 5\r\n"
            + b"".join(f"X-Pad-{i}: v\r\n".encode() for i in range(36))
            + b"Content-Length: 99\r\n\r\nhello"
        ),
        # Non-chunked Transfer-Encoding
        b"POST /api/echo HTTP/1.1\r\nHost: a\r\nTransfer-Encoding: gzip\r\n\r\nbody",
        # Chunked hex overflow
        b"POST /api/echo HTTP/1.1\r\nHost: a\r\nTransfer-Encoding: chunked\r\n\r\nFFFFFFFFFFFFFFFF\r\n",
        # Chunked negative / garbage size
        b"POST /api/echo HTTP/1.1\r\nHost: a\r\nTransfer-Encoding: chunked\r\n\r\n-5\r\nhello\r\n0\r\n\r\n",
        # Chunked huge line (>64 bytes)
        b"POST /api/echo HTTP/1.1\r\nHost: a\r\nTransfer-Encoding: chunked\r\n\r\n" + b"1" * 100 + b"\r\n",
        # Chunked bad terminator
        b"POST /api/echo HTTP/1.1\r\nHost: a\r\nTransfer-Encoding: chunked\r\n\r\n2\r\nhiXX0\r\n\r\n",
        # Embedded NUL in header block before TE header
        b"POST /api/echo HTTP/1.1\r\nHost: a\x00\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n\r\n",
        # Very long URL (>1024B)
        b"GET /" + b"a" * 1500 + b" HTTP/1.1\r\nHost: a\r\n\r\n",
        # 60 headers
        b"GET / HTTP/1.1\r\nHost: a\r\n" + b"".join(f"X-H-{i}: {'v'*20}\r\n".encode() for i in range(60)) + b"\r\n",
        # %00 and traversal
        b"GET /doc/../../etc/passwd HTTP/1.1\r\nHost: a\r\n\r\n",
        b"GET /doc/%2e%2e/%2e%2e/etc/passwd HTTP/1.1\r\nHost: a\r\n\r\n",
        b"GET /doc/foo%00bar HTTP/1.1\r\nHost: a\r\n\r\n",
        b"GET /doc/..\\..\\etc\\passwd HTTP/1.1\r\nHost: a\r\n\r\n",
        b"GET /doc/C:/etc/passwd HTTP/1.1\r\nHost: a\r\n\r\n",
        # Truncated request line / abrupt EOF
        b"GET /",
        b"POST /api/echo HTTP/1.1\r\nHost: a\r\nContent-Length: 1000\r\n\r\nhi",
        b"GET / HTTP/1.1\r\nX-A: 1",
    ]
    for p in targeted:
        raw_send_recv(host, port, p)

    # Security regression checks: dup CL at #35+, embedded NUL in headers, TE: gzip MUST be rejected
    smuggle_checks = [
        (
            "dup_cl_overflow_list",
            b"POST /api/echo HTTP/1.1\r\nHost: a\r\nContent-Length: 5\r\n"
            + b"".join(f"X-Pad-{i}: v\r\n".encode() for i in range(36))
            + b"Content-Length: 99\r\nConnection: close\r\n\r\nhello",
        ),
        (
            "embedded_nul_hdr",
            b"POST /api/echo HTTP/1.1\r\nHost: a\x00\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n0\r\n\r\n",
        ),
        (
            "non_chunked_te",
            b"POST /api/echo HTTP/1.1\r\nHost: a\r\nTransfer-Encoding: gzip\r\nConnection: close\r\n\r\nbody",
        ),
    ]
    for name, payload in smuggle_checks:
        resp = raw_send_recv(host, port, payload, timeout=0.5)
        if b"200 OK" in resp:
            raise AssertionError(f"HTTP smuggling regression {name} was accepted with 200 OK!")

    for _ in range(count):
        mode = rng.randrange(5)
        if mode == 0:
            # Pure random bytes
            n = rng.randrange(1, 1024)
            p = rng.randbytes(n)
        elif mode == 1:
            # Mutated request line + random headers
            meth = rng.choice([b"GET", b"POST", b"PUT", b"DELETE", b"FUZZ", b"A" * 30])
            path = b"/" + rng.choice([b"", b"api/echo", b"api/info", b"doc/../x", b"a%00b", b"x" * 1100])
            hdrs = b"".join(
                f"X-{i}: ".encode() + rng.randbytes(rng.randrange(1, 40)).replace(b"\r", b"").replace(b"\n", b"") + b"\r\n"
                for i in range(rng.randrange(1, 45))
            )
            p = meth + b" " + path + b" HTTP/1.1\r\n" + hdrs + b"\r\n"
        elif mode == 2:
            # Mutated chunked request
            csize = rng.choice([b"0", b"1", b"F", b"FFFFFFFF", b"7FFFFFFFFFFFFFFF", b"ZZZ", b"10;ext=1"])
            body = csize + b"\r\n" + rng.randbytes(rng.randrange(0, 64)) + b"\r\n0\r\n\r\n"
            p = b"POST /api/echo HTTP/1.1\r\nHost: x\r\nTransfer-Encoding: chunked\r\n\r\n" + body
        elif mode == 3:
            # Mutated Content-Length + short/long body + cookies
            cl = rng.choice([b"-1", b"+10", b"0", b"5", b"99999999999999", b"abc", b"10"])
            ck = b"a=" + b"x" * rng.choice([10, 150, 600]) + b"; b=2"
            p = (
                b"POST /api/echo HTTP/1.1\r\nHost: x\r\nCookie: " + ck
                + b"\r\nContent-Length: " + cl + b"\r\n\r\n"
                + rng.randbytes(rng.randrange(0, 32))
            )
        else:
            # Mutated JSON POST body
            body = rng.randbytes(rng.randrange(1, 300))
            p = (
                b"POST /api/profile HTTP/1.1\r\nHost: x\r\nContent-Type: application/json\r\n"
                + f"Content-Length: {len(body)}\r\n\r\n".encode() + body
            )
        raw_send_recv(host, port, p)


def fuzz_holycgi_wave(host, port, rng, count):
    # Targeted stack overflow & XSS/CRLF/traversal tests on HolyCGI routes
    targeted = [
        b"GET /cgi/admin?video=" + b"A" * 900 + b" HTTP/1.1\r\nHost: x\r\n\r\n",
        b"GET /cgi/comment?for=" + b"B" * 900 + b" HTTP/1.1\r\nHost: x\r\n\r\n",
        b"GET /cgi/admin?video=%3Cscript%3Ealert(1)%3C/script%3E%22%27 HTTP/1.1\r\nHost: x\r\n\r\n",
        b"GET /cgi/comment?for=test%0d%0aSet-Cookie:%20evil=1 HTTP/1.1\r\nHost: x\r\n\r\n",
        b"GET /cgi/doc/../../etc/passwd HTTP/1.1\r\nHost: x\r\n\r\n",
        b"GET /cgi/doc/%2e%2e/%2e%2e/Src/Kernel.HC HTTP/1.1\r\nHost: x\r\n\r\n",
        b"GET /cgi/doc/README.DD HTTP/1.1\r\nHost: x\r\n\r\n",
    ]
    for p in targeted:
        raw_send_recv(host, port, p)

    # Regression check: long video/for query params must return 200 cleanly without overflowing stack
    for path in (b"/cgi/admin?video=" + b"A" * 900, b"/cgi/comment?for=" + b"B" * 900):
        resp = raw_send_recv(
            host,
            port,
            b"GET " + path + b" HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n",
            timeout=1.0,
        )
        if b"200 OK" not in resp:
            raise AssertionError(f"HolyCGI long query regression failed for {path[:30]!r}: {resp[:80]!r}")

    for _ in range(count):
        ep = rng.choice([b"/cgi/admin", b"/cgi/comment"])
        if rng.randrange(2) == 0:
            qval = rng.choice([
                b"v" * rng.randrange(1, 950),
                b"%3Cimg+src=x+onerror=1%3E",
                b"%00%2e%2e%5c",
                b"a=1&b=" + b"k" * 400 + b"&c=3",
            ])
            key = b"video" if ep == b"/cgi/admin" else b"for"
            p = b"GET " + ep + b"?" + key + b"=" + qval + b" HTTP/1.1\r\nHost: x\r\n\r\n"
        else:
            body = (
                b"video_admin_pass=" + b"p" * rng.randrange(0, 400)
                + b"&video_delete=1&from=" + b"u" * rng.randrange(0, 200)
                + b"&message=" + b"m" * rng.randrange(0, 700)
            )
            p = (
                b"POST " + ep + b" HTTP/1.1\r\nHost: x\r\n"
                + b"Content-Type: application/x-www-form-urlencoded\r\n"
                + f"Content-Length: {len(body)}\r\n\r\n".encode() + body
            )
        raw_send_recv(host, port, p)


def fuzz_ws_wave(host, port, rng, count):
    bad_frames = [
        bytes([0x91, 0x80, 1, 2, 3, 4]),             # RSV1 set
        bytes([0xA1, 0x80, 1, 2, 3, 4]),             # RSV2 set
        bytes([0xC1, 0x80, 1, 2, 3, 4]),             # RSV3 set
        bytes([0x89, 0xFE, 0x00, 0x7E, 1, 2, 3, 4]) + b"x" * 126,  # PING > 125B
        bytes([0x09, 0x80, 1, 2, 3, 4]),             # fragmented PING (FIN=0)
        bytes([0x81, 0xFF]) + struct.pack(">Q", 0xFFFFFFFFFFFFFFFF),  # huge 64-bit len
        bytes([0x81, 0xFF]) + struct.pack(">Q", 0x7FFFFFFFFFFFFFFF),  # max signed len
        bytes([0x81, 0xFE, 0xFF, 0xFF, 1, 2, 3, 4]),  # truncated 65535B frame
        bytes([0x81, 0x05]) + b"hello",              # unmasked text frame
        bytes([0x88, 0x82, 0, 0, 0, 0, 0x03, 0xEA]), # close frame
    ]
    for frame in bad_frames:
        s = ws_upgrade(host, port, use_tls=False)
        if s:
            try:
                s.sendall(frame)
                try:
                    s.recv(1024)
                except (socket.timeout, OSError):
                    pass
            finally:
                s.close()

    for _ in range(count):
        s = ws_upgrade(host, port, use_tls=False)
        if not s:
            continue
        try:
            b0 = rng.randrange(256)
            b1 = rng.randrange(256)
            extra = rng.randbytes(rng.randrange(0, 80))
            s.sendall(bytes([b0, b1]) + extra)
            try:
                s.recv(1024)
            except (socket.timeout, OSError):
                pass
        except OSError:
            pass
        finally:
            s.close()


def fuzz_tls_wave(host, port, rng, count):
    # Targeted TLS 1.3 ClientHello / CCS flood / plaintext alert / bad record tests
    targeted = [
        # Truncated record header
        b"\x16\x03\x01",
        # Oversized record length (> 16384 + 256)
        b"\x16\x03\x03\x45\x00" + b"\x00" * 64,
        # CCS flood during handshake
        (b"\x14\x03\x03\x00\x01\x01") * 10,
        # Plaintext fatal alert
        b"\x15\x03\x03\x00\x02\x02\x28",
        # Invalid ClientHello length
        b"\x16\x03\x01\x00\x30\x01\x00\x00\x2c" + b"\x03\x03" + b"\x11" * 44,
        # Fake appdata record before handshake
        b"\x17\x03\x03\x00\x20" + b"\xaa" * 32,
        # Garbage bytes
        b"GET / HTTP/1.1\r\nHost: tls\r\n\r\n",
    ]
    for p in targeted:
        raw_send_recv(host, port, p, use_tls=False, timeout=0.5)

    for _ in range(count):
        mode = rng.randrange(4)
        if mode == 0:
            p = rng.randbytes(rng.randrange(1, 512))
        elif mode == 1:
            # Synthesized mutated TLS Handshake record containing ClientHello
            body = b"\x01\x00" + struct.pack(">H", rng.randrange(0, 600)) + rng.randbytes(rng.randrange(0, 400))
            p = b"\x16\x03\x01" + struct.pack(">H", len(body)) + body
        elif mode == 2:
            # CCS + mutated record
            ccs_n = rng.randrange(1, 6)
            p = (b"\x14\x03\x03\x00\x01\x01" * ccs_n) + b"\x16\x03\x03\x00\x10" + rng.randbytes(16)
        else:
            # Valid TLS 1.3 handshake followed by malformed raw ciphertext/HTTP
            raw_send_recv(host, port, b"BAD HTTP\r\n\r\n", use_tls=True, timeout=0.5)
            continue
        raw_send_recv(host, port, p, use_tls=False, timeout=0.5)


def fuzz_quic_wave(host, port, rng, count):
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        # 1. Undersized <1200B Initial anti-amplification probes
        for sz in (1, 6, 20, 64, 500, 1199):
            pkt = bytes([0xC0]) + struct.pack(">I", 1) + bytes([8]) + b"\x01" * 8 + bytes([0]) + b"\x00" * max(0, sz - 15)
            sock.sendto(pkt[:sz], (host, port))

        # 2. >=1200B Initial with huge varint token_len / pay_len
        for hdr_tail in (
            b"\xFF\xFF\xFF\xFF\xFF\xFF\xFF\xFF",  # max 62-bit varint token_len
            b"\x00\xFF\xFF\xFF\xFF\xFF\xFF\xFF\xFF",  # token=0, max pay_len
            b"\x00\xC0\x00\x00\x00\x00\x00\x00\x00",  # token=0, huge pay_len
        ):
            pkt = bytes([0xC0]) + struct.pack(">I", 1) + bytes([8]) + b"\x02" * 8 + bytes([0]) + hdr_tail
            pkt += b"\xAA" * (1200 - len(pkt))
            sock.sendto(pkt, (host, port))

        # 3. Bad DCID/SCID lengths (>20)
        sock.sendto(bytes([0xC0]) + struct.pack(">I", 1) + bytes([25]) + b"\x00" * 1250, (host, port))
        sock.sendto(bytes([0xC0]) + struct.pack(">I", 1) + bytes([8]) + b"\x01" * 8 + bytes([25]) + b"\x00" * 1250, (host, port))

        # 4. Random & structured Initial/Handshake/1-RTT/coalesced datagrams
        for _ in range(count):
            mode = rng.randrange(4)
            if mode == 0:
                sock.sendto(rng.randbytes(rng.randrange(1, 1400)), (host, port))
            elif mode == 1:
                # >=1200B Initial with random payload
                dcid_len = rng.choice([0, 4, 8, 20, 21])
                scid_len = rng.choice([0, 8, 20])
                hdr = bytes([0xC0 | rng.randrange(16)]) + struct.pack(">I", 1)
                hdr += bytes([dcid_len]) + rng.randbytes(min(dcid_len, 20))
                hdr += bytes([scid_len]) + rng.randbytes(min(scid_len, 20))
                pad = rng.randbytes(max(0, 1200 - len(hdr)))
                sock.sendto(hdr + pad, (host, port))
            elif mode == 2:
                # Short header (1-RTT)
                sock.sendto(bytes([rng.randrange(0, 128)]) + rng.randbytes(rng.randrange(1, 128)), (host, port))
            else:
                # Coalesced long + short
                p1 = bytes([0xC0]) + struct.pack(">I", 1) + bytes([8]) + b"\x03" * 8 + bytes([0, 0, 20]) + rng.randbytes(20)
                p2 = bytes([0xE0]) + struct.pack(">I", 1) + bytes([8]) + b"\x03" * 8 + bytes([0, 20]) + rng.randbytes(20)
                p3 = bytes([0x40]) + b"\x03" * 8 + rng.randbytes(40)
                d = p1 + p2 + p3
                d += rng.randbytes(max(0, 1200 - len(d)))
                sock.sendto(d, (host, port))
    finally:
        sock.close()


def run_holyirc_fuzz(aiwnios_bin, stage_dir, rng):
    """Run Community/HolyIRC/CrossNetShims/Aiwnios2.HC against a malicious mock WS/IRC server."""
    cases = [
        ("bad_status", None),
        ("no_crlf", None),
        ("missing_accept", None),
        ("wrong_accept", None),
        ("prefix_accept", None),      # valid accept + "EXTRA" suffix
        ("x_prefixed_hdr", None),     # X-Sec-WebSocket-Accept: <valid>
        ("oversized_hdr", None),
        ("abrupt_eof", None),
        ("ws_rsv_set", bytes([0x91, 0x03]) + b"abc"),
        ("ws_ping_big", bytes([0x89, 0x7E, 0x00, 0x7E]) + b"p" * 126),
        ("ws_huge_len", bytes([0x81, 0x7F]) + struct.pack(">Q", 0xFFFFFFFFFFFFFFFF)),
        ("ws_empty_text", bytes([0x81, 0x00])),
        ("ws_trunc_payload", bytes([0x81, 0x20]) + b"short"),
        ("ws_close_frame", bytes([0x88, 0x02, 0x03, 0xE8])),
        ("ws_valid_plus_ping", bytes([0x89, 0x02]) + b"hi" + bytes([0x81, 0x10]) + b":s 001 n :hello\n"),
        ("ws_oversized_irc", bytes([0x81, 0x7E, 0x00, 0xC8]) + b"A" * 200),
    ]
    # Add extra randomized frame cases
    for i in range(10):
        cases.append((f"ws_rand_{i}", rng.randbytes(rng.randrange(1, 64))))

    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("127.0.0.1", 0))
    srv.listen(32)
    srv.settimeout(15.0)
    irc_port = srv.getsockname()[1]

    def server_loop():
        for idx_case, (kind, frame) in enumerate(cases):
            try:
                conn, _ = srv.accept()
                if idx_case == 0:
                    srv.settimeout(5.0)
            except socket.timeout:
                break
            conn.settimeout(1.0)
            try:
                req = b""
                while b"\r\n\r\n" not in req and len(req) < 4096:
                    chunk = conn.recv(4096)
                    if not chunk:
                        break
                    req += chunk
                key = ""
                for line in req.decode("latin1", "replace").split("\r\n"):
                    if line.lower().startswith("sec-websocket-key:"):
                        key = line.split(":", 1)[1].strip()
                acc = base64.b64encode(
                    hashlib.sha1((key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode()).digest()
                ).decode()
                if kind == "bad_status":
                    conn.sendall(b"HTTP/1.1 200 OK\r\n\r\n")
                elif kind == "no_crlf":
                    conn.sendall(b"HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket")
                elif kind == "missing_accept":
                    conn.sendall(b"HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n\r\n")
                elif kind == "wrong_accept":
                    conn.sendall(b"HTTP/1.1 101 Switching Protocols\r\nSec-WebSocket-Accept: AAAA\r\n\r\n")
                elif kind == "prefix_accept":
                    conn.sendall(f"HTTP/1.1 101 Switching Protocols\r\nSec-WebSocket-Accept: {acc}EXTRA\r\n\r\n".encode())
                elif kind == "x_prefixed_hdr":
                    conn.sendall(f"HTTP/1.1 101 Switching Protocols\r\nX-Sec-WebSocket-Accept: {acc}\r\n\r\n".encode())
                elif kind == "oversized_hdr":
                    conn.sendall(b"HTTP/1.1 101 Switching Protocols\r\nX-Big: " + b"B" * 1500 + b"\r\n\r\n")
                elif kind == "abrupt_eof":
                    pass
                else:
                    # Valid 101 upgrade + coalesce frame directly after headers to test peek_buf!
                    conn.sendall(
                        f"HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n"
                        f"Connection: Upgrade\r\nSec-WebSocket-Accept: {acc}\r\n\r\n".encode()
                        + (frame or b"")
                    )
                    try:
                        conn.recv(1024)
                    except (socket.timeout, OSError):
                        pass
            except OSError:
                pass
            finally:
                conn.close()
        srv.close()

    t = threading.Thread(target=server_loop, daemon=True)
    t.start()

    hc_path = os.path.join(stage_dir, "holyirc_fuzz_client.HC")
    cfg_path = os.path.join(stage_dir, "irc_fuzz_cfg.txt")
    log_path = os.path.join(stage_dir, "holyirc_fuzz_client.log")
    with open(hc_path, "w", encoding="ascii") as f:
        f.write(HOLYIRC_CLIENT_HC)
    with open(cfg_path, "w", encoding="ascii") as f:
        f.write(f"{irc_port} {len(cases)}\n")

    with open(log_path, "w", encoding="utf-8", errors="replace") as lf:
        proc = subprocess.run(
            [aiwnios_bin, "-a", "-c", "-t", stage_dir, "holyirc_fuzz_client.HC"],
            stdout=lf,
            stderr=subprocess.STDOUT,
            timeout=30,
        )
    t.join(timeout=3.0)
    with open(log_path, "r", encoding="utf-8", errors="replace") as lf:
        log_txt = lf.read()
    check_no_asan_errors(log_txt, "HolyIRC client")
    if proc.returncode != 0 or "HOLYIRC_FUZZ_CLIENT_DONE" not in log_txt:
        raise AssertionError(f"HolyIRC fuzz client failed rc={proc.returncode}:\n{log_txt[-1000:]}")
    # Verify rejected malicious 101 handshakes (first 8 cases MUST fail upgrade!)
    expected_upgraded = len(cases) - 8
    marker = f"upgraded={expected_upgraded}"
    if marker not in log_txt:
        raise AssertionError(
            f"HolyIRC handshake validation regression: expected {marker} in:\n{log_txt[-400:]}"
        )
    return len(cases)


def verify_health(host, p_http, p_https):
    # HTTP/1.1 health
    c = http.client.HTTPConnection(host, p_http, timeout=5)
    for path in ("/", "/cgi/admin", "/api/info"):
        c.request("GET", path)
        r = c.getresponse()
        body = r.read()
        assert r.status == 200 and len(body) > 0, f"HTTP {path} failed: status={r.status}"
    c.close()

    # HTTPS TLS 1.3 health
    ctx = ssl.create_default_context()
    ctx.check_hostname = False
    ctx.verify_mode = ssl.CERT_NONE
    ctx.minimum_version = ssl.TLSVersion.TLSv1_3
    hc = http.client.HTTPSConnection(host, p_https, timeout=5, context=ctx)
    for path in ("/", "/cgi/admin", "/api/info"):
        hc.request("GET", path)
        r = hc.getresponse()
        body = r.read()
        assert r.status == 200 and len(body) > 0, f"HTTPS {path} failed: status={r.status}"
    info = json.loads(body)
    assert info.get("tls") is True, f"HTTPS /api/info missing tls=True: {info}"
    hc.close()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("aiwnios_bin")
    ap.add_argument("stage_dir")
    ap.add_argument("--iters", type=int, default=150)
    args = ap.parse_args()

    aiwnios_bin = os.path.abspath(args.aiwnios_bin)
    stage_dir = os.path.abspath(args.stage_dir)
    iters = max(20, args.iters)
    rng = random.Random(0xD011E7F022)
    t0 = time.monotonic()

    ports_file = os.path.join(stage_dir, "dolnet_fuzz_ports.txt")
    stop_file = os.path.join(stage_dir, "dolnet_fuzz_stop.txt")
    srv_hc = os.path.join(stage_dir, "dolnet_fuzz_srv.HC")
    srv_log = os.path.join(stage_dir, "dolnet_fuzz_srv.log")

    for p in (ports_file, stop_file):
        if os.path.exists(p):
            os.remove(p)

    deadline = max(60.0, iters * 0.35)
    with open(srv_hc, "w", encoding="ascii") as f:
        f.write(SERVER_HC_TMPL.replace("__DEADLINE__", f"{deadline:.1f}"))

    log_fp = open(srv_log, "w", encoding="utf-8", errors="replace")
    proc = subprocess.Popen(
        [aiwnios_bin, "-a", "-c", "-t", stage_dir, "dolnet_fuzz_srv.HC"],
        stdout=log_fp,
        stderr=subprocess.STDOUT,
    )

    try:
        wait_end = time.monotonic() + 15.0
        while not os.path.exists(ports_file):
            if proc.poll() is not None:
                log_fp.flush()
                with open(srv_log, "r", encoding="utf-8", errors="replace") as rf:
                    raise RuntimeError(f"Server exited early rc={proc.returncode}:\n{rf.read()}")
            if time.monotonic() > wait_end:
                raise RuntimeError("Timed out waiting for DolNet fuzz server")
            time.sleep(0.05)

        with open(ports_file, "r", encoding="ascii") as pf:
            p_http, p_https, p_quic = [int(x) for x in pf.read().strip().split()]

        # Scale waves across total iters
        w_http = max(15, iters * 2 // 5)
        w_cgi = max(10, iters // 5)
        w_ws = max(10, iters // 5)
        w_tls = max(10, iters // 5)
        w_quic = max(20, iters * 2 // 5)

        fuzz_http1_wave("127.0.0.1", p_http, rng, w_http)
        fuzz_holycgi_wave("127.0.0.1", p_http, rng, w_cgi)
        fuzz_ws_wave("127.0.0.1", p_http, rng, w_ws)
        fuzz_tls_wave("127.0.0.1", p_https, rng, w_tls)
        fuzz_quic_wave("127.0.0.1", p_quic, rng, w_quic)
        irc_cases = run_holyirc_fuzz(aiwnios_bin, stage_dir, rng)

        # Verify server stayed healthy across all waves
        verify_health("127.0.0.1", p_http, p_https)
    finally:
        with open(stop_file, "w", encoding="ascii") as sf:
            sf.write("stop\n")
        try:
            proc.wait(timeout=8)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=3)
        log_fp.close()

    with open(srv_log, "r", encoding="utf-8", errors="replace") as rf:
        srv_txt = rf.read()
    check_no_asan_errors(srv_txt, "DolNet server")
    if proc.returncode != 0:
        raise AssertionError(f"DolNet server exited with rc={proc.returncode}:\n{srv_txt[-1500:]}")

    elapsed = time.monotonic() - t0
    print(
        f"FUZZ_DOLNET_NET_PASS iters={iters} "
        f"(http={w_http} cgi={w_cgi} ws={w_ws} tls={w_tls} quic={w_quic} irc={irc_cases}) "
        f"elapsed={elapsed:.2f}s"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
