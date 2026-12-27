// DolNet/DolNet.HC -- Modern Pure-HolyC Web Framework for Aiwnios
// Built on Sockets API v2, DolDoc HTML5+Transparent PNG Sprites, JSON,
// RFC 6455 WebSockets, SSE, RFC 8446 TLS 1.3 (HTTPS/WSS), and RFC 9000/9114 QUIC v1 (HTTP/3).

#ifndef DOLNET_FRAMEWORK_HC
#define DOLNET_FRAMEWORK_HC

#include "/DolNet/Crypto.HC"
#include "/DolNet/Argon2.HC"
#include "/DolNet/Tls13.HC"
#include "/DolNet/Quic.HC"
#include "/DolNet/Json.HC"
#include "/DolNet/Capn.HC"
#include "/DolNet/DolDocHtml.HC"
#include "/DolNet/Ws.HC"

#define DOL_MAX_ROUTES   128
#define DOL_MAX_MW       32
#define DOL_MAX_MOUNTS   16
#define DOL_MAX_HDR_SIZE 32768
#define DOL_MAX_BODY     (8 * 1024 * 1024)

class CDolKv {
  U8 *k;
  U8 *v;
  CDolKv *next;
};

extern class CDolApp;
extern class CDolCtx;

class CDolRoute {
  U8 method[16];     // "GET", "POST", ..., or "*" for any
  U8 pattern[256];   // e.g. "/users/:id", "/files/*path"
  Bool is_ws;
  U0 (*handler)(CDolCtx *ctx);
  U0 (*ws_handler)(CDolCtx *ctx, CWsConn *ws);
};

class CDolMount {
  U8 prefix[128];    // e.g. "/doc"
  U8 root[256];      // e.g. "Doc"
  Bool render_doldoc;
};

class CDolReq {
  U8 method[16];
  U8 raw_url[1024];
  U8 path[1024];
  U8 query_str[1024];
  U8 proto[16];      // "HTTP/1.1" or "HTTP/3"
  Bool is_tls;
  Bool is_h3;
  Bool keep_alive;
  // Fast zero-copy header slices pointing into io->hdr_buf (0 MAlloc/req!)
  U8 *hdr_k[32];
  U8 *hdr_v[32];
  I64 hdr_cnt;
  CDolKv *headers;
  CDolKv *query;
  CDolKv *params;
  CDolKv *cookies;
  CDolKv *form;
  Bool form_parsed;
  U8 *body;
  I64 body_len;
  CJsonVal *json;
  Bool json_parsed;
};

class CDolRes {
  I64 status;
  U8 *content_type;     // Fast-path Content-Type (avoids KV MAlloc on every response)
  Bool ct_owned;
  CDolKv *headers;
  U8 *body;
  I64 body_len;
  Bool body_owned;
  U8 inline_body[512];  // Inline buffer for <=511B responses (0 MAlloc/req!)
  Bool sent;
  Bool hijacked;
};

class CDolCtx {
  CDolApp *app;
  CDolReq req;
  CDolRes res;
  CDolIo *io;
  I64 mw_idx;
  CDolRoute *matched_route;
  U8 allow_hdr[128];
  Bool route_405;
  F64 t_start;
  I64 user_data;
};

class CDolApp {
  CDolRoute routes[DOL_MAX_ROUTES];
  I64 route_cnt;
  U8 *mws[DOL_MAX_MW];
  I64 mw_cnt;
  CDolMount mounts[DOL_MAX_MOUNTS];
  I64 mount_cnt;
  U8 group_prefix[128];
  CTlsCtx tls_ctx;
  Bool tls_ready;
  CNetMux *mux;
  I64 http_sock;
  I64 https_sock;
  CQuicServer *quic_srv;
  I64 http_port;
  I64 https_port;
  I64 quic_port;
  I64 next_cpu;
  Bool running;
  Bool log_requests;
};

// ---- Utility Helpers (KV Lists, URL Decode, MIME Types, Status Text) ----

U0 DolKvAdd(CDolKv **head, U8 *k, U8 *v) {
  CDolKv *node = CAlloc(sizeof(CDolKv)), *cur;
  node->k = StrNew(k);
  node->v = StrNew(v);
  if (!*head) { *head = node; return; }
  cur = *head;
  while (cur->next) cur = cur->next;
  cur->next = node;
}

U0 DolKvSet(CDolKv **head, U8 *k, U8 *v, Bool ci=TRUE) {
  CDolKv *cur = *head;
  while (cur) {
    if ((ci && !StrICmp(cur->k, k)) || (!ci && !StrCmp(cur->k, k))) {
      Free(cur->v);
      cur->v = StrNew(v);
      return;
    }
    cur = cur->next;
  }
  DolKvAdd(head, k, v);
}

U8 *DolKvGet(CDolKv *head, U8 *k, U8 *dft=NULL, Bool ci=TRUE) {
  CDolKv *cur = head;
  while (cur) {
    if ((ci && !StrICmp(cur->k, k)) || (!ci && !StrCmp(cur->k, k)))
      return cur->v;
    cur = cur->next;
  }
  return dft;
}

U0 DolKvFree(CDolKv *head) {
  CDolKv *nxt;
  while (head) {
    nxt = head->next;
    Free(head->k);
    Free(head->v);
    Free(head);
    head = nxt;
  }
}

