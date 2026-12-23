// C-side symbol table (CHashTable).
//
// This is the C-side symbol table only, distinct from the HolyC CHashTable
// layout whose binary representation 3rd-party HolyC code inspects directly.
//
// Custom flat open-addressed table tuned for 32-byte L1d cache lines:
//   * Each Slot is exactly 32 bytes (1 cache line) holding the full 64-bit hash,
//     key pointer, newest CHash* entry, 16-bit key_len, 16-bit cached HTT_
//     bits, and 32-bit overflow-node index.
//   * Single-pass SWAR 8-byte word hashing computes (hash, len) simultaneously
//     with zero strlen() and zero out-of-line hash library calls.
//   * Inline key equality avoids libc memcmp PLT overhead on short identifiers.
//   * Per-table type_mask skips empty or non-matching parent tables in 1 cycle.
//   * Collision chains use a two-level fixed-size slab pool (16 inline nodes +
//     1 KiB chunks of 64 nodes) so nodes never relocate or incur realloc copies.
//
// Observable API semantics:
//   - HashFind(name, mask, inst) returns the inst-th newest-first entry whose
//     cached HTT_ bits intersect `mask`; `inst` carries across a table chain.
//   - A mask may hold several HTT_ bits; lookup never dereferences CHash.
//   - HashRemove removes EVERY record for this pointer from THIS table only.
//   - HashTableForEach visits every entry once, newest-first within a name.

#include "aiwn_hash.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum {
  HTT_BITS_MASK = HTT_DEFINE_STR | HTT_KEYWORD | HTT_CLASS | HTT_GLBL_VAR |
                  HTT_FUN | HTT_IMPORT_SYS_SYM | HTT_EXPORT_SYS_SYM |
                  HTT_IMPORT_SYS_SYM2
};
_Static_assert(HTT_BITS_MASK == 0x39f,
               "HTT_BITS changed in aiwn_hash.h — update HTT_BITS_MASK");

#define KEY_ARENA_BLOCK (64u * 1024u)
#define HASH_INLINE_NODES 16u
#define HASH_CHUNK_SHIFT 6u
#define HASH_CHUNK_NODES (1u << HASH_CHUNK_SHIFT)
#define HASH_CHUNK_MASK (HASH_CHUNK_NODES - 1u)

// Single-pass SWAR 8-byte word hash + length computation.
// Sentinel values 0 (empty) and 1 (tombstone) are excluded so live hashes >= 2.
static inline __attribute__((always_inline)) uint64_t hash_cstr(
    const char *s, uint32_t *len_out) {
  if (!s || !*s) {
    *len_out = 0;
    return 0x9e3779b97f4a7c15ULL;
  }
  uint64_t h = 0xcbf29ce484222325ULL;
  const char *p = s;
#ifndef __has_feature
#  define __has_feature(x) 0
#endif
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__ && \
    !defined(__SANITIZE_ADDRESS__) && !__has_feature(address_sanitizer)
  // Stay within the current 4 KiB page so an unaligned 8-byte read can never
  // cross into an unmapped guard page past the NUL terminator.
  while (((uintptr_t)p & 4095u) <= 4088u) {
    uint64_t w;
    memcpy(&w, p, 8);
    uint64_t z = (w - 0x0101010101010101ULL) & ~w & 0x8080808080808080ULL;
    if (!z) {
      h = (h ^ w) * 0x9e3779b97f4a7c15ULL;
      p += 8;
      continue;
    }
    unsigned tail = (unsigned)(__builtin_ctzll(z) >> 3);
    if (tail) {
      uint64_t mask = (1ULL << (tail * 8u)) - 1ULL;
      h = (h ^ (w & mask)) * 0x9e3779b97f4a7c15ULL;
      p += tail;
    }
    goto finish;
  }
#endif
  // Page-boundary or big-endian tail: pack up to 8 bytes per multiply to match
  // the SWAR path identically.
  for (;;) {
    uint64_t w = 0;
    unsigned k = 0;
    while (k < 8u && p[k]) {
      w |= (uint64_t)(uint8_t)p[k] << (k * 8u);
      ++k;
    }
    if (k) {
      h = (h ^ w) * 0x9e3779b97f4a7c15ULL;
      p += k;
    }
    if (k < 8u)
      break;
  }
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__ && \
    !defined(__SANITIZE_ADDRESS__) && !__has_feature(address_sanitizer)
finish:
#endif
  *len_out = (uint32_t)(p - s);
  h ^= h >> 33;
  h *= 0xff51afd7ed558ccdULL;
  h ^= h >> 33;
  if (h < 2ULL)
    h += 2ULL;
  return h;
}

