// DolNet/DB.HC -- Pure-HolyC ACID Embedded Document & Relational Database
// Features:
//  - Multi-table open-addressed hash storage with TTL expiry & auto-increment IDs
//  - Crash-safe CRC32-checksummed binary WAL (append-only log + atomic DbCompact)
//  - ACID transactions (DbBegin / DbCommit / DbRollback)
//  - O(1) Secondary JSON-field indexes (DbCreateIndex / DbFindKeyByIndex)
//  - HolyC-native struct reflection ORM via `lastclass` (DbSaveClass / DbLoadClass / DbFindClassBy)
//  - Thread-safe multi-core spinlock for concurrent DolNet worker tasks
//  - Live DolDoc exporter (DbTableToDolDoc) for inspecting live tables as HTML5 or in Aiwnios

#ifndef DOLNET_DB_HC
#define DOLNET_DB_HC

#include "/DolNet/Crypto.HC"
#include "/DolNet/Json.HC"
#include "/DolNet/Capn.HC"
#include "/DolNet/DolDocHtml.HC"

#define DB_MAX_TABLES   32
#define DB_MAX_INDEXES  8
#define DB_OP_PUT       1
#define DB_OP_DEL       2
#define DB_OP_TX_BEGIN  3
#define DB_OP_TX_COMMIT 4

class CDbRow {
  U8 *key;
  U8 *val;
  I64 vlen;
  F64 expires_at;  // 0.0 = never expires
  U8 state;        // 0 = empty, 1 = live, 2 = tombstone
};

class CDbIdxSlot {
  U8 *fval;        // indexed field value
  U8 *pkey;        // primary key in parent table
  U8 state;        // 0 = empty, 1 = live, 2 = tombstone
};

class CDbIndex {
  U8 field[64];
  CDbIdxSlot *slots;
  I64 cap;
  I64 count;
  I64 used;
};

class CDbTable {
  U8 name[64];
  CDbRow *rows;
  I64 cap;
  I64 count;
  I64 used;        // live + tombstones
  I64 next_id;
  CDbIndex idxs[DB_MAX_INDEXES];
  I64 idx_cnt;
};

class CDbTxOp {
  I64 op;          // DB_OP_PUT or DB_OP_DEL
  U8 table[64];
  U8 *key;
  U8 *val;
  I64 vlen;
  F64 expires_at;
  CDbTxOp *next;
};

class CDolDb {
  I64 lock;
  U8 *wal_path;
  U8 *wal_buf;     // In-memory WAL mirror for fast O(1) append & atomic flush
  I64 wal_len;
  I64 wal_cap;
  CDbTable tables[DB_MAX_TABLES];
  I64 table_cnt;
  Bool in_tx;
  CDbTxOp *tx_head;
  CDbTxOp *tx_tail;
};

U0 DbLock(CDolDb *db) {
  while (LBts(&db->lock, 0)) Yield;
}
U0 DbUnlock(CDolDb *db) {
  LBtr(&db->lock, 0);
}

U64 DbHashStr(U8 *s) {
  U64 h = 14695981039346656037;
  while (*s) {
    h ^= *s++;
    h *= 1099511628211;
  }
  return h;
}

// ---- Secondary Index Helpers ----

U0 DbIdxRehash(CDbIndex *ix, I64 ncap) {
  CDbIdxSlot *ns = CAlloc(sizeof(CDbIdxSlot) * ncap);
  I64 i, mask = ncap - 1, pos, live = 0;
  if (ix->slots) {
    for (i = 0; i < ix->cap; i++) {
      if (ix->slots[i].state == 1) {
        pos = DbHashStr(ix->slots[i].fval) & mask;
        while (ns[pos].state == 1) pos = (pos + 1) & mask;
        ns[pos] = ix->slots[i];
        live++;
      }
    }
    Free(ix->slots);
  }
  ix->slots = ns;
  ix->cap = ncap;
  ix->count = live;
  ix->used = live;
}

U0 DbIdxPut(CDbIndex *ix, U8 *fval, U8 *pkey) {
  I64 mask, pos, first_tomb = -1, ncap;
  if (!fval || !fval[0]) return;
  if (ix->cap == 0) DbIdxRehash(ix, 32);
  if ((ix->used + 1) * 2 >= ix->cap) {
    ncap = ix->cap;
    if (ix->count * 4 >= ix->cap) ncap = ix->cap * 2;
    DbIdxRehash(ix, ncap);
  }
  mask = ix->cap - 1;
  pos = DbHashStr(fval) & mask;
  while (ix->slots[pos].state != 0) {
    if (ix->slots[pos].state == 1 && !StrCmp(ix->slots[pos].fval, fval)) {
      Free(ix->slots[pos].pkey);
      ix->slots[pos].pkey = StrNew(pkey);
      return;
    }
    if (ix->slots[pos].state == 2 && first_tomb < 0) first_tomb = pos;
    pos = (pos + 1) & mask;
  }
  if (first_tomb >= 0) pos = first_tomb;
  else ix->used++;
  ix->slots[pos].fval = StrNew(fval);
  ix->slots[pos].pkey = StrNew(pkey);
  ix->slots[pos].state = 1;
  ix->count++;
}

