#include "aiwn_arch.h"
#if AIWN_ARCH_E2K
#  include "e2k_encode.h"
#endif
#include "aiwn_asm.h"
#include "aiwn_lexparser.h"
#include "aiwn_except.h"
#include "aiwn_fs.h"
#include "aiwn_hash.h"
#include "aiwn_mem.h"
#include "aiwn_sort.h"
#include "hc_ir_mirror.h"
#include "aiwn_que.h"
#include "aiwn_wasm.h"
#include "aiwn_wasm_bundle.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef struct _CHashImport {
  CHash base;
  char *module_base;
  char *module_header_entry;
} _CHashImport;

#define IET_END 0
// AOT asm global-VALUE immediates, deferred until after IET_MAIN (LoadPass2).
#define IET_ASM_IMM_DEREF32 26
#define IET_ASM_IMM_DEREF64 27
#define AOT_DEREF_MAX       256
static char *aot_deref_site[AOT_DEREF_MAX];
static char *aot_deref_slot[AOT_DEREF_MAX];
static int aot_deref_width[AOT_DEREF_MAX];
static int aot_deref_cnt;
// reserved
#define IET_REL_I0      2 // Fictitious
#define IET_IMM_U0      3 // Fictitious
#define IET_REL_I8      4
#define IET_IMM_U8      5
#define IET_REL_I16     6
#define IET_IMM_U16     7
#define IET_REL_I32     8
#define IET_IMM_U32     9
#define IET_REL_I64     10
#define IET_IMM_I64     11
#define IET_REL_RISCV   12
/* AArch64 short call.  The patch word is `BL imm26`, so the linker must
   rewrite bits 25:0 with (target - site) >> 2, not add a 32-bit displacement
   as IET_REL_I32 does for x86 E8 rel32.  Emitted by
   Src/AIWNIOS_CodeGen.HC:AddShortReloc under TARGET_AARCH64. */
#define IET_REL_AARCH64_CALL 28
#define IEF_IMM_NOT_REL 1
// reserved
#define IET_REL32_EXPORT     16
#define IET_IMM32_EXPORT     17
#define IET_REL64_EXPORT     18 // Not implemented
#define IET_IMM64_EXPORT     19 // Not implemented
#define IET_ABS_ADDR         20
#define IET_CODE_HEAP        21 // Not really used
#define IET_ZEROED_CODE_HEAP 22 // Not really used
#define IET_DATA_HEAP        23
#define IET_ZEROED_DATA_HEAP 24 // Not really used
#define IET_MAIN             25
/* 29 and 30 were used by the former per-function WASM image format. */
#define IET_WASM_BUNDLE      31
#define IET_WASM_SYM         32
#define IET_WASM_FUNC        33

#if AIWN_ARCH_E2K
typedef struct {
  uintptr_t site;
  const char *name;
} E2kSlot;

typedef struct {
  E2kSlot *slots;
  size_t count, capacity;
  int failed;
} E2kSlotBuild;

typedef struct {
  size_t count;
  E2kSlot slots[];
} E2kSlotMap;

/* The HCRT is process-lifetime, unlike a compiler heap. Publish one
 * immutable index before running guest initializers (which can enter the
 * command loop). Names don't borrow from the input BIN or mutable code. */
static E2kSlotMap *e2k_boot_slots;

static void E2kSlotAdd(E2kSlotBuild *b, uintptr_t site, const char *name) {
  if (b->failed)
    return;
  if (b->count == b->capacity) {
    if (b->capacity > SIZE_MAX / 2 / sizeof(E2kSlot)) {
      b->failed = 1;
      return;
    }
    size_t cap = b->capacity ? b->capacity * 2 : 64;
    E2kSlot *slots = realloc(b->slots, cap * sizeof(*slots));
    if (!slots) {
      b->failed = 1;
      return;
    }
    b->slots = slots;
    b->capacity = cap;
  }
  b->slots[b->count++] = (E2kSlot){site, name};
}

#define E2K_SLOT_LESS(a, b) ((a).site < (b).site)
AIWN_DEFINE_SORT(E2kSlotSort, E2kSlot, E2K_SLOT_LESS)

static void E2kSlotsPublish(E2kSlotBuild *b) {
  if (b->failed || !b->count ||
      __atomic_load_n(&e2k_boot_slots, __ATOMIC_ACQUIRE))
    return;
  E2kSlotSort(b->slots, b->count);
  size_t count = 0, name_bytes = 0;
  for (size_t i = 0; i < b->count;) {
    const E2kSlot first = b->slots[i++];
    int ambiguous = 0;
    while (i < b->count && b->slots[i].site == first.site)
      ambiguous |= strcmp(first.name, b->slots[i++].name) != 0;
    if (ambiguous)
      continue; // Conflicting records don't establish an exact name.
    size_t bytes = strlen(first.name) + 1;
    if (bytes > SIZE_MAX - name_bytes)
      return;
    name_bytes += bytes;
    b->slots[count++] = first;
  }
  if (!count || name_bytes > SIZE_MAX - sizeof(E2kSlotMap) ||
      count > (SIZE_MAX - sizeof(E2kSlotMap) - name_bytes) / sizeof(E2kSlot))
    return;
  E2kSlotMap *map = malloc(sizeof(*map) + count * sizeof(E2kSlot) + name_bytes);
  if (!map)
    return;
  map->count = count;
  char *names = (char *)(map->slots + count);
  for (size_t i = 0; i < count; ++i) {
    size_t bytes = strlen(b->slots[i].name) + 1;
    memcpy(names, b->slots[i].name, bytes);
    map->slots[i] = (E2kSlot){b->slots[i].site, names};
    names += bytes;
  }
  E2kSlotMap *none = NULL;
  if (!__atomic_compare_exchange_n(&e2k_boot_slots, &none, map, 0,
                                  __ATOMIC_RELEASE, __ATOMIC_RELAXED))
    free(map);
}

int64_t STK_AiwnE2kSlotName(int64_t *words) {
  const uintptr_t site = (uintptr_t)words[0];
  const E2kSlotMap *map = __atomic_load_n(&e2k_boot_slots, __ATOMIC_ACQUIRE);
  if (!map || !site || (site & 7))
    return 0;
  size_t lo = 0, hi = map->count;
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    if (site == map->slots[mid].site)
      return (intptr_t)map->slots[mid].name;
    if (site < map->slots[mid].site)
      hi = mid;
    else
      lo = mid + 1;
  }
  return 0;
}

// Exact-name AND exact-address check: a task may have shadowed a boot
// symbol. In particular, never attach the old body's labels to its replacement.
int64_t STK_AiwnE2kTextInfo(int64_t *words) {
  char *name = (void *)(uintptr_t)words[0], *pc = (void *)(uintptr_t)words[1];
  const char **labels = (void *)(uintptr_t)words[2];
  int64_t *bytes = (void *)(uintptr_t)words[3];
  if (!name || !pc || !labels || !bytes || !Fs) return 0;
  CHashExport *e = (CHashExport *)HashFind(name, Fs->hash_table, HTT_EXPORT_SYS_SYM, 1);
  if (!e || e->val != pc || e->oval || !e->guest_text_bytes) return 0;
  *labels = e->guest_labels;
  *bytes = e->guest_label_bytes;
  return e->guest_text_bytes;
}

