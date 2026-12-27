// DolNet/DolDocHtml.HC -- Pure-HolyC RGBA PNG Sprite Encoder & HTML5 DolDoc Engine
// Converts any TempleOS/Aiwnios CDoc (in-memory or on-disk .DD/.HC/.HH) and its
// embedded 2D/3D sprites into self-contained, alpha-transparent HTML5 + CSS3
// with zero temporary files, interactive <details> trees, CSS blink, VGA palette,
// theme switcher (Classic TempleOS / Dark Terminal), and HolyC syntax highlighting.

#ifndef DOLNET_DOLDOC_HTML_HC
#define DOLNET_DOLDOC_HTML_HC

#include "/DolNet/Crypto.HC"

// Standard TempleOS 16-color VGA palette fallback (used when running headless)
U32 g_tos_vga_rgb[16] = {
  0x000000, 0x0000AA, 0x00AA00, 0x00AAAA,
  0xAA0000, 0xAA00AA, 0xAA5500, 0xAAAAAA,
  0x555555, 0x5555FF, 0x55FF55, 0x55FFFF,
  0xFF5555, 0xFF55FF, 0xFFFF55, 0xFFFFFF
};

// Full CP437 0x80..0xFF -> UTF-8 lookup table (128 strings)
U8 *g_cp437_utf8[128] = {
  "\xC3\x87","\xC3\xBC","\xC3\xA9","\xC3\xA2","\xC3\xA4","\xC3\xA0","\xC3\xA5","\xC3\xA7",
  "\xC3\xAA","\xC3\xAB","\xC3\xA8","\xC3\xAF","\xC3\xAE","\xC3\xAC","\xC3\x84","\xC3\x85",
  "\xC3\x89","\xC3\xA6","\xC3\x86","\xC3\xB4","\xC3\xB6","\xC3\xB2","\xC3\xBB","\xC3\xB9",
  "\xC3\xBF","\xC3\x96","\xC3\x9C","\xC2\xA2","\xC2\xA3","\xC2\xA5","\xE2\x82\xA7","\xC6\x92",
  "\xC3\xA1","\xC3\xAD","\xC3\xB3","\xC3\xBA","\xC3\xB1","\xC3\x91","\xC2\xAA","\xC2\xBA",
  "\xC2\xBF","\xE2\x8C\x90","\xC2\xAC","\xC2\xBD","\xC2\xBC","\xC2\xA1","\xC2\xAB","\xC2\xBB",
  "\xE2\x96\x91","\xE2\x96\x92","\xE2\x96\x93","\xE2\x94\x82","\xE2\x94\xA4","\xE2\x95\xA1","\xE2\x95\xA2","\xE2\x95\x96",
  "\xE2\x95\x95","\xE2\x95\xA3","\xE2\x95\x91","\xE2\x95\x97","\xE2\x95\x9D","\xE2\x95\x9C","\xE2\x95\x9B","\xE2\x94\x90",
  "\xE2\x94\x94","\xE2\x94\xB4","\xE2\x94\xAC","\xE2\x94\x9C","\xE2\x94\x80","\xE2\x94\xBC","\xE2\x95\x9E","\xE2\x95\x9F",
  "\xE2\x95\x9A","\xE2\x95\x94","\xE2\x95\xA9","\xE2\x95\xA6","\xE2\x95\xA0","\xE2\x95\x90","\xE2\x95\xAC","\xE2\x95\xA7",
  "\xE2\x95\xA8","\xE2\x95\xA4","\xE2\x95\xA5","\xE2\x95\x99","\xE2\x95\x98","\xE2\x95\x92","\xE2\x95\x93","\xE2\x95\xAB",
  "\xE2\x95\xAA","\xE2\x94\x98","\xE2\x94\x8C","\xE2\x96\x88","\xE2\x96\x84","\xE2\x96\x8C","\xE2\x96\x90","\xE2\x96\x80",
  "\xCE\xB1","\xC3\x9F","\xCE\x93","\xCF\x80","\xCE\xA3","\xCF\x83","\xC2\xB5","\xCF\x84",
  "\xCE\xA6","\xCE\x98","\xCE\xA9","\xCE\xB4","\xE2\x88\x9E","\xCF\x86","\xE2\x88\x88","\xE2\x88\xA9",
  "\xE2\x89\xA1","\xC2\xB1","\xE2\x89\xA5","\xE2\x89\xA4","\xE2\x8C\xA0","\xE2\x8C\xA1","\xC3\xB7","\xE2\x89\x88",
  "\xC2\xB0","\xE2\x88\x99","\xC2\xB7","\xE2\x88\x9A","\xE2\x81\xBF","\xC2\xB2","\xE2\x96\xA0"," "
};

U0 DolGetPaletteRgb(U32 *rgb16) {
  CBGR48 p[COLORS_NUM];
  I64 i;
  U64 r, g, b;
  Bool all_zero = TRUE;
  MemSet(p, 0, sizeof(CBGR48) * COLORS_NUM);
  GrPaletteGet(p);
  for (i = 0; i < 16; i++) {
    if (p[i].r || p[i].g || p[i].b) all_zero = FALSE;
  }
  if (all_zero) {
    for (i = 0; i < 16; i++) rgb16[i] = g_tos_vga_rgb[i];
  } else {
    for (i = 0; i < 16; i++) {
      r = (p[i].r >> 8) & 0xFF;
      g = (p[i].g >> 8) & 0xFF;
      b = (p[i].b >> 8) & 0xFF;
      rgb16[i] = (r << 16) | (g << 8) | b;
    }
  }
}

