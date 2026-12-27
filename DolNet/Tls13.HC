// DolNet/Tls13.HC -- Pure-HolyC RFC 8446 TLS 1.3 Server + Shared QUIC Handshake
// Supports TLS_AES_128_GCM_SHA256 (0x1301) and TLS_CHACHA20_POLY1305_SHA256 (0x1303),
// X25519 ECDHE, Ed25519 certificates, HelloRetryRequest (for PQ-default OpenSSL 3.5+/4.x),
// SNI, ALPN (http/1.1, h3), and QUIC transport parameters (0x0039).

#ifndef DOLNET_TLS13_HC
#define DOLNET_TLS13_HC

#include "/DolNet/Crypto.HC"
#include "/DolNet/MlKem.HC"

#define TLS_CT_CCS       20
#define TLS_CT_ALERT     21
#define TLS_CT_HANDSHAKE 22
#define TLS_CT_APPDATA   23

#define TLS_HS_CLIENT_HELLO 1
#define TLS_HS_SERVER_HELLO 2
#define TLS_HS_ENC_EXT      8
#define TLS_HS_CERT         11
#define TLS_HS_CERT_VERIFY  15
#define TLS_HS_FINISHED     20

#define TLS_CS_AES_128_GCM 0x1301
#define TLS_CS_CHACHA20    0x1303

#define TLS_GROUP_X25519          0x001D
#define TLS_GROUP_X25519MLKEM768  0x11EC
#define TLS_SIG_ECDSA_P256        0x0403
#define TLS_SIG_ECDSA_P384        0x0503
#define TLS_SIG_ED25519           0x0807

#define TLS_EXT_SNI        0x0000
#define TLS_EXT_SIG_ALGS   0x000D
#define TLS_EXT_ALPN       0x0010
#define TLS_EXT_SUP_GROUPS 0x000A
#define TLS_EXT_SUP_VERS   0x002B
#define TLS_EXT_KEY_SHARE  0x0033
#define TLS_EXT_QUIC_TP    0x0039

#define TLS_MAX_REC_PT     16384
#define TLS_MAX_REC_WIRE   (TLS_MAX_REC_PT + 512)

// RFC 8446 Sec. 4.1.3 SHA-256("HelloRetryRequest") magic ServerHello.random
U8 g_tls_hrr_random[32] = {
  0xCF,0x21,0xAD,0x74,0xE5,0x9A,0x61,0x11,0xBE,0x1D,0x8C,0x02,0x1E,0x65,0xB8,0x91,
  0xC2,0xA2,0x11,0x16,0x7A,0xBB,0x8C,0x5E,0x07,0x9E,0x09,0xE2,0xC8,0xA8,0x33,0x9C
};

// RFC 8446 Sec. 4.4.3 server CertificateVerify context prefix (33 bytes)
U8 *g_tls_cv_ctx = "TLS 1.3, server CertificateVerify";

#define TLS_MAX_CHAIN      4

// Server TLS configuration (shared across all accepted TCP & QUIC connections)
// Supports either loaded real PEM certificate chains + PKCS#8/SEC1 keys (Ed25519,
// ECDSA P-256, ECDSA P-384 -- e.g. Let's Encrypt / CA-issued certs) OR automatic
// self-signed Ed25519 + P-256 + lazy P-384 identities.
class CTlsCtx {
  Bool has_pem;
  U16 pem_sig_alg;
  U8 pem_priv[48];
  U8 pem_ed_pub[32];
  U8 *pem_chain[TLS_MAX_CHAIN];
  I64 pem_chain_len[TLS_MAX_CHAIN];
  I64 pem_chain_cnt;
  U8 ed_seed[32];
  U8 ed_pub[32];
  U8 cert_der[1024];
  I64 cert_len;
  U8 p256_priv[32];
  U8 p256_pub[65];
  U8 p256_cert_der[1024];
  I64 p256_cert_len;
  Bool p384_ready;
  U8 p384_priv[48];
  U8 p384_pub[97];
  U8 p384_cert_der[1024];
  I64 p384_cert_len;
  U8 alpn[32];      // Preferred ALPN to negotiate (e.g. "http/1.1" or "h3")
};

U0 TlsCtxFree(CTlsCtx *ctx) {
  I64 i;
  if (!ctx) return;
  for (i = 0; i < ctx->pem_chain_cnt; i++) {
    if (ctx->pem_chain[i]) Free(ctx->pem_chain[i]);
    ctx->pem_chain[i] = NULL;
  }
  ctx->pem_chain_cnt = 0;
  CtMemZero(ctx->pem_priv, 48);
  CtMemZero(ctx->ed_seed, 32);
  CtMemZero(ctx->p256_priv, 32);
  CtMemZero(ctx->p384_priv, 48);
}

// Load real PEM certificate chain (leaf + up to 3 intermediates) and PKCS#8/SEC1
// private key (Ed25519, ECDSA P-256, or ECDSA P-384) from memory strings.
Bool TlsCtxLoadPem(CTlsCtx *ctx, U8 *cert_pem, U8 *key_pem, U8 *alpn="http/1.1") {
  U8 *der_tmp, *cur, *nxt;
  I64 dlen, kind;
  if (!ctx || !cert_pem || !key_pem) return FALSE;
  MemSet(ctx, 0, sizeof(CTlsCtx));
  der_tmp = MAlloc(8192);
  // 1. Parse private key PEM
  dlen = PemNextDer(key_pem, &nxt, der_tmp, 8192);
  if (dlen <= 0) { Free(der_tmp); return FALSE; }
  kind = DerParsePrivateKey(der_tmp, dlen, ctx->pem_priv);
  CtMemZero(der_tmp, dlen);
  if (kind == 1) {
    ctx->pem_sig_alg = TLS_SIG_ED25519;
    Ed25519KeyPair(ctx->pem_priv, ctx->pem_ed_pub);
  } else if (kind == 2) {
    ctx->pem_sig_alg = TLS_SIG_ECDSA_P256;
  } else if (kind == 3) {
    ctx->pem_sig_alg = TLS_SIG_ECDSA_P384;
  } else {
    Free(der_tmp);
    return FALSE;
  }
  // 2. Parse certificate chain (1..TLS_MAX_CHAIN certs in order: leaf first)
  cur = cert_pem;
  while (cur && *cur && ctx->pem_chain_cnt < TLS_MAX_CHAIN) {
    dlen = PemNextDer(cur, &nxt, der_tmp, 8192);
    if (dlen <= 0) break;
    ctx->pem_chain[ctx->pem_chain_cnt] = MAlloc(dlen);
    MemCpy(ctx->pem_chain[ctx->pem_chain_cnt], der_tmp, dlen);
    ctx->pem_chain_len[ctx->pem_chain_cnt] = dlen;
    ctx->pem_chain_cnt++;
    cur = nxt;
  }
  Free(der_tmp);
  if (ctx->pem_chain_cnt <= 0) { TlsCtxFree(ctx); return FALSE; }
  ctx->has_pem = TRUE;
  if (alpn && StrLen(alpn) < 32) StrCpy(ctx->alpn, alpn);
  return TRUE;
}

