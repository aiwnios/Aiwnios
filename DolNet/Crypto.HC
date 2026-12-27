// DolNet/Crypto.HC — Zero-dependency pure-HolyC cryptography & encoding suite
// for TLS 1.3 (RFC 8446), QUIC v1 (RFC 9000/9001), WebSockets (RFC 6455),
// and PNG sprites. Standard RFC algorithms (public domain / Apache-2.0 refs).

// ---- Endian & Constant-Time Helpers ----

U16 Be16R(U8 *p) {
  U64 b0 = p[0], b1 = p[1];
  return (b0 << 8) | b1;
}
U0 Be16W(U8 *p, U64 v) {
  p[0] = (v >> 8) & 0xFF;
  p[1] = v & 0xFF;
}
U32 Be32R(U8 *p) {
  U64 b0 = p[0], b1 = p[1], b2 = p[2], b3 = p[3];
  return (b0 << 24) | (b1 << 16) | (b2 << 8) | b3;
}
U0 Be32W(U8 *p, U64 v) {
  p[0] = (v >> 24) & 0xFF;
  p[1] = (v >> 16) & 0xFF;
  p[2] = (v >> 8)  & 0xFF;
  p[3] = v & 0xFF;
}
U64 Be64R(U8 *p) {
  U64 b0 = p[0], b1 = p[1], b2 = p[2], b3 = p[3];
  U64 b4 = p[4], b5 = p[5], b6 = p[6], b7 = p[7];
  return (b0 << 56) | (b1 << 48) | (b2 << 40) | (b3 << 32) |
         (b4 << 24) | (b5 << 16) | (b6 << 8)  | b7;
}
U0 Be64W(U8 *p, U64 v) {
  p[0] = (v >> 56) & 0xFF;
  p[1] = (v >> 48) & 0xFF;
  p[2] = (v >> 40) & 0xFF;
  p[3] = (v >> 32) & 0xFF;
  p[4] = (v >> 24) & 0xFF;
  p[5] = (v >> 16) & 0xFF;
  p[6] = (v >> 8)  & 0xFF;
  p[7] = v & 0xFF;
}
U32 Le32R(U8 *p) {
  U64 b0 = p[0], b1 = p[1], b2 = p[2], b3 = p[3];
  return b0 | (b1 << 8) | (b2 << 16) | (b3 << 24);
}
U0 Le32W(U8 *p, U64 v) {
  p[0] = v & 0xFF;
  p[1] = (v >> 8)  & 0xFF;
  p[2] = (v >> 16) & 0xFF;
  p[3] = (v >> 24) & 0xFF;
}
U64 Le64R(U8 *p) {
  U64 b0 = p[0], b1 = p[1], b2 = p[2], b3 = p[3];
  U64 b4 = p[4], b5 = p[5], b6 = p[6], b7 = p[7];
  return b0 | (b1 << 8) | (b2 << 16) | (b3 << 24) |
         (b4 << 32) | (b5 << 40) | (b6 << 48) | (b7 << 56);
}
U0 Le64W(U8 *p, U64 v) {
  p[0] = v & 0xFF;
  p[1] = (v >> 8)  & 0xFF;
  p[2] = (v >> 16) & 0xFF;
  p[3] = (v >> 24) & 0xFF;
  p[4] = (v >> 32) & 0xFF;
  p[5] = (v >> 40) & 0xFF;
  p[6] = (v >> 48) & 0xFF;
  p[7] = (v >> 56) & 0xFF;
}
U32 RotR32(U32 x, I64 n) {
  U64 u = x;
  return ((u >> n) | ((u << (32 - n)) & 0xFFFFFFFF)) & 0xFFFFFFFF;
}
U32 RotL32(U32 x, I64 n) {
  U64 u = x;
  return (((u << n) & 0xFFFFFFFF) | (u >> (32 - n))) & 0xFFFFFFFF;
}
U64 RotR64(U64 x, I64 n) {
  return (x >> n) | (x << (64 - n));
}
Bool CtMemEq(U8 *a, U8 *b, I64 n) {
  I64 i;
  U64 diff = 0;
  for (i = 0; i < n; i++)
    diff |= (a[i] ^ b[i]);
  return diff == 0;
}
Bool CtIsAllZero(U8 *p, I64 n) {
  I64 i;
  U64 acc = 0;
  for (i = 0; i < n; i++) acc |= p[i];
  return acc == 0;
}
U0 CtMemZero(U8 *p, I64 n) {
  if (p && n > 0) MemSet(p, 0, n);
}

// ---- CRC32, Adler32 & Base64 ----

U32 g_crc32_tbl[256];
Bool g_crc32_init = FALSE;

U0 Crc32Init() {
  I64 i, j;
  U32 c;
  if (g_crc32_init) return;
  for (i = 0; i < 256; i++) {
    c = i;
    for (j = 0; j < 8; j++) {
      if (c & 1) c = ((c >> 1) ^ 0xEDB88320);
      else c = (c >> 1);
    }
    g_crc32_tbl[i] = c;
  }
  g_crc32_init = TRUE;
}
U32 Crc32Update(U32 crc, U8 *data, I64 len) {
  I64 i;
  U32 c;
  if (!g_crc32_init) Crc32Init;
  c = (crc ^ 0xFFFFFFFF);
  for (i = 0; i < len; i++)
    c = (g_crc32_tbl[(c ^ data[i]) & 0xFF] ^ (c >> 8));
  return (c ^ 0xFFFFFFFF);
}
U32 Adler32(U8 *data, I64 len) {
  I64 i;
  U64 s1 = 1, s2 = 0;
  for (i = 0; i < len; i++) {
    s1 = (s1 + data[i]) % 65521;
    s2 = (s2 + s1) % 65521;
  }
  return ((s2 << 16) | s1);
}

U8 *g_b64_alpha = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

U8 *Base64Encode(U8 *src, I64 len, CTask *mem_task=NULL) {
  I64 out_len = ((len + 2) / 3) * 4;
  U8 *out = MAlloc(out_len + 1, mem_task);
  I64 i = 0, o = 0;
  U64 v;
  while (i < len) {
    v = src[i] << 16;
    if (i + 1 < len) v |= src[i + 1] << 8;
    if (i + 2 < len) v |= src[i + 2];
    out[o++] = g_b64_alpha[(v >> 18) & 63];
    out[o++] = g_b64_alpha[(v >> 12) & 63];
    if (i + 1 < len) out[o++] = g_b64_alpha[(v >> 6) & 63];
    else out[o++] = '=';
    if (i + 2 < len) out[o++] = g_b64_alpha[v & 63];
    else out[o++] = '=';
    i += 3;
  }
  out[o] = 0;
  return out;
}

// ---- SHA-1 (RFC 3174, for WebSocket RFC 6455) ----

U0 Sha1Block(U32 *h, U8 *blk) {
  U32 w[80], a, b, c, d, e, f, k, tmp;
  I64 i;
  for (i = 0; i < 16; i++) w[i] = Be32R(blk + i * 4);
  for (i = 16; i < 80; i++)
    w[i] = RotL32((w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16]), 1);
  a = h[0]; b = h[1]; c = h[2]; d = h[3]; e = h[4];
  for (i = 0; i < 80; i++) {
    if (i < 20) {
      f = ((b & c) | ((~b) & d));
      k = 0x5A827999;
    } else if (i < 40) {
      f = (b ^ c ^ d);
      k = 0x6ED9EBA1;
    } else if (i < 60) {
      f = ((b & c) | (b & d) | (c & d));
      k = 0x8F1BBCDC;
    } else {
      f = (b ^ c ^ d);
      k = 0xCA62C1D6;
    }
    tmp = ((RotL32(a, 5) + f + e + k + w[i]) & 0xFFFFFFFF);
    e = d; d = c; c = RotL32(b, 30); b = a; a = tmp;
  }
  h[0] = ((h[0] + a) & 0xFFFFFFFF);
  h[1] = ((h[1] + b) & 0xFFFFFFFF);
  h[2] = ((h[2] + c) & 0xFFFFFFFF);
  h[3] = ((h[3] + d) & 0xFFFFFFFF);
  h[4] = ((h[4] + e) & 0xFFFFFFFF);
}

U0 Sha1(U8 *data, I64 len, U8 *out20) {
  U32 h[5];
  U8 buf[64];
  I64 off = 0, rem;
  h[0] = 0x67452301; h[1] = 0xEFCDAB89; h[2] = 0x98BADCFE;
  h[3] = 0x10325476; h[4] = 0xC3D2E1F0;
  while (len - off >= 64) {
    Sha1Block(h, data + off);
    off += 64;
  }
  rem = len - off;
  MemSet(buf, 0, 64);
  if (rem > 0) MemCpy(buf, data + off, rem);
  buf[rem] = 0x80;
  if (rem >= 56) {
    Sha1Block(h, buf);
    MemSet(buf, 0, 64);
  }
  Be64W(buf + 56, len << 3);
  Sha1Block(h, buf);
  for (off = 0; off < 5; off++) Be32W(out20 + off * 4, h[off]);
}

// ---- SHA-256 (RFC 6234) + HMAC-SHA-256 + HKDF-SHA-256 ----

U32 g_sha256_k[64] = {
  0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
  0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
  0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
  0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
  0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
  0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
  0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
  0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2
};

class CSha256 {
  U32 h[8];
  U8 buf[64];
  U64 total;
  I64 used;
};

U0 Sha256Block(U32 *h, U8 *blk) {
  U32 w[64], a, b, c, d, e, f, g, hh, s0, s1, ch, maj, t1, t2;
  I64 i;
  for (i = 0; i < 16; i++) w[i] = Be32R(blk + i * 4);
  for (i = 16; i < 64; i++) {
    s0 = (RotR32(w[i - 15], 7) ^ RotR32(w[i - 15], 18) ^ (w[i - 15] >> 3));
    s1 = (RotR32(w[i - 2], 17) ^ RotR32(w[i - 2], 19) ^ (w[i - 2] >> 10));
    w[i] = ((w[i - 16] + s0 + w[i - 7] + s1) & 0xFFFFFFFF);
  }
  a = h[0]; b = h[1]; c = h[2]; d = h[3];
  e = h[4]; f = h[5]; g = h[6]; hh = h[7];
  for (i = 0; i < 64; i++) {
    s1 = (RotR32(e, 6) ^ RotR32(e, 11) ^ RotR32(e, 25));
    ch = ((e & f) ^ ((~e) & g));
    t1 = ((hh + s1 + ch + g_sha256_k[i] + w[i]) & 0xFFFFFFFF);
    s0 = (RotR32(a, 2) ^ RotR32(a, 13) ^ RotR32(a, 22));
    maj = ((a & b) ^ (a & c) ^ (b & c));
    t2 = ((s0 + maj) & 0xFFFFFFFF);
    hh = g; g = f; f = e;
    e = ((d + t1) & 0xFFFFFFFF);
    d = c; c = b; b = a;
    a = ((t1 + t2) & 0xFFFFFFFF);
  }
  h[0] = ((h[0] + a)  & 0xFFFFFFFF);
  h[1] = ((h[1] + b)  & 0xFFFFFFFF);
  h[2] = ((h[2] + c)  & 0xFFFFFFFF);
  h[3] = ((h[3] + d)  & 0xFFFFFFFF);
  h[4] = ((h[4] + e)  & 0xFFFFFFFF);
  h[5] = ((h[5] + f)  & 0xFFFFFFFF);
  h[6] = ((h[6] + g)  & 0xFFFFFFFF);
  h[7] = ((h[7] + hh) & 0xFFFFFFFF);
}

U0 Sha256Init(CSha256 *s) {
  s->h[0] = 0x6a09e667; s->h[1] = 0xbb67ae85; s->h[2] = 0x3c6ef372; s->h[3] = 0xa54ff53a;
  s->h[4] = 0x510e527f; s->h[5] = 0x9b05688c; s->h[6] = 0x1f83d9ab; s->h[7] = 0x5be0cd19;
  s->total = 0;
  s->used = 0;
}

U0 Sha256Update(CSha256 *s, U8 *data, I64 len) {
  I64 off = 0, take;
  s->total += len;
  if (s->used > 0) {
    take = 64 - s->used;
    if (take > len) take = len;
    MemCpy(s->buf + s->used, data, take);
    s->used += take;
    off += take;
    if (s->used == 64) {
      Sha256Block(s->h, s->buf);
      s->used = 0;
    }
  }
  while (len - off >= 64) {
    Sha256Block(s->h, data + off);
    off += 64;
  }
  if (len - off > 0) {
    MemCpy(s->buf, data + off, len - off);
    s->used = len - off;
  }
}

U0 Sha256Final(CSha256 *s, U8 *out32) {
  CSha256 cp;
  I64 i;
  MemCpy(&cp, s, sizeof(CSha256));
  cp.buf[cp.used++] = 0x80;
  if (cp.used > 56) {
    MemSet(cp.buf + cp.used, 0, 64 - cp.used);
    Sha256Block(cp.h, cp.buf);
    cp.used = 0;
  }
  MemSet(cp.buf + cp.used, 0, 56 - cp.used);
  Be64W(cp.buf + 56, cp.total << 3);
  Sha256Block(cp.h, cp.buf);
  for (i = 0; i < 8; i++) Be32W(out32 + i * 4, cp.h[i]);
}

U0 Sha256(U8 *data, I64 len, U8 *out32) {
  CSha256 s;
  Sha256Init(&s);
  Sha256Update(&s, data, len);
  Sha256Final(&s, out32);
}

U0 HmacSha256(U8 *key, I64 klen, U8 *msg, I64 mlen, U8 *out32) {
  U8 kblk[64], ipad[64], opad[64], inner[32];
  CSha256 s;
  I64 i;
  MemSet(kblk, 0, 64);
  if (klen > 64) Sha256(key, klen, kblk);
  else if (klen > 0) MemCpy(kblk, key, klen);
  for (i = 0; i < 64; i++) {
    ipad[i] = kblk[i] ^ 0x36;
    opad[i] = kblk[i] ^ 0x5C;
  }
  Sha256Init(&s);
  Sha256Update(&s, ipad, 64);
  if (mlen > 0) Sha256Update(&s, msg, mlen);
  Sha256Final(&s, inner);
  Sha256Init(&s);
  Sha256Update(&s, opad, 64);
  Sha256Update(&s, inner, 32);
  Sha256Final(&s, out32);
}