U0 DbIdxDel(CDbIndex *ix, U8 *fval) {
  I64 mask, pos;
  if (!fval || !fval[0] || !ix->slots || ix->cap == 0) return;
  mask = ix->cap - 1;
  pos = DbHashStr(fval) & mask;
  while (ix->slots[pos].state != 0) {
    if (ix->slots[pos].state == 1 && !StrCmp(ix->slots[pos].fval, fval)) {
      Free(ix->slots[pos].fval);
      Free(ix->slots[pos].pkey);
      ix->slots[pos].fval = NULL;
      ix->slots[pos].pkey = NULL;
      ix->slots[pos].state = 2;
      ix->count--;
      return;
    }
    pos = (pos + 1) & mask;
  }
}

U8 *DbIdxFind(CDbIndex *ix, U8 *fval) {
  I64 mask, pos;
  if (!fval || !fval[0] || !ix->slots || ix->cap == 0) return NULL;
  mask = ix->cap - 1;
  pos = DbHashStr(fval) & mask;
  while (ix->slots[pos].state != 0) {
    if (ix->slots[pos].state == 1 && !StrCmp(ix->slots[pos].fval, fval))
      return ix->slots[pos].pkey;
    pos = (pos + 1) & mask;
  }
  return NULL;
}

U0 DbUpdateIndexesForRow(CDbTable *t, U8 *key, U8 *json_val, Bool removing) {
  CJsonVal *jv, *fv;
  I64 i;
  U8 ibuf[32], *sv;
  if (t->idx_cnt <= 0 || !json_val || !json_val[0]) return;
  jv = JsonParse(json_val);
  if (!jv || jv->type != JSON_OBJECT) { if (jv) JsonFree(jv); return; }
  for (i = 0; i < t->idx_cnt; i++) {
    fv = JsonGet(jv, t->idxs[i].field);
    if (fv) {
      sv = NULL;
      if (fv->type == JSON_STR && fv->sval) sv = fv->sval;
      else if (fv->type == JSON_INT) { StrPrint(ibuf, "%d", fv->ival); sv = ibuf; }
      if (sv) {
        if (removing) DbIdxDel(&t->idxs[i], sv);
        else DbIdxPut(&t->idxs[i], sv, key);
      }
    }
  }
  JsonFree(jv);
}

// ---- Table & Row Storage Helpers ----

CDbTable *DbFindTable(CDolDb *db, U8 *tname, Bool create) {
  I64 i;
  CDbTable *t;
  for (i = 0; i < db->table_cnt; i++) {
    if (!StrCmp(db->tables[i].name, tname)) return &db->tables[i];
  }
  if (!create || db->table_cnt >= DB_MAX_TABLES) return NULL;
  t = &db->tables[db->table_cnt++];
  MemSet(t, 0, sizeof(CDbTable));
  i = StrLen(tname);
  if (i > 62) i = 62;
  MemCpy(t->name, tname, i); t->name[i] = 0;
  t->cap = 64;
  t->rows = CAlloc(sizeof(CDbRow) * t->cap);
  t->next_id = 1;
  return t;
}

U0 DbTableRehash(CDbTable *t, I64 ncap) {
  CDbRow *nr = CAlloc(sizeof(CDbRow) * ncap);
  I64 i, mask = ncap - 1, pos, live = 0;
  for (i = 0; i < t->cap; i++) {
    if (t->rows[i].state == 1) {
      pos = DbHashStr(t->rows[i].key) & mask;
      while (nr[pos].state == 1) pos = (pos + 1) & mask;
      nr[pos] = t->rows[i];
      live++;
    }
  }
  Free(t->rows);
  t->rows = nr;
  t->cap = ncap;
  t->count = live;
  t->used = live;
}

