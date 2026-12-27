/* Standalone WebAssembly -> s-expression disassembler.
   See c/wasm_disasm.h for the API.  The decoder is intentionally dependency
   free: the WASM port (and the native tests) can link it without the loader,
   backend or runtime.  Every read is bounded by the module and body lengths;
   malformed input returns NULL instead of trusting a declared size. */
#include "wasm_disasm.h"

#include <ctype.h>
#include <inttypes.h>
#include <limits.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
  const uint8_t *p;
  size_t len, pos;
} Rd;

typedef struct {
  const uint8_t *module, *name;
  uint32_t module_len, name_len;
} WName;

typedef struct {
  const uint8_t *name;
  uint32_t name_len, index;
  uint8_t kind; /* 0 func, 1 table, 2 mem, 3 global, 4 tag */
} WExport;

typedef struct { uint32_t n_params, n_results; } WType;

typedef struct {
  const uint8_t *module;
  size_t len;
  uint32_t n_types, n_import_funcs, n_import_globals, n_import_tags;
  uint32_t n_defined_funcs, n_tags, n_func_names, n_exports;
  WType *types;
  const uint8_t *type_sec, *import_sec, *func_sec, *code_sec;
  const uint8_t *export_sec, *tag_sec, *name_sec;
  size_t type_sec_len, import_sec_len, func_sec_len, code_sec_len;
  size_t export_sec_len, tag_sec_len, name_sec_len;
  WName *import_func_names, *import_global_names, *func_names;
  uint32_t *import_func_types, *defined_func_types, *tag_types;
  WExport *exports;
} Module;

/* ------------------------------------------------------------------ */
/* Bounded readers                                                     */
/* ------------------------------------------------------------------ */

static int rd_byte(Rd *r, uint8_t *out) {
  if (r->pos >= r->len)
    return 0;
  *out = r->p[r->pos++];
  return 1;
}

static int rd_bytes(Rd *r, const uint8_t **out, size_t n) {
  if (n > r->len - r->pos)
    return 0;
  *out = r->p + r->pos;
  r->pos += n;
  return 1;
}

/* Unsigned LEB128 of `bits` value bits (32 or 64). */
static int rd_uleb(Rd *r, unsigned bits, uint64_t *out) {
  unsigned max = (bits + 6) / 7;
  uint64_t v = 0;
  uint8_t top_mask = (uint8_t)(0x7fu & ~((1u << (bits - 7 * (max - 1))) - 1u));
  for (unsigned i = 0; i < max; i++) {
    uint8_t b;
    if (!rd_byte(r, &b) || (i == max - 1 && (b & top_mask)))
      return 0;
    v |= (uint64_t)(b & 0x7f) << (7 * i);
    if (!(b & 0x80)) {
      *out = v;
      return 1;
    }
  }
  return 0;
}

static int rd_u32(Rd *r, uint32_t *out) {
  uint64_t v;
  if (!rd_uleb(r, 32, &v))
    return 0;
  *out = (uint32_t)v;
  return 1;
}

static int rd_u64(Rd *r, uint64_t *out) { return rd_uleb(r, 64, out); }

/* Signed LEB of `bits` value bits (32, 33 or 64). */
static int rd_sleb(Rd *r, unsigned bits, int64_t *out) {
  unsigned max = (bits + 6) / 7, shift = 0;
  uint64_t v = 0;
  for (unsigned i = 0; i < max; i++) {
    uint8_t b;
    if (!rd_byte(r, &b))
      return 0;
    if (i == max - 1) {
      unsigned sign = 1u << (bits - shift - 1);
      unsigned ext = 0x7fu & ~(sign - 1);
      if ((b & ext) != ((b & sign) ? ext : 0))
        return 0;
    }
    v |= (uint64_t)(b & 0x7f) << shift;
    shift += 7;
    if (!(b & 0x80)) {
      if (shift < 64 && (b & 0x40))
        v |= ~(uint64_t)0 << shift;
      *out = (int64_t)v;
      return 1;
    }
  }
  return 0;
}

static int rd_le(Rd *r, unsigned nbytes, uint64_t *out) {
  const uint8_t *p;
  if (!rd_bytes(r, &p, nbytes))
    return 0;
  uint64_t v = 0;
  for (unsigned i = 0; i < nbytes; i++)
    v |= (uint64_t)p[i] << (8 * i);
  *out = v;
  return 1;
}

static int rd_name(Rd *r, const uint8_t **p, uint32_t *n) {
  uint32_t len;
  if (!rd_u32(r, &len) || len > r->len - r->pos)
    return 0;
  *p = r->p + r->pos;
  *n = len;
  r->pos += len;
  return 1;
}

static int skip_name(Rd *r) {
  const uint8_t *p;
  uint32_t n;
  return rd_name(r, &p, &n);
}

/* limits: flags byte, min, optional max.  Bit 0x04 is the 64-bit form. */
static int rd_limits(Rd *r) {
  uint8_t flags;
  if (!rd_byte(r, &flags) || (flags & ~0x07))
    return 0;
  uint64_t v;
  unsigned bits = (flags & 0x04) ? 64 : 32;
  return rd_uleb(r, bits, &v) && (!(flags & 0x01) || rd_uleb(r, bits, &v));
}

/* ------------------------------------------------------------------ */
/* Value types / heap types                                            */
/* ------------------------------------------------------------------ */

static const char *heaptype_name(int64_t v) {
  static const char *const names[] = {
      "func", "extern", "any", "eq", "i31", "struct", "array", "exn",
  };
  static const char *const nulls[] = {"none", "noextern", "nofunc", "noexn"};
  if (v <= -16 && v >= -23)
    return names[-16 - v];
  if (v <= -12 && v >= -15)
    return nulls[v + 15];
  return NULL;
}

static const char *valtype_simple(uint8_t b) {
  static const char *const map[0x17] = {
      [0x7f - 0x69] = "i32",          [0x7e - 0x69] = "i64",
      [0x7d - 0x69] = "f32",          [0x7c - 0x69] = "f64",
      [0x7b - 0x69] = "v128",         [0x74 - 0x69] = "nullexnref",
      [0x73 - 0x69] = "nullfuncref",  [0x72 - 0x69] = "nullexternref",
      [0x71 - 0x69] = "nullref",      [0x70 - 0x69] = "funcref",
      [0x6f - 0x69] = "externref",    [0x6e - 0x69] = "anyref",
      [0x6d - 0x69] = "eqref",        [0x6c - 0x69] = "i31ref",
      [0x6b - 0x69] = "structref",    [0x6a - 0x69] = "arrayref",
      [0x69 - 0x69] = "exnref",
  };
  return (b >= 0x69 && b <= 0x7f) ? map[b - 0x69] : NULL;
}

static int read_heaptype(Rd *r, char *out, size_t n) {
  int64_t v;
  if (!rd_sleb(r, 33, &v))
    return 0;
  const char *s = heaptype_name(v);
  if (s)
    snprintf(out, n, "%s", s);
  else if (v >= 0)
    snprintf(out, n, "%" PRId64, v);
  else
    snprintf(out, n, "heaptype %lld", (long long)v);
  return 1;
}

static int read_valtype(Rd *r, char *out, size_t n) {
  uint8_t b;
  if (!rd_byte(r, &b))
    return 0;
  const char *s = valtype_simple(b);
  if (s) {
    snprintf(out, n, "%s", s);
    return 1;
  }
  if (b == 0x63 || b == 0x64) {
    char ht[64];
    if (!read_heaptype(r, ht, sizeof ht))
      return 0;
    snprintf(out, n, b == 0x63 ? "(ref null %s)" : "(ref %s)", ht);
    return 1;
  }
  return 0;
}

static int skip_table_type(Rd *r) {
  char type[64];
  return read_valtype(r, type, sizeof type) && rd_limits(r);
}

/* ------------------------------------------------------------------ */
/* Growable output buffer                                              */
/* ------------------------------------------------------------------ */

typedef struct {
  char *s;
  size_t n, cap;
  int oom;
} Buf;

static void buf_reset(Buf *b) {
  b->n = 0;
  if (b->s)
    b->s[0] = 0;
}

static int buf_reserve(Buf *b, size_t extra) {
  if (b->oom)
    return 0;
  if (extra > SIZE_MAX - b->n - 1)
    goto oom;
  size_t need = b->n + extra + 1;
  if (need <= b->cap)
    return 1;
  size_t cap = b->cap ? b->cap : 256;
  while (cap < need) {
    if (cap > SIZE_MAX / 2) {
      cap = need;
      break;
    }
    cap *= 2;
  }
  char *p = realloc(b->s, cap);
  if (!p)
    goto oom;
  b->s = p;
  b->cap = cap;
  return 1;
oom:
  b->oom = 1;
  return 0;
}

static void bputc(Buf *b, char c) {
  if (buf_reserve(b, 1)) {
    b->s[b->n++] = c;
    b->s[b->n] = 0;
  }
}

static void bputs(Buf *b, const char *s) {
  size_t n = strlen(s);
  if (buf_reserve(b, n)) {
    memcpy(b->s + b->n, s, n);
    b->n += n;
    b->s[b->n] = 0;
  }
}

static void bprintf(Buf *b, const char *fmt, ...) {
  va_list ap;
  if (b->oom)
    return;
  va_start(ap, fmt);
  int need = vsnprintf(NULL, 0, fmt, ap);
  va_end(ap);
  if (need < 0) {
    b->oom = 1;
    return;
  }
  if (!buf_reserve(b, (size_t)need))
    return;
  va_start(ap, fmt);
  vsnprintf(b->s + b->n, b->cap - b->n, fmt, ap);
  va_end(ap);
  b->n += (size_t)need;
}