U0 HkdfExtract(U8 *salt, I64 slen, U8 *ikm, I64 ilen, U8 *prk32) {
  U8 z[32];
  if (!salt || slen <= 0) {
    MemSet(z, 0, 32);
    HmacSha256(z, 32, ikm, ilen, prk32);
  } else {
    HmacSha256(salt, slen, ikm, ilen, prk32);
  }
}

Bool HkdfExpand(U8 *prk32, U8 *info, I64 ilen, U8 *out, I64 olen) {
  U8 t[32], buf[512];
  I64 pos = 0, step = 1, tlen = 0, take;
  if (ilen < 0 || ilen > 479 || olen < 0 || olen > 255 * 32) return FALSE;
  while (pos < olen) {
    if (tlen > 0) MemCpy(buf, t, tlen);
    if (ilen > 0) MemCpy(buf + tlen, info, ilen);
    buf[tlen + ilen] = step;
    HmacSha256(prk32, 32, buf, tlen + ilen + 1, t);
    tlen = 32;
    take = olen - pos;
    if (take > 32) take = 32;
    MemCpy(out + pos, t, take);
    pos += take;
    step++;
  }
  CtMemZero(t, 32);
  CtMemZero(buf, 512);
  return TRUE;
}

Bool HkdfExpandLabel(U8 *secret32, U8 *label, U8 *ctx, I64 clen, U8 *out, I64 olen) {
  U8 info[256];
  I64 llen = StrLen(label), flen = 6 + llen, p = 0;
  if (llen < 0 || flen > 255 || clen < 0 || clen > 255 || 4 + flen + clen > 256)
    return FALSE;
  Be16W(info + p, olen); p += 2;
  info[p++] = flen;
  MemCpy(info + p, "tls13 ", 6); p += 6;
  MemCpy(info + p, label, llen); p += llen;
  info[p++] = clen;
  if (clen > 0) { MemCpy(info + p, ctx, clen); p += clen; }
  return HkdfExpand(secret32, info, p, out, olen);
}

// ---- SHA-512 (RFC 6234, for Ed25519 RFC 8032) ----

U64 g_sha512_k[80] = {
  0x428a2f98d728ae22,0x7137449123ef65cd,0xb5c0fbcfec4d3b2f,0xe9b5dba58189dbbc,
  0x3956c25bf348b538,0x59f111f1b605d019,0x923f82a4af194f9b,0xab1c5ed5da6d8118,
  0xd807aa98a3030242,0x12835b0145706fbe,0x243185be4ee4b28c,0x550c7dc3d5ffb4e2,
  0x72be5d74f27b896f,0x80deb1fe3b1696b1,0x9bdc06a725c71235,0xc19bf174cf692694,
  0xe49b69c19ef14ad2,0xefbe4786384f25e3,0x0fc19dc68b8cd5b5,0x240ca1cc77ac9c65,
  0x2de92c6f592b0275,0x4a7484aa6ea6e483,0x5cb0a9dcbd41fbd4,0x76f988da831153b5,
  0x983e5152ee66dfab,0xa831c66d2db43210,0xb00327c898fb213f,0xbf597fc7beef0ee4,
  0xc6e00bf33da88fc2,0xd5a79147930aa725,0x06ca6351e003826f,0x142929670a0e6e70,
  0x27b70a8546d22ffc,0x2e1b21385c26c926,0x4d2c6dfc5ac42aed,0x53380d139d95b3df,
  0x650a73548baf63de,0x766a0abb3c77b2a8,0x81c2c92e47edaee6,0x92722c851482353b,
  0xa2bfe8a14cf10364,0xa81a664bbc423001,0xc24b8b70d0f89791,0xc76c51a30654be30,
  0xd192e819d6ef5218,0xd69906245565a910,0xf40e35855771202a,0x106aa07032bbd1b8,
  0x19a4c116b8d2d0c8,0x1e376c085141ab53,0x2748774cdf8eeb99,0x34b0bcb5e19b48a8,
  0x391c0cb3c5c95a63,0x4ed8aa4ae3418acb,0x5b9cca4f7763e373,0x682e6ff3d6b2b8a3,
  0x748f82ee5defb2fc,0x78a5636f43172f60,0x84c87814a1f0ab72,0x8cc702081a6439ec,
  0x90befffa23631e28,0xa4506cebde82bde9,0xbef9a3f7b2c67915,0xc67178f2e372532b,
  0xca273eceea26619c,0xd186b8c721c0c207,0xeada7dd6cde0eb1e,0xf57d4f7fee6ed178,
  0x06f067aa72176fba,0x0a637dc5a2c898a6,0x113f9804bef90dae,0x1b710b35131c471b,
  0x28db77f523047d84,0x32caab7b40c72493,0x3c9ebe0a15c9bebc,0x431d67c49c100d4c,
  0x4cc5d4becb3e42b6,0x597f299cfc657e2a,0x5fcb6fab3ad6faec,0x6c44198c4a475817
};

class CSha512 {
  U64 h[8];
  U8 buf[128];
  U64 total;
  I64 used;
};

U0 Sha512Block(U64 *h, U8 *blk) {
  U64 w[80], a, b, c, d, e, f, g, hh, s0, s1, ch, maj, t1, t2;
  I64 i;
  for (i = 0; i < 16; i++) w[i] = Be64R(blk + i * 8);
  for (i = 16; i < 80; i++) {
    s0 = RotR64(w[i - 15], 1) ^ RotR64(w[i - 15], 8) ^ (w[i - 15] >> 7);
    s1 = RotR64(w[i - 2], 19) ^ RotR64(w[i - 2], 61) ^ (w[i - 2] >> 6);
    w[i] = w[i - 16] + s0 + w[i - 7] + s1;
  }
  a = h[0]; b = h[1]; c = h[2]; d = h[3];
  e = h[4]; f = h[5]; g = h[6]; hh = h[7];
  for (i = 0; i < 80; i++) {
    s1 = RotR64(e, 14) ^ RotR64(e, 18) ^ RotR64(e, 41);
    ch = (e & f) ^ ((~e) & g);
    t1 = hh + s1 + ch + g_sha512_k[i] + w[i];
    s0 = RotR64(a, 28) ^ RotR64(a, 34) ^ RotR64(a, 39);
    maj = (a & b) ^ (a & c) ^ (b & c);
    t2 = s0 + maj;
    hh = g; g = f; f = e; e = d + t1;
    d = c; c = b; b = a; a = t1 + t2;
  }
  h[0] += a; h[1] += b; h[2] += c; h[3] += d;
  h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
}

U0 Sha512Init(CSha512 *s) {
  s->h[0] = 0x6a09e667f3bcc908; s->h[1] = 0xbb67ae8584caa73b;
  s->h[2] = 0x3c6ef372fe94f82b; s->h[3] = 0xa54ff53a5f1d36f1;
  s->h[4] = 0x510e527fade682d1; s->h[5] = 0x9b05688c2b3e6c1f;
  s->h[6] = 0x1f83d9abfb41bd6b; s->h[7] = 0x5be0cd19137e2179;
  s->total = 0; s->used = 0;
}

U0 Sha512Update(CSha512 *s, U8 *data, I64 len) {
  I64 off = 0, take;
  s->total += len;
  if (s->used > 0) {
    take = 128 - s->used;
    if (take > len) take = len;
    MemCpy(s->buf + s->used, data, take);
    s->used += take;
    off += take;
    if (s->used == 128) { Sha512Block(s->h, s->buf); s->used = 0; }
  }
  while (len - off >= 128) { Sha512Block(s->h, data + off); off += 128; }
  if (len - off > 0) {
    MemCpy(s->buf, data + off, len - off);
    s->used = len - off;
  }
}

U0 Sha512Final(CSha512 *s, U8 *out64) {
  CSha512 cp;
  I64 i;
  MemCpy(&cp, s, sizeof(CSha512));
  cp.buf[cp.used++] = 0x80;
  if (cp.used > 112) {
    MemSet(cp.buf + cp.used, 0, 128 - cp.used);
    Sha512Block(cp.h, cp.buf);
    cp.used = 0;
  }
  MemSet(cp.buf + cp.used, 0, 112 - cp.used);
  Be64W(cp.buf + 112, cp.total >> 61);
  Be64W(cp.buf + 120, cp.total << 3);
  Sha512Block(cp.h, cp.buf);
  for (i = 0; i < 8; i++) Be64W(out64 + i * 8, cp.h[i]);
}

U0 Sha512(U8 *data, I64 len, U8 *out64) {
  CSha512 s;
  Sha512Init(&s);
  Sha512Update(&s, data, len);
  Sha512Final(&s, out64);
}

// ---- SHA-384 & HMAC-SHA-384 (FIPS 180-4, for NIST P-384 / RFC 6979 / TLS 1.3) ----

U0 Sha384Init(CSha512 *s) {
  s->h[0] = 0xcbbb9d5dc1059ed8; s->h[1] = 0x629a292a367cd507;
  s->h[2] = 0x9159015a3070dd17; s->h[3] = 0x152fecd8f70e5939;
  s->h[4] = 0x67332667ffc00b31; s->h[5] = 0x8eb44a8768581511;
  s->h[6] = 0xdb0c2e0d64f98fa7; s->h[7] = 0x47b5481dbefa4fa4;
  s->total = 0;
  s->used = 0;
}

U0 Sha384Final(CSha512 *s, U8 *out48) {
  U8 full[64];
  Sha512Final(s, full);
  MemCpy(out48, full, 48);
}

U0 Sha384(U8 *data, I64 len, U8 *out48) {
  CSha512 s;
  Sha384Init(&s);
  Sha512Update(&s, data, len);
  Sha384Final(&s, out48);
}

U0 HmacSha384(U8 *key, I64 klen, U8 *msg, I64 mlen, U8 *out48) {
  U8 kblk[128], ipad[128], opad[128], inner[48];
  CSha512 s;
  I64 i;
  MemSet(kblk, 0, 128);
  if (klen > 128) Sha384(key, klen, kblk);
  else if (klen > 0) MemCpy(kblk, key, klen);
  for (i = 0; i < 128; i++) {
    ipad[i] = kblk[i] ^ 0x36;
    opad[i] = kblk[i] ^ 0x5C;
  }
  Sha384Init(&s);
  Sha512Update(&s, ipad, 128);
  if (mlen > 0) Sha512Update(&s, msg, mlen);
  Sha384Final(&s, inner);
  Sha384Init(&s);
  Sha512Update(&s, opad, 128);
  Sha512Update(&s, inner, 48);
  Sha384Final(&s, out48);
  CtMemZero(kblk, 128);
  CtMemZero(ipad, 128);
  CtMemZero(opad, 128);
  CtMemZero(inner, 48);
}

// ---- AES-128 & AES-128-GCM (FIPS 197 + NIST SP 800-38D) ----

U8 g_aes_sbox[256] = {
  0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
  0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
  0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
  0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
  0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
  0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
  0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
  0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
  0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
  0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
  0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
  0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
  0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
  0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
  0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
  0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16
};

U8 g_aes_rcon[10] = {0x01,0x02,0x04,0x08,0x10,0x20,0x40,0x80,0x1b,0x36};

class CAes128 {
  U8 rk[176];
};

U8 AesXtime(U8 x) {
  if (x & 0x80) return (((x << 1) ^ 0x1B) & 0xFF);
  return ((x << 1) & 0xFF);
}

U0 Aes128Init(CAes128 *ctx, U8 *key16) {
  I64 i, j;
  U8 t[4];
  MemCpy(ctx->rk, key16, 16);
  for (i = 4; i < 44; i++) {
    for (j = 0; j < 4; j++) t[j] = ctx->rk[(i - 1) * 4 + j];
    if ((i & 3) == 0) {
      U8 b0 = t[0];
      t[0] = g_aes_sbox[t[1]] ^ g_aes_rcon[(i >> 2) - 1];
      t[1] = g_aes_sbox[t[2]];
      t[2] = g_aes_sbox[t[3]];
      t[3] = g_aes_sbox[b0];
    }
    for (j = 0; j < 4; j++)
      ctx->rk[i * 4 + j] = ctx->rk[(i - 4) * 4 + j] ^ t[j];
  }
}

U0 Aes128EncryptBlock(CAes128 *ctx, U8 *in16, U8 *out16) {
  U8 st[16], t, a0, a1, a2, a3, tmp;
  I64 r, i;
  for (i = 0; i < 16; i++) st[i] = in16[i] ^ ctx->rk[i];
  for (r = 1; r <= 10; r++) {
    for (i = 0; i < 16; i++) st[i] = g_aes_sbox[st[i]];
    // ShiftRows (column-major state)
    t = st[1];  st[1]  = st[5];  st[5]  = st[9];  st[9]  = st[13]; st[13] = t;
    t = st[2];  st[2]  = st[10]; st[10] = t;
    t = st[6];  st[6]  = st[14]; st[14] = t;
    t = st[15]; st[15] = st[11]; st[11] = st[7];  st[7]  = st[3];  st[3]  = t;
    if (r < 10) {
      for (i = 0; i < 16; i += 4) {
        a0 = st[i]; a1 = st[i + 1]; a2 = st[i + 2]; a3 = st[i + 3];
        tmp = a0 ^ a1 ^ a2 ^ a3;
        st[i]     = a0 ^ tmp ^ AesXtime(a0 ^ a1);
        st[i + 1] = a1 ^ tmp ^ AesXtime(a1 ^ a2);
        st[i + 2] = a2 ^ tmp ^ AesXtime(a2 ^ a3);
        st[i + 3] = a3 ^ tmp ^ AesXtime(a3 ^ a0);
      }
    }
    for (i = 0; i < 16; i++) st[i] ^= ctx->rk[r * 16 + i];
  }
  MemCpy(out16, st, 16);
}

U0 GcmMul(U8 *x16, U8 *h16) {
  U64 z0 = 0, z1 = 0, v0 = Be64R(h16), v1 = Be64R(h16 + 8);
  I64 i, j;
  U8 b;
  U64 lsb;
  for (i = 0; i < 16; i++) {
    b = x16[i];
    for (j = 7; j >= 0; j--) {
      if ((b >> j) & 1) { z0 ^= v0; z1 ^= v1; }
      lsb = v1 & 1;
      v1 = (v1 >> 1) | ((v0 & 1) << 63);
      v0 = v0 >> 1;
      if (lsb) v0 ^= 0xE100000000000000;
    }
  }
  Be64W(x16, z0);
  Be64W(x16 + 8, z1);
}

