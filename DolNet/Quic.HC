// DolNet/Quic.HC -- Pure-HolyC RFC 9000/9001 QUIC v1 + RFC 9114 HTTP/3 + RFC 9204 QPACK
// Reuses DolNet/Tls13.HC's CTlsHs handshake engine (X25519 + Ed25519 + AES-128-GCM/ChaCha20).
// Supports coalesced UDP datagrams, Initial/Handshake/1-RTT packet & header protection,
// QPACK static table + RFC 7541 canonical Huffman decoding, and full HTTP/3 request/response.

#ifndef DOLNET_QUIC_HC
#define DOLNET_QUIC_HC

#include "/DolNet/Tls13.HC"

#define QUIC_V1             0x00000001
#define QUIC_PKT_INITIAL    0
#define QUIC_PKT_0RTT       1
#define QUIC_PKT_HANDSHAKE  2
#define QUIC_PKT_RETRY      3

#define QUIC_MAX_CONNS      32
#define QUIC_MAX_STREAMS    16
#define QUIC_CRYPTO_CAP     8192
#define QUIC_STREAM_CAP     65536
#define QUIC_MTU_PAYLOAD    1100

// RFC 9001 Sec. 5.2 QUIC v1 Initial Salt
U8 g_quic_v1_salt[20] = {
  0x38,0x76,0x2C,0xF7,0xF5,0x59,0x34,0xB3,0x4D,0x17,
  0x9A,0xE6,0xA4,0xC8,0x0C,0xAD,0xCC,0xBB,0x7F,0x0A
};

// RFC 7541 Appendix B Canonical Huffman bit lengths (Kraft sum == 2^30 - 1)
U8 g_qpack_huff_len[256] = {
  13,23,28,28,28,28,28,28,28,24,30,28,28,30,28,28,
  28,28,28,28,28,28,30,28,28,28,28,28,28,28,28,28,
   6,10,10,12,13, 6, 8,11,10,10, 8,11, 8, 6, 6, 6,
   5, 5, 5, 6, 6, 6, 6, 6, 6, 6, 7, 8,15, 6,12,10,
  13, 6, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7,
   7, 7, 7, 7, 7, 7, 7, 7, 8, 7, 8,13,19,13,14, 6,
  15, 5, 6, 5, 6, 5, 6, 6, 6, 5, 7, 7, 6, 6, 6, 5,
   6, 7, 6, 5, 5, 6, 7, 7, 7, 7, 7,15,11,14,13,28,
  20,22,20,20,22,22,22,23,22,23,23,23,23,23,24,23,
  24,24,22,23,24,23,23,23,23,21,22,23,22,23,23,24,
  22,21,20,22,22,23,23,21,23,22,22,24,21,22,23,23,
  21,21,22,21,23,22,23,23,20,22,22,22,23,22,22,23,
  26,26,20,19,22,23,22,25,26,26,26,27,27,26,24,25,
  19,21,26,27,27,26,27,24,21,21,26,26,28,27,27,27,
  20,24,20,21,22,21,21,23,22,22,25,25,24,24,26,23,
  26,27,26,26,27,27,27,27,27,28,27,27,27,27,27,26
};

I16 g_huff_l[1024];
I16 g_huff_r[1024];
I16 g_huff_sym[1024];
I64 g_huff_nodes = 0;
Bool g_qpack_huff_ready = FALSE;

U0 QpackHuffInit() {
  I64 bits, s, b, node, nxt;
  U64 code = 0;
  if (g_qpack_huff_ready) return;
  for (s = 0; s < 1024; s++) {
    g_huff_l[s] = -1;
    g_huff_r[s] = -1;
    g_huff_sym[s] = -1;
  }
  g_huff_nodes = 1;
  for (bits = 5; bits <= 30; bits++) {
    for (s = 0; s < 256; s++) {
      if (g_qpack_huff_len[s] == bits) {
        node = 0;
        for (b = bits - 1; b >= 0; b--) {
          if ((code >> b) & 1) {
            nxt = g_huff_r[node];
            if (nxt < 0) { nxt = g_huff_nodes++; g_huff_r[node] = nxt; }
          } else {
            nxt = g_huff_l[node];
            if (nxt < 0) { nxt = g_huff_nodes++; g_huff_l[node] = nxt; }
          }
          node = nxt;
        }
        g_huff_sym[node] = s;
        code++;
      }
    }
    code <<= 1;
  }
  g_qpack_huff_ready = TRUE;
}

I64 QpackHuffDecode(U8 *in, I64 ilen, U8 *out, I64 cap) {
  I64 i, b, node = 0, olen = 0;
  U8 ch;
  if (!out || cap <= 0 || ilen < 0) return -1;
  if (ilen > 0 && !in) return -1;
  if (!g_qpack_huff_ready) QpackHuffInit;
  for (i = 0; i < ilen; i++) {
    ch = in[i];
    for (b = 7; b >= 0; b--) {
      if ((ch >> b) & 1) node = g_huff_r[node];
      else node = g_huff_l[node];
      if (node < 0) return -1;
      if (g_huff_sym[node] >= 0) {
        if (olen < cap - 1) out[olen++] = g_huff_sym[node];
        node = 0;
      }
    }
  }
  out[olen] = 0;
  return olen;
}

// ---- QUIC Variable-Length Integer Codec (RFC 9000 Sec. 16) ----

I64 QuicVarDec(U8 *p, I64 rem, U64 *val_out) {
  U64 v;
  I64 prefix, len, i;
  if (rem <= 0) return -1;
  prefix = (p[0] >> 6) & 3;
  len = 1 << prefix;
  if (rem < len) return -1;
  v = p[0] & 0x3F;
  for (i = 1; i < len; i++) v = (v << 8) | p[i];
  *val_out = v;
  return len;
}

I64 QuicVarEnc(U8 *out, U64 v) {
  if (v < 64) {
    out[0] = v & 0x3F;
    return 1;
  }
  if (v < 16384) {
    out[0] = 0x40 | ((v >> 8) & 0x3F);
    out[1] = v & 0xFF;
    return 2;
  }
  if (v < 1073741824) {
    out[0] = 0x80 | ((v >> 24) & 0x3F);
    out[1] = (v >> 16) & 0xFF;
    out[2] = (v >> 8) & 0xFF;
    out[3] = v & 0xFF;
    return 4;
  }
  out[0] = 0xC0 | ((v >> 56) & 0x3F);
  out[1] = (v >> 48) & 0xFF;
  out[2] = (v >> 40) & 0xFF;
  out[3] = (v >> 32) & 0xFF;
  out[4] = (v >> 24) & 0xFF;
  out[5] = (v >> 16) & 0xFF;
  out[6] = (v >> 8) & 0xFF;
  out[7] = v & 0xFF;
  return 8;
}

// ---- QUIC Packet & Header Protection (RFC 9001 Sec. 5) ----

class CQuicKeys {
  Bool active;
  U16 cipher;
  U8 key[32];
  U8 iv[12];
  U8 hp[32];
  CAes128 hp_aes;
  U64 next_pn;
  I64 largest_rx_pn; // -1 if none received yet
};

U0 QuicDeriveKeys(CQuicKeys *k, U16 cipher, U8 *secret32) {
  I64 klen = 16;
  if (cipher == TLS_CS_CHACHA20) klen = 32;
  MemSet(k, 0, sizeof(CQuicKeys));
  k->active = TRUE;
  k->cipher = cipher;
  k->largest_rx_pn = -1;
  HkdfExpandLabel(secret32, "quic key", NULL, 0, k->key, klen);
  HkdfExpandLabel(secret32, "quic iv",  NULL, 0, k->iv,  12);
  HkdfExpandLabel(secret32, "quic hp",  NULL, 0, k->hp,  klen);
  if (cipher == TLS_CS_AES_128_GCM)
    Aes128Init(&k->hp_aes, k->hp);
}

