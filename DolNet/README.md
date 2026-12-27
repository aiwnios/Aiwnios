# DolNet v2 — Pure-HolyC Web Framework for Aiwnios

Zero-dependency, multi-protocol web framework written in pure HolyC on top of
Aiwnios Sockets API v2 (`epoll` on Linux, `kqueue` on macOS/FreeBSD/OpenBSD/NetBSD,
`poll` fallback on Win64/Haiku/WASM).

## Highlights

- **DolDoc + Transparent PNG Sprites (`DolNet/DolDocHtml.HC`)**:
  - Renders any in-memory `CDoc` or on-disk `.DD`/`.HC`/`.HH` file to self-contained HTML5 with zero temporary files.
  - Pure-HolyC RGBA PNG encoder (`DC2Png` / `DolSpriteToPng`) turns TempleOS 2D and 3D (`SPT_MESH`) sprites into alpha-transparent PNGs (`TRANSPARENT -> A=0`).
  - Interactive HTML5 `<details>` for `$TR$` trees, CSS `@keyframes` blink, full 16-color VGA palette with Classic/Dark theme toggle, and HolyC syntax highlighting.
- **High-Speed JSON (`DolNet/Json.HC`) & Zero-Copy Cap'n Proto (`DolNet/Capn.HC`)**:
  - `DolNet/Json.HC`: bump-arena (`CJsonPool`) + bulk unescaped string scanning (>240 MB/s parse, beating RapidJSON `-O3`), inline decimal serialization, and HolyC-native `lastclass` struct reflection (`ResJsonClass`/`ReqJsonClass`, `json "name"`, `json "-"`).
  - `DolNet/Capn.HC`: zero-copy Cap'n Proto 64-bit word-aligned wire codec (~1.8 GB/s zero-copy read under ASan), packed zero-byte compression (`CapnPack`/`CapnUnpack`), `lastclass` struct reflection (`CapnEncodeClass`/`CapnDecodeWireClass`, `ResCapnClass`/`ReqCapnClass`), and bidirectional JSON <-> Cap'n Proto bridge (`CapnEncodeJson`/`CapnToJsonBuf`).
  - Auto-generates styled HTML5 `<form>` pages (`ResFormClass`) and binds form POST submissions (`ReqFormClass`) directly from TempleOS `format "$$DA-P,A=\"Label:%s\"$$"` / `format "$$CB,\"Active\"$$"` and `html "textarea|email|password|hidden"` metadata.
- **Pure-HolyC Cryptography, Password KDF & Modern Transports**:
  - `DolNet/Crypto.HC`: SHA-1/256/384/512, HMAC-SHA256/384, HKDF-SHA256, AES-128 ECB/GCM, ChaCha20-Poly1305, X25519, Ed25519, NIST P-256 (`secp256r1`) & P-384 (`secp384r1`) RFC 6979 ECDSA, Base64, PEM/DER certificate chain & PKCS#8/SEC1 private key parser, CRC32, Adler32, and self-signed X.509v3 Ed25519/P-256/P-384 DER certificates (all randomness sourced from `CSPRNG()`).
  - `DolNet/Argon2.HC`: RFC 7693 BLAKE2b + RFC 9106 Argon2id password hashing in PHC string format with fresh `CSPRNG()` salt AND server secret pepper (`K`), plus constant-time `Argon2idVerify`.
  - `DolNet/MlKem.HC`: FIPS 202 Keccak-f[1600] (SHA3-256/512, SHAKE128/256) and FIPS 203 ML-KEM-768 (Kyber-768) encapsulation for Post-Quantum Hybrid `X25519MLKEM768` (`0x11EC`, RFC 10024).
  - `DolNet/Tls13.HC`: RFC 8446 TLS 1.3 server (`TLS_AES_128_GCM_SHA256`, `TLS_CHACHA20_POLY1305_SHA256`, `X25519MLKEM768` PQ hybrid + X25519, real PEM certificate chain & private key loading via `TlsCtxLoadPemFiles`/`AppInitTlsPemFiles`, plus automatic self-signed Ed25519 + ECDSA P-256/P-384 negotiation for OpenSSL/LibreSSL, HelloRetryRequest, SNI, ALPN).
  - `DolNet/Quic.HC`: RFC 9000/9001 QUIC v1 + RFC 9114 HTTP/3 + RFC 9204 QPACK (static table + RFC 7541 canonical Huffman decoder) with Post-Quantum `X25519MLKEM768` support.