// ---- Pure-HolyC RGBA PNG Encoder (lossless stored zlib, real alpha transparency) ----

U8 g_png_sig[8] = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};

I64 PngWriteChunk(U8 *out, U8 *type4, U8 *data, I64 dlen) {
  U32 crc;
  Be32W(out, dlen);
  MemCpy(out + 4, type4, 4);
  if (dlen > 0) MemCpy(out + 8, data, dlen);
  crc = Crc32Update(0, out + 4, 4 + dlen);
  Be32W(out + 8 + dlen, crc);
  return 12 + dlen;
}

// Encode any TempleOS CDC into an RGBA PNG byte buffer (caller frees).
// TRANSPARENT (0xFF) pixels become A=0 so sprites float cleanly over HTML backgrounds!
U8 *DC2Png(CDC *dc, I64 *len_out) {
  I64 w, h, x, y, row_bytes, raw_len;
  I64 nblocks, zlen, cap, p = 0, zp = 0, off = 0, blk, c;
  U32 pal[16], rgb, adl;
  U8 *raw, *zbuf, *png, ihdr[13];

  if (!dc) return NULL;
  w = dc->width;
  h = dc->height;
  if (w <= 0) w = 1;
  if (h <= 0) h = 1;
  DolGetPaletteRgb(pal);

  row_bytes = 1 + w * 4; // 1 filter byte (0=None) + RGBA
  raw_len = row_bytes * h;
  raw = MAlloc(raw_len);

  for (y = 0; y < h; y++) {
    raw[y * row_bytes] = 0; // PNG filter type 0 (None)
    for (x = 0; x < w; x++) {
      c = GrPeek0(dc, x, y);
      if (c == TRANSPARENT || c < 0) {
        raw[y * row_bytes + 1 + x * 4 + 0] = 0;
        raw[y * row_bytes + 1 + x * 4 + 1] = 0;
        raw[y * row_bytes + 1 + x * 4 + 2] = 0;
        raw[y * row_bytes + 1 + x * 4 + 3] = 0;
      } else {
        rgb = pal[c & 15];
        raw[y * row_bytes + 1 + x * 4 + 0] = (rgb >> 16) & 0xFF;
        raw[y * row_bytes + 1 + x * 4 + 1] = (rgb >> 8) & 0xFF;
        raw[y * row_bytes + 1 + x * 4 + 2] = rgb & 0xFF;
        raw[y * row_bytes + 1 + x * 4 + 3] = 255;
      }
    }
  }

  // Wrap raw scanlines in RFC 1950 zlib stream with RFC 1951 stored blocks (max 65535B/blk)
  nblocks = (raw_len + 65534) / 65535;
  if (nblocks < 1) nblocks = 1;
  zlen = 2 + raw_len + nblocks * 5 + 4;
  zbuf = MAlloc(zlen);
  zbuf[zp++] = 0x78; // CMF: deflate, 32K window
  zbuf[zp++] = 0x01; // FLG: fastest, valid FCHECK (0x7801 % 31 == 0)
  while (off < raw_len || (raw_len == 0 && zp == 2)) {
    blk = raw_len - off;
    if (blk > 65535) blk = 65535;
    if (off + blk >= raw_len) zbuf[zp++] = 0x01; // BFINAL=1, BTYPE=00 (stored)
    else zbuf[zp++] = 0x00;
    zbuf[zp++] = blk & 0xFF;
    zbuf[zp++] = (blk >> 8) & 0xFF;
    zbuf[zp++] = (~blk) & 0xFF;
    zbuf[zp++] = ((~blk) >> 8) & 0xFF;
    if (blk > 0) { MemCpy(zbuf + zp, raw + off, blk); zp += blk; }
    off += blk;
    if (raw_len == 0) break;
  }
  adl = Adler32(raw, raw_len);
  Be32W(zbuf + zp, adl); zp += 4;
  Free(raw);

  // Assemble PNG chunks: signature + IHDR + IDAT + IEND
  cap = 8 + 25 + (12 + zp) + 12;
  png = MAlloc(cap);
  MemCpy(png + p, g_png_sig, 8); p += 8;

  Be32W(ihdr, w);
  Be32W(ihdr + 4, h);
  ihdr[8] = 8;  // bit depth 8
  ihdr[9] = 6;  // color type 6 = RGBA
  ihdr[10] = 0; // compression deflate
  ihdr[11] = 0; // filter standard
  ihdr[12] = 0; // no interlace
  p += PngWriteChunk(png + p, "IHDR", ihdr, 13);
  p += PngWriteChunk(png + p, "IDAT", zbuf, zp);
  p += PngWriteChunk(png + p, "IEND", NULL, 0);
  Free(zbuf);

  if (len_out) *len_out = p;
  return png;
}