// A labelled export adds [U32 byte_count, {U32 code_offset, namez}...].
// Check the entire chunk before retaining a pointer or following the next
// patch. Packet membership is checked separately by the disassembler.
static uint32_t E2kLabelBytes(const char *p, const char *end, uint32_t code) {
  if (end - p < 4) return 0;
  uint32_t size;
  memcpy(&size, p, sizeof size);
  p += 4;
  if (!size || size > (size_t)(end - p)) return 0;
  end = p + size;
  while (p < end) {
    if (end - p < 6 || !p[4]) return 0;
    uint32_t offset;
    memcpy(&offset, p, sizeof offset);
    if ((offset & 7) || offset >= code) return 0;
    p = memchr(p + 4, 0, (size_t)(end - p - 4));
    if (!p) return 0;
    ++p;
  }
  return size;
}

static void PatchE2kLiteral(char *site, uint64_t value, int publish_now) {
  // LTS syllables run backwards within the packet; the bytes in each
  // syllable remain little endian. Sites need only 4-byte alignment.
  uint32_t words[2] = {(uint32_t)(value >> 32), (uint32_t)value};
  memcpy(MemGetWritePtr(site), words, sizeof words);
  // Initial relocations are published once for the whole module just
  // before LoadPass2. Only deferred symbol rebinding patches live code.
  if (publish_now) {
    char *exec = MemGetExecPtr(site);
    AIWN_CLEAR_CACHE(exec, exec + sizeof words);
  }
}
#endif

static int64_t Is12Bit(int64_t i) {
  return i >= -(1 << 11) && i <= (1 << 11) - 1;
}

/* patch an AArch64 `B`/`BL imm26` instruction in place.  Keep the
   original opcode bits (distinguishing B from BL) and rewrite only the
   signed 26-bit word displacement. */
static void PatchAArch64Branch(char *site, int64_t target) {
  uint32_t word;
  memcpy(&word, MemGetWritePtr(site), sizeof word);
  int64_t delta = target - (int64_t)(uintptr_t)site;
  word = (word & 0xfc000000u) | ((uint32_t)(delta >> 2) & 0x03ffffffu);
  memcpy(MemGetWritePtr(site), &word, sizeof word);
  AIWN_CLEAR_CACHE(MemGetExecPtr(site),
                          (char *)MemGetExecPtr(site) + sizeof word);
}