- **Embedded ACID Database (`DolNet/DB.HC`)**:
  - Multi-table open-addressed hash store with TTL expiry, thread-safe spinlock (`LBts`/`LBtr`), crash-safe CRC32-checksummed binary WAL (`DWAL` frames + `DbCompact`), ACID `DbBegin`/`DbCommit`/`DbRollback`, O(1) secondary JSON-field indexes (`DbCreateIndex`/`DbFindKeyByIndex`), HolyC `lastclass` struct reflection ORM (`DbSaveClass`/`DbLoadClass`/`DbFindClassBy`), JSON search (`DbListJson`), and live DolDoc table inspector (`DbTableToDolDoc`).
- **Modern Web Framework Ergonomics (`DolNet/DolNet.HC`, `DolNet/Ws.HC`, `DolNet/Json.HC`)**:
  - Segment/param router (`AppGet/Post/Put/Patch/Delete`, `/users/:id`, `/doc/*path`, `AppGroupBegin/End`, automatic `405 Method Not Allowed` with `Allow:`).
  - Composable middleware (`AppUse` + `DolNext`: `MwLogger`, `MwCors`, `MwSecurityHeaders`).
  - HTTP/1.1 Keep-Alive, `Transfer-Encoding: chunked`, URL percent-decoding, Cookies + `Set-Cookie`, traversal-proof DolDoc/static mount with `ETag`/`304` and `Range`/`206`.
  - RFC 6455 WebSockets (`ws://` and `wss://`) and Server-Sent Events (SSE).
  - Unified `NetMux` event loop (`AppBindHttp`, `AppBindHttps`, `AppBindQuic`, `AppPoll`, `AppServe`) serving HTTP/1.1, HTTPS TLS 1.3 (with `Alt-Svc: h3`), and HTTP/3 QUIC v1 from the same `CDolApp` router.

## Quick Example

```c
#include "DolNet/DolNet.HC"

class CProfile {
  U8 name[64]    format "$$DA-P,A=\"Full Name:%s\"$$" json "full_name";
  I64 level      format "$$DA,A=\"Level:%d\"$$";
  Bool active    format "$$CB,\"Active\"$$";
  I64 secret_pin json "-";
};

U0 HandleHome(CDolCtx *ctx) {
  CDoc *doc = DocNew;
  DocPrint(doc, "$$FG,BLUE$$Hello from DolNet 2.0 ($$FG,GREEN$$%s$$FG$$)!$$FG$$\n", ctx->req.proto);
  ResDolDoc(ctx, doc, FALSE, "DolNet 2.0");
  DocDel(doc);
}

U0 HandleProfile(CDolCtx *ctx) {
  CProfile p;
  MemSet(&p, 0, sizeof(CProfile));
  if (!ReqJsonClass(ctx, &p)) { ResError(ctx, 400, "Bad JSON"); return; }
  ResJsonClass(ctx, &p);
}

U0 Main() {
  CDolApp *app = AppNew;
  AppUse(app, &MwSecurityHeaders);
  AppGet(app, "/", &HandleHome);
  AppPost(app, "/api/profile", &HandleProfile);
  AppMountDolDoc(app, "/doc", "Doc", TRUE);
  AppBindHttp(app, "0.0.0.0", 8080);
  AppBindHttps(app, "0.0.0.0", 8443);
  AppBindQuic(app, "0.0.0.0", 8443);
  AppServe(app);
}
```

See `DolNet/Demo.HC` and `DolNet/run.HC` for the full runnable multi-protocol showcase
(with real PEM cert chains or self-signed fallback, `DolNet/DB.HC` Notes CRUD + live DolDoc DB inspector,
and Argon2id salt+pepper authentication with HMAC-SHA256 signed cookies), and run
`bazel test //tests:native_sockets_v2_test //tests:native_dolnet_crypto_test //tests:native_dolnet_e2e_test //tests:native_dolnet_fuzz_parsers_test //tests:native_dolnet_fuzz_net_test`
to execute the full verification and ASan fuzz suite.
