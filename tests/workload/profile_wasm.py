#!/usr/bin/env python3
"""Profile the browser WASM runtime and Talons in separate startup/game phases."""
import argparse
from collections import Counter
import json
from pathlib import Path
import time
from urllib.parse import urlparse

from playwright.sync_api import sync_playwright

from run_browser import ROOT, TRACK_WEBGL, mount, queue, read, until


def talons_source():
    source = (ROOT / "Demo/Games/Talons.HC").read_bytes()
    entry = b'\nTalons;\n'
    terrain = b'    DrawTerrain(Fs,dc);\n'
    anchors = {
        b'U0 Core0Talons()\n': b'Bool profile_terrain=FALSE;\nU0 Core0Talons()\n',
        terrain: terrain + b'    if (!profile_terrain) {\n'
                           b'      profile_terrain=TRUE; FileWrite("ProfileTerrain","ok",2);\n'
                           b'    }\n',
        b'  I64 i;\n  InitElevations;\n': b'  I64 i;\n'
                                           b'  F64 profile_begin=tS,profile_elev,profile_normals;\n'
                                           b'  U8 *profile_stats;\n'
                                           b'  InitElevations; profile_elev=tS;\n',
        b'  CalcNormals;\n  panel_head=NULL;': b'  CalcNormals; profile_normals=tS;\n  panel_head=NULL;',
        b'  while (init_not_done_flags)\n    Sleep(1);':
            b'  while (init_not_done_flags)\n    Sleep(1);\n'
            b'  profile_stats=MStrPrint("%5.6f %5.6f %5.6f",profile_elev-profile_begin,\n'
            b'    profile_normals-profile_elev,tS-profile_normals);\n'
            b'  FileWrite("ProfileMap",profile_stats,StrLen(profile_stats));\n'
            b'  Free(profile_stats);',
    }
    # Keep binary sprites intact and avoid writing a trace on every frame.
    for anchor, replacement in anchors.items():
        if source.count(anchor) != 1:
            raise RuntimeError(f"Talons profile anchor changed: {anchor!r}")
        source = source.replace(anchor, replacement, 1)
    if source.count(entry) != 1:
        raise RuntimeError("Talons entry marker changed")
    return source.replace(entry, b'\nFileWrite("ProfileCompiled","ok",2);\n', 1)


def summarize(profile):
    nodes = {node["id"]: node for node in profile["nodes"]}
    parents = {child: node["id"] for node in nodes.values() for child in node.get("children", [])}
    self_us, inclusive_us, stacks = Counter(), Counter(), Counter()
    busy = 0

    def name(node):
        frame = nodes[node]["callFrame"]
        return frame["functionName"] or ("<anonymous wasm>" if frame["url"].startswith("wasm:") else "<anonymous>")

    for sample, delta in zip(profile["samples"], profile["timeDeltas"], strict=True):
        leaf = name(sample)
        if leaf in ("(idle)", "(root)"):
            continue
        busy += delta
        self_us[leaf] += delta
        stack = []
        while sample is not None:
            stack.append(name(sample))
            sample = parents.get(sample)
        for func in set(stack):
            inclusive_us[func] += delta
        stacks[";".join(reversed(stack))] += delta

    def top(counter):
        return [{"function": func, "ms": round(us / 1000, 1),
                 "busy_pct": round(100 * us / busy, 1)}
                for func, us in counter.most_common(12)] if busy else []

    return {"samples": len(profile["samples"]), "busy_ms": round(busy / 1000, 1),
            "self": top(self_us), "inclusive": top(inclusive_us), "stacks": top(stacks)[:6]}


