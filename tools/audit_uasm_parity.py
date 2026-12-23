#!/usr/bin/env python3
"""Audit 100% disassembly parity of Src/UAsmX64.HC across all LTO HCRT2.BIN functions.

Runs DisasOpc() inside aiwnios on every HTT_FUN in HCRT2.BIN, reporting any
unknown opcodes (empty DisasOpc output) or exceptions.
"""
import collections
import os
import shutil
import subprocess as sp
import sys
import tempfile
from pathlib import Path

HC = r"""
U0 AuditAll() {
  I64 *addrs = MAlloc(4096 * 8);
  U8 **names = MAlloc(4096 * 8);
  I64 cnt = 0, i, j, ta, sz, tot_fns = 0, tot_insns = 0, tot_bad = 0, tot_exc = 0;
  U8 *tn, *fn_base, *cur_p, *fn_end, *nxt;
  CHashTable *ht;
  CHash *h;
  CHashFun *f;
  CDoc *d = DocNew;
  CHashFun *anchor = HashFind("StrUtil", Fs->hash_table, HTT_FUN);
  I64 lo = 0, hi = 0x7FFFFFFFFFFFFFFF;
  if (anchor) {
    lo = anchor->exe_addr - 0x400000;
    hi = anchor->exe_addr + 0x400000;
  }
  for (ht = Fs->hash_table; ht; ht = ht->next) {
    for (i = 0; i <= ht->mask; i++) {
      for (h = ht->body[i]; h; h = h->next) {
        if ((h->type & HTT_FUN) && !(h->type & HTF_IMPORT)) {
          f = h;
          if (f->exe_addr >= lo && f->exe_addr <= hi && IsValidPtr(f->exe_addr) && cnt < 4096) {
            addrs[cnt] = f->exe_addr;
            names[cnt] = f->str;
            cnt++;
          }
        }
      }
    }
  }
  for (i = 0; i < cnt; i++)
    for (j = i + 1; j < cnt; j++)
      if (addrs[j] < addrs[i]) {
        ta = addrs[i]; addrs[i] = addrs[j]; addrs[j] = ta;
        tn = names[i]; names[i] = names[j]; names[j] = tn;
      }
  for (i = 0; i + 1 < cnt; i++) {
    sz = addrs[i+1] - addrs[i];
    if (sz > 0 && sz <= 0x10000 && IsValidPtr(addrs[i]) && IsValidPtr(addrs[i] + sz - 1)) {
      fn_base = addrs[i];
      cur_p = fn_base;
      fn_end = fn_base + sz;
      tot_fns++;
      while (cur_p < fn_end) {
        if (cur_p[0] == 0xCC) {
          cur_p++;
        } else {
          nxt = cur_p + 1;
          try {
            nxt = DisasOpc(d, cur_p);
          } catch {
            if (tot_exc < 40)
              "EXC %s+0x%X ch=%X bytes=%02X %02X %02X %02X %02X %02X %02X\n",
                names[i], cur_p - fn_base, Fs->except_ch,
                cur_p[0], cur_p[1], cur_p[2], cur_p[3], cur_p[4], cur_p[5], cur_p[6];
            tot_exc++;
            Fs->catch_except = TRUE;
            nxt = cur_p + 1;
          }
          tot_insns++;
          if (d->head.next == &d->head) {
            "MISS %s+0x%X bytes=%02X %02X %02X %02X %02X %02X %02X\n",
              names[i], cur_p - fn_base,
              cur_p[0], cur_p[1], cur_p[2], cur_p[3], cur_p[4], cur_p[5], cur_p[6];
            tot_bad++;
          }
          DocClear(d);
          if (nxt <= cur_p) break;
          cur_p = nxt;
        }
      }
    }
  }
  DocDel(d);
  Free(addrs);
  Free(names);
  "TOTAL fns=%d insns=%d bad=%d exc=%d\n", tot_fns, tot_insns, tot_bad, tot_exc;
}
AuditAll;
ExitAiwnios(0);
"""


def main():
    root = Path(__file__).resolve().parent.parent
    aiwn = Path(sys.argv[1]) if len(sys.argv) > 1 else root / "bazel-bin" / "aiwnios"
    hcrt = Path(sys.argv[2]) if len(sys.argv) > 2 else root / "bazel-bin" / "HCRT2.BIN"
    dbg = hcrt.with_suffix(".DBG.Z")
    env = dict(os.environ, SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy")
    with tempfile.TemporaryDirectory(prefix="aiwn-uasm-audit-", dir="/tmp/opencode") as td:
        td = Path(td)
        shutil.copyfile(hcrt, td / "HCRT2.BIN")
        if dbg.exists():
            shutil.copyfile(dbg, td / "HCRT2.DBG.Z")
        for s in ("Src", "Doc", "God"):
            if (root / s).exists():
                (td / s).symlink_to(root / s)
        (td / "t.HC").write_text(HC)
        p = sp.run([str(aiwn), "-c", "-t", str(td), "t.HC"], env=env, text=True, capture_output=True)
    misses = []
    excs = []
    totals = []
    for line in p.stdout.splitlines():
        if line.startswith("MISS "):
            misses.append(line)
        elif line.startswith("EXC "):
            excs.append(line)
        elif line.startswith("TOTAL "):
            totals.append(line)
    if not totals:
        print("Audit did not complete. stdout tail:", p.stdout[-600:], file=sys.stderr)
        print("stderr tail:", p.stderr[-400:], file=sys.stderr)
        return 1
    for t in totals:
        print(t)
    if excs:
        print(f"\nExceptions ({len(excs)}):")
        for e in excs[:20]:
            print(" ", e)
    if misses:
        # Group misses by leading opcode bytes (first 5 bytes for EVEX/VEX, first 3 otherwise)
        by_sig = collections.Counter()
        sample = {}
        for m in misses:
            b = m.split("bytes=", 1)[1].split()
            key = " ".join(b[:5] if b[0] in ("62", "C4") else b[:3])
            by_sig[key] += 1
            sample.setdefault(key, m)
        print(f"\nUnique miss signatures ({len(by_sig)}, total {len(misses)}):")
        for k, c in by_sig.most_common(40):
            print(f"  {c:4d}x  {sample[k]}")
    return 1 if (misses or excs) else 0


if __name__ == "__main__":
    sys.exit(main())