static void LoadOneImport(char **_src, char *module_base, int64_t ld_flags,
                          const char *buf_end) {
  char *src = *_src, *ptr2, *st_ptr;
  int64_t i, etype = -1, offset;
  CHashExport *tmpex = NULL;
  int64_t first = 1;
  // GNU extension, copied from TINE(https://github.com/eb-lan/TINE)
  // it compiles down to a mov call anyway so it doesn't hurt speed
#define READ_NUM(x, T)                                                         \
  ({                                                                           \
    T ret;                                                                     \
    memcpy(&ret, x, sizeof(T));                                                \
    ret;                                                                       \
  })
  while ((!buf_end || src < buf_end) && (etype = (unsigned char)*src++)) {
    char *entry_start = src - 1;
#if AIWN_ARCH_E2K
    // Only unnamed ordinary imports continue an existing symbol group.
    // ABS_ADDR, DATA_HEAP and MODULE64 also have empty names.
    if (!first && (etype < IET_REL_I0 || etype > IET_REL_RISCV)) {
      *_src = entry_start;
      return;
    }
#endif
    if (buf_end && buf_end - src < 4) {
      *_src = (char *)buf_end;
      return;
    }
    i = READ_NUM(src, int32_t);
    src += 4;
    switch (etype) {
    case IET_REL_I0 ... IET_REL_RISCV:
#if AIWN_ARCH_E2K
    case AIWN_IET_E2K_LITERAL64:
#endif
    case IET_REL_AARCH64_CALL:
      if (buf_end && buf_end - src < 4) {
        *_src = (char *)buf_end;
        return;
      }
      offset = READ_NUM(src, int32_t);
      src += 4;
      break;
    default:
      offset = 0;
    }
    st_ptr = src;
    if (buf_end) {
      char *nul = memchr(st_ptr, 0, (size_t)(buf_end - st_ptr));
      if (!nul) {
        *_src = (char *)buf_end;
        return;
      }
      src = nul + 1;
    } else {
      src += strlen(st_ptr) + 1;
    }
    if (*st_ptr) {
      if (!first) {
        *_src = entry_start;
        return;
      } else {
        first = 0;
        if (!(tmpex = (CHashExport *)HashFind(
                  st_ptr, Fs->hash_table,
                  HTT_FUN | HTT_GLBL_VAR | HTT_EXPORT_SYS_SYM, 1))) {
          printf("Unresolved Reference:%s\n", st_ptr);
          _CHashImport *tmpiss;
          *(tmpiss = A_MALLOC(sizeof(_CHashImport), NULL)) = (_CHashImport){
              .base =
                  {
                      .str = A_STRDUP(st_ptr, NULL),
                      .type = HTT_IMPORT_SYS_SYM2,
                  },
              .module_header_entry = entry_start,
              .module_base = module_base,
          };
          HashAdd(&tmpiss->base, Fs->hash_table);
        }
      }
    }
// same thing as above(avoiding strict aliaing stuff).
#define OFF(T) (i - (int64_t)ptr2 - sizeof(T))
#if !AIWN_ARCH_WASM
#  define REL(T)                                                               \
    {                                                                          \
      size_t off = OFF(T);                                                     \
      memcpy(MemGetWritePtr(ptr2), &off, sizeof(T));                           \
      AIWN_CLEAR_CACHE(MemGetExecPtr(ptr2),                             \
                              (char *)MemGetExecPtr(ptr2) + sizeof(T));        \
    }
#  define IMM(T)                                                               \
    {                                                                          \
      memcpy(MemGetWritePtr(ptr2), &i, sizeof(T));                             \
      AIWN_CLEAR_CACHE(MemGetExecPtr(ptr2),                             \
                              (char *)MemGetExecPtr(ptr2) + sizeof(T));        \
    }
#else
#  define REL(T)                                                               \
    {                                                                          \
      size_t off = OFF(T);                                                     \
      memcpy(MemGetWritePtr(ptr2), &off, sizeof(T));                           \
    }
#  define IMM(T)                                                               \
    {                                                                          \
      memcpy(MemGetWritePtr(ptr2), &i, sizeof(T));                             \
    }

#endif
    if (tmpex) {
      size_t patch_sz = 0;
      switch (etype) {
      case IET_REL_I8:
      case IET_IMM_U8:
        patch_sz = 1;
        break;
      case IET_REL_I16:
      case IET_IMM_U16:
        patch_sz = 2;
        break;
      case IET_REL_I32:
      case IET_IMM_U32:
      case 13:
      case IET_ASM_IMM_DEREF32:
      case IET_REL_AARCH64_CALL:
        patch_sz = 4;
        break;
      case IET_REL_I64:
      case IET_IMM_I64:
#if AIWN_ARCH_E2K
      case AIWN_IET_E2K_LITERAL64:
#endif
      case 14:
      case IET_ASM_IMM_DEREF64:
      case IET_REL_RISCV:
        patch_sz = 8;
        break;
      default:
        patch_sz = 0;
        break;
      }
      if (buf_end && patch_sz > 0) {
        size_t mod_len = (size_t)(buf_end - module_base);
        if (i < 0 || (uint64_t)i > mod_len || mod_len - (uint64_t)i < patch_sz) {
          *_src = (char *)buf_end;
          return;
        }
      }
      ptr2 = module_base + i;
      if (tmpex->base.type & HTT_FUN)
        i = (int64_t)(uintptr_t)aiwn_publish_code_ptr(((CHashFun *)tmpex)->fun_ptr);
      else if (tmpex->base.type & HTT_GLBL_VAR)
        i = (int64_t)(uintptr_t)((CHashGlblVar *)tmpex)->data_addr;
      else
        i = (int64_t)(uintptr_t)aiwn_publish_code_ptr(tmpex->val);
      i += offset;
      switch (etype) {
      case IET_REL_I8:
        REL(char);
        break;
      case IET_REL_I16:
        REL(int16_t);
        break;
      case IET_REL_I32:
        REL(int32_t);
        break;
      case IET_REL_I64:
        REL(int64_t);
        break;
      case IET_IMM_U8:
        IMM(int8_t);
        break;
      case IET_IMM_U16:
        IMM(int16_t);
        break;
      case IET_IMM_U32:
        IMM(uint32_t);
        break;
      case IET_IMM_I64:
        IMM(int64_t);
        break;
#if AIWN_ARCH_E2K
      case AIWN_IET_E2K_LITERAL64:
        PatchE2kLiteral(ptr2, (uint64_t)i, buf_end == NULL);
        break;
#endif
      case 13:
      case 14: // IET_ASM_IMM32 / IET_ASM_IMM64
        if (etype == 13) {
          IMM(int32_t);
        } else {
          IMM(int64_t);
        }
        break;
      case IET_ASM_IMM_DEREF32:
      case IET_ASM_IMM_DEREF64: {
        // i is the slot ADDRESS; its value is filled by IET_MAIN in LoadPass2.
        if (aot_deref_cnt < AOT_DEREF_MAX) {
          aot_deref_site[aot_deref_cnt] = ptr2;
          aot_deref_slot[aot_deref_cnt] = (char *)i;
          aot_deref_width[aot_deref_cnt] =
              (etype == IET_ASM_IMM_DEREF32) ? 4 : 8;
          aot_deref_cnt++;
        }
        break;
      }
      case IET_REL_AARCH64_CALL:
        PatchAArch64Branch(ptr2, i);
        break;
      case IET_REL_RISCV: {
        /*
         * AUIPC d,X
         *
         * X==1
         * JALR reta,low12
         *
         * X==2
         * ADDI d,d,low12
         */
        int64_t idx = (char *)i - (char *)ptr2;
        int64_t low12 = idx - (idx & ~((1 << 12) - 1));
        // patch through the RW alias; the module may live in a W^X
        // dual mapping on OpenBSD/NetBSD.
        char *rw = MemGetWritePtr(ptr2);
        int32_t hi, lo;
        memcpy(&hi, rw, sizeof hi);
        memcpy(&lo, rw + 4, sizeof lo);
        switch (hi >> 12) {
        default:
        case 1:
        case 2: {
          hi &= 0xfff;
          if (Is12Bit(low12)) { /*Chekc for bit 12 being set*/
            hi |= (idx >> 12) << 12;
            lo |= low12 << 20;
          } else {
            hi |= ((idx >> 12) + 1) << 12;
            lo |= low12 << 20;
          }
          memcpy(rw, &hi, sizeof hi);
          memcpy(rw + 4, &lo, sizeof lo);
          AIWN_CLEAR_CACHE(MemGetExecPtr(ptr2),
                                  (char *)MemGetExecPtr(ptr2) + 8);
          break;
        }
        }
      }
      }
#undef OFF
#undef REL
#undef IMM
    }
#if AIWN_ARCH_E2K
    // The writer uses one explicitly named record per LTS pair.
    if (etype == AIWN_IET_E2K_LITERAL64) {
      *_src = src;
      return;
    }
#endif
  }
#if AIWN_ARCH_E2K
  // Leave the actual end record for LoadPass1 even when it is the very
  // last byte in the file. Reaching buf_end *without* one is truncated.
  if (etype == IET_END) {
    *_src = src - 1;
    return;
  }
#endif
  if (buf_end && src >= buf_end)
    *_src = (char *)buf_end;
  else
    *_src = src - 1;
}

static void SysSymImportsResolve2(char *st_ptr, int64_t ld_flags) {
  _CHashImport *tmpiss;
  char *ptr;
  int old = SetWriteNP(0);
  while ((tmpiss = (_CHashImport *)HashSingleTableFind(
              st_ptr, Fs->hash_table, HTT_IMPORT_SYS_SYM2, 1)) != NULL) {
    ptr = tmpiss->module_header_entry;
    LoadOneImport(&ptr, tmpiss->module_base, ld_flags, NULL);
    HashRemove(&tmpiss->base, Fs->hash_table);
    tmpiss->base.type = HTT_INVALID;
  }
  SetWriteNP(old);
}

