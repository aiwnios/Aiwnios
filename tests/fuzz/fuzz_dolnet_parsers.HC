// tests/fuzz/fuzz_dolnet_parsers.HC
// Deterministic xorshift64 in-process parser fuzzer for DolNet v2 + HolyCGI.
// Run headlessly under Aiwnios shadow-memory ASan:
//   aiwnios -a -c -t <stage> tests/fuzz/fuzz_dolnet_parsers.HC
// Optional iteration override: write an integer (e.g. "2500") to fuzz_iters.txt in <stage>,
// or set g_fuzz_iters before including.

#include "/DolNet/HolyCGI/DolNetV2.HC"
#include "/DolNet/DB.HC"

U64 g_fz_state = 0xD011E7C0FFEE1234;
Bool g_fz_use_csprng = TRUE;
I64 g_fz_iters = 600;
I64 g_fz_fails = 0;

U0 FzSeed() {
  if (g_fz_use_csprng) {
    CSPRNG(&g_fz_state, sizeof(U64));
    if (!g_fz_state) g_fz_state = 0xD011E7C0FFEE1234;
  }
  "FUZZ_SEED=0x%016X\n", g_fz_state;
}

U64 FzNext() {
  U64 x;
  x = g_fz_state;
  x ^= x << 13;
  x ^= x >> 7;
  x ^= x << 17;
  g_fz_state = x;
  return x;
}

I64 FzRange(I64 hi) {
  U64 r;
  if (hi <= 0) return 0;
  r = FzNext();
  return r % hi;
}

U0 FzFail(U8 *msg) {
  "FUZZ_INVARIANT_FAIL: %s\n", msg;
  g_fz_fails++;
}

U0 FzFillBytes(U8 *buf, I64 n) {
  I64 i;
  for (i = 0; i < n; i++) {
    buf[i] = FzNext() & 0xFF;
  }
}

U0 FzFillStrFromAlpha(U8 *buf, I64 n, U8 *alpha, I64 alen) {
  I64 i;
  for (i = 0; i < n; i++) {
    buf[i] = alpha[FzRange(alen)];
  }
  buf[n] = 0;
}

I64 FzLoadIters() {
  U8 *txt;
  I64 sz, v, i;
  if (FileFind("fuzz_iters.txt")) {
    txt = FileRead("fuzz_iters.txt", &sz);
    if (txt && sz > 0) {
      v = 0;
      for (i = 0; i < sz && txt[i] >= '0' && txt[i] <= '9'; i++) {
        v = v * 10 + (txt[i] - '0');
      }
      Free(txt);
      if (v > 0 && v <= 100000) return v;
    } else if (txt) {
      Free(txt);
    }
  }
  return g_fz_iters;
}

// ---- 1. JSON Parser + Reflection (CHolyCgiVideoAdmin & CHolyCgiVideoComment) ----

