#!/usr/bin/env python3
"""Multi-protocol E2E regression test for DolNet v2:
HTTP/1.1 (Keep-Alive, chunked, JSON, cookies, ETag/304, Range/206, traversal 403,
DolDoc HTML5 + alpha-transparent RGBA PNG sprites, SSE, WebSocket ws://),
HTTPS TLS 1.3 (RFC 8446, Alt-Svc h3, WebSocket wss://),
and HTTP/3 QUIC v1 (RFC 9000/9001/9114/9204 when curl supports --http3-only).
"""

import base64
import hashlib
import http.client
import json
import os
import shutil
import socket
import ssl
import struct
import subprocess
import sys
import time
import zlib

SERVER_HC = r'''#include "DolNet/Demo.HC"

U0 RunDolNetE2EServer() {
  CDolApp *app = DemoBuildApp("DolNet");
  I64 p_http, p_https, p_quic;
  U8 pbuf[128];
  F64 deadline;

  AppInitTlsSelfSigned(app, "http/1.1");
  p_quic  = AppBindQuic(app, "127.0.0.1", 0);
  p_http  = AppBindHttp(app, "127.0.0.1", 0);
  p_https = AppBindHttps(app, "127.0.0.1", 0);
  StrPrint(pbuf, "%d %d %d\n", p_http, p_https, p_quic);
  FileWrite("dolnet_ports.txt", pbuf, StrLen(pbuf));
  "DOLNET_E2E_READY http=%d https=%d quic=%d\n", p_http, p_https, p_quic;

  deadline = tS + 30.0;
  while (tS < deadline && !FileFind("dolnet_stop.txt")) {
    AppPoll(app, 10);
  }
  AppStop(app);
  "DOLNET_E2E_STOPPED\n";
  ExitAiwnios(0);
}
RunDolNetE2EServer;
'''


def verify_png_rgba(data, exp_w=96, exp_h=96):
    assert data[:8] == b"\x89PNG\r\n\x1a\n", "bad PNG sig"
    pos = 8
    idat = bytearray()
    w = h = ct = 0
    while pos < len(data):
        ln, typ = struct.unpack(">I4s", data[pos : pos + 8])
        body = data[pos + 8 : pos + 8 + ln]
        (crc,) = struct.unpack(">I", data[pos + 8 + ln : pos + 12 + ln])
        assert (zlib.crc32(data[pos + 4 : pos + 8 + ln]) & 0xFFFFFFFF) == crc, f"bad CRC in {typ}"
        if typ == b"IHDR":
            w, h, _bd, ct = struct.unpack(">IIBB", body[:10])
        elif typ == b"IDAT":
            idat.extend(body)
        elif typ == b"IEND":
            break
        pos += 12 + ln
    raw = zlib.decompress(bytes(idat))
    row = 1 + w * 4
    assert w == exp_w and h == exp_h and ct == 6, f"dims={w}x{h} ct={ct}"
    corner_a = raw[1 + 3]
    center_a = raw[48 * row + 1 + 48 * 4 + 3]
    assert corner_a == 0 and center_a == 255, f"corner_a={corner_a} center_a={center_a}"
    return True


def test_ws(host, port, use_tls, msg_text):
    raw_sock = socket.create_connection((host, port), timeout=5)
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
    while b"\r\n\r\n" not in resp:
        chunk = sock.recv(4096)
        if not chunk:
            break
        resp += chunk
    assert b"101 Switching Protocols" in resp and exp_acc.encode() in resp, f"bad ws upgrade: {resp!r}"
    data = msg_text.encode()
    mask = b"\x12\x34\x56\x78"
    masked = bytes(data[i] ^ mask[i & 3] for i in range(len(data)))
    sock.sendall(bytes([0x81, 0x80 | len(data)]) + mask + masked)
    h = sock.recv(2)
    plen = h[1] & 0x7F
    reply = sock.recv(plen).decode()
    sock.sendall(bytes([0x88, 0x82]) + mask + bytes([0x03 ^ mask[0], 0xE8 ^ mask[1]]))
    sock.close()
    return reply


def curl_supports_http3():
    curl = shutil.which("curl")
    if not curl:
        return False
    try:
        out = subprocess.check_output([curl, "--version"], text=True, stderr=subprocess.STDOUT)
        return "HTTP3" in out or "ngtcp2" in out
    except Exception:
        return False


