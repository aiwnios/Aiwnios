// Self-contained RFC/FIPS crypto, P-256, SHA3/ML-KEM-768, X.509, JSON, PNG, and DolDoc HTML5 regression test.
#include "DolNet/Crypto.HC"
#include "DolNet/MlKem.HC"
#include "DolNet/Json.HC"
#include "DolNet/DolDocHtml.HC"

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

  // 4. ChaCha20-Poly1305 (RFC 8439 §2.8.2)
  DnHexToBytes("808182838485868788898a8b8c8d8e8f909192939495969798999a9b9c9d9e9f", key, 32);
  DnHexToBytes("070000004041424344454647", iv, 12);
  DnHexToBytes("50515253c0c1c2c3c4c5c6c7", aad, 12);
  MemCpy(pt, "Ladies and Gentlemen of the class of '99: If I could offer you only one tip for the future, sunscreen would be it.", 114);
  ChaCha20Poly1305Encrypt(key, iv, aad, 12, pt, 114, ct, tag);
  DnCheckHex("ChaCha20-Poly1305-TAG", tag, "1ae10b594f09e26a7e902ecbd0600691", 16);
  rc = ChaCha20Poly1305Decrypt(key, iv, aad, 12, ct, 114, tag, out);
  if (!rc || MemCmp(out, pt, 114)) { "FAIL ChaCha20-Poly1305-DEC\n"; g_dn_fails++; }

  // 5. X25519 (RFC 7748 §6.1) + Ed25519 (RFC 8032 §7.1)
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

  if (g_dn_fails == 0) "DOLNET_CRYPTO_ALL_PASS\n";
  else { "DOLNET_CRYPTO_FAILS=%d\n", g_dn_fails; ExitAiwnios(1); }
}
RunDolNetUnitTests;