Bool TlsCtxLoadPemFiles(CTlsCtx *ctx, U8 *cert_path, U8 *key_path, U8 *alpn="http/1.1") {
  U8 *cpem, *kpem;
  I64 csz = 0, ksz = 0;
  Bool ok;
  if (!cert_path || !key_path || !FileFind(cert_path) || !FileFind(key_path))
    return FALSE;
  cpem = FileRead(cert_path, &csz);
  kpem = FileRead(key_path, &ksz);
  if (!cpem || !kpem) { if (cpem) Free(cpem); if (kpem) Free(kpem); return FALSE; }
  ok = TlsCtxLoadPem(ctx, cpem, kpem, alpn);
  CtMemZero(kpem, ksz);
  Free(cpem);
  Free(kpem);
  return ok;
}

U0 TlsCtxEnsureP384(CTlsCtx *ctx) {
  if (ctx->p384_ready) return;
  EcdsaP384KeyGen(ctx->p384_priv, ctx->p384_pub);
  ctx->p384_cert_len = X509GenSelfSignedP384(ctx->p384_priv, ctx->p384_pub,
                                             ctx->p384_cert_der, 1024);
  ctx->p384_ready = TRUE;
}

U0 TlsCtxInitSelfSigned(CTlsCtx *ctx, U8 *alpn="http/1.1") {
  MemSet(ctx, 0, sizeof(CTlsCtx));
  CSPRNG(ctx->ed_seed, 32);
  Ed25519KeyPair(ctx->ed_seed, ctx->ed_pub);
  ctx->cert_len = X509GenSelfSignedEd25519(ctx->ed_seed, ctx->ed_pub,
                                           ctx->cert_der, 1024);
  EcdsaP256KeyGen(ctx->p256_priv, ctx->p256_pub);
  ctx->p256_cert_len = X509GenSelfSignedP256(ctx->p256_priv, ctx->p256_pub,
                                             ctx->p256_cert_der, 1024);
  if (alpn && StrLen(alpn) < 32) StrCpy(ctx->alpn, alpn);
}

// AEAD cipher state for one direction of TLS 1.3 record traffic
class CTlsKeyState {
  Bool active;
  U16 cipher;
  U8 key[32];
  U8 iv[12];
  U64 seq;
};

U0 TlsDeriveTrafficKeys(CTlsKeyState *ks, U16 cipher, U8 *secret32) {
  I64 klen = 16;
  if (cipher == TLS_CS_CHACHA20) klen = 32;
  ks->active = TRUE;
  ks->cipher = cipher;
  ks->seq = 0;
  HkdfExpandLabel(secret32, "key", NULL, 0, ks->key, klen);
  HkdfExpandLabel(secret32, "iv", NULL, 0, ks->iv, 12);
}

U0 TlsMakeNonce(U8 *iv12, U64 seq, U8 *nonce12) {
  U8 sb[8];
  I64 i;
  MemCpy(nonce12, iv12, 12);
  Be64W(sb, seq);
  for (i = 0; i < 8; i++) nonce12[4 + i] ^= sb[i];
}

// ---- Shared TLS 1.3 Handshake Engine (used by both TCP TLS & QUIC v1) ----

class CTlsHs {
  CTlsCtx *ctx;
  Bool is_quic;
  Bool need_hrr;
  Bool hrr_sent;
  U16 cipher;
  U16 sig_alg;
  U8 legacy_sid[32];
  I64 legacy_sid_len;
  U8 client_x25519[32];
  Bool got_x25519;
  U8 client_mlkem_ek[MLKEM768_EK];
  Bool got_pq_hybrid;
  U16 key_group;
  U8 server_x25519_priv[32];
  U8 server_x25519_pub[32];
  U8 sni[128];
  U8 alpn_neg[32];
  // Optional QUIC transport parameters (0x0039)
  U8 peer_quic_tp[256];
  I64 peer_quic_tp_len;
  U8 local_quic_tp[256];
  I64 local_quic_tp_len;
  // Running SHA-256 transcript & TLS 1.3 secrets
  CSha256 tr;
  U8 hs_secret[32];
  U8 c_hs_secret[32];
  U8 s_hs_secret[32];
  U8 c_ap_secret[32];
  U8 s_ap_secret[32];
  U8 c_fin_expected[32];
};

U0 TlsHsInit(CTlsHs *hs, CTlsCtx *ctx, Bool is_quic=FALSE) {
  MemSet(hs, 0, sizeof(CTlsHs));
  hs->ctx = ctx;
  hs->is_quic = is_quic;
  Sha256Init(&hs->tr);
}

