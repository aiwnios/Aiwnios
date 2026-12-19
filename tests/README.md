# Test suites

## Tinkwanios compiler compatibility

The [native checks](../scripts/test-native.sh) include the
[Tinkwanios compiler fixtures](compat/tinkwanios/README.md).
Run them alone with `bazel test //tests:tinkwanios_tests`. They use
the current HCRT and a temporary drive, not a second stock checkout.
For the Wasm demos run `scripts/test-wasm.sh tinkwanios`; for the JVM
language probe run `scripts/test-jvm.sh tinkwanios`.

## Behaviour suite (A/B against stock)

```sh
tests/run.sh                 # all t/*.HC
tests/run.sh t02_f64.HC      # a single case
```

`run.sh` resolves paths relative to this directory, so it works from any cwd.
It creates `new/` and `stk/` run directories with **copies** (never symlinks)
of `t/*.HC` and the corresponding `HCRT2.BIN`/`HCRT2.DBG.Z`.  Shared helper
`harness_common.sh` removes any existing link before copying, so a stale
symlink can neither make a test read the wrong file nor write back into the
source tree.  The AOT asm checks additionally copy `Src/KernelA.HH` into
`new/Src/`: their generated sources `#include "Src/KernelA.HH"` relative to the
`T:` drive, and a missing/stale `new/Src` symlink previously caused
`File not found: T:/Src` and spurious AOT check failures.  The stock tree
defaults to `/home/user/devel/stock-aiwnios`; override it with `STOCKDIR=...`.

The 31 portable `t[0-9]*.HC` cases had byte-identical stdout on E8C2
AIR and x86-64 AIR, with successful exit and no compile errors. The former
`t02_f64.HC` mismatch was a backtrace for an undefined `Main2` at its call
site. The call now follows its definition; both targets reach
`t02: global_mul= 5.000000`. This comparison excludes architecture-specific
`reg`/assembly and separately instrumented bounds and multicore cases.

## AArch64-only checks (cross binary under qemu-user)

`check_*_aarch64.sh` are **behavioural** counterparts of the x86 byte-encoding
`check_asm*.sh` checks, which cannot run on AArch64 by construction.  They
self-skip on a native x86_64 build (`SKIP: AArch64-only check`), so the native
18-check suite is unchanged.

Prerequisites (all performed in the cross worktree, never in `/home/user/AIWN`):

```sh
cmake -S . -B build-a64 \
  -DCMAKE_TOOLCHAIN_FILE=$PWD/cmake/toolchains/aarch64-linux-gnu.cmake \
  -DCMAKE_PREFIX_PATH=/tmp/opencode/aarch64-deps/prefix \
  -DAIWN_SKIP_BOOTSTRAP=ON
cmake --build build-a64 --target aiwnios
# Two bounded cross bootstraps (qemu is much slower than native):
timeout 180 qemu-aarch64 -L /usr/aarch64-linux-gnu ./aiwnios -db   # twice
# Then copy the FRESH binaries into the run dir before ANY cross -c check:
cp HCRT2.BIN HCRT2.DBG.Z tests/new/
```

The stale-BIN trap is real: a cross `-c` run needs the cross binary, two cross
bootstraps, **and** fresh `HCRT2.BIN`/`HCRT2.DBG.Z` copies in `tests/new/`.
The AArch64 assembler loads `Src/AArch64_ops.csv` at runtime, so the scripts
also stage `Src/KernelA.HH` and `Src/AArch64_ops.csv` there.

Each script uses `timeout 4` per aiwnios run (measured ~1.5-3.8 s under qemu);
bootstrap is the only bounded exception at `timeout 180`.  No GUI is started.

