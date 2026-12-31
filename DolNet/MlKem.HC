// DolNet/MlKem.HC -- Pure-HolyC FIPS 202 (SHA3 / SHAKE) & FIPS 203 (ML-KEM-768 / Kyber-768)
// Implements server-side Post-Quantum Hybrid Key Exchange X25519MLKEM768 (TLS group 0x11EC,
// RFC 10024 / draft-ietf-tls-ecdhe-mlkem) for TLS 1.3 and QUIC v1 / HTTP/3.

#ifndef DOLNET_MLKEM_HC
#define DOLNET_MLKEM_HC

#include "/DolNet/Crypto.HC"

// ---- FIPS 202 Keccak-f[1600] (SHA3-256, SHA3-512, SHAKE128, SHAKE256) ----

U64 g_keccak_rc[24] = {
  0x0000000000000001, 0x0000000000008082, 0x800000000000808A, 0x8000000080008000,
  0x000000000000808B, 0x0000000080000001, 0x8000000080008081, 0x8000000000008009,
  0x000000000000008A, 0x0000000000000088, 0x0000000080008009, 0x000000008000000A,
  0x000000008000808B, 0x800000000000008B, 0x8000000000008089, 0x8000000000008003,
  0x8000000000008002, 0x8000000000000080, 0x000000000000800A, 0x800000008000000A,
  0x8000000080008081, 0x8000000000008080, 0x0000000080000001, 0x8000000080008008
};

U8 g_keccak_rot[24] = {
   1,  3,  6, 10, 15, 21, 28, 36, 45, 55,  2, 14,
  27, 41, 56,  8, 25, 43, 62, 18, 39, 61, 20, 44
};

U8 g_keccak_pi[24] = {
  10,  7, 11, 17, 18,  3,  5, 16,  8, 21, 24,  4,
  15, 23, 19, 13, 12,  2, 20, 14, 22,  9,  6,  1
};

U64 RotL64(U64 x, I64 n) {
  return (x << n) | (x >> (64 - n));
}

U0 KeccakF1600(U64 *st) {
  U64 bc[5], t, tmp;
  I64 r, i, j;
  for (r = 0; r < 24; r++) {
    // Theta
    for (i = 0; i < 5; i++)
      bc[i] = st[i] ^ st[i + 5] ^ st[i + 10] ^ st[i + 15] ^ st[i + 20];
    for (i = 0; i < 5; i++) {
      t = bc[(i + 4) % 5] ^ RotL64(bc[(i + 1) % 5], 1);
      for (j = 0; j < 25; j += 5) st[j + i] ^= t;
    }
    // Rho + Pi
    t = st[1];
    for (i = 0; i < 24; i++) {
      j = g_keccak_pi[i];
      tmp = st[j];
      st[j] = RotL64(t, g_keccak_rot[i]);
      t = tmp;
    }
    // Chi
    for (j = 0; j < 25; j += 5) {
      for (i = 0; i < 5; i++) bc[i] = st[j + i];
      for (i = 0; i < 5; i++)
        st[j + i] ^= (~bc[(i + 1) % 5]) & bc[(i + 2) % 5];
    }
    // Iota
    st[0] ^= g_keccak_rc[r];
  }
}

class CKeccak {
  U64 st[25];
  I64 rate;
  I64 pos;
};

U0 KeccakInit(CKeccak *k, I64 rate) {
  MemSet(k, 0, sizeof(CKeccak));
  k->rate = rate;
}

U0 KeccakAbsorb(CKeccak *k, U8 *data, I64 len) {
  I64 i;
  U64 b;
  for (i = 0; i < len; i++) {
    b = data[i];
    k->st[k->pos >> 3] ^= b << ((k->pos & 7) * 8);
    k->pos++;
    if (k->pos == k->rate) {
      KeccakF1600(k->st);
      k->pos = 0;
    }
  }
}

U0 KeccakPad(CKeccak *k, U8 domain) {
  U64 d = domain, hi = 0x80;
  k->st[k->pos >> 3] ^= d << ((k->pos & 7) * 8);
  k->st[(k->rate - 1) >> 3] ^= hi << (((k->rate - 1) & 7) * 8);
  KeccakF1600(k->st);
  k->pos = 0;
}