// Measure bounding box of a 3D-transformed sprite
U0 DolSpriteExtents3D(I64 *mat, U8 *elems, I64 *min_x, I64 *max_x, I64 *min_y, I64 *max_y) {
  CDC *dc = DCNew(GR_WIDTH, GR_HEIGHT);
  Bool found = FALSE;
  I64 x, y, lx = GR_WIDTH, hx = 0, ly = GR_HEIGHT, hy = 0;
  Mat4x4Equ(dc->r, mat);
  DCDepthBufAlloc(dc);
  DCFill(dc, TRANSPARENT);
  dc->flags |= DCF_TRANSFORMATION;
  dc->x = GR_WIDTH / 2;
  dc->y = GR_HEIGHT / 2;
  dc->z = GR_Z_ALL;
  Sprite3(dc, 0, 0, 0, elems);
  for (y = 0; y < GR_HEIGHT; y++) {
    for (x = 0; x < GR_WIDTH; x++) {
      if (GrPeek0(dc, x, y) != TRANSPARENT) {
        found = TRUE;
        if (x < lx) lx = x;
        if (x > hx) hx = x;
        if (y < ly) ly = y;
        if (y > hy) hy = y;
      }
    }
  }
  if (found) {
    *min_x = lx - GR_WIDTH / 2; *max_x = hx - GR_WIDTH / 2;
    *min_y = ly - GR_HEIGHT / 2; *max_y = hy - GR_HEIGHT / 2;
  } else {
    *min_x = 0; *max_x = 0; *min_y = 0; *max_y = 0;
  }
  DCDel(dc);
}

// Render any TempleOS 2D or 3D sprite byte stream directly into an alpha-transparent PNG!
U8 *DolSpriteToPng(U8 *elems, I64 *w_out, I64 *h_out, I64 *len_out,
                   F64 rx=0.5, F64 ry=0.95, F64 rz=1.55) {
  CDC *dc;
  I64 min_x = 0, max_x = 0, min_y = 0, max_y = 0, w, h, mat[16];
  Bool is_3d;
  U8 *png;

  is_3d = (SpriteTypeMask(elems) & ((1 << SPT_MESH) | (1 << SPT_SHIFTABLE_MESH))) != 0;
  if (is_3d) {
    Mat4x4IdentEqu(mat);
    Mat4x4RotZ(mat, rz);
    Mat4x4RotY(mat, ry);
    Mat4x4RotX(mat, rx);
    DolSpriteExtents3D(mat, elems, &min_x, &max_x, &min_y, &max_y);
  } else {
    SpriteExtents(elems, &min_x, &max_x, &min_y, &max_y);
  }
  w = max_x - min_x + 1;
  h = max_y - min_y + 1;
  if (w < 1) w = 1;
  if (h < 1) h = 1;
  if (w > 1024) w = 1024;
  if (h > 1024) h = 1024;

  dc = DCNew(w, h);
  DCFill(dc, TRANSPARENT);
  if (is_3d) {
    DCDepthBufAlloc(dc);
    dc->flags |= DCF_TRANSFORMATION;
    dc->x = -min_x;
    dc->y = -min_y;
    dc->z = GR_Z_ALL;
    Mat4x4Equ(dc->r, mat);
    Sprite3(dc, 0, 0, 0, elems);
  } else {
    Sprite3(dc, -min_x, -min_y, 0, elems);
  }
  png = DC2Png(dc, len_out);
  DCDel(dc);
  if (w_out) *w_out = w;
  if (h_out) *h_out = h;
  return png;
}

// ---- Dynamic Growable String Buffer & HTML Escaping ----

class CDolStrBuf {
  U8 *buf;
  I64 len;
  I64 cap;
};

U0 SbInit(CDolStrBuf *sb, I64 cap=4096) {
  sb->cap = cap;
  sb->len = 0;
  sb->buf = MAlloc(cap);
  sb->buf[0] = 0;
}

U0 SbReserve(CDolStrBuf *sb, I64 extra) {
  I64 ncap;
  U8 *nb;
  if (sb->len + extra + 1 <= sb->cap) return;
  ncap = sb->cap * 2;
  while (ncap < sb->len + extra + 1) ncap *= 2;
  nb = MAlloc(ncap);
  if (sb->len > 0) MemCpy(nb, sb->buf, sb->len);
  Free(sb->buf);
  sb->buf = nb;
  sb->cap = ncap;
}

U0 SbPut(CDolStrBuf *sb, U8 *s, I64 n=-1) {
  if (!s) return;
  if (n < 0) n = StrLen(s);
  if (n <= 0) return;
  SbReserve(sb, n);
  MemCpy(sb->buf + sb->len, s, n);
  sb->len += n;
  sb->buf[sb->len] = 0;
}

U0 SbPutCh(CDolStrBuf *sb, U8 ch) {
  SbReserve(sb, 1);
  sb->buf[sb->len++] = ch;
  sb->buf[sb->len] = 0;
}

U0 SbPutEscHtml(CDolStrBuf *sb, U8 *s) {
  U8 ch;
  if (!s) return;
  while ((ch = *s++)) {
    if (ch == '&')       SbPut(sb, "&amp;", 5);
    else if (ch == '<')  SbPut(sb, "&lt;", 4);
    else if (ch == '>')  SbPut(sb, "&gt;", 4);
    else if (ch == '"')  SbPut(sb, "&quot;", 6);
    else if (ch == '\'') SbPut(sb, "&#39;", 5);
    else if (ch == CH_SHIFT_SPACE) SbPutCh(sb, ' ');
    else if (ch >= 0x80) SbPut(sb, g_cp437_utf8[ch - 0x80]);
    else if (ch >= 0x20 || ch == '\n' || ch == '\t') SbPutCh(sb, ch);
  }
}

U8 *HtmlEscape(U8 *src) {
  CDolStrBuf sb;
  if (!src) return StrNew("");
  SbInit(&sb, StrLen(src) + 32);
  SbPutEscHtml(&sb, src);
  return sb.buf;
}