U0 DbApplyPutNoLock(CDolDb *db, U8 *tname, U8 *key, U8 *val, I64 vlen, F64 expires_at) {
  CDbTable *t = DbFindTable(db, tname, TRUE);
  I64 mask, pos, first_tomb = -1, num_id, ncap;
  if (!t || !key || !key[0]) return;
  if ((t->used + 1) * 2 >= t->cap) {
    ncap = t->cap;
    if (t->count * 4 >= t->cap) ncap = t->cap * 2;
    DbTableRehash(t, ncap);
  }
  mask = t->cap - 1;
  pos = DbHashStr(key) & mask;
  while (t->rows[pos].state != 0) {
    if (t->rows[pos].state == 1 && !StrCmp(t->rows[pos].key, key)) {
      DbUpdateIndexesForRow(t, key, t->rows[pos].val, TRUE);
      Free(t->rows[pos].val);
      t->rows[pos].val = MAlloc(vlen + 1);
      if (vlen > 0) MemCpy(t->rows[pos].val, val, vlen);
      t->rows[pos].val[vlen] = 0;
      t->rows[pos].vlen = vlen;
      t->rows[pos].expires_at = expires_at;
      DbUpdateIndexesForRow(t, key, t->rows[pos].val, FALSE);
      return;
    }
    if (t->rows[pos].state == 2 && first_tomb < 0) first_tomb = pos;
    pos = (pos + 1) & mask;
  }
  if (first_tomb >= 0) pos = first_tomb;
  else t->used++;
  t->rows[pos].key = StrNew(key);
  t->rows[pos].val = MAlloc(vlen + 1);
  if (vlen > 0) MemCpy(t->rows[pos].val, val, vlen);
  t->rows[pos].val[vlen] = 0;
  t->rows[pos].vlen = vlen;
  t->rows[pos].expires_at = expires_at;
  t->rows[pos].state = 1;
  t->count++;
  // Keep auto-increment sequence ahead of numeric keys during WAL replay
  if (key[0] >= '0' && key[0] <= '9') {
    num_id = Str2I64(key);
    if (num_id >= t->next_id) t->next_id = num_id + 1;
  }
  DbUpdateIndexesForRow(t, key, t->rows[pos].val, FALSE);
}

Bool DbApplyDelNoLock(CDolDb *db, U8 *tname, U8 *key) {
  CDbTable *t = DbFindTable(db, tname, FALSE);
  I64 mask, pos;
  if (!t || !key || !key[0]) return FALSE;
  mask = t->cap - 1;
  pos = DbHashStr(key) & mask;
  while (t->rows[pos].state != 0) {
    if (t->rows[pos].state == 1 && !StrCmp(t->rows[pos].key, key)) {
      DbUpdateIndexesForRow(t, key, t->rows[pos].val, TRUE);
      Free(t->rows[pos].key);
      Free(t->rows[pos].val);
      t->rows[pos].key = NULL;
      t->rows[pos].val = NULL;
      t->rows[pos].state = 2;
      t->count--;
      return TRUE;
    }
    pos = (pos + 1) & mask;
  }
  return FALSE;
}

// ---- Crash-Safe Binary WAL (CRC32-Verified Frames) ----

U0 DbWalEnsureCap(CDolDb *db, I64 extra) {
  I64 ncap;
  U8 *nb;
  if (db->wal_len + extra <= db->wal_cap) return;
  if (db->wal_cap > 0) ncap = db->wal_cap * 2;
  else ncap = 4096;
  while (ncap < db->wal_len + extra) ncap *= 2;
  nb = MAlloc(ncap);
  if (db->wal_buf && db->wal_len > 0) MemCpy(nb, db->wal_buf, db->wal_len);
  if (db->wal_buf) Free(db->wal_buf);
  db->wal_buf = nb;
  db->wal_cap = ncap;
}

U0 DbWalAppendFrame(CDolDb *db, I64 op, U8 *tname, U8 *key, U8 *val, I64 vlen, Bool flush) {
  I64 tlen = 0, klen = 0, flen, p;
  U32 crc;
  U8 *f;
  if (!db->wal_path) return;
  if (tname) tlen = StrLen(tname);
  if (key) klen = StrLen(key);
  if (vlen < 0) vlen = 0;
  // Frame: "DWAL"(4) + op(1) + crc32(4) + tlen(2) + klen(2) + vlen(4) + payload
  flen = 17 + tlen + klen + vlen;
  DbWalEnsureCap(db, flen);
  f = db->wal_buf + db->wal_len;
  f[0] = 'D'; f[1] = 'W'; f[2] = 'A'; f[3] = 'L';
  f[4] = op;
  Be16W(f + 9, tlen);
  Be16W(f + 11, klen);
  Be32W(f + 13, vlen);
  p = 17;
  if (tlen > 0) { MemCpy(f + p, tname, tlen); p += tlen; }
  if (klen > 0) { MemCpy(f + p, key, klen);   p += klen; }
  if (vlen > 0) { MemCpy(f + p, val, vlen);   p += vlen; }
  // CRC32 over op + tlen/klen/vlen + payload (skipping magic & crc field itself)
  crc = Crc32Update(0, f + 4, 1);
  crc = Crc32Update(crc, f + 9, 8 + tlen + klen + vlen);
  Be32W(f + 5, crc);
  db->wal_len += flen;
  if (flush) FileWrite(db->wal_path, db->wal_buf, db->wal_len);
}