static void emit_indent(Buf *b, unsigned level) {
  /* Cap visual indent so deep Wasm CFG blocks stay readable in an 80-col
     TempleOS window instead of marching off the right edge. */
  if (level > 6)
    level = 6;
  while (level--)
    bputs(b, "  ");
}

/* Names are module data and may contain anything: keep the s-expressions
   balanced and one line per instruction by replacing odd bytes. */
static void put_sanitized(Buf *b, const uint8_t *p, uint32_t n) {
  for (uint32_t i = 0; i < n && i < 128; i++) {
    unsigned char c = p[i];
    if (isalnum(c) || c == '_' || c == '.' || c == ':' || c == '/' ||
        c == '-' || c == '@')
      bputc(b, (char)c);
    else
      bputc(b, '_');
  }
}

static int format_sym_name(Buf *b, const Module *m, uint32_t idx,
                           int is_global) {
  const WName *imps = is_global ? m->import_global_names : m->import_func_names;
  uint32_t n_imp = is_global ? m->n_import_globals : m->n_import_funcs;
  if (idx < n_imp && imps && imps[idx].name_len) {
    put_sanitized(b, imps[idx].module, imps[idx].module_len);
    bputc(b, '.');
    put_sanitized(b, imps[idx].name, imps[idx].name_len);
    return 1;
  }
  if (!is_global && idx < m->n_func_names && m->func_names &&
      m->func_names[idx].name_len) {
    put_sanitized(b, m->func_names[idx].name, m->func_names[idx].name_len);
    return 1;
  }
  uint8_t want_kind = is_global ? 3 : 0;
  for (uint32_t i = 0; i < m->n_exports; i++) {
    if (m->exports[i].kind == want_kind && m->exports[i].index == idx &&
        m->exports[i].name_len) {
      put_sanitized(b, m->exports[i].name, m->exports[i].name_len);
      return 1;
    }
  }
  return 0;
}

static void comment_func(Buf *b, const Module *m, uint32_t idx) {
  size_t saved = b->n;
  bputs(b, " ;; ");
  if (!format_sym_name(b, m, idx, 0)) {
    b->n = saved;
    if (b->s)
      b->s[saved] = 0;
  }
}

/* ------------------------------------------------------------------ */
/* Module parsing                                                      */
/* ------------------------------------------------------------------ */

static int parse_type_section(Module *m) {
  Rd r = {m->type_sec, m->type_sec_len, 0};
  uint32_t n;
  if (!rd_u32(&r, &n) || n > (1u << 20))
    return 0;
  if (!n)
    return 1;
  if (!(m->types = calloc(n, sizeof(WType))))
    return 0;
  for (uint32_t i = 0; i < n; i++) {
    uint8_t form;
    uint32_t np, nr;
    char vt[64];
    if (!rd_byte(&r, &form))
      return 1;
    if (form != 0x60) {
      /* Non-functype GC/rec entry: stop collecting types gracefully. */
      m->n_types = i;
      return 1;
    }
    if (!rd_u32(&r, &np) || np > (1u << 16))
      return 0;
    for (uint32_t j = 0; j < np; j++)
      if (!read_valtype(&r, vt, sizeof vt))
        return 0;
    if (!rd_u32(&r, &nr) || nr > (1u << 16))
      return 0;
    for (uint32_t j = 0; j < nr; j++)
      if (!read_valtype(&r, vt, sizeof vt))
        return 0;
    m->types[i] = (WType){np, nr};
  }
  m->n_types = n;
  return 1;
}

static int parse_import_pass(Module *m, int store, uint32_t *nf, uint32_t *ng,
                             uint32_t *nt) {
  Rd r = {m->import_sec, m->import_sec_len, 0};
  uint32_t n, fi = 0, gi = 0, ti = 0;
  if (!rd_u32(&r, &n) || n > (1u << 24))
    return 0;
  for (uint32_t i = 0; i < n; i++) {
    const uint8_t *mn, *fn;
    uint32_t mnl, fnl, t;
    uint8_t kind, attr, vt, mut;
    if (!rd_name(&r, &mn, &mnl) || !rd_name(&r, &fn, &fnl) ||
        !rd_byte(&r, &kind))
      return 0;
    switch (kind) {
    case 0:
      if (!rd_u32(&r, &t) || (store && fi >= *nf))
        return 0;
      if (store) {
        m->import_func_names[fi] = (WName){mn, fn, mnl, fnl};
        m->import_func_types[fi] = t;
      }
      fi++;
      break;
    case 1:
      if (!skip_table_type(&r))
        return 0;
      break;
    case 2:
      if (!rd_limits(&r))
        return 0;
      break;
    case 3:
      if (!rd_byte(&r, &vt))
        return 0;
      if (vt == 0x63 || vt == 0x64) {
        int64_t ht;
        if (!rd_sleb(&r, 33, &ht))
          return 0;
      }
      if (!rd_byte(&r, &mut) || (store && gi >= *ng))
        return 0;
      if (store)
        m->import_global_names[gi] = (WName){mn, fn, mnl, fnl};
      gi++;
      break;
    case 4:
      if (!rd_byte(&r, &attr) || !rd_u32(&r, &t) || (store && ti >= *nt))
        return 0;
      if (store)
        m->tag_types[ti] = t;
      ti++;
      break;
    default:
      return 0;
    }
  }
  if (!store) {
    *nf = fi;
    *ng = gi;
    *nt = ti;
  }
  return r.pos == r.len;
}

static int parse_import_section(Module *m) {
  uint32_t nf = 0, ng = 0, nt = 0;
  if (!parse_import_pass(m, 0, &nf, &ng, &nt))
    return 0;
  m->n_import_funcs = nf;
  m->n_import_globals = ng;
  m->n_import_tags = m->n_tags = nt;
  if (nf && (!(m->import_func_names = calloc(nf, sizeof(WName))) ||
             !(m->import_func_types = calloc(nf, sizeof(uint32_t)))))
    return 0;
  if (ng && !(m->import_global_names = calloc(ng, sizeof(WName))))
    return 0;
  if (nt && !(m->tag_types = calloc(nt, sizeof(uint32_t))))
    return 0;
  return parse_import_pass(m, 1, &nf, &ng, &nt);
}

static int parse_tag_section(Module *m) {
  Rd r = {m->tag_sec, m->tag_sec_len, 0};
  uint32_t n;
  if (!rd_u32(&r, &n) || n > (1u << 20))
    return 0;
  if (!n)
    return r.pos == r.len;
  uint32_t *nt = realloc(m->tag_types,
                         (size_t)(m->n_import_tags + n) * sizeof(uint32_t));
  if (!nt)
    return 0;
  m->tag_types = nt;
  for (uint32_t i = 0; i < n; i++) {
    uint8_t attr;
    uint32_t t;
    if (!rd_byte(&r, &attr) || !rd_u32(&r, &t))
      return 0;
    m->tag_types[m->n_import_tags + i] = t;
  }
  m->n_tags = m->n_import_tags + n;
  return r.pos == r.len;
}

static int parse_export_section(Module *m) {
  Rd r = {m->export_sec, m->export_sec_len, 0};
  uint32_t n;
  if (!rd_u32(&r, &n) || n > (1u << 24))
    return 0;
  if (n && !(m->exports = calloc(n, sizeof(WExport))))
    return 0;
  for (uint32_t i = 0; i < n; i++) {
    const uint8_t *nm;
    uint32_t nl, idx;
    uint8_t kind;
    if (!rd_name(&r, &nm, &nl) || !rd_byte(&r, &kind) || !rd_u32(&r, &idx))
      return 0;
    m->exports[i] = (WExport){nm, nl, idx, kind};
  }
  m->n_exports = n;
  return r.pos == r.len;
}

static void parse_name_section(Module *m) {
  uint32_t total = m->n_import_funcs + m->n_defined_funcs;
  if (!m->name_sec || !total || total > (1u << 22))
    return;
  Rd r = {m->name_sec, m->name_sec_len, 0};
  if (!skip_name(&r)) /* skip custom section name ("name") */
    return;
  while (r.pos < r.len) {
    uint8_t sub_id;
    uint32_t sub_sz;
    if (!rd_byte(&r, &sub_id) || !rd_u32(&r, &sub_sz) || sub_sz > r.len - r.pos)
      return;
    size_t sub_end = r.pos + sub_sz;
    if (sub_id == 1) { /* function name subsection */
      uint32_t count;
      if (!rd_u32(&r, &count) || !(m->func_names = calloc(total, sizeof(WName))))
        return;
      m->n_func_names = total;
      for (uint32_t i = 0; i < count && r.pos < sub_end; i++) {
        uint32_t idx, nl;
        const uint8_t *nm;
        if (!rd_u32(&r, &idx) || !rd_name(&r, &nm, &nl))
          break;
        if (idx < total) {
          m->func_names[idx].name = nm;
          m->func_names[idx].name_len = nl;
        }
      }
      return;
    }
    r.pos = sub_end;
  }
}

static void free_module(Module *m) {
  free(m->types);
  free(m->import_func_names);
  free(m->import_func_types);
  free(m->import_global_names);
  free(m->defined_func_types);
  free(m->tag_types);
  free(m->func_names);
  free(m->exports);
  memset(m, 0, sizeof(*m));
}