def trial(browser, url, folder, args):
    context = browser.new_context(viewport={"width": 1000, "height": 780})
    context.add_init_script(f"({TRACK_WEBGL})();")
    if args.cores:
        context.add_init_script(f"Object.defineProperty(navigator, 'hardwareConcurrency', {{value: {args.cores}}});")
    page = context.new_page()
    errors = []
    page.on("pageerror", lambda e: errors.append(str(e)))
    session = context.new_cdp_session(page)
    session.send("Profiler.enable")
    session.send("Profiler.setSamplingInterval", {"interval": args.interval})
    result = {"url": url, "chromium": browser.version, "profiled": not args.timing_only,
              "cores": args.cores, "phases": {}}

    def phase(name, action):
        if not args.timing_only:
            session.send("Profiler.start")
        begin = time.perf_counter()
        action()
        item = {"wall_ms": round(1000 * (time.perf_counter() - begin), 1)}
        if not args.timing_only:
            profile = session.send("Profiler.stop")["profile"]
            (folder / f"{name}.cpuprofile").write_text(json.dumps(profile))
            item.update(summarize(profile))
        result["phases"][name] = item
        print(f"{folder.name} {name}: {item['wall_ms']} ms", flush=True)

    def marker(name):
        until(page, args.timeout, lambda: read(page, "/" + name) == "ok", name)

    def boot():
        response = page.goto(url, wait_until="domcontentloaded", timeout=args.timeout)
        if not response or not response.ok:
            raise RuntimeError("failed to load Aiwnios page")
        missing = page.evaluate("missingFeatures()")
        if missing:
            raise RuntimeError(f"browser lacks {missing}")
        queue(page, 'FileWrite("ProfileBoot","ok",2);', args.timeout)
        marker("ProfileBoot")
        until(page, args.timeout, lambda: page.evaluate("window.aiwnWebGLDraws >= 3"), "WebGL draws")

    def jit():
        queue(page, '#include "/ProfileTalons.HC";', args.timeout)
        marker("ProfileCompiled")

    def start_game():
        queue(page, 'Seed(5801); Talons; FileWrite("ProfileReturned","ok",2);', args.timeout)
        marker("ProfileTerrain")

    try:
        phase("boot", boot)
        mount(page, "/ProfileTalons.HC", talons_source())
        phase("jit", jit)
        phase("init", start_game)
        page.wait_for_timeout(750)
        draws = page.evaluate("window.aiwnWebGLDraws")
        phase("play", lambda: page.wait_for_timeout(args.play_ms))
        timings = read(page, "/ProfileMap").split()
        if len(timings) != 3:
            raise RuntimeError("missing Talons map phase timings")
        result["map_ms"] = dict(zip(("elevations", "normals", "panels"),
                                    (round(1000 * float(v), 1) for v in timings), strict=True))
        result["draw_calls"] = page.evaluate("window.aiwnWebGLDraws") - draws
        if result["draw_calls"] < 3:
            raise RuntimeError("profiled game did not keep presenting")
        page.keyboard.press("Escape", delay=40)
        marker("ProfileReturned")
        if errors:
            raise RuntimeError(errors[0])
        (folder / "summary.json").write_text(json.dumps(result, indent=2) + "\n")
        return result
    finally:
        context.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--url", action="append", required=True, help="Local run.html; repeat to compare builds")
    parser.add_argument("--executable", type=Path)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--repeat", type=int, default=3)
    parser.add_argument("--timeout", type=int, default=30000)
    parser.add_argument("--play-ms", type=int, default=4000)
    parser.add_argument("--interval", type=int, default=1000, help="CDP sampling interval in microseconds")
    parser.add_argument("--cores", type=int, default=4, help="Reported browser cores; 0 uses host default")
    parser.add_argument("--timing-only", action="store_true", help="Measure the same phases without sampling")
    args = parser.parse_args()
    if any(urlparse(url).hostname not in ("localhost", "127.0.0.1", "::1") for url in args.url):
        parser.error("only local test pages are supported")
    if min(args.repeat, args.timeout, args.play_ms, args.interval) < 1 or not 0 <= args.cores <= 128:
        parser.error("positive durations and repeats and between 0 and 128 cores required")
    args.out.mkdir(parents=True, exist_ok=True)
    with sync_playwright() as pw:
        browser = pw.chromium.launch(executable_path=args.executable, args=[
            "--use-gl=angle", "--use-angle=swiftshader", "--enable-unsafe-swiftshader",
        ])
        for i in range(args.repeat):
            # Alternate execution order for two builds to reduce warm-host bias.
            order = range(len(args.url)) if i % 2 == 0 else reversed(range(len(args.url)))
            for j in order:
                folder = args.out / f"trial-{i+1:02}-site-{j+1}"
                folder.mkdir()
                trial(browser, args.url[j], folder, args)
        browser.close()


if __name__ == "__main__":
    main()