// Replay a WAL buffer in memory (also callable directly by fuzzers).
// Returns the number of valid bytes consumed before EOF or a corrupt/truncated crash tail.
I64 DbReplayWalBuf(CDolDb *db, U8 *data, I64 fsz) {
  I64 p = 0, op, tlen, klen, vlen, flen;
  U32 stored_crc, calc_crc;
  U8 tname[68], *key, *val;
  Bool in_replay_tx = FALSE;
  CDbTxOp *rhead = NULL, *rtail = NULL, *node, *nxt;

  if (!db || !data || fsz <= 0) return 0;

  // Walk frames, stopping cleanly at any truncated or CRC-corrupt crash tail
  while (p + 17 <= fsz) {
    if (data[p] != 'D' || data[p + 1] != 'W' || data[p + 2] != 'A' || data[p + 3] != 'L')
      break;
    op = data[p + 4];
    stored_crc = Be32R(data + p + 5);
    tlen = Be16R(data + p + 9);
    klen = Be16R(data + p + 11);
    vlen = Be32R(data + p + 13);
    if (tlen > 63 || klen > 4096 || vlen > 16 * 1024 * 1024) break;
    flen = 17 + tlen + klen + vlen;
    if (flen < 17 || p + flen > fsz) break;
    calc_crc = Crc32Update(0, data + p + 4, 1);
    calc_crc = Crc32Update(calc_crc, data + p + 9, 8 + tlen + klen + vlen);
    if (calc_crc != stored_crc) break;

    if (op == DB_OP_TX_BEGIN) {
      in_replay_tx = TRUE;
    } else if (op == DB_OP_TX_COMMIT) {
      node = rhead;
      while (node) {
        if (node->op == DB_OP_PUT)
          DbApplyPutNoLock(db, node->table, node->key, node->val, node->vlen, 0.0);
        else if (node->op == DB_OP_DEL)
          DbApplyDelNoLock(db, node->table, node->key);
        nxt = node->next;
        if (node->key) Free(node->key);
        if (node->val) Free(node->val);
        Free(node);
        node = nxt;
      }
      rhead = NULL; rtail = NULL;
      in_replay_tx = FALSE;
    } else if (op == DB_OP_PUT || op == DB_OP_DEL) {
      MemCpy(tname, data + p + 17, tlen); tname[tlen] = 0;
      key = MAlloc(klen + 1);
      if (klen > 0) MemCpy(key, data + p + 17 + tlen, klen);
      key[klen] = 0;
      val = NULL;
      if (op == DB_OP_PUT) {
        val = MAlloc(vlen + 1);
        if (vlen > 0) MemCpy(val, data + p + 17 + tlen + klen, vlen);
        val[vlen] = 0;
      }
      if (in_replay_tx) {
        node = CAlloc(sizeof(CDbTxOp));
        node->op = op;
        StrCpy(node->table, tname);
        node->key = key;
        node->val = val;
        node->vlen = vlen;
        if (!rhead) { rhead = node; rtail = node; }
        else { rtail->next = node; rtail = node; }
      } else {
        if (op == DB_OP_PUT) DbApplyPutNoLock(db, tname, key, val, vlen, 0.0);
        else DbApplyDelNoLock(db, tname, key);
        Free(key);
        if (val) Free(val);
      }
    }
    p += flen;
  }

  // Discard any uncommitted transaction ops at tail
  node = rhead;
  while (node) {
    nxt = node->next;
    if (node->key) Free(node->key);
    if (node->val) Free(node->val);
    Free(node);
    node = nxt;
  }
  return p;
}

U0 DbReplayWal(CDolDb *db) {
  I64 fsz = 0, p;
  U8 *data;
  if (!db->wal_path || !FileFind(db->wal_path)) return;
  data = FileRead(db->wal_path, &fsz);
  if (!data || fsz <= 0) { if (data) Free(data); return; }
  p = DbReplayWalBuf(db, data, fsz);
  // Seed in-memory WAL buffer with the valid prefix [0..p)
  if (p > 0) {
    DbWalEnsureCap(db, p);
    MemCpy(db->wal_buf, data, p);
    db->wal_len = p;
  }
  Free(data);
}

// ---- Public Database API ----

CDolDb *DbOpen(U8 *wal_path=NULL) {
  CDolDb *db = CAlloc(sizeof(CDolDb));
  if (wal_path && wal_path[0] && StrCmp(wal_path, ":memory:")) {
    db->wal_path = StrNew(wal_path);
    DbReplayWal(db);
  }
  return db;
}

U0 DbTxFreeOps(CDolDb *db) {
  CDbTxOp *cur = db->tx_head, *nxt;
  while (cur) {
    nxt = cur->next;
    if (cur->key) Free(cur->key);
    if (cur->val) Free(cur->val);
    Free(cur);
    cur = nxt;
  }
  db->tx_head = NULL;
  db->tx_tail = NULL;
  db->in_tx = FALSE;
}