static bool LoadPass1(char *src, char *module_base, int64_t ld_flags,
                      const char *buf_end
#if AIWN_ARCH_E2K
                      , E2kSlotBuild *slots, const char *original_data
#endif
                      ) {
  char *ptr2, *ptr3, *st_ptr;
  int64_t i, j, cnt, etype = -1;
  CHashExport *tmpex = NULL;
  aot_deref_cnt = 0;
#if AIWN_ARCH_E2K
  const int64_t image_bytes = src - module_base;
#endif
  while (src < buf_end && (etype = (unsigned char)*src++)) {
    if (buf_end - src < 4)
      return false;
    i = READ_NUM(src, int32_t);
    src += 4;
    switch (etype) {
#if AIWN_ARCH_E2K
    case AIWN_IET_E2K_LABELLED_EXPORT:
    case AIWN_IET_E2K_TEXT_EXPORT: {
      if (buf_end - src < 6 || !src[4])
        throw(READ_NUM("BINM", int32_t));
      uint32_t bytes = READ_NUM(src, uint32_t);
      if (i < 0 || (i & 7) || bytes < 8 || (bytes & 7) ||
          i + (int64_t)bytes > image_bytes ||
          !memchr(src + 4, 0, (size_t)(buf_end - src - 4)))
        throw(READ_NUM("BINM", int32_t));
      src += 4;
      break;
    }
    case AIWN_IET_E2K_MODULE64:
    case AIWN_IET_E2K_LITERAL64:
      if (buf_end - src < 5 || i < 0 || (i & 3) || i > image_bytes - 8)
        throw(READ_NUM("BINM", int32_t));
      if (etype == AIWN_IET_E2K_MODULE64) {
        int32_t off = READ_NUM(src, int32_t);
        if (src[4] || off < 0 || off >= image_bytes)
          throw(READ_NUM("BINM", int32_t));
        PatchE2kLiteral(module_base + i, (uintptr_t)module_base + (uint32_t)off, 0);
        src += 5;
        continue;
      }
      if (!src[4] || !memchr(src + 4, 0, (size_t)(buf_end - src - 4)))
        throw(READ_NUM("BINM", int32_t));
      src -= 5; // hand the complete named record to the import resolver
      LoadOneImport(&src, module_base, ld_flags, buf_end);
      continue;
#endif
    case IET_REL_I0 ... IET_REL_RISCV:
    case IET_REL_AARCH64_CALL:
      if (buf_end - src < 4)
        return false;
      src += 4;
      break;
    }
    st_ptr = src;
    char *nul = memchr(st_ptr, 0, (size_t)(buf_end - st_ptr));
    if (!nul)
      return false;
    src = nul + 1;
    switch (etype) {
#if AIWN_ARCH_E2K
    case AIWN_IET_E2K_LABELLED_EXPORT:
    case AIWN_IET_E2K_TEXT_EXPORT:
#endif
    case IET_REL32_EXPORT:
    case IET_IMM32_EXPORT:
    case IET_REL64_EXPORT:
    case IET_IMM64_EXPORT:
      if (etype != IET_IMM32_EXPORT && etype != IET_IMM64_EXPORT)
        i = (int64_t)((uint64_t)i + (uintptr_t)module_base);
      *(tmpex = A_MALLOC(sizeof(CHashExport), NULL)) = (CHashExport){
          .base =
              {
                  .str = A_STRDUP(st_ptr, NULL),
                  .type = HTT_EXPORT_SYS_SYM,
              },
          .val = (char *)(intptr_t)i,
      };
#if AIWN_ARCH_E2K
      if (etype == AIWN_IET_E2K_TEXT_EXPORT || etype == AIWN_IET_E2K_LABELLED_EXPORT)
        tmpex->guest_text_bytes = READ_NUM(st_ptr - 4, uint32_t);
      if (etype == AIWN_IET_E2K_LABELLED_EXPORT) {
        uint32_t n = E2kLabelBytes(src, buf_end, tmpex->guest_text_bytes);
        if (!n) throw(READ_NUM("BINM", int32_t));
        tmpex->guest_labels = src + 4;
        tmpex->guest_label_bytes = n;
        src += 4 + (size_t)n;
      }
#endif
      HashAdd(&tmpex->base, Fs->hash_table);
      SysSymImportsResolve2(st_ptr, ld_flags);
      break;
    case IET_REL_I0 ... IET_REL_RISCV:
    case IET_REL_AARCH64_CALL:
    case 13:
    case 14: // IET_ASM_IMM32 / IET_ASM_IMM64
    case IET_ASM_IMM_DEREF32:
    case IET_ASM_IMM_DEREF64:
#if AIWN_ARCH_E2K
      if (slots && etype == IET_IMM_I64 && *st_ptr &&
          i >= 0 && !(i & 7) && i <= image_bytes - 8) {
        // Names come from the original validated patch stream, not from
        // the relocated slot contents or a nearest-address search.
        const char *entry = st_ptr - 9;
        const char *original = original_data + (entry - module_base);
        if (!memcmp(original, entry, (size_t)(nul - entry) + 1))
          E2kSlotAdd(slots, (uintptr_t)(module_base + i), original + 9);
      }
#endif
      src = (etype == IET_REL_AARCH64_CALL || etype <= IET_REL_RISCV)
                ? (st_ptr - 9)
                : (st_ptr - 5);
      LoadOneImport(&src, module_base, ld_flags, buf_end);
      if (src > buf_end)
        return false;
      break;
    case IET_ABS_ADDR:
      cnt = i;
      if (cnt < 0 || (uint64_t)cnt > (uint64_t)(buf_end - src) / 4)
        return false;
      for (j = 0; j < cnt; j++) {
        int32_t rel = READ_NUM(src, int32_t);
        src += 4;
        if (rel < 0 || (size_t)rel + sizeof(int64_t) > (size_t)(buf_end - module_base))
          return false;
        ptr2 = module_base + rel;
        // Changed to 64bit by nroot
        uint64_t off = 0;
        memcpy(&off, ptr2, sizeof(uint64_t));
        off += (uintptr_t)module_base;

        // MemGetWritePtr for OpenBSD sexy mapping,ask nroot
        memcpy(MemGetWritePtr(ptr2), &off, sizeof(uint64_t));
      }
      break;
    case IET_CODE_HEAP:
    case IET_ZEROED_CODE_HEAP:
      if (buf_end - src < 4)
        return false;
      {
        int32_t hsz = READ_NUM(src, int32_t);
        src += 4;
        if (hsz < 0 || hsz > (64 * 1024 * 1024))
          return false;
        if (i < 0 || (uint64_t)i > (uint64_t)(buf_end - src) / 8)
          return false;
        ptr3 = hsz ? A_CALLOC(hsz, NULL) : NULL;
      }
    end:
      if (*st_ptr) {
        *(tmpex = A_CALLOC(sizeof(CHashExport), NULL)) = (CHashExport){
            .base =
                {
                    .str = A_STRDUP(st_ptr, NULL),
                    .type = HTT_EXPORT_SYS_SYM,
                },
            .val = ptr3,
        };
        HashAdd(&tmpex->base, Fs->hash_table);
      }
      cnt = i;
      if (cnt < 0 || (uint64_t)cnt > (uint64_t)(buf_end - src) / 8)
        return false;
      for (j = 0; j < cnt; j++) {
        int32_t rel = READ_NUM(src, int32_t);
        src += 4;
        int64_t off = READ_NUM(src, int32_t);
        src += 4;
        if (rel < 0 || (size_t)rel + sizeof(int64_t) > (size_t)(buf_end - module_base))
          return false;
        ptr2 = module_base + rel;
        uint64_t val = (uint64_t)off + (uintptr_t)ptr3;
        memcpy(MemGetWritePtr(ptr2), &val,
               sizeof(uint64_t)); // MemGetWritePtr for OpenBSD
      }
      break;
    case IET_DATA_HEAP:
    case IET_ZEROED_DATA_HEAP:
      if (buf_end - src < 8)
        return false;
      cnt = READ_NUM(src, int64_t);
      src += 8;
      if (cnt < 0 || cnt > buf_end - src)
        return false;
      ptr3 = (cnt > 0) ? A_CALLOC(cnt, NULL) : NULL;
      if (cnt > 0 && ptr3)
        memcpy(MemGetWritePtr(ptr3), src, cnt); // MemGetWritePtr For openBSD
      src += cnt;
      goto end;
    }
  }
  return etype == IET_END;
}

