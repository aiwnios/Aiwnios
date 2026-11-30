# Test suites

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

Baseline: **pass=30 fail=1** (the known `t02_f64.HC` `Caller()` backchain-depth
difference from the slim FFI shim). **[STALE]** Older logs quote pass=28
fail=1; the suite has since gained two passing F64 cases.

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

## GUI suites (headless Xvfb)

`Xvfb :99 -screen 0 1280x1024x24` must be running.  Export
`DISPLAY=:99 SDL_VIDEODRIVER=x11 SDL_AUDIODRIVER=dummy`.

- `tests/gui/gui_harness.sh <binary-dir> '<include-line>' <tag> [max-seconds]`
  boots a game and screenshots until a rendered frame appears.
- `tests/gui/talons_freeze.sh <binary-dir> <tag> <key> <repeats> [probe]`
  legacy freeze driver (no inter-key delay).
- `tests/gui/talons_keys.sh <binary-dir> '<include-line>' <tag> <key> <count> <delay-ms> [probe]`
  preferred driver: configurable, humanlike key intervals (50-100 ms), a
  two-frame freeze check, and a Ctrl+Alt+X responsiveness probe.

Screenshots/logs are written to `gui_<tag>/` under the current directory
(gitignored).  A blank frame is ~295 bytes; a rendered one is >4 KB.  A working
run keeps changing frames and Ctrl+Alt+X opens the green-bordered debugger.
