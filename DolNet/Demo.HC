// DolNet/Demo.HC -- Extensive Multi-Protocol Full-Stack DolNet v2 Showcase Server
// Demonstrates:
//  - Dynamic in-memory DolDoc + live embedded TempleOS sprite rendered to HTML5 + RGBA PNG
//  - Mounted DolDoc browser (/doc/*) with interactive <details> trees, syntax highlight & sprites
//  - Procedural TempleOS CDC graphics -> transparent PNG (/sprite/badge.png)
//  - DolNet/DB.HC embedded ACID database (WAL, secondary indexes, HolyC lastclass ORM)
//    with full Notes CRUD (/api/notes, /notes/new) & live DolDoc table viewer (/db/view/:table)
//  - RFC 9106 Argon2id authentication with CSPRNG salt + server secret pepper (/auth/*)
//    and constant-time HMAC-SHA256 signed HttpOnly session cookies
//  - Real PEM certificate chain & private key loading (DemoInitTls) OR self-signed fallback
//    (Ed25519 + ECDSA P-256 + ECDSA P-384 + PQ X25519MLKEM768)
//  - JSON API (/api/info, /api/users/:id, /api/echo, /api/profile) + Reflected HTML5 forms
//  - RFC 6455 WebSocket echo (/ws/echo) & Server-Sent Events (/sse/ticks)
//  - Simultaneous HTTP/1.1 + HTTPS (TLS 1.3) + HTTP/3 (QUIC v1)

#ifndef DOLNET_DEMO_HC
#define DOLNET_DEMO_HC

#include "/DolNet/DolNet.HC"
#include "/DolNet/DB.HC"

// ---- Persistent Demo State (DB + Server Pepper + Session HMAC Key) ----

class CDemoState {
  CDolDb *db;
  U8 pepper[32];
  U8 session_key[32];
  I64 argon2_m_kib;
  I64 argon2_t_cost;
  Bool initialized;
};

CDemoState g_demo;

class CDemoUser {
  I64 id;
  U8 username[64];
  U8 role[32];
  U8 pw_hash[200];
  I64 created_at;
};

class CDemoNote {
  I64 id;
  U8 title[96]   format "$$DA-P,A=\"Title:%s\"$$" placeholder "Note title";
  U8 author[64]  format "$$DA-P,A=\"Author:%s\"$$" placeholder "terry";
  U8 *body       format "$$DA-P,A=\"Body:%s\"$$" html "textarea";
  Bool pinned    format "$$CB,\"Pin to top\"$$";
};

// Reflected HolyC model: drives BOTH JSON marshal/unmarshal AND HTML5 <form>
// generation via native HolyC `format "..."` / `json "..."` / `html "..."` metadata.
class CDolProfile {
  U8 name[64]    format "$$DA-P,A=\"Full Name:%s\"$$" json "full_name" placeholder "Terry A. Davis";
  I64 level      format "$$DA,A=\"Temple Level:%d\"$$";
  F64 rating     format "$$DA,A=\"Rating:%f\"$$";
  Bool active    format "$$CB,\"Active Citizen\"$$";
  U8 *bio        format "$$DA-P,A=\"Bio:%s\"$$" html "textarea";
  I64 secret_pin json "-"; // Omitted from JSON and HTML forms
};

U0 DemoStateInit(U8 *wal_path=NULL, U8 *pepper=NULL, I64 argon2_m_kib=1024, I64 argon2_t_cost=2) {
  CDemoNote seed;
  U8 ptmp[32];
  I64 plen;
  if (g_demo.initialized && g_demo.db) {
    DbClose(g_demo.db);
    g_demo.db = NULL;
  }
  MemSet(&g_demo, 0, sizeof(CDemoState));
  if (pepper && pepper[0]) {
    // Derive a fixed 32-byte server pepper via SHA-256 of the caller's secret
    plen = StrLen(pepper);
    Sha256(pepper, plen, ptmp);
    MemCpy(g_demo.pepper, ptmp, 32);
    CtMemZero(ptmp, 32);
  } else {
    CSPRNG(g_demo.pepper, 32);
  }
  CSPRNG(g_demo.session_key, 32);
  g_demo.argon2_m_kib = argon2_m_kib;
  g_demo.argon2_t_cost = argon2_t_cost;
  g_demo.db = DbOpen(wal_path);
  DbCreateIndex(g_demo.db, "users", "username");
  DbCreateIndex(g_demo.db, "notes", "author");
  if (DbCount(g_demo.db, "notes") == 0) {
    MemSet(&seed, 0, sizeof(CDemoNote));
    seed.id = 1;
    StrCpy(seed.title, "Welcome to DolNet/DB.HC");
    StrCpy(seed.author, "system");
    seed.body = "Pure-HolyC ACID database with CRC32 WAL, secondary indexes, and DolDoc rendering.";
    seed.pinned = TRUE;
    DbSaveClass(g_demo.db, "notes", 1, &seed);
  }
  g_demo.initialized = TRUE;
}