static void LoadPass2(char *src, char *module_base, const char *buf_end) {
  char *st_ptr;
  int64_t i, etype, cnt2;
#if AIWN_ARCH_E2K
  const int64_t image_bytes = src - module_base;
#endif
  void (*fptr)(void);
  while (src < buf_end && (etype = (unsigned char)*src++)) {
    if (buf_end - src < 4)
      return;
    i = READ_NUM(src, int32_t);
    src += 4;
    switch (etype) {
#if AIWN_ARCH_E2K
    case AIWN_IET_E2K_LABELLED_EXPORT:
    case AIWN_IET_E2K_TEXT_EXPORT:
    case AIWN_IET_E2K_MODULE64:
    case AIWN_IET_E2K_LITERAL64:
#endif
    case IET_REL_I0 ... IET_REL_RISCV:
    case IET_REL_AARCH64_CALL:
      // Special has form [BINOFF,OFFSET]
      if (buf_end - src < 4)
        return;
      src += 4;
    }
    st_ptr = src;
    char *nul = memchr(st_ptr, 0, (size_t)(buf_end - st_ptr));
    if (!nul)
      return;
    src = nul + 1;
    switch (etype) {
#if AIWN_ARCH_E2K
    case AIWN_IET_E2K_LABELLED_EXPORT: {
      uint32_t n = E2kLabelBytes(src, buf_end, READ_NUM(st_ptr - 4, uint32_t));
      if (!n) throw(READ_NUM("BINM", int32_t));
      src += 4 + (size_t)n;
      break;
    }
#endif
    case IET_MAIN:
#if AIWN_ARCH_E2K
      if (i < 0 || i >= image_bytes || (i & 7) ||
          air_e2k_target_padding((uintptr_t)(module_base + i)))
        throw(READ_NUM("BINM", int32_t));
#else
      if (i < 0 || i >= buf_end - module_base)
        return;
#endif
      fptr = (void (*)(void))(module_base + i);
      SetWriteNP(1);
      FFI_CALL_TOS_0(fptr);
      SetWriteNP(0);
      break;
    case IET_ABS_ADDR:
      if (i < 0 || (uint64_t)i > (uint64_t)(buf_end - src) / sizeof(int32_t))
        return;
      src += sizeof(int32_t) * (uint64_t)i;
      break;
    case IET_CODE_HEAP:
    case IET_ZEROED_CODE_HEAP: {
      // The e2k loader consumes the same (site, addend) pairs as
      // LoadPass1 for both heap kinds. Legacy modules use a site list.
      const size_t stride = AIWN_ARCH_E2K ? 8 : sizeof(int32_t);
      if (i < 0 || buf_end - src < 4 ||
          (uint64_t)i > (uint64_t)(buf_end - src - 4) / stride)
        return;
      src += 4 + stride * (uint64_t)i;
      break;
    }
    case IET_DATA_HEAP:
    case IET_ZEROED_DATA_HEAP:
      if (buf_end - src < 8)
        return;
      cnt2 = READ_NUM(src, int64_t);
      if (i < 0 || cnt2 < 0 || cnt2 > buf_end - src - 8 ||
          (uint64_t)i > (uint64_t)(buf_end - src - 8 - cnt2) / (sizeof(int32_t) * 2))
        return;
      // I64 size
      // U8 data[cnt2];
      // union {I32 ptr,I32 offset}[i]
      src += 8 + sizeof(int32_t) * (uint64_t)i * 2 + (uint64_t)cnt2;
      break;
    }
  }
}

static void LoadPass3(void) {
  for (int j = 0; j < aot_deref_cnt; j++) {
    uint64_t v = 0;
    memcpy(&v, aot_deref_slot[j], sizeof v);
    if (aot_deref_width[j] == 4) {
      uint32_t v32 = (uint32_t)v;
      memcpy(MemGetWritePtr(aot_deref_site[j]), &v32, 4);
    } else {
      memcpy(MemGetWritePtr(aot_deref_site[j]), &v, 8);
    }
#if !AIWN_ARCH_WASM
    AIWN_CLEAR_CACHE(MemGetExecPtr(aot_deref_site[j]),
                            (char *)MemGetExecPtr(aot_deref_site[j]) +
                                aot_deref_width[j]);
#endif
  }
  aot_deref_cnt = 0;
}

/*
class CBinFile
{//$LK,"Bin File Header Generation",A="FF:::/Compiler/CMain.HC,16 ALIGN"$ by
compiler. U16	jmp; U8	module_align_bits, reserved; U32	bin_signature; I64	org,
  patch_table_offset, //$LK,"Patch Table
Generation",A="FF:::/Compiler/CMain.HC,IET_ABS_ADDR"$ file_size;
};
 */
typedef struct __attribute__((packed)) CBinFile {
  uint16_t jmp;
  int8_t module_align_bits, reserved;
  // This is OX86,OARM,ARM\0,X86\0,RV64,E2K\0, used to be bin_signature (TOSB)
  // This is because OpenBSD uses FS instread of GS for HolyFs/HolyGs and needs
  // to be rewritten, if it's none of the above, it's a previous version of the
  // binary
  union {
    char abi[4];
    uint32_t bin_signature;
  };
  int64_t org, patch_table_offset, file_size;
  char data[];
} CBinFile;

#if defined(__x86_64__) && AIWN_CAP_TLS_FS_SEGMENT
typedef char xmm __attribute__((vector_size(16), aligned(1)));
_Static_assert('e' == 0x65, "ASCII 'e' encoding required");

// this takes less time than you think it does
static void RewriteSegments(CBinFile *bin) {
  // [header][code][patch table]
  char *start = bin->data, *end = bin->data + bin->patch_table_offset;
  char *p;
  uint64_t w;
  int m, n;
  // 9 byte instruction
  for (p = start; p + 9 <= end; p += n) {
    while (p + 9 + 16 <= end) {
      //                                     why is it eeeeeeeing
      //                                 1. why wouldn't it (eeeeeee)
      //                     2. if you were smart, you'd be doing the same thing
      if ((m = __builtin_ia32_pmovmskb128(*(xmm *)p ==
                                          *(xmm *)"eeeeeeeeeeeeeeee"))) {
        m = __builtin_ctzll(m);
        p += m;
        break;
      } else {
        p += 16;
      }
    }

    //   we're checking for the following expression in non-obsd hcrt's:
    // 0x65 ==  p[0]         && // gs segment register prefix
    // 0x48 == (p[1] & 0xFB) && // rex.w (and ignore rex.r w/ mask)
    // 0x8B ==  p[2]         && // movq reg/mem -> reg
    // 0x04 == (p[3] & 0xFC) && // mod/rm: sib -> reg
    // 0x25 ==  p[4]         && // sib disp32
    // 0xF0 == (p[5] & 0xF0) && // Fs displacement is F0, Gs is F8
    // ... rest of disp32 little-endian (0)
    w = READ_NUM(p, uint64_t) & __builtin_bswap64(0xFFFBFFC7FFF0FFFF);
    if (w == __builtin_bswap64(0x65488B0425F00000) && !p[8])
      *p = 0x64, n = 9; // rewrite gs to fs, skip instruction
    else
      n = 1;
  }
}
#endif