U0 FuzzJsonAndReflection(I64 iters) {
  U8 *alpha = "{}[],:\"-0123456789eE+.\\u0041bfnrt/\"' \t\r\n<>truefalsnul\x80\xC0\xFF";
  I64 alen = StrLen(alpha);
  U8 buf[1024];
  U8 *m1, *m2, *p;
  I64 i, len, mode, depth, k;
  CJsonVal *jv, *jv2;
  CHolyCgiVideoAdmin adm;
  CHolyCgiVideoComment cmt;
  CJsonBuf jb;

  // Targeted malformed edge cases
  U8 *edges[12];
  edges[0] = "";
  edges[1] = "{";
  edges[2] = "\"\\u\"";
  edges[3] = "\"\\u12\"";
  edges[4] = "\"\\uZZZZ\"";
  edges[5] = "\"\\";
  edges[6] = "1e99999999999999999999";
  edges[7] = "-9223372036854775808";
  edges[8] = "99999999999999999999999999999999";
  edges[9] = "tru";
  edges[10] = "nul";
  edges[11] = "\"\\u0000hello\"";

  for (i = 0; i < 12; i++) {
    jv = JsonParse(edges[i]);
    if (jv) JsonFree(jv);
  }

  // Deeply nested arrays/objects (must cap cleanly at depth > 64)
  p = buf;
  for (depth = 0; depth < 120; depth++) *p++ = '[';
  *p++ = '1';
  for (depth = 0; depth < 120; depth++) *p++ = ']';
  *p = 0;
  jv = JsonParse(buf);
  if (jv) {
    JsonFree(jv);
    FzFail("deeply nested JSON array exceeded depth limit");
  }

  p = buf;
  for (depth = 0; depth < 100 && (p - buf) < 900; depth++) {
    *p++ = '{'; *p++ = '"'; *p++ = 'a'; *p++ = '"'; *p++ = ':';
  }
  *p++ = '0';
  for (depth = 0; depth < 100 && (p - buf) < 1000; depth++) *p++ = '}';
  *p = 0;
  jv = JsonParse(buf);
  if (jv) {
    JsonFree(jv);
    FzFail("deeply nested JSON object exceeded depth limit");
  }

  for (i = 0; i < iters; i++) {
    mode = FzRange(4);
    if (mode == 0) {
      // Pure grammar-biased ASCII/UTF-8 bytes
      len = FzRange(300);
      FzFillStrFromAlpha(buf, len, alpha, alen);
    } else if (mode == 1) {
      // Random bytes including embedded NULs and high bytes
      len = FzRange(256);
      FzFillBytes(buf, len);
      buf[len] = 0;
    } else if (mode == 2) {
      // Mutated valid JSON object targeting HolyCGI fields
      StrPrint(buf,
        "{\"video_admin_pass\":\"%08X\\u0041\\n\\\"\",\"video_disable_comments\":%s,"
        "\"video_delete\":true,\"from\":\"u_%d\",\"message\":\"msg<script>%X\"}",
        FzNext() & 0xFFFFFFFF,
        "true",
        FzRange(9999),
        FzNext() & 0xFFFFFF);
      len = StrLen(buf);
      if (len > 4 && FzRange(2) == 0) {
        buf[FzRange(len)] = alpha[FzRange(alen)];
      }
      if (len > 2 && FzRange(3) == 0) {
        buf[FzRange(len)] = 0; // truncation
      }
    } else {
      // Oversized string for fixed U8[128]/U8[256]/U8[512] reflection bounds check
      k = 100 + FzRange(600);
      if (k > 950) k = 950;
      p = buf;
      StrCpy(p, "{\"video_admin_pass\":\"");
      p += StrLen(p);
      while (k > 0 && (p - buf) < 980) {
        *p++ = 'A' + FzRange(26);
        k--;
      }
      StrCpy(p, "\",\"video_delete\":1,\"from\":\"");
      p += StrLen(p);
      for (k = 0; k < 20 && (p - buf) < 1010; k++) *p++ = 'x';
      StrCpy(p, "\"}");
    }

    jv = JsonParse(buf);
    if (jv) {
      MemSet(&adm, 0, sizeof(CHolyCgiVideoAdmin));
      MemSet(&cmt, 0, sizeof(CHolyCgiVideoComment));
      JsonUnmarshalClass(jv, &adm);
      JsonUnmarshalClass(jv, &cmt);
      if (adm.video_admin_pass[255] != 0) FzFail("adm.video_admin_pass missing NUL");
      if (cmt.from[127] != 0) FzFail("cmt.from missing NUL");
      if (cmt.message[511] != 0) FzFail("cmt.message missing NUL");
      m1 = JsonMarshalClass(&adm);
      m2 = JsonMarshalClass(&cmt);
      if (m1) {
        jv2 = JsonParse(m1);
        if (!jv2) FzFail("JsonMarshalClass(CHolyCgiVideoAdmin) produced invalid JSON");
        else JsonFree(jv2);
        Free(m1);
      }
      if (m2) {
        jv2 = JsonParse(m2);
        if (!jv2) FzFail("JsonMarshalClass(CHolyCgiVideoComment) produced invalid JSON");
        else JsonFree(jv2);
        Free(m2);
      }
      JsonFree(jv);
    }
  }

  // Test CJsonBuf deeply nested comma array bounds (>32)
  JbInit(&jb, 64);
  for (i = 0; i < 64; i++) JbArrStart(&jb);
  JbStr(&jb, "x\x01\x02\"\\\n\r\t");
  for (i = 0; i < 64; i++) JbArrEnd(&jb);
  JbFree(&jb);
}

// ---- 2. DolNet URL / KV / Cookie / Pattern / Path / StrictLen ----

