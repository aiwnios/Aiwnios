/* AIWN: standalone WebAssembly -> s-expression disassembler.
   See c/wasm_disasm.h for the API.  The decoder is intentionally dependency
   free: the WASM port (and the native tests) can link it without the loader,
   backend or runtime.  Every read is bounded by the module and body lengths;
   malformed input returns NULL instead of trusting a declared size. */
#include "wasm_disasm.h"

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
  const uint8_t *module;
  uint32_t module_len;
  const uint8_t *name;
  uint32_t name_len;
} WName;

typedef struct {
  const uint8_t *name;
  uint32_t name_len;
  uint8_t kind; /* 0 func, 1 table, 2 mem, 3 global, 4 tag */
  uint32_t index;
} WExport;

typedef struct {
  const uint8_t *module;
  size_t len;
  uint32_t n_import_funcs;
  uint32_t n_import_globals;
  uint32_t n_defined_funcs;
  const uint8_t *import_sec;
  size_t import_sec_len;
  const uint8_t *func_sec;
  size_t func_sec_len;
  const uint8_t *code_sec;
  size_t code_sec_len;
  const uint8_t *export_sec;
  size_t export_sec_len;
  WName *import_func_names;
  WName *import_global_names;
  WExport *exports;
  uint32_t n_exports;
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

/* LEB128 u32, at most 5 bytes and 32 value bits. */
static int rd_u32(Rd *r, uint32_t *out) {
  uint64_t v = 0;
  for (unsigned i = 0; i < 5; i++) {
    uint8_t b;
    if (!rd_byte(r, &b))
      return 0;
    if (i == 4 && (b & 0x70))
      return 0;
    v |= (uint64_t)(b & 0x7f) << (7 * i);
    if (!(b & 0x80)) {
      *out = (uint32_t)v;
      return 1;
    }
  }
  return 0;
}

static int rd_u64(Rd *r, uint64_t *out) {
  uint64_t v = 0;
  for (unsigned i = 0; i < 10; i++) {
    uint8_t b;
    if (!rd_byte(r, &b))
      return 0;
    if (i == 9 && (b & 0x7e))
      return 0;
    v |= (uint64_t)(b & 0x7f) << (7 * i);
    if (!(b & 0x80)) {
      *out = v;
      return 1;
    }
  }
  return 0;
}

/* Signed LEB of `bits` value bits (32, 33 or 64). */
static int rd_sleb(Rd *r, unsigned bits, int64_t *out) {
  unsigned max = (bits + 6) / 7;
  uint64_t v = 0;
  unsigned shift = 0;
  for (unsigned i = 0; i < max; i++) {
    uint8_t b;
    if (!rd_byte(r, &b))
      return 0;
    if (i == max - 1) {
      unsigned sign = 1u << (bits - shift - 1);
      unsigned extension = 0x7fu & ~(sign - 1);
      if ((b & extension) != ((b & sign) ? extension : 0))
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

static int rd_u32le(Rd *r, uint32_t *out) {
  const uint8_t *p;
  if (!rd_bytes(r, &p, 4))
    return 0;
  *out = (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
         (uint32_t)p[3] << 24;
  return 1;
}

static int rd_u64le(Rd *r, uint64_t *out) {
  const uint8_t *p;
  uint64_t v = 0;
  if (!rd_bytes(r, &p, 8))
    return 0;
  for (unsigned i = 0; i < 8; i++)
    v |= (uint64_t)p[i] << (8 * i);
  *out = v;
  return 1;
}

static int rd_name(Rd *r, const uint8_t **p, uint32_t *n) {
  uint32_t len;
  if (!rd_u32(r, &len))
    return 0;
  if (len > r->len - r->pos)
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
  if (flags & 0x04) {
    uint64_t v;
    if (!rd_u64(r, &v))
      return 0;
    if ((flags & 0x01) && !rd_u64(r, &v))
      return 0;
  } else {
    uint32_t v;
    if (!rd_u32(r, &v))
      return 0;
    if ((flags & 0x01) && !rd_u32(r, &v))
      return 0;
  }
  return 1;
}

/* ------------------------------------------------------------------ */
/* Names / comments                                                    */
/* ------------------------------------------------------------------ */

static const char *heaptype_name(int64_t v) {
  switch (v) {
  case -16:
    return "func";
  case -17:
    return "extern";
  case -18:
    return "any";
  case -19:
    return "eq";
  case -20:
    return "i31";
  case -21:
    return "struct";
  case -22:
    return "array";
  case -23:
    return "exn";
  case -15:
    return "none";
  case -14:
    return "noextern";
  case -13:
    return "nofunc";
  case -12:
    return "noexn";
  default:
    return NULL;
  }
}

static const char *valtype_simple(uint8_t b) {
  switch (b) {
  case 0x7f:
    return "i32";
  case 0x7e:
    return "i64";
  case 0x7d:
    return "f32";
  case 0x7c:
    return "f64";
  case 0x7b:
    return "v128";
  case 0x70:
    return "funcref";
  case 0x6f:
    return "externref";
  case 0x6e:
    return "anyref";
  case 0x6d:
    return "eqref";
  case 0x6c:
    return "i31ref";
  case 0x6b:
    return "structref";
  case 0x6a:
    return "arrayref";
  case 0x69:
    return "exnref";
  case 0x74:
    return "nullexnref";
  case 0x73:
    return "nullfuncref";
  case 0x72:
    return "nullexternref";
  case 0x71:
    return "nullref";
  default:
    return NULL;
  }
}

static int read_heaptype(Rd *r, char *out, size_t n) {
  int64_t v;
  const char *s;
  if (!rd_sleb(r, 33, &v))
    return 0;
  s = heaptype_name(v);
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
  const char *s;
  if (!rd_byte(r, &b))
    return 0;
  s = valtype_simple(b);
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

static int buf_reserve(Buf *b, size_t extra) {
  size_t need, cap;
  char *p;
  if (b->oom)
    return 0;
  if (extra > SIZE_MAX - b->n - 1)
    goto oom;
  need = b->n + extra + 1;
  if (need <= b->cap)
    return 1;
  cap = b->cap ? b->cap : 256;
  while (cap < need) {
    if (cap > SIZE_MAX / 2) {
      cap = need;
      break;
    }
    cap *= 2;
  }
  p = realloc(b->s, cap);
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
  int need;
  if (b->oom)
    return;
  va_start(ap, fmt);
  need = vsnprintf(NULL, 0, fmt, ap);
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
  while (level--)
    bputs(b, "  ");
}

/* Names are module data and may contain anything: keep the s-expressions
   balanced and one line per instruction by replacing odd bytes. */
static void put_sanitized(Buf *b, const uint8_t *p, uint32_t n) {
  for (uint32_t i = 0; i < n && i < 128; i++) {
    unsigned char c = p[i];
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
        (c >= '0' && c <= '9') || c == '_' || c == '.' ||
        c == ':' || c == '/' || c == '-' || c == '@')
      bputc(b, (char)c);
    else
      bputc(b, '_');
  }
}

static void comment_func(Buf *b, const Module *m, uint32_t idx) {
  if (idx < m->n_import_funcs && m->import_func_names) {
    const WName *n = &m->import_func_names[idx];
    if (n->name_len) {
      bputs(b, " ;; ");
      put_sanitized(b, n->module, n->module_len);
      bputc(b, '.');
      put_sanitized(b, n->name, n->name_len);
      return;
    }
  }
  for (uint32_t i = 0; i < m->n_exports; i++)
    if (m->exports[i].kind == 0 && m->exports[i].index == idx &&
        m->exports[i].name_len) {
      bputs(b, " ;; ");
      put_sanitized(b, m->exports[i].name, m->exports[i].name_len);
      return;
    }
}

static void comment_global(Buf *b, const Module *m, uint32_t idx) {
  if (idx < m->n_import_globals && m->import_global_names) {
    const WName *n = &m->import_global_names[idx];
    if (n->name_len) {
      bputs(b, " ;; ");
      put_sanitized(b, n->module, n->module_len);
      bputc(b, '.');
      put_sanitized(b, n->name, n->name_len);
      return;
    }
  }
  for (uint32_t i = 0; i < m->n_exports; i++)
    if (m->exports[i].kind == 3 && m->exports[i].index == idx &&
        m->exports[i].name_len) {
      bputs(b, " ;; ");
      put_sanitized(b, m->exports[i].name, m->exports[i].name_len);
      return;
    }
}

/* ------------------------------------------------------------------ */
/* Module parsing                                                      */
/* ------------------------------------------------------------------ */

static int parse_import_section(Module *m) {
  Rd r;
  uint32_t n, nf = 0, ng = 0;
  r.p = m->import_sec;
  r.len = m->import_sec_len;
  r.pos = 0;
  if (!rd_u32(&r, &n) || n > (1u << 24))
    return 0;

  /* First pass: validate and count functions/globals. */
  for (uint32_t i = 0; i < n; i++) {
    uint8_t kind;
    if (!skip_name(&r) || !skip_name(&r) || !rd_byte(&r, &kind))
      return 0;
    switch (kind) {
    case 0: {
      uint32_t t;
      if (!rd_u32(&r, &t))
        return 0;
      nf++;
      break;
    }
    case 1:
      if (!skip_table_type(&r))
        return 0;
      break;
    case 2:
      if (!rd_limits(&r))
        return 0;
      break;
    case 3: {
      uint8_t vt, mut;
      if (!rd_byte(&r, &vt))
        return 0;
      if (vt == 0x63 || vt == 0x64) {
        int64_t ht;
        if (!rd_sleb(&r, 33, &ht))
          return 0;
      }
      if (!rd_byte(&r, &mut))
        return 0;
      ng++;
      break;
    }
    case 4: {
      uint8_t attr;
      uint32_t t;
      if (!rd_byte(&r, &attr) || !rd_u32(&r, &t))
        return 0;
      break;
    }
    default:
      return 0;
    }
  }
  if (r.pos != r.len)
    return 0;

  m->n_import_funcs = nf;
  m->n_import_globals = ng;
  if (nf) {
    m->import_func_names = calloc(nf, sizeof(WName));
    if (!m->import_func_names)
      return 0;
  }
  if (ng) {
    m->import_global_names = calloc(ng, sizeof(WName));
    if (!m->import_global_names)
      return 0;
  }

  /* Second pass: remember module/field names for funcs and globals. */
  r.pos = 0;
  if (!rd_u32(&r, &n))
    return 0;
  {
    uint32_t fi = 0, gi = 0;
    for (uint32_t i = 0; i < n; i++) {
      const uint8_t *mn, *fn;
      uint32_t mnl, fnl;
      uint8_t kind;
      if (!rd_name(&r, &mn, &mnl) || !rd_name(&r, &fn, &fnl) ||
          !rd_byte(&r, &kind))
        return 0;
      switch (kind) {
      case 0: {
        uint32_t t;
        if (!rd_u32(&r, &t))
          return 0;
        m->import_func_names[fi].module = mn;
        m->import_func_names[fi].module_len = mnl;
        m->import_func_names[fi].name = fn;
        m->import_func_names[fi].name_len = fnl;
        fi++;
        break;
      }
      case 1:
        if (!skip_table_type(&r))
          return 0;
        break;
      case 2:
        if (!rd_limits(&r))
          return 0;
        break;
      case 3: {
        uint8_t vt, mut;
        if (!rd_byte(&r, &vt))
          return 0;
        if (vt == 0x63 || vt == 0x64) {
          int64_t ht;
          if (!rd_sleb(&r, 33, &ht))
            return 0;
        }
        if (!rd_byte(&r, &mut))
          return 0;
        m->import_global_names[gi].module = mn;
        m->import_global_names[gi].module_len = mnl;
        m->import_global_names[gi].name = fn;
        m->import_global_names[gi].name_len = fnl;
        gi++;
        break;
      }
      case 4: {
        uint8_t attr;
        uint32_t t;
        if (!rd_byte(&r, &attr) || !rd_u32(&r, &t))
          return 0;
        break;
      }
      default:
        return 0;
      }
    }
  }
  return 1;
}

static int parse_export_section(Module *m) {
  Rd r;
  uint32_t n;
  r.p = m->export_sec;
  r.len = m->export_sec_len;
  r.pos = 0;
  if (!rd_u32(&r, &n) || n > (1u << 24))
    return 0;
  if (n) {
    m->exports = calloc(n, sizeof(WExport));
    if (!m->exports)
      return 0;
  }
  for (uint32_t i = 0; i < n; i++) {
    const uint8_t *nm;
    uint32_t nl;
    uint8_t kind;
    uint32_t idx;
    if (!rd_name(&r, &nm, &nl) || !rd_byte(&r, &kind) || !rd_u32(&r, &idx))
      return 0;
    m->exports[i].name = nm;
    m->exports[i].name_len = nl;
    m->exports[i].kind = kind;
    m->exports[i].index = idx;
  }
  m->n_exports = n;
  return r.pos == r.len;
}

static void free_module(Module *m) {
  free(m->import_func_names);
  free(m->import_global_names);
  free(m->exports);
  memset(m, 0, sizeof(*m));
}

static int parse_module(const uint8_t *module, size_t len, Module *m) {
  uint32_t ver;
  size_t pos;
  uint8_t seen[14];
  memset(m, 0, sizeof(*m));
  m->module = module;
  m->len = len;
  if (!module || len < 8)
    return 0;
  if (module[0] != 0 || module[1] != 'a' || module[2] != 's' ||
      module[3] != 'm')
    return 0;
  ver = (uint32_t)module[4] | (uint32_t)module[5] << 8 |
        (uint32_t)module[6] << 16 | (uint32_t)module[7] << 24;
  if (ver != 1)
    return 0;
  memset(seen, 0, sizeof seen);
  pos = 8;
  while (pos < len) {
    uint8_t id = module[pos++];
    Rd hdr;
    uint32_t sz;
    const uint8_t *sec;
    if (id > 13)
      goto fail;
    hdr.p = module;
    hdr.len = len;
    hdr.pos = pos;
    if (!rd_u32(&hdr, &sz) || sz > len - hdr.pos)
      goto fail;
    sec = module + hdr.pos;
    if (id != 0) {
      if (seen[id])
        goto fail;
      seen[id] = 1;
    }
    switch (id) {
    case 2:
      m->import_sec = sec;
      m->import_sec_len = sz;
      break;
    case 3:
      m->func_sec = sec;
      m->func_sec_len = sz;
      break;
    case 7:
      m->export_sec = sec;
      m->export_sec_len = sz;
      break;
    case 10:
      m->code_sec = sec;
      m->code_sec_len = sz;
      break;
    default:
      break;
    }
    pos = hdr.pos + sz;
  }

  if (m->import_sec && !parse_import_section(m))
    goto fail;

  if (m->func_sec) {
    Rd r;
    uint32_t n;
    r.p = m->func_sec;
    r.len = m->func_sec_len;
    r.pos = 0;
    if (!rd_u32(&r, &n) || n > (1u << 24))
      goto fail;
    for (uint32_t i = 0; i < n; i++) {
      uint32_t t;
      if (!rd_u32(&r, &t))
        goto fail;
    }
    if (r.pos != r.len)
      goto fail;
    m->n_defined_funcs = n;
  }

  if (m->code_sec) {
    Rd r;
    uint32_t n;
    r.p = m->code_sec;
    r.len = m->code_sec_len;
    r.pos = 0;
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
  return 1;

fail:
  free_module(m);
  return 0;
}

/* ------------------------------------------------------------------ */
/* Opcode tables                                                       */
/* ------------------------------------------------------------------ */

/* Every entry is one standard opcode; entries not listed are unknown. */
static const char *const OPS[256] = {
    [0x00] = "unreachable",   [0x01] = "nop",
    [0x02] = "block",         [0x03] = "loop",
    [0x04] = "if",            [0x05] = "else",
    [0x06] = "try",           [0x07] = "catch",
    [0x08] = "throw",         [0x09] = "rethrow",
    [0x0a] = "throw_ref",     [0x0b] = "end",
    [0x0c] = "br",            [0x0d] = "br_if",
    [0x0e] = "br_table",      [0x0f] = "return",
    [0x10] = "call",          [0x11] = "call_indirect",
    [0x12] = "return_call",   [0x13] = "return_call_indirect",
    [0x14] = "call_ref",      [0x15] = "return_call_ref",
    [0x18] = "delegate",      [0x19] = "catch_all",
    [0x1a] = "drop",          [0x1b] = "select",
    [0x1c] = "select",        [0x1f] = "try_table",
    [0x20] = "local.get",     [0x21] = "local.set",
    [0x22] = "local.tee",     [0x23] = "global.get",
    [0x24] = "global.set",    [0x25] = "table.get",
    [0x26] = "table.set",     [0x28] = "i32.load",
    [0x29] = "i64.load",      [0x2a] = "f32.load",
    [0x2b] = "f64.load",      [0x2c] = "i32.load8_s",
    [0x2d] = "i32.load8_u",   [0x2e] = "i32.load16_s",
    [0x2f] = "i32.load16_u",  [0x30] = "i64.load8_s",
    [0x31] = "i64.load8_u",   [0x32] = "i64.load16_s",
    [0x33] = "i64.load16_u",  [0x34] = "i64.load32_s",
    [0x35] = "i64.load32_u",  [0x36] = "i32.store",
    [0x37] = "i64.store",     [0x38] = "f32.store",
    [0x39] = "f64.store",     [0x3a] = "i32.store8",
    [0x3b] = "i32.store16",   [0x3c] = "i64.store8",
    [0x3d] = "i64.store16",   [0x3e] = "i64.store32",
    [0x3f] = "memory.size",   [0x40] = "memory.grow",
    [0x41] = "i32.const",     [0x42] = "i64.const",
    [0x43] = "f32.const",     [0x44] = "f64.const",
    [0x45] = "i32.eqz",       [0x46] = "i32.eq",
    [0x47] = "i32.ne",        [0x48] = "i32.lt_s",
    [0x49] = "i32.lt_u",      [0x4a] = "i32.gt_s",
    [0x4b] = "i32.gt_u",      [0x4c] = "i32.le_s",
    [0x4d] = "i32.le_u",      [0x4e] = "i32.ge_s",
    [0x4f] = "i32.ge_u",      [0x50] = "i64.eqz",
    [0x51] = "i64.eq",        [0x52] = "i64.ne",
    [0x53] = "i64.lt_s",      [0x54] = "i64.lt_u",
    [0x55] = "i64.gt_s",      [0x56] = "i64.gt_u",
    [0x57] = "i64.le_s",      [0x58] = "i64.le_u",
    [0x59] = "i64.ge_s",      [0x5a] = "i64.ge_u",
    [0x5b] = "f32.eq",        [0x5c] = "f32.ne",
    [0x5d] = "f32.lt",        [0x5e] = "f32.gt",
    [0x5f] = "f32.le",        [0x60] = "f32.ge",
    [0x61] = "f64.eq",        [0x62] = "f64.ne",
    [0x63] = "f64.lt",        [0x64] = "f64.gt",
    [0x65] = "f64.le",        [0x66] = "f64.ge",
    [0x67] = "i32.clz",       [0x68] = "i32.ctz",
    [0x69] = "i32.popcnt",    [0x6a] = "i32.add",
    [0x6b] = "i32.sub",       [0x6c] = "i32.mul",
    [0x6d] = "i32.div_s",     [0x6e] = "i32.div_u",
    [0x6f] = "i32.rem_s",     [0x70] = "i32.rem_u",
    [0x71] = "i32.and",       [0x72] = "i32.or",
    [0x73] = "i32.xor",       [0x74] = "i32.shl",
    [0x75] = "i32.shr_s",     [0x76] = "i32.shr_u",
    [0x77] = "i32.rotl",      [0x78] = "i32.rotr",
    [0x79] = "i64.clz",       [0x7a] = "i64.ctz",
    [0x7b] = "i64.popcnt",    [0x7c] = "i64.add",
    [0x7d] = "i64.sub",       [0x7e] = "i64.mul",
    [0x7f] = "i64.div_s",     [0x80] = "i64.div_u",
    [0x81] = "i64.rem_s",     [0x82] = "i64.rem_u",
    [0x83] = "i64.and",       [0x84] = "i64.or",
    [0x85] = "i64.xor",       [0x86] = "i64.shl",
    [0x87] = "i64.shr_s",     [0x88] = "i64.shr_u",
    [0x89] = "i64.rotl",      [0x8a] = "i64.rotr",
    [0x8b] = "f32.abs",       [0x8c] = "f32.neg",
    [0x8d] = "f32.ceil",      [0x8e] = "f32.floor",
    [0x8f] = "f32.trunc",     [0x90] = "f32.nearest",
    [0x91] = "f32.sqrt",      [0x92] = "f32.add",
    [0x93] = "f32.sub",       [0x94] = "f32.mul",
    [0x95] = "f32.div",       [0x96] = "f32.min",
    [0x97] = "f32.max",       [0x98] = "f32.copysign",
    [0x99] = "f64.abs",       [0x9a] = "f64.neg",
    [0x9b] = "f64.ceil",      [0x9c] = "f64.floor",
    [0x9d] = "f64.trunc",     [0x9e] = "f64.nearest",
    [0x9f] = "f64.sqrt",      [0xa0] = "f64.add",
    [0xa1] = "f64.sub",       [0xa2] = "f64.mul",
    [0xa3] = "f64.div",       [0xa4] = "f64.min",
    [0xa5] = "f64.max",       [0xa6] = "f64.copysign",
    [0xa7] = "i32.wrap_i64",  [0xa8] = "i32.trunc_f32_s",
    [0xa9] = "i32.trunc_f32_u", [0xaa] = "i32.trunc_f64_s",
    [0xab] = "i32.trunc_f64_u", [0xac] = "i64.extend_i32_s",
    [0xad] = "i64.extend_i32_u", [0xae] = "i64.trunc_f32_s",
    [0xaf] = "i64.trunc_f32_u", [0xb0] = "i64.trunc_f64_s",
    [0xb1] = "i64.trunc_f64_u", [0xb2] = "f32.convert_i32_s",
    [0xb3] = "f32.convert_i32_u", [0xb4] = "f32.convert_i64_s",
    [0xb5] = "f32.convert_i64_u", [0xb6] = "f32.demote_f64",
    [0xb7] = "f64.convert_i32_s", [0xb8] = "f64.convert_i32_u",
    [0xb9] = "f64.convert_i64_s", [0xba] = "f64.convert_i64_u",
    [0xbb] = "f64.promote_f32", [0xbc] = "i32.reinterpret_f32",
    [0xbd] = "i64.reinterpret_f64", [0xbe] = "f32.reinterpret_i32",
    [0xbf] = "f64.reinterpret_i64", [0xc0] = "i32.extend8_s",
    [0xc1] = "i32.extend16_s", [0xc2] = "i64.extend8_s",
    [0xc3] = "i64.extend16_s", [0xc4] = "i64.extend32_s",
    [0xd0] = "ref.null",      [0xd1] = "ref.is_null",
    [0xd2] = "ref.func",      [0xd3] = "ref.eq",
    [0xd4] = "ref.as_non_null", [0xd5] = "br_on_null",
    [0xd6] = "br_on_non_null",
};

static const char *const FC_OPS[18] = {
    [0x00] = "i32.trunc_sat_f32_s", [0x01] = "i32.trunc_sat_f32_u",
    [0x02] = "i32.trunc_sat_f64_s", [0x03] = "i32.trunc_sat_f64_u",
    [0x04] = "i64.trunc_sat_f32_s", [0x05] = "i64.trunc_sat_f32_u",
    [0x06] = "i64.trunc_sat_f64_s", [0x07] = "i64.trunc_sat_f64_u",
    [0x08] = "memory.init",         [0x09] = "data.drop",
    [0x0a] = "memory.copy",         [0x0b] = "memory.fill",
    [0x0c] = "table.init",          [0x0d] = "elem.drop",
    [0x0e] = "table.copy",          [0x0f] = "table.grow",
    [0x10] = "table.size",          [0x11] = "table.fill",
};

static const char *const SIMD_OPS[0x114] = {
    [0x00] = "v128.load",
    [0x01] = "v128.load8x8_s",
    [0x02] = "v128.load8x8_u",
    [0x03] = "v128.load16x4_s",
    [0x04] = "v128.load16x4_u",
    [0x05] = "v128.load32x2_s",
    [0x06] = "v128.load32x2_u",
    [0x07] = "v128.load8_splat",
    [0x08] = "v128.load16_splat",
    [0x09] = "v128.load32_splat",
    [0x0a] = "v128.load64_splat",
    [0x0b] = "v128.store",
    [0x0c] = "v128.const",
    [0x0d] = "i8x16.shuffle",
    [0x0e] = "i8x16.swizzle",
    [0x0f] = "i8x16.splat",
    [0x10] = "i16x8.splat",
    [0x11] = "i32x4.splat",
    [0x12] = "i64x2.splat",
    [0x13] = "f32x4.splat",
    [0x14] = "f64x2.splat",
    [0x15] = "i8x16.extract_lane_s",
    [0x16] = "i8x16.extract_lane_u",
    [0x17] = "i8x16.replace_lane",
    [0x18] = "i16x8.extract_lane_s",
    [0x19] = "i16x8.extract_lane_u",
    [0x1a] = "i16x8.replace_lane",
    [0x1b] = "i32x4.extract_lane",
    [0x1c] = "i32x4.replace_lane",
    [0x1d] = "i64x2.extract_lane",
    [0x1e] = "i64x2.replace_lane",
    [0x1f] = "f32x4.extract_lane",
    [0x20] = "f32x4.replace_lane",
    [0x21] = "f64x2.extract_lane",
    [0x22] = "f64x2.replace_lane",
    [0x23] = "i8x16.eq",
    [0x24] = "i8x16.ne",
    [0x25] = "i8x16.lt_s",
    [0x26] = "i8x16.lt_u",
    [0x27] = "i8x16.gt_s",
    [0x28] = "i8x16.gt_u",
    [0x29] = "i8x16.le_s",
    [0x2a] = "i8x16.le_u",
    [0x2b] = "i8x16.ge_s",
    [0x2c] = "i8x16.ge_u",
    [0x2d] = "i16x8.eq",
    [0x2e] = "i16x8.ne",
    [0x2f] = "i16x8.lt_s",
    [0x30] = "i16x8.lt_u",
    [0x31] = "i16x8.gt_s",
    [0x32] = "i16x8.gt_u",
    [0x33] = "i16x8.le_s",
    [0x34] = "i16x8.le_u",
    [0x35] = "i16x8.ge_s",
    [0x36] = "i16x8.ge_u",
    [0x37] = "i32x4.eq",
    [0x38] = "i32x4.ne",
    [0x39] = "i32x4.lt_s",
    [0x3a] = "i32x4.lt_u",
    [0x3b] = "i32x4.gt_s",
    [0x3c] = "i32x4.gt_u",
    [0x3d] = "i32x4.le_s",
    [0x3e] = "i32x4.le_u",
    [0x3f] = "i32x4.ge_s",
    [0x40] = "i32x4.ge_u",
    [0x41] = "f32x4.eq",
    [0x42] = "f32x4.ne",
    [0x43] = "f32x4.lt",
    [0x44] = "f32x4.gt",
    [0x45] = "f32x4.le",
    [0x46] = "f32x4.ge",
    [0x47] = "f64x2.eq",
    [0x48] = "f64x2.ne",
    [0x49] = "f64x2.lt",
    [0x4a] = "f64x2.gt",
    [0x4b] = "f64x2.le",
    [0x4c] = "f64x2.ge",
    [0x4d] = "v128.not",
    [0x4e] = "v128.and",
    [0x4f] = "v128.andnot",
    [0x50] = "v128.or",
    [0x51] = "v128.xor",
    [0x52] = "v128.bitselect",
    [0x53] = "v128.any_true",
    [0x54] = "v128.load8_lane",
    [0x55] = "v128.load16_lane",
    [0x56] = "v128.load32_lane",
    [0x57] = "v128.load64_lane",
    [0x58] = "v128.store8_lane",
    [0x59] = "v128.store16_lane",
    [0x5a] = "v128.store32_lane",
    [0x5b] = "v128.store64_lane",
    [0x5c] = "v128.load32_zero",
    [0x5d] = "v128.load64_zero",
    [0x5e] = "f32x4.demote_f64x2_zero",
    [0x5f] = "f64x2.promote_low_f32x4",
    [0x60] = "i8x16.abs",
    [0x61] = "i8x16.neg",
    [0x62] = "i8x16.popcnt",
    [0x63] = "i8x16.all_true",
    [0x64] = "i8x16.bitmask",
    [0x65] = "i8x16.narrow_i16x8_s",
    [0x66] = "i8x16.narrow_i16x8_u",
    [0x67] = "f32x4.ceil",
    [0x68] = "f32x4.floor",
    [0x69] = "f32x4.trunc",
    [0x6a] = "f32x4.nearest",
    [0x6b] = "i8x16.shl",
    [0x6c] = "i8x16.shr_s",
    [0x6d] = "i8x16.shr_u",
    [0x6e] = "i8x16.add",
    [0x6f] = "i8x16.add_sat_s",
    [0x70] = "i8x16.add_sat_u",
    [0x71] = "i8x16.sub",
    [0x72] = "i8x16.sub_sat_s",
    [0x73] = "i8x16.sub_sat_u",
    [0x74] = "f64x2.ceil",
    [0x75] = "f64x2.floor",
    [0x76] = "i8x16.min_s",
    [0x77] = "i8x16.min_u",
    [0x78] = "i8x16.max_s",
    [0x79] = "i8x16.max_u",
    [0x7a] = "f64x2.trunc",
    [0x7b] = "i8x16.avgr_u",
    [0x7c] = "i16x8.extadd_pairwise_i8x16_s",
    [0x7d] = "i16x8.extadd_pairwise_i8x16_u",
    [0x7e] = "i32x4.extadd_pairwise_i16x8_s",
    [0x7f] = "i32x4.extadd_pairwise_i16x8_u",
    [0x80] = "i16x8.abs",
    [0x81] = "i16x8.neg",
    [0x82] = "i16x8.q15mulr_sat_s",
    [0x83] = "i16x8.all_true",
    [0x84] = "i16x8.bitmask",
    [0x85] = "i16x8.narrow_i32x4_s",
    [0x86] = "i16x8.narrow_i32x4_u",
    [0x87] = "i16x8.extend_low_i8x16_s",
    [0x88] = "i16x8.extend_high_i8x16_s",
    [0x89] = "i16x8.extend_low_i8x16_u",
    [0x8a] = "i16x8.extend_high_i8x16_u",
    [0x8b] = "i16x8.shl",
    [0x8c] = "i16x8.shr_s",
    [0x8d] = "i16x8.shr_u",
    [0x8e] = "i16x8.add",
    [0x8f] = "i16x8.add_sat_s",
    [0x90] = "i16x8.add_sat_u",
    [0x91] = "i16x8.sub",
    [0x92] = "i16x8.sub_sat_s",
    [0x93] = "i16x8.sub_sat_u",
    [0x94] = "f64x2.nearest",
    [0x95] = "i16x8.mul",
    [0x96] = "i16x8.min_s",
    [0x97] = "i16x8.min_u",
    [0x98] = "i16x8.max_s",
    [0x99] = "i16x8.max_u",
    [0x9b] = "i16x8.avgr_u",
    [0x9c] = "i16x8.extmul_low_i8x16_s",
    [0x9d] = "i16x8.extmul_high_i8x16_s",
    [0x9e] = "i16x8.extmul_low_i8x16_u",
    [0x9f] = "i16x8.extmul_high_i8x16_u",
    [0xa0] = "i32x4.abs",
    [0xa1] = "i32x4.neg",
    [0xa3] = "i32x4.all_true",
    [0xa4] = "i32x4.bitmask",
    [0xa7] = "i32x4.extend_low_i16x8_s",
    [0xa8] = "i32x4.extend_high_i16x8_s",
    [0xa9] = "i32x4.extend_low_i16x8_u",
    [0xaa] = "i32x4.extend_high_i16x8_u",
    [0xab] = "i32x4.shl",
    [0xac] = "i32x4.shr_s",
    [0xad] = "i32x4.shr_u",
    [0xae] = "i32x4.add",
    [0xb1] = "i32x4.sub",
    [0xb5] = "i32x4.mul",
    [0xb6] = "i32x4.min_s",
    [0xb7] = "i32x4.min_u",
    [0xb8] = "i32x4.max_s",
    [0xb9] = "i32x4.max_u",
    [0xba] = "i32x4.dot_i16x8_s",
    [0xbc] = "i32x4.extmul_low_i16x8_s",
    [0xbd] = "i32x4.extmul_high_i16x8_s",
    [0xbe] = "i32x4.extmul_low_i16x8_u",
    [0xbf] = "i32x4.extmul_high_i16x8_u",
    [0xc0] = "i64x2.abs",
    [0xc1] = "i64x2.neg",
    [0xc3] = "i64x2.all_true",
    [0xc4] = "i64x2.bitmask",
    [0xc7] = "i64x2.extend_low_i32x4_s",
    [0xc8] = "i64x2.extend_high_i32x4_s",
    [0xc9] = "i64x2.extend_low_i32x4_u",
    [0xca] = "i64x2.extend_high_i32x4_u",
    [0xcb] = "i64x2.shl",
    [0xcc] = "i64x2.shr_s",
    [0xcd] = "i64x2.shr_u",
    [0xce] = "i64x2.add",
    [0xd1] = "i64x2.sub",
    [0xd5] = "i64x2.mul",
    [0xd6] = "i64x2.eq",
    [0xd7] = "i64x2.ne",
    [0xd8] = "i64x2.lt_s",
    [0xd9] = "i64x2.gt_s",
    [0xda] = "i64x2.le_s",
    [0xdb] = "i64x2.ge_s",
    [0xdc] = "i64x2.extmul_low_i32x4_s",
    [0xdd] = "i64x2.extmul_high_i32x4_s",
    [0xde] = "i64x2.extmul_low_i32x4_u",
    [0xdf] = "i64x2.extmul_high_i32x4_u",
    [0xe0] = "f32x4.abs",
    [0xe1] = "f32x4.neg",
    [0xe3] = "f32x4.sqrt",
    [0xe4] = "f32x4.add",
    [0xe5] = "f32x4.sub",
    [0xe6] = "f32x4.mul",
    [0xe7] = "f32x4.div",
    [0xe8] = "f32x4.min",
    [0xe9] = "f32x4.max",
    [0xea] = "f32x4.pmin",
    [0xeb] = "f32x4.pmax",
    [0xec] = "f64x2.abs",
    [0xed] = "f64x2.neg",
    [0xef] = "f64x2.sqrt",
    [0xf0] = "f64x2.add",
    [0xf1] = "f64x2.sub",
    [0xf2] = "f64x2.mul",
    [0xf3] = "f64x2.div",
    [0xf4] = "f64x2.min",
    [0xf5] = "f64x2.max",
    [0xf6] = "f64x2.pmin",
    [0xf7] = "f64x2.pmax",
    [0xf8] = "i32x4.trunc_sat_f32x4_s",
    [0xf9] = "i32x4.trunc_sat_f32x4_u",
    [0xfa] = "f32x4.convert_i32x4_s",
    [0xfb] = "f32x4.convert_i32x4_u",
    [0xfc] = "i32x4.trunc_sat_f64x2_s_zero",
    [0xfd] = "i32x4.trunc_sat_f64x2_u_zero",
    [0xfe] = "f64x2.convert_low_i32x4_s",
    [0xff] = "f64x2.convert_low_i32x4_u",
    [0x100] = "i8x16.relaxed_swizzle",
    [0x101] = "i32x4.relaxed_trunc_f32x4_s",
    [0x102] = "i32x4.relaxed_trunc_f32x4_u",
    [0x103] = "i32x4.relaxed_trunc_f64x2_s_zero",
    [0x104] = "i32x4.relaxed_trunc_f64x2_u_zero",
    [0x105] = "f32x4.relaxed_madd",
    [0x106] = "f32x4.relaxed_nmadd",
    [0x107] = "f64x2.relaxed_madd",
    [0x108] = "f64x2.relaxed_nmadd",
    [0x109] = "i8x16.relaxed_laneselect",
    [0x10a] = "i16x8.relaxed_laneselect",
    [0x10b] = "i32x4.relaxed_laneselect",
    [0x10c] = "i64x2.relaxed_laneselect",
    [0x10d] = "f32x4.relaxed_min",
    [0x10e] = "f32x4.relaxed_max",
    [0x10f] = "f64x2.relaxed_min",
    [0x110] = "f64x2.relaxed_max",
    [0x111] = "i16x8.relaxed_q15mulr_s",
    [0x112] = "i16x8.relaxed_dot_i8x16_i7x16_s",
    [0x113] = "i32x4.relaxed_dot_i8x16_i7x16_add_s",
};

#define ATOMIC_WIDTHS(op, suffix) \
  "i32.atomic." op, "i64.atomic." op, "i32.atomic." op "8" suffix, \
      "i32.atomic." op "16" suffix, "i64.atomic." op "8" suffix, \
      "i64.atomic." op "16" suffix, "i64.atomic." op "32" suffix
#define ATOMIC_RMW(op) \
  "i32.atomic.rmw." op, "i64.atomic.rmw." op, "i32.atomic.rmw8." op "_u", \
      "i32.atomic.rmw16." op "_u", "i64.atomic.rmw8." op "_u", \
      "i64.atomic.rmw16." op "_u", "i64.atomic.rmw32." op "_u"
static const char *const ATOMIC_OPS[] = {
    [0x00] = "memory.atomic.notify",
    [0x01] = "memory.atomic.wait32",
    [0x02] = "memory.atomic.wait64",
    [0x03] = "atomic.fence",
    [0x10] = ATOMIC_WIDTHS("load", "_u"),
    [0x17] = ATOMIC_WIDTHS("store", ""),
    [0x1e] = ATOMIC_RMW("add"),
    [0x25] = ATOMIC_RMW("sub"),
    [0x2c] = ATOMIC_RMW("and"),
    [0x33] = ATOMIC_RMW("or"),
    [0x3a] = ATOMIC_RMW("xor"),
    [0x41] = ATOMIC_RMW("xchg"),
    [0x48] = ATOMIC_RMW("cmpxchg"),
};
#undef ATOMIC_RMW
#undef ATOMIC_WIDTHS

/* ------------------------------------------------------------------ */
/* Instruction decoding                                                */
/* ------------------------------------------------------------------ */

static int read_blocktype(Rd *r, char *out, size_t n) {
  uint8_t b;
  int64_t v;
  if (r->pos >= r->len)
    return 0;
  b = r->p[r->pos];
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
    return 1;
  }
  if (!rd_sleb(r, 33, &v))
    return 0;
  if (v < 0)
    return 0;
  snprintf(out, n, "(type %lld)", (long long)v);
  return 1;
}

/* Multi-memory memarg: bit 0x40 in align selects an explicit memory index,
   stored between align and offset. */
static int read_memarg(Rd *r, uint32_t *align, uint64_t *offset,
                       uint32_t *mem, int *has_mem) {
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

static void put_memarg(Buf *b, uint32_t align, uint64_t offset, uint32_t mem,
                       int has_mem) {
  unsigned long long bytes = align < 63 ? (1ULL << align) : 0;
  bprintf(b, " align=%llu offset=%" PRIu64, bytes, offset);
  if (has_mem)
    bprintf(b, " index=%u", mem);
}

static void put_f32(Buf *b, uint32_t bits) {
  uint32_t e = bits & 0x7f800000u;
  uint32_t m = bits & 0x007fffffu;
  float f;
  if (e == 0x7f800000u) {
    bputs(b, m ? "nan" : (bits >> 31 ? "-inf" : "inf"));
    return;
  }
  memcpy(&f, &bits, sizeof f);
  bprintf(b, "%.9g", (double)f);
}

static void put_f64(Buf *b, uint64_t bits) {
  uint64_t e = bits & 0x7ff0000000000000ULL;
  uint64_t m = bits & 0x000fffffffffffffULL;
  double d;
  if (e == 0x7ff0000000000000ULL) {
    bputs(b, m ? "nan" : (bits >> 63 ? "-inf" : "inf"));
    return;
  }
  memcpy(&d, &bits, sizeof d);
  bprintf(b, "%.17g", d);
}

static void stop_unknown(Buf *b, unsigned *level, const char *what) {
  bprintf(b, "(unknown %s)\n", what);
  while (*level) {
    (*level)--;
    emit_indent(b, *level);
    bputs(b, "(end)\n");
  }
}

static char *disas_body(const Module *m, uint32_t func_index,
                        const uint8_t *body, size_t body_len) {
  Rd r;
  Buf b;
  uint32_t n_groups;
  unsigned level = 1;
  int terminated = 0;

  memset(&b, 0, sizeof b);
  r.p = body;
  r.len = body_len;
  r.pos = 0;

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

  for (;;) {
    uint8_t op;
    if (r.pos >= r.len)
      break;
    if (!rd_byte(&r, &op))
      goto bad;

    if (op == 0x0b) { /* end */
      if (!level)
        goto bad;
      level--;
      emit_indent(&b, level);
      bputs(&b, "(end)\n");
      if (!level) {
        terminated = r.pos == r.len;
        break;
      }
      continue;
    }
    if (op == 0x05 || op == 0x19) { /* else / catch_all align with opener */
      if (!level)
        goto bad;
      emit_indent(&b, level - 1);
      bprintf(&b, "(%s)\n", OPS[op]);
      continue;
    }
    if (op == 0x07) { /* legacy catch tag */
      uint32_t tag;
      if (!level || !rd_u32(&r, &tag))
        goto bad;
      emit_indent(&b, level - 1);
      bprintf(&b, "(catch tag=%u)\n", tag);
      continue;
    }
    if (op == 0x18) { /* legacy delegate closes the try body */
      uint32_t label;
      if (!level || !rd_u32(&r, &label))
        goto bad;
      emit_indent(&b, level - 1);
      bprintf(&b, "(delegate %u)\n", label);
      level--;
      continue;
    }

    emit_indent(&b, level);
    switch (op) {
    case 0x02: /* block */
    case 0x03: /* loop */
    case 0x04: /* if */
    case 0x06: /* try */
    {
      char bt[96];
      if (!read_blocktype(&r, bt, sizeof bt))
        goto bad;
      if (bt[0])
        bprintf(&b, "(%s %s)\n", OPS[op], bt);
      else
        bprintf(&b, "(%s)\n", OPS[op]);
      level++;
      break;
    }
    case 0x08: { /* throw */
      uint32_t tag;
      if (!rd_u32(&r, &tag))
        goto bad;
      bprintf(&b, "(throw tag=%u)\n", tag);
      break;
    }
    case 0x09: { /* rethrow */
      uint32_t label;
      if (!rd_u32(&r, &label))
        goto bad;
      bprintf(&b, "(rethrow %u)\n", label);
      break;
    }
    case 0x0c:
    case 0x0d: { /* br / br_if */
      uint32_t label;
      if (!rd_u32(&r, &label))
        goto bad;
      bprintf(&b, "(%s %u)\n", OPS[op], label);
      break;
    }
    case 0x0e: { /* br_table */
      uint32_t n, label;
      if (!rd_u32(&r, &n))
        goto bad;
      bputs(&b, "(br_table");
      for (uint32_t i = 0; i < n; i++) {
        if (!rd_u32(&r, &label))
          goto bad;
        bprintf(&b, " %u", label);
      }
      if (!rd_u32(&r, &label))
        goto bad;
      bprintf(&b, " %u)\n", label);
      break;
    }
    case 0x10:
    case 0x12: { /* call / return_call */
      uint32_t idx;
      if (!rd_u32(&r, &idx))
        goto bad;
      bprintf(&b, "(%s %u)", OPS[op], idx);
      comment_func(&b, m, idx);
      bputc(&b, '\n');
      break;
    }
    case 0x11:
    case 0x13: { /* call_indirect / return_call_indirect */
      uint32_t type, table;
      if (!rd_u32(&r, &type) || !rd_u32(&r, &table))
        goto bad;
      bprintf(&b, "(%s type=%u index=%u)\n", OPS[op], type, table);
      break;
    }
    case 0x14:
    case 0x15: { /* call_ref / return_call_ref */
      uint32_t type;
      if (!rd_u32(&r, &type))
        goto bad;
      bprintf(&b, "(%s type=%u)\n", OPS[op], type);
      break;
    }
    case 0x1c: { /* select with result types */
      uint32_t n;
      if (!rd_u32(&r, &n))
        goto bad;
      bputs(&b, "(select");
      if (n) {
        bputs(&b, " (result");
        for (uint32_t i = 0; i < n; i++) {
          char vt[64];
          if (!read_valtype(&r, vt, sizeof vt))
            goto bad;
          bprintf(&b, " %s", vt);
        }
        bputc(&b, ')');
      }
      bputs(&b, ")\n");
      break;
    }
    case 0x1f: { /* try_table + catch vector */
      char bt[96];
      uint32_t n;
      if (!read_blocktype(&r, bt, sizeof bt) || !rd_u32(&r, &n))
        goto bad;
      if (bt[0])
        bprintf(&b, "(try_table %s)\n", bt);
      else
        bputs(&b, "(try_table)\n");
      level++;
      for (uint32_t i = 0; i < n; i++) {
        uint8_t kind;
        if (!rd_byte(&r, &kind))
          goto bad;
        emit_indent(&b, level);
        if (kind == 0x00 || kind == 0x01) {
          uint32_t tag, label;
          if (!rd_u32(&r, &tag) || !rd_u32(&r, &label))
            goto bad;
          bprintf(&b, "(%s tag=%u br=%u)\n",
                  kind ? "catch_ref" : "catch", tag, label);
        } else if (kind == 0x02 || kind == 0x03) {
          uint32_t label;
          if (!rd_u32(&r, &label))
            goto bad;
          bprintf(&b, "(%s br=%u)\n",
                  kind == 0x03 ? "catch_all_ref" : "catch_all", label);
        } else {
          goto bad;
        }
      }
      break;
    }
    case 0x20:
    case 0x21:
    case 0x22: { /* local.* */
      uint32_t idx;
      if (!rd_u32(&r, &idx))
        goto bad;
      bprintf(&b, "(%s %u)\n", OPS[op], idx);
      break;
    }
    case 0x23:
    case 0x24: { /* global.* */
      uint32_t idx;
      if (!rd_u32(&r, &idx))
        goto bad;
      bprintf(&b, "(%s %u)", OPS[op], idx);
      comment_global(&b, m, idx);
      bputc(&b, '\n');
      break;
    }
    case 0x25:
    case 0x26: { /* table.get / table.set */
      uint32_t idx;
      if (!rd_u32(&r, &idx))
        goto bad;
      bprintf(&b, "(%s index=%u)\n", OPS[op], idx);
      break;
    }
    case 0x28:
    case 0x29:
    case 0x2a:
    case 0x2b:
    case 0x2c:
    case 0x2d:
    case 0x2e:
    case 0x2f:
    case 0x30:
    case 0x31:
    case 0x32:
    case 0x33:
    case 0x34:
    case 0x35:
    case 0x36:
    case 0x37:
    case 0x38:
    case 0x39:
    case 0x3a:
    case 0x3b:
    case 0x3c:
    case 0x3d:
    case 0x3e: {
      uint32_t align, mem;
      uint64_t offset;
      int has_mem;
      if (!read_memarg(&r, &align, &offset, &mem, &has_mem))
        goto bad;
      bprintf(&b, "(%s", OPS[op]);
      put_memarg(&b, align, offset, mem, has_mem);
      bputs(&b, ")\n");
      break;
    }
    case 0x3f:
    case 0x40: { /* memory.size / memory.grow */
      uint32_t idx;
      if (!rd_u32(&r, &idx))
        goto bad;
      bprintf(&b, "(%s index=%u)\n", OPS[op], idx);
      break;
    }
    case 0x41: { /* i32.const */
      int64_t v;
      if (!rd_sleb(&r, 32, &v))
        goto bad;
      bprintf(&b, "(i32.const %d)\n", (int)(int32_t)v);
      break;
    }
    case 0x42: { /* i64.const */
      int64_t v;
      if (!rd_sleb(&r, 64, &v))
        goto bad;
      bprintf(&b, "(i64.const %lld)\n", (long long)v);
      break;
    }
    case 0x43: { /* f32.const */
      uint32_t bits;
      if (!rd_u32le(&r, &bits))
        goto bad;
      bputs(&b, "(f32.const ");
      put_f32(&b, bits);
      bputs(&b, ")\n");
      break;
    }
    case 0x44: { /* f64.const */
      uint64_t bits;
      if (!rd_u64le(&r, &bits))
        goto bad;
      bputs(&b, "(f64.const ");
      put_f64(&b, bits);
      bputs(&b, ")\n");
      break;
    }
    case 0xd0: { /* ref.null */
      char ht[64];
      if (!read_heaptype(&r, ht, sizeof ht))
        goto bad;
      bprintf(&b, "(ref.null %s)\n", ht);
      break;
    }
    case 0xd2: { /* ref.func */
      uint32_t idx;
      if (!rd_u32(&r, &idx))
        goto bad;
      bprintf(&b, "(ref.func %u)", idx);
      comment_func(&b, m, idx);
      bputc(&b, '\n');
      break;
    }
    case 0xd5:
    case 0xd6: { /* br_on_null / br_on_non_null */
      uint32_t label;
      if (!rd_u32(&r, &label))
        goto bad;
      bprintf(&b, "(%s %u)\n", OPS[op], label);
      break;
    }
    case 0xfc: { /* prefixed numeric/bulk-memory/table ops */
      uint32_t sub;
      if (!rd_u32(&r, &sub))
        goto bad;
      if (sub < 8) {
        bprintf(&b, "(%s)\n", FC_OPS[sub]);
      } else if (sub == 0x08) { /* memory.init data mem */
        uint32_t data, mem;
        if (!rd_u32(&r, &data) || !rd_u32(&r, &mem))
          goto bad;
        bprintf(&b, "(memory.init data=%u index=%u)\n", data, mem);
      } else if (sub == 0x09) { /* data.drop */
        uint32_t data;
        if (!rd_u32(&r, &data))
          goto bad;
        bprintf(&b, "(data.drop index=%u)\n", data);
      } else if (sub == 0x0a) { /* memory.copy dst src */
        uint32_t dst, src;
        if (!rd_u32(&r, &dst) || !rd_u32(&r, &src))
          goto bad;
        bprintf(&b, "(memory.copy index=%u index=%u)\n", dst, src);
      } else if (sub == 0x0b) { /* memory.fill */
        uint32_t mem;
        if (!rd_u32(&r, &mem))
          goto bad;
        bprintf(&b, "(memory.fill index=%u)\n", mem);
      } else if (sub == 0x0c) { /* table.init elem table */
        uint32_t elem, table;
        if (!rd_u32(&r, &elem) || !rd_u32(&r, &table))
          goto bad;
        bprintf(&b, "(table.init elem=%u index=%u)\n", elem, table);
      } else if (sub == 0x0d) { /* elem.drop */
        uint32_t elem;
        if (!rd_u32(&r, &elem))
          goto bad;
        bprintf(&b, "(elem.drop index=%u)\n", elem);
      } else if (sub == 0x0e) { /* table.copy dst src */
        uint32_t dst, src;
        if (!rd_u32(&r, &dst) || !rd_u32(&r, &src))
          goto bad;
        bprintf(&b, "(table.copy index=%u index=%u)\n", dst, src);
      } else if (sub >= 0x0f && sub <= 0x11) { /* table.grow/size/fill */
        uint32_t table;
        if (!rd_u32(&r, &table))
          goto bad;
        bprintf(&b, "(%s index=%u)\n", FC_OPS[sub], table);
      } else {
        char what[32];
        snprintf(what, sizeof what, "0xfc 0x%x", sub);
        stop_unknown(&b, &level, what);
        terminated = 2;
        goto out;
      }
      break;
    }
    case 0xfd: { /* SIMD */
      uint32_t sub;
      const char *nm;
      if (!rd_u32(&r, &sub))
        goto bad;
      nm = sub < sizeof SIMD_OPS / sizeof *SIMD_OPS ? SIMD_OPS[sub] : NULL;
      if (!nm) {
        char what[32];
        snprintf(what, sizeof what, "0xfd 0x%x", sub);
        stop_unknown(&b, &level, what);
        terminated = 2;
        goto out;
      }
      if (sub <= 0x0b || sub == 0x5c || sub == 0x5d) {
        uint32_t align, mem;
        uint64_t offset;
        int has_mem;
        if (!read_memarg(&r, &align, &offset, &mem, &has_mem))
          goto bad;
        bprintf(&b, "(%s", nm);
        put_memarg(&b, align, offset, mem, has_mem);
        bputs(&b, ")\n");
      } else if (sub == 0x0c) { /* v128.const */
        const uint8_t *p;
        if (!rd_bytes(&r, &p, 16))
          goto bad;
        bputs(&b, "(v128.const i32x4");
        for (unsigned i = 0; i < 4; i++) {
          uint32_t v = (uint32_t)p[4 * i] | (uint32_t)p[4 * i + 1] << 8 |
                       (uint32_t)p[4 * i + 2] << 16 |
                       (uint32_t)p[4 * i + 3] << 24;
          bprintf(&b, " 0x%08x", v);
        }
        bputs(&b, ")\n");
      } else if (sub == 0x0d) { /* i8x16.shuffle */
        const uint8_t *p;
        if (!rd_bytes(&r, &p, 16))
          goto bad;
        bputs(&b, "(i8x16.shuffle");
        for (unsigned i = 0; i < 16; i++)
          bprintf(&b, " %u", p[i]);
        bputs(&b, ")\n");
      } else if (sub >= 0x15 && sub <= 0x22) { /* lane immediate */
        uint8_t lane;
        if (!rd_byte(&r, &lane))
          goto bad;
        bprintf(&b, "(%s %u)\n", nm, lane);
      } else if (sub >= 0x54 && sub <= 0x5b) { /* memarg + lane */
        uint32_t align, mem;
        uint64_t offset;
        int has_mem;
        uint8_t lane;
        if (!read_memarg(&r, &align, &offset, &mem, &has_mem) ||
            !rd_byte(&r, &lane))
          goto bad;
        bprintf(&b, "(%s", nm);
        put_memarg(&b, align, offset, mem, has_mem);
        bprintf(&b, " lane=%u)\n", lane);
      } else {
        bprintf(&b, "(%s)\n", nm);
      }
      break;
    }
    case 0xfe: { /* threads */
      uint32_t sub;
      if (!rd_u32(&r, &sub))
        goto bad;
      const char *nm = sub < sizeof ATOMIC_OPS / sizeof *ATOMIC_OPS
                           ? ATOMIC_OPS[sub] : NULL;
      if (!nm) {
        char what[32];
        snprintf(what, sizeof what, "0xfe 0x%x", sub);
        stop_unknown(&b, &level, what);
        terminated = 2;
        goto out;
      }
      bprintf(&b, "(%s", nm);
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
        put_memarg(&b, align, offset, mem, has_mem);
      }
      bputs(&b, ")\n");
      break;
    }
    default: {
      const char *nm = OPS[op];
      if (!nm) {
        char what[16];
        snprintf(what, sizeof what, "0x%02x", op);
        stop_unknown(&b, &level, what);
        terminated = 2;
        goto out;
      }
      bprintf(&b, "(%s)\n", nm);
      break;
    }
    }
  }

out:
  if (!terminated)
    goto bad;
  bputs(&b, ")\n");
  if (b.oom)
    goto bad;
  return b.s;

bad:
  free(b.s);
  return NULL;
}

/* ------------------------------------------------------------------ */
/* Public API                                                          */
/* ------------------------------------------------------------------ */

static int get_body(const Module *m, uint32_t func_index, const uint8_t **body,
                    size_t *body_len) {
  Rd r;
  uint32_t n, d;
  if (func_index < m->n_import_funcs || !m->code_sec)
    return 0;
  d = func_index - m->n_import_funcs;
  if (d >= m->n_defined_funcs)
    return 0;
  r.p = m->code_sec;
  r.len = m->code_sec_len;
  r.pos = 0;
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

static char *disas_fn(const unsigned char *module, size_t len,
                      unsigned index, int by_ordinal) {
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

int AiwnWasmImportFuncCount(const unsigned char *module, size_t len) {
  Module m;
  uint32_t n;
  if (!parse_module(module, len, &m))
    return -1;
  n = m.n_import_funcs;
  free_module(&m);
  if (n > INT_MAX)
    return -1;
  return (int)n;
}

int AiwnWasmFuncCount(const unsigned char *module, size_t len) {
  Module m;
  uint32_t n;
  if (!parse_module(module, len, &m))
    return -1;
  n = m.n_defined_funcs;
  free_module(&m);
  if (n > INT_MAX)
    return -1;
  return (int)n;
}

const char *AiwnWasmExportNameOf(const unsigned char *module, size_t len,
                                 unsigned func_index) {
  static _Thread_local char name[256];
  Module m;
  uint32_t i;
  if (!parse_module(module, len, &m))
    return NULL;
  for (i = 0; i < m.n_exports; i++) {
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
