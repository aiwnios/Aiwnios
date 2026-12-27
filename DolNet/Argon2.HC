// DolNet/Argon2.HC -- Pure-HolyC BLAKE2b (RFC 7693) & Argon2id (RFC 9106)
// Provides password hashing in standard PHC string format:
//   $$argon2id$$v=19$$m=<KiB>,t=<iters>,p=<lanes>$$<b64nopad_salt>$$<b64nopad_hash>
// plus constant-time verification (Argon2idVerify) and CSPRNG salting.

#ifndef DOLNET_ARGON2_HC
#define DOLNET_ARGON2_HC

#include "/DolNet/Crypto.HC"

// ---- BLAKE2b (RFC 7693) ----

U64 g_b2b_iv[8] = {
  0x6a09e667f3bcc908, 0xbb67ae8584caa73b, 0x3c6ef372fe94f82b, 0xa54ff53a5f1d36f1,
  0x510e527fade682d1, 0x9b05688c2b3e6c1f, 0x1f83d9abfb41bd6b, 0x5be0cd19137e2179
};

U8 g_b2b_sigma[12 * 16] = {
   0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,15,
  14,10, 4, 8, 9,15,13, 6, 1,12, 0, 2,11, 7, 5, 3,
  11, 8,12, 0, 5, 2,15,13,10,14, 3, 6, 7, 1, 9, 4,
   7, 9, 3, 1,13,12,11,14, 2, 6, 5,10, 4, 0,15, 8,
   9, 0, 5, 7, 2, 4,10,15,14, 1,11,12, 6, 8, 3,13,
   2,12, 6,10, 0,11, 8, 3, 4,13, 7, 5,15,14, 1, 9,
  12, 5, 1,15,14,13, 4,10, 0, 7, 6, 3, 9, 2, 8,11,
  13,11, 7,14,12, 1, 3, 9, 5, 0,15, 4, 8, 6, 2,10,
   6,15,14, 9,11, 3, 0, 8,12, 2,13, 7, 1, 4,10, 5,
  10, 2, 8, 4, 7, 6, 1, 5,15,11, 9,14, 3,12,13, 0,
   0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,15,
  14,10, 4, 8, 9,15,13, 6, 1,12, 0, 2,11, 7, 5, 3
};

class CBlake2b {
  U64 h[8];
  U64 t0, t1;
  U8 buf[128];
  I64 used;
  I64 outlen;
};

U0 B2bG(U64 *v, I64 a, I64 b, I64 c, I64 d, U64 x, U64 y) {
  v[a] = v[a] + v[b] + x;
  v[d] = RotR64(v[d] ^ v[a], 32);
  v[c] = v[c] + v[d];
  v[b] = RotR64(v[b] ^ v[c], 24);
  v[a] = v[a] + v[b] + y;
  v[d] = RotR64(v[d] ^ v[a], 16);
  v[c] = v[c] + v[d];
  v[b] = RotR64(v[b] ^ v[c], 63);
}

U0 B2bCompress(CBlake2b *s, U8 *blk, Bool is_last) {
  U64 v[16], m[16];
  I64 i, r, roff;
  for (i = 0; i < 8; i++) {
    v[i] = s->h[i];
    v[i + 8] = g_b2b_iv[i];
  }
  v[12] ^= s->t0;
  v[13] ^= s->t1;
  if (is_last) v[14] = ~v[14];
  for (i = 0; i < 16; i++) m[i] = Le64R(blk + i * 8);
  for (r = 0; r < 12; r++) {
    roff = r * 16;
    B2bG(v, 0, 4,  8, 12, m[g_b2b_sigma[roff +  0]], m[g_b2b_sigma[roff +  1]]);
    B2bG(v, 1, 5,  9, 13, m[g_b2b_sigma[roff +  2]], m[g_b2b_sigma[roff +  3]]);
    B2bG(v, 2, 6, 10, 14, m[g_b2b_sigma[roff +  4]], m[g_b2b_sigma[roff +  5]]);
    B2bG(v, 3, 7, 11, 15, m[g_b2b_sigma[roff +  6]], m[g_b2b_sigma[roff +  7]]);
    B2bG(v, 0, 5, 10, 15, m[g_b2b_sigma[roff +  8]], m[g_b2b_sigma[roff +  9]]);
    B2bG(v, 1, 6, 11, 12, m[g_b2b_sigma[roff + 10]], m[g_b2b_sigma[roff + 11]]);
    B2bG(v, 2, 7,  8, 13, m[g_b2b_sigma[roff + 12]], m[g_b2b_sigma[roff + 13]]);
    B2bG(v, 3, 4,  9, 14, m[g_b2b_sigma[roff + 14]], m[g_b2b_sigma[roff + 15]]);
  }
  for (i = 0; i < 8; i++) s->h[i] ^= v[i] ^ v[i + 8];
}