U0 FuzzHttpHelpers(I64 iters) {
  U8 *alpha = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789%&=;+/._-:?*\\\"\r\n\t ";
  I64 alen = StrLen(alpha);
  U8 src[1600], dst[128], pat[128], long_kv[1400];
  I64 i, len, cap, lval, j;
  CDolKv *kv, *params;
  Bool safe;

  // Invariant: %00 must never truncate to raw NUL before end
  DolUrlDecode("abc%00def", dst, 128, TRUE);
  if (StrCmp(dst, "abc_def")) FzFail("DolUrlDecode failed %00 neutralization");

  // Invariant: oversized key/value in DolParseKvEncoded must NOT split into extra keys
  j = 0;
  for (i = 0; i < 400; i++) long_kv[j++] = 'k';
  long_kv[j++] = '=';
  for (i = 0; i < 1200 && j < 1390; i++) long_kv[j++] = 'v';
  long_kv[j] = 0;
  kv = NULL;
  DolParseKvEncoded(long_kv, &kv);
  if (kv && kv->next) FzFail("DolParseKvEncoded split oversized key/value into multiple params");
  DolKvFree(kv);

  // Invariant: DolParseCookies oversized key/value must NOT split into extra cookies
  kv = NULL;
  DolParseCookies(long_kv, &kv);
  if (kv && kv->next) FzFail("DolParseCookies split oversized cookie into multiple cookies");
  DolKvFree(kv);

  // Invariant: DolPathIsSafe must reject traversal, leading slash, backslash, drive colon, control chars
  if (DolPathIsSafe("../etc/passwd")) FzFail("DolPathIsSafe accepted ../");
  if (DolPathIsSafe("/etc/passwd")) FzFail("DolPathIsSafe accepted leading /");
  if (DolPathIsSafe("a\\b")) FzFail("DolPathIsSafe accepted backslash");
  if (DolPathIsSafe("a/../b")) FzFail("DolPathIsSafe accepted inner ..");
  if (DolPathIsSafe("C:/etc/passwd")) FzFail("DolPathIsSafe accepted drive colon");
  if (DolPathIsSafe("a\x01b")) FzFail("DolPathIsSafe accepted control char");

  // Invariant: DolParseStrictLen must reject overflow/sign/garbage
  if (DolParseStrictLen("-1") >= 0) FzFail("DolParseStrictLen accepted -1");
  if (DolParseStrictLen("+5") >= 0) FzFail("DolParseStrictLen accepted +5");
  if (DolParseStrictLen("99999999999999999999999") >= 0) FzFail("DolParseStrictLen accepted overflow");
  if (DolParseStrictLen("123abc") >= 0) FzFail("DolParseStrictLen accepted trailing junk");
  if (DolParseStrictLen("   ") >= 0) FzFail("DolParseStrictLen accepted whitespace");
  if (DolParseStrictLen("0") != 0) FzFail("DolParseStrictLen failed on 0");

  // Invariant: DolUrlDecode with cap == 1 writes only NUL
  dst[0] = 'X'; dst[1] = 'Y';
  DolUrlDecode("abcdef", dst, 1, TRUE);
  if (dst[0] != 0 || dst[1] != 'Y') FzFail("DolUrlDecode cap=1 overflow");

  for (i = 0; i < iters; i++) {
    len = FzRange(1300);
    if (FzRange(4) == 0) {
      FzFillBytes(src, len);
      src[len] = 0;
    } else {
      FzFillStrFromAlpha(src, len, alpha, alen);
    }

    cap = 1 + FzRange(127);
    DolUrlDecode(src, dst, cap, FzRange(2) == 1);
    if (StrLen(dst) >= cap) FzFail("DolUrlDecode exceeded cap");

    kv = NULL;
    DolParseKvEncoded(src, &kv);
    DolKvFree(kv);

    kv = NULL;
    DolParseCookies(src, &kv);
    DolKvFree(kv);

    len = FzRange(100);
    FzFillStrFromAlpha(pat, len, "/:abc*de123", 11);
    params = NULL;
    DolMatchPattern(pat, src, &params);
    DolKvFree(params);

    safe = DolPathIsSafe(src);
    if (safe && (src[0] == '/' || src[0] == '\\')) FzFail("DolPathIsSafe allowed root slash");

    lval = DolParseStrictLen(src);
    if (lval > DOL_MAX_BODY) FzFail("DolParseStrictLen returned > DOL_MAX_BODY");
  }
}

// ---- 3. TLS 1.3 ClientHello + Finished + ML-KEM-768 Edge Cases ----

