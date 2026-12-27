// DolNet/Demo.HC — Full Multi-Protocol DolNet v2 Showcase Server
// Demonstrates:
//  - Dynamic in-memory DolDoc + live embedded TempleOS sprite rendered to HTML5 + RGBA PNG
//  - Mounted DolDoc browser (/doc/*) with interactive <details> trees, syntax highlight & sprites
//  - Procedural TempleOS CDC graphics -> transparent PNG (/sprite/badge.png)
//  - JSON API (/api/info, /api/users/:id, /api/echo) + Cookies + Route Params + 405 Allow
//  - RFC 6455 WebSocket echo (/ws/echo over ws:// and wss://)
//  - Server-Sent Events (/sse/ticks)
//  - Simultaneous HTTP/1.1 + HTTPS (TLS 1.3) + HTTP/3 (QUIC v1)!

#include "/DolNet/DolNet.HC"

// Build a crisp procedural TempleOS CDC sprite (a golden-ring TempleOS emblem with transparent bg)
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

// Homepage: dynamically constructed in-memory DolDoc with embedded TempleOS sprite,
// collapsible $TR$ tree, VGA colors, blink, and links — served straight as HTML5!
U0 DemoHome(CDolCtx *ctx) {
  CDoc *doc = DocNew;
  CDC *emblem = DemoMakeEmblemDC;
  U8 *spr_elems = DC2Sprite(emblem);

  DocPrint(doc, "$WW,1$$FG,BLUE$$BK,1$=== DolNet 2.0: Pure-HolyC Web Framework ===$BK,0$$FG$\n\n");
  DocPrint(doc, "Served over $FG,GREEN$%s$FG$ (TLS=%d, HTTP/3=%d) directly from Aiwnios!\n\n",
           ctx->req.proto, ctx->req.is_tls, ctx->req.is_h3);
  DocSprite(doc, spr_elems);
  DocPrint(doc, " [Live Embedded TempleOS Sprite -> Transparent PNG]\n");
  DocPrint(doc, "\n$TR,\"Explore Live Endpoints\"$\n$ID,2$");
  DocPrint(doc, "* $LK,\"Browse DolDoc Directory (/doc/)\",A=\"/doc/\"$\n");
  DocPrint(doc, "* $LK,\"Procedural Sprite PNG (/sprite/badge.png)\",A=\"/sprite/badge.png\"$\n");
  DocPrint(doc, "* $LK,\"JSON Server Info (/api/info)\",A=\"/api/info\"$\n");
  DocPrint(doc, "* $LK,\"User Route Param (/api/users/terry?role=king)\",A=\"/api/users/terry?role=king\"$\n");
  DocPrint(doc, "* $LK,\"SSE Live Stream (/sse/ticks)\",A=\"/sse/ticks\"$\n");
  DocPrint(doc, "$ID,-2$\n");

  ResDolDoc(ctx, doc, FALSE, "DolNet 2.0 - Pure-HolyC DolDoc + TLS 1.3 + HTTP/3");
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
  JbStr(&jb, "TLS-1.3-RFC8446");
  JbStr(&jb, "QUIC-v1-HTTP3-RFC9000-9114");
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

// Reflected HolyC model: drives BOTH JSON marshal/unmarshal AND HTML5 <form>
// generation via native HolyC `format "..."` / `json "..."` / `html "..."` metadata!
class CDolProfile {
  U8 name[64]    format "$$DA-P,A=\"Full Name:%s\"$$" json "full_name" placeholder "Terry A. Davis";
  I64 level      format "$$DA,A=\"Temple Level:%d\"$$";
  F64 rating     format "$$DA,A=\"Rating:%f\"$$";
  Bool active    format "$$CB,\"Active Citizen\"$$";
  U8 *bio        format "$$DA-P,A=\"Bio:%s\"$$" html "textarea";
  I64 secret_pin json "-"; // Omitted from JSON and HTML forms!
};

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

CDolApp *DemoBuildApp(U8 *doc_root="DolNet") {
  CDolApp *app = AppNew;
  AppUse(app, &MwSecurityHeaders);
  AppUse(app, &MwCors);
  AppGet(app, "/", &DemoHome);
  AppGet(app, "/sprite/badge.png", &DemoBadgePng);
  AppGet(app, "/profile/form", &DemoProfileFormGet);
  AppPost(app, "/profile/form", &DemoProfileFormPost);
  AppGroupBegin(app, "/api");
  AppGet(app, "/info", &DemoApiInfo);
  AppGet(app, "/users/:id", &DemoApiUser);
  AppPost(app, "/echo", &DemoApiEcho);
  AppPost(app, "/profile", &DemoProfileJsonPost);
  AppGroupEnd(app);
  AppWs(app, "/ws/echo", &DemoWsEcho);
  AppGet(app, "/sse/ticks", &DemoSseTicks);
  AppMountDolDoc(app, "/doc", doc_root, TRUE);
  return app;
}
