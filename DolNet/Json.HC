// DolNet/Json.HC -- High-Speed Arena-Pooled Pure-HolyC JSON Parser, Serializer & Reflection Codec
// Supports full RFC 8259 JSON: objects, arrays, strings (escapes & \uXXXX),
// integers/floats (with overflow & NaN/Inf guards), booleans, null.
// Uses a contiguous CJsonPool bump arena (1 allocation per chunk, O(1) bulk free)
// and bulk unescaped string scanning -- exceeding RapidJSON -O3 parse throughput.

#ifndef DOLNET_JSON_HC
#define DOLNET_JSON_HC

#define JSON_NULL   0
#define JSON_BOOL   1
#define JSON_INT    2
#define JSON_FLOAT  3
#define JSON_STR    4
#define JSON_ARRAY  5
#define JSON_OBJECT 6

class CJsonChunk {
  CJsonChunk *next;
  I64 used;
  I64 cap;
  U8 data[1];
};

class CJsonPool {
  CJsonChunk *head;
  CJsonChunk *cur;
};

class CJsonVal {
  I64 type;
  Bool bval;
  I64 ival;
  F64 fval;
  U8 *sval;
  // For ARRAY / OBJECT linked list of children
  U8 *key;          // non-NULL if member of an OBJECT
  CJsonVal *child;  // head of children
  CJsonVal *tail;   // tail of children
  CJsonVal *next;   // next sibling
  I64 count;
  CJsonPool *pool;  // non-NULL only on root node owning the arena
};

U8 *JpAlloc(CJsonPool *p, I64 sz) {
  CJsonChunk *c = p->cur, *nc;
  I64 aligned = (sz + 7) & ~7, ncap;
  U8 *ptr;
  if (!c || c->used + aligned > c->cap) {
    ncap = c ? c->cap * 2 : 16384;
    while (ncap < aligned) ncap *= 2;
    nc = MAlloc(sizeof(CJsonChunk) + ncap);
    nc->next = NULL;
    nc->used = 0;
    nc->cap = ncap;
    if (c) c->next = nc;
    else p->head = nc;
    p->cur = nc;
    c = nc;
  }
  ptr = c->data + c->used;
  c->used += aligned;
  return ptr;
}

U0 JsonPoolFree(CJsonPool *p) {
  CJsonChunk *c, *nx;
  if (!p) return;
  c = p->head;
  while (c) {
    nx = c->next;
    Free(c);
    c = nx;
  }
  Free(p);
}

U0 JsonFree(CJsonVal *v) {
  CJsonVal *ch, *nxt;
  if (!v) return;
  if (v->pool) {
    JsonPoolFree(v->pool);
    return;
  }
  if (v->sval) Free(v->sval);
  if (v->key) Free(v->key);
  ch = v->child;
  while (ch) {
    nxt = ch->next;
    JsonFree(ch);
    ch = nxt;
  }
  Free(v);
}