def main():
    if len(sys.argv) < 3:
        print(f"usage: {sys.argv[0]} <aiwnios_bin> <stage_dir>", file=sys.stderr)
        sys.exit(2)

    aiwn_bin = os.path.abspath(sys.argv[1])
    stage = os.path.abspath(sys.argv[2])
    srv_hc = os.path.join(stage, "run_dolnet_e2e.HC")
    ports_file = os.path.join(stage, "dolnet_ports.txt")
    stop_file = os.path.join(stage, "dolnet_stop.txt")
    log_file = os.path.join(stage, "dolnet_e2e_srv.log")

    for p in (ports_file, stop_file):
        if os.path.exists(p):
            os.remove(p)
    with open(srv_hc, "w", encoding="ascii") as f:
        f.write(SERVER_HC)

    log_fp = open(log_file, "w", encoding="utf-8", errors="replace")
    proc = subprocess.Popen(
        [aiwn_bin, "-c", "-t", stage, "run_dolnet_e2e.HC"],
        cwd=stage,
        stdout=log_fp,
        stderr=subprocess.STDOUT,
    )

    fails = 0
    checks = 0

    def check(name, cond, detail=""):
        nonlocal fails, checks
        checks += 1
        if cond:
            print(f"PASS {name}")
        else:
            print(f"FAIL {name}: {detail}")
            fails += 1

    try:
        deadline = time.monotonic() + 15.0
        while time.monotonic() < deadline:
            if os.path.exists(ports_file) and os.path.getsize(ports_file) > 0:
                break
            if proc.poll() is not None:
                break
            time.sleep(0.05)

        if not os.path.exists(ports_file) or os.path.getsize(ports_file) == 0:
            log_fp.flush()
            with open(log_file, encoding="utf-8", errors="replace") as lf:
                print("Server failed to start:\n" + lf.read(), file=sys.stderr)
            return 1

        with open(ports_file, encoding="ascii") as pf:
            p_http, p_https, p_quic = map(int, pf.read().strip().split())
        print(f"DolNet E2E ports: HTTP={p_http} HTTPS={p_https} QUIC={p_quic}")

        # 1. HTTP/1.1 Keep-Alive + Live In-Memory DolDoc HTML5 + Embedded Transparent PNG Sprite
        conn = http.client.HTTPConnection("127.0.0.1", p_http, timeout=5)
        conn.request("GET", "/")
        r = conn.getresponse()
        home = r.read().decode("utf-8", "replace")
        check(
            "HTTP1 GET / DolDoc HTML5",
            r.status == 200
            and "data:image/png;base64," in home
            and '<details class="dd-tree"' in home
            and "dd-blink" in home,
            f"status={r.status} len={len(home)}",
        )
        if "data:image/png;base64," in home:
            b64_start = home.index("data:image/png;base64,") + len("data:image/png;base64,")
            b64_end = home.index('"', b64_start)
            emb_png = base64.b64decode(home[b64_start:b64_end])
            check("DolDoc Embedded Sprite PNG valid+alpha", verify_png_rgba(emb_png, 96, 96))
        else:
            check("DolDoc Embedded Sprite PNG valid+alpha", False, "missing data URI")

        # 2. Keep-Alive reuse on same TCP socket for /sprite/badge.png
        conn.request("GET", "/sprite/badge.png")
        r = conn.getresponse()
        png_bytes = r.read()
        check(
            "HTTP1 Keep-Alive GET /sprite/badge.png",
            r.status == 200
            and r.getheader("Content-Type") == "image/png"
            and verify_png_rgba(png_bytes, 96, 96),
        )

        # 3. Route params + query + Set-Cookie + Cookie echo + Security middleware
        conn.request("GET", "/api/users/terry?role=king")
        r = conn.getresponse()
        u_json = json.loads(r.read())
        sc = r.getheader("Set-Cookie") or ""
        check(
            "HTTP1 Params+Query+SetCookie",
            r.status == 200
            and u_json == {"id": "terry", "role": "king", "proto": "HTTP/1.1"}
            and "sid=terry" in sc
            and "HttpOnly" in sc,
            f"{u_json} sc={sc}",
        )
        conn.request("GET", "/api/info", headers={"Cookie": "sid=terry; theme=classic"})
        r = conn.getresponse()
        i_json = json.loads(r.read())
        check(
            "HTTP1 Cookie parse + MwSecurityHeaders",
            i_json.get("cookie_session") == "terry"
            and r.getheader("X-Content-Type-Options") == "nosniff",
            f"{i_json}",
        )

        # 4. 405 Method Not Allowed with Allow header
        conn.request("DELETE", "/api/info")
        r = conn.getresponse()
        r.read()
        check(
            "HTTP1 405 Method Not Allowed",
            r.status == 405 and "GET" in (r.getheader("Allow") or ""),
            f"status={r.status} allow={r.getheader('Allow')}",
        )

        # 5. DolDoc Mount: dir index, .HC HTML5 highlight, ?raw=1 ETag/304, Range/206, traversal 403
        conn.request("GET", "/doc/")
        r = conn.getresponse()
        idx = r.read().decode("utf-8", "replace")
        check("DolDoc Mount dir index", r.status == 200 and "Crypto.HC" in idx and "DolDoc" in idx)

        conn.request("GET", "/doc/Crypto.HC")
        r = conn.getresponse()
        dd_html = r.read().decode("utf-8", "replace")
        check("DolDoc Mount .HC -> HTML5 highlight", r.status == 200 and 'class="dd-doc"' in dd_html and "Sha256" in dd_html)

        conn.request("GET", "/doc/Crypto.HC?raw=1")
        r = conn.getresponse()
        raw_file = r.read()
        etag = r.getheader("ETag")
        check("Static ?raw=1 + ETag", r.status == 200 and bool(etag) and len(raw_file) > 1000)

        conn.request("GET", "/doc/Crypto.HC?raw=1", headers={"If-None-Match": etag})
        r = conn.getresponse()
        r.read()
        check("Static If-None-Match -> 304", r.status == 304, f"status={r.status}")

        conn.request("GET", "/doc/Crypto.HC?raw=1", headers={"Range": "bytes=0-63"})
        r = conn.getresponse()
        part = r.read()
        check(
            "Static Range -> 206 Partial Content",
            r.status == 206
            and len(part) == 64
            and part == raw_file[:64]
            and (r.getheader("Content-Range") or "").startswith("bytes 0-63/"),
        )

        conn.request("GET", "/doc/..%2FREADME.md")
        r = conn.getresponse()
        r.read()
        check("Path traversal blocked (403)", r.status == 403, f"status={r.status}")

        # 5b. HolyC-native struct reflection (`lastclass` + `format "..."` + `json "..."`)
        conn.request("GET", "/profile/form")
        r = conn.getresponse()
        form_html = r.read().decode("utf-8", "replace")
        check(
            "HolyC Reflect GET /profile/form",
            r.status == 200
            and "Full Name" in form_html
            and "Active Citizen" in form_html
            and 'type="checkbox"' in form_html
            and "<textarea" in form_html
            and 'maxlength="63"' in form_html
            and "secret_pin" not in form_html,
            form_html[:300],
        )

        form_body = "name=HolyC+King&level=42&rating=8.5&active=1&bio=Pure+Reflection"
        conn.request(
            "POST",
            "/profile/form",
            body=form_body,
            headers={"Content-Type": "application/x-www-form-urlencoded"},
        )
        r = conn.getresponse()
        fp_json = json.loads(r.read())
        check(
            "HolyC Reflect POST /profile/form -> ResJsonClass",
            r.status == 200
            and fp_json.get("full_name") == "HolyC King"
            and fp_json.get("level") == 42
            and abs(fp_json.get("rating", 0) - 8.5) < 1e-3
            and fp_json.get("active") is True
            and fp_json.get("bio") == "Pure Reflection"
            and "secret_pin" not in fp_json,
            f"{fp_json}",
        )

        prof_in = json.dumps({
            "full_name": "Ada",
            "level": 99,
            "rating": 9.75,
            "active": False,
            "bio": "Analytical Engine",
            "secret_pin": 777,
        })
        conn.request(
            "POST",
            "/api/profile",
            body=prof_in,
            headers={"Content-Type": "application/json"},
        )
        r = conn.getresponse()
        pj = json.loads(r.read())
        check(
            "HolyC Reflect POST /api/profile (ReqJsonClass+ResJsonClass)",
            r.status == 200
            and pj.get("full_name") == "Ada"
            and pj.get("level") == 100
            and pj.get("active") is False
            and pj.get("bio") == "Analytical Engine"
            and "secret_pin" not in pj,
            f"{pj}",
        )
        conn.close()

        # 6. Transfer-Encoding: chunked POST + JSON parse
        s = socket.create_connection(("127.0.0.1", p_http), timeout=5)
        payload = b'{"msg":"hi holyc","num":777}'
        c1, c2 = payload[:10], payload[10:]
        req_raw = (
            b"POST /api/echo HTTP/1.1\r\nHost: localhost\r\n"
            b"Transfer-Encoding: chunked\r\nConnection: close\r\n\r\n"
            + f"{len(c1):x}\r\n".encode()
            + c1
            + b"\r\n"
            + f"{len(c2):x}\r\n".encode()
            + c2
            + b"\r\n0\r\n\r\n"
        )
        s.sendall(req_raw)
        resp = b""
        while True:
            ch = s.recv(4096)
            if not ch:
                break
            resp += ch
        s.close()
        _hdrs, body = resp.split(b"\r\n\r\n", 1)
        ej = json.loads(body)
        check("HTTP1 Chunked POST + JSON", ej == {"method": "POST", "body_len": 28, "msg": "hi holyc", "num": 777}, f"{ej}")

        # 7. SSE live stream
        conn2 = http.client.HTTPConnection("127.0.0.1", p_http, timeout=5)
        conn2.request("GET", "/sse/ticks")
        r = conn2.getresponse()
        sse_body = r.read().decode("utf-8", "replace")
        check(
            "HTTP1 SSE /sse/ticks",
            r.status == 200
            and "text/event-stream" in (r.getheader("Content-Type") or "")
            and sse_body.count("event: tick") == 3,
        )
        conn2.close()

        # 8. WebSocket ws:// and wss:// (TLS 1.3)
        check("WebSocket ws:// echo", test_ws("127.0.0.1", p_http, False, "hello dolnet") == "echo:hello dolnet")
        check("WebSocket wss:// (TLS 1.3) echo", test_ws("127.0.0.1", p_https, True, "secure wss!") == "echo:secure wss!")

        # 9. HTTPS TLS 1.3 (pure Python ssl, no curl dependency) + Alt-Svc h3 header + DolDoc HTML5
        tctx = ssl.create_default_context()
        tctx.check_hostname = False
        tctx.verify_mode = ssl.CERT_NONE
        tctx.minimum_version = ssl.TLSVersion.TLSv1_3
        hconn = http.client.HTTPSConnection("127.0.0.1", p_https, timeout=5, context=tctx)
        hconn.request("GET", "/api/info")
        r = hconn.getresponse()
        tls_info = json.loads(r.read())
        alt_svc = r.getheader("Alt-Svc") or ""
        check(
            "HTTPS TLS 1.3 /api/info + Alt-Svc h3",
            r.status == 200 and tls_info.get("tls") is True and f'h3=":{p_quic}"' in alt_svc,
            f"status={r.status} alt={alt_svc} info={tls_info}",
        )
        hconn.request("GET", "/")
        r = hconn.getresponse()
        tls_home = r.read().decode("utf-8", "replace")
        check("HTTPS TLS 1.3 Keep-Alive DolDoc+Sprite HTML5", r.status == 200 and "data:image/png;base64," in tls_home)
        hconn.close()

        # 10. HTTP/3 QUIC v1 via curl --http3-only (when host curl has HTTP3/ngtcp2)
        if curl_supports_http3():
            h3_info = json.loads(
                subprocess.check_output(
                    ["curl", "--http3-only", "-sk", "--max-time", "5", f"https://localhost:{p_quic}/api/info"],
                    text=True,
                )
            )
            check("HTTP/3 QUIC v1 /api/info", h3_info.get("protocol") == "HTTP/3" and h3_info.get("http3") is True)

            h3_user = json.loads(
                subprocess.check_output(
                    ["curl", "--http3-only", "-sk", "--max-time", "5", f"https://localhost:{p_quic}/api/users/quic42?role=speed"],
                    text=True,
                )
            )
            check("HTTP/3 QUIC v1 Route Params+Query", h3_user == {"id": "quic42", "role": "speed", "proto": "HTTP/3"})

            h3_png = subprocess.check_output(
                ["curl", "--http3-only", "-sk", "--max-time", "5", f"https://localhost:{p_quic}/sprite/badge.png"]
            )
            check("HTTP/3 QUIC v1 Multi-packet RGBA PNG", verify_png_rgba(h3_png, 96, 96))

            h3_home = subprocess.check_output(
                ["curl", "--http3-only", "-sk", "--max-time", "5", f"https://localhost:{p_quic}/"],
                text=True,
            )
            check(
                "HTTP/3 QUIC v1 Live DolDoc+Sprite HTML5",
                "Served over" in h3_home and "HTTP/3" in h3_home and "data:image/png;base64," in h3_home,
            )
        else:
            print("SKIP HTTP/3 QUIC v1 live curl checks (host curl lacks HTTP3/ngtcp2)")

        # 11. Argon2id (salt + server pepper) Auth + HMAC-SHA256 signed HttpOnly cookie
        ac = http.client.HTTPConnection("127.0.0.1", p_http, timeout=10)
        reg_body = json.dumps({"username": "terry_e2e", "password": "holy-c-password", "role": "admin"}).encode()
        ac.request("POST", "/auth/register", body=reg_body, headers={"Content-Type": "application/json"})
        r = ac.getresponse()
        rj = json.loads(r.read())
        check("Argon2id POST /auth/register (201 + salt+pepper)", r.status == 201 and rj.get("kdf") == "argon2id-salt-pepper", f"{r.status} {rj}")

        ac.request("POST", "/auth/register", body=reg_body, headers={"Content-Type": "application/json"})
        r = ac.getresponse(); r.read()
        check("Argon2id duplicate register -> 409", r.status == 409, f"status={r.status}")

        bad_login = json.dumps({"username": "terry_e2e", "password": "wrong-password"}).encode()
        ac.request("POST", "/auth/login", body=bad_login, headers={"Content-Type": "application/json"})
        r = ac.getresponse(); r.read()
        check("Argon2id POST /auth/login wrong password -> 401", r.status == 401, f"status={r.status}")

        good_login = json.dumps({"username": "terry_e2e", "password": "holy-c-password"}).encode()
        ac.request("POST", "/auth/login", body=good_login, headers={"Content-Type": "application/json"})
        r = ac.getresponse()
        lj = json.loads(r.read())
        sc = r.getheader("Set-Cookie") or ""
        sess_cookie = sc.split(";", 1)[0] if "dolnet_sess=" in sc else ""
        check("Argon2id POST /auth/login -> 200 + HttpOnly cookie", r.status == 200 and lj.get("authenticated") is True and "HttpOnly" in sc and bool(sess_cookie), f"{r.status} {sc}")

        ac.request("GET", "/auth/me")
        r = ac.getresponse(); r.read()
        check("GET /auth/me unauthenticated -> 401", r.status == 401, f"status={r.status}")

        ac.request("GET", "/auth/me", headers={"Cookie": sess_cookie + "0"})
        r = ac.getresponse(); r.read()
        check("GET /auth/me tampered HMAC cookie -> 401", r.status == 401, f"status={r.status}")

        ac.request("GET", "/auth/me", headers={"Cookie": sess_cookie})
        r = ac.getresponse()
        mj = json.loads(r.read())
        check("GET /auth/me valid HMAC session -> 200", r.status == 200 and mj.get("username") == "terry_e2e" and mj.get("role") == "admin", f"{r.status} {mj}")

        # 12. DolNet/DB.HC Notes CRUD + Search + Reflected HTML5 Form + Live DolDoc DB Viewer
        ac.request("GET", "/api/notes")
        r = ac.getresponse()
        nj = json.loads(r.read())
        check("DB.HC GET /api/notes seeded", r.status == 200 and nj.get("total", 0) >= 1, f"{nj}")

        new_note = json.dumps({"title": "Temple Note", "author": "terry_e2e", "body": "CRC32 WAL rocks", "pinned": True}).encode()
        ac.request("POST", "/api/notes", body=new_note, headers={"Content-Type": "application/json"})
        r = ac.getresponse()
        cn = json.loads(r.read())
        nid = cn.get("id", 0)
        check("DB.HC POST /api/notes -> 201", r.status == 201 and nid > 0 and cn.get("title") == "Temple Note", f"{r.status} {cn}")

        ac.request("GET", "/api/notes?q=CRC32")
        r = ac.getresponse()
        sj = json.loads(r.read())
        check("DB.HC GET /api/notes?q=CRC32 search", r.status == 200 and sj.get("total", 0) >= 1, f"{sj}")

        ac.request("GET", f"/api/notes/{nid}")
        r = ac.getresponse()
        gn = json.loads(r.read())
        check("DB.HC GET /api/notes/:id", r.status == 200 and gn.get("body") == "CRC32 WAL rocks", f"{r.status} {gn}")

        ac.request("GET", "/api/notes.capn")
        r = ac.getresponse()
        capn_raw = r.read()
        check("CapnProto GET /api/notes.capn (zero-copy wire)", r.status == 200 and r.getheader("Content-Type") == "application/x-capnp" and len(capn_raw) >= 16 and len(capn_raw) % 8 == 0 and b"Welcome to DolNet/DB.HC" in capn_raw, f"status={r.status} len={len(capn_raw)}")

        ac.request("GET", "/api/notes.capn?packed=1")
        r = ac.getresponse()
        capn_pk = r.read()
        check("CapnProto GET /api/notes.capn?packed=1 (zero-compressed)", r.status == 200 and r.getheader("Content-Type") == "application/x-capnp-packed" and 0 < len(capn_pk) < len(capn_raw), f"packed={len(capn_pk)} raw={len(capn_raw)}")

        ac.request("GET", "/db/view/notes")
        r = ac.getresponse()
        db_html = r.read().decode("utf-8", "replace")
        check("DB.HC Live DolDoc Inspector /db/view/notes", r.status == 200 and "DolNet/DB.HC Table: notes" in db_html and "<details" in db_html)

        ac.request("GET", "/db/view/users")
        r = ac.getresponse(); r.read()
        check("DB.HC /db/view/users protected -> 403", r.status == 403, f"status={r.status}")

        ac.request("DELETE", f"/api/notes/{nid}")
        r = ac.getresponse(); r.read()
        check("DB.HC DELETE /api/notes/:id -> 200", r.status == 200, f"status={r.status}")

        ac.request("GET", f"/api/notes/{nid}")
        r = ac.getresponse(); r.read()
        check("DB.HC deleted note -> 404", r.status == 404, f"status={r.status}")
        ac.close()

        # 13. Real CA-verified PEM certificate chain (strict CERT_REQUIRED + hostname check)
        if shutil.which("openssl"):
            ca_key = os.path.join(stage, "e2e_ca.key")
            ca_crt = os.path.join(stage, "e2e_ca.pem")
            lf_key = os.path.join(stage, "e2e_leaf.key")
            lf_csr = os.path.join(stage, "e2e_leaf.csr")
            lf_crt = os.path.join(stage, "e2e_leaf.pem")
            chain_pem = os.path.join(stage, "e2e_chain.pem")
            ext_cfg = os.path.join(stage, "e2e_san.ext")
            pem_ports = os.path.join(stage, "pem_ports.txt")
            pem_stop = os.path.join(stage, "pem_stop.txt")
            pem_hc = os.path.join(stage, "run_pem_e2e.HC")
            ca_cnf = os.path.join(stage, "e2e_ca.cnf")
            lf_cnf = os.path.join(stage, "e2e_lf.cnf")
            with open(ca_cnf, "w", encoding="ascii") as cf_cnf:
                cf_cnf.write("[req]\ndistinguished_name=dn\nx509_extensions=v3_ca\nprompt=no\n[dn]\nCN=DolNetE2ECA\n[v3_ca]\nbasicConstraints=critical,CA:TRUE\nkeyUsage=critical,keyCertSign,cRLSign\nsubjectKeyIdentifier=hash\nauthorityKeyIdentifier=keyid:always,issuer\n")
            with open(lf_cnf, "w", encoding="ascii") as lf_f:
                lf_f.write("[req]\ndistinguished_name=dn\nprompt=no\n[dn]\nCN=localhost\n")
            with open(ext_cfg, "w", encoding="ascii") as ef:
                ef.write("basicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature\nextendedKeyUsage=serverAuth\nsubjectKeyIdentifier=hash\nauthorityKeyIdentifier=keyid,issuer\nsubjectAltName=DNS:localhost,IP:127.0.0.1\n")
            subprocess.check_call(["openssl", "ecparam", "-name", "secp384r1", "-genkey", "-noout", "-out", ca_key], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            subprocess.check_call(["openssl", "req", "-x509", "-new", "-key", ca_key, "-sha384", "-days", "2", "-config", ca_cnf, "-out", ca_crt], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            subprocess.check_call(["openssl", "ecparam", "-name", "secp384r1", "-genkey", "-noout", "-out", lf_key], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            subprocess.check_call(["openssl", "req", "-new", "-key", lf_key, "-config", lf_cnf, "-out", lf_csr], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            subprocess.check_call(["openssl", "x509", "-req", "-in", lf_csr, "-CA", ca_crt, "-CAkey", ca_key, "-CAcreateserial", "-out", lf_crt, "-days", "2", "-sha384", "-extfile", ext_cfg], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            with open(chain_pem, "wb") as cf:
                cf.write(open(lf_crt, "rb").read() + open(ca_crt, "rb").read())
            with open(pem_hc, "w", encoding="ascii") as pf:
                pf.write(
                    '#include "/DolNet/Demo.HC"\n'
                    'U0 RunPemSrv() {\n'
                    '  CDolApp *app = DemoBuildApp("DolNet");\n'
                    '  I64 ps;\n'
                    '  U8 line[64];\n'
                    '  if (!DemoInitTls(app, "/e2e_chain.pem", "/e2e_leaf.key", "http/1.1")) ExitAiwnios(2);\n'
                    '  ps = AppBindHttps(app, "127.0.0.1", 0);\n'
                    '  StrPrint(line, "%d\\n", ps);\n'
                    '  FileWrite("/pem_ports.txt", line, StrLen(line));\n'
                    '  while (!FileFind("/pem_stop.txt")) AppPoll(app, 10);\n'
                    '  AppStop(app);\n'
                    '  DemoStateShutdown;\n'
                    '}\n'
                    'RunPemSrv;\n'
                    'ExitAiwnios(0);\n'
                )
            pproc = subprocess.Popen([aiwn_bin, "-c", "-t", stage, "run_pem_e2e.HC"], cwd=stage, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            try:
                dl = time.monotonic() + 10.0
                while time.monotonic() < dl and not (os.path.exists(pem_ports) and os.path.getsize(pem_ports) > 0):
                    time.sleep(0.05)
                pem_port = int(open(pem_ports).read().strip())
                vctx = ssl.create_default_context(cafile=ca_crt)
                vctx.check_hostname = True
                vctx.verify_mode = ssl.CERT_REQUIRED
                vctx.minimum_version = ssl.TLSVersion.TLSv1_3
                vconn = http.client.HTTPSConnection("localhost", pem_port, timeout=5, context=vctx)
                vconn.request("GET", "/api/info")
                vr = vconn.getresponse()
                vj = json.loads(vr.read())
                vconn.close()
                check("HTTPS Strict CA-Verified P-384 PEM Chain (CERT_REQUIRED)", vr.status == 200 and vj.get("tls") is True, f"{vr.status} {vj}")
            finally:
                with open(pem_stop, "w", encoding="ascii") as psf:
                    psf.write("stop\n")
                try:
                    pproc.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    pproc.kill()
                    pproc.wait(timeout=2)

    finally:
        with open(stop_file, "w", encoding="ascii") as sf:
            sf.write("stop\n")
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=2)
        log_fp.close()

    if fails == 0:
        print(f"DOLNET_E2E_ALL_PASS ({checks}/{checks})")
        return 0
    print(f"DOLNET_E2E_FAILS={fails}/{checks}", file=sys.stderr)
    return 1


if __name__ == "__main__":
    sys.exit(main())
