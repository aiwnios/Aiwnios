#!/usr/bin/env python3
"""Exercise and benchmark the MIR WASM fixed-size memory intrinsics."""
import argparse
import json
from pathlib import Path
from statistics import median
from urllib.parse import urlparse

from playwright.sync_api import sync_playwright

from bench_jit import RUN_MEASURED
from run_browser import mount, queue, read, until


def exact_source():
    cases = []
    for n in range(129):
        # The literal lengths exercise each generated chunk layout. Keep the
        # reference scalar and inspect sentinels independently of MemCmp.
        cases.append(f"""
Bool SimdExact{n}()
{{
  U8 actual[160],expected[160];
  I64 i;
  for (i=0;i<160;i++) {{
    actual[i]=(i*19+73)&255;
    expected[i]=actual[i];
  }}
  if (MemSet(actual+3,204,{n})!=actual+3) return FALSE;
  for (i=0;i<{n};i++) expected[3+i]=204;
  for (i=0;i<160;i++) if (actual[i]!=expected[i]) return FALSE;
  for (i=0;i<160;i++) {{
    actual[i]=(i*29+11)&255;
    expected[i]=actual[i];
  }}
  if (MemCpy(actual+5,actual+3,{n})!=actual+5) return FALSE;
  for (i={n};i>0;i--) expected[4+i]=expected[2+i];
  for (i=0;i<160;i++) if (actual[i]!=expected[i]) return FALSE;
  if (MemCpy(actual+3,actual+5,{n})!=actual+3) return FALSE;
  for (i=0;i<{n};i++) expected[3+i]=expected[5+i];
  for (i=0;i<160;i++) if (actual[i]!=expected[i]) return FALSE;
  if (MemCmp(actual+3,expected+3,{n})) return FALSE;
  for (i=0;i<{n};i++) {{
    actual[3+i]^=255;
    if (!MemCmp(actual+3,expected+3,{n})) return FALSE;
    actual[3+i]^=255;
  }}
  actual[3+{n}]^=255;
  return !MemCmp(actual+3,expected+3,{n});
}}
""")
    checks = "\n".join(f"  if (!SimdExact{n}) return {n}+1;" for n in range(129))
    return ("\n".join(cases) + "\nI64 SimdCheck() {\n" + checks + "\n  return 0;\n}\n").encode()


BENCH = b"""
U0 SimdCopyLoop(U8 *p,I64 count)
{
  I64 i;
  for (i=0;i<count;i++) {
    MemCpy(p+5,p+3,127);
    MemCpy(p+3,p+5,127);
  }
}

U0 SimdFillLoop(U8 *p,I64 count)
{
  I64 i;
  for (i=0;i<count;i++)
    MemSet(p+3,90,127);
}

I64 SimdCompareLoop(U8 *p,U8 *q,I64 count)
{
  I64 i,miss=0;
  for (i=0;i<count;i++) {
    p[126]=i&1;
    if (MemCmp(p,q,127))
      miss++;
  }
  return miss;
}

U0 SimdBench()
{
  U8 p[160],q[160],*line;
  I64 phase,r,i,check;
  F64 start,elapsed;
  CDoc *results=DocNew;
  for (phase=0;phase<3;phase++) {
    for (r=0;r<5;r++) {
      for (i=0;i<160;i++) {
        p[i]=i&1;
        q[i]=i&1;
      }
      start=tS;
      if (phase==0)
        SimdCopyLoop(p,10000000);
      else if (phase==1)
        SimdFillLoop(p,15000000);
      else
        check=SimdCompareLoop(p,q,15000000);
      elapsed=tS-start;
      if (phase==0) check=p[3]+p[4]+p[131];
      if (phase==1) check=p[3]+p[129]+p[130];
      DocPrint(results,"%d %d %d %5.6f\\n",phase,r,check,elapsed);
    }
  }
  line=DocSave(results);
  FileWrite("SimdResults",line,StrLen(line));
  Free(line);
  DocDel(results);
}
U64 simd_entries[3];
simd_entries[0]=&SimdCopyLoop;
simd_entries[1]=&SimdFillLoop;
simd_entries[2]=&SimdCompareLoop;
FileWrite("SimdEntries",simd_entries,sizeof(simd_entries));
FileWrite("SimdBenchPrepared","ok",2);
"""