// Parse a ClientHello handshake message (including 4-byte HS header).
// Returns: 1 = ready for ServerHello, 2 = send HelloRetryRequest for X25519, <0 = error.
I64 TlsHsConsumeClientHello(CTlsHs *hs, U8 *msg, I64 mlen) {
  I64 p, sid_len, cs_len, cs_end, comp_len, ext_len, ext_end;
  I64 etype, elen, epos, ks_len, ks_end, grp, klen;
  I64 vlen, vpos, alpn_len, alpn_end, plen, slen;
  U16 cs;
  Bool has_tls13 = FALSE, has_aes = FALSE, has_chacha = FALSE;
  Bool has_x25519_grp = FALSE, has_ed25519 = FALSE, has_p256 = FALSE, has_p384 = FALSE;
  U8 ch1_hash[32], mh[36];

  if (mlen < 42 || msg[0] != TLS_HS_CLIENT_HELLO) return -1;
  // 4B HS header + 2B legacy_version + 32B random
  p = 4 + 2 + 32;
  sid_len = msg[p++];
  if (sid_len > 32 || p + sid_len + 2 > mlen) return -2;
  hs->legacy_sid_len = sid_len;
  if (sid_len > 0) MemCpy(hs->legacy_sid, msg + p, sid_len);
  p += sid_len;

  // Cipher suites
  cs_len = Be16R(msg + p); p += 2;
  if (p + cs_len > mlen) return -3;
  cs_end = p + cs_len;
  while (p + 2 <= cs_end) {
    cs = Be16R(msg + p); p += 2;
    if (cs == TLS_CS_AES_128_GCM) has_aes = TRUE;
    else if (cs == TLS_CS_CHACHA20) has_chacha = TRUE;
  }
  p = cs_end;
  // Prefer AES-128-GCM (mandatory in RFC 8446 & QUIC), fallback to ChaCha20
  if (has_aes) hs->cipher = TLS_CS_AES_128_GCM;
  else if (has_chacha) hs->cipher = TLS_CS_CHACHA20;
  else return -4;

  // Legacy compression methods
  if (p >= mlen) return -5;
  comp_len = msg[p++];
  p += comp_len;
  if (p + 2 > mlen) return -6;

  // Extensions
  ext_len = Be16R(msg + p); p += 2;
  if (p + ext_len > mlen) return -7;
  ext_end = p + ext_len;
  hs->got_x25519 = FALSE;
  hs->got_pq_hybrid = FALSE;

  while (p + 4 <= ext_end) {
    etype = Be16R(msg + p);
    elen = Be16R(msg + p + 2);
    p += 4;
    if (p + elen > ext_end) return -8;
    epos = p;

    if (etype == TLS_EXT_SUP_VERS && elen >= 3) {
      vlen = msg[epos];
      vpos = epos + 1;
      while (vpos + 2 <= epos + 1 + vlen && vpos + 2 <= p + elen) {
        if (Be16R(msg + vpos) == 0x0304) has_tls13 = TRUE;
        vpos += 2;
      }
    } else if (etype == TLS_EXT_SUP_GROUPS && elen >= 4) {
      vlen = Be16R(msg + epos);
      vpos = epos + 2;
      while (vpos + 2 <= epos + 2 + vlen && vpos + 2 <= p + elen) {
        if (Be16R(msg + vpos) == TLS_GROUP_X25519) has_x25519_grp = TRUE;
        vpos += 2;
      }
    } else if (etype == TLS_EXT_KEY_SHARE && elen >= 2) {
      ks_len = Be16R(msg + epos);
      vpos = epos + 2;
      ks_end = vpos + ks_len;
      if (ks_end > p + elen) ks_end = p + elen;
      while (vpos + 4 <= ks_end) {
        grp = Be16R(msg + vpos);
        klen = Be16R(msg + vpos + 2);
        vpos += 4;
        if (vpos + klen > ks_end) break;
        if (grp == TLS_GROUP_X25519MLKEM768 && klen == MLKEM768_EK + 32) {
          // RFC 10024: client key_share = ML-KEM-768 ek(1184B) || X25519 pub(32B)
          MemCpy(hs->client_mlkem_ek, msg + vpos, MLKEM768_EK);
          MemCpy(hs->client_x25519, msg + vpos + MLKEM768_EK, 32);
          hs->got_pq_hybrid = TRUE;
          hs->got_x25519 = TRUE;
        } else if (grp == TLS_GROUP_X25519 && klen == 32 && !hs->got_pq_hybrid) {
          MemCpy(hs->client_x25519, msg + vpos, 32);
          hs->got_x25519 = TRUE;
        }
        vpos += klen;
      }
    } else if (etype == TLS_EXT_SNI && elen >= 5) {
      // list_len(2) + name_type(1, 0=host_name) + host_len(2) + host
      if (msg[epos + 2] == 0) {
        slen = Be16R(msg + epos + 3);
        if (slen > 0 && slen < 127 && 5 + slen <= elen) {
          MemCpy(hs->sni, msg + epos + 5, slen);
          hs->sni[slen] = 0;
        }
      }
    } else if (etype == TLS_EXT_ALPN && elen >= 3 && hs->ctx->alpn[0]) {
      alpn_len = Be16R(msg + epos);
      vpos = epos + 2;
      alpn_end = vpos + alpn_len;
      if (alpn_end > p + elen) alpn_end = p + elen;
      while (vpos < alpn_end) {
        plen = msg[vpos++];
        if (vpos + plen > alpn_end) break;
        if (plen == StrLen(hs->ctx->alpn) &&
            !MemCmp(msg + vpos, hs->ctx->alpn, plen)) {
          MemCpy(hs->alpn_neg, msg + vpos, plen);
          hs->alpn_neg[plen] = 0;
        }
        vpos += plen;
      }
    } else if (etype == TLS_EXT_SIG_ALGS && elen >= 4) {
      vlen = Be16R(msg + epos);
      vpos = epos + 2;
      while (vpos + 2 <= epos + 2 + vlen && vpos + 2 <= p + elen) {
        cs = Be16R(msg + vpos);
        if (cs == TLS_SIG_ED25519) has_ed25519 = TRUE;
        else if (cs == TLS_SIG_ECDSA_P384) has_p384 = TRUE;
        else if (cs == TLS_SIG_ECDSA_P256) has_p256 = TRUE;
        vpos += 2;
      }
    } else if (etype == TLS_EXT_QUIC_TP && elen > 0 && elen <= 256) {
      MemCpy(hs->peer_quic_tp, msg + epos, elen);
      hs->peer_quic_tp_len = elen;
    }
    p += elen;
  }

  if (!has_tls13) return -9;
  if (hs->ctx->has_pem) {
    hs->sig_alg = hs->ctx->pem_sig_alg;
  } else {
    if (has_ed25519) hs->sig_alg = TLS_SIG_ED25519;
    else if (has_p256) hs->sig_alg = TLS_SIG_ECDSA_P256;
    else if (has_p384) hs->sig_alg = TLS_SIG_ECDSA_P384;
    else hs->sig_alg = TLS_SIG_ECDSA_P256;
  }

  if (!hs->got_x25519) {
    if (hs->hrr_sent || !has_x25519_grp) return -10;
    // RFC 8446 Sec. 4.4.1: replace CH1 in transcript with synthetic message_hash
    Sha256(msg, mlen, ch1_hash);
    Sha256Init(&hs->tr);
    mh[0] = 0xFE; mh[1] = 0x00; mh[2] = 0x00; mh[3] = 0x20;
    MemCpy(mh + 4, ch1_hash, 32);
    Sha256Update(&hs->tr, mh, 36);
    hs->need_hrr = TRUE;
    return 2;
  }

  Sha256Update(&hs->tr, msg, mlen);
  hs->need_hrr = FALSE;
  return 1;
}

