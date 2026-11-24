# Test suites

## Behaviour suite (A/B against stock)

```sh
tests/run.sh                 # all t/*.HC
tests/run.sh t02_f64.HC      # a single case
```

`run.sh` resolves paths relative to this directory, so it works from any cwd.
It creates `new/` and `stk/` run directories with symlinks to `t/*.HC` and the
corresponding `HCRT2.BIN`/`HCRT2.DBG.Z`.  The stock tree defaults to
`/home/user/devel/stock-aiwnios`; override it with `STOCKDIR=...`.

Baseline: **pass=30 fail=1** (the known `t02_f64.HC` `Caller()` backchain-depth
difference from the slim FFI shim). **[STALE]** Older logs quote pass=28
fail=1; the suite has since gained two passing F64 cases.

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