def trial(browser, url, timeout, folder, verify):
    with browser.new_context() as context:
        context.add_init_script("Object.defineProperty(navigator,'hardwareConcurrency',{value:4})")
        page = context.new_page()
        page.goto(url, wait_until="domcontentloaded", timeout=timeout)
        queue(page, 'FileWrite("SimdReady","ok",2);', timeout)
        until(page, timeout, lambda: read(page, "/SimdReady") == "ok", "guest ready")
        if verify:
            mount(page, "/SimdExact.HC", exact_source())
            cmd = ('#include "/SimdExact.HC";'
                   'I64 e=SimdCheck;U8 *s=MStrPrint("%d",e);'
                   'FileWrite("SimdCheckResult",s,StrLen(s));Free(s);')
            page.evaluate(RUN_MEASURED, [cmd, "/SimdCheckResult", timeout])
            code = read(page, "/SimdCheckResult")
            if code != "0":
                raise RuntimeError(f"Bad fixed-size memory operation at length {int(code) - 1}")
        mount(page, "/SimdBench.HC", BENCH)
        page.evaluate(RUN_MEASURED, ['#include "/SimdBench.HC";', "/SimdBenchPrepared", timeout])
        if verify:
            modules = page.evaluate("""() => {
                const f = Module.FS.readFile('/SimdEntries');
                const dv = new DataView(f.buffer, f.byteOffset, f.byteLength);
                return [0, 8, 16].map(off =>
                    Array.from(Module.aiwnJitRegFind(Number(dv.getBigUint64(off, true))).bytes));
            }""")
            label = urlparse(url).path.strip("/").split("/")[0]
            for name, data in zip(("copy", "fill", "compare"), modules, strict=True):
                (folder / f"{label}-{name}.wasm").write_bytes(bytes(data))
        total = page.evaluate(RUN_MEASURED, ["SimdBench;", "/SimdResults", timeout])
        rows = [[], [], []]
        for line in read(page, "/SimdResults").rstrip("\x05\n").splitlines():
            phase, repeat, checksum, sec = line.split()
            phase, repeat, checksum, sec = int(phase), int(repeat), int(checksum), float(sec)
            # Copy preserves the parity pattern; fill changes bytes 3..129.
            if repeat != len(rows[phase]) or checksum != (2, 180, 7_500_000)[phase] or sec <= 0:
                raise RuntimeError(f"Incorrect SIMD benchmark output {line!r}")
            rows[phase].append(round(1000 * sec, 2))
        if list(map(len, rows)) != [5, 5, 5]:
            raise RuntimeError("Missing SIMD benchmark samples")
        names = ("copy_127_pairs", "fill_127", "compare_127")
        return {"site": url, "chromium": browser.version, "wall_ms": round(total, 2),
                "samples_ms": dict(zip(names, rows, strict=True)),
                "warm_medians_ms": dict(zip(names, [median(r[1:]) for r in rows], strict=True)),
                "verified_lengths": 129 if verify else 0}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--url", action="append", required=True)
    parser.add_argument("--executable", type=Path)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--repeat", type=int, default=5)
    parser.add_argument("--timeout", type=int, default=60000)
    args = parser.parse_args()
    if args.repeat < 1 or args.timeout < 1 or any(
            urlparse(u).hostname not in ("localhost", "127.0.0.1", "::1") for u in args.url):
        parser.error("use positive repeats/timeouts and local test pages")
    args.out.parent.mkdir(parents=True, exist_ok=True)
    with sync_playwright() as pw, args.out.open("w") as log:
        b = pw.chromium.launch(executable_path=args.executable, args=[
            "--use-gl=angle", "--use-angle=swiftshader", "--enable-unsafe-swiftshader",
        ])
        for i in range(args.repeat):
            order = args.url if i % 2 == 0 else list(reversed(args.url))
            for url in order:
                row = trial(b, url, args.timeout, args.out.parent, i == 0)
                row["trial"] = i + 1
                print(json.dumps(row), file=log, flush=True)
                print(json.dumps(row), flush=True)
        b.close()


if __name__ == "__main__":
    main()
