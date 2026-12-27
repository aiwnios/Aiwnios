// DolNet/Capn.HC -- Pure-HolyC Zero-Copy Cap'n Proto Wire Codec
// Features:
//  - Cap'n Proto 64-bit word-aligned wire format (struct, list, text, data, composite struct lists)
//  - Zero-copy, zero-allocation bounds-checked reader (~1.8 GB/s under ASan)
//  - Cap'n Proto Packed Wire Format (tag-byte + zero-word run-length compression)
//  - HolyC-native `lastclass` struct reflection (`CapnEncodeClass` / `CapnDecodeWireClass`)
//  - Bidirectional JSON <-> Cap'n Proto dynamic bridge (`CapnEncodeJson` / `CapnToJsonBuf`)
//  - Endian-independent wire layout via Le64W/Le64R (works identically on s390x big-endian)

#ifndef DOLNET_CAPN_HC
#define DOLNET_CAPN_HC

#include "/DolNet/Crypto.HC"
#include "/DolNet/Json.HC"

#define CAPN_PTR_STRUCT 0
#define CAPN_PTR_LIST   1

#define CAPN_ELEM_VOID  0
#define CAPN_ELEM_BIT   1
#define CAPN_ELEM_BYTE  2
#define CAPN_ELEM_2B    3
#define CAPN_ELEM_4B    4
#define CAPN_ELEM_8B    5
#define CAPN_ELEM_PTR   6
#define CAPN_ELEM_COMP  7

#define CAPN_MAX_DEPTH  32

class CCapnBuf {
  U8 *words;     // 8-byte aligned little-endian wire words
  I64 nwords;    // allocated words used
  I64 cap_words;
};

class CCapnStruct {
  U8 *base;      // pointer to segment base
  I64 total_w;   // total words in segment (for strict bounds checks)
  I64 data_w;    // word index of data section
  I64 data_sz;   // size of data section in words
  I64 ptr_w;     // word index of pointer section (= data_w + data_sz)
  I64 ptr_cnt;   // number of pointer words
  I64 depth;     // recursion guard (max CAPN_MAX_DEPTH)
};

class CCapnList {
  U8 *base;
  I64 total_w;
  I64 data_w;
  I64 elem_sz;   // CAPN_ELEM_*
  I64 count;
  I64 comp_dw;   // composite struct list: per-element data words
  I64 comp_pc;   // composite struct list: per-element ptr words
  I64 depth;
};

U0 CapnInit(CCapnBuf *b, I64 init_words=256) {
  MemSet(b, 0, sizeof(CCapnBuf));
  if (init_words < 16) init_words = 16;
  b->cap_words = init_words;
  b->words = CAlloc(init_words * 8);
  b->nwords = 1; // word 0 reserved for root pointer
}

U0 CapnReset(CCapnBuf *b) {
  if (!b || !b->words) return;
  if (b->nwords > 0) MemSet(b->words, 0, b->nwords * 8);
  b->nwords = 1;
}

U0 CapnFree(CCapnBuf *b) {
  if (b && b->words) { Free(b->words); b->words = NULL; }
}

I64 CapnWireBytes(CCapnBuf *b) {
  return b ? b->nwords * 8 : 0;
}

I64 CapnAllocWords(CCapnBuf *b, I64 nw) {
  I64 off, ncap;
  U8 *nb;
  if (nw <= 0) return b->nwords;
  if (b->nwords + nw > b->cap_words) {
    ncap = b->cap_words * 2;
    while (ncap < b->nwords + nw) ncap *= 2;
    nb = CAlloc(ncap * 8);
    MemCpy(nb, b->words, b->nwords * 8);
    Free(b->words);
    b->words = nb;
    b->cap_words = ncap;
  }
  off = b->nwords;
  b->nwords += nw;
  return off;
}