U0 KeccakSqueeze(CKeccak *k, U8 *out, I64 olen) {
  I64 i;
  for (i = 0; i < olen; i++) {
    if (k->pos == k->rate) {
      KeccakF1600(k->st);
      k->pos = 0;
    }
    out[i] = (k->st[k->pos >> 3] >> ((k->pos & 7) * 8)) & 0xFF;
    k->pos++;
  }
}

U0 Sha3_256(U8 *in, I64 ilen, U8 *out32) {
  if (HwSha3(out32, 32, in, ilen, 0) == 1) return;
  CKeccak k;
  KeccakInit(&k, 136);
  KeccakAbsorb(&k, in, ilen);
  KeccakPad(&k, 0x06);
  KeccakSqueeze(&k, out32, 32);
}

U0 Sha3_512(U8 *in, I64 ilen, U8 *out64) {
  if (HwSha3(out64, 64, in, ilen, 1) == 1) return;
  CKeccak k;
  KeccakInit(&k, 72);
  KeccakAbsorb(&k, in, ilen);
  KeccakPad(&k, 0x06);
  KeccakSqueeze(&k, out64, 64);
}

U0 Shake256(U8 *in, I64 ilen, U8 *out, I64 olen) {
  if (HwSha3(out, olen, in, ilen, 3) == 1) return;
  CKeccak k;
  KeccakInit(&k, 136);
  KeccakAbsorb(&k, in, ilen);
  KeccakPad(&k, 0x1F);
  KeccakSqueeze(&k, out, olen);
}

// ---- FIPS 203 ML-KEM-768 (k=3, q=3329, eta1=eta2=2, du=10, dv=4) ----

#define MLKEM_Q        3329
#define MLKEM768_K     3
#define MLKEM768_EK    1184
#define MLKEM768_CT    1088
#define MLKEM768_SS    32

I64 g_mlkem_zetas[128];
I64 g_mlkem_gammas[128];
Bool g_mlkem_ready = FALSE;

I64 MlKemBitRev7(I64 x) {
  I64 r = 0, i;
  for (i = 0; i < 7; i++) {
    r = (r << 1) | ((x >> i) & 1);
  }
  return r;
}

I64 MlKemPowMod(I64 base, I64 exp) {
  I64 res = 1, b = base % MLKEM_Q;
  while (exp > 0) {
    if (exp & 1) res = (res * b) % MLKEM_Q;
    b = (b * b) % MLKEM_Q;
    exp >>= 1;
  }
  return res;
}

U0 MlKemInit() {
  I64 i, br;
  if (g_mlkem_ready) return;
  for (i = 0; i < 128; i++) {
    br = MlKemBitRev7(i);
    g_mlkem_zetas[i] = MlKemPowMod(17, br);
    g_mlkem_gammas[i] = MlKemPowMod(17, 2 * br + 1);
  }
  g_mlkem_ready = TRUE;
}

// FIPS 203 Algorithm 9: NTT
U0 MlKemNtt(I64 *f) {
  I64 len = 128, i = 1, start, j, z, t;
  while (len >= 2) {
    for (start = 0; start < 256; start += 2 * len) {
      z = g_mlkem_zetas[i++];
      for (j = start; j < start + len; j++) {
        t = (z * f[j + len]) % MLKEM_Q;
        f[j + len] = (f[j] + MLKEM_Q - t) % MLKEM_Q;
        f[j] = (f[j] + t) % MLKEM_Q;
      }
    }
    len >>= 1;
  }
}

// FIPS 203 Algorithm 10: Inverse NTT
U0 MlKemIntt(I64 *f) {
  I64 len = 2, i = 127, start, j, z, t;
  while (len <= 128) {
    for (start = 0; start < 256; start += 2 * len) {
      z = g_mlkem_zetas[i--];
      for (j = start; j < start + len; j++) {
        t = f[j];
        f[j] = (t + f[j + len]) % MLKEM_Q;
        f[j + len] = (z * ((f[j + len] + MLKEM_Q - t) % MLKEM_Q)) % MLKEM_Q;
      }
    }
    len <<= 1;
  }
  // 128^-1 mod 3329 == 3303
  for (j = 0; j < 256; j++) f[j] = (f[j] * 3303) % MLKEM_Q;
}