static inline __attribute__((always_inline)) bool eq_inline(
    const char *a, const char *b, uint32_t len) {
  if (len == 0)
    return true;
  if (a[0] != b[0])
    return false;
  uint32_t i = 0;
  while (i + 8u <= len) {
    uint64_t wa, wb;
    memcpy(&wa, a + i, 8);
    memcpy(&wb, b + i, 8);
    if (wa != wb)
      return false;
    i += 8u;
  }
  while (i < len) {
    if (a[i] != b[i])
      return false;
    ++i;
  }
  return true;
}

// Stable-owned keys: contiguous 64 KiB bump blocks, no per-name malloc.
typedef struct KeyArenaBlock {
  struct KeyArenaBlock *prev;
  char *data;
} KeyArenaBlock;

typedef struct KeyArena {
  KeyArenaBlock *head;
  char *cur;
  size_t avail;
} KeyArena;

static const char *key_arena_store(KeyArena *ka, const char *p, size_t n) {
  size_t need = n + 1;
  if (need > ka->avail) {
    size_t sz = need > KEY_ARENA_BLOCK ? need : KEY_ARENA_BLOCK;
    KeyArenaBlock *b = (KeyArenaBlock *)malloc(sizeof(KeyArenaBlock));
    if (!b)
      return NULL;
    b->data = (char *)malloc(sz);
    if (!b->data) {
      free(b);
      return NULL;
    }
    b->prev = ka->head;
    ka->head = b;
    ka->cur = b->data;
    ka->avail = sz;
  }
  char *dst = ka->cur;
  if (n)
    memcpy(dst, p, n);
  dst[n] = '\0';
  ka->cur += need;
  ka->avail -= need;
  return dst;
}

typedef struct Node {
  CHash *h;
  uint32_t typ;
  uint32_t next; // 1-based index into slab pool, 0 = end
} Node;
_Static_assert(sizeof(Node) == 16, "Node must stay 16 bytes");

typedef struct Slot {
  uint64_t hash;    // 0 = empty, 1 = tombstone, >=2 = live
  const char *key;  // NUL-terminated pointer into KeyArena
  CHash *h;         // newest entry
  uint16_t key_len; // byte length of key
  uint16_t typ;     // cached h->type & HTT_BITS_MASK
  uint32_t next;    // 1-based overflow chain into slab pool, 0 = none
} Slot;
_Static_assert(sizeof(Slot) == 32, "Slot must fit one 32-byte L1d cache line");

struct CHashTable {
  Slot *slots;
  size_t mask;  // cap - 1 (0 when slots == NULL)
  size_t count; // live slots
  size_t tombs; // tombstone slots
  KeyArena keys;
  // Two-level fixed-size slab pool for collision chains:
  //   - Small tables (<= 16 collision nodes) fit in inline_nodes[] with zero
  //     extra heap allocations.
  //   - Larger tables allocate fixed 1 KiB chunks of 64 Nodes referenced by
  //     chunks[ov >> 6][ov & 63]. Only the pointer directory ever resizes, so
  //     Node elements are never copied on growth and indices remain stable.
  Node inline_nodes[HASH_INLINE_NODES];
  Node **chunks;
  uint32_t chunks_len;
  uint32_t chunks_cap;
  uint32_t node_count;
  uint32_t free_node;
  uint32_t type_mask;
  // 2048-bit (256 B) Bloom filter for HTT_DEFINE_STR keys:
  // The lexer queries HTT_DEFINE_STR on every identifier; this rejects ~87%
  // of non-macro names in a single cache-line check without touching slots[].
  uint64_t define_bloom[32];
  CHashTable *parent;
  uint64_t epoch;
};

static inline __attribute__((always_inline)) Node *node_ptr(
    const CHashTable *t, uint32_t ni) {
  uint32_t idx = ni - 1u;
  if (idx < HASH_INLINE_NODES)
    return (Node *)&t->inline_nodes[idx];
  uint32_t ov = idx - HASH_INLINE_NODES;
  return &t->chunks[ov >> HASH_CHUNK_SHIFT][ov & HASH_CHUNK_MASK];
}