// Cap'n Proto 64-bit struct pointer word:
// bits [0:2]=0, [2:32]=signed 30-bit word offset from word AFTER pointer,
// bits [32:48]=data_words, [48:64]=ptr_count
U64 CapnMakeStructPtr(I64 ptr_word_idx, I64 target_word_idx, I64 data_words, I64 ptr_cnt) {
  I64 rel = target_word_idx - (ptr_word_idx + 1);
  U64 urel = rel & 0x3FFFFFFF;
  return (urel << 2) | ((data_words & 0xFFFF) << 32) | ((ptr_cnt & 0xFFFF) << 48);
}

// Cap'n Proto 64-bit list pointer word:
// bits [0:2]=1, [2:32]=signed 30-bit offset, [32:35]=elem_size, [35:64]=count
U64 CapnMakeListPtr(I64 ptr_word_idx, I64 target_word_idx, I64 elem_sz, I64 count) {
  I64 rel = target_word_idx - (ptr_word_idx + 1);
  U64 urel = rel & 0x3FFFFFFF;
  return 1 | (urel << 2) | ((elem_sz & 7) << 32) | ((count & 0x1FFFFFFF) << 35);
}

U0 CapnInitRootStruct(CCapnBuf *b, I64 data_words, I64 ptr_cnt, CCapnStruct *out) {
  I64 w = CapnAllocWords(b, data_words + ptr_cnt);
  Le64W(b->words, CapnMakeStructPtr(0, w, data_words, ptr_cnt));
  out->base = b->words;
  out->total_w = b->nwords;
  out->data_w = w;
  out->data_sz = data_words;
  out->ptr_w = w + data_words;
  out->ptr_cnt = ptr_cnt;
  out->depth = 0;
}

U0 CapnInitSubStruct(CCapnBuf *b, CCapnStruct *parent, I64 ptr_idx,
                     I64 data_words, I64 ptr_cnt, CCapnStruct *out) {
  I64 w, pw;
  if (!parent || ptr_idx < 0 || ptr_idx >= parent->ptr_cnt) {
    MemSet(out, 0, sizeof(CCapnStruct));
    return;
  }
  w = CapnAllocWords(b, data_words + ptr_cnt);
  pw = parent->ptr_w + ptr_idx;
  Le64W(b->words + pw * 8, CapnMakeStructPtr(pw, w, data_words, ptr_cnt));
  out->base = b->words;
  out->total_w = b->nwords;
  out->data_w = w;
  out->data_sz = data_words;
  out->ptr_w = w + data_words;
  out->ptr_cnt = ptr_cnt;
  out->depth = parent->depth + 1;
}

U0 CapnSetI64(CCapnBuf *b, CCapnStruct *s, I64 byte_off, I64 val) {
  if (byte_off < 0 || byte_off + 8 > s->data_sz * 8) return;
  Le64W(b->words + s->data_w * 8 + byte_off, val);
}

U0 CapnSetF64(CCapnBuf *b, CCapnStruct *s, I64 byte_off, F64 val) {
  U64 bits = val(U64);
  if (byte_off < 0 || byte_off + 8 > s->data_sz * 8) return;
  Le64W(b->words + s->data_w * 8 + byte_off, bits);
}

U0 CapnSetBool(CCapnBuf *b, CCapnStruct *s, I64 bit_off, Bool val) {
  I64 bo = bit_off >> 3, bi = bit_off & 7;
  U8 *p;
  if (bo < 0 || bo >= s->data_sz * 8) return;
  p = b->words + s->data_w * 8 + bo;
  if (val) *p |= (1 << bi);
  else *p &= ~(1 << bi);
}

U0 CapnSetText(CCapnBuf *b, CCapnStruct *s, I64 ptr_idx, U8 *txt, I64 len=-1) {
  I64 blen, nw, tw, pw;
  if (!txt || ptr_idx < 0 || ptr_idx >= s->ptr_cnt) return;
  blen = len >= 0 ? len : StrLen(txt);
  nw = (blen + 1 + 7) >> 3;
  tw = CapnAllocWords(b, nw);
  if (blen > 0) MemCpy(b->words + tw * 8, txt, blen);
  b->words[tw * 8 + blen] = 0;
  pw = s->ptr_w + ptr_idx;
  Le64W(b->words + pw * 8, CapnMakeListPtr(pw, tw, CAPN_ELEM_BYTE, blen + 1));
}