U0 QuicHpMask(CQuicKeys *k, U8 *sample16, U8 *mask5) {
  U8 blk[64];
  U32 ctr;
  if (k->cipher == TLS_CS_AES_128_GCM) {
    Aes128EncryptBlock(&k->hp_aes, sample16, blk);
  } else {
    ctr = Le32R(sample16);
    ChaCha20Block(k->hp, ctr, sample16 + 4, blk);
  }
  MemCpy(mask5, blk, 5);
}

// RFC 9000 Appendix A.3 Packet Number Decoding
U64 QuicDecodePn(I64 largest_pn, U64 trunc_pn, I64 pn_nbits) {
  U64 expected, win, hwin, mask, cand;
  if (largest_pn < 0 || pn_nbits <= 0 || pn_nbits > 32) return trunc_pn;
  expected = largest_pn + 1;
  win = 1 << pn_nbits;
  hwin = win >> 1;
  mask = win - 1;
  cand = (expected & (~mask)) | trunc_pn;
  if (cand + hwin <= expected && cand < (1 << 62) - win)
    return cand + win;
  if (cand > expected + hwin && cand >= win)
    return cand - win;
  return cand;
}

// Remove header protection & AEAD-decrypt one QUIC packet.
// hdr_pkt points to start of packet (modified in-place for header unprotection).
// Returns decrypted payload length (>=0), sets *pn_out and *pt_out; or <0 on failure.
I64 QuicDecryptPacket(CQuicKeys *k, U8 *pkt, I64 pkt_len, I64 pn_off,
                      Bool is_long, U64 *pn_out, U8 *pt_out) {
  U8 mask[5], nonce[12];
  I64 pn_len, i, hdr_len, ct_len;
  U64 trunc_pn = 0, full_pn;
  Bool ok;

  if (!k->active || pn_off + 4 + 16 > pkt_len) return -1;
  QuicHpMask(k, pkt + pn_off + 4, mask);
  if (is_long) pkt[0] ^= (mask[0] & 0x0F);
  else pkt[0] ^= (mask[0] & 0x1F);
  pn_len = (pkt[0] & 0x03) + 1;
  if (pn_off + pn_len + 16 > pkt_len) return -2;

  for (i = 0; i < pn_len; i++) {
    pkt[pn_off + i] ^= mask[1 + i];
    trunc_pn = (trunc_pn << 8) | pkt[pn_off + i];
  }
  full_pn = QuicDecodePn(k->largest_rx_pn, trunc_pn, pn_len * 8);
  hdr_len = pn_off + pn_len;
  ct_len = pkt_len - hdr_len - 16;

  TlsMakeNonce(k->iv, full_pn, nonce);
  if (k->cipher == TLS_CS_AES_128_GCM)
    ok = Aes128GcmDecrypt(k->key, nonce, pkt, hdr_len,
                          pkt + hdr_len, ct_len, pkt + hdr_len + ct_len, pt_out);
  else
    ok = ChaCha20Poly1305Decrypt(k->key, nonce, pkt, hdr_len,
                                 pkt + hdr_len, ct_len, pkt + hdr_len + ct_len, pt_out);
  if (!ok) return -3;
  if (full_pn > k->largest_rx_pn || k->largest_rx_pn < 0)
    k->largest_rx_pn = full_pn;
  *pn_out = full_pn;
  return ct_len;
}

// Build, AEAD-encrypt, and header-protect a Long Header packet (Initial or Handshake).
// Uses 2-byte packet numbers (pn_len = 2, encoded as 0x01 in low 2 bits).
I64 QuicBuildLongPacket(CQuicKeys *k, I64 pkt_type,
                        U8 *dcid, I64 dcid_len, U8 *scid, I64 scid_len,
                        U8 *frames, I64 flen, U8 *out) {
  I64 p = 0, pn_off, hdr_len, pay_len;
  U64 pn = k->next_pn++;
  U8 nonce[12], tag[16], mask[5];

  // First byte: 1 (long) | 1 (fixed) | pkt_type(2) | 00 (reserved) | 01 (2-byte PN)
  out[p++] = 0xC0 | ((pkt_type & 3) << 4) | 0x01;
  Be32W(out + p, QUIC_V1); p += 4;
  out[p++] = dcid_len;
  if (dcid_len > 0) { MemCpy(out + p, dcid, dcid_len); p += dcid_len; }
  out[p++] = scid_len;
  if (scid_len > 0) { MemCpy(out + p, scid, scid_len); p += scid_len; }
  if (pkt_type == QUIC_PKT_INITIAL) {
    out[p++] = 0x00; // zero-length token
  }
  // Ensure at least 4 bytes of ciphertext+tag after PN so HP sample fits
  // (2B PN + flen + 16B tag => flen>=2 guarantees >=18B after PN)
  pay_len = 2 + flen + 16;
  p += QuicVarEnc(out + p, pay_len);
  pn_off = p;
  Be16W(out + p, pn & 0xFFFF); p += 2;
  hdr_len = p;

  TlsMakeNonce(k->iv, pn, nonce);
  if (k->cipher == TLS_CS_AES_128_GCM)
    Aes128GcmEncrypt(k->key, nonce, out, hdr_len, frames, flen, out + hdr_len, tag);
  else
    ChaCha20Poly1305Encrypt(k->key, nonce, out, hdr_len, frames, flen, out + hdr_len, tag);
  MemCpy(out + hdr_len + flen, tag, 16);

  // Apply header protection (sample starts at pn_off + 4)
  QuicHpMask(k, out + pn_off + 4, mask);
  out[0] ^= (mask[0] & 0x0F);
  out[pn_off]     ^= mask[1];
  out[pn_off + 1] ^= mask[2];
  return hdr_len + flen + 16;
}

// Build, AEAD-encrypt, and header-protect a 1-RTT Short Header packet.
I64 QuicBuildShortPacket(CQuicKeys *k, U8 *dcid, I64 dcid_len,
                         U8 *frames, I64 flen, U8 *out) {
  I64 p = 0, pn_off, hdr_len;
  U64 pn = k->next_pn++;
  U8 nonce[12], tag[16], mask[5], padded[2048];

  // Ensure flen >= 2 so pn_off + 4 + 16 <= total length (2B PN + 2B pt + 16B tag)
  if (flen < 2) {
    MemSet(padded, 0, 2);
    if (flen > 0) MemCpy(padded, frames, flen);
    frames = padded;
    flen = 2;
  }

  // First byte: 0 (short) | 1 (fixed) | 0 (spin) | 00 (rsv) | 0 (key phase) | 01 (2B PN)
  out[p++] = 0x41;
  if (dcid_len > 0) { MemCpy(out + p, dcid, dcid_len); p += dcid_len; }
  pn_off = p;
  Be16W(out + p, pn & 0xFFFF); p += 2;
  hdr_len = p;

  TlsMakeNonce(k->iv, pn, nonce);
  if (k->cipher == TLS_CS_AES_128_GCM)
    Aes128GcmEncrypt(k->key, nonce, out, hdr_len, frames, flen, out + hdr_len, tag);
  else
    ChaCha20Poly1305Encrypt(k->key, nonce, out, hdr_len, frames, flen, out + hdr_len, tag);
  MemCpy(out + hdr_len + flen, tag, 16);

  QuicHpMask(k, out + pn_off + 4, mask);
  out[0] ^= (mask[0] & 0x1F);
  out[pn_off]     ^= mask[1];
  out[pn_off + 1] ^= mask[2];
  return hdr_len + flen + 16;
}

// ---- QUIC Transport Parameters Builder (RFC 9000 Sec. 18.2) ----

I64 QuicTpAddVar(U8 *out, I64 pos, U64 id, U64 val) {
  U8 tmp[8];
  I64 vlen = QuicVarEnc(tmp, val);
  pos += QuicVarEnc(out + pos, id);
  pos += QuicVarEnc(out + pos, vlen);
  MemCpy(out + pos, tmp, vlen);
  return pos + vlen;
}