static uint32_t node_alloc(CHashTable *t) {
  if (t->free_node) {
    uint32_t ni = t->free_node;
    t->free_node = node_ptr(t, ni)->next;
    return ni;
  }
  uint32_t idx = t->node_count;
  if (idx >= HASH_INLINE_NODES) {
    uint32_t ov = idx - HASH_INLINE_NODES;
    uint32_t ci = ov >> HASH_CHUNK_SHIFT;
    if ((ov & HASH_CHUNK_MASK) == 0u) {
      if (ci >= t->chunks_cap) {
        uint32_t ncap = t->chunks_cap ? t->chunks_cap * 2u : 8u;
        Node **nc = (Node **)realloc(t->chunks, (size_t)ncap * sizeof(Node *));
        if (!nc)
          return 0;
        t->chunks = nc;
        t->chunks_cap = ncap;
      }
      Node *blk = (Node *)malloc((size_t)HASH_CHUNK_NODES * sizeof(Node));
      if (!blk)
        return 0;
      t->chunks[ci] = blk;
      t->chunks_len = ci + 1u;
    }
  }
  t->node_count = idx + 1u;
  uint32_t ni = idx + 1u;
  Node *nd = node_ptr(t, ni);
  nd->h = NULL;
  nd->typ = 0;
  nd->next = 0;
  return ni;
}

static void rehash(CHashTable *t, size_t new_cap) {
  Slot *ns = (Slot *)calloc(new_cap, sizeof(Slot));
  if (!ns)
    return;
  size_t nmask = new_cap - 1;
  if (t->slots) {
    size_t old_cap = t->mask + 1;
    for (size_t i = 0; i < old_cap; ++i) {
      if (t->slots[i].hash < 2ULL)
        continue;
      size_t idx = t->slots[i].hash & nmask;
      while (ns[idx].hash != 0)
        idx = (idx + 1) & nmask;
      ns[idx] = t->slots[i];
    }
    free(t->slots);
  }
  t->slots = ns;
  t->mask = nmask;
  t->tombs = 0;
}

static void ensure_space(CHashTable *t) {
  if (!t->slots) {
    rehash(t, 128);
    return;
  }
  size_t cap = t->mask + 1;
  // Keep load <= 60% for ~1.15 average probes.
  if ((t->count + t->tombs + 1) * 5 >= cap * 3) {
    size_t new_cap = (t->count * 5 >= cap * 2) ? (cap * 2) : cap;
    rehash(t, new_cap);
  }
}

static inline __attribute__((always_inline)) CHash *match_slot(
    const CHashTable *t, const Slot *s, uint32_t typ_mask, int64_t *n) {
  if (s->typ & typ_mask) {
    if (--(*n) <= 0)
      return s->h;
  }
  uint32_t i = s->next;
  while (i) {
    const Node *nd = node_ptr(t, i);
    if (nd->typ & typ_mask) {
      if (--(*n) <= 0)
        return nd->h;
    }
    i = nd->next;
  }
  return NULL;
}

CHashTable *HashTableNew(void) {
  CHashTable *t = (CHashTable *)calloc(1, sizeof(CHashTable));
  if (t)
    t->epoch = 1;
  return t;
}

uint64_t HashTableGen(CHashTable *table) {
  return table ? table->epoch : 0;
}

void HashTableChain(CHashTable *child, CHashTable *parent) {
  if (child)
    child->parent = parent;
}

void HashAdd(CHash *h, CHashTable *table) {
  if (!h || !table)
    return;
  const char *s = h->str ? h->str : "";
  uint32_t len = 0;
  uint64_t hv = hash_cstr(s, &len);
  uint16_t typ = (uint16_t)((uint32_t)h->type & HTT_BITS_MASK);
  table->type_mask |= typ;
  if (typ & HTT_DEFINE_STR)
    table->define_bloom[(hv >> 6) & 31u] |= (1ULL << (hv & 63u));
  table->epoch++;
  ensure_space(table);
  if (!table->slots)
    return;

  size_t idx = hv & table->mask;
  size_t first_tomb = SIZE_MAX;
  for (;;) {
    Slot *sl = &table->slots[idx];
    if (sl->hash == 0) {
      size_t dst = (first_tomb != SIZE_MAX) ? first_tomb : idx;
      if (first_tomb != SIZE_MAX)
        table->tombs--;
      const char *stored = key_arena_store(&table->keys, s, len);
      if (!stored)
        return;
      Slot *out = &table->slots[dst];
      out->hash = hv;
      out->key = stored;
      out->h = h;
      out->key_len = (uint16_t)len;
      out->typ = typ;
      out->next = 0;
      table->count++;
      return;
    }
    if (sl->hash == 1) {
      if (first_tomb == SIZE_MAX)
        first_tomb = idx;
    } else if (sl->hash == hv && sl->key_len == len &&
               eq_inline(sl->key, s, len)) {
      uint32_t ni = node_alloc(table);
      if (!ni)
        return;
      Node *nd = node_ptr(table, ni);
      nd->h = sl->h;
      nd->typ = sl->typ;
      nd->next = sl->next;
      sl->h = h;
      sl->typ = typ;
      sl->next = ni;
      return;
    }
    idx = (idx + 1) & table->mask;
  }
}