U0 Blake2bInit(CBlake2b *s, I64 outlen) {
  I64 i;
  if (outlen < 1) outlen = 1;
  if (outlen > 64) outlen = 64;
  MemSet(s, 0, sizeof(CBlake2b));
  for (i = 0; i < 8; i++) s->h[i] = g_b2b_iv[i];
  // Parameter block word 0: digest_len | (key_len<<8) | (fanout=1<<16) | (depth=1<<24)
  s->h[0] ^= 0x01010000 | outlen;
  s->outlen = outlen;
}

U0 Blake2bUpdate(CBlake2b *s, U8 *data, I64 len) {
  I64 off = 0, take;
  U64 prev;
  if (!data || len <= 0) return;
  while (off < len) {
    if (s->used == 128) {
      prev = s->t0;
      s->t0 += 128;
      if (s->t0 < prev) s->t1++;
      B2bCompress(s, s->buf, FALSE);
      s->used = 0;
    }
    take = 128 - s->used;
    if (take > len - off) take = len - off;
    MemCpy(s->buf + s->used, data + off, take);
    s->used += take;
    off += take;
  }
}

U0 Blake2bFinal(CBlake2b *s, U8 *out) {
  U8 full[64];
  U64 prev;
  I64 i;
  prev = s->t0;
  s->t0 += s->used;
  if (s->t0 < prev) s->t1++;
  if (s->used < 128) MemSet(s->buf + s->used, 0, 128 - s->used);
  B2bCompress(s, s->buf, TRUE);
  for (i = 0; i < 8; i++) Le64W(full + i * 8, s->h[i]);
  MemCpy(out, full, s->outlen);
  CtMemZero(full, 64);
}

U0 Blake2b(U8 *in, I64 ilen, U8 *out, I64 olen) {
  CBlake2b s;
  Blake2bInit(&s, olen);
  Blake2bUpdate(&s, in, ilen);
  Blake2bFinal(&s, out);
  CtMemZero(&s, sizeof(CBlake2b));
}

// ---- Argon2id (RFC 9106) ----

#define ARGON2_TYPE_ID   2
#define ARGON2_VERSION   0x13
#define ARGON2_SYNC_PTS  4

// RFC 9106 Sec. 3.3 Variable-length BLAKE2b hash H'(msg, outlen)
U0 Argon2HPrime(U8 *msg, I64 mlen, U8 *out, I64 olen) {
  CBlake2b s;
  U8 le4[4], vi[64], vn[64];
  I64 r, i, rem;
  Le32W(le4, olen);
  if (olen <= 64) {
    Blake2bInit(&s, olen);
    Blake2bUpdate(&s, le4, 4);
    Blake2bUpdate(&s, msg, mlen);
    Blake2bFinal(&s, out);
    return;
  }
  Blake2bInit(&s, 64);
  Blake2bUpdate(&s, le4, 4);
  Blake2bUpdate(&s, msg, mlen);
  Blake2bFinal(&s, vi);
  MemCpy(out, vi, 32);
  r = ((olen + 31) / 32) - 2;
  for (i = 1; i < r; i++) {
    Blake2b(vi, 64, vn, 64);
    MemCpy(vi, vn, 64);
    MemCpy(out + i * 32, vi, 32);
  }
  rem = olen - 32 * r;
  Blake2b(vi, 64, out + 32 * r, rem);
  CtMemZero(vi, 64);
  CtMemZero(vn, 64);
}

// RFC 9106 Sec. 3.5 fBlaMka: x + y + 2 * lo32(x) * lo32(y)
U64 A2Mul(U64 x, U64 y) {
  U64 lx = x & 0xFFFFFFFF, ly = y & 0xFFFFFFFF;
  return x + y + ((lx * ly) << 1);
}