U0 GcmGhash(U8 *h16, U8 *aad, I64 alen, U8 *ct, I64 clen, U8 *out16) {
  I64 off, n, i;
  U8 lenblk[16];
  MemSet(out16, 0, 16);
  off = 0;
  while (off < alen) {
    n = alen - off;
    if (n > 16) n = 16;
    for (i = 0; i < n; i++) out16[i] ^= aad[off + i];
    GcmMul(out16, h16);
    off += n;
  }
  off = 0;
  while (off < clen) {
    n = clen - off;
    if (n > 16) n = 16;
    for (i = 0; i < n; i++) out16[i] ^= ct[off + i];
    GcmMul(out16, h16);
    off += n;
  }
  Be64W(lenblk, alen << 3);
  Be64W(lenblk + 8, clen << 3);
  for (i = 0; i < 16; i++) out16[i] ^= lenblk[i];
  GcmMul(out16, h16);
}

U0 Aes128GcmEncrypt(U8 *key16, U8 *iv12, U8 *aad, I64 alen,
                    U8 *pt, I64 plen, U8 *ct, U8 *tag16) {
  CAes128 aes;
  U8 h[16], j0[16], ctr[16], ks[16], s[16];
  I64 off = 0, n, i;
  U32 c = 2;
  Aes128Init(&aes, key16);
  MemSet(h, 0, 16);
  Aes128EncryptBlock(&aes, h, h);
  MemCpy(j0, iv12, 12);
  Be32W(j0 + 12, 1);
  MemCpy(ctr, j0, 16);
  while (off < plen) {
    Be32W(ctr + 12, c);
    c++;
    Aes128EncryptBlock(&aes, ctr, ks);
    n = plen - off;
    if (n > 16) n = 16;
    for (i = 0; i < n; i++) ct[off + i] = pt[off + i] ^ ks[i];
    off += n;
  }
  GcmGhash(h, aad, alen, ct, plen, s);
  Aes128EncryptBlock(&aes, j0, ks);
  for (i = 0; i < 16; i++) tag16[i] = s[i] ^ ks[i];
}

Bool Aes128GcmDecrypt(U8 *key16, U8 *iv12, U8 *aad, I64 alen,
                      U8 *ct, I64 clen, U8 *tag16, U8 *pt) {
  CAes128 aes;
  U8 h[16], j0[16], ctr[16], ks[16], s[16], calc[16];
  I64 off = 0, n, i;
  U32 c = 2;
  Aes128Init(&aes, key16);
  MemSet(h, 0, 16);
  Aes128EncryptBlock(&aes, h, h);
  MemCpy(j0, iv12, 12);
  Be32W(j0 + 12, 1);
  GcmGhash(h, aad, alen, ct, clen, s);
  Aes128EncryptBlock(&aes, j0, ks);
  for (i = 0; i < 16; i++) calc[i] = s[i] ^ ks[i];
  if (!CtMemEq(calc, tag16, 16)) return FALSE;
  MemCpy(ctr, j0, 16);
  while (off < clen) {
    Be32W(ctr + 12, c);
    c++;
    Aes128EncryptBlock(&aes, ctr, ks);
    n = clen - off;
    if (n > 16) n = 16;
    for (i = 0; i < n; i++) pt[off + i] = ct[off + i] ^ ks[i];
    off += n;
  }
  return TRUE;
}

// ---- ChaCha20-Poly1305 (RFC 8439) ----

U0 ChaChaQR(U32 *x, I64 a, I64 b, I64 c, I64 d) {
  x[a] = ((x[a] + x[b]) & 0xFFFFFFFF); x[d] = RotL32((x[d] ^ x[a]), 16);
  x[c] = ((x[c] + x[d]) & 0xFFFFFFFF); x[b] = RotL32((x[b] ^ x[c]), 12);
  x[a] = ((x[a] + x[b]) & 0xFFFFFFFF); x[d] = RotL32((x[d] ^ x[a]), 8);
  x[c] = ((x[c] + x[d]) & 0xFFFFFFFF); x[b] = RotL32((x[b] ^ x[c]), 7);
}

U0 ChaCha20Block(U8 *key32, U32 counter, U8 *nonce12, U8 *out64) {
  U32 st[16], x[16];
  I64 i;
  st[0] = 0x61707865; st[1] = 0x3320646e; st[2] = 0x79622d32; st[3] = 0x6b206574;
  for (i = 0; i < 8; i++) st[4 + i] = Le32R(key32 + i * 4);
  st[12] = counter;
  st[13] = Le32R(nonce12);
  st[14] = Le32R(nonce12 + 4);
  st[15] = Le32R(nonce12 + 8);
  for (i = 0; i < 16; i++) x[i] = st[i];
  for (i = 0; i < 10; i++) {
    ChaChaQR(x, 0, 4, 8, 12); ChaChaQR(x, 1, 5, 9, 13);
    ChaChaQR(x, 2, 6, 10, 14); ChaChaQR(x, 3, 7, 11, 15);
    ChaChaQR(x, 0, 5, 10, 15); ChaChaQR(x, 1, 6, 11, 12);
    ChaChaQR(x, 2, 7, 8, 13);  ChaChaQR(x, 3, 4, 9, 14);
  }
  for (i = 0; i < 16; i++)
    Le32W(out64 + i * 4, (x[i] + st[i]) & 0xFFFFFFFF);
}

U0 ChaCha20Xor(U8 *key32, U32 counter, U8 *nonce12, U8 *in, U8 *out, I64 len) {
  U8 ks[64];
  I64 off = 0, n, i;
  while (off < len) {
    ChaCha20Block(key32, counter, nonce12, ks);
    counter++;
    n = len - off;
    if (n > 64) n = 64;
    for (i = 0; i < n; i++) out[off + i] = in[off + i] ^ ks[i];
    off += n;
  }
}

// Poly1305 (radix 2^26)
class CPoly1305 {
  U64 r[5], h[5], pad[4];
  U8 buf[16];
  I64 used;
};

U0 Poly1305Init(CPoly1305 *p, U8 *key32) {
  U64 t0 = Le32R(key32), t1 = Le32R(key32 + 4), t2 = Le32R(key32 + 8), t3 = Le32R(key32 + 12);
  p->r[0] =  t0 & 0x3FFFFFF;
  p->r[1] = ((t0 >> 26) | (t1 << 6))  & 0x3FFFF03;
  p->r[2] = ((t1 >> 20) | (t2 << 12)) & 0x3FFC0FF;
  p->r[3] = ((t2 >> 14) | (t3 << 18)) & 0x3F03FFF;
  p->r[4] =  (t3 >> 8)                & 0x00FFFFF;
  p->h[0] = 0; p->h[1] = 0; p->h[2] = 0; p->h[3] = 0; p->h[4] = 0;
  p->pad[0] = Le32R(key32 + 16);
  p->pad[1] = Le32R(key32 + 20);
  p->pad[2] = Le32R(key32 + 24);
  p->pad[3] = Le32R(key32 + 28);
  p->used = 0;
}

U0 Poly1305Block(CPoly1305 *p, U8 *m, I64 hibit) {
  U64 r0 = p->r[0], r1 = p->r[1], r2 = p->r[2], r3 = p->r[3], r4 = p->r[4];
  U64 s1 = r1 * 5, s2 = r2 * 5, s3 = r3 * 5, s4 = r4 * 5;
  U64 h0 = p->h[0], h1 = p->h[1], h2 = p->h[2], h3 = p->h[3], h4 = p->h[4];
  U64 d0, d1, d2, d3, d4, c;
  h0 += (Le32R(m)) & 0x3FFFFFF;
  h1 += ((Le32R(m + 3)) >> 2) & 0x3FFFFFF;
  h2 += ((Le32R(m + 6)) >> 4) & 0x3FFFFFF;
  h3 += ((Le32R(m + 9)) >> 6) & 0x3FFFFFF;
  h4 += ((Le32R(m + 12)) >> 8) | (hibit << 24);
  d0 = h0*r0 + h1*s4 + h2*s3 + h3*s2 + h4*s1;
  d1 = h0*r1 + h1*r0 + h2*s4 + h3*s3 + h4*s2;
  d2 = h0*r2 + h1*r1 + h2*r0 + h3*s4 + h4*s3;
  d3 = h0*r3 + h1*r2 + h2*r1 + h3*r0 + h4*s4;
  d4 = h0*r4 + h1*r3 + h2*r2 + h3*r1 + h4*r0;
  c = d0 >> 26; h0 = d0 & 0x3FFFFFF;
  d1 += c; c = d1 >> 26; h1 = d1 & 0x3FFFFFF;
  d2 += c; c = d2 >> 26; h2 = d2 & 0x3FFFFFF;
  d3 += c; c = d3 >> 26; h3 = d3 & 0x3FFFFFF;
  d4 += c; c = d4 >> 26; h4 = d4 & 0x3FFFFFF;
  h0 += c * 5; c = h0 >> 26; h0 &= 0x3FFFFFF;
  h1 += c;
  p->h[0] = h0; p->h[1] = h1; p->h[2] = h2; p->h[3] = h3; p->h[4] = h4;
}

U0 Poly1305Update(CPoly1305 *p, U8 *data, I64 len) {
  I64 off = 0, take;
  if (p->used > 0) {
    take = 16 - p->used;
    if (take > len) take = len;
    MemCpy(p->buf + p->used, data, take);
    p->used += take; off += take;
    if (p->used == 16) { Poly1305Block(p, p->buf, 1); p->used = 0; }
  }
  while (len - off >= 16) { Poly1305Block(p, data + off, 1); off += 16; }
  if (len - off > 0) {
    MemCpy(p->buf, data + off, len - off);
    p->used = len - off;
  }
}

U0 Poly1305Final(CPoly1305 *p, U8 *tag16) {
  U64 h0, h1, h2, h3, h4, c, g0, g1, g2, g3, g4, mask, f;
  if (p->used > 0) {
    p->buf[p->used++] = 1;
    while (p->used < 16) p->buf[p->used++] = 0;
    Poly1305Block(p, p->buf, 0);
  }
  h0 = p->h[0]; h1 = p->h[1]; h2 = p->h[2]; h3 = p->h[3]; h4 = p->h[4];
  c = h1 >> 26; h1 &= 0x3FFFFFF;
  h2 += c; c = h2 >> 26; h2 &= 0x3FFFFFF;
  h3 += c; c = h3 >> 26; h3 &= 0x3FFFFFF;
  h4 += c; c = h4 >> 26; h4 &= 0x3FFFFFF;
  h0 += c * 5; c = h0 >> 26; h0 &= 0x3FFFFFF;
  h1 += c;
  g0 = h0 + 5; c = g0 >> 26; g0 &= 0x3FFFFFF;
  g1 = h1 + c; c = g1 >> 26; g1 &= 0x3FFFFFF;
  g2 = h2 + c; c = g2 >> 26; g2 &= 0x3FFFFFF;
  g3 = h3 + c; c = g3 >> 26; g3 &= 0x3FFFFFF;
  g4 = (h4 + c) - (1 << 26);
  mask = (g4 >> 63) - 1;
  g0 &= mask; g1 &= mask; g2 &= mask; g3 &= mask; g4 &= mask;
  mask = ~mask;
  h0 = (h0 & mask) | g0; h1 = (h1 & mask) | g1;
  h2 = (h2 & mask) | g2; h3 = (h3 & mask) | g3; h4 = (h4 & mask) | g4;
  h0 = (h0 | (h1 << 26)) & 0xFFFFFFFF;
  h1 = ((h1 >> 6) | (h2 << 20)) & 0xFFFFFFFF;
  h2 = ((h2 >> 12) | (h3 << 14)) & 0xFFFFFFFF;
  h3 = ((h3 >> 18) | (h4 << 8)) & 0xFFFFFFFF;
  f = h0 + p->pad[0]; h0 = f & 0xFFFFFFFF;
  f = h1 + p->pad[1] + (f >> 32); h1 = f & 0xFFFFFFFF;
  f = h2 + p->pad[2] + (f >> 32); h2 = f & 0xFFFFFFFF;
  f = h3 + p->pad[3] + (f >> 32); h3 = f & 0xFFFFFFFF;
  Le32W(tag16, h0); Le32W(tag16 + 4, h1);
  Le32W(tag16 + 8, h2); Le32W(tag16 + 12, h3);
}

U0 ChaCha20Poly1305Tag(U8 *key32, U8 *nonce12, U8 *aad, I64 alen,
                       U8 *ct, I64 clen, U8 *tag16) {
  U8 otk[64], zeros[16], lens[16];
  CPoly1305 poly;
  I64 pad;
  MemSet(zeros, 0, 16);
  ChaCha20Block(key32, 0, nonce12, otk);
  Poly1305Init(&poly, otk);
  if (alen > 0) Poly1305Update(&poly, aad, alen);
  pad = (16 - (alen & 15)) & 15;
  if (pad > 0) Poly1305Update(&poly, zeros, pad);
  if (clen > 0) Poly1305Update(&poly, ct, clen);
  pad = (16 - (clen & 15)) & 15;
  if (pad > 0) Poly1305Update(&poly, zeros, pad);
  Le64W(lens, alen);
  Le64W(lens + 8, clen);
  Poly1305Update(&poly, lens, 16);
  Poly1305Final(&poly, tag16);
}

U0 ChaCha20Poly1305Encrypt(U8 *key32, U8 *nonce12, U8 *aad, I64 alen,
                           U8 *pt, I64 plen, U8 *ct, U8 *tag16) {
  ChaCha20Xor(key32, 1, nonce12, pt, ct, plen);
  ChaCha20Poly1305Tag(key32, nonce12, aad, alen, ct, plen, tag16);
}

Bool ChaCha20Poly1305Decrypt(U8 *key32, U8 *nonce12, U8 *aad, I64 alen,
                             U8 *ct, I64 clen, U8 *tag16, U8 *pt) {
  U8 calc[16];
  ChaCha20Poly1305Tag(key32, nonce12, aad, alen, ct, clen, calc);
  if (!CtMemEq(calc, tag16, 16)) return FALSE;
  ChaCha20Xor(key32, 1, nonce12, ct, pt, clen);
  return TRUE;
}

// ---- Curve25519 Field Arithmetic (GF(2^255 - 19), 16x16-bit I64 limbs) ----
// Shared by X25519 (RFC 7748) and Ed25519 (RFC 8032). TweetNaCl algorithm.

U0 GfCar(I64 *o) {
  I64 i, c;
  for (i = 0; i < 16; i++) {
    o[i] += 65536;
    c = o[i] >> 16;
    if (i < 15) o[i + 1] += c - 1;
    else o[0] += (c - 1) * 38;
    o[i] -= c << 16;
  }
}