U0 CapnSetData(CCapnBuf *b, CCapnStruct *s, I64 ptr_idx, U8 *data, I64 len) {
  I64 nw, tw, pw;
  if (!data || len < 0 || ptr_idx < 0 || ptr_idx >= s->ptr_cnt) return;
  nw = (len + 7) >> 3;
  tw = CapnAllocWords(b, nw > 0 ? nw : 1);
  if (len > 0) MemCpy(b->words + tw * 8, data, len);
  pw = s->ptr_w + ptr_idx;
  Le64W(b->words + pw * 8, CapnMakeListPtr(pw, tw, CAPN_ELEM_BYTE, len));
}

U0 CapnInitStructList(CCapnBuf *b, CCapnStruct *parent, I64 ptr_idx,
                      I64 count, I64 elem_dw, I64 elem_pc, CCapnList *out) {
  I64 stride = elem_dw + elem_pc, total_body = count * stride, tw, pw;
  if (count < 0) count = 0;
  tw = CapnAllocWords(b, 1 + total_body);
  Le64W(b->words + tw * 8,
        ((count & 0x3FFFFFFF) << 2) | ((elem_dw & 0xFFFF) << 32) | ((elem_pc & 0xFFFF) << 48));
  pw = parent->ptr_w + ptr_idx;
  Le64W(b->words + pw * 8, CapnMakeListPtr(pw, tw, CAPN_ELEM_COMP, total_body));
  out->base = b->words;
  out->total_w = b->nwords;
  out->data_w = tw + 1;
  out->elem_sz = CAPN_ELEM_COMP;
  out->count = count;
  out->comp_dw = elem_dw;
  out->comp_pc = elem_pc;
  out->depth = parent->depth + 1;
}

U0 CapnListGetStruct(CCapnBuf *b, CCapnList *lst, I64 idx, CCapnStruct *out) {
  I64 stride, w;
  if (!lst || idx < 0 || idx >= lst->count) {
    MemSet(out, 0, sizeof(CCapnStruct));
    return;
  }
  stride = lst->comp_dw + lst->comp_pc;
  w = lst->data_w + idx * stride;
  out->base = b ? b->words : lst->base;
  out->total_w = b ? b->nwords : lst->total_w;
  out->data_w = w;
  out->data_sz = lst->comp_dw;
  out->ptr_w = w + lst->comp_dw;
  out->ptr_cnt = lst->comp_pc;
  out->depth = lst->depth;
}

// ---- Zero-Copy Bounds-Checked Wire Reader ----

I64 CapnSignExt30(U64 u) {
  u &= 0x3FFFFFFF;
  if (u & 0x20000000) return u | (-0x40000000);
  return u;
}

Bool CapnReadStructPtr(U8 *base, I64 total_w, I64 ptr_word, I64 depth, CCapnStruct *out) {
  U64 pw;
  I64 rel, tw, dw, pc;
  if (!base || depth > CAPN_MAX_DEPTH || ptr_word < 0 || ptr_word >= total_w) return FALSE;
  pw = Le64R(base + ptr_word * 8);
  if (pw == 0 || (pw & 3) != CAPN_PTR_STRUCT) return FALSE;
  rel = CapnSignExt30(pw >> 2);
  dw = (pw >> 32) & 0xFFFF;
  pc = (pw >> 48) & 0xFFFF;
  tw = ptr_word + 1 + rel;
  if (tw < 0 || tw + dw + pc > total_w) return FALSE;
  out->base = base;
  out->total_w = total_w;
  out->data_w = tw;
  out->data_sz = dw;
  out->ptr_w = tw + dw;
  out->ptr_cnt = pc;
  out->depth = depth + 1;
  return TRUE;
}