#include "aiwn_pgo.h"
// Load a .BIN  module from RAM into memory.
void AiwnJitInlineBindHcrt(const void *, size_t, const void *, size_t);

static uintptr_t aiwn_hcrt_start;
static uintptr_t aiwn_hcrt_end;

int AiwnIsHcrtAddr(const void *addr) {
  uintptr_t p = (uintptr_t)addr;
  uintptr_t s = __atomic_load_n(&aiwn_hcrt_start, __ATOMIC_ACQUIRE);
  uintptr_t e = __atomic_load_n(&aiwn_hcrt_end, __ATOMIC_ACQUIRE);
  return s && p >= s && p < e;
}

static char *load_module(char *fbuf, int64_t size, int boot_hcrt) {
  // bfh_addr==INVALID_PTR means don't care what load addr.
  int64_t module_align;
  CBinFile *bfh;
  CBinFile *bfh_addr;
  if (size < (int64_t)sizeof(CBinFile)) {
    throw(READ_NUM("BINM", int32_t));
  }
  {
    CBinFile hdr;
    memcpy(&hdr, fbuf, sizeof(hdr));
#if AIWN_ARCH_E2K
    if (hdr.module_align_bits != 12 || hdr.file_size != size ||
        memcmp(hdr.abi, "E2K", sizeof hdr.abi))
      throw(READ_NUM("BINM", int32_t));
#elif AIWN_BIG_ENDIAN
    if (hdr.file_size != size || memcmp(hdr.abi, "S390", sizeof hdr.abi))
      throw(READ_NUM("BINM", int32_t));
#else
    /* Accept only this host's little-endian ABI tags (see CMain.HC). The
     * header's file_size may be shorter than the buffer: HCRT2.BIN can carry
     * an appended JIT-inline footer, but never a truncated module. */
    static const char host_abis[][4] = {
#  if AIWN_ARCH_X86_64
        {'X', '8', '6', 0}, {'O', 'X', '8', '6'},
#  elif AIWN_ARCH_AARCH64
        {'A', 'R', 'M', 0}, {'O', 'A', 'R', 'M'},
#  elif AIWN_ARCH_RISCV64
        {'R', 'V', '6', '4'},
#  elif AIWN_ARCH_WASM
        {'W', 'A', 'S', 'M'},
#  else
#    error "load_module: no BIN ABI tag for this little-endian host"
#  endif
    };
    int abi_ok = 0;
    for (size_t i = 0; i < sizeof host_abis / sizeof *host_abis; i++)
      abi_ok |= !memcmp(hdr.abi, host_abis[i], sizeof hdr.abi);
    if (!abi_ok || hdr.file_size < (int64_t)sizeof(CBinFile) ||
        hdr.file_size > size)
      throw(READ_NUM("BINM", int32_t));
#endif
    if (hdr.module_align_bits < 0 || hdr.module_align_bits > 30 ||
        hdr.patch_table_offset < (int64_t)sizeof(CBinFile) ||
        hdr.patch_table_offset >= size) {
      throw(READ_NUM("BINM", int32_t));
    }
    module_align = (int64_t)(1ULL << (unsigned)hdr.module_align_bits);
    if (!module_align) {
      throw(READ_NUM("BINM", int32_t));
    }
  }
  CHeapCtrl *hc = HeapCtrlInit(NULL, Fs, 1);
  int old = SetWriteNP(0);
  /* Align bfh->data (module_base, rip==0) to a 4 KiB page boundary so
   * page-separated AOT code and writable globals never share a host page. */
  char *raw_buf = A_MALLOC(size + 4096, hc);
  if (!raw_buf) {
    SetWriteNP(old);
    throw(READ_NUM("BINM", int32_t));
  }
  uintptr_t data_off = offsetof(CBinFile, data);
  uintptr_t aligned_data = (((uintptr_t)raw_buf + data_off) + 4095u) & ~(uintptr_t)4095u;
  bfh = (CBinFile *)(aligned_data - data_off);
  memcpy(MemGetWritePtr(bfh), fbuf, size); // MemGetWritePtr(obfh) for

#if defined(__x86_64__) && AIWN_CAP_TLS_FS_SEGMENT
  // OX86, gcc multicharacter literals are big endian
  if (bfh->bin_signature != '68XO')
    RewriteSegments(MemGetWritePtr(bfh));
#endif

  // See $LK,"Patch Table Generation",A="FF:::/Compiler/CMain.HC,IET_ABS_ADDR"$
  bfh_addr = bfh;
  if (boot_hcrt) {
    __atomic_store_n(&aiwn_hcrt_start, (uintptr_t)bfh_addr->data, __ATOMIC_RELEASE);
    __atomic_store_n(&aiwn_hcrt_end, (uintptr_t)bfh_addr + (size_t)size, __ATOMIC_RELEASE);
  }

#if !AIWN_ARCH_WASM
  {
    const char *buf_end = (char *)bfh_addr + size;
#if AIWN_ARCH_E2K
    E2kSlotBuild slots = {0};
    bool valid = LoadPass1((char *)bfh_addr + bfh_addr->patch_table_offset,
                           bfh_addr->data, 0, buf_end,
                           boot_hcrt ? &slots : NULL, fbuf + data_off);
#else
    LoadPass1((char *)bfh_addr + bfh_addr->patch_table_offset, bfh_addr->data,
              0, buf_end);
#endif
    /* A rejected embedded image intentionally keeps raw_buf: LoadPass1 has
     * already published its exports into Fs->hash_table, so freeing it would
     * leave dangling CHash entries until the disk HCRT shadows them. */
    if (boot_hcrt == 2 &&
        !HashSingleTableFind("AiwnEmbeddedHcrtV1", Fs->hash_table, HTT_EXPORT_SYS_SYM, 1)) {
#if AIWN_ARCH_E2K
      free(slots.slots);
#endif
      SetWriteNP(old);
      return NULL;
    }
#if AIWN_ARCH_E2K
    if (valid)
      E2kSlotsPublish(&slots);
    free(slots.slots);
#endif
#if defined(__APPLE__) || AIWN_ARCH_E2K
    // Pass 2 executes initializers. Publish the entire relocated image
    // (not just individual fixups) before the first guest instruction.
    AIWN_CLEAR_CACHE((char *)bfh_addr, (char *)bfh_addr + size);
#endif
    /* The boot image's initializer starts the command loop, so LoadPass2
     * need not return before ordinary JIT compilation begins. */
    if (boot_hcrt) {
      AiwnJitInlineBindHcrt(fbuf, size, bfh_addr->data,
                            (size_t)bfh_addr->patch_table_offset - sizeof *bfh_addr);
      AiwnPgoBindHcrt(fbuf, (size_t)size);
    }
    LoadPass2((char *)bfh_addr + bfh_addr->patch_table_offset, bfh_addr->data,
              buf_end);
    LoadPass3();
  }
#else
  /* LoadMainsWasm installs the single WebAssembly bundle and resolves the
     image's symbol slots before executing its initializers. */
  (void)0;
#endif
  SetWriteNP(old);
  return (char *)bfh_addr;
}