I64 DolHexVal(U8 c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

U0 DolUrlDecode(U8 *src, U8 *dst, I64 cap, Bool plus_as_space=TRUE) {
  I64 i = 0, o = 0, hi, lo;
  if (!dst || cap <= 0) return;
  if (!src) { dst[0] = 0; return; }
  while (src[i] && o < cap - 1) {
    if (src[i] == '%' && src[i + 1] && src[i + 2]) {
      hi = DolHexVal(src[i + 1]);
      lo = DolHexVal(src[i + 2]);
      if (hi >= 0 && lo >= 0) {
        if ((hi | lo) == 0) { dst[o++] = '_'; } // Reject NUL byte truncation (%00)
        else dst[o++] = (hi << 4) | lo;
        i += 3;
      } else {
        dst[o++] = src[i++];
      }
    } else if (plus_as_space && src[i] == '+') {
      dst[o++] = ' ';
      i++;
    } else {
      dst[o++] = src[i++];
    }
  }
  dst[o] = 0;
}

U0 DolParseKvEncoded(U8 *qs, CDolKv **out) {
  U8 kraw[256], vraw[1024], kdec[256], vdec[1024];
  I64 ki, vi;
  U8 *p = qs;
  if (!qs || !qs[0]) return;
  while (*p) {
    ki = 0; vi = 0;
    while (*p && *p != '=' && *p != '&') {
      if (ki < 254) kraw[ki++] = *p;
      p++;
    }
    kraw[ki] = 0;
    if (*p == '=') {
      p++;
      while (*p && *p != '&') {
        if (vi < 1022) vraw[vi++] = *p;
        p++;
      }
    }
    vraw[vi] = 0;
    if (*p == '&') p++;
    if (ki > 0) {
      DolUrlDecode(kraw, kdec, 256, TRUE);
      DolUrlDecode(vraw, vdec, 1024, TRUE);
      DolKvAdd(out, kdec, vdec);
    }
  }
}

U0 DolParseCookies(U8 *hdr, CDolKv **out) {
  U8 k[128], v[512];
  I64 ki, vi;
  U8 *p = hdr;
  if (!hdr || !hdr[0]) return;
  while (*p) {
    while (*p == ' ' || *p == '\t' || *p == ';') p++;
    if (!*p) break;
    ki = 0; vi = 0;
    while (*p && *p != '=' && *p != ';') {
      if (ki < 126) k[ki++] = *p;
      p++;
    }
    k[ki] = 0;
    if (*p == '=') {
      p++;
      while (*p && *p != ';') {
        if (vi < 510) v[vi++] = *p;
        p++;
      }
    }
    v[vi] = 0;
    if (*p == ';') p++;
    if (ki > 0) DolKvAdd(out, k, v);
  }
}

U8 *DolStatusText(I64 code) {
  switch (code) {
    case 101: return "Switching Protocols";
    case 200: return "OK";
    case 201: return "Created";
    case 204: return "No Content";
    case 206: return "Partial Content";
    case 301: return "Moved Permanently";
    case 302: return "Found";
    case 304: return "Not Modified";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 413: return "Payload Too Large";
    case 416: return "Range Not Satisfiable";
    case 500: return "Internal Server Error";
    case 501: return "Not Implemented";
  }
  return "OK";
}

Bool DolEndsWithCI(U8 *s, U8 *suf) {
  I64 sl = StrLen(s), fl = StrLen(suf);
  if (fl > sl) return FALSE;
  return !StrICmp(s + sl - fl, suf);
}

U8 *DolMimeForPath(U8 *path) {
  if (DolEndsWithCI(path, ".html") || DolEndsWithCI(path, ".htm")) return "text/html; charset=utf-8";
  if (DolEndsWithCI(path, ".css"))  return "text/css; charset=utf-8";
  if (DolEndsWithCI(path, ".js") || DolEndsWithCI(path, ".mjs")) return "application/javascript; charset=utf-8";
  if (DolEndsWithCI(path, ".json")) return "application/json; charset=utf-8";
  if (DolEndsWithCI(path, ".svg"))  return "image/svg+xml";
  if (DolEndsWithCI(path, ".png"))  return "image/png";
  if (DolEndsWithCI(path, ".jpg") || DolEndsWithCI(path, ".jpeg")) return "image/jpeg";
  if (DolEndsWithCI(path, ".gif"))  return "image/gif";
  if (DolEndsWithCI(path, ".webp")) return "image/webp";
  if (DolEndsWithCI(path, ".bmp"))  return "image/bmp";
  if (DolEndsWithCI(path, ".ico"))  return "image/x-icon";
  if (DolEndsWithCI(path, ".wasm")) return "application/wasm";
  if (DolEndsWithCI(path, ".txt") || DolEndsWithCI(path, ".md")) return "text/plain; charset=utf-8";
  if (DolEndsWithCI(path, ".hc") || DolEndsWithCI(path, ".hh") || DolEndsWithCI(path, ".dd"))
    return "text/plain; charset=utf-8";
  return "application/octet-stream";
}

Bool DolIsDolDocPath(U8 *path) {
  return DolEndsWithCI(path, ".DD") || DolEndsWithCI(path, ".DD.Z") ||
         DolEndsWithCI(path, ".HC") || DolEndsWithCI(path, ".HC.Z") ||
         DolEndsWithCI(path, ".HH") || DolEndsWithCI(path, ".HH.Z");
}

// ---- Request & Response Ergonomic API ----

U8 *ReqHeader(CDolCtx *ctx, U8 *name, U8 *dft=NULL) {
  I64 i;
  for (i = 0; i < ctx->req.hdr_cnt; i++) {
    if (!StrICmp(ctx->req.hdr_k[i], name)) return ctx->req.hdr_v[i];
  }
  return DolKvGet(ctx->req.headers, name, dft, TRUE);
}
U8 *ReqParam(CDolCtx *ctx, U8 *name, U8 *dft="") {
  return DolKvGet(ctx->req.params, name, dft, FALSE);
}
U8 *ReqQuery(CDolCtx *ctx, U8 *name, U8 *dft="") {
  return DolKvGet(ctx->req.query, name, dft, FALSE);
}
U8 *ReqCookie(CDolCtx *ctx, U8 *name, U8 *dft="") {
  return DolKvGet(ctx->req.cookies, name, dft, FALSE);
}
U8 *ReqForm(CDolCtx *ctx, U8 *name, U8 *dft="") {
  if (!ctx->req.form_parsed) {
    ctx->req.form_parsed = TRUE;
    if (ctx->req.body && ctx->req.body_len > 0)
      DolParseKvEncoded(ctx->req.body, &ctx->req.form);
  }
  return DolKvGet(ctx->req.form, name, dft, FALSE);
}
CJsonVal *ReqJson(CDolCtx *ctx) {
  if (!ctx->req.json_parsed) {
    ctx->req.json_parsed = TRUE;
    if (ctx->req.body && ctx->req.body_len > 0)
      ctx->req.json = JsonParse(ctx->req.body);
  }
  return ctx->req.json;
}

U0 ResStatus(CDolCtx *ctx, I64 status) { ctx->res.status = status; }
U0 ResHeader(CDolCtx *ctx, U8 *name, U8 *val) {
  if (!name || !val || WsHasCrlf(name) || WsHasCrlf(val)) return;
  DolKvAdd(&ctx->res.headers, name, val);
}
U0 ResSetHeader(CDolCtx *ctx, U8 *name, U8 *val) {
  if (!name || !val || WsHasCrlf(name) || WsHasCrlf(val)) return;
  DolKvSet(&ctx->res.headers, name, val, TRUE);
}

U0 ResSetCookie(CDolCtx *ctx, U8 *name, U8 *val, U8 *path="/", I64 max_age=-1,
                Bool http_only=TRUE, Bool secure=FALSE, U8 *same_site="Lax") {
  CDolStrBuf sb;
  U8 abuf[32];
  if (!name || !val || WsHasCrlf(name) || WsHasCrlf(val) || WsHasCrlf(path) || WsHasCrlf(same_site))
    return;
  SbInit(&sb, 256);
  SbPut(&sb, name); SbPut(&sb, "=", 1); SbPut(&sb, val);
  if (path && path[0]) { SbPut(&sb, "; Path=", 7); SbPut(&sb, path); }
  if (max_age >= 0) { StrPrint(abuf, "; Max-Age=%d", max_age); SbPut(&sb, abuf); }
  if (http_only)    SbPut(&sb, "; HttpOnly", 10);
  if (secure)       SbPut(&sb, "; Secure", 8);
  if (same_site && same_site[0]) { SbPut(&sb, "; SameSite=", 11); SbPut(&sb, same_site); }
  ResHeader(ctx, "Set-Cookie", sb.buf);
  Free(sb.buf);
}

U0 ResBytes(CDolCtx *ctx, U8 *data, I64 len, U8 *content_type, I64 status=200) {
  if (ctx->res.body && ctx->res.body_owned) Free(ctx->res.body);
  ctx->res.status = status;
  ctx->res.body_len = len;
  if (len > 0 && data) {
    if (len < 512) {
      MemCpy(ctx->res.inline_body, data, len);
      ctx->res.inline_body[len] = 0;
      ctx->res.body = ctx->res.inline_body;
      ctx->res.body_owned = FALSE;
    } else {
      ctx->res.body = MAlloc(len + 1);
      MemCpy(ctx->res.body, data, len);
      ctx->res.body[len] = 0;
      ctx->res.body_owned = TRUE;
    }
  } else {
    ctx->res.body = NULL;
    ctx->res.body_owned = FALSE;
  }
  if (ctx->res.ct_owned && ctx->res.content_type) Free(ctx->res.content_type);
  ctx->res.content_type = content_type;
  ctx->res.ct_owned = FALSE;
}

// Take ownership of an already-heap-allocated buffer without copying
U0 ResBytesOwn(CDolCtx *ctx, U8 *owned_buf, I64 len, U8 *content_type, I64 status=200) {
  if (ctx->res.body && ctx->res.body_owned) Free(ctx->res.body);
  ctx->res.status = status;
  ctx->res.body = owned_buf;
  ctx->res.body_len = len;
  ctx->res.body_owned = TRUE;
  if (ctx->res.ct_owned && ctx->res.content_type) Free(ctx->res.content_type);
  ctx->res.content_type = content_type;
  ctx->res.ct_owned = FALSE;
}

U0 ResText(CDolCtx *ctx, U8 *text, I64 status=200) {
  ResBytes(ctx, text, StrLen(text), "text/plain; charset=utf-8", status);
}
U0 ResHtml(CDolCtx *ctx, U8 *html, I64 status=200) {
  ResBytes(ctx, html, StrLen(html), "text/html; charset=utf-8", status);
}
U0 ResJson(CDolCtx *ctx, U8 *json, I64 status=200) {
  ResBytes(ctx, json, StrLen(json), "application/json; charset=utf-8", status);
}
U0 ResJsonBuf(CDolCtx *ctx, CJsonBuf *jb, I64 status=200) {
  ResBytes(ctx, jb->buf, jb->len, "application/json; charset=utf-8", status);
}
U0 ResRedirect(CDolCtx *ctx, U8 *loc, I64 status=302) {
  ctx->res.status = status;
  ResSetHeader(ctx, "Location", loc);
  ResText(ctx, "", status);
}
U0 ResError(CDolCtx *ctx, I64 status, U8 *msg) {
  CJsonBuf jb;
  JbInit(&jb, 256);
  JbObjStart(&jb);
  JbKvI64(&jb, "status", status);
  JbKvStr(&jb, "error", msg);
  JbObjEnd(&jb);
  ResJsonBuf(ctx, &jb, status);
  JbFree(&jb);
}

// First-class DolDoc + Sprite response helpers!
U0 ResDolDoc(CDolCtx *ctx, CDoc *doc, Bool line_nums=TRUE,
             U8 *title=NULL, U8 *link_prefix="/doc/") {
  I64 hlen = 0;
  U8 *html = DolDocToHtmlMem(doc, &hlen, line_nums, title, link_prefix);
  ResBytesOwn(ctx, html, hlen, "text/html; charset=utf-8", 200);
}

U0 ResDolDocFile(CDolCtx *ctx, U8 *path, Bool line_nums=TRUE, U8 *link_prefix="/doc/") {
  I64 hlen = 0;
  U8 *html = DolDocFileToHtmlMem(path, &hlen, line_nums, link_prefix);
  if (!html) { ResError(ctx, 404, "DolDoc file not found"); return; }
  ResBytesOwn(ctx, html, hlen, "text/html; charset=utf-8", 200);
}

U0 ResPng(CDolCtx *ctx, CDC *dc) {
  I64 plen = 0;
  U8 *png = DC2Png(dc, &plen);
  ResBytesOwn(ctx, png, plen, "image/png", 200);
}

// HolyC-native struct reflection helpers (uses `lastclass` right after `obj`!)
U0 ResJsonClass(CDolCtx *ctx, U8 *obj, U8 *class_name=lastclass, I64 status=200) {
  U8 *js = JsonMarshalClass(obj, class_name);
  ResBytesOwn(ctx, js, StrLen(js), "application/json; charset=utf-8", status);
}

Bool ReqJsonClass(CDolCtx *ctx, U8 *obj, U8 *class_name=lastclass) {
  CJsonVal *jv = ReqJson(ctx);
  if (!jv) return FALSE;
  return JsonUnmarshalClass(jv, obj, class_name);
}

U0 ResCapn(CDolCtx *ctx, CCapnBuf *cb, I64 status=200, Bool packed=FALSE) {
  I64 wlen = CapnWireBytes(cb), plen;
  U8 *pbuf;
  if (!cb || wlen <= 0) { ResError(ctx, 500, "Empty Capn buffer"); return; }
  if (packed) {
    pbuf = MAlloc(wlen * 2 + 16);
    plen = CapnPack(cb->words, wlen, pbuf, wlen * 2 + 16);
    if (plen < 0) { Free(pbuf); ResError(ctx, 500, "Capn pack failed"); return; }
    ResBytesOwn(ctx, pbuf, plen, "application/x-capnp-packed", status);
  } else {
    ResBytes(ctx, cb->words, wlen, "application/x-capnp", status);
  }
}

U0 ResCapnClass(CDolCtx *ctx, U8 *obj, U8 *class_name=lastclass, I64 status=200, Bool packed=FALSE) {
  CCapnBuf cb;
  CapnInit(&cb, 64);
  if (!CapnEncodeClass(&cb, obj, class_name)) { CapnFree(&cb); ResError(ctx, 500, "Capn encode failed"); return; }
  ResCapn(ctx, &cb, status, packed);
  CapnFree(&cb);
}

Bool ReqCapnClass(CDolCtx *ctx, U8 *obj, U8 *class_name=lastclass) {
  U8 *ct, *unp;
  I64 ulen, ucap;
  Bool ok;
  if (!ctx->req.body || ctx->req.body_len <= 0) return FALSE;
  ct = ReqHeader(ctx, "Content-Type", "");
  if (ct && StrIMatch("packed", ct)) {
    ucap = ctx->req.body_len * 8 + 64;
    if (ucap > DOL_MAX_BODY) ucap = DOL_MAX_BODY;
    unp = MAlloc(ucap);
    ulen = CapnUnpack(ctx->req.body, ctx->req.body_len, unp, ucap);
    ok = ulen > 0 ? CapnDecodeWireClass(unp, ulen, obj, class_name) : FALSE;
    Free(unp);
    return ok;
  }
  return CapnDecodeWireClass(ctx->req.body, ctx->req.body_len, obj, class_name);
}

U0 ResFormClass(CDolCtx *ctx, U8 *obj, U8 *class_name=lastclass,
                U8 *action="", U8 *title=NULL) {
  I64 hlen = 0;
  U8 *html = HtmlFormFromClass(obj, class_name, action, "POST", title, &hlen);
  if (!html) { ResError(ctx, 500, "Unknown HolyC class"); return; }
  ResBytesOwn(ctx, html, hlen, "text/html; charset=utf-8", 200);
}

Bool ReqFormClass(CDolCtx *ctx, U8 *obj, U8 *class_name=lastclass) {
  CHashClass *cls, *mc, *base;
  CMemberLst *ml;
  U8 *val, *fptr, *jmeta;
  I64 n, cap;
  Bool is_cb, checked;

  cls = HashFind(class_name, Fs->hash_table, HTT_CLASS);
  if (!cls || !obj) return FALSE;
  ml = cls->member_lst_and_root;
  while (ml) {
    jmeta = MemberMetaData("json", ml);
    if (!jmeta || StrCmp(jmeta, "-")) {
      mc = ml->member_class;
      base = OptClassFwd(mc);
      base -= base->ptr_stars_cnt;
      fptr = obj + ml->offset;
      val = ReqForm(ctx, ml->str, NULL);
      is_cb = JsonFieldIsBool(ml);

      if (is_cb && !mc->ptr_stars_cnt && !ml->dim.next) {
        checked = (val != NULL && val[0] != 0 && StrCmp(val, "0") && StrICmp(val, "false"));
        if (base->raw_type == RT_I8 || base->raw_type == RT_U8) *fptr(U8 *) = checked;
        else *fptr(I64 *) = checked;
      } else if (val) {
        if (ml->dim.next && base->raw_type == RT_U8 && !mc->ptr_stars_cnt) {
          cap = ml->dim.total_cnt;
          if (cap > 0) {
            n = StrLen(val);
            if (n >= cap) n = cap - 1;
            MemCpy(fptr, val, n);
            fptr[n] = 0;
          }
        } else if (mc->ptr_stars_cnt == 1 && base->raw_type == RT_U8) {
          *fptr(U8 **) = StrNew(val);
        } else if (!mc->ptr_stars_cnt && (base->type & HTT_INTERNAL_TYPE)) {
          if (base->raw_type == RT_F64 || base->raw_type == RT_UF64) *fptr(F64 *) = Str2F64(val);
          else if (base->raw_type == RT_I8)  *fptr(I8 *)  = Str2I64(val);
          else if (base->raw_type == RT_U8)  *fptr(U8 *)  = Str2I64(val);
          else if (base->raw_type == RT_I16) *fptr(I16 *) = Str2I64(val);
          else if (base->raw_type == RT_U16) *fptr(U16 *) = Str2I64(val);
          else if (base->raw_type == RT_I32) *fptr(I32 *) = Str2I64(val);
          else if (base->raw_type == RT_U32) *fptr(U32 *) = Str2I64(val);
          else *fptr(I64 *) = Str2I64(val);
        }
      }
    }
    ml = ml->next;
  }
  return TRUE;
}

// Serve a static file with ETag/304 Not Modified and RFC 9110 Range/206 Partial Content!
U0 ResFile(CDolCtx *ctx, U8 *fs_path) {
  I64 fsize = 0, r_start, r_end, part_len;
  U8 *data, etag[48], *inm, *rng, *dash, crange[96], *mime;
  U32 crc;

  if (!fs_path || !FileFind(fs_path) || IsDir(fs_path)) {
    ResError(ctx, 404, "File not found");
    return;
  }
  data = FileRead(fs_path, &fsize);
  if (!data) { ResError(ctx, 404, "Cannot read file"); return; }

  crc = Crc32Update(0, data, fsize);
  StrPrint(etag, "\"%x-%08x\"", fsize, crc);
  ResSetHeader(ctx, "ETag", etag);
  ResSetHeader(ctx, "Accept-Ranges", "bytes");
  mime = DolMimeForPath(fs_path);

  inm = ReqHeader(ctx, "If-None-Match");
  if (inm && !StrCmp(inm, etag)) {
    Free(data);
    ctx->res.status = 304;
    return;
  }

  rng = ReqHeader(ctx, "Range");
  if (rng && !StrNCmp(rng, "bytes=", 6) && fsize > 0) {
    rng += 6;
    dash = StrFirstOcc(rng, "-");
    if (dash) {
      if (dash == rng) {
        // Suffix range: bytes=-N
        r_end = fsize - 1;
        r_start = fsize - Str2I64(dash + 1);
        if (r_start < 0) r_start = 0;
      } else {
        r_start = Str2I64(rng);
        if (dash[1]) r_end = Str2I64(dash + 1);
        else r_end = fsize - 1;
      }
      if (r_end >= fsize) r_end = fsize - 1;
      if (r_start < 0 || r_start > r_end || r_start >= fsize) {
        Free(data);
        StrPrint(crange, "bytes */%d", fsize);
        ResSetHeader(ctx, "Content-Range", crange);
        ResError(ctx, 416, "Range Not Satisfiable");
        return;
      }
      part_len = r_end - r_start + 1;
      StrPrint(crange, "bytes %d-%d/%d", r_start, r_end, fsize);
      ResSetHeader(ctx, "Content-Range", crange);
      ResBytes(ctx, data + r_start, part_len, mime, 206);
      Free(data);
      return;
    }
  }

  ResBytesOwn(ctx, data, fsize, mime, 200);
}

// ---- Segment & Parameter Router ----

// Matches pattern like "/users/:id/posts/*rest" against path.
// Populates ctx->req.params on match and returns TRUE.
Bool DolMatchPattern(U8 *pat, U8 *path, CDolKv **params_out) {
  U8 *pp = pat, *sp = path, pname[64], pval[512];
  I64 ni, vi;
  CDolKv *tmp = NULL;

  while (*pp && *sp) {
    if (*pp == '/' && *sp == '/') {
      pp++; sp++;
    } else if (*pp == '*') {
      pp++;
      ni = 0;
      while (*pp && *pp != '/' && ni < 62) pname[ni++] = *pp++;
      pname[ni] = 0;
      if (ni == 0) StrCpy(pname, "path");
      DolKvAdd(&tmp, pname, sp);
      *params_out = tmp;
      return TRUE;
    } else if (*pp == ':') {
      pp++;
      ni = 0;
      while (*pp && *pp != '/' && ni < 62) pname[ni++] = *pp++;
      pname[ni] = 0;
      vi = 0;
      while (*sp && *sp != '/' && vi < 510) pval[vi++] = *sp++;
      pval[vi] = 0;
      if (vi == 0) { DolKvFree(tmp); return FALSE; }
      DolKvAdd(&tmp, pname, pval);
    } else if (*pp == *sp) {
      pp++; sp++;
    } else {
      DolKvFree(tmp);
      return FALSE;
    }
  }
  // Allow trailing wildcard to match empty remainder ("/doc/*path" matches "/doc/")
  if (*pp == '*' && !*sp) {
    pp++;
    ni = 0;
    while (*pp && *pp != '/' && ni < 62) pname[ni++] = *pp++;
    pname[ni] = 0;
    if (ni == 0) StrCpy(pname, "path");
    DolKvAdd(&tmp, pname, "");
    *params_out = tmp;
    return TRUE;
  }
  if (!*pp && !*sp) {
    *params_out = tmp;
    return TRUE;
  }
  DolKvFree(tmp);
  return FALSE;
}

// ---- Traversal-Proof DolDoc + Static Directory Mount ----

Bool DolPathIsSafe(U8 *rel) {
  U8 *p = rel;
  if (!rel) return FALSE;
  if (rel[0] == '/' || rel[0] == '\\') return FALSE;
  while (*p) {
    if (p[0] == '.' && p[1] == '.') return FALSE;
    if (p[0] == '\\' || p[0] == ':' || p[0] < 0x20) return FALSE;
    p++;
  }
  return TRUE;
}

U0 DolServeMountDirIndex(CDolCtx *ctx, U8 *url_base, U8 *fs_dir) {
  CDolStrBuf sb;
  CDirEntry *de, *cur;
  U8 *mask, *esc_name, *url;
  SbInit(&sb, 4096);
  SbPut(&sb, "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Index of ");
  SbPutEscHtml(&sb, url_base);
  SbPut(&sb, "</title><style>body{font-family:ui-monospace,monospace;max-width:900px;margin:24px auto;padding:0 16px}"
             "h1{color:#0000aa;border-bottom:2px solid #0000aa;padding-bottom:6px}"
             "ul{list-style:none;padding:0}li{padding:4px 0}a{color:#0000aa;text-decoration:none}"
             "a:hover{text-decoration:underline}.tag{font-size:12px;padding:1px 6px;border-radius:3px;"
             "background:#eef;color:#00a;margin-left:8px}</style></head><body><h1>Index of ");
  SbPutEscHtml(&sb, url_base);
  SbPut(&sb, "</h1><ul>");

  mask = MStrPrint("%s/*", fs_dir);
  de = FilesFind(mask);
  Free(mask);
  cur = de;
  while (cur) {
    if (StrCmp(cur->name, ".") && StrCmp(cur->name, "..")) {
      esc_name = HtmlEscape(cur->name);
      if (url_base[StrLen(url_base) - 1] == '/')
        url = MStrPrint("%s%s", url_base, cur->name);
      else
        url = MStrPrint("%s/%s", url_base, cur->name);
      SbPut(&sb, "<li><a href=\"");
      SbPutEscHtml(&sb, url);
      SbPut(&sb, "\">");
      SbPut(&sb, esc_name);
      if (cur->attr & RS_ATTR_DIR) SbPut(&sb, "/</a><span class=\"tag\">dir</span>");
      else if (DolIsDolDocPath(cur->name)) SbPut(&sb, "</a><span class=\"tag\">DolDoc</span>");
      else SbPut(&sb, "</a>");
      SbPut(&sb, "</li>\n");
      Free(esc_name);
      Free(url);
    }
    cur = cur->next;
  }
  DirTreeDel(de);
  SbPut(&sb, "</ul></body></html>\n");
  ResBytesOwn(ctx, sb.buf, sb.len, "text/html; charset=utf-8", 200);
}

Bool DolTryMounts(CDolCtx *ctx) {
  CDolApp *app = ctx->app;
  I64 i, plen;
  U8 *rel, *fs_path, *lpfx, *raw_q;

  if (StrCmp(ctx->req.method, "GET") && StrCmp(ctx->req.method, "HEAD"))
    return FALSE;

  for (i = 0; i < app->mount_cnt; i++) {
    plen = StrLen(app->mounts[i].prefix);
    if (!StrNCmp(ctx->req.path, app->mounts[i].prefix, plen) &&
        (ctx->req.path[plen] == '/' || ctx->req.path[plen] == 0)) {
      rel = ctx->req.path + plen;
      if (*rel == '/') rel++;
      if (!DolPathIsSafe(rel)) { ResError(ctx, 403, "Forbidden path"); return TRUE; }
      if (rel[0]) fs_path = MStrPrint("%s/%s", app->mounts[i].root, rel);
      else fs_path = StrNew(app->mounts[i].root);

      if (!FileFind(fs_path)) {
        Free(fs_path);
        ResError(ctx, 404, "Not Found");
        return TRUE;
      }
      if (IsDir(fs_path)) {
        DolServeMountDirIndex(ctx, ctx->req.path, fs_path);
      } else {
        raw_q = ReqQuery(ctx, "raw", "");
        if (app->mounts[i].render_doldoc && DolIsDolDocPath(fs_path) && StrCmp(raw_q, "1")) {
          lpfx = MStrPrint("%s/", app->mounts[i].prefix);
          ResDolDocFile(ctx, fs_path, TRUE, lpfx);
          Free(lpfx);
        } else {
          ResFile(ctx, fs_path);
        }
      }
      Free(fs_path);
      return TRUE;
    }
  }
  return FALSE;
}

// ---- Middleware Pipeline & Dispatch ----

U0 DolNext(CDolCtx *ctx) {
  CDolApp *app = ctx->app;
  U0 (*mw)(CDolCtx *c);
  if (ctx->mw_idx < app->mw_cnt) {
    mw = app->mws[ctx->mw_idx++];
    (*mw)(ctx);
    return;
  }
  if (ctx->matched_route && !ctx->matched_route->is_ws && ctx->matched_route->handler) {
    (*ctx->matched_route->handler)(ctx);
  } else if (ctx->route_405) {
    ResSetHeader(ctx, "Allow", ctx->allow_hdr);
    ResError(ctx, 405, "Method Not Allowed");
  } else if (!DolTryMounts(ctx)) {
    ResError(ctx, 404, "Route Not Found");
  }
}

// Built-in middlewares
U0 MwLogger(CDolCtx *ctx) {
  F64 dt;
  DolNext(ctx);
  dt = (tS - ctx->t_start) * 1000.0;
  "[DolNet] %s %s %s -> %d (%dB, %.2fms)\n",
    ctx->req.proto, ctx->req.method, ctx->req.path,
    ctx->res.status, ctx->res.body_len, dt;
}

U0 MwCors(CDolCtx *ctx) {
  ResSetHeader(ctx, "Access-Control-Allow-Origin", "*");
  ResSetHeader(ctx, "Access-Control-Allow-Methods", "GET, POST, PUT, PATCH, DELETE, OPTIONS");
  ResSetHeader(ctx, "Access-Control-Allow-Headers", "Content-Type, Authorization");
  if (!StrCmp(ctx->req.method, "OPTIONS")) {
    ctx->res.status = 204;
    return;
  }
  DolNext(ctx);
}

U0 MwSecurityHeaders(CDolCtx *ctx) {
  ResSetHeader(ctx, "X-Content-Type-Options", "nosniff");
  ResSetHeader(ctx, "Referrer-Policy", "strict-origin-when-cross-origin");
  DolNext(ctx);
}

// Match route & execute middleware chain
U0 DolDispatch(CDolCtx *ctx) {
  CDolApp *app = ctx->app;
  I64 i, alen = 0;
  CDolKv *tmp_params = NULL;
  Bool method_ok;
  U8 *alt_buf, *ws_key, accept[64], upg[256];
  CWsConn ws;

  ctx->t_start = tS;
  ctx->res.status = 200;
  ctx->mw_idx = 0;
  ctx->matched_route = NULL;
  ctx->route_405 = FALSE;
  ctx->allow_hdr[0] = 0;

  // Advertise HTTP/3 via Alt-Svc on HTTPS responses when QUIC is running!
  if (ctx->req.is_tls && !ctx->req.is_h3 && app->quic_port > 0) {
    alt_buf = MStrPrint("h3=\":%d\"; ma=86400", app->quic_port);
    ResSetHeader(ctx, "Alt-Svc", alt_buf);
    Free(alt_buf);
  }

  for (i = 0; i < app->route_cnt; i++) {
    tmp_params = NULL;
    if (DolMatchPattern(app->routes[i].pattern, ctx->req.path, &tmp_params)) {
      method_ok = !StrCmp(app->routes[i].method, "*") ||
                  !StrCmp(app->routes[i].method, ctx->req.method) ||
                  (!StrCmp(ctx->req.method, "HEAD") && !StrCmp(app->routes[i].method, "GET"));
      if (method_ok) {
        ctx->req.params = tmp_params;
        ctx->matched_route = &app->routes[i];
        break;
      } else {
        DolKvFree(tmp_params);
        ctx->route_405 = TRUE;
        if (alen > 0 && alen < 110) {
          StrCpy(ctx->allow_hdr + alen, ", ");
          alen += 2;
        }
        if (alen + StrLen(app->routes[i].method) < 124) {
          StrCpy(ctx->allow_hdr + alen, app->routes[i].method);
          alen += StrLen(app->routes[i].method);
        }
      }
    }
  }

  // Handle WebSocket upgrade before normal middleware if matched WS route
  if (ctx->matched_route && ctx->matched_route->is_ws && ctx->io) {
    ws_key = ReqHeader(ctx, "Sec-WebSocket-Key");
    if (!ws_key || !ws_key[0]) {
      ResError(ctx, 400, "Missing Sec-WebSocket-Key");
      return;
    }
    WsComputeAccept(ws_key, accept);
    StrPrint(upg,
      "HTTP/1.1 101 Switching Protocols\r\n"
      "Upgrade: websocket\r\n"
      "Connection: Upgrade\r\n"
      "Sec-WebSocket-Accept: %s\r\n\r\n", accept);
    DolIoWriteAll(ctx->io, upg, StrLen(upg));
    ctx->res.hijacked = TRUE;
    ctx->res.sent = TRUE;
    ws.io = ctx->io;
    ws.closed = FALSE;
    (*ctx->matched_route->ws_handler)(ctx, &ws);
    if (!ws.closed) WsSendClose(&ws, 1000);
    return;
  }

  DolNext(ctx);
}

U0 DolCtxCleanup(CDolCtx *ctx) {
  if (ctx->req.headers) DolKvFree(ctx->req.headers);
  if (ctx->req.query)   DolKvFree(ctx->req.query);
  if (ctx->req.params)  DolKvFree(ctx->req.params);
  if (ctx->req.cookies) DolKvFree(ctx->req.cookies);
  if (ctx->req.form)    DolKvFree(ctx->req.form);
  if (ctx->req.body)    Free(ctx->req.body);
  if (ctx->req.json)    JsonFree(ctx->req.json);
  if (ctx->res.headers) DolKvFree(ctx->res.headers);
  if (ctx->res.ct_owned && ctx->res.content_type) Free(ctx->res.content_type);
  if (ctx->res.body && ctx->res.body_owned) Free(ctx->res.body);
}

// ---- HTTP/1.1 Parser, Chunked Decoder & Keep-Alive Connection Loop ----

// Strict ASCII non-negative decimal integer parser for Content-Length (RFC 9110 Sec. 8.6)
I64 DolParseStrictLen(U8 *s) {
  I64 v = 0, digits = 0;
  if (!s) return -1;
  while (*s == ' ' || *s == '\t') s++;
  while (*s >= '0' && *s <= '9') {
    if (v > (DOL_MAX_BODY / 10)) return -1;
    v = v * 10 + (*s - '0');
    if (v > DOL_MAX_BODY) return -1;
    digits++;
    s++;
  }
  while (*s == ' ' || *s == '\t') s++;
  if (digits == 0 || *s != 0) return -1;
  return v;
}

// Read HTTP/1.1 Transfer-Encoding: chunked body with strict overflow & framing checks
U8 *DolReadChunkedBody(CDolIo *io, I64 *len_out) {
  CDolStrBuf sb;
  U8 line[64], ch, crlf[2];
  I64 li, csz, h, digits;
  U8 *tmp;
  SbInit(&sb, 1024);
  while (TRUE) {
    li = 0;
    while (TRUE) {
      if (DolIoRead(io, &ch, 1) <= 0) { Free(sb.buf); return NULL; }
      if (ch == '\n') break;
      if (ch != '\r') {
        if (li >= 62) { Free(sb.buf); return NULL; }
        line[li++] = ch;
      }
    }
    line[li] = 0;
    csz = 0;
    digits = 0;
    li = 0;
    while (line[li] && line[li] != ';' && line[li] != ' ' && line[li] != '\t') {
      h = DolHexVal(line[li]);
      if (h < 0) { Free(sb.buf); return NULL; }
      if (csz > ((DOL_MAX_BODY - sb.len) >> 4)) { Free(sb.buf); return NULL; }
      csz = (csz << 4) | h;
      digits++;
      li++;
    }
    if (digits == 0 || csz < 0) { Free(sb.buf); return NULL; }
    if (csz == 0) {
      if (DolIoReadExact(io, crlf, 2) < 0 || crlf[0] != '\r' || crlf[1] != '\n') {
        Free(sb.buf);
        return NULL;
      }
      break;
    }
    if (sb.len + csz > DOL_MAX_BODY) { Free(sb.buf); return NULL; }
    tmp = MAlloc(csz);
    if (DolIoReadExact(io, tmp, csz) < 0) { Free(tmp); Free(sb.buf); return NULL; }
    SbPut(&sb, tmp, csz);
    Free(tmp);
    if (DolIoReadExact(io, crlf, 2) < 0 || crlf[0] != '\r' || crlf[1] != '\n') {
      Free(sb.buf);
      return NULL;
    }
  }
  *len_out = sb.len;
  return sb.buf;
}

// Read & parse one HTTP/1.1 request. Returns TRUE on valid request, FALSE on EOF/error.
Bool DolReadHttp1Req(CDolIo *io, CDolCtx *ctx, Bool is_tls) {
  U8 *hbuf;
  I64 hlen = 0, hdr_end = -1, r, i, clen = 0, plen;
  U8 *p, *line_end, *sp1, *sp2, *colon, *qmark, *te, *cl_h, *conn_h, *ck_h, *vp;
  U8 raw_p[1024];
  CDolKv *hkv;

  if (!io->hdr_buf) io->hdr_buf = MAlloc(DOL_MAX_HDR_SIZE + 1);
  hbuf = io->hdr_buf;

  while (hdr_end < 0 && hlen < DOL_MAX_HDR_SIZE) {
    r = DolIoRead(io, hbuf + hlen, DOL_MAX_HDR_SIZE - hlen);
    if (r <= 0) return FALSE;
    hlen += r;
    hbuf[hlen] = 0;
    for (i = 0; i + 3 < hlen; i++) {
      if (hbuf[i] == '\r' && hbuf[i + 1] == '\n' &&
          hbuf[i + 2] == '\r' && hbuf[i + 3] == '\n') {
        hdr_end = i + 4;
        break;
      }
    }
  }
  if (hdr_end < 0) return FALSE;
  // Reject embedded NUL bytes inside HTTP header block (prevents truncation smuggling)
  for (i = 0; i < hdr_end; i++) {
    if (hbuf[i] == 0) return FALSE;
  }

  // Stash leftover bytes beyond header end back into io->peek_buf (for body or pipelining!)
  if (hlen > hdr_end) {
    if (io->peek_buf) Free(io->peek_buf);
    io->peek_len = hlen - hdr_end;
    io->peek_pos = 0;
    io->peek_buf = MAlloc(io->peek_len);
    MemCpy(io->peek_buf, hbuf + hdr_end, io->peek_len);
  }
  hbuf[hdr_end] = 0;

  // Parse request line: METHOD SP REQUEST-TARGET SP HTTP/1.x CRLF
  p = hbuf;
  line_end = StrMatch("\r\n", p);
  if (!line_end) return FALSE;
  *line_end = 0;
  sp1 = StrFirstOcc(p, " ");
  if (!sp1) return FALSE;
  *sp1 = 0;
  sp2 = StrFirstOcc(sp1 + 1, " ");
  if (!sp2) return FALSE;
  *sp2 = 0;

  if (StrLen(p) > 15) return FALSE;
  StrCpy(ctx->req.method, p);
  if (StrLen(sp1 + 1) > 1023) return FALSE;
  StrCpy(ctx->req.raw_url, sp1 + 1);
  if (StrLen(sp2 + 1) > 15) StrCpy(ctx->req.proto, "HTTP/1.1");
  else StrCpy(ctx->req.proto, sp2 + 1);
  ctx->req.is_tls = is_tls;
  ctx->req.is_h3 = FALSE;

  // Split path & query string
  qmark = StrFirstOcc(ctx->req.raw_url, "?");
  if (qmark) {
    plen = qmark - ctx->req.raw_url;
    if (plen > 1023) plen = 1023;
    MemCpy(raw_p, ctx->req.raw_url, plen); raw_p[plen] = 0;
    DolUrlDecode(raw_p, ctx->req.path, 1024, FALSE);
    StrCpy(ctx->req.query_str, qmark + 1);
    DolParseKvEncoded(ctx->req.query_str, &ctx->req.query);
  } else {
    DolUrlDecode(ctx->req.raw_url, ctx->req.path, 1024, FALSE);
    ctx->req.query_str[0] = 0;
  }

  // Parse headers zero-copy into ctx->req.hdr_k / hdr_v (pointing straight into io->hdr_buf)
  p = line_end + 2;
  ctx->req.hdr_cnt = 0;
  while (*p && !(p[0] == '\r' && p[1] == '\n')) {
    line_end = StrMatch("\r\n", p);
    if (!line_end) break;
    *line_end = 0;
    colon = StrFirstOcc(p, ":");
    if (colon) {
      *colon = 0;
      vp = colon + 1;
      while (*vp == ' ' || *vp == '\t') vp++;
      if (ctx->req.hdr_cnt < 32) {
        ctx->req.hdr_k[ctx->req.hdr_cnt] = p;
        ctx->req.hdr_v[ctx->req.hdr_cnt] = vp;
        ctx->req.hdr_cnt++;
      } else {
        DolKvAdd(&ctx->req.headers, p, vp);
      }
    }
    p = line_end + 2;
  }

  // Keep-Alive policy (RFC 9112 Sec. 9.3: HTTP/1.1 defaults keep-alive unless Connection: close)
  conn_h = ReqHeader(ctx, "Connection");
  if (!StrCmp(ctx->req.proto, "HTTP/1.0")) {
    ctx->req.keep_alive = conn_h && StrIMatch("keep-alive", conn_h);
  } else {
    ctx->req.keep_alive = !(conn_h && StrIMatch("close", conn_h));
  }

  // Parse Cookies
  ck_h = ReqHeader(ctx, "Cookie");
  if (ck_h) DolParseCookies(ck_h, &ctx->req.cookies);

  // Read Body (RFC 9112 Sec. 6.3: reject TE+CL smuggling and conflicting duplicate CL headers)
  te = ReqHeader(ctx, "Transfer-Encoding");
  cl_h = ReqHeader(ctx, "Content-Length");
  if (te && cl_h) return FALSE;
  if (te && !StrIMatch("chunked", te)) return FALSE;
  if (cl_h) {
    clen = DolParseStrictLen(cl_h);
    if (clen < 0) return FALSE;
    for (i = 0; i < ctx->req.hdr_cnt; i++) {
      if (!StrICmp(ctx->req.hdr_k[i], "Content-Length")) {
        if (DolParseStrictLen(ctx->req.hdr_v[i]) != clen) return FALSE;
      }
    }
    hkv = ctx->req.headers;
    while (hkv) {
      if (!StrICmp(hkv->k, "Content-Length")) {
        if (DolParseStrictLen(hkv->v) != clen) return FALSE;
      }
      hkv = hkv->next;
    }
  }
  if (te && StrIMatch("chunked", te)) {
    ctx->req.body = DolReadChunkedBody(io, &ctx->req.body_len);
    if (!ctx->req.body) return FALSE;
  } else if (cl_h) {
    if (clen > 0) {
      ctx->req.body = MAlloc(clen + 1);
      if (DolIoReadExact(io, ctx->req.body, clen) < 0) return FALSE;
      ctx->req.body[clen] = 0;
      ctx->req.body_len = clen;
    }
  }
  return TRUE;
}

I64 DolPutDec(U8 *out, I64 v) {
  U8 rev[24];
  I64 n = 0, i;
  if (v <= 0) { out[0] = '0'; return 1; }
  while (v > 0) { rev[n++] = '0' + (v % 10); v /= 10; }
  for (i = 0; i < n; i++) out[i] = rev[n - 1 - i];
  return n;
}

U0 DolWriteHttp1Res(CDolIo *io, CDolCtx *ctx) {
  // Fast-path stack header buffer (zero heap alloc for responses with <= 1KB headers!)
  U8 sbuf[1024], line[256];
  I64 sp = 0, kl, vl, ll;
  CDolStrBuf sb;
  CDolKv *kv;
  Bool is_head = !StrCmp(ctx->req.method, "HEAD");
  Bool no_body = (ctx->res.status == 204 || ctx->res.status == 304);
  Bool use_heap = FALSE;

  if (ctx->res.sent || ctx->res.hijacked) return;
  if (ctx->res.status == 200 && ctx->req.keep_alive) {
    MemCpy(sbuf, "HTTP/1.1 200 OK\r\nServer: DolNet/2.0\r\nConnection: keep-alive\r\nContent-Length: ", 77);
    sp = 77;
    sp += DolPutDec(sbuf + sp, ctx->res.body_len);
    sbuf[sp++] = '\r'; sbuf[sp++] = '\n';
  } else {
    StrPrint(line, "HTTP/1.1 %d %s\r\nServer: DolNet/2.0\r\n",
             ctx->res.status, DolStatusText(ctx->res.status));
    ll = StrLen(line);
    MemCpy(sbuf + sp, line, ll); sp += ll;
    if (ctx->req.keep_alive) { MemCpy(sbuf + sp, "Connection: keep-alive\r\n", 24); sp += 24; }
    else { MemCpy(sbuf + sp, "Connection: close\r\n", 19); sp += 19; }
    if (!no_body) {
      MemCpy(sbuf + sp, "Content-Length: ", 16); sp += 16;
      sp += DolPutDec(sbuf + sp, ctx->res.body_len);
      sbuf[sp++] = '\r'; sbuf[sp++] = '\n';
    }
  }
  if (ctx->res.content_type && ctx->res.content_type[0]) {
    vl = StrLen(ctx->res.content_type);
    if (sp + 16 + vl < 1020) {
      MemCpy(sbuf + sp, "Content-Type: ", 14); sp += 14;
      MemCpy(sbuf + sp, ctx->res.content_type, vl); sp += vl;
      sbuf[sp++] = '\r'; sbuf[sp++] = '\n';
    }
  }

  kv = ctx->res.headers;
  while (kv) {
    kl = StrLen(kv->k);
    vl = StrLen(kv->v);
    if (!use_heap && sp + kl + vl + 8 < 1020) {
      MemCpy(sbuf + sp, kv->k, kl); sp += kl;
      sbuf[sp++] = ':'; sbuf[sp++] = ' ';
      MemCpy(sbuf + sp, kv->v, vl); sp += vl;
      sbuf[sp++] = '\r'; sbuf[sp++] = '\n';
    } else {
      if (!use_heap) {
        SbInit(&sb, 2048);
        SbPut(&sb, sbuf, sp);
        use_heap = TRUE;
      }
      SbPut(&sb, kv->k, kl);
      SbPut(&sb, ": ", 2);
      SbPut(&sb, kv->v, vl);
      SbPut(&sb, "\r\n", 2);
    }
    kv = kv->next;
  }

  if (!use_heap) {
    sbuf[sp++] = '\r'; sbuf[sp++] = '\n';
    if (is_head || no_body || !ctx->res.body || ctx->res.body_len <= 0)
      DolIoWriteAll(io, sbuf, sp);
    else
      DolIoWritePair(io, sbuf, sp, ctx->res.body, ctx->res.body_len);
  } else {
    SbPut(&sb, "\r\n", 2);
    if (is_head || no_body || !ctx->res.body || ctx->res.body_len <= 0)
      DolIoWriteAll(io, sb.buf, sb.len);
    else
      DolIoWritePair(io, sb.buf, sb.len, ctx->res.body, ctx->res.body_len);
    Free(sb.buf);
  }
  ctx->res.sent = TRUE;
}

class CDolConnArg {
  CDolApp *app;
  I64 sock;
  Bool is_tls;
};

U0 DolConnWorker(CDolConnArg *arg) {
  CDolApp *app = arg->app;
  I64 sock = arg->sock, req_cnt = 0;
  Bool is_tls = arg->is_tls, ka;
  CDolIo io;
  CDolCtx ctx;
  Free(arg);

  NetSetOpt(sock, NET_OPT_NODELAY, 1);
  if (!is_tls) NetSetOpt(sock, NET_OPT_NONBLOCK, 1);
  else NetSetOpt(sock, NET_OPT_RCVTIMEO_MS, 15000);
  MemSet(&io, 0, sizeof(CDolIo));
  io.sock = sock;

  if (is_tls) {
    io.tls = TlsAccept(sock, &app->tls_ctx);
    if (!io.tls) { NetClose(sock); return; }
  }

  while (!io.closed && app->running) {
    MemSet(&ctx, 0, sizeof(CDolCtx));
    ctx.app = app;
    ctx.io = &io;
    if (!DolReadHttp1Req(&io, &ctx, is_tls)) {
      DolCtxCleanup(&ctx);
      break;
    }
    DolDispatch(&ctx);
    DolWriteHttp1Res(&io, &ctx);
    ka = ctx.req.keep_alive && !ctx.res.hijacked;
    DolCtxCleanup(&ctx);
    req_cnt++;
    if (!ka) break;
  }

  if (io.peek_buf) Free(io.peek_buf);
  if (io.hdr_buf) Free(io.hdr_buf);
  if (io.tls) TlsClose(io.tls);
  NetClose(sock);
}

// ---- QUIC v1 / HTTP/3 Bridge -> Identical CDolApp Router & Middleware! ----

U0 DolQuicBridgeHandler(CH3Req *h3req, CH3Res *h3res, I64 user_data) {
  CDolApp *app = user_data;
  CDolCtx ctx;
  CDolKv *kv;
  U8 *qmark, raw_p[1024];
  I64 plen, ep = 0, room;

  MemSet(&ctx, 0, sizeof(CDolCtx));
  ctx.app = app;
  StrCpy(ctx.req.method, h3req->method);
  StrCpy(ctx.req.raw_url, h3req->path);
  StrCpy(ctx.req.proto, "HTTP/3");
  ctx.req.is_tls = TRUE;
  ctx.req.is_h3 = TRUE;

  qmark = StrFirstOcc(ctx.req.raw_url, "?");
  if (qmark) {
    plen = qmark - ctx.req.raw_url;
    if (plen > 1023) plen = 1023;
    MemCpy(raw_p, ctx.req.raw_url, plen); raw_p[plen] = 0;
    DolUrlDecode(raw_p, ctx.req.path, 1024, FALSE);
    StrCpy(ctx.req.query_str, qmark + 1);
    DolParseKvEncoded(ctx.req.query_str, &ctx.req.query);
  } else {
    DolUrlDecode(ctx.req.raw_url, ctx.req.path, 1024, FALSE);
  }

  if (h3req->authority[0])    DolKvAdd(&ctx.req.headers, "Host", h3req->authority);
  if (h3req->content_type[0]) DolKvAdd(&ctx.req.headers, "Content-Type", h3req->content_type);
  if (h3req->user_agent[0])   DolKvAdd(&ctx.req.headers, "User-Agent", h3req->user_agent);
  if (h3req->accept[0])       DolKvAdd(&ctx.req.headers, "Accept", h3req->accept);
  if (h3req->range[0])        DolKvAdd(&ctx.req.headers, "Range", h3req->range);
  if (h3req->if_none_match[0]) DolKvAdd(&ctx.req.headers, "If-None-Match", h3req->if_none_match);
  if (h3req->cookie[0]) {
    DolKvAdd(&ctx.req.headers, "Cookie", h3req->cookie);
    DolParseCookies(h3req->cookie, &ctx.req.cookies);
  }
  if (h3req->body && h3req->body_len > 0) {
    ctx.req.body = MAlloc(h3req->body_len + 1);
    MemCpy(ctx.req.body, h3req->body, h3req->body_len);
    ctx.req.body[h3req->body_len] = 0;
    ctx.req.body_len = h3req->body_len;
  }

  DolDispatch(&ctx);

  h3res->status = ctx.res.status;
  h3res->content_type[0] = 0;
  h3res->extra_hdrs[0] = 0;
  if (ctx.res.content_type && ctx.res.content_type[0]) {
    plen = StrLen(ctx.res.content_type); if (plen > 127) plen = 127;
    MemCpy(h3res->content_type, ctx.res.content_type, plen);
    h3res->content_type[plen] = 0;
  }
  kv = ctx.res.headers;
  while (kv) {
    if (!StrICmp(kv->k, "Content-Type")) {
      plen = StrLen(kv->v); if (plen > 127) plen = 127;
      MemCpy(h3res->content_type, kv->v, plen); h3res->content_type[plen] = 0;
    } else {
      room = 1020 - ep;
      if (StrLen(kv->k) + StrLen(kv->v) + 4 < room) {
        StrPrint(h3res->extra_hdrs + ep, "%s: %s\r\n", kv->k, kv->v);
        ep += StrLen(h3res->extra_hdrs + ep);
      }
    }
    kv = kv->next;
  }
  // Transfer ownership of body buffer directly to QUIC response (or copy inline_body!)
  if (ctx.res.body && ctx.res.body_len > 0 && StrCmp(ctx.req.method, "HEAD")) {
    if (ctx.res.body_owned) {
      h3res->body = ctx.res.body;
      h3res->body_len = ctx.res.body_len;
      h3res->own_body = TRUE;
      ctx.res.body = NULL;
      ctx.res.body_owned = FALSE;
    } else {
      h3res->body = MAlloc(ctx.res.body_len + 1);
      MemCpy(h3res->body, ctx.res.body, ctx.res.body_len);
      h3res->body[ctx.res.body_len] = 0;
      h3res->body_len = ctx.res.body_len;
      h3res->own_body = TRUE;
    }
  }
  DolCtxCleanup(&ctx);
}

// ---- App Construction, Route Registration & Multi-Protocol Launchers ----

CDolApp *AppNew() {
  CDolApp *app = CAlloc(sizeof(CDolApp));
  app->mux = NetMuxNew;
  app->http_sock = -1;
  app->https_sock = -1;
  app->running = TRUE;
  return app;
}

U0 AppInitTlsSelfSigned(CDolApp *app, U8 *alpn="http/1.1") {
  TlsCtxFree(&app->tls_ctx);
  TlsCtxInitSelfSigned(&app->tls_ctx, alpn);
  app->tls_ready = TRUE;
}

Bool AppInitTlsPemFiles(CDolApp *app, U8 *cert_pem_path, U8 *key_pem_path, U8 *alpn="http/1.1") {
  TlsCtxFree(&app->tls_ctx);
  if (!TlsCtxLoadPemFiles(&app->tls_ctx, cert_pem_path, key_pem_path, alpn)) {
    app->tls_ready = FALSE;
    return FALSE;
  }
  app->tls_ready = TRUE;
  return TRUE;
}

U0 AppUse(CDolApp *app, U8 *mw) {
  if (app->mw_cnt < DOL_MAX_MW) app->mws[app->mw_cnt++] = mw;
}

U0 AppGroupBegin(CDolApp *app, U8 *prefix) {
  StrCpy(app->group_prefix, prefix);
}
U0 AppGroupEnd(CDolApp *app) {
  app->group_prefix[0] = 0;
}

U0 AppRoute(CDolApp *app, U8 *method, U8 *pattern, U0 (*handler)(CDolCtx *ctx)) {
  CDolRoute *r;
  if (app->route_cnt >= DOL_MAX_ROUTES) return;
  r = &app->routes[app->route_cnt++];
  StrCpy(r->method, method);
  if (app->group_prefix[0]) StrPrint(r->pattern, "%s%s", app->group_prefix, pattern);
  else StrCpy(r->pattern, pattern);
  r->is_ws = FALSE;
  r->handler = handler;
}

U0 AppGet(CDolApp *app, U8 *pat, U0 (*h)(CDolCtx *ctx))    { AppRoute(app, "GET", pat, h); }
U0 AppHead(CDolApp *app, U8 *pat, U0 (*h)(CDolCtx *ctx))   { AppRoute(app, "HEAD", pat, h); }
U0 AppPost(CDolApp *app, U8 *pat, U0 (*h)(CDolCtx *ctx))   { AppRoute(app, "POST", pat, h); }
U0 AppPut(CDolApp *app, U8 *pat, U0 (*h)(CDolCtx *ctx))    { AppRoute(app, "PUT", pat, h); }
U0 AppPatch(CDolApp *app, U8 *pat, U0 (*h)(CDolCtx *ctx))  { AppRoute(app, "PATCH", pat, h); }
U0 AppDelete(CDolApp *app, U8 *pat, U0 (*h)(CDolCtx *ctx)) { AppRoute(app, "DELETE", pat, h); }
U0 AppAny(CDolApp *app, U8 *pat, U0 (*h)(CDolCtx *ctx))    { AppRoute(app, "*", pat, h); }

U0 AppWs(CDolApp *app, U8 *pattern, U0 (*ws_h)(CDolCtx *ctx, CWsConn *ws)) {
  CDolRoute *r;
  if (app->route_cnt >= DOL_MAX_ROUTES) return;
  r = &app->routes[app->route_cnt++];
  StrCpy(r->method, "GET");
  if (app->group_prefix[0]) StrPrint(r->pattern, "%s%s", app->group_prefix, pattern);
  else StrCpy(r->pattern, pattern);
  r->is_ws = TRUE;
  r->ws_handler = ws_h;
}

U0 AppMountDolDoc(CDolApp *app, U8 *url_prefix, U8 *fs_root, Bool render_doldoc=TRUE) {
  CDolMount *m;
  if (app->mount_cnt >= DOL_MAX_MOUNTS) return;
  m = &app->mounts[app->mount_cnt++];
  StrCpy(m->prefix, url_prefix);
  StrCpy(m->root, fs_root);
  m->render_doldoc = render_doldoc;
}

I64 AppBindHttp(CDolApp *app, U8 *host="0.0.0.0", I64 port=8080) {
  CNetAddr *ba = NetAddrNew(host, port);
  CUDPAddr *loc;
  I64 s = NetSocketNew;
  NetSetOpt(s, NET_OPT_REUSEADDR, 1);
  if (NetBindIn(s, ba) < 0 || NetListen(s, 128) < 0) {
    NetAddrDel(ba); NetClose(s); return -1;
  }
  NetAddrDel(ba);
  loc = NetLocalAddr(s);
  app->http_sock = s;
  app->http_port = loc->port;
  NetUDPAddrDel(loc);
  NetMuxAdd(app->mux, s, NET_POLLIN, 1);
  return app->http_port;
}

I64 AppBindHttps(CDolApp *app, U8 *host="0.0.0.0", I64 port=8443) {
  CNetAddr *ba = NetAddrNew(host, port);
  CUDPAddr *loc;
  I64 s = NetSocketNew;
  if (!app->tls_ready) AppInitTlsSelfSigned(app, "http/1.1");
  NetSetOpt(s, NET_OPT_REUSEADDR, 1);
  if (NetBindIn(s, ba) < 0 || NetListen(s, 128) < 0) {
    NetAddrDel(ba); NetClose(s); return -1;
  }
  NetAddrDel(ba);
  loc = NetLocalAddr(s);
  app->https_sock = s;
  app->https_port = loc->port;
  NetUDPAddrDel(loc);
  NetMuxAdd(app->mux, s, NET_POLLIN, 2);
  return app->https_port;
}

I64 AppBindQuic(CDolApp *app, U8 *host="0.0.0.0", I64 port=8443) {
  CUDPAddr *loc;
  CTlsCtx *qctx;
  if (!app->tls_ready) AppInitTlsSelfSigned(app, "http/1.1");
  // Clone TLS identity (same Ed25519 cert!) with ALPN="h3" for HTTP/3
  qctx = CAlloc(sizeof(CTlsCtx));
  MemCpy(qctx, &app->tls_ctx, sizeof(CTlsCtx));
  StrCpy(qctx->alpn, "h3");
  app->quic_srv = QuicServerNew(host, port, qctx, &DolQuicBridgeHandler, app);
  if (!app->quic_srv) { Free(qctx); return -1; }
  loc = NetLocalAddr(app->quic_srv->udp_sock);
  app->quic_port = loc->port;
  NetUDPAddrDel(loc);
  NetMuxAdd(app->mux, app->quic_srv->udp_sock, NET_POLLIN, 3);
  return app->quic_port;
}

// Single unified epoll/kqueue/poll event tick servicing HTTP/1.1 + HTTPS TLS 1.3 + HTTP/3 QUIC v1!
I64 AppPoll(CDolApp *app, I64 timeout_ms=10) {
  I64 fds[16], evs[16], uds[16], n, i, cli, rlen, cpu;
  CDolConnArg *carg;
  U8 *ubuf;
  CUDPAddr *peer;

  n = NetMuxWait(app->mux, fds, evs, uds, 16, timeout_ms);
  for (i = 0; i < n; i++) {
    if (evs[i] & NET_POLLIN) {
      if (uds[i] == 1 || uds[i] == 2) {
        cli = NetAccept(fds[i], NULL);
        if (cli >= 0) {
          carg = MAlloc(sizeof(CDolConnArg));
          carg->app = app;
          carg->sock = cli;
          carg->is_tls = (uds[i] == 2);
          cpu = -1;
          if (mp_cnt > 1) {
            app->next_cpu++;
            cpu = 1 + (app->next_cpu % (mp_cnt - 1));
          }
          Spawn(&DolConnWorker, carg, "DolConn", cpu, Fs);
        }
      } else if (uds[i] == 3 && app->quic_srv) {
        ubuf = MAlloc(4096);
        peer = NULL;
        rlen = NetUDPRecvFrom(app->quic_srv->udp_sock, ubuf, 4096, &peer);
        if (rlen > 0 && peer) QuicHandleDatagram(app->quic_srv, ubuf, rlen, peer);
        if (peer) NetUDPAddrDel(peer);
        Free(ubuf);
      }
    }
  }
  Yield;
  return n;
}

U0 AppServe(CDolApp *app) {
  while (app->running) {
    AppPoll(app, 10);
  }
}

U0 AppStop(CDolApp *app) {
  if (!app) return;
  app->running = FALSE;
  Sleep(50);
  if (app->mux) NetMuxFree(app->mux);
  if (app->http_sock >= 0) NetClose(app->http_sock);
  if (app->https_sock >= 0) NetClose(app->https_sock);
  if (app->quic_srv) {
    Free(app->quic_srv->tls_ctx);
    QuicServerFree(app->quic_srv);
  }
  TlsCtxFree(&app->tls_ctx);
  Free(app);
}

#endif