| Script | Coverage |
| --- | --- |
| `check_asm_aarch64.sh` | AOT `PAUSE` inline-asm wrapper (`stp x29,x30` / `fmov x29,d0` / `yield` / `ldp` / `ret`) verified by byte pattern + objdump and by an unchanged x29 backchain across the call; clean return to `Load()` |
| `check_bitops_aarch64.sh` | `Bt/Bts/Btc/Btr/LBts/LBtc/LBtr` canonical `t110_lbt.HC` output, byte-index/mask edge cases (bits 0/7/255), and `ldaxrb`/`stlxrb` LL/SC evidence in qemu's `in_asm` trace |
| `check_aot_aarch64.sh` | AOT local + imported short refs (`CALL &Marker` equivalent via `IC_SHORT_ADDR`), global-VALUE deref, patch-table symbol records, no unresolved refs |
| `check_regvar_aarch64.sh` | explicit `reg X22`/`X23` assignment, parameter, and inline-asm writes visible through the physical GPRs; scratch temps stay off the pinned regs |
| `check_varargs_aarch64.sh` | AAPCS64 variadic calls: mixed I64/F64/string varargs and the zero-vararg case, with the format string as the first real argument in x0 |

Note: AArch64 inline-asm `BL &Symbol` symbol relocations are not yet wired
through the AArch64 branch-record path; the AOT symbol-call check therefore
exercises the equivalent HolyC short-ref (`IC_SHORT_ADDR`) mechanism, which is
what `CALL &Marker` lowers to on this target.  The x86 byte-encoding checks are
never run under qemu.

## Native Talons regression (no display server)

```sh
./scripts/test-native.sh --talons           # clean native bootstrap, CLI gates, Talons
./scripts/test-native.sh --talons-self-test # additionally exercise the failure detectors
```

For an existing build, skip rebuilding by running the same harness directly:

```sh
python3 -B tests/gui/talons_headless.py --boot "$PWD/build-native" \
  --trials 2 -- "$PWD/build-native/aiwnios"
```

This uses Python 3.8+ and SDL's software/dummy drivers. No Xvfb, xdotool,
ImageMagick, browser or PNGs are involved. It launches the normal game from
a private boot drive, posts key messages into HolyC's regular input queue,
and verifies exact key counts, steep signed attitudes, progressing live
frames, changes in the terrain raster, Enter restart and clean Escape plus
process exit. It cannot verify host key mapping or a real display driver; use
the Xvfb driver below when those are the features under test. Self-tests
deliberately drop a key, freeze the frame counter, or blank the game raster
in temporary copies and require distinct failure reports.

For qemu-user or Wine on a POSIX host, supply the matching fresh target boot
images and put the runner before the executable. Every guest receives
`-d -t .` automatically. For example:

```sh
python3 -B tests/gui/talons_headless.py --boot "$A64_BUILD" \
  --start-timeout 60 --timeout 15 -- qemu-aarch64 -L "$A64_SYSROOT" "$A64_BUILD/aiwnios"
```

For RV64, `scripts/test-riscv64.sh --backend MIR --talons` builds and verifies
the current checkout. Select `--backend CRANELIFT` to verify that backend
separately. For Wine, use the Win64 executable and a dedicated `WINEPREFIX`. The harness prints its results
directory (or set `--out`), containing JSONL results and per-trial logs. Each
checkpoint records frame counter, exact Left/Right/Up/Down counters, roll and
pitch in radians, game-over state, live-frame counter, raster fingerprint
and terrain pixel sample count.

## GUI suites (headless Xvfb)

`scripts/ci-local.sh gui` runs the native targets and the JVM desktop. For
just the JAR, use `scripts/test-jvm.sh` (builds with Bazel if needed). Set
`AIWN_JVM_JAR=/path/to/AiwniosGraphics.jar` to test an existing build.
`scripts/ci-local.sh gui-jvm` calls the same script.
The JAR driver needs JDK 24+, ImageMagick, Xvfb/xauth, a C compiler and
X11/XTest development libraries. It creates its own display and T: drive,
types into the real desktop, checks rendered frames and verifies a prompt
answer after Escape. The default cases are shell, Collision, Talons and Varoom.
To select just one case:

```sh
scripts/test-jvm.sh varoom
tests/gui/gui_harness.sh "$AIWN_JVM_JAR" '#include "T:/Demo/Games/Collision.HC";' collision
```

Use a fresh output directory for each run. Each case saves PPM frames and
a guest log, with outcomes in `results.jsonl`. A timeout is a failure.

