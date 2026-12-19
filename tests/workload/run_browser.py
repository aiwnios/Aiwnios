#!/usr/bin/env python3
"""Verify Aiwnios through a real browser served by scripts/serve-wasm.sh."""
import argparse
import base64
from contextlib import contextmanager
import gzip
import io
import json
from pathlib import Path
import os
import re
import struct
import subprocess
import sys
import time
from urllib.parse import parse_qsl, urlencode, urlparse

from PIL import Image
from playwright.sync_api import Error, sync_playwright

from run import HERE, ROOT, compare, expected, save_ppm, summarize

sys.path.insert(0, str(HERE.parent / "gui"))
from talons_stress import instrument

READ_GUEST = """path => {
    try { return Module.FS.readFile(path, {encoding: 'utf8'}); }
    catch (_) { return ''; }
}"""
DEFAULT_CASES = ("boot", "standard", "recolored", "talons", "varoom", "disk")
CASES = (*DEFAULT_CASES, "clipboard", "air-jit", "disk-io")

TRACK_WEBGL = """() => {
    window.aiwnWebGLDraws = 0;
    for (const type of [window.WebGLRenderingContext, window.WebGL2RenderingContext]) {
        if (!type) continue;
        for (const name of ['drawArrays', 'drawElements']) {
            const original = type.prototype[name];
            if (typeof original !== 'function') continue;
            type.prototype[name] = function(...args) {
                const result = original.apply(this, args);
                if (this.canvas.id === 'canvas') window.aiwnWebGLDraws++;
                return result;
            };
        }
    }
}"""


def until(page, timeout, check, label):
    end = time.monotonic() + timeout / 1000
    while time.monotonic() < end:
        value = check()
        if value:
            return value
        page.wait_for_timeout(70)
    raise RuntimeError(f"timed out waiting for {label}")


def read(page, path):
    return page.evaluate(READ_GUEST, path)


def queue(page, source, timeout):
    try:
        page.wait_for_function(
            """src => {
                if (document.querySelector('#btn-export-disk').disabled) return 0;
                if (typeof Module?.ccall !== 'function') return 0;
                try { return Module.ccall('AiwnWasmRunText', 'number', ['string'], [src]); }
                catch (_) { return 0; }
            }""",
            arg=source, timeout=timeout, polling=100,
        )
    except Error as err:
        raise RuntimeError(f"could not queue HolyC command {source[:96]!r}: {err}") from err


def mount(page, name, data):
    page.evaluate("([name, data]) => Module.FS.writeFile(name, Uint8Array.from(atob(data), c => c.charCodeAt(0)))",
                  [name, base64.b64encode(data).decode("ascii")])


def screenshot(page, filename, timeout):
    png = page.locator("#canvas").screenshot(timeout=timeout)
    if filename is not None:
        filename.write_bytes(png)
    with Image.open(io.BytesIO(png)) as image:
        if image.size != (640, 480):
            raise RuntimeError(f"unexpected canvas size: {image.size}")
        return image.convert("RGB").tobytes()


def raster(page, folder, recolor, timeout, browser_name="chromium"):
    mount(page, "/Workload.HC", (HERE / "raster.HC").read_bytes())
    queue(page, "#define WORKLOAD_WASM\n"
          + ("#define WORKLOAD_RECOLOR\n" if recolor else "")
          + '#include "/Workload.HC";', timeout)
    path = "/PaletteReady" if recolor else "/RasterReady"
    until(page, timeout, lambda: read(page, path) == "yes", path)
    want = expected(recolor)
    got = b""
    # Firefox's software WebGL compositor can round premultiplied channels by up to 2 LSB (e.g. 0xAA -> 0xA9).
    tol = 2 if browser_name == "firefox" else 0

    def matches():
        nonlocal got
        got = screenshot(page, None, timeout)
        if tol == 0:
            return got == want
        return len(got) == len(want) and all(abs(a - b) <= tol for a, b in zip(got, want))

    try:
        until(page, timeout, matches, "exact rendered RGB frame")
    except RuntimeError as err:
        if got:
            save_ppm(folder / "expected.ppm", want)
            save_ppm(folder / "actual.ppm", got)
            raise RuntimeError(str(compare(got, want))) from err
        raise
    diff = 0 if got == want else sum(1 for i in range(0, len(want), 3) if got[i:i+3] != want[i:i+3])
    return {**summarize(got), "different_pixels": diff, "max_channel_tol": tol}