// FIPS 203 Algorithm 11 & 12: MultiplyNTTs accumulate (acc += a * b in NTT domain)
U0 MlKemMulAccNtt(I64 *acc, I64 *a, I64 *b) {
  I64 i, a0, a1, b0, b1, c0, c1, gam;
  for (i = 0; i < 128; i++) {
    a0 = a[2 * i]; a1 = a[2 * i + 1];
    b0 = b[2 * i]; b1 = b[2 * i + 1];
    gam = g_mlkem_gammas[i];
    c0 = (a0 * b0 + ((a1 * b1) % MLKEM_Q) * gam) % MLKEM_Q;
    c1 = (a0 * b1 + a1 * b0) % MLKEM_Q;
    acc[2 * i]     = (acc[2 * i] + c0) % MLKEM_Q;
    acc[2 * i + 1] = (acc[2 * i + 1] + c1) % MLKEM_Q;
  }
}

// FIPS 203 Algorithm 7: SampleNTT(rho || b0 || b1)
U0 MlKemSampleNtt(U8 *rho32, U8 b0, U8 b1, I64 *out256) {
  CKeccak xof;
  U8 seed[34], blk[3];
  I64 j = 0, d1, d2;
  MemCpy(seed, rho32, 32);
  seed[32] = b0;
  seed[33] = b1;
  KeccakInit(&xof, 168); // SHAKE128
  KeccakAbsorb(&xof, seed, 34);
  KeccakPad(&xof, 0x1F);
  while (j < 256) {
    KeccakSqueeze(&xof, blk, 3);
    d1 = blk[0] + ((blk[1] & 0x0F) << 8);
    d2 = (blk[1] >> 4) + (blk[2] << 4);
    if (d1 < MLKEM_Q) out256[j++] = d1;
    if (d2 < MLKEM_Q && j < 256) out256[j++] = d2;
  }
}

// FIPS 203 Algorithm 8: SamplePolyCBD_2(PRF_2(r32, nonce))
U0 MlKemSampleCbd2(U8 *r32, U8 nonce, I64 *out256) {
  U8 in[33], buf[128], b;
  I64 i, a0, b0, a1, b1;
  MemCpy(in, r32, 32);
  in[32] = nonce;
  Shake256(in, 33, buf, 128);
  for (i = 0; i < 128; i++) {
    b = buf[i];
    a0 = (b & 1) + ((b >> 1) & 1);
    b0 = ((b >> 2) & 1) + ((b >> 3) & 1);
    a1 = ((b >> 4) & 1) + ((b >> 5) & 1);
    b1 = ((b >> 6) & 1) + ((b >> 7) & 1);
    out256[2 * i]     = (a0 - b0 + MLKEM_Q) % MLKEM_Q;
    out256[2 * i + 1] = (a1 - b1 + MLKEM_Q) % MLKEM_Q;
  }
}

// Decode 384 bytes -> 256 12-bit coefficients; returns FALSE if any coeff >= 3329
Bool MlKemDecode12(U8 *in384, I64 *out256) {
  I64 i, c0, c1;
  for (i = 0; i < 128; i++) {
    c0 = in384[3 * i] | ((in384[3 * i + 1] & 0x0F) << 8);
    c1 = (in384[3 * i + 1] >> 4) | (in384[3 * i + 2] << 4);
    if (c0 >= MLKEM_Q || c1 >= MLKEM_Q) return FALSE;
    out256[2 * i] = c0;
    out256[2 * i + 1] = c1;
  }
  return TRUE;
}

I64 MlKemCompress(I64 x, I64 d) {
  return (((x << d) + 1664) / MLKEM_Q) & ((1 << d) - 1);
}