U0 A2GB(U64 *v, I64 a, I64 b, I64 c, I64 d) {
  v[a] = A2Mul(v[a], v[b]); v[d] = RotR64(v[d] ^ v[a], 32);
  v[c] = A2Mul(v[c], v[d]); v[b] = RotR64(v[b] ^ v[c], 24);
  v[a] = A2Mul(v[a], v[b]); v[d] = RotR64(v[d] ^ v[a], 16);
  v[c] = A2Mul(v[c], v[d]); v[b] = RotR64(v[b] ^ v[c], 63);
}

// RFC 9106 Sec. 3.6 Permutation P on 16 U64 words (given 16 indices into a 128-word block)
U0 A2PermP(U64 *blk, I64 i0, I64 i1, I64 i2, I64 i3, I64 i4, I64 i5, I64 i6, I64 i7,
           I64 i8, I64 i9, I64 i10, I64 i11, I64 i12, I64 i13, I64 i14, I64 i15) {
  A2GB(blk, i0,  i4,  i8, i12);
  A2GB(blk, i1,  i5,  i9, i13);
  A2GB(blk, i2,  i6, i10, i14);
  A2GB(blk, i3,  i7, i11, i15);
  A2GB(blk, i0,  i5, i10, i15);
  A2GB(blk, i1,  i6, i11, i12);
  A2GB(blk, i2,  i7,  i8, i13);
  A2GB(blk, i3,  i4,  i9, i14);
}

// RFC 9106 Sec. 3.5 Compression G(X, Y) -> out (if with_xor, out ^= result)
U0 A2FillBlock(U64 *prev_blk, U64 *ref_blk, U64 *out_blk, Bool with_xor) {
  U64 r[128], q[128];
  I64 i, b;
  for (i = 0; i < 128; i++) {
    r[i] = prev_blk[i] ^ ref_blk[i];
    q[i] = r[i];
  }
  // Row-wise P (8 rows of 16 words)
  for (i = 0; i < 8; i++) {
    b = i * 16;
    A2PermP(q, b+0, b+1, b+2, b+3, b+4, b+5, b+6, b+7,
               b+8, b+9, b+10, b+11, b+12, b+13, b+14, b+15);
  }
  // Column-wise P (8 columns of 16 words, 2 adjacent words per row)
  for (i = 0; i < 8; i++) {
    b = i * 2;
    A2PermP(q, b+0,  b+1,  b+16, b+17, b+32, b+33, b+48, b+49,
               b+64, b+65, b+80, b+81, b+96, b+97, b+112, b+113);
  }
  if (with_xor) {
    for (i = 0; i < 128; i++) out_blk[i] ^= r[i] ^ q[i];
  } else {
    for (i = 0; i < 128; i++) out_blk[i] = r[i] ^ q[i];
  }
}

U0 A2NextAddrBlock(U64 *addr_blk, U64 *inp_blk, U64 *zero_blk) {
  inp_blk[6]++;
  A2FillBlock(zero_blk, inp_blk, addr_blk, FALSE);
  A2FillBlock(zero_blk, addr_blk, addr_blk, FALSE);
}

// RFC 9106 Sec. 3.4.2 Indexing alpha(J1) -> reference column index
I64 A2IndexAlpha(I64 pass, I64 slice, I64 idx, I64 lane_len, I64 seg_len,
                 U64 j1, Bool same_lane) {
  I64 ref_area, start_pos;
  U64 rel_pos;
  if (pass == 0) {
    if (slice == 0) {
      ref_area = idx - 1;
    } else if (same_lane) {
      ref_area = slice * seg_len + idx - 1;
    } else {
      ref_area = slice * seg_len;
      if (idx == 0) ref_area--;
    }
  } else {
    if (same_lane) {
      ref_area = lane_len - seg_len + idx - 1;
    } else {
      ref_area = lane_len - seg_len;
      if (idx == 0) ref_area--;
    }
  }
  rel_pos = j1 & 0xFFFFFFFF;
  rel_pos = (rel_pos * rel_pos) >> 32;
  rel_pos = ref_area - 1 - ((ref_area * rel_pos) >> 32);

  start_pos = 0;
  if (pass != 0 && slice != ARGON2_SYNC_PTS - 1)
    start_pos = (slice + 1) * seg_len;
  return (start_pos + rel_pos) % lane_len;
}

