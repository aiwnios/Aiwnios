#!/usr/bin/env python3
"""Exercise Cranelift-generated modules from real Aiwnios HolyC in Chromium."""
import argparse
import base64
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

from playwright.sync_api import sync_playwright
from bench_native_codegen import DEFAULT, ROOT, dense_source, weight
from run_browser import mount, queue, read, until

SOURCES = {
    "Dense": dense_source(),
    "Memory": """I64 CrMemory(I64 *p,I64 x) {
  I64 before=*p;
  *p=before+x;
  return *p^before;
}
""",
    "Numeric": """I64 CrNumeric(F64 a,F64 b,I64 x) {
  I16 narrowed=x;
  if (a*2.0>b)
    return narrowed;
  return narrowed+9000;
}
""",
    "Callback": """I64 CrCallback(I64 (*fp)(I64),I64 x) {
  return (*fp)(x)+9;
}
""",
}

LINK = """data => {
    const bytes = Uint8Array.from(atob(data), c => c.charCodeAt(0));
    const saved = Module.stackSave();
    try {
        const ptr = Module.stackAlloc(BigInt(bytes.length));
        Module.HEAPU8.set(bytes, Number(ptr));
        const idx = Module.aiwnLateLink(ptr, bytes.length, -1);
        const rec = Module.aiwnJitRegFind(idx);
        if (!rec || !bytes.every((byte, i) => byte === rec.bytes[i]))
            throw new Error('module did not round-trip through the shared registry');
        return idx;
    } finally { Module.stackRestore(saved); }
}"""


def generate(build, drive):
    for name in ("Src", "God", "Doc"):
        (drive / name).symlink_to(ROOT / name, target_is_directory=True)
    for name in ("HCRT2.BIN", "HCRT2.DBG.Z"):
        shutil.copyfile(build / name, drive / name)
    modules = {}
    for key, source in SOURCES.items():
        (drive / f"{key}.HC").write_text(source + "\nExitAiwnios;\n")
        out = drive / f"{key}.wasm"
        env = dict(os.environ, AIWN_CL_WASM_RUNTIME="1", AIWN_CL_WASM_FUNCTION="__stmt_2",
                   AIWN_CL_WASM_OUTPUT=str(out))
        proc = subprocess.run([build / "aiwnios", "-c", "-t", drive, f"{key}.HC"],
                              text=True, errors="replace", timeout=15, env=env,
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        if proc.returncode or not out.is_file() or proc.stdout.count("WASM exported __stmt_2\n") != 1:
            raise RuntimeError(f"{key} export failed:\n{proc.stdout[-3500:]}")
        modules[key] = out.read_bytes()
    return modules


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build_dir", type=Path)
    parser.add_argument("--chromium", type=Path, required=True)
    parser.add_argument("--url", required=True, help="served Aiwnios /wasm/run.html")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="aiwn-cl-runtime-") as tmp:
        modules = generate(args.build_dir.resolve(), Path(tmp))
    with sync_playwright() as pw:
        browser = pw.chromium.launch(executable_path=args.chromium.resolve(),
            args=["--use-gl=angle", "--use-angle=swiftshader", "--enable-unsafe-swiftshader"])
        page = browser.new_page()
        page.add_init_script("Object.defineProperty(navigator, 'hardwareConcurrency', {get: () => 2});")
        page.on("pageerror", lambda error: print(f"PAGE ERROR: {error}", flush=True))
        page.on("console", lambda message: print(f"PAGE {message.type}: {message.text}", flush=True)
                if message.type in ("error", "warning") else None)
        page.goto(args.url, wait_until="domcontentloaded", timeout=20000)
        queue(page, 'FileWrite("CrReady","ok",2);', 25000)
        until(page, 25000, lambda: read(page, "/CrReady") == "ok", "guest ready")
        slots = {key: page.evaluate(LINK, base64.b64encode(module).decode())
                 for key, module in modules.items()}
        strlen = page.evaluate("""() => [...Module.aiwnCImportNames.entries()]
            .find(([index, name]) => name === 'StrLen' && index < 1048576)?.[0] ?? 0""")
        assert strlen, "missing host StrLen import"
        probe = f"""
I64 (*cr_dense)(I64 x)={slots['Dense']};
I64 (*cr_mem)(I64 *p,I64 x)={slots['Memory']};
I64 (*cr_call)(I64 addr,I64 x)={slots['Callback']};
I64 (*cr_numeric)(F64 a,F64 b,I64 x)={slots['Numeric']};
I64 original_cell=100;
I64 CrMirTarget(I64 x) {{
  Sleep(10);
  return x*3+2;
}}
I64 cr_checks=0,cr_jobresult=-1234;
if ((*cr_dense)(-16)=={weight(-16)} && (*cr_dense)(5)=={DEFAULT} &&
    (*cr_dense)(4294967280)=={DEFAULT}) cr_checks|=1;
if ((*cr_mem)(&original_cell,27)==(127^100) && original_cell==127) cr_checks|=2;
if ((*cr_call)(&CrMirTarget,14)==53) cr_checks|=4;
if ((*cr_call)(cr_dense,-16)=={weight(-16) + 9}) cr_checks|=8;
if ((*cr_call)({strlen},"wasm")==13) cr_checks|=32;
if ((*cr_numeric)(2.5,4.0,65535)==-1 && (*cr_numeric)(1.0,4.0,65537)==9001) cr_checks|=64;
if (mp_cnt>=2) {{
  CJob *job=JobQue(cr_dense,-16,1,0);
  if (job) cr_jobresult=JobResGet(job);
  if (cr_jobresult=={weight(-16)}) cr_checks|=16;
}}
FileWrite("CrResult",&cr_checks,8);
I64 cr_mp=mp_cnt;
FileWrite("CrCores",&cr_mp,8);
FileWrite("CrJob",&cr_jobresult,8);
"""
        mount(page, "/CrTest.HC", probe.encode())
        queue(page, '#include "/CrTest.HC";', 15000)
        result = until(page, 15000, lambda: page.evaluate("""() => {
            try { return Array.from(Module.FS.readFile('/CrResult')); }
            catch (_) { return null; }
        }"""), "Cranelift module calls from HolyC")
        result = int.from_bytes(bytes(result), "little")
        if result != 127:
            details = page.evaluate("""() => Object.fromEntries(['/CrCores', '/CrJob']
                .map(path => [path, Array.from(Module.FS.readFile(path))]))""")
            detail = {k: int.from_bytes(bytes(v), "little", signed=True) for k, v in details.items()}
            raise AssertionError(f"guest check bits {result:07b}, expected 1111111: {detail}")
        print(f"Chromium {browser.version}: registered and called all 4 Cranelift exports")
        print("Switch, F64/I16 types, shared memory, host FFI, suspending callbacks and worker replay: PASS")


if __name__ == "__main__":
    main()
