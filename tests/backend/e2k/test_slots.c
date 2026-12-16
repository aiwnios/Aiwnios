// Exercise the real C boot relocations without a guest or compiler heap.
#undef NDEBUG
#include <assert.h>
#include "c/loader.c"

#if !AIWN_ARCH_E2K
#  error "This fixture must use the e2k loader"
#endif

_Thread_local CTask *Fs;
static CHashExport target = {.base.type = HTT_EXPORT_SYS_SYM};

CHash *HashFind(char *name, CHashTable *table, int64_t type, int64_t inst) {
  (void)table;
  (void)type;
  (void)inst;
  return strcmp(name, "BeyondImage") ? &target.base : NULL;
}

CHash *HashSingleTableFind(char *name, CHashTable *table, int64_t type, int64_t inst) {
  (void)name;
  (void)table;
  (void)type;
  (void)inst;
  return NULL;
}

void HashAdd(CHash *h, CHashTable *table) {
  (void)table;
  assert(h->type == HTT_IMPORT_SYS_SYM2);
  assert(!strcmp(h->str, "BeyondImage"));
  free(h->str);
  free(h);
}

void HashRemove(CHash *h, CHashTable *table) {
  (void)h;
  (void)table;
  abort();
}

void *__AIWNIOS_MAlloc(int64_t size, void *owner) {
  (void)owner;
  return malloc(size);
}
void *__AIWNIOS_CAlloc(int64_t size, void *owner) {
  (void)owner;
  return calloc(1, size);
}
char *__AIWNIOS_StrDup(char *str, void *owner) {
  (void)owner;
  return strdup(str);
}
int SetWriteNP(int on) {
  return on;
}
void AIWNIOS_throw(uint64_t code) {
  fprintf(stderr, "e2k slot fixture: unexpected throw %.8s\n", (char *)&code);
  abort();
}

static char *Import(char *p, uint8_t kind, int32_t site, int32_t addend,
                    const char *name) {
  *p++ = kind;
  memcpy(p, &site, sizeof(site));
  memcpy(p + 4, &addend, sizeof(addend));
  return stpcpy(p + 8, name) + 1;
}

static const char *Slot(const void *p) {
  int64_t args[] = {(intptr_t)p};
  return (const char *)(intptr_t)STK_AiwnE2kSlotName(args);
}

int main(void) {
  enum { IMAGE_BYTES = 2048, NAMES = 96 };
  static _Alignas(8) char image[8192], original[8192];
  CTask task = {0};
  Fs = &task;
  target.val = image + 1000;
  char *patch = image + IMAGE_BYTES;
  E2kSlotBuild truncated = {0}, build = {0};

  assert(!Slot(image));
  char *last = Import(patch, IET_IMM_I64, 0, 0, "NotCommitted");
  memcpy(original, image, sizeof(image));
  assert(!LoadPass1(patch, image, 0, last, &truncated, original));
  free(truncated.slots);
  assert(!Slot(image));

  char *p = Import(patch, IET_IMM_I64, 8, 0, "Alpha");
  p = Import(p, IET_IMM_I64, 16, 0, ""); // valid grouped patch; no name written
  p = Import(p, AIWN_IET_E2K_LITERAL64, 24, 0, "InstructionLiteral");
  p = Import(p, IET_IMM_I64, 32, 17, "Beta");
  p = Import(p, IET_IMM_I64, 40, 0, "ConflictA");
  p = Import(p, IET_IMM_I64, 40, 0, "ConflictB");
  p = Import(p, IET_IMM_I64, 48, 0, "Repeat");
  p = Import(p, IET_IMM_I64, 48, 0, "Repeat");
  p = Import(p, IET_IMM_I64, 57, 0, "Misaligned");
  p = Import(p, IET_IMM_I64, IMAGE_BYTES, 0, "BeyondImage");
  for (int i = NAMES - 1; i >= 0; --i) {
    char name[16];
    snprintf(name, sizeof(name), "Import%02d", i);
    p = Import(p, IET_IMM_I64, 128 + i * 8, 0, name);
  }
  p = Import(p, IET_IMM_I64, 0, 0, "ZeroOffset");
  *p++ = IET_END; // no extra padding byte
  assert(p < image + sizeof(image));
  memcpy(original, image, sizeof(image));

  assert(LoadPass1(patch, image, 0, p, &build, original));
  assert(READ_NUM(image + 8, uintptr_t) == (uintptr_t)target.val);
  assert(READ_NUM(image + 16, uintptr_t) == (uintptr_t)target.val);
  assert(READ_NUM(image + 32, uintptr_t) == (uintptr_t)target.val + 17);
  E2kSlotsPublish(&build);
  free(build.slots);
  // Neither the incoming BIN nor the relocated words are the name store.
  memset(original, 0, sizeof(original));
  memset(image, 0, sizeof(image));
  assert(!strcmp(Slot(image), "ZeroOffset"));
  assert(!strcmp(Slot(image + 8), "Alpha"));
  assert(!strcmp(Slot(image + 32), "Beta"));
  assert(!strcmp(Slot(image + 48), "Repeat"));
  assert(!Slot(image + 1) && !Slot(image + 16) && !Slot(image + 24));
  assert(!Slot(image + 40) && !Slot(image + 57) && !Slot(image + IMAGE_BYTES));
  assert(!Slot(NULL) && !Slot((void *)8) && !Slot(target.val));
  for (int i = 0; i < NAMES; ++i) {
    char name[16];
    snprintf(name, sizeof(name), "Import%02d", i);
    assert(!strcmp(Slot(image + 128 + i * 8), name));
  }
  assert(e2k_boot_slots->count == NAMES + 4);
  E2kSlotBuild replacement = {0};
  E2kSlotAdd(&replacement, (uintptr_t)image, "Replacement");
  E2kSlotsPublish(&replacement);
  free(replacement.slots);
  assert(!strcmp(Slot(image), "ZeroOffset"));
  puts("PASS: E2K exact boot import slot names, bounds and lifetime");
}
