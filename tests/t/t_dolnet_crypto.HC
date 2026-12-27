// Self-contained RFC/FIPS crypto, P-256, SHA3/ML-KEM-768, X.509, JSON, PNG, and DolDoc HTML5 regression test.
#include "DolNet/Crypto.HC"
#include "DolNet/MlKem.HC"
#include "DolNet/Argon2.HC"
#include "DolNet/Json.HC"
#include "DolNet/DolDocHtml.HC"
#include "DolNet/DB.HC"

I64 g_dn_fails = 0;

U0 DnHexToBytes(U8 *hex, U8 *out, I64 nbytes) {
  I64 i, hi, lo;
  U8 c;
  for (i = 0; i < nbytes; i++) {
    c = hex[i * 2];
    if (c >= '0' && c <= '9') hi = c - '0';
    else if (c >= 'a' && c <= 'f') hi = c - 'a' + 10;
    else hi = c - 'A' + 10;
    c = hex[i * 2 + 1];
    if (c >= '0' && c <= '9') lo = c - '0';
    else if (c >= 'a' && c <= 'f') lo = c - 'a' + 10;
    else lo = c - 'A' + 10;
    out[i] = (hi << 4) | lo;
  }
}

U0 DnCheckHex(U8 *name, U8 *got, U8 *exp_hex, I64 n) {
  U8 exp[128];
  DnHexToBytes(exp_hex, exp, n);
  if (MemCmp(got, exp, n)) {
    "FAIL %s\n", name;
    g_dn_fails++;
  }
}