// Build HelloRetryRequest (when ConsumeClientHello returned 2).
I64 TlsHsBuildHelloRetryRequest(CTlsHs *hs, U8 *out, I64 cap) {
  I64 p = 4, bstart, blen, ext_pos, ext_len;
  if (cap < 128) return -1;
  out[0] = TLS_HS_SERVER_HELLO;
  bstart = p;
  // legacy_version = 0x0303
  out[p++] = 0x03; out[p++] = 0x03;
  // HRR magic random
  MemCpy(out + p, g_tls_hrr_random, 32); p += 32;
  // legacy_session_id_echo
  out[p++] = hs->legacy_sid_len;
  if (hs->legacy_sid_len > 0) {
    MemCpy(out + p, hs->legacy_sid, hs->legacy_sid_len);
    p += hs->legacy_sid_len;
  }
  Be16W(out + p, hs->cipher); p += 2;
  out[p++] = 0x00; // legacy_compression_method
  // Extensions: supported_versions (6B) + key_share selected_group X25519 (6B)
  ext_pos = p; p += 2;
  Be16W(out + p, TLS_EXT_SUP_VERS); p += 2;
  Be16W(out + p, 2); p += 2;
  Be16W(out + p, 0x0304); p += 2;
  Be16W(out + p, TLS_EXT_KEY_SHARE); p += 2;
  Be16W(out + p, 2); p += 2;
  Be16W(out + p, TLS_GROUP_X25519); p += 2;
  ext_len = p - ext_pos - 2;
  Be16W(out + ext_pos, ext_len);
  blen = p - bstart;
  out[1] = (blen >> 16) & 0xFF;
  out[2] = (blen >> 8) & 0xFF;
  out[3] = blen & 0xFF;

  Sha256Update(&hs->tr, out, p);
  hs->hrr_sent = TRUE;
  hs->need_hrr = FALSE;
  return p;
}

// Build ServerHello, update transcript, and derive handshake traffic secrets.
// Automatically negotiates Post-Quantum X25519MLKEM768 (0x11EC) when offered!
I64 TlsHsBuildServerHello(CTlsHs *hs, U8 *out, I64 cap) {
  I64 p = 4, bstart, blen, ext_pos, ext_len, sh_len;
  U8 shared[64], kem_ct[MLKEM768_CT], zeros[32], empty_hash[32], early[32], derived[32], th_sh[32];
  Bool use_pq = FALSE;
  if (cap < 1536) return -1;

  // Ephemeral X25519 key pair (+ optional FIPS 203 ML-KEM-768 encapsulation)
  CSPRNG(hs->server_x25519_priv, 32);
  X25519Base(hs->server_x25519_pub, hs->server_x25519_priv);

  if (hs->got_pq_hybrid) {
    if (MlKem768Encaps(hs->client_mlkem_ek, kem_ct, shared)) {
      // RFC 10024: shared_secret = ML-KEM-768 ss(32B) || X25519 ss(32B)
      X25519(shared + 32, hs->server_x25519_priv, hs->client_x25519);
      // RFC 7748 Sec. 6.1 / RFC 8446 Sec. 7.4.2: reject all-zero X25519 low-order point
      if (CtIsAllZero(shared + 32, 32)) {
        CtMemZero(shared, 64);
        CtMemZero(hs->server_x25519_priv, 32);
        return -3;
      }
      sh_len = 64;
      hs->key_group = TLS_GROUP_X25519MLKEM768;
      use_pq = TRUE;
    } else {
      CtMemZero(hs->server_x25519_priv, 32);
      return -2;
    }
  } else {
    X25519(shared, hs->server_x25519_priv, hs->client_x25519);
    if (CtIsAllZero(shared, 32)) {
      CtMemZero(shared, 32);
      CtMemZero(hs->server_x25519_priv, 32);
      return -3;
    }
    sh_len = 32;
    hs->key_group = TLS_GROUP_X25519;
  }

  out[0] = TLS_HS_SERVER_HELLO;
  bstart = p;
  out[p++] = 0x03; out[p++] = 0x03; // legacy_version = TLS 1.2
  CSPRNG(out + p, 32); p += 32;     // server random
  out[p++] = hs->legacy_sid_len;
  if (hs->legacy_sid_len > 0) {
    MemCpy(out + p, hs->legacy_sid, hs->legacy_sid_len);
    p += hs->legacy_sid_len;
  }
  Be16W(out + p, hs->cipher); p += 2;
  out[p++] = 0x00;

  // Extensions: supported_versions (0x0304) + key_share (X25519MLKEM768 or X25519)
  ext_pos = p; p += 2;
  Be16W(out + p, TLS_EXT_SUP_VERS); p += 2;
  Be16W(out + p, 2); p += 2;
  Be16W(out + p, 0x0304); p += 2;
  Be16W(out + p, TLS_EXT_KEY_SHARE); p += 2;
  if (use_pq) {
    // RFC 10024: server key_share = ML-KEM-768 ct(1088B) || X25519 pub(32B) = 1120B
    Be16W(out + p, 4 + MLKEM768_CT + 32); p += 2;
    Be16W(out + p, TLS_GROUP_X25519MLKEM768); p += 2;
    Be16W(out + p, MLKEM768_CT + 32); p += 2;
    MemCpy(out + p, kem_ct, MLKEM768_CT); p += MLKEM768_CT;
    MemCpy(out + p, hs->server_x25519_pub, 32); p += 32;
  } else {
    Be16W(out + p, 36); p += 2;
    Be16W(out + p, TLS_GROUP_X25519); p += 2;
    Be16W(out + p, 32); p += 2;
    MemCpy(out + p, hs->server_x25519_pub, 32); p += 32;
  }
  ext_len = p - ext_pos - 2;
  Be16W(out + ext_pos, ext_len);

  blen = p - bstart;
  out[1] = (blen >> 16) & 0xFF;
  out[2] = (blen >> 8) & 0xFF;
  out[3] = blen & 0xFF;

  // Update transcript and run RFC 8446 Sec. 7.1 handshake key schedule
  Sha256Update(&hs->tr, out, p);
  Sha256Final(&hs->tr, th_sh);
  MemSet(zeros, 0, 32);
  Sha256("", 0, empty_hash);
  HkdfExtract(zeros, 32, zeros, 32, early);
  HkdfExpandLabel(early, "derived", empty_hash, 32, derived, 32);
  HkdfExtract(derived, 32, shared, sh_len, hs->hs_secret);
  HkdfExpandLabel(hs->hs_secret, "c hs traffic", th_sh, 32, hs->c_hs_secret, 32);
  HkdfExpandLabel(hs->hs_secret, "s hs traffic", th_sh, 32, hs->s_hs_secret, 32);
  CtMemZero(shared, 64);
  CtMemZero(early, 32);
  CtMemZero(derived, 32);
  CtMemZero(hs->server_x25519_priv, 32);
  return p;
}