U0 DemoStateShutdown() {
  if (g_demo.initialized) {
    if (g_demo.db) DbClose(g_demo.db);
    CtMemZero(g_demo.pepper, 32);
    CtMemZero(g_demo.session_key, 32);
    MemSet(&g_demo, 0, sizeof(CDemoState));
  }
}

// Configure TLS from real PEM cert chain + private key files if present,
// falling back cleanly to CSPRNG self-signed Ed25519 + P-256 + P-384 + PQ.
Bool DemoInitTls(CDolApp *app, U8 *cert_pem=NULL, U8 *key_pem=NULL, U8 *alpn="http/1.1") {
  if (cert_pem && cert_pem[0] && key_pem && key_pem[0] &&
      FileFind(cert_pem) && FileFind(key_pem)) {
    if (AppInitTlsPemFiles(app, cert_pem, key_pem, alpn))
      return TRUE;
  }
  AppInitTlsSelfSigned(app, alpn);
  return FALSE;
}

// ---- Constant-Time HMAC-SHA256 Signed Session Cookies ----

U0 DemoHexEncode(U8 *in, I64 len, U8 *out) {
  U8 *hx = "0123456789abcdef";
  I64 i;
  for (i = 0; i < len; i++) {
    out[i * 2]     = hx[(in[i] >> 4) & 0xF];
    out[i * 2 + 1] = hx[in[i] & 0xF];
  }
  out[len * 2] = 0;
}

Bool DemoSignSession(U8 *username, U8 *role, U8 *out, I64 cap) {
  U8 payload[160], mac[32], mac_hex[68];
  I64 exp_ts;
  if (!username || !role || !out || cap < 240) return FALSE;
  exp_ts = UnixNow + 3600;
  StrPrint(payload, "%s.%s.%d", username, role, exp_ts);
  HmacSha256(g_demo.session_key, 32, payload, StrLen(payload), mac);
  DemoHexEncode(mac, 32, mac_hex);
  CtMemZero(mac, 32);
  StrPrint(out, "%s.%s", payload, mac_hex);
  return TRUE;
}

Bool DemoVerifySession(U8 *tok, U8 *user_out, I64 ucap, U8 *role_out, I64 rcap) {
  U8 *d1, *d2, *d3, mac[32], exp_hex[68];
  I64 ulen, rlen, plen, exp_ts;
  if (!tok || !tok[0]) return FALSE;
  d1 = StrFirstOcc(tok, "."); if (!d1) return FALSE;
  d2 = StrFirstOcc(d1 + 1, "."); if (!d2) return FALSE;
  d3 = StrFirstOcc(d2 + 1, "."); if (!d3) return FALSE;
  if (StrLen(d3 + 1) != 64) return FALSE;
  plen = d3 - tok;
  HmacSha256(g_demo.session_key, 32, tok, plen, mac);
  DemoHexEncode(mac, 32, exp_hex);
  CtMemZero(mac, 32);
  if (!CtMemEq(exp_hex, d3 + 1, 64)) return FALSE;
  exp_ts = Str2I64(d2 + 1);
  if (exp_ts < UnixNow) return FALSE;
  ulen = d1 - tok;
  rlen = d2 - (d1 + 1);
  if (ulen <= 0 || ulen >= ucap || rlen <= 0 || rlen >= rcap) return FALSE;
  MemCpy(user_out, tok, ulen); user_out[ulen] = 0;
  MemCpy(role_out, d1 + 1, rlen); role_out[rlen] = 0;
  return TRUE;
}

// ---- Procedural TempleOS Sprite & Homepage ----