// ---- Supercharged HTML5 DolDoc + Sprite Renderer ----

#define DD_HTML_UNDEF_COLOR 0x100000000

U0 DolHtmlEmitSpan(CDolStrBuf *sb, U64 attr, U64 *old_attr, U8 *st, I64 *col) {
  U8 ch, tmp[32];
  U64 fg, bg, cur_c, old_c;
  Bool inv, blink, ul, old_blink, old_ul, undef;

  inv = (attr & DOCET_INVERT) != 0;
  blink = (attr & DOCET_BLINK) != 0;
  ul = (attr & DOCET_UNDERLINE) != 0;
  fg = (attr >> 8) & 15;
  bg = (attr >> 12) & 15;
  if (inv) { cur_c = (fg << 4) | bg; }
  else { cur_c = (bg << 4) | fg; }

  undef = (*old_attr & DD_HTML_UNDEF_COLOR) != 0;
  old_c = (*old_attr >> 8) & 0xFF;
  old_blink = (*old_attr & DOCET_BLINK) != 0;
  old_ul = (*old_attr & DOCET_UNDERLINE) != 0;

  if (undef || cur_c != old_c || blink != old_blink || ul != old_ul) {
    if (!undef) SbPut(sb, "</span>", 7);
    StrPrint(tmp, "<span class=\"c%02X", cur_c);
    SbPut(sb, tmp);
    if (blink) SbPut(sb, " dd-blink");
    if (ul) SbPut(sb, " dd-ul");
    SbPut(sb, "\">", 2);
    *old_attr = (cur_c << 8) | (attr & (DOCET_BLINK | DOCET_UNDERLINE));
  }

  while ((ch = *st++)) {
    if (ch == '\t') {
      do {
        SbPutCh(sb, ' ');
        *col = *col + 1;
      } while (*col & 7);
    } else if (ch == '&')  { SbPut(sb, "&amp;", 5);  *col = *col + 1; }
    else if (ch == '<')    { SbPut(sb, "&lt;", 4);   *col = *col + 1; }
    else if (ch == '>')    { SbPut(sb, "&gt;", 4);   *col = *col + 1; }
    else if (ch == '"')    { SbPut(sb, "&quot;", 6); *col = *col + 1; }
    else if (ch == CH_SHIFT_SPACE) { SbPutCh(sb, ' '); *col = *col + 1; }
    else if (ch == '\n')   { SbPutCh(sb, '\n'); *col = 0; }
    else if (ch >= 0x80)   { SbPut(sb, g_cp437_utf8[ch - 0x80]); *col = *col + 1; }
    else if (ch >= 0x20)   { SbPutCh(sb, ch); *col = *col + 1; }
  }
}

U0 DolHtmlCloseSpan(CDolStrBuf *sb, U64 *old_attr) {
  if (!(*old_attr & DD_HTML_UNDEF_COLOR)) {
    SbPut(sb, "</span>", 7);
    *old_attr = DD_HTML_UNDEF_COLOR;
  }
}

// Convert a DolDoc link string (e.g. "FI:::/Doc/Start.DD" or "FL:::/Src/Foo.HC,42") to URL
U8 *DolHtmlLinkUrl(U8 *link_st, U8 *link_prefix) {
  U8 *fn = NULL, *needle = NULL, *rel, *res = NULL;
  I64 kind, num = 0;
  if (!link_st) return NULL;
  if (!StrNCmp(link_st, "http://", 7) || !StrNCmp(link_st, "https://", 8) || link_st[0] == '/')
    return StrNew(link_st);
  kind = EdLinkCvt(link_st, &fn, &needle, &num);
  if (fn && (kind == LK_FILE || kind == LK_FILE_LINE || kind == LK_PLAIN_LINE || kind == LK_FILE_ANCHOR)) {
    rel = fn;
    if (StrLen(rel) > 3 && rel[1] == ':' && rel[2] == '/') rel += 3;
    else if (rel[0] == '/') rel++;
    if (num > 0) res = MStrPrint("%s%s#l%d", link_prefix, rel, num);
    else res = MStrPrint("%s%s", link_prefix, rel);
  }
  if (fn) Free(fn);
  if (needle) Free(needle);
  return res;
}

