// DolNet/Json.HC — Pure-HolyC JSON Parser & Builder for DolNet
// Supports full RFC 8259 JSON: objects, arrays, strings (escapes & \uXXXX),
// integers/floats, booleans, null. Safe escaped JSON serialization via CJsonBuf.

#ifndef DOLNET_JSON_HC
#define DOLNET_JSON_HC

#define JSON_NULL   0
#define JSON_BOOL   1
#define JSON_INT    2
#define JSON_FLOAT  3
#define JSON_STR    4
#define JSON_ARRAY  5
#define JSON_OBJECT 6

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
};

U0 JsonFree(CJsonVal *v) {
  CJsonVal *ch, *nxt;
  if (!v) return;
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

U0 JsonSkipWs(U8 **pp) {
  U8 *p = *pp;
  while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
  *pp = p;
}

I64 JsonHexNib(U8 c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

U8 *JsonParseStrRaw(U8 **pp) {
  U8 *p = *pp, *out, *nbuf;
  I64 cap = 64, len = 0, h0, h1, h2, h3, cp;
  if (*p != '"') return NULL;
  p++;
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
  out[len] = 0;
  *pp = p;
  return out;
}

extern CJsonVal *JsonParseVal(U8 **pp, I64 depth);

CJsonVal *JsonParseVal(U8 **pp, I64 depth) {
  U8 *p, *s, *k, *num_start;
  CJsonVal *v, *elem;
  Bool neg = FALSE, is_flt = FALSE;
  I64 ival = 0;
  F64 fval = 0.0, frac = 0.1, exp_sign = 1.0;
  I64 exp_val = 0;

  if (depth > 64) return NULL;
  JsonSkipWs(pp);
  p = *pp;
  if (!*p) return NULL;

  if (*p == '"') {
    s = JsonParseStrRaw(&p);
    if (!s) return NULL;
    v = CAlloc(sizeof(CJsonVal));
    v->type = JSON_STR;
    v->sval = s;
    *pp = p;
    return v;
  }

  if (*p == '{') {
    p++;
    v = CAlloc(sizeof(CJsonVal));
    v->type = JSON_OBJECT;
    JsonSkipWs(&p);
    if (*p == '}') { *pp = p + 1; return v; }
    while (*p) {
      JsonSkipWs(&p);
      k = JsonParseStrRaw(&p);
      if (!k) { JsonFree(v); return NULL; }
      JsonSkipWs(&p);
      if (*p != ':') { Free(k); JsonFree(v); return NULL; }
      p++;
      elem = JsonParseVal(&p, depth + 1);
      if (!elem) { Free(k); JsonFree(v); return NULL; }
      elem->key = k;
      if (!v->child) { v->child = elem; v->tail = elem; }
      else { v->tail->next = elem; v->tail = elem; }
      v->count++;
      JsonSkipWs(&p);
      if (*p == ',') { p++; }
      else if (*p == '}') { *pp = p + 1; return v; }
      else { JsonFree(v); return NULL; }
    }
    JsonFree(v);
    return NULL;
  }

  if (*p == '[') {
    p++;
    v = CAlloc(sizeof(CJsonVal));
    v->type = JSON_ARRAY;
    JsonSkipWs(&p);
    if (*p == ']') { *pp = p + 1; return v; }
    while (*p) {
      elem = JsonParseVal(&p, depth + 1);
      if (!elem) { JsonFree(v); return NULL; }
      if (!v->child) { v->child = elem; v->tail = elem; }
      else { v->tail->next = elem; v->tail = elem; }
      v->count++;
      JsonSkipWs(&p);
      if (*p == ',') { p++; }
      else if (*p == ']') { *pp = p + 1; return v; }
      else { JsonFree(v); return NULL; }
    }
    JsonFree(v);
    return NULL;
  }

  if (!MemCmp(p, "true", 4)) {
    v = CAlloc(sizeof(CJsonVal));
    v->type = JSON_BOOL; v->bval = TRUE; v->ival = 1;
    *pp = p + 4;
    return v;
  }
  if (!MemCmp(p, "false", 5)) {
    v = CAlloc(sizeof(CJsonVal));
    v->type = JSON_BOOL; v->bval = FALSE; v->ival = 0;
    *pp = p + 5;
    return v;
  }
  if (!MemCmp(p, "null", 4)) {
    v = CAlloc(sizeof(CJsonVal));
    v->type = JSON_NULL;
    *pp = p + 4;
    return v;
  }

  if (*p == '-' || (*p >= '0' && *p <= '9')) {
    num_start = p;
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
    v = CAlloc(sizeof(CJsonVal));
    if (is_flt) { v->type = JSON_FLOAT; v->fval = fval; v->ival = fval; }
    else { v->type = JSON_INT; v->ival = ival; v->fval = ival; }
    *pp = p;
    return v;
  }
  return NULL;
}

CJsonVal *JsonParse(U8 *src) {
  U8 *p = src;
  if (!src) return NULL;
  return JsonParseVal(&p, 0);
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

// ---- Escaped JSON Builder ----

class CJsonBuf {
  U8 *buf;
  I64 len;
  I64 cap;
  Bool need_comma[32];
  I64 depth;
};

U0 JbInit(CJsonBuf *jb, I64 init_cap=512) {
  MemSet(jb, 0, sizeof(CJsonBuf));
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
  JbReserve(jb, slen);
  if (slen > 0) MemCpy(jb->buf + jb->len, s, slen);
  jb->len += slen;
  jb->buf[jb->len] = 0;
}

U0 JbComma(CJsonBuf *jb) {
  if (jb->need_comma[jb->depth]) JbRaw(jb, ",", 1);
  jb->need_comma[jb->depth] = TRUE;
}

U0 JbStrRaw(CJsonBuf *jb, U8 *s) {
  U8 ch, esc[8];
  JbRaw(jb, "\"", 1);
  if (s) {
    while ((ch = *s++)) {
      if (ch == '"')       JbRaw(jb, "\\\"", 2);
      else if (ch == '\\') JbRaw(jb, "\\\\", 2);
      else if (ch == '\n') JbRaw(jb, "\\n", 2);
      else if (ch == '\r') JbRaw(jb, "\\r", 2);
      else if (ch == '\t') JbRaw(jb, "\\t", 2);
      else if (ch < 0x20) {
        StrPrint(esc, "\\u%04x", ch);
        JbRaw(jb, esc, 6);
      } else {
        JbRaw(jb, &ch, 1);
      }
    }
  }
  JbRaw(jb, "\"", 1);
}

U0 JbObjStart(CJsonBuf *jb) {
  JbComma(jb);
  JbRaw(jb, "{", 1);
  if (jb->depth < 31) jb->depth++;
  jb->need_comma[jb->depth] = FALSE;
}
U0 JbObjEnd(CJsonBuf *jb) {
  JbRaw(jb, "}", 1);
  if (jb->depth > 0) jb->depth--;
}
U0 JbArrStart(CJsonBuf *jb) {
  JbComma(jb);
  JbRaw(jb, "[", 1);
  if (jb->depth < 31) jb->depth++;
  jb->need_comma[jb->depth] = FALSE;
}
U0 JbArrEnd(CJsonBuf *jb) {
  JbRaw(jb, "]", 1);
  if (jb->depth > 0) jb->depth--;
}
U0 JbKey(CJsonBuf *jb, U8 *k) {
  JbComma(jb);
  JbStrRaw(jb, k);
  JbRaw(jb, ":", 1);
  jb->need_comma[jb->depth] = FALSE;
}
U0 JbStr(CJsonBuf *jb, U8 *s) { JbComma(jb); JbStrRaw(jb, s); }
U0 JbI64(CJsonBuf *jb, I64 n) {
  U8 tmp[32];
  JbComma(jb);
  StrPrint(tmp, "%d", n);
  JbRaw(jb, tmp);
}
U0 JbF64(CJsonBuf *jb, F64 x) {
  U8 tmp[64];
  JbComma(jb);
  StrPrint(tmp, "%.6f", x);
  JbRaw(jb, tmp);
}
U0 JbBool(CJsonBuf *jb, Bool b) {
  JbComma(jb);
  if (b) JbRaw(jb, "true", 4);
  else JbRaw(jb, "false", 5);
}
U0 JbNull(CJsonBuf *jb) { JbComma(jb); JbRaw(jb, "null", 4); }
U0 JbKvStr(CJsonBuf *jb, U8 *k, U8 *v)  { JbKey(jb, k); JbStr(jb, v); }
U0 JbKvI64(CJsonBuf *jb, U8 *k, I64 v)  { JbKey(jb, k); JbI64(jb, v); }
U0 JbKvF64(CJsonBuf *jb, U8 *k, F64 v)  { JbKey(jb, k); JbF64(jb, v); }
U0 JbKvBool(CJsonBuf *jb, U8 *k, Bool v){ JbKey(jb, k); JbBool(jb, v); }
U0 JbFree(CJsonBuf *jb) { if (jb->buf) Free(jb->buf); jb->buf = NULL; }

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