CDC *DemoMakeEmblemDC() {
  CDC *dc = DCNew(96, 96);
  DCFill(dc, TRANSPARENT);
  dc->color = BLUE;
  GrCircle(dc, 48, 48, 42);
  GrFloodFill(dc, 48, 48);
  dc->color = YELLOW;
  GrCircle(dc, 48, 48, 42);
  GrCircle(dc, 48, 48, 38);
  dc->color = LTCYAN;
  GrLine(dc, 24, 48, 72, 48);
  GrLine(dc, 48, 24, 48, 72);
  dc->color = WHITE;
  GrPrint(dc, 20, 44, "DolNet");
  return dc;
}

U0 DemoHome(CDolCtx *ctx) {
  CDoc *doc = DocNew;
  CDC *emblem = DemoMakeEmblemDC;
  U8 *spr_elems = DC2Sprite(emblem);
  I64 note_cnt = 0, user_cnt = 0;

  if (g_demo.db) {
    note_cnt = DbCount(g_demo.db, "notes");
    user_cnt = DbCount(g_demo.db, "users");
  }

  DocPrint(doc, "$$WW,1$$$$FG,BLUE$$$$BK,1$$=== DolNet 2.0: Pure-HolyC Web Framework ===$$BK,0$$$$FG$$\n\n");
  DocPrint(doc, "Served over $$FG,GREEN$$%s$$FG$$ (TLS=%d, HTTP/3=%d) | DB notes=%d, users=%d\n\n",
           ctx->req.proto, ctx->req.is_tls, ctx->req.is_h3, note_cnt, user_cnt);
  DocSprite(doc, spr_elems);
  DocPrint(doc, " [Live Embedded TempleOS Sprite -> Transparent PNG]\n");
  DocPrint(doc, "\n$$TR,\"Explore Live Endpoints\"$$\n$$ID,2$$");
  DocPrint(doc, "* $$LK,\"Browse DolDoc Directory (/doc/)\",A=\"/doc/\"$$\n");
  DocPrint(doc, "* $$LK,\"Procedural Sprite PNG (/sprite/badge.png)\",A=\"/sprite/badge.png\"$$\n");
  DocPrint(doc, "* $$LK,\"Live DolNet/DB.HC Notes Inspector (/db/view/notes)\",A=\"/db/view/notes\"$$\n");
  DocPrint(doc, "* $$LK,\"Create Note - Reflected Form (/notes/new)\",A=\"/notes/new\"$$\n");
  DocPrint(doc, "* $$LK,\"Notes JSON API (/api/notes)\",A=\"/api/notes\"$$\n");
  DocPrint(doc, "* $$LK,\"HolyC Reflected Profile Form (/profile/form)\",A=\"/profile/form\"$$\n");
  DocPrint(doc, "* $$LK,\"JSON Server Info (/api/info)\",A=\"/api/info\"$$\n");
  DocPrint(doc, "* $$LK,\"Auth Session Check (/auth/me)\",A=\"/auth/me\"$$\n");
  DocPrint(doc, "* $$LK,\"User Route Param (/api/users/terry?role=king)\",A=\"/api/users/terry?role=king\"$$\n");
  DocPrint(doc, "* $$LK,\"SSE Live Stream (/sse/ticks)\",A=\"/sse/ticks\"$$\n");
  DocPrint(doc, "$$ID,-2$$\n");

  ResDolDoc(ctx, doc, FALSE, "DolNet 2.0 - Pure-HolyC DolDoc + DB + Argon2id + TLS 1.3 + HTTP/3");
  DocDel(doc);
  Free(spr_elems);
  DCDel(emblem);
}

U0 DemoBadgePng(CDolCtx *ctx) {
  CDC *dc = DemoMakeEmblemDC;
  ResSetHeader(ctx, "Cache-Control", "public, max-age=300");
  ResPng(ctx, dc);
  DCDel(dc);
}

// ---- Argon2id (Salt + Server Pepper) Authentication Endpoints ----

Bool DemoValidIdent(U8 *s, I64 max_len) {
  I64 n, i;
  U8 c;
  if (!s) return FALSE;
  n = StrLen(s);
  if (n < 2 || n > max_len) return FALSE;
  for (i = 0; i < n; i++) {
    c = s[i];
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
          (c >= '0' && c <= '9') || c == '_' || c == '-'))
      return FALSE;
  }
  return TRUE;
}