U0 A2UpdateLenBytes(CBlake2b *s, U8 *p, I64 len) {
  U8 le4[4];
  Le32W(le4, len);
  Blake2bUpdate(s, le4, 4);
  if (len > 0 && p) Blake2bUpdate(s, p, len);
}

// Full RFC 9106 Argon2id raw KDF.
// m_kib >= 8*p, t_cost >= 1, p_lanes >= 1, out_len in [4..64].
Bool Argon2idRaw(U8 *pwd, I64 pwd_len, U8 *salt, I64 salt_len,
                 U8 *secret, I64 secret_len, U8 *ad, I64 ad_len,
                 I64 t_cost, I64 m_kib, I64 p_lanes, U8 *out, I64 out_len) {
  CBlake2b b2;
  U8 le4[4], h0[64], seed72[72], blk_bytes[1024];
  U64 *mem, *zero_blk, *inp_blk, *addr_blk, *cur_p, *prev_p, *ref_p;
  U64 pseudo_r, j1, j2;
  I64 m_prime, lane_len, seg_len, pass, slice, lane, idx;
  I64 cur_off, prev_off, ref_lane, ref_idx, i;
  Bool data_indep;

  if (t_cost < 1 || p_lanes < 1 || p_lanes > 64 || out_len < 4 || out_len > 64)
    return FALSE;
  if (m_kib < 8 * p_lanes || m_kib > 262144) return FALSE;
  if (pwd_len < 0 || salt_len < 8 || secret_len < 0 || ad_len < 0) return FALSE;

  // m' = 4 * p * floor(m / (4 * p))
  m_prime = 4 * p_lanes * (m_kib / (4 * p_lanes));
  lane_len = m_prime / p_lanes;
  seg_len = lane_len / ARGON2_SYNC_PTS;

  // H0 = BLAKE2b-512(p, T, m, t, v, y, len(P), P, len(S), S, len(K), K, len(X), X)
  Blake2bInit(&b2, 64);
  Le32W(le4, p_lanes);        Blake2bUpdate(&b2, le4, 4);
  Le32W(le4, out_len);        Blake2bUpdate(&b2, le4, 4);
  Le32W(le4, m_kib);          Blake2bUpdate(&b2, le4, 4);
  Le32W(le4, t_cost);         Blake2bUpdate(&b2, le4, 4);
  Le32W(le4, ARGON2_VERSION); Blake2bUpdate(&b2, le4, 4);
  Le32W(le4, ARGON2_TYPE_ID); Blake2bUpdate(&b2, le4, 4);
  A2UpdateLenBytes(&b2, pwd, pwd_len);
  A2UpdateLenBytes(&b2, salt, salt_len);
  A2UpdateLenBytes(&b2, secret, secret_len);
  A2UpdateLenBytes(&b2, ad, ad_len);
  Blake2bFinal(&b2, h0);

  mem = CAlloc(m_prime * 1024);
  if (!mem) { CtMemZero(h0, 64); return FALSE; }
  zero_blk = CAlloc(1024);
  inp_blk = CAlloc(1024);
  addr_blk = CAlloc(1024);

  // Initialize B[i][0] and B[i][1] for every lane i
  MemCpy(seed72, h0, 64);
  for (lane = 0; lane < p_lanes; lane++) {
    Le32W(seed72 + 64, 0);
    Le32W(seed72 + 68, lane);
    Argon2HPrime(seed72, 72, blk_bytes, 1024);
    cur_p = mem + (lane * lane_len) * 128;
    for (i = 0; i < 128; i++) cur_p[i] = Le64R(blk_bytes + i * 8);

    Le32W(seed72 + 64, 1);
    Le32W(seed72 + 68, lane);
    Argon2HPrime(seed72, 72, blk_bytes, 1024);
    cur_p = mem + (lane * lane_len + 1) * 128;
    for (i = 0; i < 128; i++) cur_p[i] = Le64R(blk_bytes + i * 8);
  }

  // Fill memory across t_cost passes and 4 sync slices
  for (pass = 0; pass < t_cost; pass++) {
    for (slice = 0; slice < ARGON2_SYNC_PTS; slice++) {
      data_indep = (pass == 0) && (slice < 2);
      for (lane = 0; lane < p_lanes; lane++) {
        if (data_indep) {
          MemSet(inp_blk, 0, 1024);
          inp_blk[0] = pass;
          inp_blk[1] = lane;
          inp_blk[2] = slice;
          inp_blk[3] = m_prime;
          inp_blk[4] = t_cost;
          inp_blk[5] = ARGON2_TYPE_ID;
          inp_blk[6] = 0;
          if (pass == 0 && slice == 0) A2NextAddrBlock(addr_blk, inp_blk, zero_blk);
        }
        idx = 0;
        if (pass == 0 && slice == 0) idx = 2;
        while (idx < seg_len) {
          cur_off = slice * seg_len + idx;
          if (cur_off == 0) prev_off = lane_len - 1;
          else prev_off = cur_off - 1;

          if (data_indep) {
            if ((idx & 127) == 0) A2NextAddrBlock(addr_blk, inp_blk, zero_blk);
            pseudo_r = addr_blk[idx & 127];
          } else {
            prev_p = mem + (lane * lane_len + prev_off) * 128;
            pseudo_r = prev_p[0];
          }
          j1 = pseudo_r & 0xFFFFFFFF;
          j2 = (pseudo_r >> 32) & 0xFFFFFFFF;
          ref_lane = j2 % p_lanes;
          if (pass == 0 && slice == 0) ref_lane = lane;
          ref_idx = A2IndexAlpha(pass, slice, idx, lane_len, seg_len,
                                 j1, ref_lane == lane);

          prev_p = mem + (lane * lane_len + prev_off) * 128;
          ref_p = mem + (ref_lane * lane_len + ref_idx) * 128;
          cur_p = mem + (lane * lane_len + cur_off) * 128;
          A2FillBlock(prev_p, ref_p, cur_p, pass != 0);
          idx++;
        }
      }
    }
  }

  // Final block C = XOR over all lanes of last column -> H'(C, out_len)
  cur_p = mem + (lane_len - 1) * 128;
  for (i = 0; i < 128; i++) inp_blk[i] = cur_p[i];
  for (lane = 1; lane < p_lanes; lane++) {
    ref_p = mem + (lane * lane_len + lane_len - 1) * 128;
    for (i = 0; i < 128; i++) inp_blk[i] ^= ref_p[i];
  }
  for (i = 0; i < 128; i++) Le64W(blk_bytes + i * 8, inp_blk[i]);
  Argon2HPrime(blk_bytes, 1024, out, out_len);

  // Zeroize sensitive state
  CtMemZero(h0, 64);
  CtMemZero(seed72, 72);
  CtMemZero(blk_bytes, 1024);
  CtMemZero(mem, m_prime * 1024);
  CtMemZero(inp_blk, 1024);
  CtMemZero(addr_blk, 1024);
  Free(mem); Free(zero_blk); Free(inp_blk); Free(addr_blk);
  return TRUE;
}