I64 QuicTpAddBytes(U8 *out, I64 pos, U64 id, U8 *b, I64 blen) {
  pos += QuicVarEnc(out + pos, id);
  pos += QuicVarEnc(out + pos, blen);
  if (blen > 0) MemCpy(out + pos, b, blen);
  return pos + blen;
}

I64 QuicBuildServerTp(U8 *orig_dcid, I64 orig_len, U8 *scid, I64 scid_len, U8 *out) {
  I64 p = 0;
  p = QuicTpAddBytes(out, p, 0x00, orig_dcid, orig_len); // original_destination_connection_id
  p = QuicTpAddVar(out, p, 0x01, 30000);                 // max_idle_timeout (30s)
  p = QuicTpAddVar(out, p, 0x03, 1472);                  // max_udp_payload_size
  p = QuicTpAddVar(out, p, 0x04, 1048576);               // initial_max_data (1 MiB)
  p = QuicTpAddVar(out, p, 0x05, 262144);                // initial_max_stream_data_bidi_local
  p = QuicTpAddVar(out, p, 0x06, 262144);                // initial_max_stream_data_bidi_remote
  p = QuicTpAddVar(out, p, 0x07, 65536);                 // initial_max_stream_data_uni
  p = QuicTpAddVar(out, p, 0x08, 64);                    // initial_max_streams_bidi
  p = QuicTpAddVar(out, p, 0x09, 16);                    // initial_max_streams_uni
  p = QuicTpAddVar(out, p, 0x0E, 4);                     // active_connection_id_limit
  p = QuicTpAddBytes(out, p, 0x0F, scid, scid_len);      // initial_source_connection_id
  return p;
}

// ---- HTTP/3 (RFC 9114) + QPACK (RFC 9204) Codec ----

class CH3Req {
  U8 method[16];
  U8 path[1024];
  U8 authority[256];
  U8 content_type[128];
  U8 cookie[1024];
  U8 user_agent[256];
  U8 accept[256];
  U8 range[128];
  U8 if_none_match[128];
  U8 *body;
  I64 body_len;
};

class CH3Res {
  I64 status;
  U8 content_type[128];
  U8 extra_hdrs[1024]; // "Name: Value\r\n" pairs (lowercase names preferred)
  U8 *body;
  I64 body_len;
  Bool own_body;
};

// RFC 7541 / 9204 N-bit prefix integer decoding
I64 QpackPrefIntDec(U8 *p, I64 rem, I64 nbits, U64 *val_out) {
  U64 mask, v, add, lim = 0xFFFFFFFFFFFFFFFF;
  I64 idx = 1, m = 0;
  if (!p || !val_out || rem <= 0 || nbits <= 0 || nbits > 8) return -1;
  mask = (1 << nbits) - 1;
  v = p[0] & mask;
  if (v < mask) { *val_out = v; return 1; }
  while (idx < rem) {
    if (m > 56) return -1;
    add = p[idx] & 0x7F;
    if (add > (lim >> m)) return -1;
    add <<= m;
    if (v > lim - add) return -1;
    v += add;
    if ((p[idx] & 0x80) == 0) { *val_out = v; return idx + 1; }
    m += 7;
    idx++;
  }
  return -1;
}

I64 QpackPrefIntEnc(U8 *out, U8 prefix_bits, I64 nbits, U64 v) {
  U64 mask = (1 << nbits) - 1;
  I64 p = 0;
  if (v < mask) {
    out[0] = prefix_bits | v;
    return 1;
  }
  out[p++] = prefix_bits | mask;
  v -= mask;
  while (v >= 128) {
    out[p++] = 0x80 | (v & 0x7F);
    v >>= 7;
  }
  out[p++] = v;
  return p;
}

I64 QpackStrDec(U8 *p, I64 rem, I64 nbits, U8 *out, I64 cap) {
  Bool huff;
  U64 slen;
  I64 n, cp;
  if (!p || !out || rem <= 0 || cap <= 0) return -1;
  huff = (p[0] & (1 << nbits)) != 0;
  n = QpackPrefIntDec(p, rem, nbits, &slen);
  if (n < 0 || slen > (rem - n)) return -1;
  if (huff) {
    if (QpackHuffDecode(p + n, slen, out, cap) < 0) return -1;
  } else {
    cp = slen;
    if (cp > cap - 1) cp = cap - 1;
    if (cp > 0) MemCpy(out, p + n, cp);
    out[cp] = 0;
  }
  return n + slen;
}

U0 QpackStaticLookup(I64 idx, U8 *name, U8 *val) {
  name[0] = 0; val[0] = 0;
  switch (idx) {
    case 0:  StrCpy(name, ":authority"); break;
    case 1:  StrCpy(name, ":path"); StrCpy(val, "/"); break;
    case 5:  StrCpy(name, "cookie"); break;
    case 15: StrCpy(name, ":method"); StrCpy(val, "CONNECT"); break;
    case 16: StrCpy(name, ":method"); StrCpy(val, "DELETE"); break;
    case 17: StrCpy(name, ":method"); StrCpy(val, "GET"); break;
    case 18: StrCpy(name, ":method"); StrCpy(val, "HEAD"); break;
    case 19: StrCpy(name, ":method"); StrCpy(val, "OPTIONS"); break;
    case 20: StrCpy(name, ":method"); StrCpy(val, "POST"); break;
    case 21: StrCpy(name, ":method"); StrCpy(val, "PUT"); break;
    case 22: StrCpy(name, ":scheme"); StrCpy(val, "http"); break;
    case 23: StrCpy(name, ":scheme"); StrCpy(val, "https"); break;
    case 29: StrCpy(name, "accept"); StrCpy(val, "*/*"); break;
    case 30: StrCpy(name, "accept"); StrCpy(val, "application/dns-message"); break;
    case 44: StrCpy(name, "content-type"); StrCpy(val, "application/dns-message"); break;
    case 46: StrCpy(name, "content-type"); StrCpy(val, "application/json"); break;
    case 47: StrCpy(name, "content-type"); StrCpy(val, "application/x-www-form-urlencoded"); break;
    case 53: StrCpy(name, "content-type"); StrCpy(val, "text/plain"); break;
    case 55: StrCpy(name, "range"); StrCpy(val, "bytes=0-"); break;
    case 86: StrCpy(name, "if-none-match"); break;
    case 95: StrCpy(name, "user-agent"); break;
  }
}

U0 QpackApplyField(CH3Req *req, U8 *name, U8 *val) {
  I64 vlen;
  if (!StrICmp(name, ":method")) {
    vlen = StrLen(val); if (vlen > 15) vlen = 15;
    MemCpy(req->method, val, vlen); req->method[vlen] = 0;
  } else if (!StrICmp(name, ":path")) {
    vlen = StrLen(val); if (vlen > 1023) vlen = 1023;
    MemCpy(req->path, val, vlen); req->path[vlen] = 0;
  } else if (!StrICmp(name, ":authority")) {
    vlen = StrLen(val); if (vlen > 255) vlen = 255;
    MemCpy(req->authority, val, vlen); req->authority[vlen] = 0;
  } else if (!StrICmp(name, "content-type")) {
    vlen = StrLen(val); if (vlen > 127) vlen = 127;
    MemCpy(req->content_type, val, vlen); req->content_type[vlen] = 0;
  } else if (!StrICmp(name, "cookie")) {
    vlen = StrLen(val); if (vlen > 1023) vlen = 1023;
    MemCpy(req->cookie, val, vlen); req->cookie[vlen] = 0;
  } else if (!StrICmp(name, "user-agent")) {
    vlen = StrLen(val); if (vlen > 255) vlen = 255;
    MemCpy(req->user_agent, val, vlen); req->user_agent[vlen] = 0;
  } else if (!StrICmp(name, "accept")) {
    vlen = StrLen(val); if (vlen > 255) vlen = 255;
    MemCpy(req->accept, val, vlen); req->accept[vlen] = 0;
  } else if (!StrICmp(name, "range")) {
    vlen = StrLen(val); if (vlen > 127) vlen = 127;
    MemCpy(req->range, val, vlen); req->range[vlen] = 0;
  } else if (!StrICmp(name, "if-none-match")) {
    vlen = StrLen(val); if (vlen > 127) vlen = 127;
    MemCpy(req->if_none_match, val, vlen); req->if_none_match[vlen] = 0;
  }
}