// 6c. CSPRNG & All-Algo Key/Cert Entropy Validation (runs on all arches/OSes)
U0 VerifyEntropyAndCerts() {
  U8 *ebuf, seen[256], r1[32], r2[32], h384[48];
  U8 ed_s1[32], ed_p1[32], ed_s2[32], ed_p2[32], d1[1024], d2[1024];
  U8 p_k1[32], p_u1[65], p_k2[32], p_u2[65], sig1[120], sig2[120], sig3[120], h1[48], h2[48];
  U8 p3_k1[48], p3_u1[97], p3_k2[48], p3_u2[97];
  U8 x_a[32], x_pa[32], x_b[32], x_pb[32], x_sa[32], x_sb[32];
  U8 *ek, *ct1, *ct2, ss1[32], ss2[32];
  I64 i, b, ones = 0, uniq = 0, dl1, dl2, sl1, sl2, sl3, c0, c1;

  // SHA-384("abc") (FIPS 180-4)
  Sha384("abc", 3, h384);
  DnCheckHex("SHA384(abc)", h384,
    "cb00753f45a35e8bb5a03d699ac65007272c32ab0eded1631a8b605a43ff5bed"
    "8086072ba1e7cc2358baeca134c825a7", 48);

  // 4096-byte CSPRNG sample (spans full thread-local pool refill)
  ebuf = MAlloc(4096);
  if (!CSPRNG(ebuf, 4096)) { "FAIL CSPRNG-RC\n"; g_dn_fails++; }
  MemSet(seen, 0, 256);
  for (i = 0; i < 4096; i++) {
    seen[ebuf[i]] = 1;
    for (b = 0; b < 8; b++) if ((ebuf[i] >> b) & 1) ones++;
  }
  for (i = 0; i < 256; i++) if (seen[i]) uniq++;
  // 32768 bits: expected 16384 +/- ~90.5; [15500..17268] is >9.7 sigma
  if (ones < 15500 || ones > 17268 || uniq < 245) {
    "FAIL CSPRNG-ENTROPY ones=%d uniq=%d\n", ones, uniq; g_dn_fails++;
  }
  Free(ebuf);
  if (!CSPRNG(r1, 32) || !CSPRNG(r2, 32) || !MemCmp(r1, r2, 32)) {
    "FAIL CSPRNG-DISTINCT\n"; g_dn_fails++;
  }

  // Ed25519 keygen + self-signed cert uniqueness
  CSPRNG(ed_s1, 32); Ed25519KeyPair(ed_s1, ed_p1);
  CSPRNG(ed_s2, 32); Ed25519KeyPair(ed_s2, ed_p2);
  dl1 = X509GenSelfSignedEd25519(ed_s1, ed_p1, d1, 1024);
  dl2 = X509GenSelfSignedEd25519(ed_s2, ed_p2, d2, 1024);
  if (dl1 < 200 || dl2 < 200 || !MemCmp(ed_p1, ed_p2, 32) ||
      (dl1 == dl2 && !MemCmp(d1, d2, dl1))) {
    "FAIL CERT-ED25519-ENTROPY\n"; g_dn_fails++;
  }

  // ECDSA P-256 keygen + cert uniqueness + RFC 6979 determinism
  EcdsaP256KeyGen(p_k1, p_u1);
  EcdsaP256KeyGen(p_k2, p_u2);
  dl1 = X509GenSelfSignedP256(p_k1, p_u1, d1, 1024);
  dl2 = X509GenSelfSignedP256(p_k2, p_u2, d2, 1024);
  if (dl1 < 250 || dl2 < 250 || !MemCmp(p_u1, p_u2, 65) ||
      (dl1 == dl2 && !MemCmp(d1, d2, dl1))) {
    "FAIL CERT-P256-ENTROPY\n"; g_dn_fails++;
  }
  Sha256("msg-one", 7, h1);
  Sha256("msg-two", 7, h2);
  sl1 = EcdsaP256SignDer(p_k1, h1, sig1);
  sl2 = EcdsaP256SignDer(p_k1, h1, sig2);
  sl3 = EcdsaP256SignDer(p_k1, h2, sig3);
  if (sl1 != sl2 || MemCmp(sig1, sig2, sl1) || (sl1 == sl3 && !MemCmp(sig1, sig3, sl1))) {
    "FAIL P256-RFC6979-DET\n"; g_dn_fails++;
  }

  // ECDSA P-384 keygen + cert uniqueness + RFC 6979 determinism
  EcdsaP384KeyGen(p3_k1, p3_u1);
  EcdsaP384KeyGen(p3_k2, p3_u2);
  dl1 = X509GenSelfSignedP384(p3_k1, p3_u1, d1, 1024);
  dl2 = X509GenSelfSignedP384(p3_k2, p3_u2, d2, 1024);
  if (dl1 < 300 || dl2 < 300 || !MemCmp(p3_u1, p3_u2, 97) ||
      (dl1 == dl2 && !MemCmp(d1, d2, dl1))) {
    "FAIL CERT-P384-ENTROPY\n"; g_dn_fails++;
  }
  Sha384("msg-one", 7, h1);
  Sha384("msg-two", 7, h2);
  sl1 = EcdsaP384SignDer(p3_k1, h1, sig1);
  sl2 = EcdsaP384SignDer(p3_k1, h1, sig2);
  sl3 = EcdsaP384SignDer(p3_k1, h2, sig3);
  if (sl1 != sl2 || MemCmp(sig1, sig2, sl1) || (sl1 == sl3 && !MemCmp(sig1, sig3, sl1))) {
    "FAIL P384-RFC6979-DET\n"; g_dn_fails++;
  }

  // X25519 ephemeral DH entropy + symmetry + non-zero check
  CSPRNG(x_a, 32); CSPRNG(x_b, 32);
  X25519Base(x_pa, x_a); X25519Base(x_pb, x_b);
  X25519(x_sa, x_a, x_pb); X25519(x_sb, x_b, x_pa);
  if (!MemCmp(x_pa, x_pb, 32) || MemCmp(x_sa, x_sb, 32) || CtIsAllZero(x_sa, 32)) {
    "FAIL X25519-ENTROPY\n"; g_dn_fails++;
  }

  // ML-KEM-768 encapsulation entropy (two encaps on same valid ek -> distinct ct & ss)
  ek = MAlloc(MLKEM768_EK);
  ct1 = MAlloc(MLKEM768_CT);
  ct2 = MAlloc(MLKEM768_CT);
  CSPRNG(ek, MLKEM768_EK);
  for (i = 0; i < 3 * 128; i++) {
    c0 = (ek[3 * i] | ((ek[3 * i + 1] & 0x0F) << 8)) % MLKEM_Q;
    c1 = ((ek[3 * i + 1] >> 4) | (ek[3 * i + 2] << 4)) % MLKEM_Q;
    ek[3 * i]     = c0 & 0xFF;
    ek[3 * i + 1] = ((c0 >> 8) & 0x0F) | ((c1 & 0x0F) << 4);
    ek[3 * i + 2] = (c1 >> 4) & 0xFF;
  }
  if (!MlKem768Encaps(ek, ct1, ss1) || !MlKem768Encaps(ek, ct2, ss2) ||
      !MemCmp(ct1, ct2, MLKEM768_CT) || !MemCmp(ss1, ss2, 32) ||
      CtIsAllZero(ss1, 32)) {
    "FAIL MLKEM768-ENTROPY\n"; g_dn_fails++;
  }
  Free(ek); Free(ct1); Free(ct2);
}

