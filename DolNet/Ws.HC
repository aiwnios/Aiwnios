// DolNet/Ws.HC -- Pure-HolyC RFC 6455 WebSockets & Server-Sent Events (SSE)
// Works transparently over both plain TCP (ws://) and TLS 1.3 (wss://) via CDolIo.

#ifndef DOLNET_WS_HC
#define DOLNET_WS_HC

#include "/DolNet/Tls13.HC"

#define WS_OP_CONT   0x0
#define WS_OP_TEXT   0x1
#define WS_OP_BIN    0x2
#define WS_OP_CLOSE  0x8
#define WS_OP_PING   0x9
#define WS_OP_PONG   0xA

// Unified byte-stream transport shared by HTTP/1.1, WebSocket, and SSE
class CDolIo {
  I64 sock;
  CTlsConn *tls;
  Bool closed;
  // Optional read-ahead buffer (leftover bytes after HTTP headers)
  U8 *peek_buf;
  I64 peek_pos;
  I64 peek_len;
  // Reusable header read scratch buffer (avoids 32KB MAlloc/Free per keep-alive req)
  U8 *hdr_buf;
};

// Wait for socket readability/writability while yielding cooperatively to sibling tasks
Bool DolIoWaitEvent(I64 sock, I64 ev_mask, I64 timeout_ms=15000) {
  I64 fds[1], evs[1], revs[1], rc;
  F64 deadline = tS + timeout_ms / 1000.0;
  fds[0] = sock;
  evs[0] = ev_mask;
  while (tS < deadline) {
    revs[0] = 0;
    rc = NetPoll(fds, evs, revs, 1, 0);
    if (rc > 0) return TRUE;
    if (rc < 0) return FALSE;
    Yield;
    revs[0] = 0;
    rc = NetPoll(fds, evs, revs, 1, 1);
    if (rc > 0) return TRUE;
    if (rc < 0) return FALSE;
    Yield;
  }
  return FALSE;
}

I64 DolIoRead(CDolIo *io, U8 *buf, I64 len) {
  I64 take, r;
  if (!io || io->closed || len <= 0) return -1;
  if (io->peek_buf && io->peek_pos < io->peek_len) {
    take = io->peek_len - io->peek_pos;
    if (take > len) take = len;
    MemCpy(buf, io->peek_buf + io->peek_pos, take);
    io->peek_pos += take;
    return take;
  }
  if (io->tls) {
    if (io->tls->app_pos >= io->tls->app_len) {
      if (!DolIoWaitEvent(io->sock, NET_POLLIN, 15000)) return -1;
    }
    return TlsRead(io->tls, buf, len);
  }
  while (TRUE) {
    r = NetRead(io->sock, buf, len);
    if (r >= 0) return r;
    if (r == NET_EAGAIN) {
      if (!DolIoWaitEvent(io->sock, NET_POLLIN, 15000)) return -1;
    } else {
      return -1;
    }
  }
}

I64 DolIoReadExact(CDolIo *io, U8 *buf, I64 n) {
  I64 got = 0, r;
  while (got < n) {
    r = DolIoRead(io, buf + got, n - got);
    if (r <= 0) return -1;
    got += r;
  }
  return got;
}

I64 DolIoWriteAll(CDolIo *io, U8 *buf, I64 len) {
  I64 sent = 0, w;
  if (!io || io->closed) return -1;
  if (len <= 0) return 0;
  if (io->tls) return TlsWrite(io->tls, buf, len);
  while (sent < len) {
    w = NetWrite(io->sock, buf + sent, len - sent);
    if (w > 0) {
      sent += w;
    } else if (w == NET_EAGAIN) {
      if (!DolIoWaitEvent(io->sock, NET_POLLOUT, 15000)) { io->closed = TRUE; return -1; }
    } else {
      io->closed = TRUE;
      return -1;
    }
  }
  return sent;
}