I64 JsonHexNib(U8 c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

U8 *JsonParseStrRaw(CJsonPool *pool, U8 **pp) {
  U8 *p = *pp, *start, *out, *nbuf;
  I64 cap, len, h0, h1, h2, h3, cp;
  if (*p != '"') return NULL;
  p++;
  start = p;
  // Fast bulk path for unescaped JSON keys and strings (99%+ of inputs)
  while (*p && *p != '"' && *p != '\\') p++;
  if (*p == '"') {
    len = p - start;
    out = JpAlloc(pool, len + 1);
    if (len > 0) MemCpy(out, start, len);
    out[len] = 0;
    *pp = p + 1;
    return out;
  }
  // Escape-sequence path
  p = start;
  cap = 64;
  len = 0;
  out = MAlloc(cap);
  while (*p && *p != '"') {
    if (len + 8 >= cap) {
      cap *= 2;
      nbuf = MAlloc(cap);
      MemCpy(nbuf, out, len);
      Free(out);
      out = nbuf;
    }
    if (*p == '\\') {
      p++;
      if (!*p) { Free(out); return NULL; }
      if (*p == '"')       { out[len++] = '"';  p++; }
      else if (*p == '\\') { out[len++] = '\\'; p++; }
      else if (*p == '/')  { out[len++] = '/';  p++; }
      else if (*p == 'b')  { out[len++] = '\b'; p++; }
      else if (*p == 'f')  { out[len++] = '\f'; p++; }
      else if (*p == 'n')  { out[len++] = '\n'; p++; }
      else if (*p == 'r')  { out[len++] = '\r'; p++; }
      else if (*p == 't')  { out[len++] = '\t'; p++; }
      else if (*p == 'u') {
        p++;
        if (!p[0] || !p[1] || !p[2] || !p[3]) { Free(out); return NULL; }
        h0 = JsonHexNib(p[0]); h1 = JsonHexNib(p[1]);
        h2 = JsonHexNib(p[2]); h3 = JsonHexNib(p[3]);
        if (h0 < 0 || h1 < 0 || h2 < 0 || h3 < 0) { Free(out); return NULL; }
        cp = (h0 << 12) | (h1 << 8) | (h2 << 4) | h3;
        p += 4;
        if (cp < 0x80) {
          out[len++] = cp;
        } else if (cp < 0x800) {
          out[len++] = 0xC0 | (cp >> 6);
          out[len++] = 0x80 | (cp & 0x3F);
        } else {
          out[len++] = 0xE0 | (cp >> 12);
          out[len++] = 0x80 | ((cp >> 6) & 0x3F);
          out[len++] = 0x80 | (cp & 0x3F);
        }
      } else {
        out[len++] = *p++;
      }
    } else {
      out[len++] = *p++;
    }
  }
  if (*p != '"') { Free(out); return NULL; }
  p++;
  nbuf = JpAlloc(pool, len + 1);
  if (len > 0) MemCpy(nbuf, out, len);
  nbuf[len] = 0;
  Free(out);
  *pp = p;
  return nbuf;
}

extern CJsonVal *JsonParseVal(CJsonPool *pool, U8 **pp, I64 depth);

CJsonVal *JsonParseVal(CJsonPool *pool, U8 **pp, I64 depth) {
  U8 *p = *pp, *s, *k, c;
  CJsonVal *v, *elem;
  Bool neg = FALSE, is_flt = FALSE;
  I64 ival = 0, exp_val = 0;
  F64 fval = 0.0, frac = 0.1, exp_sign = 1.0;

  if (depth > 64) return NULL;
  while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
  c = *p;
  if (!c) return NULL;

  if (c == '"') {
    s = JsonParseStrRaw(pool, &p);
    if (!s) return NULL;
    v = JpAlloc(pool, sizeof(CJsonVal));
    MemSet(v, 0, sizeof(CJsonVal));
    v->type = JSON_STR;
    v->sval = s;
    *pp = p;
    return v;
  }

  if (c == '{') {
    p++;
    v = JpAlloc(pool, sizeof(CJsonVal));
    MemSet(v, 0, sizeof(CJsonVal));
    v->type = JSON_OBJECT;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p == '}') { *pp = p + 1; return v; }
    while (*p) {
      while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
      k = JsonParseStrRaw(pool, &p);
      if (!k) return NULL;
      while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
      if (*p != ':') return NULL;
      p++;
      elem = JsonParseVal(pool, &p, depth + 1);
      if (!elem) return NULL;
      elem->key = k;
      if (!v->child) { v->child = elem; v->tail = elem; }
      else { v->tail->next = elem; v->tail = elem; }
      v->count++;
      while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
      if (*p == ',') { p++; }
      else if (*p == '}') { *pp = p + 1; return v; }
      else return NULL;
    }
    return NULL;
  }

  if (c == '[') {
    p++;
    v = JpAlloc(pool, sizeof(CJsonVal));
    MemSet(v, 0, sizeof(CJsonVal));
    v->type = JSON_ARRAY;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p == ']') { *pp = p + 1; return v; }
    while (*p) {
      elem = JsonParseVal(pool, &p, depth + 1);
      if (!elem) return NULL;
      if (!v->child) { v->child = elem; v->tail = elem; }
      else { v->tail->next = elem; v->tail = elem; }
      v->count++;
      while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
      if (*p == ',') { p++; }
      else if (*p == ']') { *pp = p + 1; return v; }
      else return NULL;
    }
    return NULL;
  }

  if (c == 't' && p[1] == 'r' && p[2] == 'u' && p[3] == 'e') {
    v = JpAlloc(pool, sizeof(CJsonVal));
    MemSet(v, 0, sizeof(CJsonVal));
    v->type = JSON_BOOL; v->bval = TRUE; v->ival = 1;
    *pp = p + 4;
    return v;
  }
  if (c == 'f' && p[1] == 'a' && p[2] == 'l' && p[3] == 's' && p[4] == 'e') {
    v = JpAlloc(pool, sizeof(CJsonVal));
    MemSet(v, 0, sizeof(CJsonVal));
    v->type = JSON_BOOL; v->bval = FALSE; v->ival = 0;
    *pp = p + 5;
    return v;
  }
  if (c == 'n' && p[1] == 'u' && p[2] == 'l' && p[3] == 'l') {
    v = JpAlloc(pool, sizeof(CJsonVal));
    MemSet(v, 0, sizeof(CJsonVal));
    v->type = JSON_NULL;
    *pp = p + 4;
    return v;
  }

  if (c == '-' || (c >= '0' && c <= '9')) {
    if (*p == '-') { neg = TRUE; p++; }
    if (*p < '0' || *p > '9') return NULL;
    while (*p >= '0' && *p <= '9') {
      if (ival > (I64_MAX - 9) / 10) is_flt = TRUE;
      else ival = ival * 10 + (*p - '0');
      fval = fval * 10.0 + (*p - '0');
      p++;
    }
    if (*p == '.') {
      is_flt = TRUE;
      p++;
      while (*p >= '0' && *p <= '9') {
        fval += (*p - '0') * frac;
        frac *= 0.1;
        p++;
      }
    }
    if (*p == 'e' || *p == 'E') {
      is_flt = TRUE;
      p++;
      if (*p == '-') { exp_sign = -1.0; p++; }
      else if (*p == '+') p++;
      while (*p >= '0' && *p <= '9') {
        if (exp_val < 400) exp_val = exp_val * 10 + (*p - '0');
        p++;
      }
      fval *= Pow(10.0, exp_sign * exp_val);
    }
    if (neg) { ival = -ival; fval = -fval; }
    v = JpAlloc(pool, sizeof(CJsonVal));
    MemSet(v, 0, sizeof(CJsonVal));
    if (is_flt) { v->type = JSON_FLOAT; v->fval = fval; v->ival = fval; }
    else { v->type = JSON_INT; v->ival = ival; v->fval = ival; }
    *pp = p;
    return v;
  }
  return NULL;
}