static int parse_module(const uint8_t *module, size_t len, Module *m) {
  uint8_t seen[14] = {0};
  memset(m, 0, sizeof(*m));
  m->module = module;
  m->len = len;
  if (!module || len < 8 || memcmp(module, "\0asm\x01\0\0\0", 8) != 0)
    return 0;
  for (size_t pos = 8; pos < len;) {
    uint8_t id = module[pos++];
    Rd hdr = {module, len, pos};
    uint32_t sz;
    if (id > 13 || !rd_u32(&hdr, &sz) || sz > len - hdr.pos)
      goto fail;
    const uint8_t *sec = module + hdr.pos;
    if (id != 0) {
      if (seen[id])
        goto fail;
      seen[id] = 1;
    }
    switch (id) {
    case 0: {
      /* Capture the "name" custom section for function symbol annotations. */
      Rd nr = {sec, sz, 0};
      const uint8_t *cn;
      uint32_t cnl;
      if (rd_name(&nr, &cn, &cnl) && cnl == 4 && memcmp(cn, "name", 4) == 0) {
        m->name_sec = sec;
        m->name_sec_len = sz;
      }
      break;
    }
    case 1: m->type_sec = sec; m->type_sec_len = sz; break;
    case 2: m->import_sec = sec; m->import_sec_len = sz; break;
    case 3: m->func_sec = sec; m->func_sec_len = sz; break;
    case 7: m->export_sec = sec; m->export_sec_len = sz; break;
    case 10: m->code_sec = sec; m->code_sec_len = sz; break;
    case 13: m->tag_sec = sec; m->tag_sec_len = sz; break;
    default: break;
    }
    pos = hdr.pos + sz;
  }
  if ((m->type_sec && !parse_type_section(m)) ||
      (m->import_sec && !parse_import_section(m)) ||
      (m->tag_sec && !parse_tag_section(m)))
    goto fail;
  if (m->func_sec) {
    Rd r = {m->func_sec, m->func_sec_len, 0};
    uint32_t n;
    if (!rd_u32(&r, &n) || n > (1u << 24))
      goto fail;
    if (n && !(m->defined_func_types = calloc(n, sizeof(uint32_t))))
      goto fail;
    for (uint32_t i = 0; i < n; i++)
      if (!rd_u32(&r, &m->defined_func_types[i]))
        goto fail;
    if (r.pos != r.len)
      goto fail;
    m->n_defined_funcs = n;
  }
  if (m->code_sec) {
    Rd r = {m->code_sec, m->code_sec_len, 0};
    uint32_t n;
    if (!rd_u32(&r, &n) || n != m->n_defined_funcs)
      goto fail;
    for (uint32_t i = 0; i < n; i++) {
      uint32_t sz;
      if (!rd_u32(&r, &sz) || sz > r.len - r.pos)
        goto fail;
      r.pos += sz;
    }
    if (r.pos != r.len)
      goto fail;
  } else if (m->n_defined_funcs) {
    goto fail;
  }
  if (m->export_sec && !parse_export_section(m))
    goto fail;
  if (m->name_sec)
    parse_name_section(m);
  return 1;
fail:
  free_module(m);
  return 0;
}

/* ------------------------------------------------------------------ */
/* Opcode tables                                                       */
/* ------------------------------------------------------------------ */

#define ICMP_OPS(t) \
  t ".eq", t ".ne", t ".lt_s", t ".lt_u", t ".gt_s", t ".gt_u", \
  t ".le_s", t ".le_u", t ".ge_s", t ".ge_u"
#define FCMP_OPS(t) \
  t ".eq", t ".ne", t ".lt", t ".gt", t ".le", t ".ge"
#define I_UNOP_OPS(t) t ".clz", t ".ctz", t ".popcnt"
#define I_BINOP_OPS(t) \
  t ".add", t ".sub", t ".mul", t ".div_s", t ".div_u", t ".rem_s", \
  t ".rem_u", t ".and", t ".or", t ".xor", t ".shl", t ".shr_s", t ".shr_u", \
  t ".rotl", t ".rotr"
#define F_UNOP_OPS(t) \
  t ".abs", t ".neg", t ".ceil", t ".floor", t ".trunc", t ".nearest", t ".sqrt"
#define F_BINOP_OPS(t) \
  t ".add", t ".sub", t ".mul", t ".div", t ".min", t ".max", t ".copysign"

/* Every entry is one standard opcode; entries not listed are unknown. */
static const char *const OPS[256] = {
    [0x00] = "unreachable", "nop", "block", "loop", "if", "else", "try",
    "catch", "throw", "rethrow", "throw_ref", "end", "br", "br_if", "br_table",
    "return", "call", "call_indirect", "return_call", "return_call_indirect",
    "call_ref", "return_call_ref",
    [0x18] = "delegate", "catch_all", "drop", "select", "select",
    [0x1f] = "try_table", "local.get", "local.set", "local.tee", "global.get",
    "global.set", "table.get", "table.set",
    [0x28] = "i32.load", "i64.load", "f32.load", "f64.load",
    "i32.load8_s", "i32.load8_u", "i32.load16_s", "i32.load16_u",
    "i64.load8_s", "i64.load8_u", "i64.load16_s", "i64.load16_u",
    "i64.load32_s", "i64.load32_u",
    "i32.store", "i64.store", "f32.store", "f64.store",
    "i32.store8", "i32.store16", "i64.store8", "i64.store16", "i64.store32",
    "memory.size", "memory.grow",
    "i32.const", "i64.const", "f32.const", "f64.const",
    [0x45] = "i32.eqz", ICMP_OPS("i32"),
    [0x50] = "i64.eqz", ICMP_OPS("i64"),
    [0x5b] = FCMP_OPS("f32"), [0x61] = FCMP_OPS("f64"),
    [0x67] = I_UNOP_OPS("i32"), I_BINOP_OPS("i32"),
    [0x79] = I_UNOP_OPS("i64"), I_BINOP_OPS("i64"),
    [0x8b] = F_UNOP_OPS("f32"), F_BINOP_OPS("f32"),
    [0x99] = F_UNOP_OPS("f64"), F_BINOP_OPS("f64"),
    [0xa7] = "i32.wrap_i64", "i32.trunc_f32_s", "i32.trunc_f32_u",
    "i32.trunc_f64_s", "i32.trunc_f64_u", "i64.extend_i32_s",
    "i64.extend_i32_u", "i64.trunc_f32_s", "i64.trunc_f32_u",
    "i64.trunc_f64_s", "i64.trunc_f64_u", "f32.convert_i32_s",
    "f32.convert_i32_u", "f32.convert_i64_s", "f32.convert_i64_u",
    "f32.demote_f64", "f64.convert_i32_s", "f64.convert_i32_u",
    "f64.convert_i64_s", "f64.convert_i64_u", "f64.promote_f32",
    "i32.reinterpret_f32", "i64.reinterpret_f64", "f32.reinterpret_i32",
    "f64.reinterpret_i64", "i32.extend8_s", "i32.extend16_s", "i64.extend8_s",
    "i64.extend16_s", "i64.extend32_s",
    [0xd0] = "ref.null", "ref.is_null", "ref.func", "ref.eq", "ref.as_non_null",
    "br_on_null", "br_on_non_null",
};

static const char *const FC_OPS[18] = {
    "i32.trunc_sat_f32_s", "i32.trunc_sat_f32_u", "i32.trunc_sat_f64_s",
    "i32.trunc_sat_f64_u", "i64.trunc_sat_f32_s", "i64.trunc_sat_f32_u",
    "i64.trunc_sat_f64_s", "i64.trunc_sat_f64_u", "memory.init", "data.drop",
    "memory.copy", "memory.fill", "table.init", "elem.drop", "table.copy",
    "table.grow", "table.size", "table.fill",
};

#define SIMD_LANE_MEM(op) \
  "v128." op "8_lane", "v128." op "16_lane", "v128." op "32_lane", \
  "v128." op "64_lane"
#define SIMD_SHIFT(t) t ".shl", t ".shr_s", t ".shr_u"
#define SIMD_SAT(t) \
  t ".add", t ".add_sat_s", t ".add_sat_u", t ".sub", t ".sub_sat_s", \
  t ".sub_sat_u"
#define SIMD_MINMAX(t) t ".min_s", t ".min_u", t ".max_s", t ".max_u"
#define SIMD_EXT(t, s) \
  t ".extend_low_" s "_s", t ".extend_high_" s "_s", \
  t ".extend_low_" s "_u", t ".extend_high_" s "_u"
#define SIMD_EXTMUL(t, s) \
  t ".extmul_low_" s "_s", t ".extmul_high_" s "_s", \
  t ".extmul_low_" s "_u", t ".extmul_high_" s "_u"
#define SIMD_FP_BIN(t) \
  t ".add", t ".sub", t ".mul", t ".div", t ".min", t ".max", \
  t ".pmin", t ".pmax"