// ---- PHC String Format ($$argon2id$$v=19$$m=...,t=...,p=...$$<salt>$$<hash>) ----

U0 A2B64NoPad(U8 *src, I64 len, U8 *dst) {
  U8 *b64 = Base64Encode(src, len);
  I64 n = StrLen(b64);
  while (n > 0 && b64[n - 1] == '=') n--;
  MemCpy(dst, b64, n);
  dst[n] = 0;
  Free(b64);
}

// Hash a password with a fresh 16-byte CSPRNG salt + optional server pepper
// (RFC 9106 Sec. 3.2 secret key parameter K) into standard PHC string format.
U8 *Argon2idHashPassword(U8 *pwd, I64 m_kib=4096, I64 t_cost=2, I64 p_lanes=1,
                         U8 *pepper=NULL, I64 pepper_len=0) {
  U8 salt[16], hash[32], sb64[32], hb64[64];
  if (!pwd) return NULL;
  if (pepper && pepper_len <= 0) pepper_len = StrLen(pepper);
  if (!CSPRNG(salt, 16)) return NULL;
  if (!Argon2idRaw(pwd, StrLen(pwd), salt, 16, pepper, pepper_len, NULL, 0,
                   t_cost, m_kib, p_lanes, hash, 32))
    return NULL;
  A2B64NoPad(salt, 16, sb64);
  A2B64NoPad(hash, 32, hb64);
  CtMemZero(hash, 32);
  return MStrPrint("$$argon2id$$v=19$$m=%d,t=%d,p=%d$$%s$$%s",
                   m_kib, t_cost, p_lanes, sb64, hb64);
}