U0 DemoAuthRegister(CDolCtx *ctx) {
  CJsonVal *j = ReqJson(ctx);
  U8 *uname, *pwd, *role, *existing, *phc;
  CDemoUser u;
  CJsonBuf jb;
  I64 uid;

  if (!g_demo.db) { ResError(ctx, 503, "Database not initialized"); return; }
  if (!j) { ResError(ctx, 400, "JSON body required"); return; }
  uname = JsonStr(JsonGet(j, "username"), "");
  pwd   = JsonStr(JsonGet(j, "password"), "");
  role  = JsonStr(JsonGet(j, "role"), "member");
  if (!DemoValidIdent(uname, 48)) { ResError(ctx, 400, "Invalid username"); return; }
  if (!DemoValidIdent(role, 24)) role = "member";
  if (StrLen(pwd) < 6 || StrLen(pwd) > 256) {
    ResError(ctx, 400, "Password must be 6..256 chars");
    return;
  }
  existing = DbFindKeyByIndex(g_demo.db, "users", "username", uname);
  if (existing) {
    Free(existing);
    ResError(ctx, 409, "Username already exists");
    return;
  }
  phc = Argon2idHashPassword(pwd, g_demo.argon2_m_kib, g_demo.argon2_t_cost, 1,
                             g_demo.pepper, 32);
  if (!phc) { ResError(ctx, 500, "Argon2id hashing failed"); return; }

  MemSet(&u, 0, sizeof(CDemoUser));
  uid = DbNextId(g_demo.db, "users");
  u.id = uid;
  StrCpy(u.username, uname);
  StrCpy(u.role, role);
  if (StrLen(phc) < sizeof(u.pw_hash)) StrCpy(u.pw_hash, phc);
  Free(phc);
  u.created_at = UnixNow;
  DbSaveClass(g_demo.db, "users", uid, &u);

  JbInit(&jb, 256);
  JbObjStart(&jb);
  JbKvI64(&jb, "id", uid);
  JbKvStr(&jb, "username", u.username);
  JbKvStr(&jb, "role", u.role);
  JbKvStr(&jb, "kdf", "argon2id-salt-pepper");
  JbObjEnd(&jb);
  ResJsonBuf(ctx, &jb, 201);
  JbFree(&jb);
}

U0 DemoAuthLogin(CDolCtx *ctx) {
  CJsonVal *j = ReqJson(ctx);
  U8 *uname, *pwd, tok[256];
  CDemoUser u;
  CJsonBuf jb;

  if (!g_demo.db) { ResError(ctx, 503, "Database not initialized"); return; }
  if (!j) { ResError(ctx, 400, "JSON body required"); return; }
  uname = JsonStr(JsonGet(j, "username"), "");
  pwd   = JsonStr(JsonGet(j, "password"), "");
  if (!uname[0] || !pwd[0]) { ResError(ctx, 400, "Username and password required"); return; }

  MemSet(&u, 0, sizeof(CDemoUser));
  if (!DbFindClassBy(g_demo.db, "users", "username", uname, &u)) {
    ResError(ctx, 401, "Invalid credentials");
    return;
  }
  if (!Argon2idVerify(pwd, u.pw_hash, g_demo.pepper, 32)) {
    ResError(ctx, 401, "Invalid credentials");
    return;
  }
  if (!DemoSignSession(u.username, u.role, tok, sizeof(tok))) {
    ResError(ctx, 500, "Session signing failed");
    return;
  }
  ResSetCookie(ctx, "dolnet_sess", tok, "/", 3600, TRUE, ctx->req.is_tls, "Lax");
  JbInit(&jb, 256);
  JbObjStart(&jb);
  JbKvBool(&jb, "authenticated", TRUE);
  JbKvStr(&jb, "username", u.username);
  JbKvStr(&jb, "role", u.role);
  JbObjEnd(&jb);
  ResJsonBuf(ctx, &jb, 200);
  JbFree(&jb);
}