Bool QpackDecodeBlock(U8 *blk, I64 blen, CH3Req *req) {
  I64 p = 0, n;
  U64 ric, base, idx;
  U8 b, name[128], val[1024];

  // QPACK Header Block Prefix: Required Insert Count (8-bit), Delta Base (7-bit)
  n = QpackPrefIntDec(blk + p, blen - p, 8, &ric); if (n < 0) return FALSE; p += n;
  n = QpackPrefIntDec(blk + p, blen - p, 7, &base); if (n < 0) return FALSE; p += n;

  while (p < blen) {
    b = blk[p];
    if (b & 0x80) {
      // Indexed Field Line: 1 T index(6)
      n = QpackPrefIntDec(blk + p, blen - p, 6, &idx); if (n < 0) return FALSE; p += n;
      if (b & 0x40) {
        QpackStaticLookup(idx, name, val);
        if (name[0]) QpackApplyField(req, name, val);
      }
    } else if (b & 0x40) {
      // Literal With Name Reference: 0 1 N T idx(4), H vlen(7) val
      n = QpackPrefIntDec(blk + p, blen - p, 4, &idx); if (n < 0) return FALSE; p += n;
      n = QpackStrDec(blk + p, blen - p, 7, val, 1024); if (n < 0) return FALSE; p += n;
      if (b & 0x10) {
        QpackStaticLookup(idx, name, name + 64); // only need name
        if (name[0]) QpackApplyField(req, name, val);
      }
    } else if (b & 0x20) {
      // Literal With Literal Name: 0 0 1 N H nlen(3) name, H vlen(7) val
      n = QpackStrDec(blk + p, blen - p, 3, name, 128); if (n < 0) return FALSE; p += n;
      n = QpackStrDec(blk + p, blen - p, 7, val, 1024); if (n < 0) return FALSE; p += n;
      if (name[0]) QpackApplyField(req, name, val);
    } else {
      // Post-base indexed / literal (unused since QPACK dynamic table capacity = 0)
      return FALSE;
    }
  }
  return TRUE;
}

I64 QpackWriteLiteralCap(U8 *out, I64 cap, U8 *name, U8 *val) {
  I64 p = 0, nlen = StrLen(name), vlen = StrLen(val), i;
  U8 ch;
  // Worst-case prefix int size is 4B each -> require 8 + nlen + vlen <= cap
  if (8 + nlen + vlen > cap) return -1;
  // 0 0 1 N(0) H(0) nlen(3) + lowercase name + H(0) vlen(7) + val
  p += QpackPrefIntEnc(out + p, 0x20, 3, nlen);
  for (i = 0; i < nlen; i++) {
    ch = name[i];
    if (ch >= 'A' && ch <= 'Z') ch = ch - 'A' + 'a';
    out[p++] = ch;
  }
  p += QpackPrefIntEnc(out + p, 0x00, 7, vlen);
  if (vlen > 0) { MemCpy(out + p, val, vlen); p += vlen; }
  return p;
}

I64 H3EncodeResponse(CH3Res *res, U8 *out, I64 cap) {
  U8 hdr_blk[2048], sbuf[16], lbuf[32], line_n[128], line_v[512];
  I64 hp = 0, p = 0, i, j, w;
  U8 *eh;
  if (!res || !out || cap <= 0) return -1;

  // QPACK prefix: RIC=0, DeltaBase=0
  hdr_blk[hp++] = 0x00;
  hdr_blk[hp++] = 0x00;

  // :status
  if (res->status == 200) hdr_blk[hp++] = 0xC0 | 25;
  else if (res->status == 204) hdr_blk[hp++] = 0xC0 | 26;
  else if (res->status == 404) hdr_blk[hp++] = 0xC0 | 27;
  else {
    StrPrint(sbuf, "%d", res->status);
    w = QpackWriteLiteralCap(hdr_blk + hp, 2048 - hp, ":status", sbuf);
    if (w < 0) return -1;
    hp += w;
  }
  if (res->content_type[0]) {
    w = QpackWriteLiteralCap(hdr_blk + hp, 2048 - hp, "content-type", res->content_type);
    if (w < 0) return -1;
    hp += w;
  }
  StrPrint(lbuf, "%d", res->body_len);
  w = QpackWriteLiteralCap(hdr_blk + hp, 2048 - hp, "content-length", lbuf);
  if (w < 0) return -1;
  hp += w;
  w = QpackWriteLiteralCap(hdr_blk + hp, 2048 - hp, "server", "DolNet/2.0 (HolyC HTTP/3)");
  if (w < 0) return -1;
  hp += w;

  // Optional extra_hdrs ("Name: Value\r\n" pairs), strictly bounds-checked against hdr_blk[2048]
  eh = res->extra_hdrs;
  while (*eh && hp < 2040) {
    i = 0;
    while (*eh && *eh != ':' && *eh != '\r' && *eh != '\n' && i < 126)
      line_n[i++] = *eh++;
    line_n[i] = 0;
    if (*eh == ':') eh++;
    while (*eh == ' ' || *eh == '\t') eh++;
    j = 0;
    while (*eh && *eh != '\r' && *eh != '\n' && j < 510)
      line_v[j++] = *eh++;
    line_v[j] = 0;
    while (*eh == '\r' || *eh == '\n') eh++;
    if (line_n[0]) {
      w = QpackWriteLiteralCap(hdr_blk + hp, 2048 - hp, line_n, line_v);
      if (w < 0) break;
      hp += w;
    }
  }

  // HTTP/3 HEADERS frame (type 0x01)
  if (p + 16 + hp + 16 + res->body_len > cap) return -1;
  p += QuicVarEnc(out + p, 0x01);
  p += QuicVarEnc(out + p, hp);
  MemCpy(out + p, hdr_blk, hp); p += hp;

  // HTTP/3 DATA frame (type 0x00)
  if (res->body && res->body_len > 0) {
    p += QuicVarEnc(out + p, 0x00);
    p += QuicVarEnc(out + p, res->body_len);
    MemCpy(out + p, res->body, res->body_len);
    p += res->body_len;
  }
  return p;
}

// ---- QUIC Connection & HTTP/3 Server ----

class CQuicStream {
  Bool active;
  Bool fin_rx;
  Bool handled;
  U64 sid;
  U8 *buf;
  I64 cap;
  I64 len;
};

class CQuicConn {
  Bool active;
  Bool hs_done;
  Bool h3_ctrl_sent;
  F64 last_seen;
  CUDPAddr *peer;
  U8 orig_dcid[20];
  I64 orig_dcid_len;
  U8 scid[8];        // our 8-byte connection ID
  U8 peer_cid[20];   // client's SCID (our TX DCID)
  I64 peer_cid_len;

  CTlsHs hs;
  CQuicKeys init_rx, init_tx;
  CQuicKeys hs_rx, hs_tx;
  CQuicKeys app_rx, app_tx;

  // CRYPTO stream reassembly (Initial & Handshake)
  U8 *init_crypto;
  I64 init_crypto_len;
  I64 init_crypto_parsed;
  I64 init_tx_off;
  U8 *hs_crypto;
  I64 hs_crypto_len;
  I64 hs_crypto_parsed;