def talons(page, folder, timeout):
    source = instrument((ROOT / "Demo/Games/Talons.HC").read_bytes())
    source = source.replace(b"\nTalons;\n", b"\nSeed(5801);\nTalons;\n", 1)
    restart_anchor = b"\n\t  case '\\n':\n\t    Fs->draw_it=NULL;"
    if source.count(restart_anchor) != 1:
        raise RuntimeError("Talons restart test anchor not found")
    source = source.replace(
        restart_anchor,
        b"\n\t  case '\\n':\n"
        b'\t    FileWrite("T:/TalonsRestartKey","seen",4);\n\t    Fs->draw_it=NULL;',
        1,
    )
    mount(page, "/TalonsBrowser.HC", source)
    queue(page, '#include "/TalonsBrowser.HC";', timeout)

    def state():
        fields = read(page, "/TalonsState").split()
        if len(fields) == 9:
            return [float(field) for field in fields]
        return None

    prev = until(page, timeout, state, "first Talons frame")
    page.locator("#canvas").click(position={"x": 618, "y": 455})
    samples = []
    before = screenshot(page, folder / "first.png", timeout)
    for arrow, key, count, axis, sign in [
        ("ArrowLeft", 1, 34, 5, -1), ("ArrowRight", 2, 68, 5, 1),
        ("ArrowUp", 3, 26, 6, -1), ("ArrowDown", 4, 56, 6, 1)
    ]:
        if axis == 6 and len(samples) == 2:
            page.keyboard.press("Enter", delay=40)
            until(page, timeout, lambda: read(page, "/TalonsRestartKey") == "seen",
                  "Talons to receive the Return key")

            def reset():
                cur = state()
                return cur if cur and cur[0] > prev[0] and abs(cur[5]) < 0.01 and abs(cur[6]) < 0.01 else None
            try:
                prev = until(page, timeout, reset, "Talons restart before pitch")
            except RuntimeError as err:
                raise RuntimeError(f"{err}; state={state()}; stage={read(page, '/TalonsStage')}") from err
        for _ in range(count):
            page.keyboard.press(arrow, delay=14)
            page.wait_for_timeout(12)
        def advanced():
            cur = state()
            return cur if cur and cur[0] > prev[0] and cur[key] >= prev[key] + count else None
        cur = until(page, timeout, advanced, arrow)
        if cur[key] != prev[key] + count or cur[8] <= prev[8] or sign * cur[axis] < 1.0:
            raise RuntimeError(f"unexpected Talons state after {arrow}: {cur}")
        samples.append({"key": arrow, "count": count, "state": cur})
        prev = cur
    after = screenshot(page, folder / "after.png", timeout)
    if before == after:
        raise RuntimeError("Talons displayed a stale frame")
    page.keyboard.press("Escape")
    until(page, timeout, lambda: read(page, "/TalonsReturned") == "ok", "Talons exit")
    return {"inputs": samples, "escape_returned": True}


def check(condition, message):
    if not condition:
        raise RuntimeError(message)


def parse_disk(data):
    check(len(data) >= 8 and data[:4] == b"APAK", "not an APAK disk")
    count, = struct.unpack_from("<I", data, 4)
    at = 8
    entries = {}
    for _ in range(count):
        try:
            size, = struct.unpack_from("<H", data, at)
            at += 2
            name = data[at:at+size].decode()
            at += size
            size, = struct.unpack_from("<I", data, at)
            at += 4
        except (struct.error, UnicodeError) as err:
            raise RuntimeError("bad entry in exported disk") from err
        check(at + size <= len(data) and name not in entries, "truncated or duplicate entry")
        entries[name] = memoryview(data)[at:at+size]
        at += size
    check(at == len(data), "trailing bytes in export")
    return entries