U0 DemoAuthMe(CDolCtx *ctx) {
  U8 *tok = ReqCookie(ctx, "dolnet_sess", "");
  U8 uname[64], role[32];
  CJsonBuf jb;
  if (!DemoVerifySession(tok, uname, sizeof(uname), role, sizeof(role))) {
    ResError(ctx, 401, "Unauthenticated");
    return;
  }
  JbInit(&jb, 256);
  JbObjStart(&jb);
  JbKvBool(&jb, "authenticated", TRUE);
  JbKvStr(&jb, "username", uname);
  JbKvStr(&jb, "role", role);
  JbObjEnd(&jb);
  ResJsonBuf(ctx, &jb, 200);
  JbFree(&jb);
}

U0 DemoAuthLogout(CDolCtx *ctx) {
  ResSetCookie(ctx, "dolnet_sess", "", "/", 0, TRUE, ctx->req.is_tls, "Lax");
  ResJson(ctx, "{\"ok\":true}", 200);
}

// ---- DolNet/DB.HC Notes CRUD, Reflected Form & Live DolDoc Table Viewer ----

U0 DemoNotesCapn(CDolCtx *ctx) {
  CCapnBuf cb;
  Bool packed = !StrCmp(ReqQuery(ctx, "packed", "0"), "1");
  if (!g_demo.db) { ResError(ctx, 503, "Database not initialized"); return; }
  CapnInit(&cb, 256);
  DbExportCapnTable(g_demo.db, "notes", &cb);
  ResCapn(ctx, &cb, 200, packed);
  CapnFree(&cb);
}

U0 DemoNotesList(CDolCtx *ctx) {
  U8 *q = ReqQuery(ctx, "q", ""), *js;
  I64 limit = Str2I64(ReqQuery(ctx, "limit", "50"));
  I64 offset = Str2I64(ReqQuery(ctx, "offset", "0"));
  if (!g_demo.db) { ResError(ctx, 503, "Database not initialized"); return; }
  if (limit <= 0 || limit > 200) limit = 50;
  if (offset < 0) offset = 0;
  if (!q[0]) q = NULL;
  js = DbListJson(g_demo.db, "notes", limit, offset, q);
  ResJson(ctx, js, 200);
  Free(js);
}

U0 DemoNotesCreate(CDolCtx *ctx) {
  CDemoNote n;
  I64 id;
  if (!g_demo.db) { ResError(ctx, 503, "Database not initialized"); return; }
  MemSet(&n, 0, sizeof(CDemoNote));
  if (!ReqJsonClass(ctx, &n)) { ResError(ctx, 400, "Invalid note JSON"); return; }
  if (!n.title[0]) {
    if (n.body) Free(n.body);
    ResError(ctx, 400, "Note title required");
    return;
  }
  if (!n.author[0]) StrCpy(n.author, "anon");
  id = DbNextId(g_demo.db, "notes");
  n.id = id;
  DbSaveClass(g_demo.db, "notes", id, &n);
  ResJsonClass(ctx, &n, , 201);
  if (n.body) Free(n.body);
}

U0 DemoNotesGetOne(CDolCtx *ctx) {
  CDemoNote n;
  I64 id = Str2I64(ReqParam(ctx, "id", "0"));
  if (!g_demo.db) { ResError(ctx, 503, "Database not initialized"); return; }
  MemSet(&n, 0, sizeof(CDemoNote));
  if (id <= 0 || !DbLoadClass(g_demo.db, "notes", id, &n)) {
    ResError(ctx, 404, "Note not found");
    return;
  }
  ResJsonClass(ctx, &n, , 200);
  if (n.body) Free(n.body);
}

U0 DemoNotesDelete(CDolCtx *ctx) {
  U8 *id_s = ReqParam(ctx, "id", "");
  if (!g_demo.db) { ResError(ctx, 503, "Database not initialized"); return; }
  if (!id_s[0] || !DbDel(g_demo.db, "notes", id_s)) {
    ResError(ctx, 404, "Note not found");
    return;
  }
  ResJson(ctx, "{\"deleted\":true}", 200);
}

U0 DemoNoteFormGet(CDolCtx *ctx) {
  CDemoNote n;
  MemSet(&n, 0, sizeof(CDemoNote));
  StrCpy(n.author, "terry");
  n.body = "";
  ResFormClass(ctx, &n, , "/notes/new", "Create DolNet/DB.HC Note");
}