  // Bidirectional HTTP/3 request streams
  CQuicStream streams[QUIC_MAX_STREAMS];
};

// User callback signature: U0 MyH3Handler(CH3Req *req, CH3Res *res, I64 user_data)
class CQuicServer {
  I64 udp_sock;
  CTlsCtx *tls_ctx;
  U0 (*handler)(CH3Req *req, CH3Res *res, I64 user_data);
  I64 user_data;
  Bool running;
  CQuicConn conns[QUIC_MAX_CONNS];
};

U0 QuicConnReset(CQuicConn *c) {
  I64 i;
  if (c->peer) NetUDPAddrDel(c->peer);
  if (c->init_crypto) Free(c->init_crypto);
  if (c->hs_crypto) Free(c->hs_crypto);
  for (i = 0; i < QUIC_MAX_STREAMS; i++) {
    if (c->streams[i].buf) Free(c->streams[i].buf);
  }
  CtMemZero(c, sizeof(CQuicConn));
}

CQuicConn *QuicFindOrAllocConn(CQuicServer *srv, CUDPAddr *peer,
                               U8 *dcid, I64 dcid_len, Bool is_initial) {
  I64 i, free_idx = -1, oldest_idx = 0;
  F64 now = tS, oldest_t = 1e30;

  for (i = 0; i < QUIC_MAX_CONNS; i++) {
    if (srv->conns[i].active) {
      if (dcid_len == 8 && !MemCmp(srv->conns[i].scid, dcid, 8))
        return &srv->conns[i];
      if (is_initial && dcid_len == srv->conns[i].orig_dcid_len &&
          !MemCmp(srv->conns[i].orig_dcid, dcid, dcid_len))
        return &srv->conns[i];
      if (srv->conns[i].last_seen < oldest_t) {
        oldest_t = srv->conns[i].last_seen;
        oldest_idx = i;
      }
    } else if (free_idx < 0) {
      free_idx = i;
    }
  }
  if (!is_initial) return NULL;
  if (free_idx < 0) free_idx = oldest_idx;
  QuicConnReset(&srv->conns[free_idx]);
  srv->conns[free_idx].active = TRUE;
  srv->conns[free_idx].last_seen = now;
  srv->conns[free_idx].peer = NetUDPAddrNew(peer->host, peer->port);
  srv->conns[free_idx].init_crypto = CAlloc(QUIC_CRYPTO_CAP);
  srv->conns[free_idx].hs_crypto = CAlloc(QUIC_CRYPTO_CAP);
  CSPRNG(srv->conns[free_idx].scid, 8);
  TlsHsInit(&srv->conns[free_idx].hs, srv->tls_ctx, TRUE);
  return &srv->conns[free_idx];
}

// Encode a single ACK frame acknowledging packet number `pn`
I64 QuicWriteAckFrame(U8 *out, U64 pn) {
  I64 p = 0;
  out[p++] = 0x02;                   // ACK frame
  p += QuicVarEnc(out + p, pn);      // Largest Acknowledged
  p += QuicVarEnc(out + p, 0);       // ACK Delay
  p += QuicVarEnc(out + p, 0);       // ACK Range Count
  p += QuicVarEnc(out + p, pn);      // First ACK Range (ack 0..pn)
  return p;
}

I64 QuicWriteCryptoFrame(U8 *out, U64 off, U8 *data, I64 len) {
  I64 p = 0;
  out[p++] = 0x06;
  p += QuicVarEnc(out + p, off);
  p += QuicVarEnc(out + p, len);
  MemCpy(out + p, data, len);
  return p + len;
}

I64 QuicWriteStreamFrame(U8 *out, U64 sid, U64 off, U8 *data, I64 len, Bool fin) {
  I64 p = 0;
  U8 ftype = 0x08 | 0x02; // STREAM + LEN bit
  if (off > 0) ftype |= 0x04;
  if (fin) ftype |= 0x01;
  out[p++] = ftype;
  p += QuicVarEnc(out + p, sid);
  if (off > 0) p += QuicVarEnc(out + p, off);
  p += QuicVarEnc(out + p, len);
  if (len > 0) MemCpy(out + p, data, len);
  return p + len;
}

// Send HTTP/3 response over a QUIC bidirectional stream (chunked into <= QUIC_MTU_PAYLOAD packets)
U0 QuicSendStreamData(CQuicServer *srv, CQuicConn *c, U64 sid, U8 *data, I64 len, Bool fin) {
  U8 fbuf[1400], pkt[1500];
  I64 off = 0, chunk, flen, plen;
  Bool last;

  if (len == 0 && fin) {
    flen = QuicWriteStreamFrame(fbuf, sid, 0, data, 0, TRUE);
    plen = QuicBuildShortPacket(&c->app_tx, c->peer_cid, c->peer_cid_len, fbuf, flen, pkt);
    NetUDPSendTo(srv->udp_sock, pkt, plen, c->peer);
    return;
  }
  while (off < len) {
    chunk = len - off;
    if (chunk > QUIC_MTU_PAYLOAD) chunk = QUIC_MTU_PAYLOAD;
    last = (off + chunk >= len) && fin;
    flen = QuicWriteStreamFrame(fbuf, sid, off, data + off, chunk, last);
    plen = QuicBuildShortPacket(&c->app_tx, c->peer_cid, c->peer_cid_len, fbuf, flen, pkt);
    NetUDPSendTo(srv->udp_sock, pkt, plen, c->peer);
    off += chunk;
  }
}

// Send server's HTTP/3 unidirectional Control stream (sid 3: type 0x00 + empty SETTINGS)
U0 QuicSendH3Control(CQuicServer *srv, CQuicConn *c) {
  U8 ctrl[4];
  if (c->h3_ctrl_sent) return;
  c->h3_ctrl_sent = TRUE;
  ctrl[0] = 0x00; // Control stream type
  ctrl[1] = 0x04; // SETTINGS frame type
  ctrl[2] = 0x00; // SETTINGS length = 0 (QPACK dynamic table capacity defaults to 0)
  QuicSendStreamData(srv, c, 3, ctrl, 3, FALSE);
}

// Handle a completed bidirectional HTTP/3 request stream
U0 QuicDispatchH3Stream(CQuicServer *srv, CQuicConn *c, CQuicStream *st) {
  CH3Req req;
  CH3Res res;
  I64 p = 0, n, rlen, out_cap;
  U64 ftype, flen;
  U8 *out_buf;

  st->handled = TRUE;
  MemSet(&req, 0, sizeof(CH3Req));
  StrCpy(req.method, "GET");
  StrCpy(req.path, "/");

  while (p < st->len) {
    n = QuicVarDec(st->buf + p, st->len - p, &ftype); if (n < 0) break; p += n;
    n = QuicVarDec(st->buf + p, st->len - p, &flen);  if (n < 0) break; p += n;
    if (p + flen > st->len) break;
    if (ftype == 0x01) {
      // HTTP/3 HEADERS frame
      QpackDecodeBlock(st->buf + p, flen, &req);
    } else if (ftype == 0x00) {
      // HTTP/3 DATA frame
      req.body = st->buf + p;
      req.body_len = flen;
    }
    p += flen;
  }

  MemSet(&res, 0, sizeof(CH3Res));
  res.status = 200;
  StrCpy(res.content_type, "text/plain; charset=utf-8");

  if (srv->handler) {
    (*srv->handler)(&req, &res, srv->user_data);
  } else {
    res.body = "Hello from HolyC QUIC v1 / HTTP/3!\n";
    res.body_len = StrLen(res.body);
  }

  out_cap = res.body_len + 4096;
  out_buf = MAlloc(out_cap);
  rlen = H3EncodeResponse(&res, out_buf, out_cap);
  if (rlen > 0)
    QuicSendStreamData(srv, c, st->sid, out_buf, rlen, TRUE);
  Free(out_buf);
  if (res.own_body && res.body) Free(res.body);
}