static const char *const SIMD_OPS[0x114] = {
    [0x00] = "v128.load",
    "v128.load8x8_s", "v128.load8x8_u", "v128.load16x4_s", "v128.load16x4_u",
    "v128.load32x2_s", "v128.load32x2_u", "v128.load8_splat",
    "v128.load16_splat", "v128.load32_splat", "v128.load64_splat",
    "v128.store", "v128.const", "i8x16.shuffle", "i8x16.swizzle",
    "i8x16.splat", "i16x8.splat", "i32x4.splat", "i64x2.splat",
    "f32x4.splat", "f64x2.splat",
    "i8x16.extract_lane_s", "i8x16.extract_lane_u", "i8x16.replace_lane",
    "i16x8.extract_lane_s", "i16x8.extract_lane_u", "i16x8.replace_lane",
    "i32x4.extract_lane", "i32x4.replace_lane",
    "i64x2.extract_lane", "i64x2.replace_lane",
    "f32x4.extract_lane", "f32x4.replace_lane",
    "f64x2.extract_lane", "f64x2.replace_lane",
    [0x23] = ICMP_OPS("i8x16"),
    [0x2d] = ICMP_OPS("i16x8"),
    [0x37] = ICMP_OPS("i32x4"),
    [0x41] = FCMP_OPS("f32x4"),
    [0x47] = FCMP_OPS("f64x2"),
    [0x4d] = "v128.not", "v128.and", "v128.andnot", "v128.or", "v128.xor",
    "v128.bitselect", "v128.any_true",
    SIMD_LANE_MEM("load"), SIMD_LANE_MEM("store"),
    "v128.load32_zero", "v128.load64_zero",
    "f32x4.demote_f64x2_zero", "f64x2.promote_low_f32x4",
    "i8x16.abs", "i8x16.neg", "i8x16.popcnt", "i8x16.all_true", "i8x16.bitmask",
    "i8x16.narrow_i16x8_s", "i8x16.narrow_i16x8_u",
    "f32x4.ceil", "f32x4.floor", "f32x4.trunc", "f32x4.nearest",
    SIMD_SHIFT("i8x16"), SIMD_SAT("i8x16"),
    "f64x2.ceil", "f64x2.floor", SIMD_MINMAX("i8x16"), "f64x2.trunc",
    "i8x16.avgr_u",
    "i16x8.extadd_pairwise_i8x16_s", "i16x8.extadd_pairwise_i8x16_u",
    "i32x4.extadd_pairwise_i16x8_s", "i32x4.extadd_pairwise_i16x8_u",
    "i16x8.abs", "i16x8.neg", "i16x8.q15mulr_sat_s", "i16x8.all_true",
    "i16x8.bitmask", "i16x8.narrow_i32x4_s", "i16x8.narrow_i32x4_u",
    SIMD_EXT("i16x8", "i8x16"), SIMD_SHIFT("i16x8"), SIMD_SAT("i16x8"),
    "f64x2.nearest", "i16x8.mul", SIMD_MINMAX("i16x8"),
    [0x9b] = "i16x8.avgr_u", SIMD_EXTMUL("i16x8", "i8x16"),
    [0xa0] = "i32x4.abs", "i32x4.neg",
    [0xa3] = "i32x4.all_true", "i32x4.bitmask",
    [0xa7] = SIMD_EXT("i32x4", "i16x8"), SIMD_SHIFT("i32x4"), "i32x4.add",
    [0xb1] = "i32x4.sub", [0xb5] = "i32x4.mul", SIMD_MINMAX("i32x4"),
    "i32x4.dot_i16x8_s", [0xbc] = SIMD_EXTMUL("i32x4", "i16x8"),
    [0xc0] = "i64x2.abs", "i64x2.neg",
    [0xc3] = "i64x2.all_true", "i64x2.bitmask",
    [0xc7] = SIMD_EXT("i64x2", "i32x4"), SIMD_SHIFT("i64x2"), "i64x2.add",
    [0xd1] = "i64x2.sub", [0xd5] = "i64x2.mul",
    "i64x2.eq", "i64x2.ne", "i64x2.lt_s", "i64x2.gt_s", "i64x2.le_s",
    "i64x2.ge_s", SIMD_EXTMUL("i64x2", "i32x4"),
    [0xe0] = "f32x4.abs", "f32x4.neg", [0xe3] = "f32x4.sqrt",
    SIMD_FP_BIN("f32x4"),
    [0xec] = "f64x2.abs", "f64x2.neg", [0xef] = "f64x2.sqrt",
    SIMD_FP_BIN("f64x2"),
    "i32x4.trunc_sat_f32x4_s", "i32x4.trunc_sat_f32x4_u",
    "f32x4.convert_i32x4_s", "f32x4.convert_i32x4_u",
    "i32x4.trunc_sat_f64x2_s_zero", "i32x4.trunc_sat_f64x2_u_zero",
    "f64x2.convert_low_i32x4_s", "f64x2.convert_low_i32x4_u",
    "i8x16.relaxed_swizzle",
    "i32x4.relaxed_trunc_f32x4_s", "i32x4.relaxed_trunc_f32x4_u",
    "i32x4.relaxed_trunc_f64x2_s_zero", "i32x4.relaxed_trunc_f64x2_u_zero",
    "f32x4.relaxed_madd", "f32x4.relaxed_nmadd",
    "f64x2.relaxed_madd", "f64x2.relaxed_nmadd",
    "i8x16.relaxed_laneselect", "i16x8.relaxed_laneselect",
    "i32x4.relaxed_laneselect", "i64x2.relaxed_laneselect",
    "f32x4.relaxed_min", "f32x4.relaxed_max",
    "f64x2.relaxed_min", "f64x2.relaxed_max",
    "i16x8.relaxed_q15mulr_s", "i16x8.relaxed_dot_i8x16_i7x16_s",
    "i32x4.relaxed_dot_i8x16_i7x16_add_s",
};

#undef SIMD_FP_BIN
#undef SIMD_EXTMUL
#undef SIMD_EXT
#undef SIMD_MINMAX
#undef SIMD_SAT
#undef SIMD_SHIFT
#undef SIMD_LANE_MEM
#undef F_BINOP_OPS
#undef F_UNOP_OPS
#undef I_BINOP_OPS
#undef I_UNOP_OPS
#undef FCMP_OPS
#undef ICMP_OPS

#define ATOMIC_WIDTHS(op, suffix) \
  "i32.atomic." op, "i64.atomic." op, "i32.atomic." op "8" suffix, \
      "i32.atomic." op "16" suffix, "i64.atomic." op "8" suffix, \
      "i64.atomic." op "16" suffix, "i64.atomic." op "32" suffix
#define ATOMIC_RMW(op) \
  "i32.atomic.rmw." op, "i64.atomic.rmw." op, "i32.atomic.rmw8." op "_u", \
      "i32.atomic.rmw16." op "_u", "i64.atomic.rmw8." op "_u", \
      "i64.atomic.rmw16." op "_u", "i64.atomic.rmw32." op "_u"
static const char *const ATOMIC_OPS[] = {
    [0x00] = "memory.atomic.notify", "memory.atomic.wait32",
    "memory.atomic.wait64", "atomic.fence",
    [0x10] = ATOMIC_WIDTHS("load", "_u"),
    [0x17] = ATOMIC_WIDTHS("store", ""),
    [0x1e] = ATOMIC_RMW("add"),  [0x25] = ATOMIC_RMW("sub"),
    [0x2c] = ATOMIC_RMW("and"),  [0x33] = ATOMIC_RMW("or"),
    [0x3a] = ATOMIC_RMW("xor"),  [0x41] = ATOMIC_RMW("xchg"),
    [0x48] = ATOMIC_RMW("cmpxchg"),
};
#undef ATOMIC_RMW
#undef ATOMIC_WIDTHS

/* ------------------------------------------------------------------ */
/* Instruction decoding helpers                                        */
/* ------------------------------------------------------------------ */

static void lookup_type_arity(const Module *m, uint32_t tidx, uint32_t *np,
                              uint32_t *nr) {
  if (tidx < m->n_types && m->types) {
    *np = m->types[tidx].n_params;
    *nr = m->types[tidx].n_results;
  } else {
    *np = *nr = 0;
  }
}

static void lookup_func_arity(const Module *m, uint32_t fidx, uint32_t *np,
                              uint32_t *nr) {
  if (fidx < m->n_import_funcs && m->import_func_types)
    lookup_type_arity(m, m->import_func_types[fidx], np, nr);
  else if (fidx >= m->n_import_funcs &&
           fidx - m->n_import_funcs < m->n_defined_funcs &&
           m->defined_func_types)
    lookup_type_arity(m, m->defined_func_types[fidx - m->n_import_funcs], np,
                      nr);
  else
    *np = *nr = 0;
}

static uint32_t lookup_tag_params(const Module *m, uint32_t tag_idx) {
  uint32_t np = 0, nr = 0;
  if (tag_idx < m->n_tags && m->tag_types)
    lookup_type_arity(m, m->tag_types[tag_idx], &np, &nr);
  return np;
}

static int read_blocktype(const Module *m, Rd *r, char *out, size_t n,
                          uint32_t *n_params, uint32_t *n_results) {
  *n_params = *n_results = 0;
  if (r->pos >= r->len)
    return 0;
  uint8_t b = r->p[r->pos];
  if (b == 0x40) {
    r->pos++;
    out[0] = 0;
    return 1;
  }
  if (valtype_simple(b) || b == 0x63 || b == 0x64) {
    char vt[64];
    if (!read_valtype(r, vt, sizeof vt))
      return 0;
    snprintf(out, n, "(result %s)", vt);
    *n_results = 1;
    return 1;
  }
  int64_t v;
  if (!rd_sleb(r, 33, &v) || v < 0)
    return 0;
  snprintf(out, n, "(type %lld)", (long long)v);
  lookup_type_arity(m, (uint32_t)v, n_params, n_results);
  return 1;
}

/* Multi-memory memarg: bit 0x40 in align selects an explicit memory index,
   stored between align and offset. */
static int read_memarg(Rd *r, uint32_t *align, uint64_t *offset, uint32_t *mem,
                       int *has_mem) {
  uint32_t a;
  if (!rd_u32(r, &a))
    return 0;
  *has_mem = (a & 0x40) != 0;
  *mem = 0;
  if (*has_mem) {
    a &= ~0x40u;
    if (!rd_u32(r, mem))
      return 0;
  }
  if (!rd_u64(r, offset))
    return 0;
  *align = a;
  return 1;
}

static uint32_t op_natural_align(uint8_t op) {
  static const uint8_t align[0x3f - 0x28] = {
      [0x28 - 0x28] = 2, [0x29 - 0x28] = 3, [0x2a - 0x28] = 2,
      [0x2b - 0x28] = 3, [0x2c - 0x28] = 0, [0x2d - 0x28] = 0,
      [0x2e - 0x28] = 1, [0x2f - 0x28] = 1, [0x30 - 0x28] = 0,
      [0x31 - 0x28] = 0, [0x32 - 0x28] = 1, [0x33 - 0x28] = 1,
      [0x34 - 0x28] = 2, [0x35 - 0x28] = 2, [0x36 - 0x28] = 2,
      [0x37 - 0x28] = 3, [0x38 - 0x28] = 2, [0x39 - 0x28] = 3,
      [0x3a - 0x28] = 0, [0x3b - 0x28] = 1, [0x3c - 0x28] = 0,
      [0x3d - 0x28] = 1, [0x3e - 0x28] = 2,
  };
  return (op >= 0x28 && op < 0x3f) ? align[op - 0x28] : 3;
}