U0 GfSel(I64 *p, I64 *q, I64 b) {
  I64 i, t, c = ~(b - 1);
  for (i = 0; i < 16; i++) {
    t = c & (p[i] ^ q[i]);
    p[i] ^= t;
    q[i] ^= t;
  }
}

U0 GfPack(U8 *o, I64 *n) {
  I64 i, j, b;
  I64 m[16], t[16];
  for (i = 0; i < 16; i++) t[i] = n[i];
  GfCar(t); GfCar(t); GfCar(t);
  for (j = 0; j < 2; j++) {
    m[0] = t[0] - 0xFFED;
    for (i = 1; i < 15; i++) {
      m[i] = t[i] - 0xFFFF - ((m[i - 1] >> 16) & 1);
      m[i - 1] &= 0xFFFF;
    }
    m[15] = t[15] - 0x7FFF - ((m[14] >> 16) & 1);
    b = (m[15] >> 16) & 1;
    m[14] &= 0xFFFF;
    GfSel(t, m, 1 - b);
  }
  for (i = 0; i < 16; i++) {
    o[2 * i]     = (t[i] & 0xFF);
    o[2 * i + 1] = ((t[i] >> 8) & 0xFF);
  }
}

U0 GfUnpack(I64 *o, U8 *n) {
  I64 i;
  for (i = 0; i < 16; i++)
    o[i] = n[2 * i] + (n[2 * i + 1] << 8);
  o[15] &= 0x7FFF;
}

U0 GfAdd(I64 *o, I64 *a, I64 *b) {
  I64 i;
  for (i = 0; i < 16; i++) o[i] = a[i] + b[i];
}
U0 GfSub(I64 *o, I64 *a, I64 *b) {
  I64 i;
  for (i = 0; i < 16; i++) o[i] = a[i] - b[i];
}
U0 GfMul(I64 *o, I64 *a, I64 *b) {
  I64 i, j, t[31];
  for (i = 0; i < 31; i++) t[i] = 0;
  for (i = 0; i < 16; i++)
    for (j = 0; j < 16; j++)
      t[i + j] += a[i] * b[j];
  for (i = 0; i < 15; i++) t[i] += 38 * t[i + 16];
  for (i = 0; i < 16; i++) o[i] = t[i];
  GfCar(o); GfCar(o);
}
U0 GfSq(I64 *o, I64 *a) { GfMul(o, a, a); }
U0 GfInv(I64 *o, I64 *in) {
  I64 c[16], i;
  for (i = 0; i < 16; i++) c[i] = in[i];
  for (i = 253; i >= 0; i--) {
    GfSq(c, c);
    if (i != 2 && i != 4) GfMul(c, c, in);
  }
  for (i = 0; i < 16; i++) o[i] = c[i];
}

// ---- X25519 (RFC 7748) ----

U0 X25519(U8 *out32, U8 *scalar32, U8 *point32) {
  U8 z[32];
  I64 x[80], a[16], b[16], c[16], d[16], e[16], f[16], t121665[16];
  I64 i, r;
  MemCpy(z, scalar32, 32);
  z[31] = ((z[31] & 127) | 64);
  z[0] &= 248;
  GfUnpack(x, point32);
  for (i = 0; i < 16; i++) {
    b[i] = x[i];
    d[i] = a[i] = c[i] = 0;
    t121665[i] = 0;
  }
  a[0] = d[0] = 1;
  t121665[0] = 0xDB41; t121665[1] = 1;
  for (i = 254; i >= 0; i--) {
    r = (z[i >> 3] >> (i & 7)) & 1;
    GfSel(a, b, r); GfSel(c, d, r);
    GfAdd(e, a, c); GfSub(a, a, c);
    GfAdd(c, b, d); GfSub(b, b, d);
    GfSq(d, e);     GfSq(f, a);
    GfMul(a, c, a); GfMul(c, b, e);
    GfAdd(e, a, c); GfSub(a, a, c);
    GfSq(b, a);     GfSub(c, d, f);
    GfMul(a, c, t121665);
    GfAdd(a, a, d); GfMul(c, c, a);
    GfMul(a, d, f); GfMul(d, b, x);
    GfSq(b, e);
    GfSel(a, b, r); GfSel(c, d, r);
  }
  for (i = 0; i < 16; i++) {
    x[i + 16] = a[i]; x[i + 32] = c[i];
    x[i + 48] = b[i]; x[i + 64] = d[i];
  }
  GfInv(x + 32, x + 32);
  GfMul(x + 16, x + 16, x + 32);
  GfPack(out32, x + 16);
}

U0 X25519Base(U8 *pub32, U8 *priv32) {
  U8 base[32];
  MemSet(base, 0, 32);
  base[0] = 9;
  X25519(pub32, priv32, base);
}

// ---- Ed25519 (RFC 8032) ----

I64 g_ed_d[16] = {
  0x78a3,0x1359,0x4dca,0x75eb,0xd8ab,0x4141,0x0a4d,0x0070,
  0xe898,0x7779,0x4079,0x8cc7,0xfe73,0x2b6f,0x6cee,0x5203
};
I64 g_ed_d2[16] = {
  0xf159,0x26b2,0x9b94,0xebd6,0xb156,0x8283,0x149a,0x00e0,
  0xd130,0xeef3,0x80f2,0x198e,0xfce7,0x56df,0xd9dc,0x2406
};
I64 g_ed_x[16] = {
  0xd51a,0x8f25,0x2d60,0xc956,0xa7b2,0x9525,0xc760,0x692c,
  0xdc5c,0xfdd6,0xe231,0xc0a4,0x53fe,0xcd6e,0x36d3,0x2169
};
I64 g_ed_y[16] = {
  0x6658,0x6666,0x6666,0x6666,0x6666,0x6666,0x6666,0x6666,
  0x6666,0x6666,0x6666,0x6666,0x6666,0x6666,0x6666,0x6666
};
I64 g_ed_L[32] = {
  0xed,0xd3,0xf5,0x5c,0x1a,0x63,0x12,0x58,0xd6,0x9c,0xf7,0xa2,0xde,0xf9,0xde,0x14,
  0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0x10
};

U0 EdAdd(I64 *p, I64 *q) {
  // p, q are 4*16 = 64 I64s (X, Y, Z, T)
  I64 a[16], b[16], c[16], d[16], t[16], e[16], f[16], g[16], h[16];
  GfSub(a, p + 16, p);
  GfSub(t, q + 16, q);
  GfMul(a, a, t);
  GfAdd(b, p, p + 16);
  GfAdd(t, q, q + 16);
  GfMul(b, b, t);
  GfMul(c, p + 48, q + 48);
  GfMul(c, c, g_ed_d2);
  GfMul(d, p + 32, q + 32);
  GfAdd(d, d, d);
  GfSub(e, b, a);
  GfSub(f, d, c);
  GfAdd(g, d, c);
  GfAdd(h, b, a);
  GfMul(p, e, f);
  GfMul(p + 16, h, g);
  GfMul(p + 32, g, f);
  GfMul(p + 48, e, h);
}

U0 EdCSwap(I64 *p, I64 *q, I64 b) {
  I64 i;
  for (i = 0; i < 4; i++) GfSel(p + i * 16, q + i * 16, b);
}

U0 EdScalarMult(I64 *p, I64 *q, U8 *s32) {
  I64 i, b;
  MemSet(p, 0, 64 * sizeof(I64));
  p[16] = 1; p[32] = 1;
  for (i = 255; i >= 0; i--) {
    b = (s32[i >> 3] >> (i & 7)) & 1;
    EdCSwap(p, q, b);
    EdAdd(q, p);
    EdAdd(p, p);
    EdCSwap(p, q, b);
  }
}

U0 EdScalarBase(I64 *p, U8 *s32) {
  I64 q[64];
  MemSet(q, 0, 64 * sizeof(I64));
  MemCpy(q, g_ed_x, 16 * sizeof(I64));
  MemCpy(q + 16, g_ed_y, 16 * sizeof(I64));
  q[32] = 1;
  GfMul(q + 48, g_ed_x, g_ed_y);
  EdScalarMult(p, q, s32);
}

U0 EdPackPoint(U8 *r32, I64 *p) {
  I64 tx[16], ty[16], zi[16];
  U8 px[32];
  GfInv(zi, p + 32);
  GfMul(tx, p, zi);
  GfMul(ty, p + 16, zi);
  GfPack(r32, ty);
  GfPack(px, tx);
  r32[31] ^= ((px[0] & 1) << 7);
}

U0 EdModL(U8 *r32, I64 *x64) {
  I64 carry, i, j;
  for (i = 63; i >= 32; i--) {
    carry = 0;
    for (j = i - 32; j < i - 12; j++) {
      x64[j] += carry - 16 * x64[i] * g_ed_L[j - (i - 32)];
      carry = (x64[j] + 128) >> 8;
      x64[j] -= carry << 8;
    }
    x64[j] += carry;
    x64[i] = 0;
  }
  carry = 0;
  for (j = 0; j < 32; j++) {
    x64[j] += carry - (x64[31] >> 4) * g_ed_L[j];
    carry = x64[j] >> 8;
    x64[j] &= 255;
  }
  for (j = 0; j < 32; j++) x64[j] -= carry * g_ed_L[j];
  for (i = 0; i < 32; i++) {
    x64[i + 1] += x64[i] >> 8;
    r32[i] = (x64[i] & 255);
  }
}

U0 EdReduce(U8 *r64) {
  I64 x[64], i;
  for (i = 0; i < 64; i++) x[i] = r64[i];
  EdModL(r64, x);
}

U0 Ed25519KeyPair(U8 *seed32, U8 *pub32) {
  U8 d[64];
  I64 p[64];
  Sha512(seed32, 32, d);
  d[0] &= 248;
  d[31] &= 127;
  d[31] |= 64;
  EdScalarBase(p, d);
  EdPackPoint(pub32, p);
}

U0 Ed25519Sign(U8 *seed32, U8 *pub32, U8 *msg, I64 mlen, U8 *sig64) {
  U8 d[64], r[64], hram[64];
  I64 p[64], x[64], i, j;
  CSha512 sh;
  Sha512(seed32, 32, d);
  d[0] &= 248;
  d[31] &= 127;
  d[31] |= 64;

  // r = SHA512(d[32..63] || msg) mod L
  Sha512Init(&sh);
  Sha512Update(&sh, d + 32, 32);
  if (mlen > 0) Sha512Update(&sh, msg, mlen);
  Sha512Final(&sh, r);
  EdReduce(r);
  EdScalarBase(p, r);
  EdPackPoint(sig64, p);

  // hram = SHA512(R || pub || msg) mod L
  Sha512Init(&sh);
  Sha512Update(&sh, sig64, 32);
  Sha512Update(&sh, pub32, 32);
  if (mlen > 0) Sha512Update(&sh, msg, mlen);
  Sha512Final(&sh, hram);
  EdReduce(hram);

  // S = (r + hram * a) mod L
  MemSet(x, 0, 64 * sizeof(I64));
  for (i = 0; i < 32; i++) x[i] = r[i];
  for (i = 0; i < 32; i++)
    for (j = 0; j < 32; j++)
      x[i + j] += hram[i] * d[j];
  EdModL(sig64 + 32, x);
}

// ---- Minimal Self-Signed X.509v3 Ed25519 Certificate DER Builder ----
// Generates a valid RFC 5280 / RFC 8410 DER certificate for CN=localhost
// with SAN DNS:localhost + IP:127.0.0.1 + IP:::1 signed with Ed25519.

I64 DerLenEncode(U8 *out, I64 len) {
  if (len < 128) { out[0] = len; return 1; }
  if (len < 256) { out[0] = 0x81; out[1] = len; return 2; }
  out[0] = 0x82; out[1] = ((len >> 8) & 0xFF); out[2] = (len & 0xFF);
  return 3;
}

I64 DerWrap(U8 tag, U8 *body, I64 blen, U8 *out) {
  I64 h;
  out[0] = tag;
  h = DerLenEncode(out + 1, blen);
  MemCpy(out + 1 + h, body, blen);
  return 1 + h + blen;
}

// Static DER fragments for X509GenSelfSignedEd25519 (file-scope for HolyC):
U8 g_x509_ver[5] = {0xA0,0x03,0x02,0x01,0x02};
U8 g_x509_alg[7] = {0x30,0x05,0x06,0x03,0x2B,0x65,0x70};
U8 g_x509_name[22] = {0x30,0x14,0x31,0x12,0x30,0x10,0x06,0x03,0x55,0x04,0x03,
                      0x0C,0x09,'l','o','c','a','l','h','o','s','t'};
U8 g_x509_valid[32] = {0x30,0x1E,
                       0x17,0x0D,'2','4','0','1','0','1','0','0','0','0','0','0','Z',
                       0x17,0x0D,'3','6','1','2','3','1','2','3','5','9','5','9','Z'};
// [3] EXPLICIT SEQUENCE { BasicConstraints CA:TRUE, SAN: DNS:localhost, IP:127.0.0.1, IP:::1 }
U8 g_x509_exts[64] = {
  0xA3,0x3E, 0x30,0x3C,
    // BasicConstraints (2.5.29.19): CA=TRUE (14B)
    0x30,0x0C, 0x06,0x03,0x55,0x1D,0x13, 0x04,0x05, 0x30,0x03,0x01,0x01,0xFF,
    // SubjectAltName (2.5.29.17): DNS "localhost" + IP 127.0.0.1 + IP ::1 (46B)
    0x30,0x2C, 0x06,0x03,0x55,0x1D,0x11, 0x04,0x25, 0x30,0x23,
      0x82,0x09,'l','o','c','a','l','h','o','s','t',
      0x87,0x04, 127,0,0,1,
      0x87,0x10, 0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,1
};