CQuicStream *QuicGetStream(CQuicConn *c, U64 sid) {
  I64 i, free_idx = -1;
  for (i = 0; i < QUIC_MAX_STREAMS; i++) {
    if (c->streams[i].active && c->streams[i].sid == sid)
      return &c->streams[i];
    if (!c->streams[i].active && free_idx < 0) free_idx = i;
  }
  if (free_idx < 0) return NULL;
  c->streams[free_idx].active = TRUE;
  c->streams[free_idx].sid = sid;
  c->streams[free_idx].fin_rx = FALSE;
  c->streams[free_idx].handled = FALSE;
  c->streams[free_idx].cap = 4096;
  c->streams[free_idx].buf = CAlloc(4096);
  c->streams[free_idx].len = 0;
  return &c->streams[free_idx];
}

// Parse QUIC frames inside a decrypted packet payload.
// level: 0 = Initial, 1 = Handshake, 2 = 1-RTT
U0 QuicProcessFrames(CQuicServer *srv, CQuicConn *c, I64 level, U64 pkt_pn,
                     U8 *pt, I64 pt_len) {
  I64 p = 0, n, i, need_len, hs_len, sh_len, fl_len, fpos, plen, rc;
  U64 ftype, off, dlen, sid, v1, v2, v3, acnt;
  Bool ack_eliciting = FALSE, fin;
  U8 *hs_out, *pkt_out, *fbuf;
  U64 b1, b2, b3;
  CQuicStream *st;
  U8 *nbuf;

  while (p < pt_len) {
    ftype = pt[p++];
    if (ftype == 0x00) {
      // PADDING
    } else if (ftype == 0x01) {
      // PING
      ack_eliciting = TRUE;
    } else if (ftype == 0x02 || ftype == 0x03) {
      // ACK / ACK_ECN
      n = QuicVarDec(pt + p, pt_len - p, &v1); if (n < 0) break; p += n;
      n = QuicVarDec(pt + p, pt_len - p, &v2); if (n < 0) break; p += n;
      n = QuicVarDec(pt + p, pt_len - p, &acnt); if (n < 0) break; p += n;
      n = QuicVarDec(pt + p, pt_len - p, &v3); if (n < 0) break; p += n;
      for (i = 0; i < acnt; i++) {
        n = QuicVarDec(pt + p, pt_len - p, &v1); if (n < 0) break; p += n;
        n = QuicVarDec(pt + p, pt_len - p, &v2); if (n < 0) break; p += n;
      }
      if (ftype == 0x03) {
        for (i = 0; i < 3; i++) {
          n = QuicVarDec(pt + p, pt_len - p, &v1); if (n < 0) break; p += n;
        }
      }
    } else if (ftype == 0x06) {
      // CRYPTO frame
      ack_eliciting = TRUE;
      n = QuicVarDec(pt + p, pt_len - p, &off);  if (n < 0) break; p += n;
      n = QuicVarDec(pt + p, pt_len - p, &dlen); if (n < 0) break; p += n;
      if (p + dlen > pt_len) break;
      if (level == 0 && off + dlen <= QUIC_CRYPTO_CAP) {
        MemCpy(c->init_crypto + off, pt + p, dlen);
        if (off + dlen > c->init_crypto_len) c->init_crypto_len = off + dlen;
      } else if (level == 1 && off + dlen <= QUIC_CRYPTO_CAP) {
        MemCpy(c->hs_crypto + off, pt + p, dlen);
        if (off + dlen > c->hs_crypto_len) c->hs_crypto_len = off + dlen;
      }
      p += dlen;
    } else if (ftype >= 0x08 && ftype <= 0x0F) {
      // STREAM frame
      ack_eliciting = TRUE;
      fin = (ftype & 0x01) != 0;
      n = QuicVarDec(pt + p, pt_len - p, &sid); if (n < 0) break; p += n;
      off = 0;
      if (ftype & 0x04) {
        n = QuicVarDec(pt + p, pt_len - p, &off); if (n < 0) break; p += n;
      }
      if (ftype & 0x02) {
        n = QuicVarDec(pt + p, pt_len - p, &dlen); if (n < 0) break; p += n;
      } else {
        dlen = pt_len - p;
      }
      if (p + dlen > pt_len) break;
      // Only buffer client-initiated bidirectional streams ((sid & 3) == 0)
      if (level == 2 && (sid & 3) == 0) {
        st = QuicGetStream(c, sid);
        if (st && off + dlen <= QUIC_STREAM_CAP) {
          if (off + dlen > st->cap) {
            need_len = st->cap;
            while (need_len < off + dlen) need_len *= 2;
            nbuf = CAlloc(need_len);
            MemCpy(nbuf, st->buf, st->len);
            Free(st->buf);
            st->buf = nbuf;
            st->cap = need_len;
          }
          if (dlen > 0) MemCpy(st->buf + off, pt + p, dlen);
          if (off + dlen > st->len) st->len = off + dlen;
          if (fin) st->fin_rx = TRUE;
        }
      }
      p += dlen;
    } else if (ftype == 0x10) {
      // MAX_DATA
      ack_eliciting = TRUE;
      n = QuicVarDec(pt + p, pt_len - p, &v1); if (n < 0) break; p += n;
    } else if (ftype == 0x11) {
      // MAX_STREAM_DATA
      ack_eliciting = TRUE;
      n = QuicVarDec(pt + p, pt_len - p, &v1); if (n < 0) break; p += n;
      n = QuicVarDec(pt + p, pt_len - p, &v2); if (n < 0) break; p += n;
    } else if (ftype == 0x12 || ftype == 0x13 || ftype == 0x14 ||
               ftype == 0x16 || ftype == 0x17) {
      // MAX_STREAMS / DATA_BLOCKED / STREAMS_BLOCKED
      ack_eliciting = TRUE;
      n = QuicVarDec(pt + p, pt_len - p, &v1); if (n < 0) break; p += n;
    } else if (ftype == 0x15 || ftype == 0x04 || ftype == 0x05) {
      // STREAM_DATA_BLOCKED / RESET_STREAM / STOP_SENDING
      ack_eliciting = TRUE;
      n = QuicVarDec(pt + p, pt_len - p, &v1); if (n < 0) break; p += n;
      n = QuicVarDec(pt + p, pt_len - p, &v2); if (n < 0) break; p += n;
      if (ftype == 0x04) {
        n = QuicVarDec(pt + p, pt_len - p, &v3); if (n < 0) break; p += n;
      }
    } else if (ftype == 0x18) {
      // NEW_CONNECTION_ID: seq, retire_prior_to, len(1B), cid, token(16B)
      ack_eliciting = TRUE;
      n = QuicVarDec(pt + p, pt_len - p, &v1); if (n < 0) break; p += n;
      n = QuicVarDec(pt + p, pt_len - p, &v2); if (n < 0) break; p += n;
      if (p >= pt_len) break;
      dlen = pt[p++];
      p += dlen + 16;
    } else if (ftype == 0x19) {
      // RETIRE_CONNECTION_ID
      ack_eliciting = TRUE;
      n = QuicVarDec(pt + p, pt_len - p, &v1); if (n < 0) break; p += n;
    } else if (ftype == 0x1A || ftype == 0x1B) {
      // PATH_CHALLENGE / PATH_RESPONSE (8B)
      ack_eliciting = TRUE;
      p += 8;
    } else if (ftype == 0x1C || ftype == 0x1D) {
      // CONNECTION_CLOSE -> retire & reset connection cleanly
      QuicConnReset(c);
      return;
    } else if (ftype == 0x1E) {
      // HANDSHAKE_DONE
      ack_eliciting = TRUE;
    } else {
      break;
    }
  }

  // ---- Advance TLS 1.3 Handshake on Initial CRYPTO (ClientHello) ----
  if (level == 0 && c->init_crypto_len - c->init_crypto_parsed >= 4) {
    b1 = c->init_crypto[c->init_crypto_parsed + 1];
    b2 = c->init_crypto[c->init_crypto_parsed + 2];
    b3 = c->init_crypto[c->init_crypto_parsed + 3];
    hs_len = 4 + ((b1 << 16) | (b2 << 8) | b3);
    if (c->init_crypto_parsed + hs_len <= c->init_crypto_len) {
      rc = TlsHsConsumeClientHello(&c->hs, c->init_crypto + c->init_crypto_parsed, hs_len);
      c->init_crypto_parsed += hs_len;

      hs_out = MAlloc(8192);
      fbuf = MAlloc(4096);
      pkt_out = MAlloc(4096);

      if (rc == 2) {
        // Client offered PQ-only key_share -> send HelloRetryRequest in Initial CRYPTO
        sh_len = TlsHsBuildHelloRetryRequest(&c->hs, hs_out, 8192);
        if (sh_len < 0) { QuicConnReset(c); Free(hs_out); Free(fbuf); Free(pkt_out); return; }
        fpos = QuicWriteAckFrame(fbuf, pkt_pn);
        fpos += QuicWriteCryptoFrame(fbuf + fpos, c->init_tx_off, hs_out, sh_len);
        c->init_tx_off += sh_len;
        plen = QuicBuildLongPacket(&c->init_tx, QUIC_PKT_INITIAL,
                                   c->peer_cid, c->peer_cid_len,
                                   c->scid, 8, fbuf, fpos, pkt_out);
        NetUDPSendTo(srv->udp_sock, pkt_out, plen, c->peer);
      } else if (rc == 1) {
        // Encode QUIC transport parameters before Server EncryptedExtensions
        c->hs.local_quic_tp_len = QuicBuildServerTp(c->orig_dcid, c->orig_dcid_len,
                                                    c->scid, 8, c->hs.local_quic_tp);
        sh_len = TlsHsBuildServerHello(&c->hs, hs_out, 8192);
        if (sh_len < 0) { QuicConnReset(c); Free(hs_out); Free(fbuf); Free(pkt_out); return; }
        // 1. Send Server Initial packet(s) (ACK + ServerHello, chunked for PQ X25519MLKEM768!)
        off = 0;
        while (off < sh_len) {
          dlen = sh_len - off;
          if (dlen > QUIC_MTU_PAYLOAD) dlen = QUIC_MTU_PAYLOAD;
          fpos = 0;
          if (off == 0) fpos = QuicWriteAckFrame(fbuf, pkt_pn);
          fpos += QuicWriteCryptoFrame(fbuf + fpos, c->init_tx_off, hs_out + off, dlen);
          c->init_tx_off += dlen;
          plen = QuicBuildLongPacket(&c->init_tx, QUIC_PKT_INITIAL,
                                     c->peer_cid, c->peer_cid_len,
                                     c->scid, 8, fbuf, fpos, pkt_out);
          NetUDPSendTo(srv->udp_sock, pkt_out, plen, c->peer);
          off += dlen;
        }

        // 2. Derive Handshake keys & build Server Encrypted Flight (EE+Cert+CV+Fin)
        QuicDeriveKeys(&c->hs_rx, c->hs.cipher, c->hs.c_hs_secret);
        QuicDeriveKeys(&c->hs_tx, c->hs.cipher, c->hs.s_hs_secret);
        fl_len = TlsHsBuildServerEncFlight(&c->hs, hs_out, 8192);
        if (fl_len < 0) { QuicConnReset(c); Free(hs_out); Free(fbuf); Free(pkt_out); return; }

        // Derive 1-RTT Application keys (streams are only dispatched after Client Finished!)
        QuicDeriveKeys(&c->app_rx, c->hs.cipher, c->hs.c_ap_secret);
        QuicDeriveKeys(&c->app_tx, c->hs.cipher, c->hs.s_ap_secret);

        // Send Server Handshake flight (chunked to <= QUIC_MTU_PAYLOAD if needed)
        off = 0;
        while (off < fl_len) {
          dlen = fl_len - off;
          if (dlen > QUIC_MTU_PAYLOAD) dlen = QUIC_MTU_PAYLOAD;
          fpos = QuicWriteCryptoFrame(fbuf, off, hs_out + off, dlen);
          plen = QuicBuildLongPacket(&c->hs_tx, QUIC_PKT_HANDSHAKE,
                                     c->peer_cid, c->peer_cid_len,
                                     c->scid, 8, fbuf, fpos, pkt_out);
          NetUDPSendTo(srv->udp_sock, pkt_out, plen, c->peer);
          off += dlen;
        }
        // Also send server HTTP/3 control stream (uni sid 3) right away
        QuicSendH3Control(srv, c);
      } else {
        QuicConnReset(c);
      }
      Free(hs_out); Free(fbuf); Free(pkt_out);
      return;
    }
  }

  // ---- Advance TLS 1.3 Handshake on Handshake CRYPTO (Client Finished) ----
  if (level == 1 && !c->hs_done && c->hs_crypto_len - c->hs_crypto_parsed >= 4) {
    b1 = c->hs_crypto[c->hs_crypto_parsed + 1];
    b2 = c->hs_crypto[c->hs_crypto_parsed + 2];
    b3 = c->hs_crypto[c->hs_crypto_parsed + 3];
    hs_len = 4 + ((b1 << 16) | (b2 << 8) | b3);
    if (c->hs_crypto_parsed + hs_len <= c->hs_crypto_len) {
      if (TlsHsVerifyClientFinished(&c->hs, c->hs_crypto + c->hs_crypto_parsed, hs_len)) {
        c->hs_done = TRUE;
        fbuf = MAlloc(256);
        pkt_out = MAlloc(512);
        // ACK client's Handshake packet
        fpos = QuicWriteAckFrame(fbuf, pkt_pn);
        plen = QuicBuildLongPacket(&c->hs_tx, QUIC_PKT_HANDSHAKE,
                                   c->peer_cid, c->peer_cid_len,
                                   c->scid, 8, fbuf, fpos, pkt_out);
        NetUDPSendTo(srv->udp_sock, pkt_out, plen, c->peer);
        // Send HANDSHAKE_DONE (0x1E) in 1-RTT packet
        fbuf[0] = 0x1E; fbuf[1] = 0x00;
        plen = QuicBuildShortPacket(&c->app_tx, c->peer_cid, c->peer_cid_len, fbuf, 2, pkt_out);
        NetUDPSendTo(srv->udp_sock, pkt_out, plen, c->peer);
        QuicSendH3Control(srv, c);
        // RFC 9001 Sec. 4.1.4: dispatch any buffered 1-RTT streams once Client Finished verifies
        for (i = 0; i < QUIC_MAX_STREAMS; i++) {
          if (c->streams[i].active && c->streams[i].fin_rx && !c->streams[i].handled) {
            QuicDispatchH3Stream(srv, c, &c->streams[i]);
          }
        }
        Free(fbuf); Free(pkt_out);
        ack_eliciting = FALSE;
      } else {
        QuicConnReset(c);
        return;
      }
      c->hs_crypto_parsed += hs_len;
    }
  }

  // ---- Dispatch any completed HTTP/3 bidirectional streams (ONLY after Client Finished!) ----
  if (level == 2) {
    if (ack_eliciting && c->app_tx.active) {
      fbuf = MAlloc(64);
      pkt_out = MAlloc(256);
      fpos = QuicWriteAckFrame(fbuf, pkt_pn);
      plen = QuicBuildShortPacket(&c->app_tx, c->peer_cid, c->peer_cid_len, fbuf, fpos, pkt_out);
      NetUDPSendTo(srv->udp_sock, pkt_out, plen, c->peer);
      Free(fbuf); Free(pkt_out);
    }
    if (c->hs_done) {
      for (i = 0; i < QUIC_MAX_STREAMS; i++) {
        if (c->streams[i].active && c->streams[i].fin_rx && !c->streams[i].handled) {
          QuicDispatchH3Stream(srv, c, &c->streams[i]);
        }
      }
    }
  } else if (ack_eliciting) {
    fbuf = MAlloc(64);
    pkt_out = MAlloc(256);
    fpos = QuicWriteAckFrame(fbuf, pkt_pn);
    if (level == 0 && c->init_tx.active) {
      plen = QuicBuildLongPacket(&c->init_tx, QUIC_PKT_INITIAL,
                                 c->peer_cid, c->peer_cid_len,
                                 c->scid, 8, fbuf, fpos, pkt_out);
      NetUDPSendTo(srv->udp_sock, pkt_out, plen, c->peer);
    } else if (level == 1 && c->hs_tx.active) {
      plen = QuicBuildLongPacket(&c->hs_tx, QUIC_PKT_HANDSHAKE,
                                 c->peer_cid, c->peer_cid_len,
                                 c->scid, 8, fbuf, fpos, pkt_out);
      NetUDPSendTo(srv->udp_sock, pkt_out, plen, c->peer);
    }
    Free(fbuf); Free(pkt_out);
  }
}