def disk(page, folder, timeout, guest=True):
    def ready(name):
        if guest:
            queue(page, f'FileWrite("{name}","ok",2);', timeout)
            until(page, timeout, lambda: read(page, "/" + name) == "ok", "fresh guest")
        else:
            until(page, timeout, lambda: page.locator("#btn-export-disk").is_enabled(), "disk controls")

    def upload(path, expected):
        with page.expect_file_chooser(timeout=timeout) as chooser:
            page.locator("#btn-import-disk").click()
        chooser.value.set_files(path)
        until(page, timeout, lambda: expected in page.locator("#out").inner_text(), expected)

    if guest:
        queue(page, 'FileWrite("IoGuest.TXT","guest-value",11);', timeout)
        until(page, timeout, lambda: read(page, "/IoGuest.TXT") == "guest-value", "guest disk write")
    else:
        ready("IoReady")
        mount(page, "/IoGuest.TXT", b"guest-value")
    page.evaluate("Module.FS.mkdir('/IoProbe')")
    mount(page, "/IoProbe/bytes.bin", bytes(range(256)))
    mount(page, "/IoProbe/empty", b"")
    with page.expect_download(timeout=timeout) as download:
        page.locator("#btn-export-disk").click()
    packaged = folder / download.value.suggested_filename
    download.value.save_as(packaged)
    check(packaged.name == "aiwnios-disk.pack.gz", "wrong download name")
    data = gzip.decompress(packaged.read_bytes())
    entries = parse_disk(data)
    check(entries.get("/IoGuest.TXT") == b"guest-value", "guest-written text lost")
    check(entries.get("/IoProbe/bytes.bin") == bytes(range(256)), "nested binary bytes lost")
    check(entries.get("/IoProbe/empty") == b"", "empty file lost")
    check(not ({"/HCRT2.BIN", "/HCRT2.DBG.Z"} & entries.keys()), "export included boot images")

    raw = folder / "uncompressed.pack"
    raw.write_bytes(data)
    for i, imported in enumerate((packaged, raw)):
        page.reload(timeout=timeout)
        ready(f"IoReady{i}")
        check(read(page, "/IoGuest.TXT") == "", "guest disk was not fresh before import")
        upload(imported, f"Imported {len(entries)} files")
        check(page.evaluate("""() => {
            const bytes = Module.FS.readFile('/IoProbe/bytes.bin');
            return bytes.length === 256 && bytes.every((b, i) => b === i) &&
                   Module.FS.stat('/IoProbe/empty').size === 0;
        }"""), "import lost binary or empty files")
        if guest:
            queue(page, 'I64 IoSize;U8 *io=FileRead("IoGuest.TXT",&IoSize);'
                  'if(io && IoSize==11 && !StrCmp(io,"guest-value")) FileWrite("IoReadBack","ok",2);', timeout)
            until(page, timeout, lambda: read(page, "/IoReadBack") == "ok", "HolyC imported file read")
        else:
            check(read(page, "/IoGuest.TXT") == "guest-value", "import lost file text")

    def entry(name, content):
        path = name.encode()
        return struct.pack("<H", len(path)) + path + struct.pack("<I", len(content)) + content

    truncated = folder / "truncated.pack"
    truncated.write_bytes(b"APAK" + struct.pack("<I", 2) +
                          entry("/IoGuest.TXT", b"wrong") + entry("/IoProbe/another", b"missing")[:-1])
    upload(truncated, "Truncated APAK disk image")
    check(read(page, "/IoGuest.TXT") == "guest-value", "rejected import modified guest disk")
    return {"exported_entries": len(entries), "imported": ["gzip", "raw"],
            "truncation_rejected": True, "holy_c_file_io": guest}


@contextmanager
def host_clipboard(helper, value):
    with subprocess.Popen([helper, "set", value], stdout=subprocess.PIPE, text=True) as peer:
        try:
            check(peer.stdout.readline().strip() == "ready", "host clipboard peer did not start")
            yield
        finally:
            peer.terminate()
            peer.wait(timeout=5)