I64 X509GenSelfSignedEd25519(U8 *seed32, U8 *pub32, U8 *der_out, I64 cap) {
  U8 tbs[512], b1[512], b2[512], sig[64], bitstr[65], ser[10], spki[44];
  I64 tp = 0, p1, p2, tbs_len, full_len;
  if (cap < 512) return -1;
  ser[0] = 0x02; ser[1] = 0x08;
  CSPRNG(ser + 2, 8);
  ser[2] = (ser[2] & 0x7F) | 0x01;

  // Build SPKI: SEQUENCE { alg(7B), BIT STRING (0 unused + 32B pub) }
  spki[0] = 0x30; spki[1] = 0x2A;
  MemCpy(spki + 2, g_x509_alg, 7);
  spki[9] = 0x03; spki[10] = 0x21; spki[11] = 0x00;
  MemCpy(spki + 12, pub32, 32);

  // Build TBSCertificate body (206B)
  MemCpy(b1 + tp, g_x509_ver, 5);    tp += 5;
  MemCpy(b1 + tp, ser, 10);          tp += 10;
  MemCpy(b1 + tp, g_x509_alg, 7);    tp += 7;
  MemCpy(b1 + tp, g_x509_name, 22);  tp += 22;
  MemCpy(b1 + tp, g_x509_valid, 32); tp += 32;
  MemCpy(b1 + tp, g_x509_name, 22);  tp += 22;
  MemCpy(b1 + tp, spki, 44);         tp += 44;
  MemCpy(b1 + tp, g_x509_exts, 64);  tp += 64;

  tbs_len = DerWrap(0x30, b1, tp, tbs);
  Ed25519Sign(seed32, pub32, tbs, tbs_len, sig);

  p1 = 0;
  MemCpy(b2 + p1, tbs, tbs_len); p1 += tbs_len;
  MemCpy(b2 + p1, g_x509_alg, 7); p1 += 7;
  bitstr[0] = 0x00;
  MemCpy(bitstr + 1, sig, 64);
  p2 = DerWrap(0x03, bitstr, 65, b2 + p1);
  p1 += p2;

  full_len = DerWrap(0x30, b2, p1, der_out);
  return full_len;
}

// ---- NIST P-256 (secp256r1) ECDSA Signing & X.509v3 Certificate Builder ----
// Uses 16x16-bit limbs (U64[16]) for overflow-free 64-bit arithmetic in HolyC.
// Provides universal TLS 1.3 compatibility (OpenSSL, LibreSSL/OpenBSD, Schannel, etc.).

// Curve constants in big-endian 32-byte form (converted to 16-bit LE limbs at init)
U8 g_p256_p_be[32] = {
  0xFF,0xFF,0xFF,0xFF,0x00,0x00,0x00,0x01,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
  0x00,0x00,0x00,0x00,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF
};
U8 g_p256_n_be[32] = {
  0xFF,0xFF,0xFF,0xFF,0x00,0x00,0x00,0x00,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,
  0xBC,0xE6,0xFA,0xAD,0xA7,0x17,0x9E,0x84,0xF3,0xB9,0xCA,0xC2,0xFC,0x63,0x25,0x51
};
U8 g_p256_gx_be[32] = {
  0x6B,0x17,0xD1,0xF2,0xE1,0x2C,0x42,0x47,0xF8,0xBC,0xE6,0xE5,0x63,0xA4,0x40,0xF2,
  0x77,0x03,0x7D,0x81,0x2D,0xEB,0x33,0xA0,0xF4,0xA1,0x39,0x45,0xD8,0x98,0xC2,0x96
};
U8 g_p256_gy_be[32] = {
  0x4F,0xE3,0x42,0xE2,0xFE,0x1A,0x7F,0x9B,0x8E,0xE7,0xEB,0x4A,0x7C,0x0F,0x9E,0x16,
  0x2B,0xCE,0x33,0x57,0x6B,0x31,0x5E,0xCE,0xCB,0xB6,0x40,0x68,0x37,0xBF,0x51,0xF5
};

U64 g_p256_p[16], g_p256_n[16], g_p256_gx[16], g_p256_gy[16];
Bool g_p256_ready = FALSE;

U0 P256FromBe(U64 *o, U8 *b32) {
  I64 i;
  U64 hi, lo;
  for (i = 0; i < 16; i++) {
    hi = b32[30 - 2 * i];
    lo = b32[31 - 2 * i];
    o[i] = (hi << 8) | lo;
  }
}

U0 P256ToBe(U8 *b32, U64 *a) {
  I64 i;
  for (i = 0; i < 16; i++) {
    b32[30 - 2 * i] = (a[i] >> 8) & 0xFF;
    b32[31 - 2 * i] = a[i] & 0xFF;
  }
}

U0 P256Init() {
  if (g_p256_ready) return;
  P256FromBe(g_p256_p, g_p256_p_be);
  P256FromBe(g_p256_n, g_p256_n_be);
  P256FromBe(g_p256_gx, g_p256_gx_be);
  P256FromBe(g_p256_gy, g_p256_gy_be);
  g_p256_ready = TRUE;
}

Bool P256IsZero(U64 *a) {
  I64 i;
  for (i = 0; i < 16; i++) if (a[i]) return FALSE;
  return TRUE;
}

I64 P256Cmp(U64 *a, U64 *b) {
  I64 i;
  for (i = 15; i >= 0; i--) {
    if (a[i] < b[i]) return -1;
    if (a[i] > b[i]) return 1;
  }
  return 0;
}

U0 P256SubRaw(U64 *o, U64 *a, U64 *b) {
  I64 i;
  I64 borrow = 0, d;
  for (i = 0; i < 16; i++) {
    d = a[i] - b[i] - borrow;
    if (d < 0) { d += 65536; borrow = 1; }
    else borrow = 0;
    o[i] = d;
  }
}

U0 P256AddMod(U64 *o, U64 *a, U64 *b, U64 *m) {
  I64 i;
  U64 c = 0, s;
  for (i = 0; i < 16; i++) {
    s = a[i] + b[i] + c;
    o[i] = s & 0xFFFF;
    c = s >> 16;
  }
  if (c || P256Cmp(o, m) >= 0) P256SubRaw(o, o, m);
}

U0 P256SubMod(U64 *o, U64 *a, U64 *b, U64 *m) {
  I64 i;
  I64 borrow = 0, d;
  U64 c = 0, s;
  for (i = 0; i < 16; i++) {
    d = a[i] - b[i] - borrow;
    if (d < 0) { d += 65536; borrow = 1; }
    else borrow = 0;
    o[i] = d;
  }
  if (borrow) {
    for (i = 0; i < 16; i++) {
      s = o[i] + m[i] + c;
      o[i] = s & 0xFFFF;
      c = s >> 16;
    }
  }
}

// General 256-bit modular multiplication mod m (works for both p and n)
U0 P256MulMod(U64 *o, U64 *a, U64 *b, U64 *m) {
  U64 t[32], r[16], c, s;
  I64 i, j, bit;
  MemSet(t, 0, 32 * sizeof(U64));
  for (i = 0; i < 16; i++) {
    for (j = 0; j < 16; j++)
      t[i + j] += a[i] * b[j];
  }
  c = 0;
  for (i = 0; i < 32; i++) {
    s = t[i] + c;
    t[i] = s & 0xFFFF;
    c = s >> 16;
  }
  // Exact 512-bit -> 256-bit reduction mod m
  MemSet(r, 0, 16 * sizeof(U64));
  for (i = 31; i >= 0; i--) {
    for (bit = 15; bit >= 0; bit--) {
      c = (t[i] >> bit) & 1;
      for (j = 0; j < 16; j++) {
        s = (r[j] << 1) | c;
        r[j] = s & 0xFFFF;
        c = s >> 16;
      }
      if (c || P256Cmp(r, m) >= 0) P256SubRaw(r, r, m);
    }
  }
  MemCpy(o, r, 16 * sizeof(U64));
}

// Modular inverse via Fermat's Little Theorem: a^(m - 2) mod m (m prime)
U0 P256InvMod(U64 *o, U64 *a, U64 *m) {
  U64 exp[16], two[16], base[16], res[16];
  I64 i, bit;
  MemSet(two, 0, 16 * sizeof(U64));
  two[0] = 2;
  P256SubRaw(exp, m, two);
  MemCpy(base, a, 16 * sizeof(U64));
  MemSet(res, 0, 16 * sizeof(U64));
  res[0] = 1;
  for (i = 0; i < 16; i++) {
    for (bit = 0; bit < 16; bit++) {
      if ((exp[i] >> bit) & 1) P256MulMod(res, res, base, m);
      P256MulMod(base, base, base, m);
    }
  }
  MemCpy(o, res, 16 * sizeof(U64));
}

class CP256Pt {
  U64 x[16], y[16], z[16];
  Bool is_inf;
};

// Jacobian point doubling for a = -3 (EFD dbl-2001-b)
U0 P256Double(CP256Pt *r, CP256Pt *p) {
  U64 delta[16], gamma[16], beta[16], alpha[16], t1[16], t2[16], t3[16];
  if (p->is_inf || P256IsZero(p->y)) { r->is_inf = TRUE; return; }
  P256MulMod(delta, p->z, p->z, g_p256_p);
  P256MulMod(gamma, p->y, p->y, g_p256_p);
  P256MulMod(beta, p->x, gamma, g_p256_p);
  // alpha = 3 * (X - delta) * (X + delta)
  P256SubMod(t1, p->x, delta, g_p256_p);
  P256AddMod(t2, p->x, delta, g_p256_p);
  P256MulMod(t3, t1, t2, g_p256_p);
  P256AddMod(alpha, t3, t3, g_p256_p);
  P256AddMod(alpha, alpha, t3, g_p256_p);
  // X3 = alpha^2 - 8*beta
  P256MulMod(t1, alpha, alpha, g_p256_p);
  P256AddMod(t2, beta, beta, g_p256_p);
  P256AddMod(t2, t2, t2, g_p256_p); // 4*beta
  P256AddMod(t3, t2, t2, g_p256_p); // 8*beta
  P256SubMod(r->x, t1, t3, g_p256_p);
  // Z3 = (Y + Z)^2 - gamma - delta
  P256AddMod(t1, p->y, p->z, g_p256_p);
  P256MulMod(t1, t1, t1, g_p256_p);
  P256SubMod(t1, t1, gamma, g_p256_p);
  P256SubMod(r->z, t1, delta, g_p256_p);
  // Y3 = alpha * (4*beta - X3) - 8*gamma^2
  P256SubMod(t1, t2, r->x, g_p256_p);
  P256MulMod(t1, alpha, t1, g_p256_p);
  P256MulMod(t3, gamma, gamma, g_p256_p);
  P256AddMod(t3, t3, t3, g_p256_p);
  P256AddMod(t3, t3, t3, g_p256_p);
  P256AddMod(t3, t3, t3, g_p256_p);
  P256SubMod(r->y, t1, t3, g_p256_p);
  r->is_inf = FALSE;
}

// Jacobian point addition (handles infinity and P == Q)
U0 P256Add(CP256Pt *r, CP256Pt *p, CP256Pt *q) {
  U64 z1z1[16], z2z2[16], u1[16], u2[16], s1[16], s2[16];
  U64 h[16], hh[16], hhh[16], rr[16], v[16], t1[16], t2[16];
  if (p->is_inf) { MemCpy(r, q, sizeof(CP256Pt)); return; }
  if (q->is_inf) { MemCpy(r, p, sizeof(CP256Pt)); return; }
  P256MulMod(z1z1, p->z, p->z, g_p256_p);
  P256MulMod(z2z2, q->z, q->z, g_p256_p);
  P256MulMod(u1, p->x, z2z2, g_p256_p);
  P256MulMod(u2, q->x, z1z1, g_p256_p);
  P256MulMod(t1, q->z, z2z2, g_p256_p);
  P256MulMod(s1, p->y, t1, g_p256_p);
  P256MulMod(t2, p->z, z1z1, g_p256_p);
  P256MulMod(s2, q->y, t2, g_p256_p);
  if (P256Cmp(u1, u2) == 0) {
    if (P256Cmp(s1, s2) == 0) { P256Double(r, p); return; }
    r->is_inf = TRUE;
    return;
  }
  P256SubMod(h, u2, u1, g_p256_p);
  P256SubMod(rr, s2, s1, g_p256_p);
  P256MulMod(hh, h, h, g_p256_p);
  P256MulMod(hhh, h, hh, g_p256_p);
  P256MulMod(v, u1, hh, g_p256_p);
  // X3 = rr^2 - hhh - 2*v
  P256MulMod(t1, rr, rr, g_p256_p);
  P256SubMod(t1, t1, hhh, g_p256_p);
  P256AddMod(t2, v, v, g_p256_p);
  P256SubMod(r->x, t1, t2, g_p256_p);
  // Y3 = rr*(v - X3) - s1*hhh
  P256SubMod(t1, v, r->x, g_p256_p);
  P256MulMod(t1, rr, t1, g_p256_p);
  P256MulMod(t2, s1, hhh, g_p256_p);
  P256SubMod(r->y, t1, t2, g_p256_p);
  // Z3 = h * Z1 * Z2
  P256MulMod(t1, p->z, q->z, g_p256_p);
  P256MulMod(r->z, t1, h, g_p256_p);
  r->is_inf = FALSE;
}

U0 P256ScalarBase(U64 *ax, U64 *ay, U64 *k) {
  CP256Pt acc, g, tmp;
  U64 zinv[16], zinv2[16], zinv3[16];
  I64 i, bit;
  P256Init;
  MemSet(&acc, 0, sizeof(CP256Pt)); acc.is_inf = TRUE;
  MemSet(&g, 0, sizeof(CP256Pt));
  MemCpy(g.x, g_p256_gx, 16 * sizeof(U64));
  MemCpy(g.y, g_p256_gy, 16 * sizeof(U64));
  g.z[0] = 1;
  for (i = 15; i >= 0; i--) {
    for (bit = 15; bit >= 0; bit--) {
      P256Double(&tmp, &acc);
      MemCpy(&acc, &tmp, sizeof(CP256Pt));
      if ((k[i] >> bit) & 1) {
        P256Add(&tmp, &acc, &g);
        MemCpy(&acc, &tmp, sizeof(CP256Pt));
      }
    }
  }
  P256InvMod(zinv, acc.z, g_p256_p);
  P256MulMod(zinv2, zinv, zinv, g_p256_p);
  P256MulMod(zinv3, zinv2, zinv, g_p256_p);
  P256MulMod(ax, acc.x, zinv2, g_p256_p);
  P256MulMod(ay, acc.y, zinv3, g_p256_p);
}

U0 EcdsaP256KeyGen(U8 *priv32, U8 *pub65) {
  U64 d[16], px[16], py[16];
  P256Init;
  while (TRUE) {
    CSPRNG(priv32, 32);
    P256FromBe(d, priv32);
    if (!P256IsZero(d) && P256Cmp(d, g_p256_n) < 0) break;
  }
  P256ScalarBase(px, py, d);
  pub65[0] = 0x04;
  P256ToBe(pub65 + 1, px);
  P256ToBe(pub65 + 33, py);
}

I64 DerIntEncode(U8 *out, U8 *be32) {
  I64 s = 0, p = 0, len;
  while (s < 31 && be32[s] == 0) s++;
  len = 32 - s;
  out[p++] = 0x02;
  if (be32[s] & 0x80) {
    out[p++] = len + 1;
    out[p++] = 0x00;
  } else {
    out[p++] = len;
  }
  MemCpy(out + p, be32 + s, len);
  return p + len;
}

