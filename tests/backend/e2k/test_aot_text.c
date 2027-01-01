/* AOT text audit for the actual HCRT2.BIN, before the loader relocates it.
 * The patch-table walker is independent of both loaders and HolyC's hash
 * table. Never execute the input, follow pointers in it or disassemble a
 * gap between exports: those bytes can contain inline strings and data. */
#include "e2k_decode.h"
#include "e2k_encode.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { HEADER = 32, LITERAL64 = 34, MODULE64 = 35, TEXT_EXPORT = 36,
       LABELLED_EXPORT = 37 };
enum { PACKET = 1, TARGET = 2 };
static const char *context = "module";
static size_t offset, functions, packets, slots, targets, labelled, labels;
#define CHECK(test) do { if (!(test)) { \
  fprintf(stderr, "e2k AOT %s+0x%zx: %s\n", context, offset, #test); \
  exit(1); } } while (0)

/* The .BIN patch stream is byte-packed; even on little-endian e2k,
 * entry offsets, lengths and names need not be naturally aligned. */
static uint64_t number(const uint8_t *p, unsigned bytes) {
  uint64_t n = 0;
  while (bytes) n = (n << 8) | p[--bytes];
  return n;
}

/* A source label can be reached by fallthrough or an indirect jump. It
 * need not be a direct branch target, but it must name the first syllable
 * of a packet in this function. Do not rely on label order, and do not let
 * a missing name terminator consume the beginning of the next patch. */
static size_t label_chunk(const uint8_t *p, size_t avail, size_t entry,
                          size_t length, const uint8_t *marks, size_t *names) {
  if (avail < 4) return 0;
  size_t bytes = (size_t)number(p, 4), count = 0;
  if (!bytes || bytes > avail - 4) return 0;
  p += 4;
  const uint8_t *end = p + bytes;
  while (p < end) {
    if (end - p < 6 || !p[4]) return 0;
    size_t pc = (size_t)number(p, 4);
    if (pc >= length || (pc & 7) || !(marks[pc / 8] & PACKET) ||
        air_e2k_target_padding(entry + pc)) return 0;
    const uint8_t *nul = memchr(p + 4, 0, (size_t)(end - p - 4));
    if (!nul) return 0;
    p = nul + 1;
    ++count;
  }
  *names = count;
  return bytes + 4;
}

static void check_label_format(void) {
  /* Byte 8 is not a packet start. The final zero belongs to another
   * patch, so it must not rescue a truncated final name. */
  const uint8_t marks[] = {PACKET, 0, PACKET | TARGET, PACKET};
  uint8_t chunk[] = {13,0,0,0, 16,0,0,0,'X',0, 0,0,0,0,'Y','Z',0, 0};
  size_t n = 0;
  context = "label format";
  CHECK(label_chunk(chunk, sizeof chunk, 0, 32, marks, &n) == sizeof chunk - 1 && n == 2);
  CHECK(!label_chunk(chunk, sizeof chunk, 0xdb0, 32, marks, &n));
  for (size_t i = 0; i < sizeof chunk - 1; ++i)
    CHECK(!label_chunk(chunk, i, 0, 32, marks, &n));
  const uint8_t bad[] = {1, 8, 32, 255};
  for (size_t i = 0; i < sizeof bad; ++i) {
    chunk[4] = bad[i];
    CHECK(!label_chunk(chunk, sizeof chunk, 0, 32, marks, &n));
  }
  chunk[4] = 16;
  chunk[16] = 'Z';
  CHECK(!label_chunk(chunk, sizeof chunk, 0, 32, marks, &n));
  chunk[16] = 0;
  chunk[8] = 0;
  CHECK(!label_chunk(chunk, sizeof chunk, 0, 32, marks, &n));
  chunk[8] = 'X';
  chunk[0] = 0;
  CHECK(!label_chunk(chunk, sizeof chunk, 0, 32, marks, &n));
  context = "module";
}

static size_t text(const uint8_t *base, size_t entry, size_t length,
                   const uint8_t *chunk, size_t avail) {
  CHECK(length >= 8 && !(length & 7) && !(entry & 7));
  CHECK(!air_e2k_target_padding(entry));
  uint8_t *marks = calloc(length / 8, 1);
  CHECK(marks);
  for (offset = 0; offset < length;) {
    uint64_t d[AIR_E2K_DEC_WORDS];
    size_t n = air_e2k_decode(base + entry + offset, length - offset, d);
    CHECK(n && n <= length - offset && !(n & 7));
    unsigned f = (unsigned)d[AIR_E2K_DEC_FLAGS];
    CHECK(!(f & (AIR_E2K_D_UNKNOWN | AIR_E2K_D_SDISP | AIR_E2K_D_CALL | AIR_E2K_D_RETURN)));
    if (!offset) CHECK(f & AIR_E2K_D_WD);
    /* A stale backend once published a valid-looking end rounded up
     * into a pool. Zero-filled padding decodes as a perfectly legal nop.
     * A generated function must end with an unconditional transfer. */
    if (offset + n == length) {
      CHECK(f & (AIR_E2K_D_CT | AIR_E2K_D_IBRANCH));
      CHECK(d[AIR_E2K_DEC_COND] == AIR_E2K_ALWAYS);
    }
    marks[offset / 8] |= PACKET;
    if (f & (AIR_E2K_D_IBRANCH | AIR_E2K_D_DISP | AIR_E2K_D_LDISP)) {
      int64_t dest = (int64_t)offset + (int64_t)d[AIR_E2K_DEC_DELTA];
      CHECK(dest >= 0 && (uint64_t)dest < length && !(dest & 7));
      CHECK(!air_e2k_target_padding(entry + (size_t)dest));
      marks[dest / 8] |= TARGET;
      ++targets;
    }
    for (unsigned ch = 0; ch < 6; ++ch) {
      if (!(d[AIR_E2K_DEC_CHANNELS] & (1u << ch))) continue;
      CHECK(d[AIR_E2K_DEC_HEADER + AIR_E2K_DEC_STRIDE * ch + AIR_E2K_DEC_NAME]);
      ++slots;
    }
    ++packets;
    offset += n;
  }
  /* Forward and backward branches both need an actual packet start,
   * not just an aligned address that could point into an LTS word. */
  for (offset = 0; offset < length; offset += 8)
    CHECK(marks[offset / 8] != TARGET);
  size_t consumed = 0;
  if (chunk) {
    size_t names = 0;
    consumed = label_chunk(chunk, avail, entry, length, marks, &names);
    CHECK(consumed && names);
    labels += names;
    ++labelled;
  }
  free(marks);
  ++functions;
  return consumed;
}