// Render any CDoc (in-memory or from disk) to a complete, self-contained HTML5 page
// with transparent PNG sprites, interactive <details> trees, syntax highlighting, and theme switcher.
U8 *DolDocToHtmlMem(CDoc *doc_in, I64 *len_out=NULL, Bool line_nums=TRUE,
                    U8 *title=NULL, U8 *link_prefix="/doc/") {
  CDolStrBuf sb;
  CDocEntry *de;
  I64 y, old_y = I64_MIN, col = 0, old_task_attr, i, sw, sh, plen;
  U64 old_attr = DD_HTML_UNDEF_COLOR, cur_attr;
  U32 pal[16], *hl, *src, fg_c, bg_c;
  U8 tmp[256], st2[2], *link_st, *href, *png, *b64;
  Bool unlock_doc, tree_open = FALSE;

  if (!doc_in || !doc_in->win_task) return NULL;
  DolGetPaletteRgb(pal);
  SbInit(&sb, 16384);
  st2[1] = 0;

  unlock_doc = DocLock(doc_in);
  old_task_attr = doc_in->win_task->text_attr;
  doc_in->win_task->text_attr = DOC_ATTR_DFT_TEXT;
  DocCollapse(FALSE, doc_in);
  DocRecalc(doc_in, RECALCt_NORMAL | RECALCF_TO_HTML);

  // ---- HTML5 Head + Modern TempleOS VGA Stylesheet + Dark/Classic Toggle ----
  SbPut(&sb, "<!DOCTYPE html>\n<html lang=\"en\" data-theme=\"classic\">\n<head>\n"
             "<meta charset=\"utf-8\">\n"
             "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">\n"
             "<title>");
  if (title && title[0]) SbPutEscHtml(&sb, title);
  else if (doc_in->filename.name[0]) SbPutEscHtml(&sb, doc_in->filename.name);
  else SbPut(&sb, "DolDoc -- DolNet");
  SbPut(&sb, "</title>\n<style>\n"
    ":root{--bg:#ffffff;--fg:#0000aa;--bar:#0000aa;--bar-fg:#ffffff;--ln:#777;--border:#0000aa}\n"
    "[data-theme=\"dark\"]{--bg:#0d1117;--fg:#e6edf3;--bar:#161b22;--bar-fg:#58a6ff;--ln:#6e7681;--border:#30363d}\n"
    "*{box-sizing:border-box}\n"
    "body{margin:0;background:var(--bg);color:var(--fg);"
      "font-family:\"Cascadia Mono\",\"IBM Plex Mono\",\"JetBrains Mono\",ui-monospace,monospace;"
      "font-size:14px;line-height:1.35}\n"
    ".dd-bar{position:sticky;top:0;z-index:20;display:flex;align-items:center;justify-content:space-between;"
      "padding:8px 16px;background:var(--bar);color:var(--bar-fg);border-bottom:2px solid var(--border);font-weight:700}\n"
    ".dd-bar a{color:inherit;text-decoration:none;margin-right:14px}\n"
    ".dd-btn{background:transparent;color:inherit;border:1px solid currentColor;border-radius:4px;"
      "padding:3px 10px;cursor:pointer;font:inherit}\n"
    ".dd-doc{max-width:1100px;margin:16px auto;padding:16px 20px;white-space:pre;overflow-x:auto}\n"
    ".dd-ln{color:var(--ln);text-decoration:none;user-select:none;margin-right:10px}\n"
    ".dd-ln:hover{text-decoration:underline}\n"
    ".dd-ul{text-decoration:underline}\n"
    "@keyframes ddBlink{0%,49%{opacity:1}50%,100%{opacity:0}}\n"
    ".dd-blink{animation:ddBlink 1s steps(1) infinite}\n"
    ".dd-spr-wrap{display:inline-block;position:relative;vertical-align:middle;margin:4px 8px}\n"
    ".dd-spr{image-rendering:pixelated;display:block;max-width:100%;height:auto}\n"
    "details.dd-tree{display:inline-block;vertical-align:top;border-left:2px solid var(--border);padding-left:8px;margin:2px 0}\n"
    "details.dd-tree summary{cursor:pointer;font-weight:700;list-style:none}\n"
    "details.dd-tree summary::before{content:\"+ \";font-weight:700}\n"
    "details.dd-tree[open] summary::before{content:\"- \"}\n");

  // Emit TempleOS 16x16 VGA fg/bg color classes (.cBF where B=bg nibble, F=fg nibble)
  for (i = 0; i < 256; i++) {
    fg_c = pal[i & 15];
    bg_c = pal[(i >> 4) & 15];
    if ((i >> 4) == 15) {
      // White default background inherits theme background cleanly
      StrPrint(tmp, ".c%02X{color:#%06X}\n", i, fg_c);
    } else {
      StrPrint(tmp, ".c%02X{color:#%06X;background:#%06X}\n", i, fg_c, bg_c);
    }
    SbPut(&sb, tmp);
  }
  SbPut(&sb, "[data-theme=\"dark\"] .cF0,[data-theme=\"dark\"] .cF1{color:#e6edf3}\n"
             "[data-theme=\"dark\"] .cF2{color:#3fb950}\n"
             "[data-theme=\"dark\"] .cF4{color:#f85149}\n"
             "[data-theme=\"dark\"] .cF5{color:#d2a8ff}\n"
             "</style>\n</head>\n<body>\n"
             "<div class=\"dd-bar\"><div><a href=\"/\">DolNet</a>");
  if (title && title[0]) SbPutEscHtml(&sb, title);
  else if (doc_in->filename.name[0]) SbPutEscHtml(&sb, doc_in->filename.name);
  SbPut(&sb, "</div><button class=\"dd-btn\" onclick=\""
             "var h=document.documentElement;"
             "h.dataset.theme=h.dataset.theme==='dark'?'classic':'dark'\">"
             "Theme</button></div>\n<pre class=\"dd-doc\">");

  // ---- Walk DolDoc Entries ----
  de = doc_in->head.next;
  col = de->x;
  y = de->y;
  while (de != doc_in) {
    if (!(de->de_flags & DOCEF_SKIP)) {
      if (y != old_y) {
        DolHtmlCloseSpan(&sb, &old_attr);
        StrPrint(tmp, "<a id=\"l%d\"></a>", y + 1);
        SbPut(&sb, tmp);
        if (line_nums) {
          StrPrint(tmp, "<a class=\"dd-ln\" href=\"#l%d\">%4d</a>", y + 1, y + 1);
          SbPut(&sb, tmp);
        }
        old_y = y;
      }
      while (y < de->y) {
        DolHtmlCloseSpan(&sb, &old_attr);
        SbPutCh(&sb, '\n');
        y++;
        if (y != old_y) {
          StrPrint(tmp, "<a id=\"l%d\"></a>", y + 1);
          SbPut(&sb, tmp);
          if (line_nums) {
            StrPrint(tmp, "<a class=\"dd-ln\" href=\"#l%d\">%4d</a>", y + 1, y + 1);
            SbPut(&sb, tmp);
          }
          old_y = y;
        }
        col = 0;
      }

      // Resolve link (HTML link or DolDoc $LK$ link); block unsafe schemes (javascript:/data:)
      href = NULL;
      if (de->de_flags & DOCEF_HTML_LINK) {
        if (de->html_link &&
            (!StrNCmp(de->html_link, "http://", 7) ||
             !StrNCmp(de->html_link, "https://", 8) ||
             de->html_link[0] == '/' || de->html_link[0] == '#'))
          href = StrNew(de->html_link);
      } else {
        link_st = DocEntryLink(doc_in, de);
        if (link_st) {
          href = DolHtmlLinkUrl(link_st, link_prefix);
          Free(link_st);
        }
      }

      cur_attr = de->settings.final_u32_attr;
      if (href) {
        DolHtmlCloseSpan(&sb, &old_attr);
        SbPut(&sb, "<a href=\"");
        SbPutEscHtml(&sb, href);
        SbPut(&sb, "\">");
      }

      if (de->type_u8 == DOCT_TEXT) {
        if (de->de_flags & DOCEF_HIGHLIGHT) {
          if (de->last == doc_in)
            MemCpy(&de->settings, &doc_in->settings_head, sizeof(CDocSettings));
          else
            MemCpy(&de->settings, &de->last->settings, sizeof(CDocSettings));
          hl = DocHighlight(de, de->tag, StrLen(de->tag), de->type & 0xFF00);
          src = hl;
          while (*src) {
            st2[0] = *src & 0xFF;
            DolHtmlEmitSpan(&sb, *src, &old_attr, st2, &col);
            src++;
          }
          Free(hl);
        } else {
          DolHtmlEmitSpan(&sb, cur_attr, &old_attr, de->tag, &col);
        }
      } else if (de->type_u8 == DOCT_TAB) {
        DolHtmlEmitSpan(&sb, cur_attr, &old_attr, "\t", &col);
      } else if (de->type_u8 == DOCT_HTML_CODE) {
        DolHtmlCloseSpan(&sb, &old_attr);
        SbPut(&sb, de->tag);
      } else if (de->type_u8 == DOCT_SPRITE) {
        if (de->tag && de->tag[0])
          DolHtmlEmitSpan(&sb, cur_attr, &old_attr, de->tag, &col);
        if (de->bin_data && de->bin_data->data) {
          DolHtmlCloseSpan(&sb, &old_attr);
          png = DolSpriteToPng(de->bin_data->data, &sw, &sh, &plen);
          b64 = Base64Encode(png, plen);
          StrPrint(tmp, "<span class=\"dd-spr-wrap\"><img class=\"dd-spr\" width=\"%d\" height=\"%d\" src=\"data:image/png;base64,", sw, sh);
          SbPut(&sb, tmp);
          SbPut(&sb, b64);
          SbPut(&sb, "\"></span>");
          Free(b64);
          Free(png);
        }
      } else if (de->type_u8 == DOCT_TREE) {
        DolHtmlCloseSpan(&sb, &old_attr);
        if (tree_open) SbPut(&sb, "</details>");
        SbPut(&sb, "<details class=\"dd-tree\" open><summary>");
        if (de->tag) {
          if ((de->tag[0] == '+' || de->tag[0] == '-') && de->tag[1] == ']')
            SbPutEscHtml(&sb, de->tag + 2);
          else
            SbPutEscHtml(&sb, de->tag);
        }
        SbPut(&sb, "</summary>");
        tree_open = TRUE;
      } else if (de->type_u8 == DOCT_INDENT && de->attr < 0 && tree_open) {
        DolHtmlCloseSpan(&sb, &old_attr);
        SbPut(&sb, "</details>");
        tree_open = FALSE;
      } else if (de->de_flags & DOCEF_TAG) {
        DolHtmlEmitSpan(&sb, cur_attr, &old_attr, de->tag, &col);
      }

      if (href) {
        DolHtmlCloseSpan(&sb, &old_attr);
        SbPut(&sb, "</a>");
        Free(href);
      }
    }
    de = de->next;
  }

  DolHtmlCloseSpan(&sb, &old_attr);
  if (tree_open) SbPut(&sb, "</details>");
  SbPut(&sb, "\n</pre>\n</body>\n</html>\n");

  doc_in->win_task->text_attr = old_task_attr;
  if (unlock_doc) DocUnlock(doc_in);

  if (len_out) *len_out = sb.len;
  return sb.buf;
}