// Half of P-256 curve order n/2 (for low-S canonical ECDSA normalization)
U8 g_p256_half_n_be[32] = {
  0x7F,0xFF,0xFF,0xFF,0x80,0x00,0x00,0x00,0x7F,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,
  0xDE,0x73,0x7D,0x56,0xD3,0x8B,0xCF,0x42,0x79,0xDC,0xE5,0x61,0x7E,0x31,0x92,0xA8
};

// Sign 32-byte SHA-256 hash with P-256 private key -> ASN.1 DER signature (70..72B).
// Uses RFC 6979 deterministic HMAC-SHA256 DRBG nonces + low-S normalization + secret zeroization.
I64 EcdsaP256SignDer(U8 *priv32, U8 *hash32, U8 *der_out) {
  U64 d[16], z[16], k[16], rx[16], ry[16], r[16], kinv[16], rd[16], s[16], half_n[16];
  U8 drbg_v[32], drbg_k[32], msg[97], rbe[32], sbe[32], body[80];
  I64 bp;
  P256Init;
  P256FromBe(d, priv32);
  P256FromBe(z, hash32);
  P256FromBe(half_n, g_p256_half_n_be);
  if (P256Cmp(z, g_p256_n) >= 0) P256SubRaw(z, z, g_p256_n);

  // RFC 6979 §3.2 HMAC-SHA256 DRBG initialization
  MemSet(drbg_v, 0x01, 32);
  MemSet(drbg_k, 0x00, 32);
  MemCpy(msg, drbg_v, 32);
  msg[32] = 0x00;
  MemCpy(msg + 33, priv32, 32);
  P256ToBe(msg + 65, z);
  HmacSha256(drbg_k, 32, msg, 97, drbg_k);
  HmacSha256(drbg_k, 32, drbg_v, 32, drbg_v);
  MemCpy(msg, drbg_v, 32);
  msg[32] = 0x01;
  HmacSha256(drbg_k, 32, msg, 97, drbg_k);
  HmacSha256(drbg_k, 32, drbg_v, 32, drbg_v);

  while (TRUE) {
    HmacSha256(drbg_k, 32, drbg_v, 32, drbg_v);
    P256FromBe(k, drbg_v);
    if (!P256IsZero(k) && P256Cmp(k, g_p256_n) < 0) {
      P256ScalarBase(rx, ry, k);
      MemCpy(r, rx, 16 * sizeof(U64));
      if (P256Cmp(r, g_p256_n) >= 0) P256SubRaw(r, r, g_p256_n);
      if (!P256IsZero(r)) {
        P256InvMod(kinv, k, g_p256_n);
        P256MulMod(rd, r, d, g_p256_n);
        P256AddMod(s, z, rd, g_p256_n);
        P256MulMod(s, kinv, s, g_p256_n);
        if (!P256IsZero(s)) break;
      }
    }
    MemCpy(msg, drbg_v, 32);
    msg[32] = 0x00;
    HmacSha256(drbg_k, 32, msg, 33, drbg_k);
    HmacSha256(drbg_k, 32, drbg_v, 32, drbg_v);
  }
  // Low-S canonical normalization (prevents ECDSA signature malleability)
  if (P256Cmp(s, half_n) > 0) P256SubRaw(s, g_p256_n, s);

  P256ToBe(rbe, r);
  P256ToBe(sbe, s);
  bp = DerIntEncode(body, rbe);
  bp += DerIntEncode(body + bp, sbe);

  // Zeroize secret intermediates
  CtMemZero(d, 16 * sizeof(U64));
  CtMemZero(k, 16 * sizeof(U64));
  CtMemZero(kinv, 16 * sizeof(U64));
  CtMemZero(rd, 16 * sizeof(U64));
  CtMemZero(drbg_v, 32);
  CtMemZero(drbg_k, 32);
  CtMemZero(msg, 97);
  return DerWrap(0x30, body, bp, der_out);
}

// Static DER fragments for X509GenSelfSignedP256:
// sigAlg: SEQUENCE { OID 1.2.840.10045.4.3.2 (ecdsa-with-SHA256) } (12B)
U8 g_x509_ecdsa_alg[12] = {0x30,0x0A, 0x06,0x08, 0x2A,0x86,0x48,0xCE,0x3D,0x04,0x03,0x02};
// SPKI alg: SEQUENCE { OID id-ecPublicKey (1.2.840.10045.2.1), OID prime256v1 (1.2.840.10045.3.1.7) } (21B)
U8 g_x509_p256_spki_alg[21] = {
  0x30,0x13,
    0x06,0x07, 0x2A,0x86,0x48,0xCE,0x3D,0x02,0x01,
    0x06,0x08, 0x2A,0x86,0x48,0xCE,0x3D,0x03,0x01,0x07
};

I64 X509GenSelfSignedP256(U8 *priv32, U8 *pub65, U8 *der_out, I64 cap) {
  U8 tbs[512], b1[512], b2[512], hash[32], sig[80], bitstr[84], ser[10], spki[96];
  I64 tp = 0, p1 = 0, p2, tbs_len, sig_len;
  if (cap < 512) return -1;
  ser[0] = 0x02; ser[1] = 0x08;
  CSPRNG(ser + 2, 8);
  ser[2] = (ser[2] & 0x7F) | 0x01;

  // Build SPKI: SEQUENCE(89B = 0x59) { alg(21B), BIT STRING(68B: 03 42 00 + pub65) }
  spki[0] = 0x30; spki[1] = 0x59;
  MemCpy(spki + 2, g_x509_p256_spki_alg, 21);
  spki[23] = 0x03; spki[24] = 0x42; spki[25] = 0x00;
  MemCpy(spki + 26, pub65, 65); // total 91 bytes

  MemCpy(b1 + tp, g_x509_ver, 5);         tp += 5;
  MemCpy(b1 + tp, ser, 10);               tp += 10;
  MemCpy(b1 + tp, g_x509_ecdsa_alg, 12);  tp += 12;
  MemCpy(b1 + tp, g_x509_name, 22);       tp += 22;
  MemCpy(b1 + tp, g_x509_valid, 32);      tp += 32;
  MemCpy(b1 + tp, g_x509_name, 22);       tp += 22;
  MemCpy(b1 + tp, spki, 91);              tp += 91;
  MemCpy(b1 + tp, g_x509_exts, 64);       tp += 64;

  tbs_len = DerWrap(0x30, b1, tp, tbs);
  Sha256(tbs, tbs_len, hash);
  sig_len = EcdsaP256SignDer(priv32, hash, sig);

  MemCpy(b2 + p1, tbs, tbs_len);         p1 += tbs_len;
  MemCpy(b2 + p1, g_x509_ecdsa_alg, 12); p1 += 12;
  bitstr[0] = 0x00;
  MemCpy(bitstr + 1, sig, sig_len);
  p2 = DerWrap(0x03, bitstr, 1 + sig_len, b2 + p1);
  p1 += p2;
  return DerWrap(0x30, b2, p1, der_out);
}

// ---- Base64 Decode, PEM Chain Parser & PKCS#8/SEC1 Private Key Parser ----

I64 B64Val(U8 c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  if (c == '+') return 62;
  if (c == '/') return 63;
  return -1;
}

I64 Base64Decode(U8 *src, I64 slen, U8 *out, I64 cap) {
  I64 i = 0, o = 0, v0, v1, v2, v3;
  if (!src || !out || slen < 0 || cap <= 0) return -1;
  while (i < slen) {
    while (i < slen && (src[i] == ' ' || src[i] == '\t' || src[i] == '\r' || src[i] == '\n')) i++;
    if (i >= slen || src[i] == '=') break;
    v0 = B64Val(src[i++]); if (v0 < 0) return -1;
    while (i < slen && (src[i] == ' ' || src[i] == '\t' || src[i] == '\r' || src[i] == '\n')) i++;
    if (i >= slen) return -1;
    v1 = B64Val(src[i++]); if (v1 < 0) return -1;
    if (o >= cap) return -1;
    out[o++] = ((v0 << 2) | (v1 >> 4)) & 0xFF;
    while (i < slen && (src[i] == ' ' || src[i] == '\t' || src[i] == '\r' || src[i] == '\n')) i++;
    if (i >= slen || src[i] == '=') break;
    v2 = B64Val(src[i++]); if (v2 < 0) return -1;
    if (o >= cap) return -1;
    out[o++] = ((v1 << 4) | (v2 >> 2)) & 0xFF;
    while (i < slen && (src[i] == ' ' || src[i] == '\t' || src[i] == '\r' || src[i] == '\n')) i++;
    if (i >= slen || src[i] == '=') break;
    v3 = B64Val(src[i++]); if (v3 < 0) return -1;
    if (o >= cap) return -1;
    out[o++] = ((v2 << 6) | v3) & 0xFF;
  }
  return o;
}

// Extract next PEM block ("-----BEGIN ...-----" .. "-----END ...-----") as DER bytes.
// Sets *next_out past the END line; returns decoded DER length or -1 if none found.
I64 PemNextDer(U8 *pem, U8 **next_out, U8 *der_out, I64 cap) {
  U8 *b, *nl, *e, *end_nl;
  I64 dlen;
  if (next_out) *next_out = NULL;
  if (!pem) return -1;
  b = StrMatch("-----BEGIN ", pem);
  if (!b) return -1;
  nl = StrFirstOcc(b, "\n");
  if (!nl) return -1;
  nl++;
  e = StrMatch("-----END ", nl);
  if (!e) return -1;
  dlen = Base64Decode(nl, e - nl, der_out, cap);
  if (dlen < 0) return -1;
  end_nl = StrFirstOcc(e, "\n");
  if (next_out) {
    if (end_nl) *next_out = end_nl + 1;
    else *next_out = e + StrLen(e);
  }
  return dlen;
}

// ASN.1 DER TLV header reader: parses tag + length at p[0..rem), sets *tag_out,
// *val_out, *vlen_out, and returns total TLV byte length (hdr + vlen), or -1.
I64 DerReadTlv(U8 *p, I64 rem, U8 *tag_out, U8 **val_out, I64 *vlen_out) {
  I64 len, nbytes, i, hdr;
  if (!p || rem < 2) return -1;
  *tag_out = p[0];
  if ((p[1] & 0x80) == 0) {
    len = p[1];
    hdr = 2;
  } else {
    nbytes = p[1] & 0x7F;
    if (nbytes < 1 || nbytes > 3 || 2 + nbytes > rem) return -1;
    len = 0;
    for (i = 0; i < nbytes; i++) len = (len << 8) | p[2 + i];
    hdr = 2 + nbytes;
  }
  if (len < 0 || hdr + len > rem) return -1;
  *val_out = p + hdr;
  *vlen_out = len;
  return hdr + len;
}

// Parse PKCS#8 ("PRIVATE KEY") or SEC1 ("EC PRIVATE KEY") DER into raw private scalar.
// Returns key kind: 1 = Ed25519 (32B), 2 = P-256 (32B), 3 = P-384 (48B), or <0 on error.
I64 DerParsePrivateKey(U8 *der, I64 dlen, U8 *priv_out48) {
  U8 tag, *seq, *v1, *v2, *v3, *in_seq, *in_v, *oct;
  I64 slen, l1, l2, l3, in_len, in_l, oct_l, n, p, kind = 0;
  // Ed25519 OID: 06 03 2B 65 70; P-256 OID: 06 08 2A 86 48 CE 3D 03 01 07; P-384 OID: 06 05 2B 81 04 00 22
  if (DerReadTlv(der, dlen, &tag, &seq, &slen) < 0 || tag != 0x30) return -1;
  p = 0;
  // 1st element: version INTEGER (0 = PKCS#8, 1 = SEC1 ECPrivateKey)
  n = DerReadTlv(seq + p, slen - p, &tag, &v1, &l1);
  if (n < 0 || tag != 0x02 || l1 != 1) return -2;
  p += n;

  if (v1[0] == 0) {
    // PKCS#8: version(0), AlgorithmIdentifier(SEQUENCE), privateKey(OCTET STRING)
    n = DerReadTlv(seq + p, slen - p, &tag, &v2, &l2);
    if (n < 0 || tag != 0x30) return -3;
    p += n;
    // Detect curve/algorithm OID inside AlgorithmIdentifier
    for (n = 0; n + 5 <= l2; n++) {
      if (v2[n] == 0x06 && v2[n + 1] == 0x03 && v2[n + 2] == 0x2B &&
          v2[n + 3] == 0x65 && v2[n + 4] == 0x70) kind = 1; // Ed25519
      if (n + 10 <= l2 && v2[n] == 0x06 && v2[n + 1] == 0x08 &&
          v2[n + 2] == 0x2A && v2[n + 3] == 0x86 && v2[n + 4] == 0x48 &&
          v2[n + 5] == 0xCE && v2[n + 6] == 0x3D && v2[n + 7] == 0x03 &&
          v2[n + 8] == 0x01 && v2[n + 9] == 0x07) kind = 2; // P-256
      if (n + 7 <= l2 && v2[n] == 0x06 && v2[n + 1] == 0x05 &&
          v2[n + 2] == 0x2B && v2[n + 3] == 0x81 && v2[n + 4] == 0x04 &&
          v2[n + 5] == 0x00 && v2[n + 6] == 0x22) kind = 3; // P-384
    }
    if (kind == 0) return -4;
    n = DerReadTlv(seq + p, slen - p, &tag, &v3, &l3);
    if (n < 0 || tag != 0x04) return -5;
    if (kind == 1) {
      // Ed25519 PKCS#8 wraps an inner OCTET STRING(32)
      if (DerReadTlv(v3, l3, &tag, &oct, &oct_l) < 0 || tag != 0x04 || oct_l != 32)
        return -6;
      MemCpy(priv_out48, oct, 32);
      return 1;
    }
    // EC PKCS#8 wraps an inner SEC1 ECPrivateKey SEQUENCE
    if (DerReadTlv(v3, l3, &tag, &in_seq, &in_len) < 0 || tag != 0x30) return -7;
    n = DerReadTlv(in_seq, in_len, &tag, &in_v, &in_l); // version 1
    if (n < 0 || tag != 0x02) return -8;
    if (DerReadTlv(in_seq + n, in_len - n, &tag, &oct, &oct_l) < 0 || tag != 0x04)
      return -9;
    MemSet(priv_out48, 0, 48);
    if (kind == 2 && oct_l > 0 && oct_l <= 32) {
      MemCpy(priv_out48 + (32 - oct_l), oct, oct_l);
      return 2;
    }
    if (kind == 3 && oct_l > 0 && oct_l <= 48) {
      MemCpy(priv_out48 + (48 - oct_l), oct, oct_l);
      return 3;
    }
    return -10;
  } else if (v1[0] == 1) {
    // Raw SEC1 ECPrivateKey: version(1), privateKey(OCTET STRING), [0] params...
    n = DerReadTlv(seq + p, slen - p, &tag, &oct, &oct_l);
    if (n < 0 || tag != 0x04) return -11;
    MemSet(priv_out48, 0, 48);
    if (oct_l <= 32 && oct_l > 0) {
      MemCpy(priv_out48 + (32 - oct_l), oct, oct_l);
      return 2;
    }
    if (oct_l <= 48 && oct_l > 32) {
      MemCpy(priv_out48 + (48 - oct_l), oct, oct_l);
      return 3;
    }
    return -12;
  }
  return -13;
}