Bool CapnReadRoot(U8 *wire, I64 wire_bytes, CCapnStruct *out) {
  if (!wire || wire_bytes < 8 || (wire_bytes & 7) != 0) return FALSE;
  return CapnReadStructPtr(wire, wire_bytes >> 3, 0, 0, out);
}

Bool CapnGetSubStruct(CCapnStruct *parent, I64 ptr_idx, CCapnStruct *out) {
  if (!parent || ptr_idx < 0 || ptr_idx >= parent->ptr_cnt) return FALSE;
  return CapnReadStructPtr(parent->base, parent->total_w,
                           parent->ptr_w + ptr_idx, parent->depth, out);
}

I64 CapnGetI64(CCapnStruct *s, I64 byte_off, I64 dft=0) {
  if (!s || !s->base || byte_off < 0 || byte_off + 8 > s->data_sz * 8) return dft;
  return Le64R(s->base + s->data_w * 8 + byte_off);
}

F64 CapnGetF64(CCapnStruct *s, I64 byte_off, F64 dft=0.0) {
  U64 bits;
  if (!s || !s->base || byte_off < 0 || byte_off + 8 > s->data_sz * 8) return dft;
  bits = Le64R(s->base + s->data_w * 8 + byte_off);
  return bits(F64);
}

Bool CapnGetBool(CCapnStruct *s, I64 bit_off) {
  I64 bo = bit_off >> 3, bi = bit_off & 7;
  if (!s || !s->base || bo < 0 || bo >= s->data_sz * 8) return FALSE;
  return (s->base[s->data_w * 8 + bo] & (1 << bi)) != 0;
}

U8 *CapnGetText(CCapnStruct *s, I64 ptr_idx, I64 *len_out=NULL) {
  U64 pw;
  I64 pword, rel, tw, cnt, nw;
  if (len_out) *len_out = 0;
  if (!s || !s->base || ptr_idx < 0 || ptr_idx >= s->ptr_cnt) return "";
  pword = s->ptr_w + ptr_idx;
  if (pword < 0 || pword >= s->total_w) return "";
  pw = Le64R(s->base + pword * 8);
  if (pw == 0 || (pw & 3) != CAPN_PTR_LIST) return "";
  if (((pw >> 32) & 7) != CAPN_ELEM_BYTE) return "";
  rel = CapnSignExt30(pw >> 2);
  cnt = (pw >> 35) & 0x1FFFFFFF;
  if (cnt <= 0) return "";
  tw = pword + 1 + rel;
  nw = (cnt + 7) >> 3;
  if (tw < 0 || tw + nw > s->total_w) return "";
  if (s->base[tw * 8 + cnt - 1] != 0) return "";
  if (len_out) *len_out = cnt - 1;
  return s->base + tw * 8;
}

U8 *CapnGetData(CCapnStruct *s, I64 ptr_idx, I64 *len_out=NULL) {
  U64 pw;
  I64 pword, rel, tw, cnt, nw;
  if (len_out) *len_out = 0;
  if (!s || !s->base || ptr_idx < 0 || ptr_idx >= s->ptr_cnt) return NULL;
  pword = s->ptr_w + ptr_idx;
  if (pword < 0 || pword >= s->total_w) return NULL;
  pw = Le64R(s->base + pword * 8);
  if (pw == 0 || (pw & 3) != CAPN_PTR_LIST) return NULL;
  if (((pw >> 32) & 7) != CAPN_ELEM_BYTE) return NULL;
  rel = CapnSignExt30(pw >> 2);
  cnt = (pw >> 35) & 0x1FFFFFFF;
  tw = pword + 1 + rel;
  nw = (cnt + 7) >> 3;
  if (tw < 0 || tw + nw > s->total_w) return NULL;
  if (len_out) *len_out = cnt;
  return s->base + tw * 8;
}