static void put_memarg(Buf *b, uint32_t align, uint64_t offset, uint32_t mem,
                       int has_mem, uint32_t nat_align) {
  if (has_mem)
    bprintf(b, " %u", mem);
  if (offset)
    bprintf(b, " offset=%" PRIu64, offset);
  if (align != nat_align)
    bprintf(b, " align=%llu", align < 63 ? (1ULL << align) : 0ULL);
}

static void put_fp(Buf *b, uint64_t bits, int is_f64) {
  uint64_t exp_mask = is_f64 ? 0x7ff0000000000000ULL : 0x7f800000u;
  uint64_t man_mask = is_f64 ? 0x000fffffffffffffULL : 0x007fffffu;
  if ((bits & exp_mask) == exp_mask) {
    int neg = (int)(bits >> (is_f64 ? 63 : 31));
    bputs(b, (bits & man_mask) ? "nan" : (neg ? "-inf" : "inf"));
    return;
  }
  if (is_f64) {
    double d;
    memcpy(&d, &bits, sizeof d);
    bprintf(b, "%.17g", d);
  } else {
    uint32_t b32 = (uint32_t)bits;
    float f;
    memcpy(&f, &b32, sizeof f);
    bprintf(b, "%.9g", (double)f);
  }
}

/* ------------------------------------------------------------------ */
/* Folded WAT s-expression builder & pretty-printer                    */
/* ------------------------------------------------------------------ */

enum { EXPR_PLAIN = 0, EXPR_BLOCK = 1, EXPR_IF = 2 };

typedef struct Expr Expr;
struct Expr {
  char *head, *comment;
  Expr **args, **body, **else_body;
  uint32_t n_args, n_body, cap_body, n_else, cap_else;
  uint8_t kind, has_else;
};

typedef struct {
  Expr *node; /* NULL for top-level func frame */
  Expr **vstack;
  uint32_t n_vstack, cap_vstack, label_arity, block_results;
  uint8_t in_else;
} CtrlFrame;

typedef struct {
  Expr **all, **root_stmts;
  uint32_t n_all, cap_all, n_root, cap_root, n_frames, cap_frames;
  CtrlFrame *frames;
  int oom;
} FoldCtx;

static int push_ptr(Expr ***arr, uint32_t *n, uint32_t *cap, Expr *e, int *oom) {
  if (*oom)
    return 0;
  if (*n == *cap) {
    uint32_t nc = *cap ? *cap * 2 : 8;
    Expr **p = realloc(*arr, (size_t)nc * sizeof(Expr *));
    if (!p) {
      *oom = 1;
      return 0;
    }
    *arr = p;
    *cap = nc;
  }
  (*arr)[(*n)++] = e;
  return 1;
}

static char *dup_str(const char *s, int *oom) {
  if (!s)
    return NULL;
  size_t n = strlen(s) + 1;
  char *p = malloc(n);
  if (!p) {
    *oom = 1;
    return NULL;
  }
  memcpy(p, s, n);
  return p;
}

static Expr *new_expr(FoldCtx *fc, uint8_t kind, const char *head,
                      const char *comment) {
  if (fc->oom)
    return NULL;
  Expr *e = calloc(1, sizeof(Expr));
  if (!e) {
    fc->oom = 1;
    return NULL;
  }
  e->kind = kind;
  e->head = dup_str(head, &fc->oom);
  if (comment && comment[0])
    e->comment = dup_str(comment, &fc->oom);
  if (!push_ptr(&fc->all, &fc->n_all, &fc->cap_all, e, &fc->oom)) {
    free(e->head);
    free(e->comment);
    free(e);
    return NULL;
  }
  return e;
}

static void free_fold_ctx(FoldCtx *fc) {
  for (uint32_t i = 0; i < fc->n_all; i++) {
    Expr *e = fc->all[i];
    free(e->head);
    free(e->comment);
    free(e->args);
    free(e->body);
    free(e->else_body);
    free(e);
  }
  free(fc->all);
  free(fc->root_stmts);
  for (uint32_t i = 0; i < fc->n_frames; i++)
    free(fc->frames[i].vstack);
  free(fc->frames);
}

static CtrlFrame *cur_frame(FoldCtx *fc) {
  return fc->n_frames ? &fc->frames[fc->n_frames - 1] : NULL;
}

static int push_frame(FoldCtx *fc, Expr *node, uint32_t label_arity,
                      uint32_t block_results) {
  if (fc->oom)
    return 0;
  if (fc->n_frames == fc->cap_frames) {
    uint32_t nc = fc->cap_frames ? fc->cap_frames * 2 : 16;
    CtrlFrame *p = realloc(fc->frames, (size_t)nc * sizeof(CtrlFrame));
    if (!p) {
      fc->oom = 1;
      return 0;
    }
    fc->frames = p;
    fc->cap_frames = nc;
  }
  CtrlFrame *f = &fc->frames[fc->n_frames++];
  memset(f, 0, sizeof(*f));
  f->node = node;
  f->label_arity = label_arity;
  f->block_results = block_results;
  return 1;
}

static void append_stmt(FoldCtx *fc, CtrlFrame *f, Expr *e) {
  if (!f || !e || fc->oom)
    return;
  if (!f->node)
    push_ptr(&fc->root_stmts, &fc->n_root, &fc->cap_root, e, &fc->oom);
  else if (f->in_else)
    push_ptr(&f->node->else_body, &f->node->n_else, &f->node->cap_else, e,
             &fc->oom);
  else
    push_ptr(&f->node->body, &f->node->n_body, &f->node->cap_body, e,
             &fc->oom);
}

static void flush_vstack(FoldCtx *fc, CtrlFrame *f) {
  if (!f)
    return;
  for (uint32_t i = 0; i < f->n_vstack; i++)
    append_stmt(fc, f, f->vstack[i]);
  f->n_vstack = 0;
}

static void close_frame(FoldCtx *fc, int push_single_result) {
  CtrlFrame *f = cur_frame(fc);
  if (!f)
    return;
  flush_vstack(fc, f);
  Expr *closed = f->node;
  uint32_t bres = f->block_results;
  free(f->vstack);
  fc->n_frames--;
  if (!fc->n_frames || !closed)
    return;
  CtrlFrame *parent = cur_frame(fc);
  if (push_single_result && bres == 1) {
    push_ptr(&parent->vstack, &parent->n_vstack, &parent->cap_vstack, closed,
             &fc->oom);
  } else {
    flush_vstack(fc, parent);
    append_stmt(fc, parent, closed);
  }
}

/* Pop up to `n_pop` operands from the current frame's value stack into `e`,
   preserving left-to-right operand order.  If `n_push == 1`, push `e` onto
   the value stack so outer expressions can fold it; otherwise flush any
   unconsumed stack values first (preserving evaluation order) and emit `e`
   as a statement. */
static void emit_folded(FoldCtx *fc, const char *head, const char *comment,
                        uint32_t n_pop, uint32_t n_push) {
  CtrlFrame *f = cur_frame(fc);
  if (!f || fc->oom)
    return;
  Expr *e = new_expr(fc, EXPR_PLAIN, head, comment);
  if (!e)
    return;
  uint32_t take = n_pop < f->n_vstack ? n_pop : f->n_vstack;
  if (take) {
    if (!(e->args = malloc((size_t)take * sizeof(Expr *)))) {
      fc->oom = 1;
      return;
    }
    uint32_t base = f->n_vstack - take;
    memcpy(e->args, f->vstack + base, (size_t)take * sizeof(Expr *));
    e->n_args = take;
    f->n_vstack = base;
  }
  if (n_push == 1) {
    push_ptr(&f->vstack, &f->n_vstack, &f->cap_vstack, e, &fc->oom);
  } else {
    flush_vstack(fc, f);
    append_stmt(fc, f, e);
  }
}

static uint32_t target_label_arity(const FoldCtx *fc, uint32_t depth) {
  return depth < fc->n_frames ? fc->frames[fc->n_frames - 1 - depth].label_arity
                              : 0;
}

static size_t expr_inline_len(const Expr *e) {
  if (!e || e->kind != EXPR_PLAIN || e->comment)
    return 0;
  size_t len = 2 + strlen(e->head);
  for (uint32_t i = 0; i < e->n_args; i++) {
    size_t al = expr_inline_len(e->args[i]);
    if (!al || (len += 1 + al) > 80)
      return 0;
  }
  return len;
}

static void print_expr_inline(Buf *b, const Expr *e) {
  bputc(b, '(');
  bputs(b, e->head);
  for (uint32_t i = 0; i < e->n_args; i++) {
    bputc(b, ' ');
    print_expr_inline(b, e->args[i]);
  }
  bputc(b, ')');
}

static void print_expr(Buf *b, const Expr *e, unsigned level);

static void print_if_branch(Buf *b, const char *tag, Expr **stmts, uint32_t n,
                            unsigned level) {
  emit_indent(b, level + 1);
  if (!n) {
    bprintf(b, "(%s)\n", tag);
    return;
  }
  bprintf(b, "(%s\n", tag);
  for (uint32_t i = 0; i < n; i++)
    print_expr(b, stmts[i], level + 2);
  emit_indent(b, level + 1);
  bputs(b, ")\n");
}