// ---- NIST P-384 (secp384r1) ECDSA Signing & X.509v3 Certificate Builder ----
// Uses 24x16-bit limbs (U64[24]) for overflow-free 64-bit arithmetic in HolyC,
// RFC 6979 deterministic HMAC-SHA384 nonces, low-S normalization, and zeroization.

U8 g_p384_p_be[48] = {
  0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,
  0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFE,
  0xFF,0xFF,0xFF,0xFF,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xFF,0xFF,0xFF,0xFF
};
U8 g_p384_n_be[48] = {
  0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,
  0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xC7,0x63,0x4D,0x81,0xF4,0x37,0x2D,0xDF,
  0x58,0x1A,0x0D,0xB2,0x48,0xB0,0xA7,0x7A,0xEC,0xEC,0x19,0x6A,0xCC,0xC5,0x29,0x73
};
U8 g_p384_half_n_be[48] = {
  0x7F,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,
  0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xE3,0xB1,0xA6,0xC0,0xFA,0x1B,0x96,0xEF,
  0xAC,0x0D,0x06,0xD9,0x24,0x58,0x53,0xBD,0x76,0x76,0x0C,0xB5,0x66,0x62,0x94,0xB9
};
U8 g_p384_gx_be[48] = {
  0xAA,0x87,0xCA,0x22,0xBE,0x8B,0x05,0x37,0x8E,0xB1,0xC7,0x1E,0xF3,0x20,0xAD,0x74,
  0x6E,0x1D,0x3B,0x62,0x8B,0xA7,0x9B,0x98,0x59,0xF7,0x41,0xE0,0x82,0x54,0x2A,0x38,
  0x55,0x02,0xF2,0x5D,0xBF,0x55,0x29,0x6C,0x3A,0x54,0x5E,0x38,0x72,0x76,0x0A,0xB7
};
U8 g_p384_gy_be[48] = {
  0x36,0x17,0xDE,0x4A,0x96,0x26,0x2C,0x6F,0x5D,0x9E,0x98,0xBF,0x92,0x92,0xDC,0x29,
  0xF8,0xF4,0x1D,0xBD,0x28,0x9A,0x14,0x7C,0xE9,0xDA,0x31,0x13,0xB5,0xF0,0xB8,0xC0,
  0x0A,0x60,0xB1,0xCE,0x1D,0x7E,0x81,0x9D,0x7A,0x43,0x1D,0x7C,0x90,0xEA,0x0E,0x5F
};

U64 g_p384_p[24], g_p384_n[24], g_p384_gx[24], g_p384_gy[24];
Bool g_p384_ready = FALSE;

U0 P384FromBe(U64 *o, U8 *b48) {
  I64 i;
  U64 hi, lo;
  for (i = 0; i < 24; i++) {
    hi = b48[46 - 2 * i];
    lo = b48[47 - 2 * i];
    o[i] = (hi << 8) | lo;
  }
}

U0 P384ToBe(U8 *b48, U64 *a) {
  I64 i;
  for (i = 0; i < 24; i++) {
    b48[46 - 2 * i] = (a[i] >> 8) & 0xFF;
    b48[47 - 2 * i] = a[i] & 0xFF;
  }
}

U0 P384Init() {
  if (g_p384_ready) return;
  P384FromBe(g_p384_p, g_p384_p_be);
  P384FromBe(g_p384_n, g_p384_n_be);
  P384FromBe(g_p384_gx, g_p384_gx_be);
  P384FromBe(g_p384_gy, g_p384_gy_be);
  g_p384_ready = TRUE;
}

Bool P384IsZero(U64 *a) {
  I64 i;
  for (i = 0; i < 24; i++) if (a[i]) return FALSE;
  return TRUE;
}

I64 P384Cmp(U64 *a, U64 *b) {
  I64 i;
  for (i = 23; i >= 0; i--) {
    if (a[i] < b[i]) return -1;
    if (a[i] > b[i]) return 1;
  }
  return 0;
}

U0 P384SubRaw(U64 *o, U64 *a, U64 *b) {
  I64 i, borrow = 0, d;
  for (i = 0; i < 24; i++) {
    d = a[i] - b[i] - borrow;
    if (d < 0) { d += 65536; borrow = 1; }
    else borrow = 0;
    o[i] = d;
  }
}

U0 P384AddMod(U64 *o, U64 *a, U64 *b, U64 *m) {
  I64 i;
  U64 c = 0, s;
  for (i = 0; i < 24; i++) {
    s = a[i] + b[i] + c;
    o[i] = s & 0xFFFF;
    c = s >> 16;
  }
  if (c || P384Cmp(o, m) >= 0) P384SubRaw(o, o, m);
}

U0 P384SubMod(U64 *o, U64 *a, U64 *b, U64 *m) {
  I64 i, borrow = 0, d;
  U64 c = 0, s;
  for (i = 0; i < 24; i++) {
    d = a[i] - b[i] - borrow;
    if (d < 0) { d += 65536; borrow = 1; }
    else borrow = 0;
    o[i] = d;
  }
  if (borrow) {
    for (i = 0; i < 24; i++) {
      s = o[i] + m[i] + c;
      o[i] = s & 0xFFFF;
      c = s >> 16;
    }
  }
}

U0 P384MulMod(U64 *o, U64 *a, U64 *b, U64 *m) {
  U64 t[48], r[24], c, s;
  I64 i, j, bit;
  MemSet(t, 0, 48 * sizeof(U64));
  for (i = 0; i < 24; i++) {
    for (j = 0; j < 24; j++)
      t[i + j] += a[i] * b[j];
  }
  c = 0;
  for (i = 0; i < 48; i++) {
    s = t[i] + c;
    t[i] = s & 0xFFFF;
    c = s >> 16;
  }
  MemSet(r, 0, 24 * sizeof(U64));
  for (i = 47; i >= 0; i--) {
    for (bit = 15; bit >= 0; bit--) {
      c = (t[i] >> bit) & 1;
      for (j = 0; j < 24; j++) {
        s = (r[j] << 1) | c;
        r[j] = s & 0xFFFF;
        c = s >> 16;
      }
      if (c || P384Cmp(r, m) >= 0) P384SubRaw(r, r, m);
    }
  }
  MemCpy(o, r, 24 * sizeof(U64));
}

U0 P384InvMod(U64 *o, U64 *a, U64 *m) {
  U64 exp[24], two[24], base[24], res[24];
  I64 i, bit;
  MemSet(two, 0, 24 * sizeof(U64));
  two[0] = 2;
  P384SubRaw(exp, m, two);
  MemCpy(base, a, 24 * sizeof(U64));
  MemSet(res, 0, 24 * sizeof(U64));
  res[0] = 1;
  for (i = 0; i < 24; i++) {
    for (bit = 0; bit < 16; bit++) {
      if ((exp[i] >> bit) & 1) P384MulMod(res, res, base, m);
      P384MulMod(base, base, base, m);
    }
  }
  MemCpy(o, res, 24 * sizeof(U64));
}

class CP384Pt {
  U64 x[24], y[24], z[24];
  Bool is_inf;
};

U0 P384Double(CP384Pt *r, CP384Pt *p) {
  U64 delta[24], gamma[24], beta[24], alpha[24], t1[24], t2[24], t3[24];
  if (p->is_inf || P384IsZero(p->y)) { r->is_inf = TRUE; return; }
  P384MulMod(delta, p->z, p->z, g_p384_p);
  P384MulMod(gamma, p->y, p->y, g_p384_p);
  P384MulMod(beta, p->x, gamma, g_p384_p);
  P384SubMod(t1, p->x, delta, g_p384_p);
  P384AddMod(t2, p->x, delta, g_p384_p);
  P384MulMod(t3, t1, t2, g_p384_p);
  P384AddMod(alpha, t3, t3, g_p384_p);
  P384AddMod(alpha, alpha, t3, g_p384_p);
  P384MulMod(t1, alpha, alpha, g_p384_p);
  P384AddMod(t2, beta, beta, g_p384_p);
  P384AddMod(t2, t2, t2, g_p384_p);
  P384AddMod(t3, t2, t2, g_p384_p);
  P384SubMod(r->x, t1, t3, g_p384_p);
  P384AddMod(t1, p->y, p->z, g_p384_p);
  P384MulMod(t1, t1, t1, g_p384_p);
  P384SubMod(t1, t1, gamma, g_p384_p);
  P384SubMod(r->z, t1, delta, g_p384_p);
  P384SubMod(t1, t2, r->x, g_p384_p);
  P384MulMod(t1, alpha, t1, g_p384_p);
  P384MulMod(t3, gamma, gamma, g_p384_p);
  P384AddMod(t3, t3, t3, g_p384_p);
  P384AddMod(t3, t3, t3, g_p384_p);
  P384AddMod(t3, t3, t3, g_p384_p);
  P384SubMod(r->y, t1, t3, g_p384_p);
  r->is_inf = FALSE;
}

U0 P384Add(CP384Pt *r, CP384Pt *p, CP384Pt *q) {
  U64 z1z1[24], z2z2[24], u1[24], u2[24], s1[24], s2[24];
  U64 h[24], hh[24], hhh[24], rr[24], v[24], t1[24], t2[24];
  if (p->is_inf) { MemCpy(r, q, sizeof(CP384Pt)); return; }
  if (q->is_inf) { MemCpy(r, p, sizeof(CP384Pt)); return; }
  P384MulMod(z1z1, p->z, p->z, g_p384_p);
  P384MulMod(z2z2, q->z, q->z, g_p384_p);
  P384MulMod(u1, p->x, z2z2, g_p384_p);
  P384MulMod(u2, q->x, z1z1, g_p384_p);
  P384MulMod(t1, q->z, z2z2, g_p384_p);
  P384MulMod(s1, p->y, t1, g_p384_p);
  P384MulMod(t2, p->z, z1z1, g_p384_p);
  P384MulMod(s2, q->y, t2, g_p384_p);
  if (P384Cmp(u1, u2) == 0) {
    if (P384Cmp(s1, s2) == 0) { P384Double(r, p); return; }
    r->is_inf = TRUE;
    return;
  }
  P384SubMod(h, u2, u1, g_p384_p);
  P384SubMod(rr, s2, s1, g_p384_p);
  P384MulMod(hh, h, h, g_p384_p);
  P384MulMod(hhh, h, hh, g_p384_p);
  P384MulMod(v, u1, hh, g_p384_p);
  P384MulMod(t1, rr, rr, g_p384_p);
  P384SubMod(t1, t1, hhh, g_p384_p);
  P384AddMod(t2, v, v, g_p384_p);
  P384SubMod(r->x, t1, t2, g_p384_p);
  P384SubMod(t1, v, r->x, g_p384_p);
  P384MulMod(t1, rr, t1, g_p384_p);
  P384MulMod(t2, s1, hhh, g_p384_p);
  P384SubMod(r->y, t1, t2, g_p384_p);
  P384MulMod(t1, p->z, q->z, g_p384_p);
  P384MulMod(r->z, t1, h, g_p384_p);
  r->is_inf = FALSE;
}

U0 P384ScalarBase(U64 *ax, U64 *ay, U64 *k) {
  CP384Pt acc, g, tmp;
  U64 zinv[24], zinv2[24], zinv3[24];
  I64 i, bit;
  P384Init;
  MemSet(&acc, 0, sizeof(CP384Pt)); acc.is_inf = TRUE;
  MemSet(&g, 0, sizeof(CP384Pt));
  MemCpy(g.x, g_p384_gx, 24 * sizeof(U64));
  MemCpy(g.y, g_p384_gy, 24 * sizeof(U64));
  g.z[0] = 1;
  for (i = 23; i >= 0; i--) {
    for (bit = 15; bit >= 0; bit--) {
      P384Double(&tmp, &acc);
      MemCpy(&acc, &tmp, sizeof(CP384Pt));
      if ((k[i] >> bit) & 1) {
        P384Add(&tmp, &acc, &g);
        MemCpy(&acc, &tmp, sizeof(CP384Pt));
      }
    }
  }
  P384InvMod(zinv, acc.z, g_p384_p);
  P384MulMod(zinv2, zinv, zinv, g_p384_p);
  P384MulMod(zinv3, zinv2, zinv, g_p384_p);
  P384MulMod(ax, acc.x, zinv2, g_p384_p);
  P384MulMod(ay, acc.y, zinv3, g_p384_p);
}

U0 EcdsaP384KeyGen(U8 *priv48, U8 *pub97) {
  U64 d[24], px[24], py[24];
  P384Init;
  while (TRUE) {
    CSPRNG(priv48, 48);
    P384FromBe(d, priv48);
    if (!P384IsZero(d) && P384Cmp(d, g_p384_n) < 0) break;
  }
  P384ScalarBase(px, py, d);
  pub97[0] = 0x04;
  P384ToBe(pub97 + 1, px);
  P384ToBe(pub97 + 49, py);
  CtMemZero(d, 24 * sizeof(U64));
}

I64 DerIntEncodeN(U8 *out, U8 *be, I64 n) {
  I64 s = 0, p = 0, len;
  while (s < n - 1 && be[s] == 0) s++;
  len = n - s;
  out[p++] = 0x02;
  if (be[s] & 0x80) {
    out[p++] = len + 1;
    out[p++] = 0x00;
  } else {
    out[p++] = len;
  }
  MemCpy(out + p, be + s, len);
  return p + len;
}