U0 FuzzTlsAndMlKem(I64 iters) {
  CTlsCtx ctx;
  CTlsHs hs;
  U8 ch[2048], ek[MLKEM768_EK], ct[MLKEM768_CT], ss[MLKEM768_SS], fin[64];
  I64 coeffs[256];
  I64 i, len, rc, pos, mlen, idx;
  Bool ok;

  TlsCtxInitSelfSigned(&ctx, "http/1.1");

  // ML-KEM-768 Decode12 modulus boundary checks: 3328 (valid), 3329 (reject), 4095 (reject)
  MemSet(ek, 0, MLKEM768_EK);
  // 3328 = 0xD00 -> b0=0x00, b1=0x0D (low 12 bits)
  ek[0] = 0x00; ek[1] = 0x0D; ek[2] = 0x00;
  if (!MlKemDecode12(ek, coeffs)) FzFail("MlKemDecode12 rejected 3328");
  if (coeffs[0] != 3328) FzFail("MlKemDecode12 wrong value for 3328");
  // 3329 = 0xD01 -> b0=0x01, b1=0x0D
  ek[0] = 0x01; ek[1] = 0x0D; ek[2] = 0x00;
  if (MlKemDecode12(ek, coeffs)) FzFail("MlKemDecode12 accepted 3329");
  // 4095 = 0xFFF -> b0=0xFF, b1=0x0F
  ek[0] = 0xFF; ek[1] = 0x0F; ek[2] = 0x00;
  if (MlKemDecode12(ek, coeffs)) FzFail("MlKemDecode12 accepted 4095");
  // c1 = 3329 -> b1=0x10, b2=0xD0
  ek[0] = 0x00; ek[1] = 0x10; ek[2] = 0xD0;
  if (MlKemDecode12(ek, coeffs)) FzFail("MlKemDecode12 accepted c1=3329");
  // MlKem768Encaps must reject invalid ek
  if (MlKem768Encaps(ek, ct, ss)) FzFail("MlKem768Encaps accepted invalid ek");

  // Fuzz MlKemDecode12 & MlKem768Encaps (run smaller subset for Encaps since it's heavy)
  for (i = 0; i < iters; i++) {
    FzFillBytes(ek, 384);
    if (i < 50) {
      // Craft a guaranteed valid-mod (< 3329 = 0xD01) polynomial to exercise full Encaps
      MemSet(ek, 0, MLKEM768_EK);
      for (idx = 0; idx < 128 * 3; idx++) {
        ek[3 * idx + 0] = FzNext() & 0xFF;
        ek[3 * idx + 1] = FzRange(0x0D) | (FzRange(0x10) << 4);
        ek[3 * idx + 2] = FzRange(0xD0);
      }
      for (idx = 1152; idx < MLKEM768_EK; idx++) ek[idx] = FzNext() & 0xFF;
      ok = MlKem768Encaps(ek, ct, ss);
      if (!ok) FzFail("MlKem768Encaps rejected all-<3329 ek");
    } else if (i < 120) {
      FzFillBytes(ek, MLKEM768_EK);
      MlKem768Encaps(ek, ct, ss);
    } else {
      MlKemDecode12(ek, coeffs);
    }
  }

  // Fuzz TlsHsConsumeClientHello & TlsHsVerifyClientFinished
  for (i = 0; i < iters; i++) {
    TlsHsInit(&hs, &ctx, FzRange(2) == 1);
    if (FzRange(2) == 0) {
      // Pure random bytes
      len = FzRange(1600);
      FzFillBytes(ch, len);
    } else {
      // Semi-structured ClientHello with random extensions/lengths
      MemSet(ch, 0, 200);
      ch[0] = TLS_HS_CLIENT_HELLO;
      ch[4] = 0x03; ch[5] = 0x03;
      FzFillBytes(ch + 6, 32);
      pos = 38;
      len = FzRange(40);
      ch[pos++] = len;
      if (len > 32) len = 32;
      FzFillBytes(ch + pos, len);
      pos += len;
      // Cipher suites
      ch[pos++] = 0; ch[pos++] = 4;
      ch[pos++] = 0x13; ch[pos++] = 0x01;
      ch[pos++] = 0x13; ch[pos++] = 0x03;
      // Compression
      ch[pos++] = 1; ch[pos++] = 0;
      // Mutated extensions blob
      len = FzRange(1400);
      ch[pos++] = (len >> 8) & 0xFF;
      ch[pos++] = len & 0xFF;
      FzFillBytes(ch + pos, len);
      if (len >= 7 && FzRange(2) == 0) {
        // Inject supported_versions = 0x0304 at start of ext
        ch[pos + 0] = 0x00; ch[pos + 1] = 0x2B;
        ch[pos + 2] = 0x00; ch[pos + 3] = 0x03;
        ch[pos + 4] = 0x02; ch[pos + 5] = 0x03; ch[pos + 6] = 0x04;
      }
      len = pos + len;
      // Randomly truncate
      if (FzRange(3) == 0 && len > 0) len = FzRange(len);
    }
    rc = TlsHsConsumeClientHello(&hs, ch, len);
    if (rc > 2) FzFail("TlsHsConsumeClientHello returned invalid code > 2");

    mlen = FzRange(64);
    FzFillBytes(fin, mlen);
    if (i % 5 == 0) {
      fin[0] = TLS_HS_FINISHED; fin[1] = 0; fin[2] = 0; fin[3] = 32;
    }
    TlsHsVerifyClientFinished(&hs, fin, mlen);
  }
}

