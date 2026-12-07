#include "c/aiwn_hash.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define MAX_SLOTS 32

static CHashTable *g_parent = NULL;
static CHashTable *g_child = NULL;

static void noop_cb(CHash *h, void *ud) {
  int *cnt = (int *)ud;
  if (h && cnt)
    (*cnt)++;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  if (!g_parent) {
    g_parent = HashTableNew();
    g_child = HashTableNew();
    HashTableChain(g_child, g_parent);
  }

  CHash entries[MAX_SLOTS];
  char names[MAX_SLOTS][16];
  int live[MAX_SLOTS];
  int in_child[MAX_SLOTS];
  memset(entries, 0, sizeof(entries));
  memset(live, 0, sizeof(live));
  memset(in_child, 0, sizeof(in_child));

  size_t pos = 0;
  while (pos + 3 <= size) {
    uint8_t op = data[pos++];
    uint8_t slot = data[pos++] % MAX_SLOTS;
    uint8_t arg = data[pos++];
    int32_t htype = 1 << (arg % 8);
    CHashTable *tbl = (op & 0x80) ? g_child : g_parent;

    switch (op & 0x07) {
    case 0:
    case 1: {
      if (live[slot]) {
        HashRemove(&entries[slot], in_child[slot] ? g_child : g_parent);
        live[slot] = 0;
      }
      size_t nlen = 1 + (arg % 12);
      for (size_t i = 0; i < nlen; i++) {
        uint8_t b = (pos < size) ? data[pos++] : (uint8_t)('a' + i);
        names[slot][i] = (char)('a' + (b % 26));
      }
      names[slot][nlen] = '\0';
      entries[slot].str = names[slot];
      entries[slot].type = htype;
      entries[slot].use_cnt = 0;
      HashAdd(&entries[slot], tbl);
      live[slot] = 1;
      in_child[slot] = (tbl == g_child);
      break;
    }
    case 2:
      if (live[slot]) {
        HashRemove(&entries[slot], in_child[slot] ? g_child : g_parent);
        live[slot] = 0;
      }
      break;
    case 3:
      if (live[slot]) {
        (void)HashFind(names[slot], g_child, htype, 1 + (arg % 3));
      }
      break;
    case 4:
      if (live[slot]) {
        (void)HashSingleTableFind(names[slot], tbl, htype, 1);
      }
      break;
    case 5: {
      int cnt = 0;
      HashTableForEach(tbl, noop_cb, &cnt);
      break;
    }
    default:
      break;
    }
  }
  for (int i = 0; i < MAX_SLOTS; i++) {
    if (live[i])
      HashRemove(&entries[i], in_child[i] ? g_child : g_parent);
  }
  return 0;
}