// Pack 256 compressed 10-bit coefficients into 320 bytes
U0 MlKemEncode10(I64 *f256, U8 *out320) {
  I64 i, c0, c1, c2, c3;
  for (i = 0; i < 64; i++) {
    c0 = MlKemCompress(f256[4 * i + 0], 10);
    c1 = MlKemCompress(f256[4 * i + 1], 10);
    c2 = MlKemCompress(f256[4 * i + 2], 10);
    c3 = MlKemCompress(f256[4 * i + 3], 10);
    out320[5 * i + 0] = c0 & 0xFF;
    out320[5 * i + 1] = ((c0 >> 8) | (c1 << 2)) & 0xFF;
    out320[5 * i + 2] = ((c1 >> 6) | (c2 << 4)) & 0xFF;
    out320[5 * i + 3] = ((c2 >> 4) | (c3 << 6)) & 0xFF;
    out320[5 * i + 4] = (c3 >> 2) & 0xFF;
  }
}

// Pack 256 compressed 4-bit coefficients into 128 bytes
U0 MlKemEncode4(I64 *f256, U8 *out128) {
  I64 i, c0, c1;
  for (i = 0; i < 128; i++) {
    c0 = MlKemCompress(f256[2 * i], 4);
    c1 = MlKemCompress(f256[2 * i + 1], 4);
    out128[i] = c0 | (c1 << 4);
  }
}

// FIPS 203 Algorithm 17: ML-KEM-768 Encapsulation (ek1184 -> ct1088, ss32).
// Returns TRUE on valid encapsulation key, FALSE if ek fails modulus check.
Bool MlKem768Encaps(U8 *ek1184, U8 *ct1088, U8 *ss32) {
  I64 t_hat[3 * 256], y_hat[3 * 256], a_ij[256], u[256], e[256], v[256];
  U8 m[32], mh[64], kr[64], *rho;
  I64 i, j, bit;

  MlKemInit;
  for (i = 0; i < 3; i++) {
    if (!MlKemDecode12(ek1184 + i * 384, t_hat + i * 256))
      return FALSE;
  }
  rho = ek1184 + 1152;

  // m <- CSPRNG(32); (K, r) = G(m || H(ek))
  CSPRNG(m, 32);
  MemCpy(mh, m, 32);
  Sha3_256(ek1184, MLKEM768_EK, mh + 32);
  Sha3_512(mh, 64, kr);
  MemCpy(ss32, kr, 32); // K

  // Sample y[0..2] with nonces 0..2 and transform to NTT domain
  for (i = 0; i < 3; i++) {
    MlKemSampleCbd2(kr + 32, i, y_hat + i * 256);
    MlKemNtt(y_hat + i * 256);
  }

  // Compute u[i] = INTT(sum_j A^T[i][j] * y_hat[j]) + e1[i] and encode 10-bit
  for (i = 0; i < 3; i++) {
    MemSet(u, 0, 256 * sizeof(I64));
    for (j = 0; j < 3; j++) {
      // A_hat[j][i] is sampled with (rho || i || j) per FIPS 203 Alg 14
      MlKemSampleNtt(rho, i, j, a_ij);
      MlKemMulAccNtt(u, a_ij, y_hat + j * 256);
    }
    MlKemIntt(u);
    MlKemSampleCbd2(kr + 32, 3 + i, e);
    for (j = 0; j < 256; j++) u[j] = (u[j] + e[j]) % MLKEM_Q;
    MlKemEncode10(u, ct1088 + i * 320);
  }

  // Compute v = INTT(sum_j t_hat[j] * y_hat[j]) + e2 + Decompress_1(m)
  MemSet(v, 0, 256 * sizeof(I64));
  for (j = 0; j < 3; j++)
    MlKemMulAccNtt(v, t_hat + j * 256, y_hat + j * 256);
  MlKemIntt(v);
  MlKemSampleCbd2(kr + 32, 6, e);
  for (i = 0; i < 32; i++) {
    for (bit = 0; bit < 8; bit++) {
      j = i * 8 + bit;
      v[j] = (v[j] + e[j] + (((m[i] >> bit) & 1) * 1665)) % MLKEM_Q;
    }
  }
  MlKemEncode4(v, ct1088 + 960);
  // Zeroize secret randomness and noise polynomials
  CtMemZero(m, 32);
  CtMemZero(mh, 64);
  CtMemZero(kr, 64);
  CtMemZero(y_hat, 3 * 256 * sizeof(I64));
  CtMemZero(e, 256 * sizeof(I64));
  return TRUE;
}

#endif