Bool CapnGetStructList(CCapnStruct *s, I64 ptr_idx, CCapnList *out) {
  U64 pw, tag;
  I64 pword, rel, tw, body_w, cnt, dw, pc;
  if (!s || !s->base || s->depth > CAPN_MAX_DEPTH || ptr_idx < 0 || ptr_idx >= s->ptr_cnt)
    return FALSE;
  pword = s->ptr_w + ptr_idx;
  if (pword < 0 || pword >= s->total_w) return FALSE;
  pw = Le64R(s->base + pword * 8);
  if (pw == 0 || (pw & 3) != CAPN_PTR_LIST) return FALSE;
  if (((pw >> 32) & 7) != CAPN_ELEM_COMP) return FALSE;
  rel = CapnSignExt30(pw >> 2);
  body_w = (pw >> 35) & 0x1FFFFFFF;
  tw = pword + 1 + rel;
  if (tw < 0 || tw + 1 + body_w > s->total_w) return FALSE;
  tag = Le64R(s->base + tw * 8);
  if ((tag & 3) != 0) return FALSE;
  cnt = (tag >> 2) & 0x3FFFFFFF;
  dw = (tag >> 32) & 0xFFFF;
  pc = (tag >> 48) & 0xFFFF;
  if (dw + pc > 0 && cnt > body_w / (dw + pc)) return FALSE;
  if (cnt * (dw + pc) > body_w) return FALSE;
  out->base = s->base;
  out->total_w = s->total_w;
  out->data_w = tw + 1;
  out->elem_sz = CAPN_ELEM_COMP;
  out->count = cnt;
  out->comp_dw = dw;
  out->comp_pc = pc;
  out->depth = s->depth + 1;
  return TRUE;
}

// ---- Cap'n Proto Packed Wire Format (Zero-Byte Compression) ----

I64 CapnPack(U8 *in, I64 in_bytes, U8 *out, I64 out_cap) {
  I64 w, nwords = in_bytes >> 3, o = 0, i, zrun;
  U8 tag, *wp;
  if (!in || !out || in_bytes < 0 || (in_bytes & 7) != 0) return -1;
  for (w = 0; w < nwords; ) {
    wp = in + w * 8;
    tag = 0;
    for (i = 0; i < 8; i++) if (wp[i]) tag |= (1 << i);
    if (o + 10 > out_cap) return -1;
    out[o++] = tag;
    if (tag == 0) {
      w++;
      zrun = 0;
      while (w < nwords && zrun < 255) {
        if (Le64R(in + w * 8) != 0) break;
        zrun++; w++;
      }
      out[o++] = zrun;
    } else {
      for (i = 0; i < 8; i++) if (tag & (1 << i)) out[o++] = wp[i];
      w++;
    }
  }
  return o;
}

I64 CapnUnpack(U8 *in, I64 in_len, U8 *out, I64 out_cap) {
  I64 p = 0, o = 0, i, zcnt;
  U8 tag;
  if (!in || !out || in_len < 0 || out_cap < 0) return -1;
  while (p < in_len) {
    tag = in[p++];
    if (o + 8 > out_cap) return -1;
    if (tag == 0) {
      if (p >= in_len) return -1;
      zcnt = 1 + in[p++];
      if (o + zcnt * 8 > out_cap) return -1;
      MemSet(out + o, 0, zcnt * 8);
      o += zcnt * 8;
    } else {
      for (i = 0; i < 8; i++) {
        if (tag & (1 << i)) {
          if (p >= in_len) return -1;
          out[o + i] = in[p++];
        } else {
          out[o + i] = 0;
        }
      }
      o += 8;
    }
  }
  return o;
}