// Process one received UDP datagram (which may contain multiple coalesced QUIC packets).
U0 QuicHandleDatagram(CQuicServer *srv, U8 *dgram, I64 dlen, CUDPAddr *peer) {
  I64 off = 0, p, n, dcid_len, scid_len, pkt_type, pkt_len, pt_len;
  U64 ver, tok_len, pay_len, pn;
  U8 *dcid, *scid, *pt;
  U8 init_sec[32], c_in[32], s_in[32];
  CQuicConn *c;

  if (!srv || !dgram || dlen <= 0) return;
  pt = MAlloc(4096);
  while (off < dlen) {
    if (dgram[off] & 0x80) {
      // Long Header packet
      if (off + 7 > dlen) break;
      pkt_type = (dgram[off] >> 4) & 3;
      ver = Be32R(dgram + off + 1);
      if (ver != QUIC_V1) break;
      p = off + 5;
      dcid_len = dgram[p++];
      if (dcid_len > 20 || p + dcid_len + 1 > dlen) break;
      dcid = dgram + p; p += dcid_len;
      scid_len = dgram[p++];
      if (scid_len > 20 || p + scid_len > dlen) break;
      scid = dgram + p; p += scid_len;
      if (pkt_type == QUIC_PKT_INITIAL) {
        // RFC 9000 Sec. 14.1: drop undersized Initial datagrams (anti-amplification) and dcid < 8B
        if (off == 0 && (dlen < 1200 || dcid_len < 8)) break;
        n = QuicVarDec(dgram + p, dlen - p, &tok_len); if (n < 0) break; p += n;
        if (tok_len > dlen - p) break;
        p += tok_len;
      }
      n = QuicVarDec(dgram + p, dlen - p, &pay_len); if (n < 0) break; p += n;
      if (pay_len > dlen - p) break;
      pkt_len = (p - off) + pay_len;
      if (pkt_len <= 0 || pkt_len > dlen - off || pkt_len > 4096) break;

      c = QuicFindOrAllocConn(srv, peer, dcid, dcid_len, pkt_type == QUIC_PKT_INITIAL);
      if (c) {
        c->last_seen = tS;
        if (pkt_type == QUIC_PKT_INITIAL) {
          if (!c->init_rx.active) {
            c->orig_dcid_len = dcid_len;
            MemCpy(c->orig_dcid, dcid, dcid_len);
            c->peer_cid_len = scid_len;
            if (scid_len > 0) MemCpy(c->peer_cid, scid, scid_len);
            HkdfExtract(g_quic_v1_salt, 20, dcid, dcid_len, init_sec);
            HkdfExpandLabel(init_sec, "client in", NULL, 0, c_in, 32);
            HkdfExpandLabel(init_sec, "server in", NULL, 0, s_in, 32);
            QuicDeriveKeys(&c->init_rx, TLS_CS_AES_128_GCM, c_in);
            QuicDeriveKeys(&c->init_tx, TLS_CS_AES_128_GCM, s_in);
          }
          pt_len = QuicDecryptPacket(&c->init_rx, dgram + off, pkt_len, p - off, TRUE, &pn, pt);
          if (pt_len >= 0) QuicProcessFrames(srv, c, 0, pn, pt, pt_len);
        } else if (pkt_type == QUIC_PKT_HANDSHAKE && c->hs_rx.active) {
          pt_len = QuicDecryptPacket(&c->hs_rx, dgram + off, pkt_len, p - off, TRUE, &pn, pt);
          if (pt_len >= 0) QuicProcessFrames(srv, c, 1, pn, pt, pt_len);
        }
      }
      off += pkt_len;
    } else {
      // Short Header (1-RTT) packet -- consumes remainder of datagram, 8-byte DCID (our scid)
      if (off + 1 + 8 + 20 > dlen) break;
      dcid = dgram + off + 1;
      c = QuicFindOrAllocConn(srv, peer, dcid, 8, FALSE);
      if (c && c->app_rx.active) {
        c->last_seen = tS;
        pt_len = QuicDecryptPacket(&c->app_rx, dgram + off, dlen - off, 1 + 8, FALSE, &pn, pt);
        if (pt_len >= 0) QuicProcessFrames(srv, c, 2, pn, pt, pt_len);
      }
      break;
    }
  }
  Free(pt);
}