char *Load(char *fbuf, int64_t size) {
  return load_module(fbuf, size, 0);
}

char *AiwnLoadHcrt(char *fbuf, int64_t size) {
  return load_module(fbuf, size, 1);
}

char *AiwnLoadEmbeddedHcrt(char *fbuf, int64_t size) {
  return load_module(fbuf, size, 2);
}

typedef struct ImportSymsState {
  void (*cb)(char *name, void *addr);
} ImportSymsState;

static void import_syms_cb(CHash *h, void *ud) {
  ImportSymsState *st = ud;
  if (h->type & HTT_EXPORT_SYS_SYM) {
    FFI_CALL_TOS_2(st->cb, (int64_t)(uintptr_t)h->str,
                   (int64_t)(uintptr_t)((CHashExport *)h)->val);
  } else if (h->type & HTT_FUN) {
    FFI_CALL_TOS_2(st->cb, (int64_t)(uintptr_t)h->str,
                   (int64_t)(uintptr_t)((CHashFun *)h)->fun_ptr);
  }
}

void ImportSymbolsToHolyC(void (*cb)(char *name, void *addr)) {
  if (AiwnNoImportCached())
    return;
  ImportSymsState st = {cb};
  HashTableForEach(Fs->hash_table, import_syms_cb, &st);
}

typedef struct ImportSymsDirectState {
  HcCHashTable *hc_ht;
  CHeapCtrl *hc;
} ImportSymsDirectState;

static void import_syms_direct_one(ImportSymsDirectState *st, const char *name,
                                   void *addr) {
  if (!name)
    return;
  HcCHash *find = HcHashFind((const uint8_t *)name, st->hc_ht, UINT64_MAX, 1);
  if (find && (find->type & HC_HTT_GLBL_VAR)) {
    ((HcCHashGlblVar *)find)->data_addr = (uint8_t *)addr;
  } else if (find && (find->type & HC_HTT_FUN)) {
    HcCHashFun *fn = (HcCHashFun *)find;
    if (!(fn->base.flags & HC_FF_INTERNAL)) {
      fn->exe_addr = (uint8_t *)addr;
      fn->base.flags &= ~(uint16_t)HC_CF_EXTERN;
    } else if (!HcHashFind((const uint8_t *)name, st->hc_ht,
                           HC_HTT_EXPORT_SYS_SYM, 1)) {
      // _intern HTT_FUN stores an IR opcode in exe_addr rather than a code
      // address; preserve the C fallback symbol (e.g. STK_sqrt for Sqrt) as an
      // export entry so AOT LoadOneImport never jumps to an opcode integer.
      // Insert strictly AFTER `find` in the bucket chain so normal HTG_* lookups
      // still hit the _intern HTT_FUN first (preserving Fs->..., etc.).
      uint64_t idx =
          HcHashMix(HcHashStr((const uint8_t *)name)) & (uint64_t)st->hc_ht->mask;
      for (HcCHash *cur = st->hc_ht->body[idx]; cur; cur = cur->next) {
        if (cur == find) {
          HcCHashExport *ex =
              (HcCHashExport *)A_CALLOC(sizeof(HcCHashExport), st->hc);
          ex->base.base.str = (uint8_t *)A_STRDUP((char *)name, st->hc);
          ex->base.base.type = (uint32_t)HC_HTT_EXPORT_SYS_SYM;
          ex->val = (int64_t)(uintptr_t)addr;
          ex->base.base.next = find->next;
          find->next = &ex->base.base;
          break;
        }
      }
    }
  } else {
    HcCHashExport *ex = (HcCHashExport *)A_CALLOC(sizeof(HcCHashExport), st->hc);
    ex->base.base.str = (uint8_t *)A_STRDUP((char *)name, st->hc);
    ex->base.base.type = (uint32_t)HC_HTT_EXPORT_SYS_SYM;
    ex->val = (int64_t)(uintptr_t)addr;
    HcHashAdd(&ex->base.base, st->hc_ht);
  }
}

static void import_syms_direct_cb(CHash *h, void *ud) {
  ImportSymsDirectState *st = ud;
  if (h->type & HTT_EXPORT_SYS_SYM) {
    import_syms_direct_one(st, h->str, ((CHashExport *)h)->val);
  } else if (h->type & HTT_FUN) {
    import_syms_direct_one(st, h->str, ((CHashFun *)h)->fun_ptr);
  }
}

// Direct C->HcCHashTable symbol import: avoids ~3,000 FFI_CALL_TOS_2 crossings
// into ImportSymbolsCB during bootstrap and every HCRT startup.
void ImportSymbolsToHolyCDirect(void *hc_ht, void *adam_data_heap) {
  if (AiwnNoImportCached() || !hc_ht)
    return;
  ImportSymsDirectState st = {(HcCHashTable *)hc_ht, (CHeapCtrl *)adam_data_heap};
  HashTableForEach(Fs->hash_table, import_syms_direct_cb, &st);
}
#if AIWN_ARCH_WASM
int AiwnWasmLinkBundle(void *ptr, int64_t len, int64_t data_base,
                       int64_t data_len, int64_t base, int64_t nfuncs);
void *AiwnWasmDataBase(void);
static int64_t aiwn_wasm_bundle_base, aiwn_wasm_bundle_n;
int64_t AiwnWasmBundleBase(void) { return aiwn_wasm_bundle_base; }
int64_t AiwnWasmBundleCount(void) { return aiwn_wasm_bundle_n; }
/* Address range of the image's data segment (arena), valid in this process. */
static uintptr_t aiwn_wasm_data_lo, aiwn_wasm_data_hi;
static int64_t aiwn_wasm_mains;

/* Symbol value in THIS process.  Image table indices/data addresses are
   meaningless here, so every image slot is re-resolved by name. */
static void *wasm_sym_value(char *name) {
  CHash *h = HashFind(name, Fs->hash_table,
                      HTT_FUN | HTT_GLBL_VAR | HTT_EXPORT_SYS_SYM, 1);
  if (!h)
    return NULL;
  if (h->type & HTT_FUN)
    return ((CHashFun *)h)->fun_ptr;
  if (h->type & HTT_GLBL_VAR)
    return ((CHashGlblVar *)h)->data_addr;
  return (void *)(uintptr_t)((CHashExport *)h)->val;
}

/* Register an 8-byte image slot.  If the symbol is already defined its value
   is written now; otherwise the import stays in the hash table so a later
   definition (a runtime global created by an IET_MAIN statement) fills it. */
static void wasm_slot_register(char *name, void *slot) {
  if (!name || !*name) {
    /* Unnamed relocation: a raw pointer cell of unknown provenance. */
    *(void **)slot = NULL;
    return;
  }
  void *v = wasm_sym_value(name);
  if (v) {
    *(void **)slot = v;
    return;
  }
  /* Not defined (yet).  Do NOT clear the baked value: most image slots are
     data items, and string literals are recorded with their text as the slot
     "name" -- clearing them would destroy the literal.  A genuine forward
     reference (a runtime global defined by a later IET_MAIN) starts at zero
     and is filled by wasm_export_add when its definition arrives. */
  CHashImport *imp = A_CALLOC(sizeof *imp, NULL);
  imp->base.str = A_STRDUP(name, NULL);
  imp->base.type = HTT_IMPORT_SYS_SYM;
  imp->address = (char **)slot;
  HashAdd(&imp->base, Fs->hash_table);
}