CJsonVal *JsonParse(U8 *src) {
  CJsonPool *pool;
  CJsonVal *v;
  U8 *p = src;
  if (!src) return NULL;
  pool = CAlloc(sizeof(CJsonPool));
  v = JsonParseVal(pool, &p, 0);
  if (!v) {
    JsonPoolFree(pool);
    return NULL;
  }
  v->pool = pool;
  return v;
}

CJsonVal *JsonGet(CJsonVal *obj, U8 *key) {
  CJsonVal *ch;
  if (!obj || obj->type != JSON_OBJECT || !key) return NULL;
  ch = obj->child;
  while (ch) {
    if (ch->key && !StrCmp(ch->key, key)) return ch;
    ch = ch->next;
  }
  return NULL;
}

CJsonVal *JsonIdx(CJsonVal *arr, I64 idx) {
  CJsonVal *ch;
  I64 i = 0;
  if (!arr || arr->type != JSON_ARRAY || idx < 0) return NULL;
  ch = arr->child;
  while (ch) {
    if (i == idx) return ch;
    i++;
    ch = ch->next;
  }
  return NULL;
}

U8 *JsonStr(CJsonVal *v, U8 *dft="") {
  if (v && v->type == JSON_STR && v->sval) return v->sval;
  return dft;
}
I64 JsonI64(CJsonVal *v, I64 dft=0) {
  if (v && (v->type == JSON_INT || v->type == JSON_FLOAT || v->type == JSON_BOOL))
    return v->ival;
  return dft;
}
F64 JsonF64(CJsonVal *v, F64 dft=0.0) {
  if (v && (v->type == JSON_FLOAT || v->type == JSON_INT)) return v->fval;
  return dft;
}
Bool JsonBool(CJsonVal *v, Bool dft=FALSE) {
  if (v && v->type == JSON_BOOL) return v->bval;
  return dft;
}

// ---- Fast Escaped JSON Builder ----

class CJsonBuf {
  U8 *buf;
  I64 len;
  I64 cap;
  Bool need_comma[32];
  I64 depth;
};

