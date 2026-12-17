// C-side symbol table (CHashTable).
//
// CHashTable here is the C-side table only; it is NOT the HolyC CHashTable
// (Src/KHashA.HC, gs:0x80), whose data layout must never be altered because
// 3rd-party HolyC code inspects it directly.
//
// Custom flat open-addressed table tuned for E8C2 32-byte L1d cache lines:
//   * Each Slot is exactly 32 bytes (1 E8C2 L1d line) containing the full
//     64-bit hash, key pointer, newest CHash* entry, 16-bit key_len, 16-bit
//     cached HTT_ bits, and 32-bit overflow-node index.
//   * Single-pass SWAR 8-byte word hashing computes (hash, len) simultaneously
//     with zero strlen() and zero out-of-line hash library calls.
//   * Inline key equality avoids libc memcmp PLT overhead on short identifiers.
//   * Per-table type_mask skips empty or non-matching parent tables in 1 cycle.
//
// Observable API semantics:
//   - HashFind(name, mask, inst) returns the inst-th newest-first entry whose
//     cached HTT_ bits intersect `mask`; `inst` carries across a table chain.
//   - A mask may hold several HTT_ bits; lookup never dereferences CHash.
//   - HashRemove removes EVERY record for this pointer from THIS table only.
//   - HashTableForEach visits every entry once, newest-first within a name.

extern "C" {
#include "aiwn_hash.h"
}

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace {

using CHash = ::CHash;

constexpr uint32_t kHttBits = HTT_DEFINE_STR | HTT_KEYWORD | HTT_CLASS |
                              HTT_GLBL_VAR | HTT_FUN | HTT_IMPORT_SYS_SYM |
                              HTT_EXPORT_SYS_SYM | HTT_IMPORT_SYS_SYM2;
static_assert(kHttBits == 0x39f,
              "HTT_BITS changed in aiwn_hash.h — update kHttBits");

// Single-pass SWAR 8-byte word hash + length computation.
// Sentinel values 0 (empty) and 1 (tombstone) are excluded so live hashes >= 2.
static inline __attribute__((always_inline)) uint64_t hash_cstr(const char *s, uint32_t *len_out) {
  if (!s || !*s) {
    *len_out = 0;
    return 0x9e3779b97f4a7c15ULL;
  }
  uint64_t h = 0xcbf29ce484222325ULL;
  const char *p = s;
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
  while (((uintptr_t)p & 4095u) <= 4088u) {
    uint64_t w;
    std::memcpy(&w, p, 8);
    uint64_t z = (w - 0x0101010101010101ULL) & ~w & 0x8080808080808080ULL;
    if (!z) {
      h = (h ^ w) * 0x9e3779b97f4a7c15ULL;
      p += 8;
      continue;
    }
    unsigned tail = static_cast<unsigned>(__builtin_ctzll(z) >> 3);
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
      w |= static_cast<uint64_t>(static_cast<uint8_t>(p[k])) << (k * 8u);
      ++k;
    }
    if (k) {
      h = (h ^ w) * 0x9e3779b97f4a7c15ULL;
      p += k;
    }
    if (k < 8u)
      break;
  }
finish:
  *len_out = static_cast<uint32_t>(p - s);
  h ^= h >> 33;
  h *= 0xff51afd7ed558ccdULL;
  h ^= h >> 33;
  if (h < 2ULL)
    h += 2ULL;
  return h;
}