// Build EncryptedExtensions + Certificate + CertificateVerify + ServerFinished.
// Updates transcript and derives application traffic secrets + expected client Finished.
I64 TlsHsBuildServerEncFlight(CTlsHs *hs, U8 *out, I64 cap) {
  I64 p = 0, msg_start, ext_pos, ext_len, blen, alen, i;
  I64 cert_list_len, clen, sig_len, total_cert_bytes;
  U8 *cder;
  U8 th[32], cv_in[130], cv_hash[48], sig[120], fin_key[32], verify[32];
  U8 zeros[32], empty_hash[32], derived[32], master[32], c_fin_key[32];

  if (hs->ctx->has_pem) {
    total_cert_bytes = 0;
    for (i = 0; i < hs->ctx->pem_chain_cnt; i++)
      total_cert_bytes += 3 + hs->ctx->pem_chain_len[i] + 2;
    cder = NULL;
    clen = total_cert_bytes;
  } else if (hs->sig_alg == TLS_SIG_ECDSA_P384) {
    TlsCtxEnsureP384(hs->ctx);
    cder = hs->ctx->p384_cert_der;
    clen = hs->ctx->p384_cert_len;
    total_cert_bytes = 3 + clen + 2;
  } else if (hs->sig_alg == TLS_SIG_ECDSA_P256) {
    cder = hs->ctx->p256_cert_der;
    clen = hs->ctx->p256_cert_len;
    total_cert_bytes = 3 + clen + 2;
  } else {
    cder = hs->ctx->cert_der;
    clen = hs->ctx->cert_len;
    total_cert_bytes = 3 + clen + 2;
  }
  if (cap < total_cert_bytes + 512) return -1;

  // 1. EncryptedExtensions
  msg_start = p;
  out[p++] = TLS_HS_ENC_EXT;
  p += 3; // 24-bit length placeholder
  ext_pos = p; p += 2;
  if (hs->alpn_neg[0]) {
    alen = StrLen(hs->alpn_neg);
    Be16W(out + p, TLS_EXT_ALPN); p += 2;
    Be16W(out + p, alen + 3); p += 2;
    Be16W(out + p, alen + 1); p += 2;
    out[p++] = alen;
    MemCpy(out + p, hs->alpn_neg, alen); p += alen;
  }
  if (hs->is_quic && hs->local_quic_tp_len > 0) {
    Be16W(out + p, TLS_EXT_QUIC_TP); p += 2;
    Be16W(out + p, hs->local_quic_tp_len); p += 2;
    MemCpy(out + p, hs->local_quic_tp, hs->local_quic_tp_len);
    p += hs->local_quic_tp_len;
  }
  ext_len = p - ext_pos - 2;
  Be16W(out + ext_pos, ext_len);
  blen = p - msg_start - 4;
  out[msg_start + 1] = (blen >> 16) & 0xFF;
  out[msg_start + 2] = (blen >> 8) & 0xFF;
  out[msg_start + 3] = blen & 0xFF;
  Sha256Update(&hs->tr, out + msg_start, p - msg_start);

  // 2. Certificate (single self-signed cert OR full loaded PEM chain)
  msg_start = p;
  out[p++] = TLS_HS_CERT;
  p += 3;
  out[p++] = 0x00; // certificate_request_context (empty)
  cert_list_len = total_cert_bytes;
  out[p++] = (cert_list_len >> 16) & 0xFF;
  out[p++] = (cert_list_len >> 8) & 0xFF;
  out[p++] = cert_list_len & 0xFF;
  if (hs->ctx->has_pem) {
    for (i = 0; i < hs->ctx->pem_chain_cnt; i++) {
      clen = hs->ctx->pem_chain_len[i];
      out[p++] = (clen >> 16) & 0xFF;
      out[p++] = (clen >> 8) & 0xFF;
      out[p++] = clen & 0xFF;
      MemCpy(out + p, hs->ctx->pem_chain[i], clen); p += clen;
      out[p++] = 0x00; out[p++] = 0x00;
    }
  } else {
    out[p++] = (clen >> 16) & 0xFF;
    out[p++] = (clen >> 8) & 0xFF;
    out[p++] = clen & 0xFF;
    MemCpy(out + p, cder, clen); p += clen;
    out[p++] = 0x00; out[p++] = 0x00; // empty entry extensions
  }
  blen = p - msg_start - 4;
  out[msg_start + 1] = (blen >> 16) & 0xFF;
  out[msg_start + 2] = (blen >> 8) & 0xFF;
  out[msg_start + 3] = blen & 0xFF;
  Sha256Update(&hs->tr, out + msg_start, p - msg_start);

  // 3. CertificateVerify (Ed25519 / ECDSA-P256-SHA256 / ECDSA-P384-SHA384)
  Sha256Final(&hs->tr, th);
  MemSet(cv_in, 0x20, 64);
  MemCpy(cv_in + 64, g_tls_cv_ctx, 33);
  cv_in[97] = 0x00;
  MemCpy(cv_in + 98, th, 32);
  if (hs->ctx->has_pem) {
    if (hs->sig_alg == TLS_SIG_ECDSA_P384) {
      Sha384(cv_in, 130, cv_hash);
      sig_len = EcdsaP384SignDer(hs->ctx->pem_priv, cv_hash, sig);
    } else if (hs->sig_alg == TLS_SIG_ECDSA_P256) {
      Sha256(cv_in, 130, cv_hash);
      sig_len = EcdsaP256SignDer(hs->ctx->pem_priv, cv_hash, sig);
    } else {
      Ed25519Sign(hs->ctx->pem_priv, hs->ctx->pem_ed_pub, cv_in, 130, sig);
      sig_len = 64;
    }
  } else if (hs->sig_alg == TLS_SIG_ECDSA_P384) {
    Sha384(cv_in, 130, cv_hash);
    sig_len = EcdsaP384SignDer(hs->ctx->p384_priv, cv_hash, sig);
  } else if (hs->sig_alg == TLS_SIG_ECDSA_P256) {
    Sha256(cv_in, 130, cv_hash);
    sig_len = EcdsaP256SignDer(hs->ctx->p256_priv, cv_hash, sig);
  } else {
    Ed25519Sign(hs->ctx->ed_seed, hs->ctx->ed_pub, cv_in, 130, sig);
    sig_len = 64;
  }

  msg_start = p;
  out[p++] = TLS_HS_CERT_VERIFY;
  blen = 4 + sig_len;
  out[p++] = (blen >> 16) & 0xFF;
  out[p++] = (blen >> 8) & 0xFF;
  out[p++] = blen & 0xFF;
  Be16W(out + p, hs->sig_alg); p += 2;
  Be16W(out + p, sig_len); p += 2;
  MemCpy(out + p, sig, sig_len); p += sig_len;
  Sha256Update(&hs->tr, out + msg_start, p - msg_start);

  // 4. Server Finished
  Sha256Final(&hs->tr, th);
  HkdfExpandLabel(hs->s_hs_secret, "finished", NULL, 0, fin_key, 32);
  HmacSha256(fin_key, 32, th, 32, verify);
  msg_start = p;
  out[p++] = TLS_HS_FINISHED;
  out[p++] = 0x00; out[p++] = 0x00; out[p++] = 32;
  MemCpy(out + p, verify, 32); p += 32;
  Sha256Update(&hs->tr, out + msg_start, p - msg_start);

  // Derive application traffic secrets & expected client Finished MAC
  Sha256Final(&hs->tr, th);
  MemSet(zeros, 0, 32);
  Sha256("", 0, empty_hash);
  HkdfExpandLabel(hs->hs_secret, "derived", empty_hash, 32, derived, 32);
  HkdfExtract(derived, 32, zeros, 32, master);
  HkdfExpandLabel(master, "c ap traffic", th, 32, hs->c_ap_secret, 32);
  HkdfExpandLabel(master, "s ap traffic", th, 32, hs->s_ap_secret, 32);

  HkdfExpandLabel(hs->c_hs_secret, "finished", NULL, 0, c_fin_key, 32);
  HmacSha256(c_fin_key, 32, th, 32, hs->c_fin_expected);
  CtMemZero(fin_key, 32);
  CtMemZero(c_fin_key, 32);
  CtMemZero(derived, 32);
  CtMemZero(master, 32);
  CtMemZero(hs->hs_secret, 32);
  return p;
}