class CDnTestUser {
  U8 username[64];
  U8 role[32];
  I64 score;
  U8 pw_hash[200];
};

U0 VerifyArgon2PemAndDb() {
  U8 b2[64], a2_p[32], a2_s[16], a2_k[8], a2_x[12], a2_out[32];
  U8 *phc, *pepper = "unit-test-pepper-secret-32bytes!";
  U8 ed_seed[32], pk8[48], *b64, *pem, der[128], raw_key[48];
  I64 i, dlen = 0, ktype = 0;
  U8 *nxt = NULL;
  CDolDb *db, *db2;
  CDnTestUser u, u2;
  U8 *v, *js, *wal = "/t_dn_db.wal", *raw, *corrupt, *html;
  I64 fsz = 0, hlen = 0;
  CDoc *doc;

  // 9a. BLAKE2b-512("abc") RFC 7693 Appendix A
  Blake2b("abc", 3, b2, 64);
  DnCheckHex("BLAKE2b(abc)", b2,
    "ba80a53f981c4d0d6a2797b69f12f6e94c212f14685ac4b74b12bb6fdbffa2d1"
    "7d87c5392aab792dc252d5de4533cc9518d38aa8dbf1925ab92386edd4009923", 64);

  // 9b. Argon2id RFC 9106 Section 5.3 exact test vector (t=3, m=32, p=4, tag=32)
  MemSet(a2_p, 1, 32);
  MemSet(a2_s, 2, 16);
  MemSet(a2_k, 3, 8);
  MemSet(a2_x, 4, 12);
  if (!Argon2idRaw(a2_p, 32, a2_s, 16, a2_k, 8, a2_x, 12, 3, 32, 4, a2_out, 32)) {
    "FAIL ARGON2ID_VEC_RUN\n"; g_dn_fails++;
  }
  DnCheckHex("ARGON2ID_RFC9106", a2_out,
    "0d640df58d78766c08c037a34a8b53c9d01ef0452d75b65eb52520e96b01e659", 32);

  // 9c. Argon2id PHC with CSPRNG salt + server secret pepper
  phc = Argon2idHashPassword("temple-secret", 64, 1, 1, pepper, StrLen(pepper));
  if (!phc || !Argon2idVerify("temple-secret", phc, pepper, StrLen(pepper))) {
    "FAIL ARGON2ID_PEPPER_GOOD\n"; g_dn_fails++;
  }
  if (phc && Argon2idVerify("wrong-secret", phc, pepper, StrLen(pepper))) {
    "FAIL ARGON2ID_WRONG_PWD\n"; g_dn_fails++;
  }
  if (phc && Argon2idVerify("temple-secret", phc, "wrong-pepper", 12)) {
    "FAIL ARGON2ID_WRONG_PEPPER\n"; g_dn_fails++;
  }
  if (phc) Free(phc);

  // 10. PEM/DER Ed25519 PKCS#8 private key parse roundtrip
  for (i = 0; i < 32; i++) ed_seed[i] = (i * 7 + 3) & 0xFF;
  pk8[0]  = 0x30; pk8[1]  = 0x2E; pk8[2]  = 0x02; pk8[3]  = 0x01;
  pk8[4]  = 0x00; pk8[5]  = 0x30; pk8[6]  = 0x05; pk8[7]  = 0x06;
  pk8[8]  = 0x03; pk8[9]  = 0x2B; pk8[10] = 0x65; pk8[11] = 0x70;
  pk8[12] = 0x04; pk8[13] = 0x22; pk8[14] = 0x04; pk8[15] = 0x20;
  MemCpy(pk8 + 16, ed_seed, 32);
  b64 = Base64Encode(pk8, 48);
  pem = MStrPrint("-----BEGIN PRIVATE KEY-----\n%s\n-----END PRIVATE KEY-----\n", b64);
  Free(b64);
  dlen = PemNextDer(pem, &nxt, der, sizeof(der));
  ktype = DerParsePrivateKey(der, dlen, raw_key);
  if (dlen != 48 || ktype != 1 || MemCmp(raw_key, ed_seed, 32)) {
    "FAIL PEM_DER_ED25519 dlen=%d ktype=%d\n", dlen, ktype; g_dn_fails++;
  }
  Free(pem);

  // 11. DolNet/DB.HC ACID, WAL crash-tail recovery, index, ORM, DolDoc HTML5
  if (FileFind(wal)) Del(wal);
  db = DbOpen(wal);
  DbCreateIndex(db, "users", "username");
  DbPut(db, "kv", "k1", "v1");
  DbBegin(db);
  DbPut(db, "kv", "rolled", "no");
  DbRollback(db);
  v = DbGet(db, "kv", "rolled");
  if (v) { "FAIL DB_ROLLBACK\n"; Free(v); g_dn_fails++; }

  DbBegin(db);
  DbPut(db, "kv", "k2", "v2");
  DbDel(db, "kv", "k1");
  DbCommit(db);

  MemSet(&u, 0, sizeof(CDnTestUser));
  StrCpy(u.username, "terry");
  StrCpy(u.role, "king");
  u.score = 640;
  phc = Argon2idHashPassword("covenant", 64, 1, 1, pepper, StrLen(pepper));
  if (phc) { StrCpy(u.pw_hash, phc); Free(phc); }
  DbSaveClass(db, "users", 0, &u);

  doc = DbTableToDolDoc(db, "users", "Users");
  html = DolDocToHtmlMem(doc, &hlen, FALSE, "Users");
  DocDel(doc);
  if (!html || !StrMatch("argon2id", html)) { "FAIL DB_DOLDOC\n"; g_dn_fails++; }
  if (html) Free(html);
  DbClose(db);

  // Append corrupt crash tail and verify recovery + compaction
  raw = FileRead(wal, &fsz);
  corrupt = MAlloc(fsz + 32);
  MemCpy(corrupt, raw, fsz);
  corrupt[fsz] = 'D'; corrupt[fsz + 1] = 'W'; corrupt[fsz + 2] = 'A'; corrupt[fsz + 3] = 'L';
  MemSet(corrupt + fsz + 4, 0x55, 28);
  FileWrite(wal, corrupt, fsz + 32);
  Free(raw); Free(corrupt);

  db2 = DbOpen(wal);
  DbCreateIndex(db2, "users", "username");
  v = DbGet(db2, "kv", "k2");
  if (!v || StrCmp(v, "v2")) { "FAIL DB_WAL_K2\n"; g_dn_fails++; }
  if (v) Free(v);
  v = DbGet(db2, "kv", "k1");
  if (v) { "FAIL DB_WAL_DEL\n"; Free(v); g_dn_fails++; }
  MemSet(&u2, 0, sizeof(CDnTestUser));
  if (!DbFindClassBy(db2, "users", "username", "terry", &u2) || u2.score != 640 ||
      !Argon2idVerify("covenant", u2.pw_hash, pepper, StrLen(pepper))) {
    "FAIL DB_WAL_ORM\n"; g_dn_fails++;
  }
  js = DbListJson(db2, "users", 10, 0, "terry");
  if (!js || !StrMatch("king", js)) { "FAIL DB_LIST_JSON\n"; g_dn_fails++; }
  if (js) Free(js);
  // 12. Cap'n Proto zero-copy wire codec + packed framing + JSON bridge + DB.HC integration
  {
    CCapnBuf cb, cbj, cbt;
    CCapnStruct croot, citem;
    CCapnList clst;
    CDnTestUser cu, cu2;
    U8 *pkb, *unp, *rt_js;
    I64 wlen, plen, ulen, cdlen = 0;
    CJsonVal *cjv, *cjv2;
    CJsonBuf rjb;
    MemSet(&cu, 0, sizeof(CDnTestUser));
    StrCpy(cu.username, "capn_terry");
    StrCpy(cu.role, "architect");
    cu.score = 1337;
    StrCpy(cu.pw_hash, "zero-copy-wire");
    CapnInit(&cb, 64);
    if (!CapnEncodeClass(&cb, &cu)) { "FAIL CAPN_ENC_CLASS\n"; g_dn_fails++; }
    wlen = CapnWireBytes(&cb);
    MemSet(&cu2, 0, sizeof(CDnTestUser));
    if (!CapnDecodeWireClass(cb.words, wlen, &cu2) ||
        StrCmp(cu2.username, "capn_terry") || StrCmp(cu2.role, "architect") || cu2.score != 1337) {
      "FAIL CAPN_DEC_CLASS\n"; g_dn_fails++;
    }
    pkb = MAlloc(wlen * 2 + 16); unp = MAlloc(wlen + 64);
    plen = CapnPack(cb.words, wlen, pkb, wlen * 2 + 16);
    ulen = CapnUnpack(pkb, plen, unp, wlen + 64);
    if (plen <= 0 || plen >= wlen || ulen != wlen || MemCmp(unp, cb.words, wlen)) {
      "FAIL CAPN_PACK\n"; g_dn_fails++;
    }
    Free(pkb); Free(unp); CapnFree(&cb);
    // JSON <-> CapnProto bridge
    cjv = JsonParse("{\"k\":\"v\",\"n\":42,\"arr\":[1,true,null]}");
    CapnInit(&cbj, 64);
    if (!CapnEncodeJson(&cbj, cjv) || !CapnReadRoot(cbj.words, CapnWireBytes(&cbj), &croot)) {
      "FAIL CAPN_JSON_ENC\n"; g_dn_fails++;
    } else {
      JbInit(&rjb, 256);
      CapnToJsonBuf(&croot, &rjb);
      cjv2 = JsonParse(rjb.buf);
      if (!cjv2 || JsonI64(JsonGet(cjv2, "n")) != 42 || StrCmp(JsonStr(JsonGet(cjv2, "k")), "v")) {
        "FAIL CAPN_JSON_RT\n"; g_dn_fails++;
      }
      if (cjv2) JsonFree(cjv2);
      JbFree(&rjb);
    }
    JsonFree(cjv); CapnFree(&cbj);
    // DB.HC CapnProto storage + full-table zero-copy export
    DbSaveCapn(db2, "capn_users", 1, &cu);
    MemSet(&cu2, 0, sizeof(CDnTestUser));
    if (!DbLoadCapn(db2, "capn_users", 1, &cu2) || cu2.score != 1337) {
      "FAIL DB_CAPN_ORM\n"; g_dn_fails++;
    }
    CapnInit(&cbt, 128);
    if (!DbExportCapnTable(db2, "users", &cbt) ||
        !CapnReadRoot(cbt.words, CapnWireBytes(&cbt), &croot) ||
        CapnGetI64(&croot, 0) != 1 || !CapnGetStructList(&croot, 1, &clst) || clst.count != 1) {
      "FAIL DB_CAPN_EXPORT\n"; g_dn_fails++;
    } else {
      CapnListGetStruct(NULL, &clst, 0, &citem);
      rt_js = CapnGetData(&citem, 1, &cdlen);
      if (!rt_js || cdlen <= 0 || !StrMatch("terry", rt_js)) {
        "FAIL DB_CAPN_EXPORT_ROW\n"; g_dn_fails++;
      }
    }
    CapnFree(&cbt);
  }

  DbCompact(db2);
  DbClose(db2);
  if (FileFind(wal)) Del(wal);
}