static void print_expr(Buf *b, const Expr *e, unsigned level) {
  emit_indent(b, level);
  if (e->kind == EXPR_PLAIN) {
    size_t il = expr_inline_len(e);
    if (il && level * 2 + il <= 78) {
      print_expr_inline(b, e);
      bputc(b, '\n');
      return;
    }
    bputc(b, '(');
    bputs(b, e->head);
    if (!e->n_args) {
      bputc(b, ')');
      if (e->comment) {
        bputs(b, " ;; ");
        bputs(b, e->comment);
      }
      bputc(b, '\n');
      return;
    }
    if (e->comment) {
      bputs(b, " ;; ");
      bputs(b, e->comment);
    }
    bputc(b, '\n');
    for (uint32_t i = 0; i < e->n_args; i++) {
      size_t line_start = b->n;
      print_expr(b, e->args[i], level + 1);
      if (i + 1 == e->n_args) {
        /* Never append ')' onto a line ending in a ";;" comment. */
        size_t scan = b->n;
        if (scan > line_start && b->s && b->s[scan - 1] == '\n')
          scan--;
        while (scan > line_start && b->s && b->s[scan - 1] != '\n')
          scan--;
        if (b->s && b->n > line_start && strstr(b->s + scan, ";;")) {
          emit_indent(b, level);
          bputs(b, ")\n");
        } else if (b->n > 0 && b->s[b->n - 1] == '\n') {
          b->n--;
          b->s[b->n] = 0;
          bputs(b, ")\n");
        }
      }
    }
    return;
  }
  bputc(b, '(');
  bputs(b, e->head);
  if (e->kind == EXPR_BLOCK) {
    if (!e->n_body) {
      bputs(b, ")\n");
      return;
    }
    bputc(b, '\n');
    /* Keep consecutive nested (block ...) dispatch ladders at the same indent
       level so br_table state machines don't form a 30-level diagonal staircase. */
    int ladder = !strncmp(e->head, "block", 5) &&
                 e->body[0]->kind == EXPR_BLOCK &&
                 !strncmp(e->body[0]->head, "block", 5);
    for (uint32_t i = 0; i < e->n_body; i++)
      print_expr(b, e->body[i], (ladder && i == 0) ? level : level + 1);
    emit_indent(b, level);
    bputs(b, ")\n");
    return;
  }
  /* EXPR_IF: (if (result ...)? <cond> (then ...) (else ...)) */
  if (e->n_args == 1) {
    size_t cl = expr_inline_len(e->args[0]);
    if (cl && level * 2 + 2 + strlen(e->head) + cl <= 78) {
      bputc(b, ' ');
      print_expr_inline(b, e->args[0]);
      bputc(b, '\n');
    } else {
      bputc(b, '\n');
      print_expr(b, e->args[0], level + 1);
    }
  } else {
    bputc(b, '\n');
  }
  print_if_branch(b, "then", e->body, e->n_body, level);
  if (e->has_else)
    print_if_branch(b, "else", e->else_body, e->n_else, level);
  emit_indent(b, level);
  bputs(b, ")\n");
}

static void i64_const_comment(Buf *cb, const Module *m, int64_t v) {
  buf_reset(cb);
  if (v == INT64_C(0x4149574e594c4431))
    bputs(cb, "\"AIWNYLD1\" (resume magic)");
  else if (v == INT64_C(0x5949454c44))
    bputs(cb, "\"YIELD\"");
  else if (v == INT64_C(0x4c4f4e474a4d50))
    bputs(cb, "\"LONGJMP\"");
  else if (v == INT64_C(0x100000))
    bputs(cb, "bundle_base (0x100000)");
  else if (m->n_defined_funcs > 1 && v > INT64_C(0x100000) &&
           (uint64_t)(v - INT64_C(0x100000)) < m->n_defined_funcs) {
    uint32_t fidx = m->n_import_funcs + (uint32_t)(v - INT64_C(0x100000));
    if (fidx < m->n_func_names && m->func_names &&
        m->func_names[fidx].name_len) {
      bputs(cb, "fn ");
      put_sanitized(cb, m->func_names[fidx].name, m->func_names[fidx].name_len);
      bprintf(cb, " (table 0x%llx)", (unsigned long long)v);
    } else {
      bprintf(cb, "table 0x%llx (func %u)", (unsigned long long)v, fidx);
    }
  }
}

static void default_op_arity(uint8_t op, uint32_t *np, uint32_t *nr) {
  if (op == 0x00 || op == 0x01) { *np = 0; *nr = 0; return; }
  if (op == 0x0a || op == 0x1a) { *np = 1; *nr = 0; return; }
  if (op == 0x1b) { *np = 3; *nr = 1; return; }
  if (op == 0x45 || op == 0x50 || op == 0xd1 ||
      (op >= 0x67 && op <= 0x69) || (op >= 0x79 && op <= 0x7b) ||
      (op >= 0x8b && op <= 0x91) || (op >= 0x99 && op <= 0x9f) ||
      (op >= 0xa7 && op <= 0xc4)) {
    *np = 1; *nr = 1; return;
  }
  *np = 2; *nr = 1;
}

static void simd_op_arity(uint32_t sub, uint32_t *np, uint32_t *nr) {
  if (sub == 0x0c) { *np = 0; *nr = 1; return; }
  if (sub == 0x52) { *np = 3; *nr = 1; return; }
  if (sub >= 0x58 && sub <= 0x5b) { *np = 2; *nr = 0; return; }
  if (sub >= 0x15 && sub <= 0x22) {
    /* extract_lane is (1->1), replace_lane is (2->1) */
    int rep = sub == 0x17 || sub == 0x1a || sub == 0x1c ||
              sub == 0x1e || sub == 0x20 || sub == 0x22;
    *np = rep ? 2 : 1; *nr = 1; return;
  }
  if (sub == 0x0d || (sub >= 0x54 && sub <= 0x57)) {
    *np = 2; *nr = 1; return;
  }
  static const uint32_t unary_bits[8] = {
      /* 0x00..0x1f */ 0x001f8fffu, /* 0x00..0x0b, 0x0f..0x14 */
      /* 0x20..0x3f */ 0x00000000u,
      /* 0x40..0x5f */ 0xf0082000u, /* 0x4d, 0x53, 0x5c..0x5f */
      /* 0x60..0x7f */ 0xf000079fu, /* 0x60..0x64,0x67..0x6a,0x7c..0x7f */
      /* 0x80..0x9f */ 0x0000079fu, /* 0x80..0x84,0x87..0x8a */
      /* 0xa0..0xbf */ 0x0000079bu, /* 0xa0,0xa1,0xa3,0xa4,0xa7..0xaa */
      /* 0xc0..0xdf */ 0x0000079bu, /* 0xc0,0xc1,0xc3,0xc4,0xc7..0xca */
      /* 0xe0..0xff */ 0xff00f00bu, /* 0xe0,0xe1,0xe3,0xec..0xef,0xf8..0xff */
  };
  *np = (sub < 0x100 && ((unary_bits[sub >> 5] >> (sub & 31)) & 1u)) ? 1 : 2;
  *nr = 1;
}

static void atomic_op_arity(uint32_t sub, uint32_t *np, uint32_t *nr) {
  if (sub == 0x03) { *np = 0; *nr = 0; return; }
  if (sub >= 0x10 && sub <= 0x16) { *np = 1; *nr = 1; return; }
  if (sub >= 0x17 && sub <= 0x1d) { *np = 2; *nr = 0; return; }
  if (sub == 0x01 || sub == 0x02 || (sub >= 0x48 && sub <= 0x4e)) {
    *np = 3; *nr = 1; return;
  }
  *np = 2; *nr = 1;
}