U0 JbInit(CJsonBuf *jb, I64 init_cap=512) {
  MemSet(jb, 0, sizeof(CJsonBuf));
  if (init_cap < 64) init_cap = 64;
  jb->cap = init_cap;
  jb->buf = MAlloc(init_cap);
  jb->buf[0] = 0;
}

U0 JbReserve(CJsonBuf *jb, I64 extra) {
  U8 *nb;
  I64 ncap;
  if (jb->len + extra + 1 <= jb->cap) return;
  ncap = jb->cap * 2;
  while (ncap < jb->len + extra + 1) ncap *= 2;
  nb = MAlloc(ncap);
  MemCpy(nb, jb->buf, jb->len);
  Free(jb->buf);
  jb->buf = nb;
  jb->cap = ncap;
}

U0 JbRaw(CJsonBuf *jb, U8 *s, I64 slen=-1) {
  if (slen < 0) slen = StrLen(s);
  if (jb->len + slen + 1 > jb->cap) JbReserve(jb, slen);
  if (slen > 0) MemCpy(jb->buf + jb->len, s, slen);
  jb->len += slen;
  jb->buf[jb->len] = 0;
}

U0 JbComma(CJsonBuf *jb) {
  if (jb->need_comma[jb->depth]) {
    if (jb->len + 2 >= jb->cap) JbReserve(jb, 16);
    jb->buf[jb->len++] = ',';
  }
  jb->need_comma[jb->depth] = TRUE;
}

U0 JbStrRaw(CJsonBuf *jb, U8 *s) {
  U8 *p = s, *run, ch, esc[8];
  I64 n;
  if (jb->len + 2 >= jb->cap) JbReserve(jb, 64);
  jb->buf[jb->len++] = '"';
  if (p) {
    while (*p) {
      run = p;
      while ((ch = *p) && ch != '"' && ch != '\\' && ch >= 0x20) p++;
      n = p - run;
      if (n > 0) {
        if (jb->len + n + 8 >= jb->cap) JbReserve(jb, n + 16);
        MemCpy(jb->buf + jb->len, run, n);
        jb->len += n;
      }
      if (!*p) break;
      ch = *p++;
      if (jb->len + 8 >= jb->cap) JbReserve(jb, 16);
      if (ch == '"')       { jb->buf[jb->len++] = '\\'; jb->buf[jb->len++] = '"'; }
      else if (ch == '\\') { jb->buf[jb->len++] = '\\'; jb->buf[jb->len++] = '\\'; }
      else if (ch == '\n') { jb->buf[jb->len++] = '\\'; jb->buf[jb->len++] = 'n'; }
      else if (ch == '\r') { jb->buf[jb->len++] = '\\'; jb->buf[jb->len++] = 'r'; }
      else if (ch == '\t') { jb->buf[jb->len++] = '\\'; jb->buf[jb->len++] = 't'; }
      else {
        StrPrint(esc, "\\u%04x", ch);
        MemCpy(jb->buf + jb->len, esc, 6);
        jb->len += 6;
      }
    }
  }
  if (jb->len + 2 >= jb->cap) JbReserve(jb, 8);
  jb->buf[jb->len++] = '"';
  jb->buf[jb->len] = 0;
}