U8 *DolDocFileToHtmlMem(U8 *path, I64 *len_out=NULL, Bool line_nums=TRUE,
                        U8 *link_prefix="/doc/") {
  CDoc *doc;
  U8 *html;
  if (!path || !FileFind(path)) return NULL;
  doc = DocRead(path);
  if (!doc) return NULL;
  html = DolDocToHtmlMem(doc, len_out, line_nums, path, link_prefix);
  DocDel(doc);
  return html;
}

// ---- HolyC-Native Struct Reflection -> HTML5 Form Generator ----
// Reflects any HolyC `class` via CHashClass + CMemberLst + MemberMetaData:
//   - Parses TempleOS `format "$$DA-P,A=\"Label:%s\"$$"` and `format "$$CB,\"Active\"$$"`
//   - Supports optional metadata: `label "..."`, `html "textarea|email|password|hidden"`,
//     `placeholder "..."`, `json "-"` (omitted)
//   - Pre-fills field values from `obj` if non-NULL and sets maxlength for U8[N] buffers!

U0 DolExtractFormatLabel(U8 *fmt, U8 *out, I64 cap) {
  U8 *p, *q;
  I64 n;
  out[0] = 0;
  if (!fmt) return;
  if (fmt[0] == 0x24 && fmt[1] == 'C' && fmt[2] == 'B') {
    p = StrFirstOcc(fmt, "\"");
    if (p) {
      p++;
      q = StrFirstOcc(p, "\"");
      if (q) {
        n = q - p;
        if (n >= cap) n = cap - 1;
        if (n > 0) MemCpy(out, p, n);
        out[n] = 0;
      }
    }
    return;
  }
  p = StrMatch("A=\"", fmt);
  if (p) {
    p += 3;
    n = 0;
    while (*p && *p != '"' && *p != ':' && *p != '%' && n < cap - 1)
      out[n++] = *p++;
    while (n > 0 && (out[n - 1] == ' ' || out[n - 1] == '\t')) n--;
    out[n] = 0;
  }
}