For the legacy native drivers below, `Xvfb :99 -screen 0 1280x1024x24` must be running.  Export
`DISPLAY=:99 SDL_VIDEODRIVER=x11 SDL_AUDIODRIVER=dummy`.

- `tests/gui/gui_harness.sh <binary-dir> '<include-line>' <tag> [max-seconds]`
  boots a game and screenshots until a rendered frame appears.
- `tests/gui/talons_freeze.sh <binary-dir> <tag> <key> <repeats> [probe]`
  legacy freeze driver (no inter-key delay).
- `tests/gui/talons_keys.sh <binary-dir> '<include-line>' <tag> <key> <count> <delay-ms> [probe]`
  preferred driver: configurable, humanlike key intervals (50-100 ms), a
  two-frame freeze check, and a Ctrl+Alt+X responsiveness probe.

For cross-target regression use `talons_stress.py` instead of judging PNG
file sizes. It JIT-compiles Talons as usual on an isolated T: drive, adding
test-only samples to the staged copy. It requires Python 3.8+, Xvfb/xauth and
xdotool; ImageMagick is optional for failure screenshots. Use fresh kernel
images built by the target executable. Example:

```sh
xvfb-run -a -s '-screen 0 640x480x24 -extension GLX' \
  python3 tests/gui/talons_stress.py --assets "$PWD" --boot "$A64_BUILD" \
  --out "$PWD/build-talons/a64-roll" --case roll-right --trials 1 \
  -- qemu-aarch64 -L "$A64_SYSROOT" "$A64_BUILD/aiwnios" -d
```

The guest `-d` disables the runtime's internal ptrace debugger, which cannot run under
qemu-user. For Win64 use the MinGW executable and a fresh Win64 kernel; set
`SDL_VIDEODRIVER=windows` and point `WINEPREFIX` at a dedicated test prefix
before launching via `wine`. If Xvfb teardown produces startup flakes, use a
fresh Xvfb display for each trial, as in the example, and report these
separately from in-game results.

The JSONL samples record completed frames, four accepted key counts in
Left/Right/Up/Down order, roll and pitch in radians, whether the game is over,
and completed live-flight frames. A pass requires actual input and frame
progress plus normal Escape cleanup. Normal terrain collisions can prompt
a restart before the next phase; a responsive Game Over screen is not a hang.
Use separate output directories for each run.

Screenshots/logs are written to `gui_<tag>/` under the current directory
(gitignored).  A blank frame is ~295 bytes; a rendered one is >4 KB.  A working
run keeps changing frames and Ctrl+Alt+X opens the green-bordered debugger.

## Stock workloads and presented pixels

```sh
./scripts/test-native.sh --workloads
./scripts/test-wasm.sh workloads
./scripts/test-wasm.sh boot-stress                      # fresh Node processes; no game loaded
./scripts/test-riscv64.sh --backend MIR --workloads       # or CRANELIFT
```

The native runner needs Python 3, Xvfb, xauth and ImageMagick. It creates its own
640×480 Xvfb display and reads the RGB pixels SDL actually presented. No physical
display, human screenshot inspection, or PNG-size heuristic is involved. The
WASM variant needs Node 26+ and uses the same oracle against the Canvas shim;
it does not cover browser-specific compositing. The boot stress case starts
12 independent Node processes by default (override with `AIWN_BOOT_TRIALS`).
Each must present actual frames and report no runtime errors within the timeout.
Build the WASM runtime and its kernel image together with `scripts/build-wasm.sh`
after changing how workers start.

For a native build that already exists:

```sh
python3 -B tests/workload/run.py --boot "$PWD/build-native" \
  --out "$PWD/build-talons/workloads-manual" -- "$PWD/build-native/aiwnios"
```

Use repeated `--case` options to select cases, e.g. `--case utilities` runs
without Xvfb. For qemu-user use a fresh target boot image and put the QEMU
command first after `--`. For Wine, use `--video-driver windows` and a dedicated
`WINEPREFIX`. Progress, process exit, and guest completion markers are separate
checks; a guest that exits without completing the case cannot pass.