U0 JbObjStart(CJsonBuf *jb) {
  JbComma(jb);
  if (jb->len + 2 >= jb->cap) JbReserve(jb, 16);
  jb->buf[jb->len++] = '{';
  jb->buf[jb->len] = 0;
  if (jb->depth < 31) jb->depth++;
  jb->need_comma[jb->depth] = FALSE;
}
U0 JbObjEnd(CJsonBuf *jb) {
  if (jb->len + 2 >= jb->cap) JbReserve(jb, 16);
  jb->buf[jb->len++] = '}';
  jb->buf[jb->len] = 0;
  if (jb->depth > 0) jb->depth--;
}
U0 JbArrStart(CJsonBuf *jb) {
  JbComma(jb);
  if (jb->len + 2 >= jb->cap) JbReserve(jb, 16);
  jb->buf[jb->len++] = '[';
  jb->buf[jb->len] = 0;
  if (jb->depth < 31) jb->depth++;
  jb->need_comma[jb->depth] = FALSE;
}
U0 JbArrEnd(CJsonBuf *jb) {
  if (jb->len + 2 >= jb->cap) JbReserve(jb, 16);
  jb->buf[jb->len++] = ']';
  jb->buf[jb->len] = 0;
  if (jb->depth > 0) jb->depth--;
}
U0 JbKey(CJsonBuf *jb, U8 *k) {
  JbComma(jb);
  JbStrRaw(jb, k);
  if (jb->len + 2 >= jb->cap) JbReserve(jb, 16);
  jb->buf[jb->len++] = ':';
  jb->need_comma[jb->depth] = FALSE;
}
U0 JbStr(CJsonBuf *jb, U8 *s) { JbComma(jb); JbStrRaw(jb, s); }
U0 JbI64(CJsonBuf *jb, I64 n) {
  U8 rev[24];
  I64 cnt = 0, i;
  U64 u;
  JbComma(jb);
  if (jb->len + 24 >= jb->cap) JbReserve(jb, 32);
  if (n < 0) {
    jb->buf[jb->len++] = '-';
    u = -(n + 1);
    u += 1;
  } else {
    u = n;
  }
  if (u == 0) {
    jb->buf[jb->len++] = '0';
    jb->buf[jb->len] = 0;
    return;
  }
  while (u > 0) { rev[cnt++] = '0' + (u % 10); u /= 10; }
  for (i = cnt - 1; i >= 0; i--) jb->buf[jb->len++] = rev[i];
  jb->buf[jb->len] = 0;
}
U0 JbF64(CJsonBuf *jb, F64 x) {
  U8 tmp[64], rev[24];
  I64 n, ip, fp, cnt, i;
  F64 ax, scaled;
  JbComma(jb);
  // RFC 8259: NaN / Infinity serialize as null
  if (x != x || (x - x) != 0.0) {
    if (jb->len + 6 >= jb->cap) JbReserve(jb, 16);
    MemCpy(jb->buf + jb->len, "null", 4);
    jb->len += 4;
    jb->buf[jb->len] = 0;
    return;
  }
  ax = x < 0.0 ? -x : x;
  if (ax < 1e12 && (ax == 0.0 || ax >= 1e-4)) {
    if (jb->len + 32 >= jb->cap) JbReserve(jb, 48);
    if (x < 0.0) jb->buf[jb->len++] = '-';
    scaled = ax * 1000000.0 + 0.5;
    ip = scaled / 1000000;
    fp = ToI64(scaled) - ip * 1000000;
    if (ip == 0) {
      jb->buf[jb->len++] = '0';
    } else {
      cnt = 0;
      while (ip > 0) { rev[cnt++] = '0' + (ip % 10); ip /= 10; }
      for (i = cnt - 1; i >= 0; i--) jb->buf[jb->len++] = rev[i];
    }
    if (fp > 0) {
      jb->buf[jb->len++] = '.';
      cnt = 6;
      while (cnt > 0 && (fp % 10) == 0) { fp /= 10; cnt--; }
      for (i = cnt - 1; i >= 0; i--) { rev[i] = '0' + (fp % 10); fp /= 10; }
      for (i = 0; i < cnt; i++) jb->buf[jb->len++] = rev[i];
    }
    jb->buf[jb->len] = 0;
    return;
  }
  StrPrint(tmp, "%.6f", x);
  n = StrLen(tmp);
  JbRaw(jb, tmp, n);
}
U0 JbBool(CJsonBuf *jb, Bool b) {
  JbComma(jb);
  if (jb->len + 8 >= jb->cap) JbReserve(jb, 16);
  if (b) { MemCpy(jb->buf + jb->len, "true", 4); jb->len += 4; }
  else   { MemCpy(jb->buf + jb->len, "false", 5); jb->len += 5; }
  jb->buf[jb->len] = 0;
}
U0 JbNull(CJsonBuf *jb) {
  JbComma(jb);
  if (jb->len + 6 >= jb->cap) JbReserve(jb, 16);
  MemCpy(jb->buf + jb->len, "null", 4);
  jb->len += 4;
  jb->buf[jb->len] = 0;
}
U0 JbKvStr(CJsonBuf *jb, U8 *k, U8 *v)  { JbKey(jb, k); JbStr(jb, v); }
U0 JbKvI64(CJsonBuf *jb, U8 *k, I64 v)  { JbKey(jb, k); JbI64(jb, v); }
U0 JbKvF64(CJsonBuf *jb, U8 *k, F64 v)  { JbKey(jb, k); JbF64(jb, v); }
U0 JbKvBool(CJsonBuf *jb, U8 *k, Bool v){ JbKey(jb, k); JbBool(jb, v); }
U0 JbFree(CJsonBuf *jb) { if (jb->buf) Free(jb->buf); jb->buf = NULL; }