U0 DbClose(CDolDb *db) {
  I64 i, j, k;
  CDbTable *t;
  if (!db) return;
  DbLock(db);
  DbTxFreeOps(db);
  if (db->wal_path && db->wal_buf && db->wal_len > 0)
    FileWrite(db->wal_path, db->wal_buf, db->wal_len);
  for (i = 0; i < db->table_cnt; i++) {
    t = &db->tables[i];
    for (j = 0; j < t->cap; j++) {
      if (t->rows[j].state == 1) {
        Free(t->rows[j].key);
        Free(t->rows[j].val);
      }
    }
    Free(t->rows);
    for (j = 0; j < t->idx_cnt; j++) {
      for (k = 0; k < t->idxs[j].cap; k++) {
        if (t->idxs[j].slots[k].state == 1) {
          Free(t->idxs[j].slots[k].fval);
          Free(t->idxs[j].slots[k].pkey);
        }
      }
      if (t->idxs[j].slots) Free(t->idxs[j].slots);
    }
  }
  if (db->wal_path) Free(db->wal_path);
  if (db->wal_buf) Free(db->wal_buf);
  DbUnlock(db);
  Free(db);
}

// Rewrite WAL with only live non-expired rows (eliminates tombstones & old updates)
Bool DbCompact(CDolDb *db) {
  I64 i, j;
  F64 now = tS;
  CDbTable *t;
  if (!db || !db->wal_path) return FALSE;
  DbLock(db);
  db->wal_len = 0;
  for (i = 0; i < db->table_cnt; i++) {
    t = &db->tables[i];
    for (j = 0; j < t->cap; j++) {
      if (t->rows[j].state == 1) {
        if (t->rows[j].expires_at <= 0.0 || t->rows[j].expires_at > now)
          DbWalAppendFrame(db, DB_OP_PUT, t->name, t->rows[j].key,
                           t->rows[j].val, t->rows[j].vlen, FALSE);
      }
    }
  }
  if (db->wal_buf && db->wal_len > 0)
    FileWrite(db->wal_path, db->wal_buf, db->wal_len);
  else
    FileWrite(db->wal_path, "", 0);
  DbUnlock(db);
  return TRUE;
}

U0 DbBegin(CDolDb *db) {
  if (!db) return;
  DbLock(db);
  db->in_tx = TRUE;
  DbUnlock(db);
}

U0 DbRollback(CDolDb *db) {
  if (!db) return;
  DbLock(db);
  DbTxFreeOps(db);
  DbUnlock(db);
}

U0 DbCommit(CDolDb *db) {
  CDbTxOp *cur;
  if (!db) return;
  DbLock(db);
  if (db->in_tx && db->tx_head) {
    DbWalAppendFrame(db, DB_OP_TX_BEGIN, NULL, NULL, NULL, 0, FALSE);
    cur = db->tx_head;
    while (cur) {
      if (cur->op == DB_OP_PUT) {
        DbApplyPutNoLock(db, cur->table, cur->key, cur->val, cur->vlen, cur->expires_at);
        DbWalAppendFrame(db, DB_OP_PUT, cur->table, cur->key, cur->val, cur->vlen, FALSE);
      } else if (cur->op == DB_OP_DEL) {
        DbApplyDelNoLock(db, cur->table, cur->key);
        DbWalAppendFrame(db, DB_OP_DEL, cur->table, cur->key, NULL, 0, FALSE);
      }
      cur = cur->next;
    }
    DbWalAppendFrame(db, DB_OP_TX_COMMIT, NULL, NULL, NULL, 0, TRUE);
  }
  DbTxFreeOps(db);
  DbUnlock(db);
}

U0 DbPut(CDolDb *db, U8 *table, U8 *key, U8 *val, I64 vlen=-1, F64 ttl_sec=0.0) {
  F64 exp = 0.0;
  CDbTxOp *node;
  I64 tlen;
  if (!db || !table || !key || !val) return;
  if (vlen < 0) vlen = StrLen(val);
  if (ttl_sec > 0.0) exp = tS + ttl_sec;
  DbLock(db);
  if (db->in_tx) {
    node = CAlloc(sizeof(CDbTxOp));
    node->op = DB_OP_PUT;
    tlen = StrLen(table); if (tlen > 62) tlen = 62;
    MemCpy(node->table, table, tlen); node->table[tlen] = 0;
    node->key = StrNew(key);
    node->val = MAlloc(vlen + 1);
    if (vlen > 0) MemCpy(node->val, val, vlen);
    node->val[vlen] = 0;
    node->vlen = vlen;
    node->expires_at = exp;
    if (!db->tx_head) { db->tx_head = node; db->tx_tail = node; }
    else { db->tx_tail->next = node; db->tx_tail = node; }
  } else {
    DbApplyPutNoLock(db, table, key, val, vlen, exp);
    DbWalAppendFrame(db, DB_OP_PUT, table, key, val, vlen, TRUE);
  }
  DbUnlock(db);
}

