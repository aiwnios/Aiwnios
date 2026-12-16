// C++ port of cranelift_backend/src/hash.rs -- the C frontend's symbol table.
//
// new file.  CHashTable here is the C-side table only; it is NOT the
// HolyC CHashTable (Src/KHashA.HC, gs:0x80), which has a different layout and
// implementation.  C holds an opaque handle; no other C struct crosses the
// boundary.  Abseil is vendored under vendor/abseil with AIWN-labelled CMake
// trims: flat_hash_map is header-only, so we link only absl::raw_hash_set's
// pruned closure plus absl::hash for AbslStringHash (see
// absl/container/CMakeLists.txt, absl/base/CMakeLists.txt and
// absl/hash/CMakeLists.txt).
//
// Optimised wrapper around absl::flat_hash_map (lookups ~740x inserts):
//   * Keys are owned in a bump-allocated arena, not a std::deque of strings.
//     One 64 KiB block holds hundreds of names, so key bytes are contiguous,
//     addresses stay valid across inserts, and there is no per-name new.
//   * A name's entries are a newest-first singly linked list in a contiguous
//     arena.  The head (CHash* + cached HTT bits) is inlined in the 16-byte
//     map value; overflow nodes are recycled, never individually allocated.
//     The old tagged std::vector chain is gone.
//   * Lookup tests the cached HTT bits before touching CHash, and `inst` is
//     decremented only on matches so it carries into parent tables.
//
// Observable API semantics:
//   - HashFind(name, mask, inst) returns the inst-th newest-first entry whose
//     cached HTT_ bits intersect `mask`; `inst` carries across a table chain.
//   - A mask may hold several HTT_ bits; lookup never dereferences CHash.
//   - HashRemove removes EVERY record for this pointer from THIS table only;
//     C calls it instead of mutating CHash.type so the cache cannot go stale.
//   - HashTableForEach visits every entry once, newest-first within a name.

extern "C" {
#include "aiwn_hash.h"
}

#include <absl/container/flat_hash_map.h>
#include <absl/container/inlined_vector.h>
#include <absl/hash/hash.h>
#include <absl/strings/string_view.h>

#include <cstdint>
#include <cstring>
#include <memory>

namespace {

using absl::string_view;
using CHash = ::CHash;

constexpr uint32_t kHttBits = HTT_DEFINE_STR | HTT_KEYWORD | HTT_CLASS |
                              HTT_GLBL_VAR | HTT_FUN | HTT_IMPORT_SYS_SYM |
                              HTT_EXPORT_SYS_SYM | HTT_IMPORT_SYS_SYM2;
static_assert(kHttBits == 0x39f,
              "HTT_BITS changed in aiwn_hash.h — update kHttBits");

// Use Abseil's string hasher instead of a hand-ported rustc-hash FxHash.
// Hash-only throughput is a wash (~12.3 ns/op both), but table lookups are
// ~2-4% faster in an in-process interleaved A/B over ~6k names, and ~58 lines
// of hand-maintained hash code disappear.  absl::hash is already in
// flat_hash_map's transitive dependency closure, so no new target is built.
// Transparency is required: C passes a borrowed char* on every lookup.
struct AbslStringHash {
  using is_transparent = void;
  size_t operator()(string_view s) const {
    return static_cast<size_t>(absl::Hash<string_view>{}(s));
  }
};

struct StrEq {
  using is_transparent = void;
  bool operator()(string_view a, string_view b) const {
    return a == b;
  }
};

// Stable-owned keys without a deque: one contiguous 64 KiB block per few
// hundred names.  C's A_STRDUP buffers are scattered and may be freed, so the
// map always points into this arena instead of borrowing them.
class KeyArena {
  static constexpr size_t kBlock = 64 * 1024;
  // ~23k functions produce ~200 64 KiB key blocks; inline them to avoid an
  // extra allocation for the vector itself.  Unique_ptr keeps block addresses
  // stable, so string_view keys stay valid across growth.
  absl::InlinedVector<std::unique_ptr<char[]>, 200> blocks_;
  char *cur_ = nullptr, *end_ = nullptr;

public:
  string_view store(const char *s, size_t len) {
    if (len >= kBlock) {
      // A pathological single name gets its own block; no pointer instability.
      auto buf = std::make_unique<char[]>(len + 1);
      memcpy(buf.get(), s, len);
      buf[len] = 0;
      char *p = buf.get();
      blocks_.push_back(std::move(buf));
      return {p, len};
    }
    if (!cur_ || cur_ + len + 1 > end_) {
      blocks_.push_back(std::make_unique<char[]>(kBlock));
      cur_ = blocks_.back().get();
      end_ = cur_ + kBlock;
    }
    memcpy(cur_, s, len);
    cur_[len] = 0;
    string_view key(cur_, len);
    cur_ += len + 1;
    return key;
  }
};

// Overflow entry.  Nodes live in one InlinedVector; indices stay valid across
// its growth.  `next` is 1-based, 0 terminates the newest-first chain.
struct Node {
  CHash *h;
  uint32_t typ;
  uint32_t next;
};

// 16-byte map value, same footprint as hash.rs's tagged Entries but without
// a heap vector: the head entry is inline, the rest are arena nodes.
struct Entries {
  CHash *h = nullptr;
  uint32_t typ = 0;
  uint32_t next = 0;