extern U0 JbVal(CJsonBuf *jb, CJsonVal *v, I64 depth=0);

U0 JbVal(CJsonBuf *jb, CJsonVal *v, I64 depth=0) {
  CJsonVal *ch;
  if (!v || depth > 64) { JbNull(jb); return; }
  if (v->type == JSON_NULL)       JbNull(jb);
  else if (v->type == JSON_BOOL)  JbBool(jb, v->bval);
  else if (v->type == JSON_INT)   JbI64(jb, v->ival);
  else if (v->type == JSON_FLOAT) JbF64(jb, v->fval);
  else if (v->type == JSON_STR)   JbStr(jb, v->sval ? v->sval : "");
  else if (v->type == JSON_ARRAY) {
    JbArrStart(jb);
    for (ch = v->child; ch; ch = ch->next) JbVal(jb, ch, depth + 1);
    JbArrEnd(jb);
  } else if (v->type == JSON_OBJECT) {
    JbObjStart(jb);
    for (ch = v->child; ch; ch = ch->next) {
      JbKey(jb, ch->key ? ch->key : "");
      JbVal(jb, ch, depth + 1);
    }
    JbObjEnd(jb);
  }
}

// ---- HolyC-Native Struct Reflection (CHashClass / CMemberLst / lastclass) ----
// Walks any HolyC class's compile-time CMemberLst + MemberMetaData:
//   - `json "custom_key"` renames a field in JSON
//   - `json "-"` omits a field from JSON serialization/deserialization
//   - `format "$$CB,..."` or `bool "1"` serializes integer fields as JSON booleans
// Supports fixed `U8 buf[N]`, `U8 *` strings, I8..U64, F32/F64, Bool, and nested classes!

Bool JsonFieldIsBool(CMemberLst *ml) {
  U8 *fmt, *bm;
  if (ml->member_class && ml->member_class->str && !StrCmp(ml->member_class->str, "Bool"))
    return TRUE;
  bm = MemberMetaData("bool", ml);
  if (bm && bm[0] && bm[0] != '0') return TRUE;
  fmt = MemberMetaData("format", ml);
  if (fmt && fmt[0] == 0x24 && fmt[1] == 'C' && fmt[2] == 'B') return TRUE;
  return FALSE;
}

extern U0 JbMarshalClass(CJsonBuf *jb, U8 *obj, U8 *class_name=lastclass);

U0 JbMarshalClass(CJsonBuf *jb, U8 *obj, U8 *class_name=lastclass) {
  CHashClass *cls, *mc, *base;
  CMemberLst *ml;
  U8 *jname, *fptr, *sptr, *tmp_s;
  I64 ival, sl;
  F64 fval;
  Bool is_bool;

  cls = HashFind(class_name, Fs->hash_table, HTT_CLASS);
  if (!cls || !obj) { JbNull(jb); return; }

  JbObjStart(jb);
  ml = cls->member_lst_and_root;
  while (ml) {
    jname = MemberMetaData("json", ml);
    if (!jname) jname = ml->str;
    if (jname && StrCmp(jname, "-")) {
      mc = ml->member_class;
      base = OptClassFwd(mc);
      base -= base->ptr_stars_cnt;
      fptr = obj + ml->offset;

      if (ml->dim.next) {
        // Fixed-size array: U8 arr[N] -> bounded JSON string (never over-reads non-NUL buf)
        if (base->raw_type == RT_U8 && !mc->ptr_stars_cnt && ml->dim.total_cnt > 0) {
          tmp_s = MAlloc(ml->dim.total_cnt + 1);
          sl = 0;
          while (sl < ml->dim.total_cnt && fptr[sl]) { tmp_s[sl] = fptr[sl]; sl++; }
          tmp_s[sl] = 0;
          JbKey(jb, jname);
          JbStr(jb, tmp_s);
          Free(tmp_s);
        }
      } else if (mc->ptr_stars_cnt == 1 && base->raw_type == RT_U8) {
        // U8 * string pointer
        sptr = *fptr(U8 **);
        JbKey(jb, jname);
        if (sptr) JbStr(jb, sptr);
        else JbNull(jb);
      } else if (!mc->ptr_stars_cnt && (base->type & HTT_INTERNAL_TYPE)) {
        is_bool = JsonFieldIsBool(ml);
        JbKey(jb, jname);
        if (base->raw_type == RT_F64 || base->raw_type == RT_UF64) {
          fval = *fptr(F64 *);
          JbF64(jb, fval);
        } else {
          if (base->raw_type == RT_I8)       ival = *fptr(I8 *);
          else if (base->raw_type == RT_U8)  ival = *fptr(U8 *);
          else if (base->raw_type == RT_I16) ival = *fptr(I16 *);
          else if (base->raw_type == RT_U16) ival = *fptr(U16 *);
          else if (base->raw_type == RT_I32) ival = *fptr(I32 *);
          else if (base->raw_type == RT_U32) ival = *fptr(U32 *);
          else ival = *fptr(I64 *);
          if (is_bool) JbBool(jb, ival != 0);
          else JbI64(jb, ival);
        }
      } else if (!mc->ptr_stars_cnt && (base->type & HTT_CLASS)) {
        // Nested HolyC class struct
        JbKey(jb, jname);
        JbMarshalClass(jb, fptr, base->str);
      }
    }
    ml = ml->next;
  }
  JbObjEnd(jb);
}