Bool TlsHsVerifyClientFinished(CTlsHs *hs, U8 *msg, I64 mlen) {
  if (mlen != 36) return FALSE;
  if (msg[0] != TLS_HS_FINISHED) return FALSE;
  if (msg[1] != 0 || msg[2] != 0 || msg[3] != 32) return FALSE;
  return CtMemEq(msg + 4, hs->c_fin_expected, 32);
}

// ---- TCP TLS 1.3 Record Connection ----

class CTlsConn {
  I64 sock;
  CTlsCtx *ctx;
  CTlsHs hs;
  CTlsKeyState rx_key;
  CTlsKeyState tx_key;
  Bool hs_done;
  Bool closed;
  I64 ccs_seen;
  // Decrypted application-data read buffer
  U8 *app_buf;
  I64 app_pos;
  I64 app_len;
  // Scratch record buffers (heap-allocated so CTlsConn stays light on stack)
  U8 *rx_raw;
  U8 *rx_pt;
  U8 *tx_raw;
};

I64 TlsSockReadExact(I64 sock, U8 *buf, I64 n) {
  I64 got = 0, r;
  while (got < n) {
    r = NetRead(sock, buf + got, n - got);
    if (r <= 0) return -1;
    got += r;
  }
  return got;
}

I64 TlsSockWriteAll(I64 sock, U8 *buf, I64 n) {
  I64 sent = 0, w;
  while (sent < n) {
    w = NetWrite(sock, buf + sent, n - sent);
    if (w <= 0) return -1;
    sent += w;
  }
  return sent;
}