// Coalesced two-buffer write (headers + body in 1 syscall via NetSendVec on TCP)
I64 DolIoWritePair(CDolIo *io, U8 *a, I64 alen, U8 *b, I64 blen) {
  U8 *bufs[2], *comb;
  I64 lens[2], rc;
  if (!io || io->closed) return -1;
  if (blen <= 0 || !b) return DolIoWriteAll(io, a, alen);
  if (alen <= 0 || !a) return DolIoWriteAll(io, b, blen);
  if (!io->tls) {
    bufs[0] = a; lens[0] = alen;
    bufs[1] = b; lens[1] = blen;
    while (TRUE) {
      rc = NetSendVec(io->sock, bufs, lens, 2);
      if (rc == NET_EAGAIN) {
        if (!DolIoWaitEvent(io->sock, NET_POLLOUT, 15000)) { io->closed = TRUE; return -1; }
      } else {
        break;
      }
    }
    if (rc == alen + blen) return rc;
    if (rc < 0) { io->closed = TRUE; return -1; }
    if (rc < alen) {
      if (DolIoWriteAll(io, a + rc, alen - rc) < 0) return -1;
      if (DolIoWriteAll(io, b, blen) < 0) return -1;
    } else {
      if (DolIoWriteAll(io, b + (rc - alen), blen - (rc - alen)) < 0) return -1;
    }
    return alen + blen;
  }
  // Over TLS, combine small responses into 1 single encrypted TLS record
  if (alen + blen <= TLS_MAX_REC_PT) {
    comb = MAlloc(alen + blen);
    MemCpy(comb, a, alen);
    MemCpy(comb + alen, b, blen);
    rc = TlsWrite(io->tls, comb, alen + blen);
    Free(comb);
    return rc;
  }
  if (TlsWrite(io->tls, a, alen) < 0) return -1;
  return TlsWrite(io->tls, b, blen);
}

// ---- RFC 6455 WebSocket Handshake & Framing ----

U8 *g_ws_guid = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";

U0 WsComputeAccept(U8 *client_key, U8 *accept_out) {
  U8 cat[128], sha[20], *b64;
  I64 klen = StrLen(client_key);
  if (klen > 80) klen = 80;
  MemCpy(cat, client_key, klen);
  MemCpy(cat + klen, g_ws_guid, 36);
  Sha1(cat, klen + 36, sha);
  b64 = Base64Encode(sha, 20);
  StrCpy(accept_out, b64);
  Free(b64);
}

class CWsConn {
  CDolIo *io;
  Bool closed;
  Bool is_client;
};

I64 WsSendFrame(CWsConn *ws, I64 opcode, U8 *data, I64 len) {
  U8 hdr[10];
  I64 hlen = 0;
  if (!ws || ws->closed || len < 0) return -1;
  hdr[hlen++] = 0x80 | (opcode & 0x0F); // FIN=1
  if (len < 126) {
    hdr[hlen++] = len;
  } else if (len < 65536) {
    hdr[hlen++] = 126;
    Be16W(hdr + hlen, len); hlen += 2;
  } else {
    hdr[hlen++] = 127;
    Be64W(hdr + hlen, len); hlen += 8;
  }
  return DolIoWritePair(ws->io, hdr, hlen, data, len);
}

I64 WsSendText(CWsConn *ws, U8 *text, I64 len=-1) {
  if (len < 0) len = StrLen(text);
  return WsSendFrame(ws, WS_OP_TEXT, text, len);
}

I64 WsSendBin(CWsConn *ws, U8 *data, I64 len) {
  return WsSendFrame(ws, WS_OP_BIN, data, len);
}

I64 WsClientSendFrame(CWsConn *ws, I64 opcode, U8 *data, I64 len) {
  U8 hdr[14], mask[4], *masked;
  I64 hlen = 0, i, rc;
  if (!ws || ws->closed || len < 0) return -1;
  hdr[hlen++] = 0x80 | (opcode & 0x0F); // FIN=1
  if (len < 126) {
    hdr[hlen++] = 0x80 | len; // MASK=1 (required for RFC 6455 clients)
  } else if (len < 65536) {
    hdr[hlen++] = 0x80 | 126;
    Be16W(hdr + hlen, len); hlen += 2;
  } else {
    hdr[hlen++] = 0x80 | 127;
    Be64W(hdr + hlen, len); hlen += 8;
  }
  CSPRNG(mask, 4);
  MemCpy(hdr + hlen, mask, 4); hlen += 4;
  if (len <= 0) return DolIoWriteAll(ws->io, hdr, hlen);
  masked = MAlloc(len);
  for (i = 0; i < len; i++) masked[i] = data[i] ^ mask[i & 3];
  rc = DolIoWritePair(ws->io, hdr, hlen, masked, len);
  Free(masked);
  return rc;
}

U0 WsSendClose(CWsConn *ws, U16 code=1000) {
  U8 body[2];
  if (!ws || ws->closed) return;
  Be16W(body, code);
  if (ws->is_client) WsClientSendFrame(ws, WS_OP_CLOSE, body, 2);
  else WsSendFrame(ws, WS_OP_CLOSE, body, 2);
  ws->closed = TRUE;
}

