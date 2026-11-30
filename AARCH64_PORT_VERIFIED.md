# AArch64 port — verified final status (2026-11-29)

This document supersedes the older blocker sections in `AARCH64_PORT_STATUS.md`,
`AARCH64_PORT_FINAL_STATUS.md`, `AARCH64_TLS_STATUS.md` and `AARCH64_NULL_FIX_STATUS.md`.
The port was merged into main at commit `2122aa6`; the final refactor commit is
`ad34e48`.

## What landed

* Cross-build plumbing (`cmake/toolchains/aarch64-linux-gnu.cmake`), ARMv8-A
  baseline, `-ffixed-x28`, AAPCS64 FFI thunk, arch capability macros in
  `c/aiwn_arch.h`, MIR/Cranelift AArch64 lowering and vendored MIR custom
  instructions.
* Direct TLS redesign stayed reverted per user decision; the working
  `__fsgs`/GS slot model is retained. A robust redesign is deferred.
* Faithful codegen fixes (no shortcuts, no loader pre-pass):
  * x86-only call-target/frame-shift/`-ffixed-x28` assumptions (`4a9b388`);
  * `Sqr` intrinsic body conflict and `DisasOpc` arity (`f53de36`);
  * relocatable AArch64 `ADR+ADD` blob refs and a correct FFI thunk (`0114c10`);
  * frame-slot reservation order in the self-hosted compiler (`caca3fb`);
  * AArch64 AOT inline-asm wrapper and proper `IC_{L,}BT*` LL/SC lowering,
    using `asm/miscAARCH64.s` as the semantic reference, in MIR **and**
    Cranelift (`bf858c5`).
* AArch64 behavioural asm/bitops/AOT/regvar/varargs checks under qemu
  (`d104fef`, merged).
* Final refactor: all `getenv()` reads collected into one `AiwnEnv` snapshot;
  backend AArch64 switches replaced by named capabilities in `c/aiwn_arch.h`.

## Verification (main tree, after merge and refactor)

| Gate | Result |
|---|---|
| Native MIR, two bootstraps | `Errs:0 Warns:1713 Code:4D56E8 Size:5927E4` (`/tmp/ref-boot1.log`, `boot2`) |
| Native MIR `tests/run.sh` | `=== pass=30 fail=1` (known `t02_f64` `Caller()` backchain) |
| Native checks | 23/23 (18 x86 + 5 AArch64 checks SKIP correctly) |
| Native verifier | `AIWN_VERIFY_CODE=1` clean |
| Cross MIR, two bootstraps | `Errs:0 Warns:1706 Code:3C0FC8 Size:48848C` (`/tmp/ref-a64boot1.log`, `boot2`) |
| Cross MIR `-c` suite under qemu | `=== pass=30 fail=1` (same known backchain diff) |
| Cross verifier | clean |
| Cross AArch64 checks | asm 7/7, bitops 7/7, AOT 6/6, regvar 4/4, varargs 2/2 |
| Native GUI (Xvfb :99) | rendered frame (14,878 B screenshot), see agent evidence |

## AArch64 GUI under Xvfb :99 with X11 SDL2 (2026-11-29)

The aarch64 GUI now renders the BlazeItFgt logo headlessly under qemu-user.
This required an X11-capable aarch64 SDL2 sysroot (the old cross build had a
dummy-driver-only static SDL2) and two faithful backend fixes (see below).

### Sysroot recipe (exact, reproducible)

All of this lives outside the repo, in `/tmp/opencode/a64-x11-sysroot`:

```sh
ROOT=/tmp/opencode/a64-x11-sysroot
mkdir -p $ROOT/index $ROOT/debs $ROOT/root
curl -fsSL -o $ROOT/index/Packages.xz \
  https://deb.debian.org/debian/dists/trixie/main/binary-arm64/Packages.xz
# resolve.py parses the xz index, walks Depends recursively (skipping libc6,
# libstdc++6, libgcc-s1), picks the newest version and curls the .deb files:
python3 $ROOT/resolve.py --download
# 179 packages, 69.2 MiB compressed: libsdl2-2.0-0 2.32.4+dfsg-1, libsdl2-dev,
# X11/XCB, libdrm/libgbm, ALSA/pulse, glib, wayland, xkbcommon, mesa, ...
for deb in $ROOT/debs/*.deb; do
  m=$(ar t "$deb" | grep '^data.tar' | head -1)
  ar p "$deb" "$m" | tar -xJ -C $ROOT/root   # tar -xz/-zstd as needed
done
# glibc 2.43 / libstdc++ from the Arch aarch64 root (Debian trixie is 2.41 and
# the cross gcc 16.2.0 binary requires GLIBC_2.43). qemu -L uses this as root.
LIB=$ROOT/root/usr/lib/aarch64-linux-gnu
for f in ld-linux-aarch64.so.1 libc.so.6 libm.so.6 libgcc_s.so.1 \
         libstdc++.so.6.0.36; do cp /usr/aarch64-linux-gnu/lib/$f $LIB/; done
ln -sf libstdc++.so.6.0.36 $LIB/libstdc++.so.6
ln -sf ../usr/lib/aarch64-linux-gnu/ld-linux-aarch64.so.1 \
  $ROOT/root/lib/ld-linux-aarch64.so.1
# Debian's SDL_config.h includes <SDL2/_real_SDL_config.h> via the multiarch
# include dir, which the CMake target does not add; copy it next to SDL.h.
cp $ROOT/root/usr/include/aarch64-linux-gnu/SDL2/_real_SDL_config.h \
  $ROOT/root/usr/include/SDL2/
# libpulse.so.0 needs libpulsecommon-17.0.so from the pulseaudio/ subdir.
ln -sfn pulseaudio/libpulsecommon-17.0.so $LIB/libpulsecommon-17.0.so
```