| Case | What it verifies |
|---|---|
| `raster` | All 307,200 RGB pixels, checked twice against an independently computed scene: the 16-color palette, upper-nibble aliases, clipping, transparent blits through a compressed GR save/load, line geometry, and presentation after changing one palette entry. |
| `editor` | Open the real DolDoc editor, insert a character and save over the guest input queue. Check exact saved bytes (including the DolDoc cursor marker), confirm the first text line repaints and the third does not, then close. |
| `collision` | Run the unmodified stock demo, check colors and motion in two actual frames, then exit via Escape. |
| `sprite` | Run the unmodified ElephantWalk demo including its appended sprite data. Verify the transformed sprite visibly moves down after a key press, then exits. |
| `utilities` | Compressed binary filesystem round trip, edit/save/reparse a styled DolDoc document with a link, and run stock `Sort` with duplicate removal and byte-exact output. |

Talons and the workloads share `tests/harness_core.py` for drive staging,
startup tasks, command resolution, SDL setup, polling, and process-group cleanup.
`Src/`, `God/`, and `Doc/` are stock boot inputs. In particular,
`UserStartUp` reads `Doc/Start.DD` and `DocTermNew` reads `Doc/EdPullDown.DD`.
Omitting `Doc/` from the temporary T: drive caused spurious missing-file
warnings even when those files were in the checkout.

The separation between application checks and a pixel oracle follows the
[Kosmos Temple desktop's porting guide](https://www.moderntelepathy.com/labs/templeos/docs/docs/apps/01-porting-method/index.html).
[TempleOS-Web](https://github.com/ParkerrDev/TempleOS-Web) separately tests
byte-preserving game asset handling and disk persistence. [ZealOS Actions](https://github.com/Zeal-Operating-System/ZealOS/actions)
shows ISO build automation; that is useful for boot artifacts but does not
replace a rendering assertion.

### Real-browser WASM smoke tests

With Python Playwright and Pillow, run the shipped page through a local
COOP/COEP server (the runner downloads the browser build pinned by the
installed Playwright package if it is missing):

```sh
./scripts/serve-wasm.sh
# In another shell:
python3 -B tests/workload/run_browser.py --out build-wasm/browser-check
```

The runner uses fresh browser contexts for cold boot, sends a real browser
key into HolyC, compares canvas screenshots to the two RGB reference scenes,
and exercises Talons with arrow-key bursts, restart, and Escape. Use
`--require-webgl` to assert that the application's canvas actually receives
WebGL draw calls rather than falling back to software canvas presentation. Use
`--browser firefox` or `--browser webkit` to test another installed Playwright
engine, or `--executable /path/to/brave` to use an installed Chromium-based
browser. An unsupported capability is reported separately from a runtime
failure; the runner exits with status 77 in that case. Missing Playwright
browsers are installed on demand (`python3 -m playwright install <engine>`);
pass `--with-deps` to also install system packages, which needs sudo/root.

The default run also downloads a real gzip disk export, validates its APAK
entries, and re-imports both gzip and raw copies into fresh guests. It checks
guest-written text, nested binary data, a zero-byte file, and rejection of a
truncated archive without overwriting existing files. Run it alone with
`--case disk`. Import overlays files on the live guest; APAK does not record
empty directories or remove files missing from the archive.

The optional clipboard case uses a separate OS clipboard peer and a real X11
paste shortcut. It checks multiline UTF-8 bytes at the guest, the toolbar
paste field, and copy back to the OS without granting clipboard-read permission
to the site. Use a disposable Xvfb display so the test cannot change your
desktop clipboard. On a Wayland desktop, pin the test processes to X11:

```sh
mkdir -p build-wasm
cc -o build-wasm/browser-clipboard-x11 tests/workload/browser_clipboard_x11.c \
  $(pkg-config --cflags --libs gtk+-3.0 xtst x11)
env -u WAYLAND_DISPLAY -u WAYLAND_SOCKET XDG_SESSION_TYPE=x11 GDK_BACKEND=x11 \
  xvfb-run -a -s '-screen 0 1280x900x24' \
  python3 -B tests/workload/run_browser.py --headed --case clipboard \
  --clipboard-helper "$PWD/build-wasm/browser-clipboard-x11" \
  --out build-wasm/browser-clipboard-check
```