// Read next application frame (TEXT or BIN); automatically replies PONG to PING.
// Allocates payload buffer (*data_out, NUL-terminated; caller frees) and returns length (>=0),
// or -1 on CLOSE / EOF / error.
I64 WsReadFrame(CWsConn *ws, I64 *opcode_out, U8 **data_out, I64 max_len=1048576) {
  U8 h[2], ext[8], mask[4], *buf;
  I64 op, plen, i;
  Bool masked;

  if (!ws || ws->closed || !ws->io || max_len < 0) return -1;
  while (TRUE) {
    if (DolIoReadExact(ws->io, h, 2) < 0) { ws->closed = TRUE; return -1; }
    // RFC 6455 Sec. 5.2: reject non-zero RSV bits and control frames > 125 bytes
    if (h[0] & 0x70) { WsSendClose(ws, 1002); return -1; }
    op = h[0] & 0x0F;
    // Reject reserved opcodes (3..7, 11..15)
    if ((op >= 3 && op <= 7) || op >= 11) { WsSendClose(ws, 1002); return -1; }
    masked = (h[1] & 0x80) != 0;
    plen = h[1] & 0x7F;
    if ((op & 0x08) && (plen > 125 || !(h[0] & 0x80))) { WsSendClose(ws, 1002); return -1; }
    if (plen == 126) {
      if (DolIoReadExact(ws->io, ext, 2) < 0) { ws->closed = TRUE; return -1; }
      plen = Be16R(ext);
    } else if (plen == 127) {
      if (DolIoReadExact(ws->io, ext, 8) < 0) { ws->closed = TRUE; return -1; }
      plen = Be64R(ext);
    }
    if (plen < 0 || plen > max_len) { WsSendClose(ws, 1009); return -1; }
    if (masked && DolIoReadExact(ws->io, mask, 4) < 0) { ws->closed = TRUE; return -1; }

    buf = MAlloc(plen + 1);
    if (plen > 0 && DolIoReadExact(ws->io, buf, plen) < 0) {
      Free(buf); ws->closed = TRUE; return -1;
    }
    if (masked) {
      for (i = 0; i < plen; i++) buf[i] ^= mask[i & 3];
    }
    buf[plen] = 0;

    if (op == WS_OP_PING) {
      if (ws->is_client) WsClientSendFrame(ws, WS_OP_PONG, buf, plen);
      else WsSendFrame(ws, WS_OP_PONG, buf, plen);
      Free(buf);
    } else if (op == WS_OP_PONG) {
      Free(buf);
    } else if (op == WS_OP_CLOSE) {
      Free(buf);
      WsSendClose(ws, 1000);
      return -1;
    } else {
      if (opcode_out) *opcode_out = op;
      if (data_out) *data_out = buf;
      else Free(buf);
      return plen;
    }
  }
}

// ---- Client-Side RFC 6455 WebSocket Handshake & Masked Framing (e.g. HolyIRC) ----

I64 WsClientSendText(CWsConn *ws, U8 *text, I64 len=-1) {
  if (len < 0) len = StrLen(text);
  return WsClientSendFrame(ws, WS_OP_TEXT, text, len);
}

Bool WsHasCrlf(U8 *s) {
  if (!s) return FALSE;
  while (*s) {
    if (*s == '\r' || *s == '\n') return TRUE;
    s++;
  }
  return FALSE;
}