// Returns a newly allocated NUL-terminated copy of the value (caller frees), or NULL.
U8 *DbGet(CDolDb *db, U8 *table, U8 *key, I64 *len_out=NULL) {
  CDbTable *t;
  I64 mask, pos;
  U8 *out = NULL;
  F64 now = tS;
  if (len_out) *len_out = 0;
  if (!db || !table || !key || !key[0]) return NULL;
  DbLock(db);
  t = DbFindTable(db, table, FALSE);
  if (t) {
    mask = t->cap - 1;
    pos = DbHashStr(key) & mask;
    while (t->rows[pos].state != 0) {
      if (t->rows[pos].state == 1 && !StrCmp(t->rows[pos].key, key)) {
        if (t->rows[pos].expires_at > 0.0 && t->rows[pos].expires_at <= now) {
          DbApplyDelNoLock(db, table, key);
          DbWalAppendFrame(db, DB_OP_DEL, table, key, NULL, 0, TRUE);
        } else {
          out = MAlloc(t->rows[pos].vlen + 1);
          if (t->rows[pos].vlen > 0) MemCpy(out, t->rows[pos].val, t->rows[pos].vlen);
          out[t->rows[pos].vlen] = 0;
          if (len_out) *len_out = t->rows[pos].vlen;
        }
        break;
      }
      pos = (pos + 1) & mask;
    }
  }
  DbUnlock(db);
  return out;
}

Bool DbDel(CDolDb *db, U8 *table, U8 *key) {
  Bool ok = FALSE;
  CDbTxOp *node;
  I64 tlen;
  if (!db || !table || !key || !key[0]) return FALSE;
  DbLock(db);
  if (db->in_tx) {
    node = CAlloc(sizeof(CDbTxOp));
    node->op = DB_OP_DEL;
    tlen = StrLen(table); if (tlen > 62) tlen = 62;
    MemCpy(node->table, table, tlen); node->table[tlen] = 0;
    node->key = StrNew(key);
    if (!db->tx_head) { db->tx_head = node; db->tx_tail = node; }
    else { db->tx_tail->next = node; db->tx_tail = node; }
    ok = TRUE;
  } else {
    ok = DbApplyDelNoLock(db, table, key);
    if (ok) DbWalAppendFrame(db, DB_OP_DEL, table, key, NULL, 0, TRUE);
  }
  DbUnlock(db);
  return ok;
}

I64 DbCount(CDolDb *db, U8 *table) {
  CDbTable *t;
  I64 c = 0;
  if (!db || !table) return 0;
  DbLock(db);
  t = DbFindTable(db, table, FALSE);
  if (t) c = t->count;
  DbUnlock(db);
  return c;
}

I64 DbNextId(CDolDb *db, U8 *table) {
  CDbTable *t;
  I64 id = 1;
  if (!db || !table) return 1;
  DbLock(db);
  t = DbFindTable(db, table, TRUE);
  if (t) id = t->next_id++;
  DbUnlock(db);
  return id;
}

// Create an O(1) secondary index on a JSON field for a table (backfills existing rows).
Bool DbCreateIndex(CDolDb *db, U8 *table, U8 *field) {
  CDbTable *t;
  CDbIndex *ix;
  I64 i;
  CJsonVal *jv, *fv;
  U8 ibuf[32], *sv;
  if (!db || !table || !field || !field[0]) return FALSE;
  DbLock(db);
  t = DbFindTable(db, table, TRUE);
  if (!t || t->idx_cnt >= DB_MAX_INDEXES) { DbUnlock(db); return FALSE; }
  for (i = 0; i < t->idx_cnt; i++) {
    if (!StrCmp(t->idxs[i].field, field)) { DbUnlock(db); return TRUE; }
  }
  ix = &t->idxs[t->idx_cnt++];
  MemSet(ix, 0, sizeof(CDbIndex));
  i = StrLen(field); if (i > 62) i = 62;
  MemCpy(ix->field, field, i); ix->field[i] = 0;
  DbIdxRehash(ix, 32);
  // Backfill existing rows
  for (i = 0; i < t->cap; i++) {
    if (t->rows[i].state == 1 && t->rows[i].val) {
      jv = JsonParse(t->rows[i].val);
      if (jv && jv->type == JSON_OBJECT) {
        fv = JsonGet(jv, field);
        if (fv) {
          sv = NULL;
          if (fv->type == JSON_STR && fv->sval) sv = fv->sval;
          else if (fv->type == JSON_INT) { StrPrint(ibuf, "%d", fv->ival); sv = ibuf; }
          if (sv) DbIdxPut(ix, sv, t->rows[i].key);
        }
      }
      if (jv) JsonFree(jv);
    }
  }
  DbUnlock(db);
  return TRUE;
}

U8 *DbFindKeyByIndex(CDolDb *db, U8 *table, U8 *field, U8 *val) {
  CDbTable *t;
  I64 i;
  U8 *found = NULL, *pk;
  if (!db || !table || !field || !val) return NULL;
  DbLock(db);
  t = DbFindTable(db, table, FALSE);
  if (t) {
    for (i = 0; i < t->idx_cnt; i++) {
      if (!StrCmp(t->idxs[i].field, field)) {
        pk = DbIdxFind(&t->idxs[i], val);
        if (pk) found = StrNew(pk);
        break;
      }
    }
  }
  DbUnlock(db);
  return found;
}

