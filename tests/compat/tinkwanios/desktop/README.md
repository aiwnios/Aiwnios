# Tinkwanios desktop compatibility

This opt-in layer keeps Tinkwanios-specific HolyC out of the Aiwnios boot
and compiler. [INVENTORY.md](INVENTORY.md) records the symbol lookups and
literal file references for the exact upstream `Misc/OSTestSuite.HC` at
`bbdf1b8c97066ffe209e8e0a47f75a27dbf5f9a1`. Upstream-derived code
identifies its source and uses the [upstream license](../LICENSE).

## What works

`Load.HC` loads the helpers in Adam so child tasks inherit them. It
provides task lookup, plain/compressed file lookup, bounded random
integers, CPU reporting, document comment/uncomment, 16/24/32-bit waveform
generation, and array allocation/resize helpers. Array resizing preserves
the old allocation on a failed resize and copies only the old readable
extent on a grow. A zero-element array resize is rejected without
changing the caller's pointer.

`Smoke.HC` exercises real task discovery and retirement, the self-filter,
both directions of the `.Z` fallback, random bounds, DolDoc round-trip,
non-silent 440 Hz PCM, and array growth, shrink and overflow. Run it
against an existing native build:

```sh
python3 tests/compat/tinkwanios/desktop/run.py \
  --binary /path/to/aiwnios --boot /path/to/native-build
```

For the exact desktop driver, pass an existing clean checkout of the
pinned Tinkwanios revision with `--upstream /path/to/Tinkwanios`. The
runner copies assets and boot files onto a fresh test drive, loads the
compatibility layer, then includes the **unmodified** upstream suite. See below for the
real desktop command and verification limits.

```sh
python3 tests/compat/tinkwanios/desktop/catalog.py \
  --binary /path/to/aiwnios --boot /path/to/native-build \
  --upstream /path/to/Tinkwanios
```

## Run the unmodified desktop tour

With `--upstream`, the runner builds the pinned AppMenu in a fresh
drive, then starts the real desktop and synchronously loads this HolyC
overlay before launching the suite task. Using `--video x11` under a
private Xvfb also preserves a screenshot on timeout. For example:

```sh
xvfb-run -a -s '-screen 0 640x480x24 -noreset -extension GLX' \
  python3 tests/compat/tinkwanios/desktop/run.py \
  --binary /path/to/aiwnios --boot /path/to/native-build \
  --upstream /path/to/Tinkwanios --video x11
```

The runner reports the last observed suite progress and saves its DolDoc
output and exception on failure. Reaching a numbered stage does not
prove its demo passed: the suite can skip optional modules, and a child
task's error need not abort the suite. A completion file must come from
the unchanged upstream suite returning. `--compile-probe` reproduces
the earlier command-line path, with no window manager; it is not a way
to run the interactive tour.

### Validated separately

- `GetTSC` reads the existing host microsecond clock; the input API
  continues to use jiffies and clamps out-of-range event times as
  upstream does. `sys_heap_init_flag` is false because this hosted
  runtime lacks TempleOS's optional debug pattern fill.
- The pinned `MD5.HC` runs unchanged and returns the published digests
  for `abc` and the empty input. The pinned waveform probe returns 504
  nonzero bytes out of 512; the independent smoke also checks sign and
  period.
- The PNG port encodes Aiwnios's actual 16-color palette and strips the
  same high bits as the desktop renderer. The host checks CRC, deflate
  payload, known pixels, custom palette, and the three colors of a
  glyph drawn by the upstream bordered-font helper, on AIR and Cranelift.
- [Screen saver](screensaver/README.md) has its own real tests and is
  independent of the desktop tour's other apps.

### Remaining compatibility

The exact tour compiles and runs, but has not passed end to end.
Several of its desktop apps still expect Tinkwanios's extended palette
and paint/stamp assets. Optional WAV, MP3, TTS and PCM mixing are
separate from the tested sine and MD5/PNG paths; a skip is not a pass.
The disk and firmware reports require actual block devices or supported
host facilities. The upstream hosted port itself cannot report physical
ATA, PCI, E820 or page tables. Heap reporting must use Aiwnios's arena
locks and metadata; the reserved caller fields are not populated by the
native allocator.
JVM and Wasm screen saver tests are not runs of the full tour.

The static inventory deliberately includes conditional dependencies
and references in executable strings. Computed names and compressed
source need runtime tracing. Neither those untested paths nor names
visible in the native hash are claimed as working.