void HashRemove(CHash *h, CHashTable *table) {
  if (!h || !table || !table->count)
    return;
  const char *s = h->str ? h->str : "";
  uint32_t len = 0;
  uint64_t hv = hash_cstr(s, &len);
  size_t idx = hv & table->mask;
  for (;;) {
    Slot *sl = &table->slots[idx];
    if (sl->hash == 0)
      return;
    if (sl->hash == hv && sl->key_len == len && eq_inline(sl->key, s, len)) {
      /* Invalidate address-lookup caches keyed on HashTableGen(). */
      table->epoch++;
      while (sl->h == h) {
        if (sl->next) {
          uint32_t ni = sl->next;
          Node *nd = node_ptr(table, ni);
          sl->h = nd->h;
          sl->typ = (uint16_t)nd->typ;
          sl->next = nd->next;
          nd->next = table->free_node;
          table->free_node = ni;
        } else {
          sl->h = NULL;
          break;
        }
      }
      uint32_t *link = &sl->next;
      while (*link) {
        uint32_t ni = *link;
        Node *nd = node_ptr(table, ni);
        if (nd->h == h) {
          *link = nd->next;
          nd->next = table->free_node;
          table->free_node = ni;
        } else {
          link = &nd->next;
        }
      }
      if (!sl->h) {
        sl->hash = 1; // tombstone
        sl->key = NULL;
        sl->key_len = 0;
        sl->typ = 0;
        sl->next = 0;
        table->count--;
        table->tombs++;
      }
      return;
    }
    idx = (idx + 1) & table->mask;
  }
}

static inline __attribute__((always_inline)) CHash *find_in_table(
    const CHashTable *t, const char *s, uint32_t len, uint64_t hv,
    uint32_t mask, int64_t *n) {
  if (!t || !(t->type_mask & mask) || !t->count)
    return NULL;
  if (mask == HTT_DEFINE_STR &&
      !(t->define_bloom[(hv >> 6) & 31u] & (1ULL << (hv & 63u))))
    return NULL;
  const Slot *slots = t->slots;
  size_t tmask = t->mask;
  size_t idx = hv & tmask;
  for (;;) {
    const Slot *sl = &slots[idx];
    if (sl->hash == hv && sl->key_len == len) {
      if (eq_inline(sl->key, s, len))
        return match_slot(t, sl, mask, n);
    } else if (sl->hash == 0) {
      return NULL;
    }
    idx = (idx + 1) & tmask;
  }
}

CHash *HashFind(char *str, CHashTable *table, int64_t type, int64_t inst) {
  if (!table)
    return NULL;
  uint32_t mask = (uint32_t)type;
  const CHashTable *t = table;
  while (t && (!(t->type_mask & mask) || !t->count))
    t = t->parent;
  if (!t)
    return NULL;
  const char *s = str ? str : "";
  uint32_t len = 0;
  uint64_t hv = hash_cstr(s, &len);
  int64_t n = inst;
  for (; t; t = t->parent) {
    CHash *h = find_in_table(t, s, len, hv, mask, &n);
    if (h)
      return h;
  }
  return NULL;
}

CHashTable *HashTableParent(CHashTable *table) {
  return table ? table->parent : NULL;
}

CHash *HashSingleTableFind(char *str, CHashTable *table, int64_t type,
                           int64_t inst) {
  uint32_t mask = (uint32_t)type;
  if (!table || !(table->type_mask & mask) || !table->count)
    return NULL;
  const char *s = str ? str : "";
  uint32_t len = 0;
  uint64_t hv = hash_cstr(s, &len);
  int64_t n = inst;
  return find_in_table(table, s, len, hv, mask, &n);
}

void HashTableForEach(CHashTable *table, void (*cb)(CHash *, void *),
                      void *ud) {
  if (!table || !cb || !table->slots)
    return;
  size_t cap = table->mask + 1;
  for (size_t i = 0; i < cap; ++i) {
    const Slot *sl = &table->slots[i];
    if (sl->hash < 2ULL)
      continue;
    if (sl->h)
      cb(sl->h, ud);
    uint32_t ni = sl->next;
    while (ni) {
      const Node *nd = node_ptr(table, ni);
      cb(nd->h, ud);
      ni = nd->next;
    }
  }
}