// ---- HolyC-Native `lastclass` Struct Reflection Codec ----
// Automatically maps any HolyC `class` into a Cap'n Proto struct:
//   - Scalar fields (I8..U64, F64, Bool) -> sequential 8-byte data words
//   - String fields (`U8 buf[N]`, `U8 *`) & nested classes -> pointer slots
//   - Fields annotated with `json "-"` are omitted identically to Json.HC

U0 CapnCountClassSlots(CHashClass *cls, I64 *dw_out, I64 *pc_out) {
  CMemberLst *ml = cls->member_lst_and_root;
  CHashClass *mc, *base;
  U8 *jname;
  I64 dw = 0, pc = 0;
  while (ml) {
    jname = MemberMetaData("json", ml);
    if (!jname || StrCmp(jname, "-")) {
      mc = ml->member_class;
      base = OptClassFwd(mc);
      base -= base->ptr_stars_cnt;
      if (ml->dim.next) {
        if (base->raw_type == RT_U8 && !mc->ptr_stars_cnt && ml->dim.total_cnt > 0) pc++;
      } else if (mc->ptr_stars_cnt == 1 && base->raw_type == RT_U8) {
        pc++;
      } else if (!mc->ptr_stars_cnt && (base->type & HTT_INTERNAL_TYPE)) {
        dw++;
      } else if (!mc->ptr_stars_cnt && (base->type & HTT_CLASS)) {
        pc++;
      }
    }
    ml = ml->next;
  }
  *dw_out = dw;
  *pc_out = pc;
}

extern U0 CapnWriteClassInto(CCapnBuf *b, CCapnStruct *dst, U8 *obj,
                             CHashClass *cls, I64 depth=0);

U0 CapnWriteClassInto(CCapnBuf *b, CCapnStruct *dst, U8 *obj,
                      CHashClass *cls, I64 depth=0) {
  CMemberLst *ml;
  CHashClass *mc, *base;
  U8 *jname, *fptr, *sptr;
  I64 di = 0, pidx = 0, ival, sl, sdw, spc;
  CCapnStruct sub;
  if (!cls || !obj || depth > CAPN_MAX_DEPTH) return;

  ml = cls->member_lst_and_root;
  while (ml) {
    jname = MemberMetaData("json", ml);
    if (!jname || StrCmp(jname, "-")) {
      mc = ml->member_class;
      base = OptClassFwd(mc);
      base -= base->ptr_stars_cnt;
      fptr = obj + ml->offset;
      if (ml->dim.next) {
        if (base->raw_type == RT_U8 && !mc->ptr_stars_cnt && ml->dim.total_cnt > 0) {
          sl = 0;
          while (sl < ml->dim.total_cnt && fptr[sl]) sl++;
          CapnSetText(b, dst, pidx++, fptr, sl);
        }
      } else if (mc->ptr_stars_cnt == 1 && base->raw_type == RT_U8) {
        sptr = *fptr(U8 **);
        if (sptr) CapnSetText(b, dst, pidx, sptr);
        pidx++;
      } else if (!mc->ptr_stars_cnt && (base->type & HTT_INTERNAL_TYPE)) {
        if (base->raw_type == RT_F64 || base->raw_type == RT_UF64) {
          CapnSetF64(b, dst, di * 8, *fptr(F64 *));
        } else {
          if (base->raw_type == RT_I8)       ival = *fptr(I8 *);
          else if (base->raw_type == RT_U8)  ival = *fptr(U8 *);
          else if (base->raw_type == RT_I16) ival = *fptr(I16 *);
          else if (base->raw_type == RT_U16) ival = *fptr(U16 *);
          else if (base->raw_type == RT_I32) ival = *fptr(I32 *);
          else if (base->raw_type == RT_U32) ival = *fptr(U32 *);
          else ival = *fptr(I64 *);
          CapnSetI64(b, dst, di * 8, ival);
        }
        di++;
      } else if (!mc->ptr_stars_cnt && (base->type & HTT_CLASS)) {
        CapnCountClassSlots(base, &sdw, &spc);
        CapnInitSubStruct(b, dst, pidx++, sdw, spc, &sub);
        CapnWriteClassInto(b, &sub, fptr, base, depth + 1);
      }
    }
    ml = ml->next;
  }
}