// Write one TLS record (cleartext if !tx_key.active, AEAD-encrypted otherwise).
I64 TlsWriteRecord(CTlsConn *c, U8 inner_ct, U8 *data, I64 len) {
  U8 hdr[5], nonce[12], tag[16];
  U8 *pt;
  I64 ct_len, rc;

  if (!c->tx_key.active) {
    hdr[0] = inner_ct;
    hdr[1] = 0x03; hdr[2] = 0x03;
    Be16W(hdr + 3, len);
    if (TlsSockWriteAll(c->sock, hdr, 5) < 0) return -1;
    if (len > 0 && TlsSockWriteAll(c->sock, data, len) < 0) return -1;
    return len;
  }

  // Encrypted TLS 1.3 record: [5B outer hdr | encrypted(data || inner_ct) | 16B tag]
  if (len > TLS_MAX_REC_PT) len = TLS_MAX_REC_PT;
  pt = c->tx_raw + 5;
  if (len > 0) MemCpy(pt, data, len);
  pt[len] = inner_ct;

  ct_len = len + 1 + 16;
  hdr[0] = TLS_CT_APPDATA;
  hdr[1] = 0x03; hdr[2] = 0x03;
  Be16W(hdr + 3, ct_len);
  MemCpy(c->tx_raw, hdr, 5);

  TlsMakeNonce(c->tx_key.iv, c->tx_key.seq, nonce);
  c->tx_key.seq++;

  if (c->tx_key.cipher == TLS_CS_AES_128_GCM)
    Aes128GcmEncrypt(c->tx_key.key, nonce, hdr, 5, pt, len + 1, pt, tag);
  else
    ChaCha20Poly1305Encrypt(c->tx_key.key, nonce, hdr, 5, pt, len + 1, pt, tag);
  MemCpy(pt + len + 1, tag, 16);

  rc = TlsSockWriteAll(c->sock, c->tx_raw, 5 + ct_len);
  if (rc < 0) return -1;
  return len;
}

// Read one TLS record; returns inner content type in *ct_out and payload length (>=0), or <0 on error.
I64 TlsReadRecord(CTlsConn *c, U8 *ct_out) {
  U8 hdr[5], nonce[12];
  I64 rlen, pt_len, idx;
  Bool ok;

  while (TRUE) {
    if (TlsSockReadExact(c->sock, hdr, 5) < 0) return -1;
    rlen = Be16R(hdr + 3);
    if (rlen > TLS_MAX_REC_PT + 256) return -2;
    if (rlen > 0 && TlsSockReadExact(c->sock, c->rx_raw, rlen) < 0) return -3;

    // RFC 8446 Sec. 5: allow bounded middlebox ChangeCipherSpec only during handshake
    if (hdr[0] == TLS_CT_CCS) {
      if (c->hs_done || rlen != 1 || c->rx_raw[0] != 0x01 || c->ccs_seen >= 2)
        return -7;
      c->ccs_seen++;
    } else if (!c->rx_key.active) {
      // Cleartext records are only permitted before encryption keys activate
      if (hdr[0] != TLS_CT_HANDSHAKE && hdr[0] != TLS_CT_ALERT) return -8;
      if (rlen > 0) MemCpy(c->rx_pt, c->rx_raw, rlen);
      *ct_out = hdr[0];
      return rlen;
    } else {
      // Once rx_key is active, strictly reject unencrypted non-APPDATA records
      if (hdr[0] != TLS_CT_APPDATA) return -9;
      if (rlen < 17) return -4;
      if (c->rx_key.seq >= 0xFFFFFFFFFFFFFFF0) return -10;
      pt_len = rlen - 16;
      TlsMakeNonce(c->rx_key.iv, c->rx_key.seq, nonce);
      c->rx_key.seq++;
      if (c->rx_key.cipher == TLS_CS_AES_128_GCM)
        ok = Aes128GcmDecrypt(c->rx_key.key, nonce, hdr, 5,
                              c->rx_raw, pt_len, c->rx_raw + pt_len, c->rx_pt);
      else
        ok = ChaCha20Poly1305Decrypt(c->rx_key.key, nonce, hdr, 5,
                                     c->rx_raw, pt_len, c->rx_raw + pt_len, c->rx_pt);
      if (!ok) return -5;
      // Strip trailing zero padding to find inner content type
      idx = pt_len - 1;
      while (idx >= 0 && c->rx_pt[idx] == 0) idx--;
      if (idx < 0) return -6;
      *ct_out = c->rx_pt[idx];
      return idx;
    }
  }
}

// Read one complete TLS handshake message (which may span records or share a record).
I64 TlsReadHandshakeMsg(CTlsConn *c, U8 *out, I64 cap) {
  U8 ct;
  I64 got = 0, r, need = 4;
  U64 b1, b2, b3;
  while (got < need) {
    r = TlsReadRecord(c, &ct);
    if (r <= 0 || ct != TLS_CT_HANDSHAKE) return -1;
    if (got + r > cap) return -2;
    MemCpy(out + got, c->rx_pt, r);
    got += r;
    if (got >= 4) {
      b1 = out[1]; b2 = out[2]; b3 = out[3];
      need = 4 + ((b1 << 16) | (b2 << 8) | b3);
      if (need > cap) return -3;
    }
  }
  return need;
}

U0 TlsSendDummyCcs(CTlsConn *c) {
  U8 ccs[6];
  ccs[0] = TLS_CT_CCS; ccs[1] = 0x03; ccs[2] = 0x03;
  ccs[3] = 0x00; ccs[4] = 0x01; ccs[5] = 0x01;
  TlsSockWriteAll(c->sock, ccs, 6);
}