  Entries() = default;
  Entries(CHash *h, uint32_t t) : h(h), typ(t) {
  }

  // Newest-first n-th match; n is consumed only on matches so a parent table
  // can continue the count (as in hash.rs::Entries::find).
  template <class Nodes>
  CHash *find(const Nodes &nodes, uint32_t mask, int64_t *n) const {
    if ((typ & mask) && --*n == 0)
      return h;
    uint32_t i = next;
    while (i) {
      const Node &nd = nodes[i - 1];
      if ((nd.typ & mask) && --*n == 0)
        return nd.h;
      i = nd.next;
    }
    return nullptr;
  }

  template <class Nodes>
  bool remove(Nodes &nodes, uint32_t &free_head, CHash *target) {
    while (h == target) {
      if (next) {
        uint32_t i = next;
        h = nodes[i - 1].h;
        typ = nodes[i - 1].typ;
        next = nodes[i - 1].next;
        nodes[i - 1].next = free_head;
        free_head = i;
      } else {
        h = nullptr;
      }
    }
    uint32_t *link = &next;
    while (*link) {
      uint32_t i = *link;
      Node &nd = nodes[i - 1];
      if (nd.h == target) {
        *link = nd.next;
        nd.next = free_head;
        free_head = i;
      } else {
        link = &nd.next;
      }
    }
    return h == nullptr;
  }
};
static_assert(sizeof(Entries) == 16, "Entries must stay a compact map value");

using Map = absl::flat_hash_map<string_view, Entries, AbslStringHash, StrEq>;

} // namespace

struct CHashTable {
  Map map;
  KeyArena keys;
  // Instrumented bootstrap (AIWN_HASH_NODE_DBG): the C symbol table's node
  // vector peaks at ~1250 entries.  2048 keeps it fully inline (32 KiB in the
  // table object, not per node) with no heap vector or reallocation.
  absl::InlinedVector<Node, 2048> nodes;
  uint32_t free_node = 0; // 1-based head of the recycled node list
  CHashTable *parent = nullptr;
  uint64_t epoch = 1;

  uint32_t node_alloc() {
    if (free_node) {
      uint32_t i = free_node;
      free_node = nodes[i - 1].next;
      return i;
    }
    nodes.push_back({nullptr, 0, 0});
    return static_cast<uint32_t>(nodes.size());
  }

  void push(Entries &e, CHash *h, uint32_t typ) {
    if (!e.h) {
      e.h = h;
      e.typ = typ;
      return;
    }
    uint32_t i = node_alloc();
    nodes[i - 1] = {e.h, e.typ, e.next};
    e.h = h;
    e.typ = typ;
    e.next = i;
  }

  template <class F> void for_each_entry(const Entries &e, F &&f) const {
    if (e.h)
      f(e.h);
    uint32_t i = e.next;
    while (i) {
      const Node &nd = nodes[i - 1];
      f(nd.h);
      i = nd.next;
    }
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
  string_view key(h->str ? h->str : "");
  uint32_t typ = static_cast<uint32_t>(h->type) & kHttBits;
  table->epoch++;
  auto it = table->map.find(key);
  if (it != table->map.end()) {
    table->push(it->second, h, typ);
  } else {
    // Own the name once; map keys point into the stable arena.
    string_view owned = table->keys.store(key.data(), key.size());
    table->map.emplace(owned, Entries(h, typ));
  }
}

void HashRemove(CHash *h, CHashTable *table) {
  if (!h || !table)
    return;
  string_view key(h->str ? h->str : "");
  auto it = table->map.find(key);
  if (it == table->map.end())
    return;
  if (it->second.remove(table->nodes, table->free_node, h))
    table->map.erase(it);
}

static CHash *find_in_table(const CHashTable *t, string_view name,
                            uint32_t mask, int64_t *n) {
  if (!t)
    return nullptr;
  auto it = t->map.find(name);
  return it == t->map.end() ? nullptr : it->second.find(t->nodes, mask, n);
}

CHash *HashFind(char *str, CHashTable *table, int64_t type, int64_t inst) {
  if (!table)
    return nullptr;
  string_view name(str ? str : "");
  int64_t n = inst;
  for (const CHashTable *t = table; t; t = t->parent)
    if (CHash *h = find_in_table(t, name, static_cast<uint32_t>(type), &n))
      return h;
  return nullptr;
}

CHashTable *HashTableParent(CHashTable *table) {
  return table ? table->parent : nullptr;
}

CHash *HashSingleTableFind(char *str, CHashTable *table, int64_t type,
                           int64_t inst) {
  if (!table)
    return nullptr;
  int64_t n = inst;
  return find_in_table(table, str ? str : "", static_cast<uint32_t>(type), &n);
}

void HashTableForEach(CHashTable *table, void (*cb)(CHash *, void *),
                      void *ud) {
  if (!table || !cb)
    return;
  for (const auto &kv : table->map)
    table->for_each_entry(kv.second, [&](CHash *h) { cb(h, ud); });
}

} // extern "C"