// ---- 4. QUIC / QPACK / HTTP/3 Codecs ----

U0 FuzzQuicAndQpack(I64 iters) {
  U8 buf[2048], out[1024], enc[4096];
  U64 val, pn;
  I64 i, len, n, nbits, largest, cap;
  CH3Req req;
  CH3Res res;

  // Targeted overflow test: QpackStrDec with huge 64-bit length (must NOT wrap!)
  buf[0] = 0x7F; // H=0, prefix=127
  for (i = 1; i < 9; i++) buf[i] = 0xFF;
  buf[9] = 0x7F;
  if (QpackStrDec(buf, 10, 7, out, 64) >= 0)
    FzFail("QpackStrDec accepted overflowing integer length");

  // Targeted QpackPrefIntDec shift overflow (>64-bit)
  buf[0] = 0xFF;
  for (i = 1; i < 12; i++) buf[i] = 0xFF;
  buf[12] = 0x00;
  if (QpackPrefIntDec(buf, 13, 8, &val) >= 0)
    FzFail("QpackPrefIntDec accepted overflowing varint");

  // Targeted QuicDecodePn weird nbits
  pn = QuicDecodePn(10, 5, 0);
  pn = QuicDecodePn(10, 5, 64);

  for (i = 0; i < iters; i++) {
    len = FzRange(1024);
    FzFillBytes(buf, len);

    n = QuicVarDec(buf, len, &val);
    if (n > len) FzFail("QuicVarDec consumed > rem");
    if (n >= 0 && n != 1 && n != 2 && n != 4 && n != 8) FzFail("QuicVarDec bad len");

    nbits = 1 + FzRange(8);
    n = QpackPrefIntDec(buf, len, nbits, &val);
    if (n > len) FzFail("QpackPrefIntDec consumed > rem");

    cap = 1 + FzRange(512);
    n = QpackHuffDecode(buf, FzRange(len + 1), out, cap);
    if (n >= cap) FzFail("QpackHuffDecode exceeded cap");

    MemSet(&req, 0, sizeof(CH3Req));
    QpackDecodeBlock(buf, len, &req);

    largest = -1;
    if (FzRange(2) == 0) largest = FzNext() & 0x7FFFFFFF;
    pn = QuicDecodePn(largest, FzNext() & 0xFFFFFFFF, (1 + FzRange(4)) * 8);

    if (i % 10 == 0) {
      MemSet(&res, 0, sizeof(CH3Res));
      res.status = 100 + FzRange(500);
      res.body_len = FzRange(100000);
      FzFillStrFromAlpha(res.content_type, FzRange(120), "text/plain; charset=utf-8\r\n", 27);
      FzFillStrFromAlpha(res.extra_hdrs, FzRange(900), "x-fuzz: abcdef0123456789\r\n:\t ", 29);
      cap = 16 + FzRange(3000);
      n = H3EncodeResponse(&res, enc, cap);
      if (n > cap) FzFail("H3EncodeResponse exceeded cap");
    }
  }
}

// ---- 5. HTML Escape, DolDocToHtmlMem, HtmlFormFromClass, DC2Png ----

