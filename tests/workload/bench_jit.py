#!/usr/bin/env python3
"""Compare JIT compile latency and generated-code execution in Chromium."""
import argparse
import json
from pathlib import Path
from statistics import median
from time import perf_counter
from urllib.parse import urlparse

from playwright.sync_api import sync_playwright

from run_browser import HERE, mount, queue, read, until


# Compute the reference independently of the HolyC compiler. A uint64 does
# not overflow for these inputs (the hot branch masks products to 32 bits).
def checksums():
    x = 123
    for i in range(1_000_000):
        for n in range(8):
            if x & 1:
                x = (x * 1664525 + i + n) & 0xFFFFFFFF
            elif x & 2:
                x = (x + (x << 5) + i) & 0xFFFFFFFF
            else:
                x = (x ^ (i >> 2) ^ n) + 1013904223
            if x & 16:
                x ^= x >> 13
            if x & 128:
                x += 1234567
    y = 123
    for i in range(16_000_000):
        y = (y * 1664525 + i + 1013904223) & 0xFFFFFFFF
    return (x, y)


def compile_fixture():
    functions = [
        f"U64 JitCompile{i}(U64 x) {{if(x&{1+(i%7)}) return x*{i+13}; return x+{i};}}"
        for i in range(400)
    ]
    return ("\n".join(functions) +
            '\nFileWrite("JitCold","ok",2);\n').encode()


RUN_MEASURED = """async ([source, path, timeout]) => {
    const deadline = performance.now() + timeout;
    const ready = () => {
        try { return Module.FS.stat(path).size > 0; } catch (_) { return false; }
    };
    if (ready()) throw Error('Benchmark marker is already present');
    let start;
    do {
        start = performance.now();
        if (Module.ccall('AiwnWasmRunText','number',['string'],[source])) break;
        if (start >= deadline) throw Error('Guest did not accept benchmark command');
        await new Promise(resolve => setTimeout(resolve, 5));
    } while (true);
    while (!ready()) {
        if (performance.now() - start > timeout) throw Error('Benchmark timed out: '+path);
        await new Promise(resolve => setTimeout(resolve, 5));
    }
    return performance.now() - start;
}"""


def run(browser, url, expected, timeout):
    with browser.new_context() as context:
        context.add_init_script("Object.defineProperty(navigator,'hardwareConcurrency',{value:4})")
        page = context.new_page()
        boot_start = perf_counter()
        response = page.goto(url, wait_until="domcontentloaded", timeout=timeout)
        if not response or not response.ok:
            raise RuntimeError("Could not load benchmark page")
        missing = page.evaluate("missingFeatures()")
        if missing:
            raise RuntimeError(f"Browser lacks {missing}")
        queue(page, 'FileWrite("JitBenchReady","ok",2);', timeout)
        until(page, timeout, lambda: read(page, "/JitBenchReady") == "ok", "guest ready")
        boot_ms = 1000 * (perf_counter() - boot_start)
        mount(page, "/JitCold.HC", compile_fixture())
        mount(page, "/JitBench.HC", (HERE / "jit_bench.HC").read_bytes() +
              b'\nFileWrite("JitPrepared","ok",2);\n')
        cold = page.evaluate(RUN_MEASURED, ['#include "/JitCold.HC";', "/JitCold", timeout])
        page.evaluate(RUN_MEASURED, ['#include "/JitBench.HC";', "/JitPrepared", timeout])
        hot = page.evaluate(RUN_MEASURED, ["JitBench;", "/JitBenchResult", timeout])
        raw = read(page, "/JitBenchResult").rstrip("\x05\n")
        times = [[], []]
        for line in raw.splitlines():
            phase, iteration, checksum, duration = line.split()
            phase, iteration = int(phase), int(iteration)
            duration = float(duration)
            if int(checksum) != expected[phase] or iteration != len(times[phase]) or not duration > 0:
                raise RuntimeError(f"Bad JIT benchmark result: {line!r}")
            times[phase].append(round(1000 * duration, 3))
        if list(map(len, times)) != [6, 6]:
            raise RuntimeError(f"Missing JIT samples: {times}")
        return {"url": url, "chromium": browser.version, "checksums": expected,
                "boot_to_command_ms": round(boot_ms, 1), "cold_400_ms": round(cold, 1), "hot_wall_ms": round(hot, 1),
                "branch_ms": times[0], "leaf_ms": times[1],
                "branch_warm_median_ms": median(times[0][1:]),
                "leaf_warm_median_ms": median(times[1][1:])}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--url", action="append", required=True, help="Local run.html; repeat to compare builds")
    parser.add_argument("--executable", type=Path)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--repeat", type=int, default=5)
    parser.add_argument("--timeout", type=int, default=60000)
    args = parser.parse_args()
    if any(urlparse(url).hostname not in ("localhost", "127.0.0.1", "::1") for url in args.url):
        parser.error("only local test pages are supported")
    if min(args.repeat, args.timeout) < 1:
        parser.error("repeat and timeout must be positive")
    args.out.parent.mkdir(parents=True, exist_ok=True)
    expected = checksums()
    with sync_playwright() as pw, args.out.open("w") as log:
        browser = pw.chromium.launch(executable_path=args.executable, args=[
            "--use-gl=angle", "--use-angle=swiftshader", "--enable-unsafe-swiftshader",
        ])
        for i in range(args.repeat):
            order = args.url if i % 2 == 0 else reversed(args.url)
            for url in order:
                row = run(browser, url, expected, args.timeout)
                row["trial"] = i + 1
                print(json.dumps(row), file=log, flush=True)
                print(json.dumps(row), flush=True)
        browser.close()


if __name__ == "__main__":
    main()