static inline __attribute__((always_inline)) bool eq_inline(const char *a, const char *b, uint32_t len) {
  if (len == 0)
    return true;
  if (a[0] != b[0])
    return false;
  uint32_t i = 0;
  while (i + 8u <= len) {
    uint64_t wa, wb;
    std::memcpy(&wa, a + i, 8);
    std::memcpy(&wb, b + i, 8);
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
struct KeyArena {
  static constexpr size_t kBlock = 64 * 1024;
  struct Block {
    Block *prev;
    char *data;
  };
  Block *head = nullptr;
  char *cur = nullptr;
  size_t avail = 0;

  ~KeyArena() {
    while (head) {
      Block *p = head->prev;
      std::free(head->data);
      std::free(head);
      head = p;
    }
  }

  const char *store(const char *p, size_t n) {
    size_t need = n + 1;
    if (need > avail) {
      size_t sz = need > kBlock ? need : kBlock;
      Block *b = static_cast<Block *>(std::malloc(sizeof(Block)));
      b->data = static_cast<char *>(std::malloc(sz));
      b->prev = head;
      head = b;
      cur = b->data;
      avail = sz;
    }
    char *dst = cur;
    if (n)
      std::memcpy(dst, p, n);
    dst[n] = '\0';
    cur += need;
    avail -= need;
    return dst;
  }
};

struct Node {
  CHash *h;
  uint32_t typ;
  uint32_t next; // 1-based index into CHashTable::nodes, 0 = end
};
static_assert(sizeof(Node) == 16, "Node must stay 16 bytes");

struct Slot {
  uint64_t hash;     // 0 = empty, 1 = tombstone, >=2 = live
  const char *key;   // NUL-terminated pointer into KeyArena
  CHash *h;          // newest entry
  uint16_t key_len;  // byte length of key
  uint16_t typ;      // cached h->type & kHttBits
  uint32_t next;     // 1-based overflow chain into nodes[], 0 = none
};
static_assert(sizeof(Slot) == 32, "Slot must fit one 32-byte E8C2 L1d line");

} // namespace

struct CHashTable {
  Slot *slots = nullptr;
  size_t mask = 0;       // cap - 1 (0 when slots == nullptr)
  size_t count = 0;      // live slots
  size_t tombs = 0;      // tombstone slots
  KeyArena keys;
  std::vector<Node> nodes;
  uint32_t free_node = 0;
  uint32_t type_mask = 0;
  // 2048-bit (256B, 8 E8C2 L1d lines) Bloom filter for HTT_DEFINE_STR keys:
  // Lex() queries HTT_DEFINE_STR on every identifier; this rejects ~87% of
  // non-macro names in 1 L1d load without touching the larger slots[] table.
  uint64_t define_bloom[32] = {0};
  CHashTable *parent = nullptr;
  uint64_t epoch = 1;

  ~CHashTable() { std::free(slots); }

  uint32_t node_alloc() {
    if (free_node) {
      uint32_t i = free_node;
      free_node = nodes[i - 1].next;
      return i;
    }
    nodes.push_back({nullptr, 0, 0});
    return static_cast<uint32_t>(nodes.size());
  }

  void rehash(size_t new_cap) {
    Slot *ns = static_cast<Slot *>(std::calloc(new_cap, sizeof(Slot)));
    size_t nmask = new_cap - 1;
    if (slots) {
      size_t old_cap = mask + 1;
      for (size_t i = 0; i < old_cap; ++i) {
        if (slots[i].hash < 2ULL)
          continue;
        size_t idx = slots[i].hash & nmask;
        while (ns[idx].hash != 0)
          idx = (idx + 1) & nmask;
        ns[idx] = slots[i];
      }
      std::free(slots);
    }
    slots = ns;
    mask = nmask;
    tombs = 0;
  }

  void ensure_space() {
    if (!slots) {
      rehash(128);
      return;
    }
    size_t cap = mask + 1;
    // Keep load <= 60% for ~1.15 average probes.
    if ((count + tombs + 1) * 5 >= cap * 3) {
      size_t new_cap = (count * 5 >= cap * 2) ? (cap * 2) : cap;
      rehash(new_cap);
    }
  }

  __attribute__((always_inline)) CHash *match_slot(const Slot &s, uint32_t typ_mask, int64_t *n) const {
    if (s.typ & typ_mask) {
      if (--(*n) <= 0)
        return s.h;
    }
    uint32_t i = s.next;
    while (i) {
      const Node &nd = nodes[i - 1];
      if (nd.typ & typ_mask) {
        if (--(*n) <= 0)
          return nd.h;
      }
      i = nd.next;
    }
    return nullptr;
  }
};

extern "C" {

CHashTable *HashTableNew(void) {
  return new CHashTable();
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
  uint16_t typ = static_cast<uint16_t>(static_cast<uint32_t>(h->type) & kHttBits);
  table->type_mask |= typ;
  if (typ & HTT_DEFINE_STR)
    table->define_bloom[(hv >> 6) & 31u] |= (1ULL << (hv & 63u));
  table->epoch++;
  table->ensure_space();

  size_t idx = hv & table->mask;
  size_t first_tomb = SIZE_MAX;
  for (;;) {
    Slot &sl = table->slots[idx];
    if (sl.hash == 0) {
      size_t dst = (first_tomb != SIZE_MAX) ? first_tomb : idx;
      if (first_tomb != SIZE_MAX)
        table->tombs--;
      Slot &out = table->slots[dst];
      out.hash = hv;
      out.key = table->keys.store(s, len);
      out.h = h;
      out.key_len = static_cast<uint16_t>(len);
      out.typ = typ;
      out.next = 0;
      table->count++;
      return;
    }
    if (sl.hash == 1) {
      if (first_tomb == SIZE_MAX)
        first_tomb = idx;
    } else if (sl.hash == hv && sl.key_len == len && eq_inline(sl.key, s, len)) {
      uint32_t ni = table->node_alloc();
      table->nodes[ni - 1] = {sl.h, sl.typ, sl.next};
      sl.h = h;
      sl.typ = typ;
      sl.next = ni;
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
    Slot &sl = table->slots[idx];
    if (sl.hash == 0)
      return;
    if (sl.hash == hv && sl.key_len == len && eq_inline(sl.key, s, len)) {
      while (sl.h == h) {
        if (sl.next) {
          uint32_t ni = sl.next;
          Node &nd = table->nodes[ni - 1];
          sl.h = nd.h;
          sl.typ = static_cast<uint16_t>(nd.typ);
          sl.next = nd.next;
          nd.next = table->free_node;
          table->free_node = ni;
        } else {
          sl.h = nullptr;
          break;
        }
      }
      uint32_t *link = &sl.next;
      while (*link) {
        uint32_t ni = *link;
        Node &nd = table->nodes[ni - 1];
        if (nd.h == h) {
          *link = nd.next;
          nd.next = table->free_node;
          table->free_node = ni;
        } else {
          link = &nd.next;
        }
      }
      if (!sl.h) {
        sl.hash = 1; // tombstone
        sl.key = nullptr;
        sl.key_len = 0;
        sl.typ = 0;
        sl.next = 0;
        table->count--;
        table->tombs++;
      }
      return;
    }
    idx = (idx + 1) & table->mask;
  }
}

static inline __attribute__((always_inline)) CHash *find_in_table(const CHashTable *t, const char *s,
                                   uint32_t len, uint64_t hv, uint32_t mask,
                                   int64_t *n) {
  if (!t || !(t->type_mask & mask) || !t->count)
    return nullptr;
  if (mask == HTT_DEFINE_STR &&
      !(t->define_bloom[(hv >> 6) & 31u] & (1ULL << (hv & 63u))))
    return nullptr;
  const Slot *slots = t->slots;
  size_t tmask = t->mask;
  size_t idx = hv & tmask;
  for (;;) {
    const Slot &sl = slots[idx];
    if (sl.hash == hv && sl.key_len == len) {
      // Fast path: 1-entry chain whose type doesn't match doesn't need key compare
      // unless we still need to stop probing (still safe to check key).
      if (eq_inline(sl.key, s, len))
        return t->match_slot(sl, mask, n);
    } else if (sl.hash == 0) {
      return nullptr;
    }
    idx = (idx + 1) & tmask;
  }
}

CHash *HashFind(char *str, CHashTable *table, int64_t type, int64_t inst) {
  if (!table)
    return nullptr;
  uint32_t mask = static_cast<uint32_t>(type);
  const CHashTable *t = table;
  while (t && (!(t->type_mask & mask) || !t->count))
    t = t->parent;
  if (!t)
    return nullptr;
  const char *s = str ? str : "";
  uint32_t len = 0;
  uint64_t hv = hash_cstr(s, &len);
  int64_t n = inst;
  for (; t; t = t->parent)
    if (CHash *h = find_in_table(t, s, len, hv, mask, &n))
      return h;
  return nullptr;
}

CHashTable *HashTableParent(CHashTable *table) {
  return table ? table->parent : nullptr;
}

CHash *HashSingleTableFind(char *str, CHashTable *table, int64_t type,
                           int64_t inst) {
  uint32_t mask = static_cast<uint32_t>(type);
  if (!table || !(table->type_mask & mask) || !table->count)
    return nullptr;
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
    const Slot &sl = table->slots[i];
    if (sl.hash < 2ULL)
      continue;
    if (sl.h)
      cb(sl.h, ud);
    uint32_t ni = sl.next;
    while (ni) {
      const Node &nd = table->nodes[ni - 1];
      cb(nd.h, ud);
      ni = nd.next;
    }
  }
}

} // extern "C"