U8 *HtmlFormFromClass(U8 *obj, U8 *class_name=lastclass, U8 *action="",
                      U8 *method="POST", U8 *title=NULL, I64 *len_out=NULL) {
  CHashClass *cls, *mc, *base;
  CMemberLst *ml;
  CDolStrBuf sb;
  U8 *fmt, *lbl_meta, *html_meta, *ph_meta, *jmeta, *fptr, *sptr;
  U8 lbl[128], tmp[256], vbuf[64];
  I64 ival;
  F64 fval;
  Bool is_cb;

  cls = HashFind(class_name, Fs->hash_table, HTT_CLASS);
  if (!cls) return NULL;
  SbInit(&sb, 4096);

  SbPut(&sb, "<!DOCTYPE html>\n<html lang=\"en\"><head><meta charset=\"utf-8\">\n"
             "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">\n<title>");
  if (title && title[0]) SbPutEscHtml(&sb, title);
  else SbPutEscHtml(&sb, class_name);
  SbPut(&sb, "</title>\n<style>\n"
    "body{font-family:\"Cascadia Mono\",\"IBM Plex Mono\",ui-monospace,monospace;"
      "background:#f6f8fa;color:#0000aa;margin:0;padding:24px}\n"
    ".card{max-width:560px;margin:20px auto;background:#fff;border:2px solid #0000aa;"
      "padding:24px;box-shadow:6px 6px 0 #0000aa}\n"
    "h1{margin:0 0 16px;font-size:18px;border-bottom:2px solid #0000aa;padding-bottom:8px}\n"
    ".fld{margin-bottom:14px}\n"
    "label{display:block;font-weight:700;margin-bottom:4px;font-size:13px}\n"
    "input[type=text],input[type=number],input[type=email],input[type=password],textarea{"
      "width:100%;padding:8px 10px;border:1px solid #0000aa;font:inherit;box-sizing:border-box}\n"
    ".cb{display:flex;align-items:center;gap:8px}\n"
    "button{background:#0000aa;color:#fff;border:none;padding:10px 18px;font:inherit;"
      "font-weight:700;cursor:pointer}\n"
    "</style>\n</head><body><div class=\"card\"><h1>");
  if (title && title[0]) SbPutEscHtml(&sb, title);
  else SbPutEscHtml(&sb, class_name);
  SbPut(&sb, "</h1>\n<form method=\"");
  SbPutEscHtml(&sb, method);
  SbPut(&sb, "\" action=\"");
  SbPutEscHtml(&sb, action);
  SbPut(&sb, "\">\n");

  ml = cls->member_lst_and_root;
  while (ml) {
    jmeta = MemberMetaData("json", ml);
    if (!jmeta || StrCmp(jmeta, "-")) {
      fmt = MemberMetaData("format", ml);
      lbl_meta = MemberMetaData("label", ml);
      html_meta = MemberMetaData("html", ml);
      if (!html_meta) html_meta = MemberMetaData("html_input_type", ml);
      ph_meta = MemberMetaData("placeholder", ml);

      if (lbl_meta && lbl_meta[0]) {
        ival = StrLen(lbl_meta);
        if (ival > 127) ival = 127;
        MemCpy(lbl, lbl_meta, ival);
        lbl[ival] = 0;
      } else {
        DolExtractFormatLabel(fmt, lbl, 128);
        if (!lbl[0]) {
          ival = StrLen(ml->str);
          if (ival > 127) ival = 127;
          MemCpy(lbl, ml->str, ival);
          lbl[ival] = 0;
        }
      }

      mc = ml->member_class;
      base = OptClassFwd(mc);
      base -= base->ptr_stars_cnt;
      fptr = NULL;
      if (obj) fptr = obj + ml->offset;

      is_cb = (fmt && fmt[0] == 0x24 && fmt[1] == 'C' && fmt[2] == 'B') ||
              (html_meta && !StrICmp(html_meta, "checkbox")) ||
              (mc->str && !StrCmp(mc->str, "Bool"));

      if (html_meta && !StrICmp(html_meta, "hidden")) {
        SbPut(&sb, "<input type=\"hidden\" name=\"");
        SbPutEscHtml(&sb, ml->str);
        SbPut(&sb, "\" value=\"");
        if (fptr && ml->dim.next && base->raw_type == RT_U8) SbPutEscHtml(&sb, fptr);
        SbPut(&sb, "\">\n");
      } else if (is_cb && !mc->ptr_stars_cnt && !ml->dim.next) {
        ival = 0;
        if (fptr) {
          if (base->raw_type == RT_I8 || base->raw_type == RT_U8) ival = *fptr(U8 *);
          else ival = *fptr(I64 *);
        }
        SbPut(&sb, "<div class=\"fld cb\"><input type=\"checkbox\" id=\"f_");
        SbPutEscHtml(&sb, ml->str);
        SbPut(&sb, "\" name=\"");
        SbPutEscHtml(&sb, ml->str);
        SbPut(&sb, "\" value=\"1\"");
        if (ival) SbPut(&sb, " checked");
        SbPut(&sb, "><label style=\"margin:0\" for=\"f_");
        SbPutEscHtml(&sb, ml->str);
        SbPut(&sb, "\">");
        SbPutEscHtml(&sb, lbl);
        SbPut(&sb, "</label></div>\n");
      } else if ((ml->dim.next && base->raw_type == RT_U8 && !mc->ptr_stars_cnt) ||
                 (mc->ptr_stars_cnt == 1 && base->raw_type == RT_U8)) {
        sptr = "";
        if (fptr) {
          if (ml->dim.next) sptr = fptr;
          else if (*fptr(U8 **)) sptr = *fptr(U8 **);
        }
        SbPut(&sb, "<div class=\"fld\"><label for=\"f_");
        SbPutEscHtml(&sb, ml->str);
        SbPut(&sb, "\">");
        SbPutEscHtml(&sb, lbl);
        SbPut(&sb, "</label>");
        if (html_meta && (!StrICmp(html_meta, "textarea") || !StrICmp(html_meta, "textbox"))) {
          SbPut(&sb, "<textarea id=\"f_");
          SbPutEscHtml(&sb, ml->str);
          SbPut(&sb, "\" name=\"");
          SbPutEscHtml(&sb, ml->str);
          SbPut(&sb, "\" rows=\"3\">");
          SbPutEscHtml(&sb, sptr);
          SbPut(&sb, "</textarea>");
        } else {
          SbPut(&sb, "<input id=\"f_");
          SbPutEscHtml(&sb, ml->str);
          SbPut(&sb, "\" name=\"");
          SbPutEscHtml(&sb, ml->str);
          SbPut(&sb, "\" type=\"");
          if (html_meta && html_meta[0]) SbPutEscHtml(&sb, html_meta);
          else SbPut(&sb, "text");
          SbPut(&sb, "\" value=\"");
          SbPutEscHtml(&sb, sptr);
          SbPut(&sb, "\"");
          if (ml->dim.next && ml->dim.total_cnt > 1) {
            StrPrint(tmp, " maxlength=\"%d\"", ml->dim.total_cnt - 1);
            SbPut(&sb, tmp);
          }
          if (ph_meta && ph_meta[0]) {
            SbPut(&sb, " placeholder=\"");
            SbPutEscHtml(&sb, ph_meta);
            SbPut(&sb, "\"");
          }
          SbPut(&sb, ">");
        }
        SbPut(&sb, "</div>\n");
      } else if (!mc->ptr_stars_cnt && !ml->dim.next && (base->type & HTT_INTERNAL_TYPE)) {
        SbPut(&sb, "<div class=\"fld\"><label for=\"f_");
        SbPutEscHtml(&sb, ml->str);
        SbPut(&sb, "\">");
        SbPutEscHtml(&sb, lbl);
        SbPut(&sb, "</label><input id=\"f_");
        SbPutEscHtml(&sb, ml->str);
        SbPut(&sb, "\" name=\"");
        SbPutEscHtml(&sb, ml->str);
        if (base->raw_type == RT_F64 || base->raw_type == RT_UF64) {
          fval = 0.0;
          if (fptr) fval = *fptr(F64 *);
          StrPrint(vbuf, "%.6g", fval);
          SbPut(&sb, "\" type=\"number\" step=\"any\" value=\"");
          SbPut(&sb, vbuf);
          SbPut(&sb, "\"></div>\n");
        } else {
          ival = 0;
          if (fptr) {
            if (base->raw_type == RT_I8)       ival = *fptr(I8 *);
            else if (base->raw_type == RT_U8)  ival = *fptr(U8 *);
            else if (base->raw_type == RT_I16) ival = *fptr(I16 *);
            else if (base->raw_type == RT_U16) ival = *fptr(U16 *);
            else if (base->raw_type == RT_I32) ival = *fptr(I32 *);
            else if (base->raw_type == RT_U32) ival = *fptr(U32 *);
            else ival = *fptr(I64 *);
          }
          StrPrint(vbuf, "%d", ival);
          SbPut(&sb, "\" type=\"number\" value=\"");
          SbPut(&sb, vbuf);
          SbPut(&sb, "\"></div>\n");
        }
      }
    }
    ml = ml->next;
  }

  SbPut(&sb, "<button type=\"submit\">Submit</button>\n</form></div></body></html>\n");
  if (len_out) *len_out = sb.len;
  return sb.buf;
}

#endif