U0 DemoNoteFormPost(CDolCtx *ctx) {
  CDemoNote n;
  I64 id;
  if (!g_demo.db) { ResError(ctx, 503, "Database not initialized"); return; }
  MemSet(&n, 0, sizeof(CDemoNote));
  ReqFormClass(ctx, &n);
  if (!n.title[0]) StrCpy(n.title, "Untitled");
  if (!n.author[0]) StrCpy(n.author, "anon");
  id = DbNextId(g_demo.db, "notes");
  n.id = id;
  DbSaveClass(g_demo.db, "notes", id, &n);
  ResJsonClass(ctx, &n, , 201);
  if (n.body) Free(n.body);
}

U0 DemoDbViewTable(CDolCtx *ctx) {
  U8 *tname = ReqParam(ctx, "table", "notes");
  CDoc *doc;
  if (!g_demo.db) { ResError(ctx, 503, "Database not initialized"); return; }
  // Never expose password-hash table via public inspector
  if (!StrICmp(tname, "users")) {
    ResError(ctx, 403, "Protected table");
    return;
  }
  doc = DbTableToDolDoc(g_demo.db, tname);
  ResDolDoc(ctx, doc, FALSE, "DolNet/DB.HC Live Table Inspector");
  DocDel(doc);
}

// ---- General API, Reflection, WebSocket & SSE Endpoints ----

U0 DemoApiInfo(CDolCtx *ctx) {
  CJsonBuf jb;
  JbInit(&jb, 512);
  JbObjStart(&jb);
  JbKvStr(&jb, "framework", "DolNet/2.0");
  JbKvStr(&jb, "protocol", ctx->req.proto);
  JbKvBool(&jb, "tls", ctx->req.is_tls);
  JbKvBool(&jb, "http3", ctx->req.is_h3);
  JbKvStr(&jb, "cookie_session", ReqCookie(ctx, "sid", "none"));
  JbKey(&jb, "features");
  JbArrStart(&jb);
  JbStr(&jb, "DolDoc-HTML5+RGBA-PNG-Sprites");
  JbStr(&jb, "TLS-1.3-RFC8446-Ed25519-P256-P384-PEM");
  JbStr(&jb, "PQ-X25519MLKEM768-FIPS203");
  JbStr(&jb, "QUIC-v1-HTTP3-RFC9000-9114");
  JbStr(&jb, "Argon2id-RFC9106-Salt+Pepper");
  JbStr(&jb, "DolNet-DB-ACID-WAL-ORM");
  JbStr(&jb, "WebSockets-RFC6455");
  JbStr(&jb, "SSE");
  JbArrEnd(&jb);
  JbObjEnd(&jb);
  ResJsonBuf(ctx, &jb, 200);
  JbFree(&jb);
}

U0 DemoApiUser(CDolCtx *ctx) {
  CJsonBuf jb;
  ResSetCookie(ctx, "sid", ReqParam(ctx, "id", "anon"), "/", 3600, TRUE, FALSE, "Lax");
  JbInit(&jb, 256);
  JbObjStart(&jb);
  JbKvStr(&jb, "id", ReqParam(ctx, "id"));
  JbKvStr(&jb, "role", ReqQuery(ctx, "role", "guest"));
  JbKvStr(&jb, "proto", ctx->req.proto);
  JbObjEnd(&jb);
  ResJsonBuf(ctx, &jb, 200);
  JbFree(&jb);
}

U0 DemoApiEcho(CDolCtx *ctx) {
  CJsonVal *j = ReqJson(ctx);
  CJsonBuf jb;
  JbInit(&jb, 512);
  JbObjStart(&jb);
  JbKvStr(&jb, "method", ctx->req.method);
  JbKvI64(&jb, "body_len", ctx->req.body_len);
  if (j) {
    JbKvStr(&jb, "msg", JsonStr(JsonGet(j, "msg"), ""));
    JbKvI64(&jb, "num", JsonI64(JsonGet(j, "num"), 0));
  } else if (ctx->req.body) {
    JbKvStr(&jb, "raw", ctx->req.body);
  }
  JbObjEnd(&jb);
  ResJsonBuf(ctx, &jb, 200);
  JbFree(&jb);
}