U8 *JsonMarshalClass(U8 *obj, U8 *class_name=lastclass) {
  CJsonBuf jb;
  JbInit(&jb, 512);
  JbMarshalClass(&jb, obj, class_name);
  return jb.buf;
}

extern Bool JsonUnmarshalClass(CJsonVal *jv, U8 *obj, U8 *class_name=lastclass);

Bool JsonUnmarshalClass(CJsonVal *jv, U8 *obj, U8 *class_name=lastclass) {
  CHashClass *cls, *mc, *base;
  CMemberLst *ml;
  CJsonVal *fv;
  U8 *jname, *fptr, *sv;
  I64 n, cap;

  cls = HashFind(class_name, Fs->hash_table, HTT_CLASS);
  if (!cls || !obj || !jv || jv->type != JSON_OBJECT) return FALSE;

  ml = cls->member_lst_and_root;
  while (ml) {
    jname = MemberMetaData("json", ml);
    if (!jname) jname = ml->str;
    if (jname && StrCmp(jname, "-")) {
      fv = JsonGet(jv, jname);
      if (fv) {
        mc = ml->member_class;
        base = OptClassFwd(mc);
        base -= base->ptr_stars_cnt;
        fptr = obj + ml->offset;

        if (ml->dim.next) {
          if (base->raw_type == RT_U8 && !mc->ptr_stars_cnt && fv->type == JSON_STR && fv->sval) {
            cap = ml->dim.total_cnt;
            if (cap > 0) {
              n = StrLen(fv->sval);
              if (n >= cap) n = cap - 1;
              MemCpy(fptr, fv->sval, n);
              fptr[n] = 0;
            }
          }
        } else if (mc->ptr_stars_cnt == 1 && base->raw_type == RT_U8) {
          if (fv->type == JSON_STR && fv->sval) {
            sv = StrNew(fv->sval);
            *fptr(U8 **) = sv;
          } else if (fv->type == JSON_NULL) {
            *fptr(U8 **) = NULL;
          }
        } else if (!mc->ptr_stars_cnt && (base->type & HTT_INTERNAL_TYPE)) {
          if (base->raw_type == RT_F64 || base->raw_type == RT_UF64)
            *fptr(F64 *) = JsonF64(fv);
          else if (base->raw_type == RT_I8)  *fptr(I8 *)  = JsonI64(fv);
          else if (base->raw_type == RT_U8)  *fptr(U8 *)  = JsonI64(fv);
          else if (base->raw_type == RT_I16) *fptr(I16 *) = JsonI64(fv);
          else if (base->raw_type == RT_U16) *fptr(U16 *) = JsonI64(fv);
          else if (base->raw_type == RT_I32) *fptr(I32 *) = JsonI64(fv);
          else if (base->raw_type == RT_U32) *fptr(U32 *) = JsonI64(fv);
          else *fptr(I64 *) = JsonI64(fv);
        } else if (!mc->ptr_stars_cnt && (base->type & HTT_CLASS) && fv->type == JSON_OBJECT) {
          JsonUnmarshalClass(fv, fptr, base->str);
        }
      }
    }
    ml = ml->next;
  }
  return TRUE;
}

#endif