// ---- HolyC-Native Struct Reflection ORM (lastclass!) ----

// Save any HolyC struct into `table` under numeric `id` (auto-assigns if id <= 0).
I64 DbSaveClass(CDolDb *db, U8 *table, I64 id, U8 *obj, U8 *class_name=lastclass) {
  U8 kbuf[32], *js;
  if (!db || !table || !obj) return -1;
  if (id <= 0) id = DbNextId(db, table);
  StrPrint(kbuf, "%d", id);
  js = JsonMarshalClass(obj, class_name);
  if (!js) return -1;
  DbPut(db, table, kbuf, js, StrLen(js), 0.0);
  Free(js);
  return id;
}

Bool DbLoadClass(CDolDb *db, U8 *table, I64 id, U8 *obj, U8 *class_name=lastclass) {
  U8 kbuf[32], *js;
  CJsonVal *jv;
  Bool ok = FALSE;
  if (!db || !table || id <= 0 || !obj) return FALSE;
  StrPrint(kbuf, "%d", id);
  js = DbGet(db, table, kbuf);
  if (!js) return FALSE;
  jv = JsonParse(js);
  Free(js);
  if (jv) {
    ok = JsonUnmarshalClass(jv, obj, class_name);
    JsonFree(jv);
  }
  return ok;
}

Bool DbFindClassBy(CDolDb *db, U8 *table, U8 *field, U8 *val, U8 *obj,
                   U8 *class_name=lastclass, I64 *id_out=NULL) {
  U8 *pk, *js;
  CJsonVal *jv;
  Bool ok = FALSE;
  pk = DbFindKeyByIndex(db, table, field, val);
  if (!pk) return FALSE;
  js = DbGet(db, table, pk);
  if (id_out) *id_out = Str2I64(pk);
  Free(pk);
  if (!js) return FALSE;
  jv = JsonParse(js);
  Free(js);
  if (jv) {
    ok = JsonUnmarshalClass(jv, obj, class_name);
    JsonFree(jv);
  }
  return ok;
}

// ---- Cap'n Proto Zero-Copy Binary Storage & Full-Table Wire Export ----

I64 DbSaveCapn(CDolDb *db, U8 *table, I64 id, U8 *obj, U8 *class_name=lastclass) {
  U8 kbuf[32];
  CCapnBuf cb;
  if (!db || !table || !obj) return -1;
  if (id <= 0) id = DbNextId(db, table);
  StrPrint(kbuf, "%d", id);
  CapnInit(&cb, 64);
  if (!CapnEncodeClass(&cb, obj, class_name)) { CapnFree(&cb); return -1; }
  DbPut(db, table, kbuf, cb.words, CapnWireBytes(&cb), 0.0);
  CapnFree(&cb);
  return id;
}

Bool DbLoadCapn(CDolDb *db, U8 *table, I64 id, U8 *obj, U8 *class_name=lastclass) {
  U8 kbuf[32], *wire;
  I64 wlen = 0;
  Bool ok;
  if (!db || !table || id <= 0 || !obj) return FALSE;
  StrPrint(kbuf, "%d", id);
  wire = DbGet(db, table, kbuf, &wlen);
  if (!wire) return FALSE;
  ok = CapnDecodeWireClass(wire, wlen, obj, class_name);
  Free(wire);
  return ok;
}

// Export all live rows of `table` into a single zero-copy Cap'n Proto message:
// root: data[0]=row_count, ptr[0]=table_name, ptr[1]=list of {ptr[0]=key, ptr[1]=val}
Bool DbExportCapnTable(CDolDb *db, U8 *table, CCapnBuf *out) {
  CDbTable *t;
  CCapnStruct root, item;
  CCapnList lst;
  I64 i, live = 0, idx = 0;
  F64 now = tS;
  if (!db || !table || !out) return FALSE;
  DbLock(db);
  t = DbFindTable(db, table, FALSE);
  if (t) {
    for (i = 0; i < t->cap; i++) {
      if (t->rows[i].state == 1 &&
          (t->rows[i].expires_at <= 0.0 || t->rows[i].expires_at > now))
        live++;
    }
  }
  CapnInitRootStruct(out, 1, 2, &root);
  CapnSetI64(out, &root, 0, live);
  CapnSetText(out, &root, 0, table);
  CapnInitStructList(out, &root, 1, live, 0, 2, &lst);
  if (t && live > 0) {
    for (i = 0; i < t->cap && idx < live; i++) {
      if (t->rows[i].state == 1 &&
          (t->rows[i].expires_at <= 0.0 || t->rows[i].expires_at > now)) {
        CapnListGetStruct(out, &lst, idx++, &item);
        CapnSetText(out, &item, 0, t->rows[i].key);
        CapnSetData(out, &item, 1, t->rows[i].val, t->rows[i].vlen);
      }
    }
  }
  DbUnlock(db);
  return TRUE;
}