U0 DemoWsEcho(CDolCtx *ctx, CWsConn *ws) {
  I64 op, n;
  U8 *msg, *reply;
  if (!ctx) return;
  while ((n = WsReadFrame(ws, &op, &msg)) >= 0) {
    if (op == WS_OP_TEXT) {
      reply = MStrPrint("echo:%s", msg);
      WsSendText(ws, reply);
      Free(reply);
    } else if (op == WS_OP_BIN) {
      WsSendBin(ws, msg, n);
    }
    Free(msg);
  }
}

U0 DemoSseTicks(CDolCtx *ctx) {
  I64 i;
  U8 data[128], idb[16];
  if (!ctx->io) { ResError(ctx, 501, "SSE requires HTTP/1.1 stream"); return; }
  ctx->res.hijacked = TRUE;
  ctx->res.sent = TRUE;
  SseStart(ctx->io);
  for (i = 1; i <= 3; i++) {
    StrPrint(idb, "%d", i);
    StrPrint(data, "{\"tick\":%d,\"ts\":%.3f}", i, tS);
    if (SseSendEvent(ctx->io, "tick", data, idb) < 0) break;
    Sleep(20);
  }
}

U0 DemoProfileFormGet(CDolCtx *ctx) {
  CDolProfile p;
  MemSet(&p, 0, sizeof(CDolProfile));
  StrCpy(p.name, "Terry");
  p.level = 640;
  p.rating = 9.95;
  p.active = TRUE;
  p.bio = "640x480 16-color God's Temple";
  p.secret_pin = 1337;
  ResFormClass(ctx, &p, , "/profile/form", "HolyC Reflected Profile Form");
}

U0 DemoProfileFormPost(CDolCtx *ctx) {
  CDolProfile p;
  MemSet(&p, 0, sizeof(CDolProfile));
  p.secret_pin = 9999;
  ReqFormClass(ctx, &p);
  ResJsonClass(ctx, &p);
  if (p.bio) Free(p.bio);
}

U0 DemoProfileJsonPost(CDolCtx *ctx) {
  CDolProfile p;
  MemSet(&p, 0, sizeof(CDolProfile));
  p.secret_pin = 4242;
  if (!ReqJsonClass(ctx, &p)) { ResError(ctx, 400, "Invalid profile JSON"); return; }
  p.level += 1;
  ResJsonClass(ctx, &p);
  if (p.bio) Free(p.bio);
}

CDolApp *DemoBuildApp(U8 *doc_root="DolNet", U8 *wal_path=NULL, U8 *pepper=NULL,
                      I64 argon2_m_kib=1024, I64 argon2_t_cost=2) {
  CDolApp *app = AppNew;
  DemoStateInit(wal_path, pepper, argon2_m_kib, argon2_t_cost);
  AppUse(app, &MwSecurityHeaders);
  AppUse(app, &MwCors);
  AppGet(app, "/", &DemoHome);
  AppGet(app, "/sprite/badge.png", &DemoBadgePng);
  AppGet(app, "/profile/form", &DemoProfileFormGet);
  AppPost(app, "/profile/form", &DemoProfileFormPost);
  AppGet(app, "/notes/new", &DemoNoteFormGet);
  AppPost(app, "/notes/new", &DemoNoteFormPost);
  AppGet(app, "/db/view/:table", &DemoDbViewTable);

  AppGroupBegin(app, "/auth");
  AppPost(app, "/register", &DemoAuthRegister);
  AppPost(app, "/login", &DemoAuthLogin);
  AppGet(app, "/me", &DemoAuthMe);
  AppPost(app, "/logout", &DemoAuthLogout);
  AppGroupEnd(app);

  AppGroupBegin(app, "/api");
  AppGet(app, "/info", &DemoApiInfo);
  AppGet(app, "/users/:id", &DemoApiUser);
  AppPost(app, "/echo", &DemoApiEcho);
  AppPost(app, "/profile", &DemoProfileJsonPost);
  AppGet(app, "/notes", &DemoNotesList);
  AppGet(app, "/notes.capn", &DemoNotesCapn);
  AppPost(app, "/notes", &DemoNotesCreate);
  AppGet(app, "/notes/:id", &DemoNotesGetOne);
  AppDelete(app, "/notes/:id", &DemoNotesDelete);
  AppGroupEnd(app);

  AppWs(app, "/ws/echo", &DemoWsEcho);
  AppGet(app, "/sse/ticks", &DemoSseTicks);
  AppMountDolDoc(app, "/doc", doc_root, TRUE);
  return app;
}

#endif