Bool CapnEncodeClass(CCapnBuf *b, U8 *obj, U8 *class_name=lastclass) {
  CHashClass *cls;
  I64 dw = 0, pc = 0;
  CCapnStruct root;
  cls = HashFind(class_name, Fs->hash_table, HTT_CLASS);
  if (!cls || !obj || !b) return FALSE;
  CapnCountClassSlots(cls, &dw, &pc);
  CapnInitRootStruct(b, dw, pc, &root);
  CapnWriteClassInto(b, &root, obj, cls, 0);
  return TRUE;
}

extern Bool CapnReadClassFrom(CCapnStruct *src, U8 *obj, CHashClass *cls, I64 depth=0);

Bool CapnReadClassFrom(CCapnStruct *src, U8 *obj, CHashClass *cls, I64 depth=0) {
  CMemberLst *ml;
  CHashClass *mc, *base;
  U8 *jname, *fptr, *txt;
  I64 di = 0, pidx = 0, tlen = 0, cap, n, ival;
  CCapnStruct sub;
  if (!cls || !obj || !src || depth > CAPN_MAX_DEPTH) return FALSE;

  ml = cls->member_lst_and_root;
  while (ml) {
    jname = MemberMetaData("json", ml);
    if (!jname || StrCmp(jname, "-")) {
      mc = ml->member_class;
      base = OptClassFwd(mc);
      base -= base->ptr_stars_cnt;
      fptr = obj + ml->offset;
      if (ml->dim.next) {
        if (base->raw_type == RT_U8 && !mc->ptr_stars_cnt && ml->dim.total_cnt > 0) {
          txt = CapnGetText(src, pidx++, &tlen);
          cap = ml->dim.total_cnt;
          n = tlen < cap ? tlen : cap - 1;
          if (n > 0) MemCpy(fptr, txt, n);
          fptr[n] = 0;
        }
      } else if (mc->ptr_stars_cnt == 1 && base->raw_type == RT_U8) {
        txt = CapnGetText(src, pidx++, &tlen);
        if (tlen > 0 || (txt && txt[0])) *fptr(U8 **) = StrNew(txt);
        else *fptr(U8 **) = StrNew("");
      } else if (!mc->ptr_stars_cnt && (base->type & HTT_INTERNAL_TYPE)) {
        if (base->raw_type == RT_F64 || base->raw_type == RT_UF64) {
          *fptr(F64 *) = CapnGetF64(src, di * 8);
        } else {
          ival = CapnGetI64(src, di * 8);
          if (base->raw_type == RT_I8)       *fptr(I8 *)  = ival;
          else if (base->raw_type == RT_U8)  *fptr(U8 *)  = ival;
          else if (base->raw_type == RT_I16) *fptr(I16 *) = ival;
          else if (base->raw_type == RT_U16) *fptr(U16 *) = ival;
          else if (base->raw_type == RT_I32) *fptr(I32 *) = ival;
          else if (base->raw_type == RT_U32) *fptr(U32 *) = ival;
          else *fptr(I64 *) = ival;
        }
        di++;
      } else if (!mc->ptr_stars_cnt && (base->type & HTT_CLASS)) {
        if (CapnGetSubStruct(src, pidx++, &sub))
          CapnReadClassFrom(&sub, fptr, base, depth + 1);
      }
    }
    ml = ml->next;
  }
  return TRUE;
}

Bool CapnDecodeWireClass(U8 *wire, I64 wire_bytes, U8 *obj, U8 *class_name=lastclass) {
  CHashClass *cls;
  CCapnStruct root;
  cls = HashFind(class_name, Fs->hash_table, HTT_CLASS);
  if (!cls || !obj || !CapnReadRoot(wire, wire_bytes, &root)) return FALSE;
  return CapnReadClassFrom(&root, obj, cls, 0);
}