// Create and bind a QUIC v1 / HTTP/3 server on host:port (port=0 for ephemeral).
CQuicServer *QuicServerNew(U8 *host, I64 port, CTlsCtx *tls_ctx,
                           U0 (*handler)(CH3Req *req, CH3Res *res, I64 user_data),
                           I64 user_data=0) {
  CQuicServer *srv = CAlloc(sizeof(CQuicServer));
  CUDPAddr *ba;
  I64 sock;

  QpackHuffInit;
  sock = NetUDPSocketNew;
  NetSetOpt(sock, NET_OPT_REUSEADDR, 1);
  ba = NetUDPAddrNew(host, port);
  if (NetUDPBind(sock, ba) < 0) {
    NetUDPAddrDel(ba);
    NetClose(sock);
    Free(srv);
    return NULL;
  }
  NetUDPAddrDel(ba);
  srv->udp_sock = sock;
  srv->tls_ctx = tls_ctx;
  srv->handler = handler;
  srv->user_data = user_data;
  srv->running = TRUE;
  return srv;
}

// Poll for one incoming QUIC datagram (timeout_ms: -1 infinite, >=0 ms).
// Returns 1 if a datagram was processed, 0 on timeout, <0 on error.
I64 QuicServerPoll(CQuicServer *srv, I64 timeout_ms=50) {
  I64 fds[1], evs[1], revs[1], rc, n;
  U8 *buf;
  CUDPAddr *peer = NULL;

  fds[0] = srv->udp_sock;
  evs[0] = NET_POLLIN;
  revs[0] = 0;
  rc = NetPoll(fds, evs, revs, 1, timeout_ms);
  if (rc <= 0) return rc;
  if (!(revs[0] & NET_POLLIN)) return 0;

  buf = MAlloc(4096);
  n = NetUDPRecvFrom(srv->udp_sock, buf, 4096, &peer);
  if (n > 0 && peer) {
    QuicHandleDatagram(srv, buf, n, peer);
  }
  if (peer) NetUDPAddrDel(peer);
  Free(buf);
  return 1;
}

U0 QuicServerFree(CQuicServer *srv) {
  I64 i;
  if (!srv) return;
  for (i = 0; i < QUIC_MAX_CONNS; i++) QuicConnReset(&srv->conns[i]);
  NetClose(srv->udp_sock);
  Free(srv);
}

#endif