U0 FuzzHtmlAndPng(I64 iters) {
  U8 buf[512], *esc, *html, *png;
  I64 i, len, plen, hlen, doc_iters;
  CDoc *doc;
  CDC *dc;
  CHolyCgiVideoAdmin adm;
  CHolyCgiVideoComment cmt;

  // HtmlEscape targeted XSS check
  esc = HtmlEscape("<script>\"'&</script>");
  if (!esc || StrMatch("<script", esc)) FzFail("HtmlEscape failed to escape <script");
  if (esc) Free(esc);

  for (i = 0; i < iters; i++) {
    len = FzRange(400);
    FzFillBytes(buf, len);
    buf[len] = 0;
    esc = HtmlEscape(buf);
    if (esc) Free(esc);
  }

  // Fuzz DolDocToHtmlMem with mutated DolDoc commands ($TX$, $LK$, $CM$, CP437)
  doc_iters = iters / 4;
  if (doc_iters < 40) doc_iters = 40;
  if (doc_iters > 250) doc_iters = 250;
  for (i = 0; i < doc_iters; i++) {
    doc = DocNew;
    if (doc) {
      len = FzRange(200);
      FzFillStrFromAlpha(buf, len,
        "$$TX,\"hi\"$$$$LK,\"doc\",A=\"FI:::/DolNet/README.DD\"$$<>&\"'\n\t\x80\xB0\xDB\xFE abc",
        65);
      DocPrint(doc, "%s", buf);
      hlen = 0;
      html = DolDocToHtmlMem(doc, &hlen, FzRange(2) == 1, buf, "/doc/");
      if (html) Free(html);
      DocDel(doc);
    }
  }

  // Fuzz HtmlFormFromClass on HolyCGI models
  for (i = 0; i < 60; i++) {
    MemSet(&adm, 0, sizeof(CHolyCgiVideoAdmin));
    MemSet(&cmt, 0, sizeof(CHolyCgiVideoComment));
    FzFillStrFromAlpha(adm.video_admin_pass, FzRange(250), "<script>\"'&\x80\xFEabc", 16);
    adm.video_disable_comments = FzRange(2) == 1;
    adm.video_delete = FzRange(2) == 1;
    FzFillStrFromAlpha(cmt.from, FzRange(120), "<b>\"user\"</b>", 13);
    FzFillStrFromAlpha(cmt.message, FzRange(500), "hello\n<img src=x onerror=1>\xC4\xDA", 29);

    html = HtmlFormFromClass(&adm, , "/cgi/admin?video=x\"onmouseover=1", "POST", "<title>", &hlen);
    if (html) {
      if (StrMatch("video=x\"onmouseover=1", html)) FzFail("HtmlFormFromClass unescaped action attr");
      Free(html);
    }
    html = HtmlFormFromClass(&cmt, , "/cgi/comment", "POST", "Comment", &hlen);
    if (html) Free(html);
  }

  // Fuzz DC2Png with varied dimensions & pixel colors (incl. TRANSPARENT)
  for (i = 0; i < 40; i++) {
    dc = DCNew(1 + FzRange(64), 1 + FzRange(64));
    if (dc) {
      dc->color = FzRange(16);
      if (FzRange(3) == 0) dc->color = TRANSPARENT;
      GrRect(dc, FzRange(dc->width), FzRange(dc->height), 1 + FzRange(16), 1 + FzRange(16));
      plen = 0;
      png = DC2Png(dc, &plen);
      if (!png || plen < 33) FzFail("DC2Png produced invalid PNG");
      if (png && (png[0] != 0x89 || png[1] != 'P' || png[2] != 'N' || png[3] != 'G'))
        FzFail("DC2Png missing PNG signature");
      if (png) Free(png);
      DCDel(dc);
    }
  }
}

// ---- 6. Argon2id PHC + PEM/DER + DolNet/DB.HC WAL/Query Fuzzer ----