static void scan(const uint8_t *b, size_t size) {
  CHECK(size > HEADER && b[2] == 12 && !memcmp(b + 4, "E2K", 4));
  uint64_t module_size = number(b + 24, 8);
  if (module_size != size) {
    /* HCRT2.BIN may carry an appended AIRJTLF1 JIT-inline trailer: validate
     * its exact magic and record byte count so trailing garbage still fails. */
    CHECK(module_size > HEADER && size >= module_size + 24);
    CHECK(number(b + size - 24, 8) == UINT64_C(0x31464c544a524941));
    uint64_t jcnt = number(b + size - 16, 8), jrec = number(b + size - 8, 8);
    CHECK(jcnt > 0 && jcnt <= 1024 && jrec > 0 && jrec <= 4096);
    CHECK(module_size + jcnt * jrec + 24 == size);
    size = (size_t)module_size;
  }
  uint64_t patch = number(b + 16, 8);
  CHECK(patch > HEADER && patch < size);
  size_t end = (size_t)patch - HEADER;
  int saw_uf = 0, saw_formatter = 0;
  for (size_t i = (size_t)patch;;) {
    context = "patch";
    offset = i;
    CHECK(i < size);
    unsigned type = b[i++];
    if (!type) break;
    CHECK(size - i >= 4);
    uint64_t site = number(b + i, 4), extra = 0;
    i += 4;
    if ((type >= 2 && type <= 12) || type == LITERAL64 ||
        type == MODULE64 || type == TEXT_EXPORT || type == LABELLED_EXPORT) {
      CHECK(size - i >= 4);
      extra = number(b + i, 4);
      i += 4;
    }
    const char *name = (const char *)b + i;
    const uint8_t *nul = memchr(b + i, 0, size - i);
    CHECK(nul);
    i = (size_t)(nul - b) + 1;
    if (type == TEXT_EXPORT || type == LABELLED_EXPORT) {
      CHECK(*name && site <= end && extra <= end - site);
      context = name;
      offset = 0;
      i += text(b + HEADER, (size_t)site, (size_t)extra,
                type == LABELLED_EXPORT ? b + i : NULL, size - i);
      saw_uf |= !strcmp(name, "Uf");
      saw_formatter |= !strcmp(name, "E2kDumpBundles");
      continue;
    }
    /* Mirror the ON-DISK sizes, not host structs. Heap records carry a
     * reference count in site and data heaps additionally embed bytes. */
    if (type >= 20 && type <= 24) {
      if (type == 21 || type == 22) {
        CHECK(size - i >= 4);
        i += 4;
      } else if (type == 23 || type == 24) {
        CHECK(size - i >= 8);
        uint64_t bytes = number(b + i, 8);
        i += 8;
        CHECK(bytes <= size - i);
        i += (size_t)bytes;
      }
      size_t stride = type == 20 ? 4 : 8;
      CHECK(site <= (size - i) / stride);
      i += stride * (size_t)site;
    } else {
      CHECK((type >= 2 && type <= 14) || (type >= 16 && type <= 19) ||
            (type >= 25 && type <= 27) || type == LITERAL64 || type == MODULE64);
    }
  }
  CHECK(functions && packets && slots && targets && saw_uf && saw_formatter);
}

int main(int argc, char **argv) {
  check_label_format();
  CHECK(argc == 2);
  FILE *fp = fopen(argv[1], "rb");
  CHECK(fp && !fseek(fp, 0, SEEK_END));
  long length = ftell(fp);
  CHECK(length > HEADER && !fseek(fp, 0, SEEK_SET));
  size_t size = (size_t)length;
  uint8_t *b = malloc(size);
  CHECK(b && fread(b, 1, size, fp) == size && !fclose(fp));
  scan(b, size);
  free(b);
  printf("PASS: HCRT e2k text: %zu named functions, %zu packets, "
         "%zu occupied slots, %zu local targets, %zu source labels in %zu functions\n",
         functions, packets, slots, targets, labels, labelled);
  return 0;
}