I64 A2B64DecChar(U8 c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  if (c == '+') return 62;
  if (c == '/') return 63;
  return -1;
}

I64 A2B64Decode(U8 *src, I64 slen, U8 *out, I64 cap) {
  I64 i = 0, o = 0, v0, v1, v2, v3;
  while (i < slen) {
    while (i < slen && (src[i] == '=' || src[i] == '\r' || src[i] == '\n' || src[i] == ' ')) i++;
    if (i >= slen) break;
    v0 = A2B64DecChar(src[i++]); if (v0 < 0 || i >= slen) return -1;
    v1 = A2B64DecChar(src[i++]); if (v1 < 0) return -1;
    if (o >= cap) return -1;
    out[o++] = ((v0 << 2) | (v1 >> 4)) & 0xFF;
    if (i < slen && src[i] != '=') {
      v2 = A2B64DecChar(src[i++]); if (v2 < 0) return -1;
      if (o >= cap) return -1;
      out[o++] = ((v1 << 4) | (v2 >> 2)) & 0xFF;
      if (i < slen && src[i] != '=') {
        v3 = A2B64DecChar(src[i++]); if (v3 < 0) return -1;
        if (o >= cap) return -1;
        out[o++] = ((v2 << 6) | v3) & 0xFF;
      }
    }
  }
  return o;
}

// Constant-time password verification against a PHC $$argon2id$$ string (+ optional pepper)
Bool Argon2idVerify(U8 *pwd, U8 *phc, U8 *pepper=NULL, I64 pepper_len=0) {
  U8 *d1, *d2, *d3, *d4, *d5, *pm, *pt, *pp;
  U8 salt[64], exp_h[64], calc_h[64];
  I64 m_kib = 0, t_cost = 0, p_lanes = 0, slen, hlen;
  Bool ok;
  if (!pwd || !phc) return FALSE;
  if (pepper && pepper_len <= 0) pepper_len = StrLen(pepper);
  if (phc[0] != 0x24 || StrNCmp(phc + 1, "argon2id", 8) || phc[9] != 0x24) return FALSE;
  d1 = phc + 9;
  d2 = StrFirstOcc(d1 + 1, "$$"); if (!d2) return FALSE; // after v=19
  d3 = StrFirstOcc(d2 + 1, "$$"); if (!d3) return FALSE; // after m=...,t=...,p=...
  d4 = StrFirstOcc(d3 + 1, "$$"); if (!d4) return FALSE; // after salt
  d5 = d4 + 1;
  if (d2 != d1 + 5 || StrNCmp(d1 + 1, "v=19", 4)) return FALSE;
  pm = StrMatch("m=", d2 + 1); if (!pm || pm >= d3) return FALSE;
  pt = StrMatch("t=", d2 + 1); if (!pt || pt >= d3) return FALSE;
  pp = StrMatch("p=", d2 + 1); if (!pp || pp >= d3) return FALSE;
  m_kib = Str2I64(pm + 2);
  t_cost = Str2I64(pt + 2);
  p_lanes = Str2I64(pp + 2);
  if (m_kib < 8 || m_kib > 262144 || t_cost < 1 || t_cost > 64 || p_lanes < 1 || p_lanes > 16)
    return FALSE;
  slen = A2B64Decode(d3 + 1, d4 - (d3 + 1), salt, 64);
  hlen = A2B64Decode(d5, StrLen(d5), exp_h, 64);
  if (slen < 8 || hlen < 4 || hlen > 64) return FALSE;
  if (!Argon2idRaw(pwd, StrLen(pwd), salt, slen, pepper, pepper_len, NULL, 0,
                   t_cost, m_kib, p_lanes, calc_h, hlen))
    return FALSE;
  ok = CtMemEq(calc_h, exp_h, hlen);
  CtMemZero(calc_h, 64);
  CtMemZero(exp_h, 64);
  return ok;
}

#endif