Effect check: `aarch64-linux-gnu-readelf -d .../libSDL2-2.0.so.0 | grep NEEDED`
lists libX11, libXext, libXcursor, libXi, libXfixes, libXrandr, libXss, libdrm,
libgbm, libwayland-*, libxkbcommon and libdecor-0 (no dummy-only build).

### Cross build (separate build dir, original build-a64 untouched)

```sh
cd /home/user/AIWN
cmake -S . -B build-a64-x11 \
  -DCMAKE_TOOLCHAIN_FILE=$PWD/cmake/toolchains/aarch64-linux-gnu.cmake \
  -DCMAKE_PREFIX_PATH=/tmp/opencode/a64-x11-sysroot/root/usr \
  -DSDL2_DIR=/tmp/opencode/a64-x11-sysroot/root/usr/lib/aarch64-linux-gnu/cmake/SDL2 \
  '-DCMAKE_EXE_LINKER_FLAGS=-Wl,-rpath-link,/tmp/opencode/a64-x11-sysroot/root/usr/lib/aarch64-linux-gnu' \
  -DAIWN_SKIP_BOOTSTRAP=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build-a64-x11 --target aiwnios -j$(nproc)
```

`SDL2_DIR` must be given explicitly: `find_package(SDL2)` otherwise picks the
host `/usr/lib64/cmake/SDL2`. `-rpath-link` is needed for SDL2's transitive
DT_NEEDED libs at link time. After the link the binary has
`NEEDED libSDL2-2.0.so.0` and a RUNPATH into the sysroot; at runtime qemu uses
`LD_LIBRARY_PATH=/usr/lib/aarch64-linux-gnu:/lib/aarch64-linux-gnu` (guest
paths under `-L <sysroot>`). Back up `./aiwnios` first: a failed link removes
the root-level output and a restored backup with a fresh mtime makes make skip
the relink — `rm -f ./aiwnios` before every rebuild.

### Runtime / GUI commands and results

```sh
export SYS=/tmp/opencode/a64-x11-sysroot/root
export LD_LIBRARY_PATH=/usr/lib/aarch64-linux-gnu:/lib/aarch64-linux-gnu
# two bounded cross bootstraps (-d avoids the qemu ptrace hang in SpawnCore):
timeout 180 qemu-aarch64 -L $SYS ./aiwnios -d -b   # Errs:0 Warns:1706 twice
cp HCRT2.BIN HCRT2.DBG.Z tests/new/
# GUI (Xvfb :99 already up; never DISPLAY=:0):
DISPLAY=:99 SDL_VIDEODRIVER=x11 SDL_AUDIODRIVER=dummy \
  timeout 120 qemu-aarch64 -L $SYS ./aiwnios -d
# xdotool search --name AIWNIOS -> window id; type the include and Return:
xdotool type --window $W '#include "Community/blazeitfgt/zRun.HC";'
xdotool key --window $W Return
DISPLAY=:99 import -window root out.png
```

`import -window $W` hangs under this Xvfb; capture the root window instead.
Result: **12,442-byte rendered frame** with the correct BlazeItFgt/SCUM logo
(`/tmp/opencode/a64-x11-gui-final/shot_06.png`), `run.log` empty — **zero WM
restarts**. A blank frame is ~295 B; a broken frame is ~6 KB (stuck at the
command prompt). Native x86 reference frame: ~21.6 KB
(`/tmp/opencode/gui_native-fix2/shot_01.png`).

### Code fix required for the GUI (working tree, not committed here)

The first X11 run crashed in `MatrixLookAt+0x164`: gdb showed
`str x1,[x0]` with `x0 = 0x4020000000000000`, the F64 bit pattern of `8.0`.
IR dump confirmed `+ (RT_F64) F64:8.000000 ADDR_OF(FRAME(...)(RT_PTR))`.
Two faithful fixes in `c/backend.c` (both arches):
1. `f64_byte_offset()` + an `IC_ADD`/`IC_SUB` case: an address plus an
   integral `IC_F64` byte offset is integer pointer arithmetic, not an FP add.
2. `IC_ADDR_OF` pushes `RT_PTR`, not the element type: otherwise call
   marshalling applies the F64→I64 numeric conversion to an address and passes
   NULL (second crash, `MatrixInvert+0x4c`, x0 = F64-converted pointer).