/* An image function: its stable address is bundle_base + ordinal. */
static void wasm_export_add(char *name, int64_t val) {
  CHashExport *e = A_CALLOC(sizeof *e, NULL);
  e->base.str = A_STRDUP(name, NULL);
  e->base.type = HTT_EXPORT_SYS_SYM;
  e->val = (char *)(uintptr_t)val;
  HashAdd(&e->base, Fs->hash_table);
  CHashImport *imp;
  while ((imp = (CHashImport *)HashSingleTableFind(name, Fs->hash_table,
                                                   HTT_IMPORT_SYS_SYM, 1))) {
    *(void **)imp->address = (void *)(uintptr_t)val;
    HashRemove(&imp->base, Fs->hash_table);
    imp->base.type = HTT_INVALID;
  }
}

char *LoadMainsWasm(char *src, char *module_base) {
  char *st_ptr, *table;
  int64_t i, etype, cnt2;
  void (*fptr)(void);
  int64_t image_code_size = ((CBinFile *)module_base)->patch_table_offset -
                            (int64_t)sizeof(CBinFile);
  if (!src)
    src = module_base + ((CBinFile *)module_base)->patch_table_offset;
  module_base = ((CBinFile *)module_base)->data;
  table = src;
  /* Two passes, like the native LoadPass1/2/3 split.  The patch table
     interleaves IET_WASM_SYM with IET_MAIN: a one-pass walk would run an
     initializer before the slots it loads through are resolved, so its
     stores landed at address 0 and the globals stayed zero (the char_bmp
     arrays, and every other forward-referenced global). */
  for (int pass = 0; pass < 2; pass++) {
    src = table;
    for (;;) {
      etype = *(uint8_t *)src;
      if (!etype)
        break;
      char *osrc = src;
      src++;
      i = READ_NUM(src, int32_t);
      src += 4;
      if (etype >= IET_REL_I0 && etype <= IET_REL_RISCV)
        /* Special has form [BINOFF,OFFSET] */
        src += 4;
      st_ptr = src;
      src += strlen(st_ptr) + 1;
      switch (etype) {
      case IET_WASM_BUNDLE: {
        /* [i64 base][i64 nfuncs][i64 data_len][i64 dstart][i64 module_len]
           [module bytes].  One instantiation installs every image function
           at base+ordinal and restores the image's data segment. */
        int64_t base, n, datalen, dstart, modlen;
        memcpy(&base, src, sizeof base);
        src += sizeof base;
        memcpy(&n, src, sizeof n);
        src += sizeof n;
        memcpy(&datalen, src, sizeof datalen);
        src += sizeof datalen;
        memcpy(&dstart, src, sizeof dstart);
        src += sizeof dstart;
        memcpy(&modlen, src, sizeof modlen);
        src += sizeof modlen;
        if (pass == 0) {
          AiwnWasmBundleRemember((uint8_t *)src, (size_t) modlen);
          aiwn_wasm_bundle_base = base;
          aiwn_wasm_bundle_n = n;
          /* dstart is already absolute: the image carries Base()+Start(). */
          aiwn_wasm_data_lo = (uintptr_t)dstart;
          aiwn_wasm_data_hi = aiwn_wasm_data_lo + (uintptr_t)datalen;
          if (!AiwnWasmLinkBundle(src, modlen, (int64_t)dstart,
                                  datalen, base, n)) {
            fprintf(stderr, "AIWN FATAL: AOT bundle instantiation failed\n");
            return osrc;
          }
        }
        src += modlen;
        break;
      }
      case IET_WASM_FUNC:
        if (pass == 0) {
          wasm_export_add(st_ptr, i);
          /* IET_WASM_FUNC values are bundle_base+ordinal, but V8 reports
             function indices: five host imports (ffi, yield, task switch,
             frame cell, jit_call) precede the bundle's defined functions. */
          AiwnWasmRegisterFuncName(5 + (i - aiwn_wasm_bundle_base), st_ptr);
        }
        break;
      case IET_WASM_SYM:
        if (pass == 0) {
          wasm_slot_register(st_ptr, (void *)(uintptr_t)i);
        }
        break;
      case IET_REL32_EXPORT:
        if (pass == 0) {
          if (i >= aiwn_wasm_bundle_base &&
              i < aiwn_wasm_bundle_base + aiwn_wasm_bundle_n)
            wasm_export_add(st_ptr, i);
          else if (i > 0 && i < image_code_size) {
            /* A global object stored in the image's code/data area.
               Function exports also carry a code offset here; those are
               already registered from IET_WASM_FUNC and must not be
               redefined as data addresses. */
            CHash *already = HashFind(st_ptr, Fs->hash_table,
                                      HTT_EXPORT_SYS_SYM | HTT_FUN, 1);
            if (!already)
              wasm_export_add(st_ptr, (int64_t)(uintptr_t)(module_base + i));
          }
        }
        break;
      case IET_MAIN:
        /* The image was compiled in a different process: globals that held
           build-time task pointers must be the load-time task before any
           initializer runs. */
        if (pass == 1) {
          static int task_globals_fixed;
          if (!task_globals_fixed) {
            task_globals_fixed = 1;
            const char *names[] = {"adam_task", "sys_focus_task", NULL};
            for (int k = 0; names[k]; k++) {
              CHash *h = HashFind((char *)names[k], Fs->hash_table,
                                  HTT_GLBL_VAR | HTT_EXPORT_SYS_SYM, 1);
              if (!h)
                continue;
              if (h->type & HTT_GLBL_VAR) {
                CHashGlblVar *g = (CHashGlblVar *)h;
                if (g->data_addr)
                  *(void **)g->data_addr = Fs;
              } else {
                *(void **)(uintptr_t)((CHashExport *)h)->val = Fs;
              }
            }
          }
          fptr = (void *)(uintptr_t)i;
          if (FFI_CALL_TOS_0_FEW_INSTS(fptr, 1 << 21 /* Savage*/))
            return osrc;
        }
        break;
      case IET_ABS_ADDR:
        src += sizeof(int32_t) * i;
        break;
      case IET_CODE_HEAP:
      case IET_ZEROED_CODE_HEAP:
        src += 4 + sizeof(int32_t) * i;
        break;
      case IET_DATA_HEAP:
      case IET_ZEROED_DATA_HEAP:
        cnt2 = READ_NUM(src, int64_t);
        src += 8 + sizeof(int32_t) * i * 2 + cnt2;
        break;
      }
    }
  }
  fprintf(stderr, "AIWN shipped HCRT: base=%lld funcs=%lld main=%lld\n",
          (long long)aiwn_wasm_bundle_base,
          (long long)aiwn_wasm_bundle_n, (long long)aiwn_wasm_mains);
  return src;
}

#endif