def clipboard(page, helper, timeout):
    def arm(marker):
        # Wait for the actual guest paste key, not just for the JS cache to
        # change. Only accept text once HolyC receives that key.
        queue(page, f'FileWrite("{marker}Ready","ok",2); while(GetKey!=CH_CTRLV) Yield;'
              f'U8 *clip{marker}=AiwniosGetClipboard;'
              f'if(clip{marker}) FileWrite("{marker}",clip{marker},StrLen(clip{marker}));', timeout)
        until(page, timeout, lambda: read(page, "/" + marker + "Ready") == "ok", "clipboard guest ready")

    page.bring_to_front()
    page.mouse.click(710, 100)
    until(page, timeout, lambda: page.evaluate("document.hasFocus()"), "focused browser document")
    native = "host clipboard: ș 雪 🦆\nline two"
    arm("IoShortcut")
    with host_clipboard(helper, native):
        subprocess.run([helper, "paste"], check=True, timeout=5)
        until(page, timeout, lambda: read(page, "/IoShortcut") == native, "real Ctrl+V into HolyC")

    alternate = "toolbar clipboard: π"
    arm("IoToolbar")
    page.locator("#btn-sync-clip").click()
    with host_clipboard(helper, alternate):
        subprocess.run([helper, "paste"], check=True, timeout=5)
        until(page, timeout, lambda: page.locator("#clip-text").input_value() == alternate,
              "OS clipboard in the toolbar field")
        page.locator("#clip-fallback button").click()
        until(page, timeout, lambda: read(page, "/IoToolbar") == alternate, "toolbar paste into HolyC")

    copied = "guest to host"
    queue(page, f'AiwniosSetClipboard("{copied}"); FileWrite("IoCopyReady","ok",2);', timeout)
    until(page, timeout, lambda: read(page, "/IoCopyReady") == "ok", "HolyC clipboard write")
    page.locator("#btn-copy-clip").click()
    until(page, timeout, lambda: "Copied Aiwnios clipboard" in page.locator("#out").inner_text(),
          "toolbar clipboard write")
    actual = subprocess.run([helper, "get"], capture_output=True, check=True, timeout=5).stdout.decode()
    check(actual == copied, "wrong data received by the OS clipboard")
    return {"shortcut": True, "toolbar_paste": True, "toolbar_copy_to_os": True}



def varoom(page, folder, timeout):
    queue(page, '#include "Demo/Games/Varoom.HC";', timeout)

    def rendered():
        rgb = screenshot(page, None, timeout)
        colors = len({rgb[i:i+3] for i in range(0, len(rgb), 21)})
        return (rgb, colors) if colors >= 8 else None

    first, colors = until(page, timeout, rendered, "Varoom first frame")
    screenshot(page, folder / "varoom-before.png", timeout)

    def animated():
        rgb = screenshot(page, None, timeout)
        return rgb if rgb != first else None

    after = until(page, timeout, animated, "Varoom animated frame")
    screenshot(page, folder / "varoom.png", timeout)
    return {**summarize(after), "unique_colors": colors, "animated": True}


def ensure_browser(pw, args):
    """Download the browser build this Playwright package expects, if absent.

    The revision is whatever the installed Playwright pins in its bundled
    browsers.json (for example firefox-1589); deriving it from the package
    keeps the test and the browser in lockstep across Playwright upgrades.
    System browsers passed with --executable are the caller's responsibility.
    """
    if args.executable:
        return
    browser_type = getattr(pw, args.browser)
    expected = Path(browser_type.executable_path)
    if expected.exists():
        print(f"{args.browser} executable: {expected}", flush=True)
        return
    cmd = [sys.executable, "-m", "playwright", "install"]
    if args.with_deps:
        cmd.append("--with-deps")
    cmd.append(args.browser)
    print(f"{args.browser} not installed at {expected}; running: {' '.join(cmd)}", flush=True)
    subprocess.run(cmd, check=True)
    if not expected.exists():
        raise RuntimeError(f"playwright install {args.browser} did not create {expected}")