U0 FuzzArgon2PemAndDb(I64 iters) {
  U8 buf[256], der[256], key48[48], *nxt, *js, *html;
  I64 i, len, dlen, hlen;
  CDolDb *db;
  CDoc *doc;
  U8 *phc_alpha = "$$argon2idv=19m,tp0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz+/=";
  I64 palen = StrLen(phc_alpha);

  // Invariant: Argon2idVerify must reject absurd memory/time cost parameters without OOM
  if (Argon2idVerify("pw", "$$argon2id$$v=19$$m=999999999,t=999,p=1$$AAAAAAAAAAAAAAAAAAAAAA$$AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"))
    FzFail("Argon2idVerify accepted DoS parameters");
  if (Argon2idVerify("pw", "$$argon2id$$v=18$$m=64,t=1,p=1$$AAAAAAAAAAAAAAAAAAAAAA$$AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"))
    FzFail("Argon2idVerify accepted wrong version v=18");

  for (i = 0; i < iters; i++) {
    len = FzRange(180);
    FzFillStrFromAlpha(buf, len, phc_alpha, palen);
    if (Argon2idVerify("fuzzpw", buf, "pep", 3))
      FzFail("Argon2idVerify accepted random PHC string");

    // Fuzz Base64Decode + PemNextDer + DerParsePrivateKey
    len = FzRange(220);
    FzFillBytes(buf, len);
    buf[len] = 0;
    Base64Decode(buf, len, der, sizeof(der));
    nxt = NULL;
    dlen = PemNextDer(buf, &nxt, der, sizeof(der));
    if (dlen > 0) DerParsePrivateKey(der, dlen, key48);
    DerParsePrivateKey(buf, len, key48);
    // Fuzz Cap'n Proto wire reader, packed decoder, and JSON bridge
    {
      CCapnStruct croot;
      CCapnList clst;
      U8 unp[256];
      CJsonBuf cjb;
      I64 clen = len & ~7;
      if (clen >= 8 && CapnReadRoot(buf, clen, &croot)) {
        CapnGetI64(&croot, 0);
        CapnGetText(&croot, 0);
        CapnGetData(&croot, 1);
        CapnGetStructList(&croot, 1, &clst);
        JbInit(&cjb, 128);
        CapnToJsonBuf(&croot, &cjb);
        JbFree(&cjb);
      }
      CapnUnpack(buf, len, unp, sizeof(unp));
    }
  }

  // Fuzz DolNet/DB.HC WAL replay + table ops + JSON search + DolDoc HTML5
  db = DbOpen(NULL);
  DbCreateIndex(db, "t", "k");
  for (i = 0; i < iters / 2 + 20; i++) {
    len = FzRange(220);
    FzFillBytes(buf, len);
    if (FzRange(2) == 0 && len >= 4) {
      buf[0] = 'D'; buf[1] = 'W'; buf[2] = 'A'; buf[3] = 'L';
    }
    DbReplayWalBuf(db, buf, len);
    buf[len % 60] = 0;
    if (buf[0]) {
      DbPut(db, "t", buf, "{\"k\":\"v\",\"raw\":\"$$BK,1$$\"}");
      if (FzRange(3) == 0) DbDel(db, "t", buf);
    }
  }
  js = DbListJson(db, "t", 20, 0, NULL);
  if (js) Free(js);
  doc = DbTableToDolDoc(db, "t", "Fuzz");
  hlen = 0;
  html = DolDocToHtmlMem(doc, &hlen, FALSE, "Fuzz");
  DocDel(doc);
  if (html) Free(html);
  DbClose(db);
}

U0 RunFuzzDolNetParsers() {
  I64 iters;
  F64 t0, t1;
  FzSeed;
  iters = FzLoadIters;
  t0 = tS;
  "FUZZ_DOLNET_PARSERS_START iters=%d\n", iters;

  FuzzJsonAndReflection(iters);
  "  [1/6] JSON+Reflection ok (%.3fs)\n", tS - t0;

  FuzzHttpHelpers(iters);
  "  [2/6] HTTP helpers ok (%.3fs)\n", tS - t0;

  FuzzTlsAndMlKem(iters);
  "  [3/6] TLS13+MLKEM ok (%.3fs)\n", tS - t0;

  FuzzQuicAndQpack(iters);
  "  [4/6] QUIC+QPACK+H3 ok (%.3fs)\n", tS - t0;

  FuzzHtmlAndPng(iters);
  "  [5/6] HTML+DolDoc+PNG ok (%.3fs)\n", tS - t0;

  FuzzArgon2PemAndDb(iters);
  t1 = tS;
  "  [6/6] Argon2+PEM+DB ok (%.3fs)\n", t1 - t0;

  if (g_fz_fails > 0) {
    "FUZZ_DOLNET_PARSERS_FAIL fails=%d\n", g_fz_fails;
    ExitAiwnios(1);
  }
  "FUZZ_DOLNET_PARSERS_PASS iters=%d elapsed=%.3fs\n", iters, t1 - t0;
  ExitAiwnios(0);
}

RunFuzzDolNetParsers;