// ---- JSON List / Substring Search & Live DolDoc Table Inspector ----

U8 *DbListJson(CDolDb *db, U8 *table, I64 limit=50, I64 offset=0, U8 *search=NULL) {
  CDbTable *t;
  CJsonBuf jb;
  CJsonVal *chk;
  I64 i, matched = 0, emitted = 0;
  F64 now = tS;
  Bool hit, is_json;
  U8 *tlabel = "";
  if (table) tlabel = table;
  JbInit(&jb, 1024);
  JbObjStart(&jb);
  JbKvStr(&jb, "table", tlabel);
  DbLock(db);
  t = DbFindTable(db, table, FALSE);
  JbKey(&jb, "items");
  JbArrStart(&jb);
  if (t) {
    for (i = 0; i < t->cap; i++) {
      if (t->rows[i].state == 1) {
        if (t->rows[i].expires_at <= 0.0 || t->rows[i].expires_at > now) {
          hit = (!search || !search[0] ||
                 StrIMatch(search, t->rows[i].key) != NULL ||
                 StrIMatch(search, t->rows[i].val) != NULL);
          if (hit) {
            if (matched >= offset && emitted < limit) {
              JbObjStart(&jb);
              JbKvStr(&jb, "key", t->rows[i].key);
              JbKey(&jb, "value");
              is_json = FALSE;
              if (t->rows[i].val && (t->rows[i].val[0] == '{' || t->rows[i].val[0] == '[')) {
                chk = JsonParse(t->rows[i].val);
                if (chk) { is_json = TRUE; JsonFree(chk); }
              }
              if (is_json) {
                JbComma(&jb);
                JbRaw(&jb, t->rows[i].val, t->rows[i].vlen);
              } else if (t->rows[i].val) {
                JbStr(&jb, t->rows[i].val);
              } else {
                JbStr(&jb, "");
              }
              JbObjEnd(&jb);
              emitted++;
            }
            matched++;
          }
        }
      }
    }
  }
  JbArrEnd(&jb);
  JbKvI64(&jb, "total", matched);
  JbKvI64(&jb, "returned", emitted);
  DbUnlock(db);
  JbObjEnd(&jb);
  return jb.buf;
}

// Escape DolDoc control characters ('$$' -> '$$$$') so stored strings (such as
// Argon2id PHC hashes) render literally inside CDoc without tag injection.
U0 DbDocPutEscaped(CDoc *doc, U8 *s) {
  I64 slen, i, out_len = 0;
  U8 *esc;
  if (!doc || !s) return;
  slen = StrLen(s);
  esc = MAlloc(slen * 2 + 1);
  for (i = 0; i < slen; i++) {
    if (s[i] == '$$') { esc[out_len++] = '$$'; esc[out_len++] = '$$'; }
    else esc[out_len++] = s[i];
  }
  esc[out_len] = 0;
  DocPutS(doc, esc);
  Free(esc);
}

// Build a live TempleOS CDoc inspecting any DolNet/DB.HC table (renderable directly as HTML5!)
CDoc *DbTableToDolDoc(CDolDb *db, U8 *table, U8 *title=NULL) {
  CDoc *doc = DocNew;
  CDbTable *t;
  I64 i, shown = 0;
  F64 now = tS;
  U8 *hdr = table;
  if (title) hdr = title;

  DocPrint(doc, "$$WW,1$$$$FG,BLUE$$$$BK,1$$=== DolNet/DB.HC Table: %s ===$$BK,0$$$$FG$$\n\n", hdr);
  DbLock(db);
  t = DbFindTable(db, table, FALSE);
  if (!t) {
    DocPrint(doc, "$$FG,RED$$Table '%s' does not exist yet.$$FG$$\n", table);
  } else {
    DocPrint(doc, "Rows: $$FG,GREEN$$%d$$FG$$ | Next ID: $$FG,CYAN$$%d$$FG$$ | Secondary Indexes: %d",
             t->count, t->next_id, t->idx_cnt);
    for (i = 0; i < t->idx_cnt; i++) DocPrint(doc, " [%s]", t->idxs[i].field);
    DocPrint(doc, "\n\n");
    for (i = 0; i < t->cap && shown < 100; i++) {
      if (t->rows[i].state == 1 &&
          (t->rows[i].expires_at <= 0.0 || t->rows[i].expires_at > now)) {
        DocPrint(doc, "$$TR,\"Row [%s] (%d bytes)\"$$\n$$ID,2$$",
                 t->rows[i].key, t->rows[i].vlen);
        DbDocPutEscaped(doc, t->rows[i].val);
        DocPrint(doc, "\n$$ID,-2$$");
        shown++;
      }
    }
  }
  DbUnlock(db);
  return doc;
}

#endif