static char *disas_body(const Module *m, uint32_t func_index,
                        const uint8_t *body, size_t body_len) {
  Rd r = {body, body_len, 0};
  Buf b = {0}, tmp = {0}, cbuf = {0};
  FoldCtx fc = {0};
  uint32_t n_groups, fn_params = 0, fn_results = 0;
  int terminated = 0;

  lookup_func_arity(m, func_index, &fn_params, &fn_results);
  if (!rd_u32(&r, &n_groups))
    goto bad;
  bprintf(&b, "(func %u", func_index);
  comment_func(&b, m, func_index);
  bputc(&b, '\n');

  for (uint32_t i = 0; i < n_groups; i++) {
    uint32_t count;
    char vt[64];
    if (!rd_u32(&r, &count) || !read_valtype(&r, vt, sizeof vt))
      goto bad;
    if (!count)
      continue;
    /* A generated body can hold thousands of i64 locals; keep one line per
       locals group and spell the repetition out in a comment. */
    emit_indent(&b, 1);
    bprintf(&b, "(local %s)", vt);
    if (count > 1)
      bprintf(&b, " ;; x%u", count);
    bputc(&b, '\n');
  }

  if (!push_frame(&fc, NULL, fn_results, fn_results))
    goto bad;

  while (r.pos < r.len) {
    uint8_t op;
    if (!rd_byte(&r, &op))
      goto bad;
    buf_reset(&tmp);

    switch (op) {
    case 0x0b: { /* end */
      CtrlFrame *f = cur_frame(&fc);
      if (!f)
        goto bad;
      if (fc.n_frames == 1) {
        flush_vstack(&fc, f);
        free(f->vstack);
        fc.n_frames = 0;
        terminated = r.pos == r.len;
        goto out;
      }
      close_frame(&fc, 1);
      continue;
    }
    case 0x05: { /* else */
      CtrlFrame *f = cur_frame(&fc);
      if (!f || !f->node || f->node->kind != EXPR_IF)
        goto bad;
      flush_vstack(&fc, f);
      f->node->has_else = f->in_else = 1;
      continue;
    }
    case 0x07:
    case 0x19: { /* legacy catch / catch_all */
      CtrlFrame *f = cur_frame(&fc);
      if (!f)
        goto bad;
      flush_vstack(&fc, f);
      if (op == 0x07) {
        uint32_t tag;
        if (!rd_u32(&r, &tag))
          goto bad;
        bprintf(&tmp, "catch %u", tag);
      } else {
        bputs(&tmp, "catch_all");
      }
      emit_folded(&fc, tmp.s, NULL, 0, 0);
      continue;
    }
    case 0x18: { /* legacy delegate closes try */
      uint32_t label;
      if (!cur_frame(&fc) || !rd_u32(&r, &label))
        goto bad;
      bprintf(&tmp, "delegate %u", label);
      emit_folded(&fc, tmp.s, NULL, 0, 0);
      close_frame(&fc, 0);
      continue;
    }
    case 0x02:
    case 0x03:
    case 0x06: { /* block / loop / try */
      char bt[96];
      uint32_t bp = 0, br = 0;
      if (!read_blocktype(m, &r, bt, sizeof bt, &bp, &br))
        goto bad;
      bprintf(&tmp, bt[0] ? "%s %s" : "%s", OPS[op], bt);
      flush_vstack(&fc, cur_frame(&fc));
      Expr *blk = new_expr(&fc, EXPR_BLOCK, tmp.s, NULL);
      if (!blk || !push_frame(&fc, blk, op == 0x03 ? bp : br, br))
        goto bad;
      break;
    }
    case 0x04: { /* if */
      char bt[96];
      uint32_t bp = 0, br = 0;
      CtrlFrame *f = cur_frame(&fc);
      if (!read_blocktype(m, &r, bt, sizeof bt, &bp, &br) || !f)
        goto bad;
      bprintf(&tmp, bt[0] ? "if %s" : "if", bt);
      Expr *cond = f->n_vstack > 0 ? f->vstack[--f->n_vstack] : NULL;
      flush_vstack(&fc, f);
      Expr *ifn = new_expr(&fc, EXPR_IF, tmp.s, NULL);
      if (!ifn)
        goto bad;
      if (cond) {
        if (!(ifn->args = malloc(sizeof(Expr *)))) {
          fc.oom = 1;
          goto bad;
        }
        ifn->args[0] = cond;
        ifn->n_args = 1;
      }
      if (!push_frame(&fc, ifn, br, br))
        goto bad;
      break;
    }
    case 0x08:
    case 0x09:
    case 0x0c:
    case 0x0d:
    case 0xd5:
    case 0xd6: { /* single-u32 label/tag ops */
      uint32_t imm;
      if (!rd_u32(&r, &imm))
        goto bad;
      bprintf(&tmp, "%s %u", OPS[op], imm);
      uint32_t np = 0, nr = 0;
      if (op == 0x08)
        np = lookup_tag_params(m, imm);
      else if (op == 0x0c)
        np = target_label_arity(&fc, imm);
      else if (op == 0x0d) {
        nr = target_label_arity(&fc, imm);
        np = 1 + nr;
      } else if (op == 0xd5 || op == 0xd6) {
        np = nr = 1;
      }
      emit_folded(&fc, tmp.s, NULL, np, nr);
      break;
    }
    case 0x0e: { /* br_table */
      uint32_t n, label;
      if (!rd_u32(&r, &n))
        goto bad;
      bputs(&tmp, "br_table");
      for (uint32_t i = 0; i <= n; i++) {
        if (!rd_u32(&r, &label))
          goto bad;
        bprintf(&tmp, " %u", label);
      }
      emit_folded(&fc, tmp.s, NULL, 1 + target_label_arity(&fc, label), 0);
      break;
    }
    case 0x0f:
      emit_folded(&fc, "return", NULL, fn_results, 0);
      break;
    case 0x10:
    case 0x12:
    case 0xd2: { /* call / return_call / ref.func */
      uint32_t idx, np = 0, nr = 1;
      if (!rd_u32(&r, &idx))
        goto bad;
      if (op != 0xd2)
        lookup_func_arity(m, idx, &np, &nr);
      bprintf(&tmp, "%s %u", OPS[op], idx);
      buf_reset(&cbuf);
      format_sym_name(&cbuf, m, idx, 0);
      emit_folded(&fc, tmp.s, cbuf.s, np, op == 0x12 ? 0 : nr);
      break;
    }
    case 0x11:
    case 0x13:
    case 0x14:
    case 0x15: { /* call_indirect / call_ref (+ return_*) */
      uint32_t type, table = 0, np = 0, nr = 0;
      int ind = (op == 0x11 || op == 0x13);
      if (!rd_u32(&r, &type) || (ind && !rd_u32(&r, &table)))
        goto bad;
      lookup_type_arity(m, type, &np, &nr);
      if (ind && table)
        bprintf(&tmp, "%s %u (type %u)", OPS[op], table, type);
      else if (ind)
        bprintf(&tmp, "%s (type %u)", OPS[op], type);
      else
        bprintf(&tmp, "%s %u", OPS[op], type);
      emit_folded(&fc, tmp.s, NULL, np + 1,
                  (op == 0x13 || op == 0x15) ? 0 : nr);
      break;
    }
    case 0x1c: { /* select with result types */
      uint32_t n;
      if (!rd_u32(&r, &n))
        goto bad;
      bputs(&tmp, "select");
      if (n) {
        bputs(&tmp, " (result");
        for (uint32_t i = 0; i < n; i++) {
          char vt[64];
          if (!read_valtype(&r, vt, sizeof vt))
            goto bad;
          bprintf(&tmp, " %s", vt);
        }
        bputc(&tmp, ')');
      }
      emit_folded(&fc, tmp.s, NULL, 3, 1);
      break;
    }
    case 0x1f: { /* try_table + catch vector */
      char bt[96];
      uint32_t n, bp = 0, br = 0;
      if (!read_blocktype(m, &r, bt, sizeof bt, &bp, &br) || !rd_u32(&r, &n))
        goto bad;
      bprintf(&tmp, bt[0] ? "try_table %s" : "try_table", bt);
      for (uint32_t i = 0; i < n; i++) {
        uint8_t kind;
        uint32_t tag, label;
        if (!rd_byte(&r, &kind) || kind > 3)
          goto bad;
        if (kind <= 1) {
          if (!rd_u32(&r, &tag) || !rd_u32(&r, &label))
            goto bad;
          bprintf(&tmp, " (%s %u %u)", kind ? "catch_ref" : "catch", tag, label);
        } else {
          if (!rd_u32(&r, &label))
            goto bad;
          bprintf(&tmp, " (%s %u)", kind == 3 ? "catch_all_ref" : "catch_all",
                  label);
        }
      }
      flush_vstack(&fc, cur_frame(&fc));
      Expr *blk = new_expr(&fc, EXPR_BLOCK, tmp.s, NULL);
      if (!blk || !push_frame(&fc, blk, br, br))
        goto bad;
      break;
    }
    case 0x20 ... 0x26: { /* local.* / global.* / table.{get,set} */
      uint32_t idx;
      if (!rd_u32(&r, &idx))
        goto bad;
      bprintf(&tmp, "%s %u", OPS[op], idx);
      const char *cmt = NULL;
      if (op == 0x23 || op == 0x24) {
        buf_reset(&cbuf);
        format_sym_name(&cbuf, m, idx, 1);
        cmt = cbuf.s;
      }
      uint32_t np = (op == 0x20 || op == 0x23) ? 0 : (op == 0x26 ? 2 : 1);
      uint32_t nr = (op == 0x21 || op == 0x24 || op == 0x26) ? 0 : 1;
      emit_folded(&fc, tmp.s, cmt, np, nr);
      break;
    }
    case 0x28 ... 0x3e: {
      uint32_t align, mem;
      uint64_t offset;
      int has_mem;
      if (!read_memarg(&r, &align, &offset, &mem, &has_mem))
        goto bad;
      bputs(&tmp, OPS[op]);
      put_memarg(&tmp, align, offset, mem, has_mem, op_natural_align(op));
      int st = op >= 0x36;
      emit_folded(&fc, tmp.s, NULL, st ? 2 : 1, st ? 0 : 1);
      break;
    }
    case 0x3f:
    case 0x40: { /* memory.size / memory.grow */
      uint32_t idx;
      if (!rd_u32(&r, &idx))
        goto bad;
      bprintf(&tmp, idx ? "%s %u" : "%s", OPS[op], idx);
      emit_folded(&fc, tmp.s, NULL, op == 0x3f ? 0 : 1, 1);
      break;
    }
    case 0x41:
    case 0x42: { /* i32.const / i64.const */
      int64_t v;
      if (!rd_sleb(&r, op == 0x41 ? 32 : 64, &v))
        goto bad;
      if (op == 0x41)
        bprintf(&tmp, "i32.const %d", (int)(int32_t)v);
      else {
        bprintf(&tmp, "i64.const %lld", (long long)v);
        i64_const_comment(&cbuf, m, v);
      }
      emit_folded(&fc, tmp.s, op == 0x42 ? cbuf.s : NULL, 0, 1);
      break;
    }
    case 0x43:
    case 0x44: { /* f32.const / f64.const */
      uint64_t bits;
      if (!rd_le(&r, op == 0x43 ? 4 : 8, &bits))
        goto bad;
      bputs(&tmp, op == 0x43 ? "f32.const " : "f64.const ");
      put_fp(&tmp, bits, op == 0x44);
      emit_folded(&fc, tmp.s, NULL, 0, 1);
      break;
    }
    case 0xd0: { /* ref.null */
      char ht[64];
      if (!read_heaptype(&r, ht, sizeof ht))
        goto bad;
      bprintf(&tmp, "ref.null %s", ht);
      emit_folded(&fc, tmp.s, NULL, 0, 1);
      break;
    }
    case 0xfc: { /* prefixed numeric/bulk-memory/table ops */
      uint32_t sub;
      if (!rd_u32(&r, &sub))
        goto bad;
      if (sub < 8) {
        emit_folded(&fc, FC_OPS[sub], NULL, 1, 1);
      } else if (sub == 0x08 || sub == 0x0c) { /* memory.init / table.init */
        uint32_t seg, dst;
        if (!rd_u32(&r, &seg) || !rd_u32(&r, &dst))
          goto bad;
        bprintf(&tmp, "%s %u %u", FC_OPS[sub], dst, seg);
        emit_folded(&fc, tmp.s, NULL, 3, 0);
      } else if (sub == 0x09 || sub == 0x0d) { /* data.drop / elem.drop */
        uint32_t seg;
        if (!rd_u32(&r, &seg))
          goto bad;
        bprintf(&tmp, "%s %u", FC_OPS[sub], seg);
        emit_folded(&fc, tmp.s, NULL, 0, 0);
      } else if (sub == 0x0a || sub == 0x0e) { /* memory.copy / table.copy */
        uint32_t dst, src;
        if (!rd_u32(&r, &dst) || !rd_u32(&r, &src))
          goto bad;
        if (sub == 0x0e || dst || src)
          bprintf(&tmp, "%s %u %u", FC_OPS[sub], dst, src);
        else
          bputs(&tmp, FC_OPS[sub]);
        emit_folded(&fc, tmp.s, NULL, 3, 0);
      } else if (sub == 0x0b || (sub >= 0x0f && sub <= 0x11)) {
        uint32_t idx;
        if (!rd_u32(&r, &idx))
          goto bad;
        if (sub == 0x0b && !idx)
          bputs(&tmp, "memory.fill");
        else
          bprintf(&tmp, "%s %u", FC_OPS[sub], idx);
        emit_folded(&fc, tmp.s, NULL,
                    sub == 0x10 ? 0 : (sub == 0x0f ? 2 : 3),
                    (sub == 0x0f || sub == 0x10) ? 1 : 0);
      } else {
        bprintf(&tmp, "unknown 0xfc 0x%x", sub);
        goto emit_unknown;
      }
      break;
    }
    case 0xfd: { /* SIMD */
      uint32_t sub, np = 0, nr = 0;
      if (!rd_u32(&r, &sub))
        goto bad;
      const char *nm = sub < sizeof SIMD_OPS / sizeof *SIMD_OPS
                           ? SIMD_OPS[sub] : NULL;
      if (!nm) {
        bprintf(&tmp, "unknown 0xfd 0x%x", sub);
        goto emit_unknown;
      }
      simd_op_arity(sub, &np, &nr);
      if (sub <= 0x0b || sub == 0x5c || sub == 0x5d ||
          (sub >= 0x54 && sub <= 0x5b)) {
        uint32_t align, mem;
        uint64_t offset;
        int has_mem, with_lane = (sub >= 0x54 && sub <= 0x5b);
        uint8_t lane = 0;
        if (!read_memarg(&r, &align, &offset, &mem, &has_mem) ||
            (with_lane && !rd_byte(&r, &lane)))
          goto bad;
        bputs(&tmp, nm);
        put_memarg(&tmp, align, offset, mem, has_mem, with_lane ? 0 : 4);
        if (with_lane)
          bprintf(&tmp, " %u", lane);
        emit_folded(&fc, tmp.s, NULL, np, nr);
      } else if (sub == 0x0c || sub == 0x0d) { /* v128.const / i8x16.shuffle */
        const uint8_t *p;
        if (!rd_bytes(&r, &p, 16))
          goto bad;
        if (sub == 0x0c) {
          bputs(&tmp, "v128.const i32x4");
          for (unsigned i = 0; i < 4; i++) {
            uint32_t v = (uint32_t)p[4 * i] | (uint32_t)p[4 * i + 1] << 8 |
                         (uint32_t)p[4 * i + 2] << 16 |
                         (uint32_t)p[4 * i + 3] << 24;
            bprintf(&tmp, " 0x%08x", v);
          }
        } else {
          bputs(&tmp, "i8x16.shuffle");
          for (unsigned i = 0; i < 16; i++)
            bprintf(&tmp, " %u", p[i]);
        }
        emit_folded(&fc, tmp.s, NULL, sub == 0x0d ? 2 : 0, 1);
      } else if (sub >= 0x15 && sub <= 0x22) {
        uint8_t lane;
        if (!rd_byte(&r, &lane))
          goto bad;
        bprintf(&tmp, "%s %u", nm, lane);
        emit_folded(&fc, tmp.s, NULL, np, nr);
      } else {
        emit_folded(&fc, nm, NULL, np, nr);
      }
      break;
    }
    case 0xfe: { /* threads */
      uint32_t sub, np = 0, nr = 0;
      if (!rd_u32(&r, &sub))
        goto bad;
      const char *nm = sub < sizeof ATOMIC_OPS / sizeof *ATOMIC_OPS
                           ? ATOMIC_OPS[sub] : NULL;
      if (!nm) {
        bprintf(&tmp, "unknown 0xfe 0x%x", sub);
        goto emit_unknown;
      }
      atomic_op_arity(sub, &np, &nr);
      bputs(&tmp, nm);
      if (sub == 0x03) {
        uint8_t reserved;
        if (!rd_byte(&r, &reserved) || reserved)
          goto bad;
      } else {
        uint32_t align, mem;
        uint64_t offset;
        int has_mem;
        if (!read_memarg(&r, &align, &offset, &mem, &has_mem))
          goto bad;
        put_memarg(&tmp, align, offset, mem, has_mem, 3);
      }
      emit_folded(&fc, tmp.s, NULL, np, nr);
      break;
    }
    default: {
      const char *nm = OPS[op];
      if (!nm) {
        bprintf(&tmp, "unknown 0x%02x", op);
      emit_unknown:
        emit_folded(&fc, tmp.s, NULL, 0, 0);
        terminated = 2;
        goto out;
      }
      uint32_t np = 0, nr = 0;
      default_op_arity(op, &np, &nr);
      emit_folded(&fc, nm, NULL, np, nr);
      break;
    }
    }
    if (fc.oom || tmp.oom)
      goto bad;
  }

out:
  if (!terminated)
    goto bad;
  while (fc.n_frames > 0)
    close_frame(&fc, 0);
  for (uint32_t i = 0; i < fc.n_root; i++)
    print_expr(&b, fc.root_stmts[i], 1);
  bputs(&b, ")\n");
  free(tmp.s);
  free(cbuf.s);
  free_fold_ctx(&fc);
  if (b.oom || fc.oom)
    goto bad;
  return b.s;

bad:
  free(tmp.s);
  free(cbuf.s);
  free_fold_ctx(&fc);
  free(b.s);
  return NULL;
}