Before the fix, native CLI `fmat[1]=2.0` and `CamUpdate()` reproduce both
faults; after it, both print `survived` / `camok`.

### Regression results after the fix

| Gate | Result |
|---|---|
| Native MIR, two bootstraps | `Errs:0 Warns:1713` both |
| Native `tests/run.sh` | `pass=30 fail=1` (known `t02_f64` backchain) |
| Native `tests/check_*.sh` | 16 PASS, 7 SKIP (5 AArch64 + mingw + MIR-only), 0 FAIL |
| Native verifier | `AIWN_VERIFY_CODE=1 -b` clean |
| Cross MIR, two bootstraps with X11 SDL2 | `Errs:0 Warns:1706` both |
| Cross `-c` suite under qemu | `pass=30 fail=1` (same known backchain) |
| Cross AArch64 checks | 5/5 scripts, 26 PASS lines (A64 harness temporarily given `A64_QEMU_SYSROOT`; restored afterwards) |
| AArch64 GUI (Xvfb :99) | 12,442 B BlazeItFgt frame, zero WM restarts |

The aarch64 Talons harness (`tests/gui/talons_freeze.sh`, run under Xvfb :99
with a qemu wrapper) does **not** reach a rendered game frame: its log shows
`MIR backend: fs/gs offset must be a constant` and PC-0 fault stacks. The
bounded pre-fix binary comparison also showed no Talons frame, so this is a
separate pre-existing Talons compile issue, not a consequence of the X11 or
pointer-arithmetic work.

## Known limits, not claimed green

* AArch64 **Cranelift** cross bootstrap still hits the older `strlen(NULL)`
  blocker. Native Cranelift is green (2 bootstraps, 30/1, verifier). MIR is
  the default backend and is fully green cross.
* ~~AArch64 GUI rendering is unavailable~~ — **resolved**: the Debian arm64
  SDL2 sysroot above supplies the X11 driver and the GUI renders under Xvfb
  :99. Remaining GUI caveat: the Talons demo still fails to compile with
  `MIR backend: fs/gs offset must be a constant` (see above); BlazeItFgt is
  the verified GUI target.
* Direct TLS redesign is not landed (user-authorized revert).

## Harness notes

* The stale-BIN trap is real: after native verification, `HCRT2.BIN` is x86.
  Every cross `-c` run must rebuild the cross binary, run two cross bootstraps,
  and copy `HCRT2.BIN`/`HCRT2.DBG.Z` into `tests/new/`.
* Non-GUI runs use `-d` and `timeout <= 10s` (without `-d`, qemu's unsupported
  ptrace in `SpawnCore` makes command-line runs hang); tests use `timeout 4`.
  GUI only under Xvfb `:99`, never DISPLAY=:0.

## Follow-up integrations (2026-11-29)

* CIR context isolation + FS/GS offset lowering (`29f586d`) merged. Native:
  two bootstraps `Errs:0 Warns:1713`, suite `30/1`, 23/23 checks. Talons CLI
  no longer prints `MIR backend: fs/gs offset must be a constant` (0 matches).
* OpenBSD/NetBSD amd64 port (`e28e407`) merged: `AIWN_OS` switch, W^X-safe
  write paths via `MemGetWritePtr`/`MemGetExecPtr`/`WriteProtectMemCpy`,
  Cranelift rejected at configure time for both BSD targets. Post-merge
  native gates green (2 bootstraps, 30/1, 23/23 checks), `bsd_emu.sh`
  `pass=56 fail=0`, and `-DAIWN_BACKEND=CRANELIFT` fails with the intended
  CMake error for both OS values.
* RISC-V port is being prepared in `/tmp/opencode/riscvport` and will be
  merged after its verification.

### Legacy ADRP path removed (`b6764b3`)

Dead type-29 ADRP compatibility code (`IET_LEGACY_AARCH64_ADRP_REL`,
`PatchLegacyAdrp`, HolyC loader cases) was deleted; current AArch64 codegen
uses PC-relative `ADR+ADD` and emits no type-29 records. Post-merge native
gates: two bootstraps `Errs:0 Warns:1713`, suite `30/1`, 23/23 checks,
verifier clean. Agent also verified cross AArch64 bootstraps, `30/1` suite
and all five AArch64 check scripts with zero type-29 records in HCRT2.BIN.

### BSD + harness integration (`f73e539`, `16dd019`)

Real full-system KVM validation of OpenBSD 7.7 and NetBSD 10.2 landed: both
guests bootstrap cleanly (`Errs:0 Warns:1638`), produce HCRT2.BIN/DBG.Z, pass
verifier, and match the host across 31 behaviour tests. The fix was a central
`aiwn_publish_code_ptr()` RW→exec conversion for BSD W^X (identity elsewhere).
Post-merge Linux gates: two bootstraps `Errs:0 Warns:1713`, suite `30/1`,
23/23 checks, verifier clean. AArch64 checks gained `A64_QEMU_SYSROOT` /
`A64_QEMU_LIB_PATH` overrides so all five pass against the X11 sysroot; cross
AArch64 bootstraps and `30/1` suite were also re-verified.