// Sign 48-byte SHA-384 hash with P-384 private key -> ASN.1 DER signature (~102..104B).
// Uses RFC 6979 deterministic HMAC-SHA384 nonces + low-S normalization + zeroization.
I64 EcdsaP384SignDer(U8 *priv48, U8 *hash48, U8 *der_out) {
  U64 d[24], z[24], k[24], rx[24], ry[24], r[24], kinv[24], rd[24], s[24], half_n[24];
  U8 drbg_v[48], drbg_k[48], msg[145], rbe[48], sbe[48], body[112];
  I64 bp;
  P384Init;
  P384FromBe(d, priv48);
  P384FromBe(z, hash48);
  P384FromBe(half_n, g_p384_half_n_be);
  if (P384Cmp(z, g_p384_n) >= 0) P384SubRaw(z, z, g_p384_n);

  MemSet(drbg_v, 0x01, 48);
  MemSet(drbg_k, 0x00, 48);
  MemCpy(msg, drbg_v, 48);
  msg[48] = 0x00;
  MemCpy(msg + 49, priv48, 48);
  P384ToBe(msg + 97, z);
  HmacSha384(drbg_k, 48, msg, 145, drbg_k);
  HmacSha384(drbg_k, 48, drbg_v, 48, drbg_v);
  MemCpy(msg, drbg_v, 48);
  msg[48] = 0x01;
  HmacSha384(drbg_k, 48, msg, 145, drbg_k);
  HmacSha384(drbg_k, 48, drbg_v, 48, drbg_v);

  while (TRUE) {
    HmacSha384(drbg_k, 48, drbg_v, 48, drbg_v);
    P384FromBe(k, drbg_v);
    if (!P384IsZero(k) && P384Cmp(k, g_p384_n) < 0) {
      P384ScalarBase(rx, ry, k);
      MemCpy(r, rx, 24 * sizeof(U64));
      if (P384Cmp(r, g_p384_n) >= 0) P384SubRaw(r, r, g_p384_n);
      if (!P384IsZero(r)) {
        P384InvMod(kinv, k, g_p384_n);
        P384MulMod(rd, r, d, g_p384_n);
        P384AddMod(s, z, rd, g_p384_n);
        P384MulMod(s, kinv, s, g_p384_n);
        if (!P384IsZero(s)) break;
      }
    }
    MemCpy(msg, drbg_v, 48);
    msg[48] = 0x00;
    HmacSha384(drbg_k, 48, msg, 49, drbg_k);
    HmacSha384(drbg_k, 48, drbg_v, 48, drbg_v);
  }
  if (P384Cmp(s, half_n) > 0) P384SubRaw(s, g_p384_n, s);

  P384ToBe(rbe, r);
  P384ToBe(sbe, s);
  bp = DerIntEncodeN(body, rbe, 48);
  bp += DerIntEncodeN(body + bp, sbe, 48);

  CtMemZero(d, 24 * sizeof(U64));
  CtMemZero(k, 24 * sizeof(U64));
  CtMemZero(kinv, 24 * sizeof(U64));
  CtMemZero(rd, 24 * sizeof(U64));
  CtMemZero(drbg_v, 48);
  CtMemZero(drbg_k, 48);
  CtMemZero(msg, 145);
  return DerWrap(0x30, body, bp, der_out);
}

// sigAlg: SEQUENCE { OID 1.2.840.10045.4.3.3 (ecdsa-with-SHA384) } (12B)
U8 g_x509_ecdsa384_alg[12] = {0x30,0x0A, 0x06,0x08, 0x2A,0x86,0x48,0xCE,0x3D,0x04,0x03,0x03};
// SPKI alg: SEQUENCE { OID id-ecPublicKey (1.2.840.10045.2.1), OID secp384r1 (1.3.132.0.34) } (18B)
U8 g_x509_p384_spki_alg[18] = {
  0x30,0x10,
    0x06,0x07, 0x2A,0x86,0x48,0xCE,0x3D,0x02,0x01,
    0x06,0x05, 0x2B,0x81,0x04,0x00,0x22
};

I64 X509GenSelfSignedP384(U8 *priv48, U8 *pub97, U8 *der_out, I64 cap) {
  U8 tbs[640], b1[640], b2[640], hash[48], sig[120], bitstr[128], ser[10], spki[128];
  I64 tp = 0, p1 = 0, p2, tbs_len, sig_len;
  if (cap < 640) return -1;
  ser[0] = 0x02; ser[1] = 0x08;
  CSPRNG(ser + 2, 8);
  ser[2] = (ser[2] & 0x7F) | 0x01;

  // SPKI: SEQUENCE(118B = 0x76) { alg(18B), BIT STRING(100B: 03 62 00 + pub97) }
  spki[0] = 0x30; spki[1] = 0x76;
  MemCpy(spki + 2, g_x509_p384_spki_alg, 18);
  spki[20] = 0x03; spki[21] = 0x62; spki[22] = 0x00;
  MemCpy(spki + 23, pub97, 97); // total 120 bytes

  MemCpy(b1 + tp, g_x509_ver, 5);           tp += 5;
  MemCpy(b1 + tp, ser, 10);                 tp += 10;
  MemCpy(b1 + tp, g_x509_ecdsa384_alg, 12); tp += 12;
  MemCpy(b1 + tp, g_x509_name, 22);         tp += 22;
  MemCpy(b1 + tp, g_x509_valid, 32);        tp += 32;
  MemCpy(b1 + tp, g_x509_name, 22);         tp += 22;
  MemCpy(b1 + tp, spki, 120);               tp += 120;
  MemCpy(b1 + tp, g_x509_exts, 64);         tp += 64;

  tbs_len = DerWrap(0x30, b1, tp, tbs);
  Sha384(tbs, tbs_len, hash);
  sig_len = EcdsaP384SignDer(priv48, hash, sig);

  MemCpy(b2 + p1, tbs, tbs_len);            p1 += tbs_len;
  MemCpy(b2 + p1, g_x509_ecdsa384_alg, 12); p1 += 12;
  bitstr[0] = 0x00;
  MemCpy(bitstr + 1, sig, sig_len);
  p2 = DerWrap(0x03, bitstr, 1 + sig_len, b2 + p1);
  p1 += p2;
  return DerWrap(0x30, b2, p1, der_out);
}

// ---- Base64 Decode, PEM Chain Parser & PKCS#8/SEC1 Private Key Parser ----

I64 B64Val(U8 c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  if (c == '+') return 62;
  if (c == '/') return 63;
  return -1;
}

I64 Base64Decode(U8 *src, I64 slen, U8 *out, I64 cap) {
  I64 i = 0, o = 0, v0, v1, v2, v3;
  if (!src || !out || slen < 0 || cap <= 0) return -1;
  while (i < slen) {
    while (i < slen && (src[i] == ' ' || src[i] == '\t' || src[i] == '\r' || src[i] == '\n')) i++;
    if (i >= slen || src[i] == '=') break;
    v0 = B64Val(src[i++]); if (v0 < 0) return -1;
    while (i < slen && (src[i] == ' ' || src[i] == '\t' || src[i] == '\r' || src[i] == '\n')) i++;
    if (i >= slen) return -1;
    v1 = B64Val(src[i++]); if (v1 < 0) return -1;
    if (o >= cap) return -1;
    out[o++] = ((v0 << 2) | (v1 >> 4)) & 0xFF;
    while (i < slen && (src[i] == ' ' || src[i] == '\t' || src[i] == '\r' || src[i] == '\n')) i++;
    if (i >= slen || src[i] == '=') break;
    v2 = B64Val(src[i++]); if (v2 < 0) return -1;
    if (o >= cap) return -1;
    out[o++] = ((v1 << 4) | (v2 >> 2)) & 0xFF;
    while (i < slen && (src[i] == ' ' || src[i] == '\t' || src[i] == '\r' || src[i] == '\n')) i++;
    if (i >= slen || src[i] == '=') break;
    v3 = B64Val(src[i++]); if (v3 < 0) return -1;
    if (o >= cap) return -1;
    out[o++] = ((v2 << 6) | v3) & 0xFF;
  }
  return o;
}

// Extract next PEM block ("-----BEGIN ...-----" .. "-----END ...-----") as DER bytes.
// Sets *next_out past the END line; returns decoded DER length or -1 if none found.
I64 PemNextDer(U8 *pem, U8 **next_out, U8 *der_out, I64 cap) {
  U8 *b, *nl, *e, *end_nl;
  I64 dlen;
  if (next_out) *next_out = NULL;
  if (!pem) return -1;
  b = StrMatch("-----BEGIN ", pem);
  if (!b) return -1;
  nl = StrFirstOcc(b, "\n");
  if (!nl) return -1;
  nl++;
  e = StrMatch("-----END ", nl);
  if (!e) return -1;
  dlen = Base64Decode(nl, e - nl, der_out, cap);
  if (dlen < 0) return -1;
  end_nl = StrFirstOcc(e, "\n");
  if (next_out) {
    if (end_nl) *next_out = end_nl + 1;
    else *next_out = e + StrLen(e);
  }
  return dlen;
}

// ASN.1 DER TLV header reader: parses tag + length at p[0..rem), sets *tag_out,
// *val_out, *vlen_out, and returns total TLV byte length (hdr + vlen), or -1.
I64 DerReadTlv(U8 *p, I64 rem, U8 *tag_out, U8 **val_out, I64 *vlen_out) {
  I64 len, nbytes, i, hdr;
  if (!p || rem < 2) return -1;
  *tag_out = p[0];
  if ((p[1] & 0x80) == 0) {
    len = p[1];
    hdr = 2;
  } else {
    nbytes = p[1] & 0x7F;
    if (nbytes < 1 || nbytes > 3 || 2 + nbytes > rem) return -1;
    len = 0;
    for (i = 0; i < nbytes; i++) len = (len << 8) | p[2 + i];
    hdr = 2 + nbytes;
  }
  if (len < 0 || hdr + len > rem) return -1;
  *val_out = p + hdr;
  *vlen_out = len;
  return hdr + len;
}

// Parse PKCS#8 ("PRIVATE KEY") or SEC1 ("EC PRIVATE KEY") DER into raw private scalar.
// Returns key kind: 1 = Ed25519 (32B), 2 = P-256 (32B), 3 = P-384 (48B), or <0 on error.
I64 DerParsePrivateKey(U8 *der, I64 dlen, U8 *priv_out48) {
  U8 tag, *seq, *v1, *v2, *v3, *in_seq, *in_v, *oct;
  I64 slen, l1, l2, l3, in_len, in_l, oct_l, n, p, kind = 0;
  // Ed25519 OID: 06 03 2B 65 70; P-256 OID: 06 08 2A 86 48 CE 3D 03 01 07; P-384 OID: 06 05 2B 81 04 00 22
  if (DerReadTlv(der, dlen, &tag, &seq, &slen) < 0 || tag != 0x30) return -1;
  p = 0;
  // 1st element: version INTEGER (0 = PKCS#8, 1 = SEC1 ECPrivateKey)
  n = DerReadTlv(seq + p, slen - p, &tag, &v1, &l1);
  if (n < 0 || tag != 0x02 || l1 != 1) return -2;
  p += n;

  if (v1[0] == 0) {
    // PKCS#8: version(0), AlgorithmIdentifier(SEQUENCE), privateKey(OCTET STRING)
    n = DerReadTlv(seq + p, slen - p, &tag, &v2, &l2);
    if (n < 0 || tag != 0x30) return -3;
    p += n;
    // Detect curve/algorithm OID inside AlgorithmIdentifier
    for (n = 0; n + 5 <= l2; n++) {
      if (v2[n] == 0x06 && v2[n + 1] == 0x03 && v2[n + 2] == 0x2B &&
          v2[n + 3] == 0x65 && v2[n + 4] == 0x70) kind = 1; // Ed25519
      if (n + 10 <= l2 && v2[n] == 0x06 && v2[n + 1] == 0x08 &&
          v2[n + 2] == 0x2A && v2[n + 3] == 0x86 && v2[n + 4] == 0x48 &&
          v2[n + 5] == 0xCE && v2[n + 6] == 0x3D && v2[n + 7] == 0x03 &&
          v2[n + 8] == 0x01 && v2[n + 9] == 0x07) kind = 2; // P-256
      if (n + 7 <= l2 && v2[n] == 0x06 && v2[n + 1] == 0x05 &&
          v2[n + 2] == 0x2B && v2[n + 3] == 0x81 && v2[n + 4] == 0x04 &&
          v2[n + 5] == 0x00 && v2[n + 6] == 0x22) kind = 3; // P-384
    }
    if (kind == 0) return -4;
    n = DerReadTlv(seq + p, slen - p, &tag, &v3, &l3);
    if (n < 0 || tag != 0x04) return -5;
    if (kind == 1) {
      // Ed25519 PKCS#8 wraps an inner OCTET STRING(32)
      if (DerReadTlv(v3, l3, &tag, &oct, &oct_l) < 0 || tag != 0x04 || oct_l != 32)
        return -6;
      MemCpy(priv_out48, oct, 32);
      return 1;
    }
    // EC PKCS#8 wraps an inner SEC1 ECPrivateKey SEQUENCE
    if (DerReadTlv(v3, l3, &tag, &in_seq, &in_len) < 0 || tag != 0x30) return -7;
    n = DerReadTlv(in_seq, in_len, &tag, &in_v, &in_l); // version 1
    if (n < 0 || tag != 0x02) return -8;
    if (DerReadTlv(in_seq + n, in_len - n, &tag, &oct, &oct_l) < 0 || tag != 0x04)
      return -9;
    MemSet(priv_out48, 0, 48);
    if (kind == 2 && oct_l > 0 && oct_l <= 32) {
      MemCpy(priv_out48 + (32 - oct_l), oct, oct_l);
      return 2;
    }
    if (kind == 3 && oct_l > 0 && oct_l <= 48) {
      MemCpy(priv_out48 + (48 - oct_l), oct, oct_l);
      return 3;
    }
    return -10;
  } else if (v1[0] == 1) {
    // Raw SEC1 ECPrivateKey: version(1), privateKey(OCTET STRING), [0] params...
    n = DerReadTlv(seq + p, slen - p, &tag, &oct, &oct_l);
    if (n < 0 || tag != 0x04) return -11;
    MemSet(priv_out48, 0, 48);
    if (oct_l <= 32 && oct_l > 0) {
      MemCpy(priv_out48 + (32 - oct_l), oct, oct_l);
      return 2;
    }
    if (oct_l <= 48 && oct_l > 32) {
      MemCpy(priv_out48 + (48 - oct_l), oct, oct_l);
      return 3;
    }
    return -12;
  }
  return -13;
}