def run_case(browser, args, case, folder):
    context = browser.new_context(viewport={"width": 1000, "height": 780}, device_scale_factor=1)
    context.add_init_script(f"({TRACK_WEBGL})();")
    page = context.new_page()
    errors = []
    console = []
    owned = set()
    page.on("pageerror", lambda e: errors.append(str(e)))
    def on_console(message):
        match = re.search(r"^air-wasm-jit owned entry=(\d+) ", message.text, re.M)
        if match:
            owned.add(int(match[1]))
        if message.type in ("warning", "error"):
            console.append([message.type, message.text])

    page.on("console", on_console)
    try:
        response = page.goto(args.url, timeout=args.timeout)
        features = page.evaluate("() => ({missing: missingFeatures(), isolated: crossOriginIsolated, cores: navigator.hardwareConcurrency})")
        if features["missing"]:
            return {"status": "unsupported", **features}
        if not response or not response.ok:
            raise RuntimeError("Could not load the Aiwnios page")
        if case != "disk-io":
            queue(page, 'FileWrite("BrowserReady","ok",2);', args.timeout)
            until(page, args.timeout, lambda: read(page, "/BrowserReady") == "ok", "HolyC ready marker")
        if case in ("standard", "recolored"):
            result = raster(page, folder, case == "recolored", args.timeout, args.browser)
        elif case == "air-jit":
            mount(page, "/AirWasmJit.HC", (HERE / "air_wasm_jit.HC").read_bytes())
            queue(page, '#include "/AirWasmJit.HC";', args.timeout)
            until(page, args.timeout, lambda: read(page, "/AirWasmResult") == "PASS", "AIR ABI fixture")
            entries = {int(word) for word in read(page, "/AirWasmEntries").split()}
            check(len(entries) == 13 and entries <= owned, "AIR did not emit all 13 ABI fixture functions")
            result = {"verified_air_entries": len(entries)}
        elif case in ("disk", "disk-io"):
            result = disk(page, folder, args.timeout, guest=case == "disk")
        elif case == "clipboard":
            result = clipboard(page, args.clipboard_helper, args.timeout)
        elif case == "talons":
            result = talons(page, folder, args.timeout)
        elif case == "varoom":
            result = varoom(page, folder, args.timeout)
        else:
            queue(page, 'FileWrite("BrowserKeysReady","ok",2);'
                  'if(GetKey==97) FileWrite("BrowserKeys","ok",2);', args.timeout)
            until(page, args.timeout, lambda: read(page, "/BrowserKeysReady") == "ok", "keyboard probe")
            page.locator("#canvas").click(position={"x": 618, "y": 455})
            page.keyboard.press("a")
            until(page, args.timeout, lambda: read(page, "/BrowserKeys") == "ok", "browser key in HolyC")
            rgb = screenshot(page, folder / "desktop.png", args.timeout)
            if rgb == rgb[:3] * (640 * 480):
                raise RuntimeError("desktop canvas is flat")
            result = {"keyboard": True, **summarize(rgb)}
        fatal = errors + [msg for level, msg in console if level == "error" and
                          any(t in msg for t in ("RuntimeError", "AIWN main loop", "out of bounds", "AIWN FATAL", "AIWN task stack failed", "abort("))]
        if args.air_jit_strict:
            fatal.extend(msg for _, msg in console if re.search(r"^air-wasm-jit (rejected|fallback) ", msg, re.M))
            if not owned:
                fatal.append("strict AIR JIT emitted no functions")
        if fatal:
            raise RuntimeError(fatal[0][:400])
        draws = page.evaluate("window.aiwnWebGLDraws")
        if args.require_webgl and not draws:
            raise RuntimeError("no WebGL draw calls on the app canvas")
        return {"status": "pass", "webgl_draws": draws, "air_jit_entries": len(owned), **features, **result}
    except (Error, RuntimeError):
        try:
            page.locator("#canvas").screenshot(path=folder / "failure.png", timeout=2500)
        except Error:
            pass
        raise
    finally:
        (folder / "console.json").write_text(json.dumps({
            "page_errors": errors, "console": console, "air_jit_entries": len(owned),
        }, indent=2))
        try:
            page.goto("about:blank", timeout=5000)
        except Error:
            pass
        context.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--url", default="http://127.0.0.1:8114/wasm/run.html")
    parser.add_argument("--browser", choices=("chromium", "firefox", "webkit"), default="chromium")
    parser.add_argument("--executable", type=Path)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--headed", action="store_true", help="run on the current display")
    parser.add_argument("--clipboard-helper", type=Path,
                        help="browser_clipboard_x11 helper executable for the clipboard case")
    parser.add_argument("--case", action="append", choices=CASES)
    parser.add_argument("--cold-boots", type=int, default=3)
    parser.add_argument("--timeout", type=int, default=30000)
    parser.add_argument("--require-webgl", action="store_true",
                        help="fail if the app presents through the software canvas renderer")
    parser.add_argument("--air-jit-strict", action="store_true", help="require AIR for all guest JIT code")
    parser.add_argument("--firefox-enable-jspi", action="store_true",
                        help="enable experimental JSPI in the Firefox test profile")
    parser.add_argument("--with-deps", action="store_true",
                        help="pass --with-deps when auto-installing a missing browser "
                             "(needs sudo/root package installation)")
    args = parser.parse_args()
    if args.firefox_enable_jspi and args.browser != "firefox":
        parser.error("--firefox-enable-jspi requires Firefox")
    if args.air_jit_strict:
        url = urlparse(args.url)
        query = dict(parse_qsl(url.query))
        query["jit"] = "air-strict"
        args.url = url._replace(query=urlencode(query)).geturl()
    if "air-jit" in (args.case or []) and not args.air_jit_strict:
        parser.error("air-jit case requires --air-jit-strict")
    if urlparse(args.url).hostname not in ("localhost", "127.0.0.1", "::1"):
        parser.error("this test only runs against a local test server")
    if args.cold_boots < 1 or args.timeout < 1:
        parser.error("trial count and timeout must be positive")
    if "clipboard" in (args.case or []) and (
            not args.headed or not os.environ.get("DISPLAY") or not args.clipboard_helper):
        parser.error("clipboard case requires --headed, DISPLAY, and --clipboard-helper (use Xvfb)")
    args.out.mkdir(parents=True)
    with sync_playwright() as pw:
        ensure_browser(pw, args)
        try:
            launch = {"executable_path": args.executable, "headless": not args.headed}
            if args.browser == "chromium" and args.headed:
                # The host X11 DPI can make 640 CSS pixels span 641 screenshot pixels.
                launch["args"] = ["--force-device-scale-factor=1"]
            if args.firefox_enable_jspi:
                launch["firefox_user_prefs"] = {"javascript.options.wasm_js_promise_integration": True}
            browser = getattr(pw, args.browser).launch(**launch)
        except Error as err:
            print(f"{args.browser} could not start: {err}", file=sys.stderr)
            return 77
        print(f"{args.browser} {browser.version}", flush=True)
        failed = False
        with (args.out / "results.jsonl").open("w") as log:
            for index, case in enumerate(args.case or (["boot"]*args.cold_boots + list(DEFAULT_CASES[1:])), 1):
                folder = args.out / f"{index:02d}-{case}"
                folder.mkdir()
                try:
                    row = run_case(browser, args, case, folder)
                except (Error, RuntimeError, OSError, subprocess.SubprocessError) as err:
                    row = {"status": "fail", "detail": str(err)}
                row.update(case=case, browser=args.browser, version=browser.version)
                print(json.dumps(row), flush=True)
                print(json.dumps(row), file=log, flush=True)
                if row["status"] == "unsupported":
                    return 77
                failed |= row["status"] == "fail"
        return int(failed)


if __name__ == "__main__":
    raise SystemExit(main())