// Perform server-side TLS 1.3 handshake on an accepted TCP socket.
// Returns allocated CTlsConn* on success, or NULL on handshake failure.
CTlsConn *TlsAccept(I64 sock, CTlsCtx *ctx) {
  CTlsConn *c = CAlloc(sizeof(CTlsConn));
  U8 *hs_buf = MAlloc(8192);
  I64 mlen, rc, sh_len, fl_len, off, chunk;

  c->sock = sock;
  c->ctx = ctx;
  c->app_buf = MAlloc(TLS_MAX_REC_WIRE);
  c->rx_raw = MAlloc(TLS_MAX_REC_WIRE);
  c->rx_pt = MAlloc(TLS_MAX_REC_WIRE);
  c->tx_raw = MAlloc(TLS_MAX_REC_WIRE);
  TlsHsInit(&c->hs, ctx, FALSE);

  // 1. Read ClientHello (and handle HelloRetryRequest if client offered PQ-only key_share)
  mlen = TlsReadHandshakeMsg(c, hs_buf, 8192);
  if (mlen < 0) goto fail;
  rc = TlsHsConsumeClientHello(&c->hs, hs_buf, mlen);
  if (rc == 2) {
    sh_len = TlsHsBuildHelloRetryRequest(&c->hs, hs_buf, 8192);
    if (sh_len < 0) goto fail;
    if (TlsWriteRecord(c, TLS_CT_HANDSHAKE, hs_buf, sh_len) < 0) goto fail;
    if (c->hs.legacy_sid_len > 0) TlsSendDummyCcs(c);
    mlen = TlsReadHandshakeMsg(c, hs_buf, 8192);
    if (mlen < 0) goto fail;
    rc = TlsHsConsumeClientHello(&c->hs, hs_buf, mlen);
  }
  if (rc != 1) goto fail;

  // 2. Send ServerHello (plaintext) + optional middlebox CCS
  sh_len = TlsHsBuildServerHello(&c->hs, hs_buf, 8192);
  if (sh_len < 0) goto fail;
  if (TlsWriteRecord(c, TLS_CT_HANDSHAKE, hs_buf, sh_len) < 0) goto fail;
  if (c->hs.legacy_sid_len > 0 && !c->hs.hrr_sent) TlsSendDummyCcs(c);

  // 3. Switch TX & RX to Handshake Traffic Keys and send Server Encrypted Flight
  TlsDeriveTrafficKeys(&c->tx_key, c->hs.cipher, c->hs.s_hs_secret);
  TlsDeriveTrafficKeys(&c->rx_key, c->hs.cipher, c->hs.c_hs_secret);

  fl_len = TlsHsBuildServerEncFlight(&c->hs, hs_buf, 8192);
  if (fl_len < 0) goto fail;
  off = 0;
  while (off < fl_len) {
    chunk = fl_len - off;
    if (chunk > TLS_MAX_REC_PT) chunk = TLS_MAX_REC_PT;
    if (TlsWriteRecord(c, TLS_CT_HANDSHAKE, hs_buf + off, chunk) < 0) goto fail;
    off += chunk;
  }

  // 4. Read and verify Client Finished
  mlen = TlsReadHandshakeMsg(c, hs_buf, 8192);
  if (mlen < 0) goto fail;
  if (!TlsHsVerifyClientFinished(&c->hs, hs_buf, mlen)) goto fail;

  // 5. Switch TX & RX to Application Traffic Keys
  c->hs_done = TRUE;
  TlsDeriveTrafficKeys(&c->tx_key, c->hs.cipher, c->hs.s_ap_secret);
  TlsDeriveTrafficKeys(&c->rx_key, c->hs.cipher, c->hs.c_ap_secret);
  CtMemZero(c->hs.c_hs_secret, 32);
  CtMemZero(c->hs.s_hs_secret, 32);
  CtMemZero(c->hs.c_ap_secret, 32);
  CtMemZero(c->hs.s_ap_secret, 32);
  Free(hs_buf);
  return c;

fail:
  Free(hs_buf);
  CtMemZero(&c->rx_key, sizeof(CTlsKeyState));
  CtMemZero(&c->tx_key, sizeof(CTlsKeyState));
  Free(c->app_buf);
  Free(c->rx_raw);
  Free(c->rx_pt);
  Free(c->tx_raw);
  Free(c);
  return NULL;
}

I64 TlsRead(CTlsConn *c, U8 *buf, I64 len) {
  U8 ct;
  I64 r, take;
  if (!c || c->closed || len <= 0) return 0;

  while (c->app_pos >= c->app_len) {
    r = TlsReadRecord(c, &ct);
    if (r < 0) { c->closed = TRUE; return -1; }
    if (ct == TLS_CT_APPDATA) {
      if (r > 0) {
        MemCpy(c->app_buf, c->rx_pt, r);
        c->app_pos = 0;
        c->app_len = r;
      }
    } else if (ct == TLS_CT_ALERT) {
      // close_notify (1, 0) or fatal alert
      c->closed = TRUE;
      return 0;
    }
    // Ignore post-handshake NewSessionTicket / KeyUpdate for now
  }

  take = c->app_len - c->app_pos;
  if (take > len) take = len;
  MemCpy(buf, c->app_buf + c->app_pos, take);
  c->app_pos += take;
  return take;
}

I64 TlsWrite(CTlsConn *c, U8 *buf, I64 len) {
  I64 off = 0, chunk, rc;
  if (!c || c->closed) return -1;
  while (off < len) {
    chunk = len - off;
    if (chunk > TLS_MAX_REC_PT) chunk = TLS_MAX_REC_PT;
    rc = TlsWriteRecord(c, TLS_CT_APPDATA, buf + off, chunk);
    if (rc < 0) { c->closed = TRUE; return -1; }
    off += chunk;
  }
  return off;
}

U0 TlsClose(CTlsConn *c) {
  U8 alert[2];
  if (!c) return;
  if (!c->closed && c->tx_key.active) {
    alert[0] = 1; // warning
    alert[1] = 0; // close_notify
    TlsWriteRecord(c, TLS_CT_ALERT, alert, 2);
    c->closed = TRUE;
  }
  CtMemZero(&c->rx_key, sizeof(CTlsKeyState));
  CtMemZero(&c->tx_key, sizeof(CTlsKeyState));
  Free(c->app_buf);
  Free(c->rx_raw);
  Free(c->rx_pt);
  Free(c->tx_raw);
  Free(c);
}

#endif