U0 RunDolNetUnitTests() {
  U8 out[128], out2[128], tag[16], key[64], iv[16], aad[64], pt[128], ct[128];
  U8 seed[32], pub[32], priv1[32], pub1[32], priv2[32], pub2[32], sh1[32], sh2[32];
  U8 p256_priv[32], p256_pub[65];
  U8 *b64, der[1024], *png, *html;
  CAes128 aes;
  CJsonBuf jb;
  CJsonVal *jv, *arr;
  CDC *dc;
  CDoc *doc;
  I64 rc, dlen, plen = 0, hlen = 0;

  // 1. SHA-1 / SHA-256 / SHA-512
  Sha1("abc", 3, out);
  DnCheckHex("SHA1", out, "a9993e364706816aba3e25717850c26c9cd0d89d", 20);
  Sha256("abc", 3, out);
  DnCheckHex("SHA256", out, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", 32);
  Sha512("abc", 3, out);
  DnCheckHex("SHA512", out,
    "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
    "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f", 64);

  // 2. HMAC-SHA256 (RFC 4231 #2) & HKDF-SHA256 (RFC 5869 #1)
  HmacSha256("Jefe", 4, "what do ya want for nothing?", 28, out);
  DnCheckHex("HMAC-SHA256", out,
    "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843", 32);
  DnHexToBytes("0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b", key, 22);
  DnHexToBytes("000102030405060708090a0b0c", iv, 13);
  DnHexToBytes("f0f1f2f3f4f5f6f7f8f9", aad, 10);
  HkdfExtract(iv, 13, key, 22, out);
  DnCheckHex("HKDF-Extract", out,
    "077709362c2e32df0ddc3f0dc47bba6390b6c73bb50f9c3122ec844ad7c2b3e5", 32);
  HkdfExpand(out, aad, 10, out2, 42);
  DnCheckHex("HKDF-Expand", out2,
    "3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf"
    "34007208d5b887185865", 42);

  // 3. AES-128 ECB (FIPS 197) + AES-128-GCM (NIST #4 + tamper reject)
  DnHexToBytes("2b7e151628aed2a6abf7158809cf4f3c", key, 16);
  DnHexToBytes("3243f6a8885a308d313198a2e0370734", pt, 16);
  Aes128Init(&aes, key);
  Aes128EncryptBlock(&aes, pt, ct);
  DnCheckHex("AES128-ECB", ct, "3925841d02dc09fbdc118597196a0b32", 16);

  DnHexToBytes("feffe9928665731c6d6a8f9467308308", key, 16);
  DnHexToBytes("cafebabefacedbaddecaf888", iv, 12);
  DnHexToBytes("feedfacedeadbeeffeedfacedeadbeefabaddad2", aad, 20);
  DnHexToBytes("d9313225f88406e5a55909c5aff5269a"
               "86a7a9531534f7da2e4c303d8a318a72"
               "1c3c0c95956809532fcf0e2449a6b525"
               "b16aedf5aa0de657ba637b39", pt, 60);
  Aes128GcmEncrypt(key, iv, aad, 20, pt, 60, ct, tag);
  DnCheckHex("AES128-GCM-TAG", tag, "5bc94fbc3221a5db94fae95ae7121a47", 16);
  rc = Aes128GcmDecrypt(key, iv, aad, 20, ct, 60, tag, out);
  if (!rc || MemCmp(out, pt, 60)) { "FAIL AES128-GCM-DEC\n"; g_dn_fails++; }
  tag[0] ^= 1;
  if (Aes128GcmDecrypt(key, iv, aad, 20, ct, 60, tag, out)) {
    "FAIL AES128-GCM-TAMPER\n"; g_dn_fails++;
  }

  // 4. ChaCha20-Poly1305 (RFC 8439 Sec. 2.8.2)
  DnHexToBytes("808182838485868788898a8b8c8d8e8f909192939495969798999a9b9c9d9e9f", key, 32);
  DnHexToBytes("070000004041424344454647", iv, 12);
  DnHexToBytes("50515253c0c1c2c3c4c5c6c7", aad, 12);
  MemCpy(pt, "Ladies and Gentlemen of the class of '99: If I could offer you only one tip for the future, sunscreen would be it.", 114);
  ChaCha20Poly1305Encrypt(key, iv, aad, 12, pt, 114, ct, tag);
  DnCheckHex("ChaCha20-Poly1305-TAG", tag, "1ae10b594f09e26a7e902ecbd0600691", 16);
  rc = ChaCha20Poly1305Decrypt(key, iv, aad, 12, ct, 114, tag, out);
  if (!rc || MemCmp(out, pt, 114)) { "FAIL ChaCha20-Poly1305-DEC\n"; g_dn_fails++; }

  // 5. X25519 (RFC 7748 Sec. 6.1) + Ed25519 (RFC 8032 Sec. 7.1)
  DnHexToBytes("77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a", priv1, 32);
  DnHexToBytes("5dab087e624a8a4b79e17f8b83800ee66f3bb1292618b6fd1c2f8b27ff88e0eb", priv2, 32);
  X25519Base(pub1, priv1);
  X25519Base(pub2, priv2);
  X25519(sh1, priv1, pub2);
  X25519(sh2, priv2, pub1);
  DnCheckHex("X25519", sh1,
    "4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742", 32);
  if (MemCmp(sh1, sh2, 32)) { "FAIL X25519-DH\n"; g_dn_fails++; }

  DnHexToBytes("9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60", seed, 32);
  Ed25519KeyPair(seed, pub);
  Ed25519Sign(seed, pub, "", 0, out);
  DnCheckHex("Ed25519-Sig1", out,
    "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e06522490155"
    "5fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b", 64);

  // 6. Base64, CRC32, Adler32, Self-Signed X.509 DER
  b64 = Base64Encode("foobar", 6);
  if (StrCmp(b64, "Zm9vYmFy")) { "FAIL Base64\n"; g_dn_fails++; }
  Free(b64);
  if (Crc32Update(0, "123456789", 9) != 0xCBF43926) { "FAIL CRC32\n"; g_dn_fails++; }
  if (Adler32("Wikipedia", 9) != 0x11E60398) { "FAIL Adler32\n"; g_dn_fails++; }
  dlen = X509GenSelfSignedEd25519(seed, pub, der, 1024);
  if (dlen < 200 || der[0] != 0x30) { "FAIL X509-Ed25519\n"; g_dn_fails++; }

  // 6b. NIST P-256 (secp256r1) ECDSA + X.509v3 + FIPS 202 SHA3-256/512
  EcdsaP256KeyGen(p256_priv, p256_pub);
  dlen = X509GenSelfSignedP256(p256_priv, p256_pub, der, 1024);
  if (dlen < 250 || der[0] != 0x30) { "FAIL X509-P256\n"; g_dn_fails++; }
  Sha3_256("abc", 3, out);
  DnCheckHex("SHA3-256(abc)", out,
    "3a985da74fe225b2045c172d6bd390bd855f086e3e9d525b46bfe24511431532", 32);
  Sha3_512("abc", 3, out);
  DnCheckHex("SHA3-512(abc)", out,
    "b751850b1a57168a5693cd924b6b096e08f621827444f70d884f5d0240d2712e"
    "10e116e9192af3c91a7ec57647e3934057340b4cf408d5a56592f8274eec53f0", 64);

  VerifyEntropyAndCerts;

  // 7. JSON Builder + Parser roundtrip
  JbInit(&jb, 256);
  JbObjStart(&jb);
  JbKvStr(&jb, "msg", "hello \"holyc\"\nline2");
  JbKvI64(&jb, "n", -42);
  JbKvBool(&jb, "ok", TRUE);
  JbKey(&jb, "arr");
  JbArrStart(&jb); JbI64(&jb, 10); JbI64(&jb, 20); JbArrEnd(&jb);
  JbObjEnd(&jb);
  jv = JsonParse(jb.buf);
  if (!jv || StrCmp(JsonStr(JsonGet(jv, "msg")), "hello \"holyc\"\nline2") ||
      JsonI64(JsonGet(jv, "n")) != -42 || !JsonBool(JsonGet(jv, "ok"))) {
    "FAIL JSON\n"; g_dn_fails++;
  }
  arr = JsonGet(jv, "arr");
  if (!arr || arr->count != 2 || JsonI64(JsonIdx(arr, 1)) != 20) {
    "FAIL JSON-ARR\n"; g_dn_fails++;
  }
  JsonFree(jv);
  JbFree(&jb);

  // 8. Pure-HolyC RGBA PNG encoder + DolDoc HTML5 renderer
  dc = DCNew(16, 16);
  DCFill(dc, TRANSPARENT);
  dc->color = RED;
  GrRect(dc, 4, 4, 8, 8);
  png = DC2Png(dc, &plen);
  if (!png || plen < 64 || png[0] != 0x89 || png[1] != 'P' || png[2] != 'N' || png[3] != 'G') {
    "FAIL PNG\n"; g_dn_fails++;
  }
  Free(png);
  DCDel(dc);

  doc = DocNew;
  DocPrint(doc, "$FG,BLUE$Hello DolNet$FG$\n$TR,\"Tree\"$\n$ID,2$Item$ID,-2$\n");
  html = DolDocToHtmlMem(doc, &hlen, TRUE, "UnitTest");
  if (!html || !StrMatch("Hello DolNet", html) || !StrMatch("<details class=\"dd-tree\"", html)) {
    "FAIL DOLDOC_HTML\n"; g_dn_fails++;
  }
  Free(html);
  DocDel(doc);

  VerifyArgon2PemAndDb;

  if (g_dn_fails == 0) "DOLNET_CRYPTO_ALL_PASS\n";
  else { "DOLNET_CRYPTO_FAILS=%d\n", g_dn_fails; ExitAiwnios(1); }
}
RunDolNetUnitTests;