// Perform client-side RFC 6455 HTTP/1.1 Upgrade on an already-connected CDolIo.
Bool WsClientHandshake(CWsConn *ws, CDolIo *io, U8 *host, U8 *path="/", U8 *subproto=NULL) {
  U8 rnd[16], *key_b64, exp_acc[64], *req, resp[1024], *acc_hdr, *line;
  I64 got = 0, r, i, hdr_end = -1, rcap, exp_len;
  Bool acc_ok = FALSE;
  if (!ws) return FALSE;
  ws->io = io;
  ws->closed = FALSE;
  ws->is_client = TRUE;
  if (!io || !host || !path || WsHasCrlf(host) || WsHasCrlf(path) || WsHasCrlf(subproto)) {
    ws->closed = TRUE;
    return FALSE;
  }
  CSPRNG(rnd, 16);
  key_b64 = Base64Encode(rnd, 16);
  WsComputeAccept(key_b64, exp_acc);
  rcap = StrLen(host) + StrLen(path) + 256;
  if (subproto) rcap += StrLen(subproto) + 32;
  req = MAlloc(rcap);
  if (subproto && subproto[0]) {
    StrPrint(req,
      "GET %s HTTP/1.1\r\nHost: %s\r\nUpgrade: websocket\r\n"
      "Connection: Upgrade\r\nSec-WebSocket-Key: %s\r\n"
      "Sec-WebSocket-Protocol: %s\r\nSec-WebSocket-Version: 13\r\n\r\n",
      path, host, key_b64, subproto);
  } else {
    StrPrint(req,
      "GET %s HTTP/1.1\r\nHost: %s\r\nUpgrade: websocket\r\n"
      "Connection: Upgrade\r\nSec-WebSocket-Key: %s\r\n"
      "Sec-WebSocket-Version: 13\r\n\r\n",
      path, host, key_b64);
  }
  Free(key_b64);
  r = DolIoWriteAll(io, req, StrLen(req));
  Free(req);
  if (r < 0) { ws->closed = TRUE; return FALSE; }
  while (hdr_end < 0 && got < 1020) {
    r = DolIoRead(io, resp + got, 1020 - got);
    if (r <= 0) { ws->closed = TRUE; return FALSE; }
    got += r;
    resp[got] = 0;
    for (i = 0; i + 3 < got; i++) {
      if (resp[i] == '\r' && resp[i + 1] == '\n' &&
          resp[i + 2] == '\r' && resp[i + 3] == '\n') {
        hdr_end = i + 4;
        break;
      }
    }
  }
  if (hdr_end < 0 || StrNCmp(resp, "HTTP/1.1 101 ", 13)) {
    ws->closed = TRUE;
    return FALSE;
  }
  // Match Sec-WebSocket-Accept strictly at the start of a header line with exact value
  exp_len = StrLen(exp_acc);
  line = resp;
  while (line < resp + hdr_end) {
    while (line < resp + hdr_end && !(*line == '\r' && line[1] == '\n')) line++;
    if (line + 2 >= resp + hdr_end) break;
    line += 2;
    if (!StrNICmp(line, "Sec-WebSocket-Accept:", 21)) {
      acc_hdr = line + 21;
      while (*acc_hdr == ' ' || *acc_hdr == '\t') acc_hdr++;
      if (!StrNCmp(acc_hdr, exp_acc, exp_len)) {
        acc_hdr += exp_len;
        while (*acc_hdr == ' ' || *acc_hdr == '\t') acc_hdr++;
        if (acc_hdr[0] == '\r' && acc_hdr[1] == '\n') acc_ok = TRUE;
      }
      break;
    }
  }
  if (!acc_ok) { ws->closed = TRUE; return FALSE; }
  if (got > hdr_end) {
    io->peek_len = got - hdr_end;
    io->peek_pos = 0;
    io->peek_buf = MAlloc(io->peek_len);
    MemCpy(io->peek_buf, resp + hdr_end, io->peek_len);
  }
  return TRUE;
}

// ---- Server-Sent Events (SSE) Helpers ----

I64 SseStart(CDolIo *io, U8 *extra_hdrs="") {
  U8 *hdr, *eh = "";
  I64 rc, cap = 256;
  if (extra_hdrs) { eh = extra_hdrs; cap += StrLen(eh); }
  hdr = MAlloc(cap);
  StrPrint(hdr,
    "HTTP/1.1 200 OK\r\n"
    "Content-Type: text/event-stream; charset=utf-8\r\n"
    "Cache-Control: no-cache\r\n"
    "Connection: keep-alive\r\n"
    "X-Accel-Buffering: no\r\n%s\r\n", eh);
  rc = DolIoWriteAll(io, hdr, StrLen(hdr));
  Free(hdr);
  return rc;
}

I64 SseSendEvent(CDolIo *io, U8 *event_name, U8 *data, U8 *id=NULL) {
  U8 *buf, *dp = "";
  I64 p = 0, rc, cap = 64;
  if (WsHasCrlf(id) || WsHasCrlf(event_name) || WsHasCrlf(data)) return -1;
  if (id) cap += StrLen(id) + 8;
  if (event_name) cap += StrLen(event_name) + 12;
  if (data) { dp = data; cap += StrLen(dp) + 12; }
  buf = MAlloc(cap);
  if (id && id[0]) {
    StrPrint(buf + p, "id: %s\n", id);
    p += StrLen(buf + p);
  }
  if (event_name && event_name[0]) {
    StrPrint(buf + p, "event: %s\n", event_name);
    p += StrLen(buf + p);
  }
  StrPrint(buf + p, "data: %s\n\n", dp);
  p += StrLen(buf + p);
  rc = DolIoWriteAll(io, buf, p);
  Free(buf);
  return rc;
}

#endif