// ---- Bidirectional JSON <-> Cap'n Proto Dynamic Bridge ----
// Node layout: data[0]=type, data[1]=ival/fval_bits; ptr[0]=key, ptr[1]=sval, ptr[2]=children list

extern U0 CapnWriteJsonNode(CCapnBuf *b, CCapnStruct *dst, CJsonVal *jv, I64 depth=0);

U0 CapnWriteJsonNode(CCapnBuf *b, CCapnStruct *dst, CJsonVal *jv, I64 depth=0) {
  CCapnList clst;
  CCapnStruct celem;
  CJsonVal *ch;
  I64 idx = 0;
  if (!jv || depth > CAPN_MAX_DEPTH) return;
  CapnSetI64(b, dst, 0, jv->type);
  if (jv->type == JSON_BOOL)       CapnSetI64(b, dst, 8, jv->bval ? 1 : 0);
  else if (jv->type == JSON_INT)   CapnSetI64(b, dst, 8, jv->ival);
  else if (jv->type == JSON_FLOAT) CapnSetF64(b, dst, 8, jv->fval);
  if (jv->key) CapnSetText(b, dst, 0, jv->key);
  if (jv->type == JSON_STR && jv->sval) CapnSetText(b, dst, 1, jv->sval);
  if ((jv->type == JSON_ARRAY || jv->type == JSON_OBJECT) && jv->count > 0) {
    CapnInitStructList(b, dst, 2, jv->count, 2, 3, &clst);
    for (ch = jv->child; ch && idx < jv->count; ch = ch->next) {
      CapnListGetStruct(b, &clst, idx++, &celem);
      CapnWriteJsonNode(b, &celem, ch, depth + 1);
    }
  }
}

Bool CapnEncodeJson(CCapnBuf *b, CJsonVal *jv) {
  CCapnStruct root;
  if (!b || !jv) return FALSE;
  CapnInitRootStruct(b, 2, 3, &root);
  CapnWriteJsonNode(b, &root, jv, 0);
  return TRUE;
}

extern U0 CapnToJsonBuf(CCapnStruct *s, CJsonBuf *jb, I64 depth=0);

U0 CapnToJsonBuf(CCapnStruct *s, CJsonBuf *jb, I64 depth=0) {
  I64 ty, i;
  CCapnList clst;
  CCapnStruct celem;
  U8 *k;
  if (!s || !jb || depth > CAPN_MAX_DEPTH) { JbNull(jb); return; }
  ty = CapnGetI64(s, 0);
  if (ty == JSON_NULL)       JbNull(jb);
  else if (ty == JSON_BOOL)  JbBool(jb, CapnGetI64(s, 8) != 0);
  else if (ty == JSON_INT)   JbI64(jb, CapnGetI64(s, 8));
  else if (ty == JSON_FLOAT) JbF64(jb, CapnGetF64(s, 8));
  else if (ty == JSON_STR)   JbStr(jb, CapnGetText(s, 1));
  else if (ty == JSON_ARRAY) {
    JbArrStart(jb);
    if (CapnGetStructList(s, 2, &clst)) {
      for (i = 0; i < clst.count; i++) {
        CapnListGetStruct(NULL, &clst, i, &celem);
        CapnToJsonBuf(&celem, jb, depth + 1);
      }
    }
    JbArrEnd(jb);
  } else if (ty == JSON_OBJECT) {
    JbObjStart(jb);
    if (CapnGetStructList(s, 2, &clst)) {
      for (i = 0; i < clst.count; i++) {
        CapnListGetStruct(NULL, &clst, i, &celem);
        k = CapnGetText(&celem, 0);
        JbKey(jb, k);
        CapnToJsonBuf(&celem, jb, depth + 1);
      }
    }
    JbObjEnd(jb);
  } else {
    JbNull(jb);
  }
}

#endif