/* ------------------------------------------------------------------ */
/* Public API                                                          */
/* ------------------------------------------------------------------ */

static int get_body(const Module *m, uint32_t func_index, const uint8_t **body,
                    size_t *body_len) {
  if (func_index < m->n_import_funcs || !m->code_sec)
    return 0;
  uint32_t d = func_index - m->n_import_funcs, n;
  if (d >= m->n_defined_funcs)
    return 0;
  Rd r = {m->code_sec, m->code_sec_len, 0};
  if (!rd_u32(&r, &n) || n != m->n_defined_funcs)
    return 0;
  for (uint32_t i = 0; i <= d; i++) {
    uint32_t sz;
    if (!rd_u32(&r, &sz) || sz > r.len - r.pos)
      return 0;
    if (i == d) {
      *body = r.p + r.pos;
      *body_len = sz;
      return 1;
    }
    r.pos += sz;
  }
  return 0;
}

static char *disas_fn(const unsigned char *module, size_t len, unsigned index,
                      int by_ordinal) {
  Module m;
  const uint8_t *body;
  size_t body_len;
  char *out = NULL;
  if (!parse_module(module, len, &m))
    return NULL;
  if (by_ordinal) {
    if (index >= m.n_defined_funcs || index > UINT32_MAX - m.n_import_funcs)
      goto done;
    index += m.n_import_funcs;
  }
  if (get_body(&m, index, &body, &body_len))
    out = disas_body(&m, index, body, body_len);
done:
  free_module(&m);
  return out;
}

char *AiwnWasmDisasFn(const unsigned char *module, size_t len,
                      unsigned func_index) {
  return disas_fn(module, len, func_index, 0);
}

char *AiwnWasmDisasOrdinal(const unsigned char *module, size_t len,
                           unsigned ordinal) {
  return disas_fn(module, len, ordinal, 1);
}

static int module_func_count(const unsigned char *module, size_t len,
                             int imports) {
  Module m;
  if (!parse_module(module, len, &m))
    return -1;
  uint32_t n = imports ? m.n_import_funcs : m.n_defined_funcs;
  free_module(&m);
  return n > INT_MAX ? -1 : (int)n;
}

int AiwnWasmImportFuncCount(const unsigned char *module, size_t len) {
  return module_func_count(module, len, 1);
}

int AiwnWasmFuncCount(const unsigned char *module, size_t len) {
  return module_func_count(module, len, 0);
}

const char *AiwnWasmExportNameOf(const unsigned char *module, size_t len,
                                 unsigned func_index) {
  static _Thread_local char name[256];
  Module m;
  if (!parse_module(module, len, &m))
    return NULL;
  for (uint32_t i = 0; i < m.n_exports; i++) {
    if (m.exports[i].kind == 0 && m.exports[i].index == func_index) {
      size_t n = m.exports[i].name_len;
      if (n > sizeof name - 1)
        n = sizeof name - 1;
      memcpy(name, m.exports[i].name, n);
      name[n] = 0;
      free_module(&m);
      return name;
    }
  }
  free_module(&m);
  return NULL;
}
