# Screen saver

Aiwnios runs the screen saver in HolyC on native, Wasm, and the JVM. It
is off at startup. Set an idle timeout with `SetScreenSaverTimeout(60)`,
or turn it off with `SetScreenSaverTimeout(0)`. Keyboard and mouse events
reset the idle timer. The window manager presents a separate device
context while the saver is active. On wake it retires the saver worker,
restores the original palette, and resumes the desktop at its prior zoom.

`gr.fp_draw_ss` optionally selects a HolyC draw callback of type
`U0(CDC *,I64)`. It receives an unclipped full-screen context and a
frame number starting at zero. A draw callback that spawns a worker
records its task in `gr.scrn_saver_task` so it can be reaped on wake.
The saver uses the same guest scheduler and renderer as the desktop.
There is no Java screen saver implementation: the JVM image projects
`Src/GrScreenSaver.HC` and uses its existing scheduler call for `Kill`.

The timeout and six-frame activation delay are adapted from
[Tinkwanios `Adam/Gr/GrScrn.HC`](https://github.com/Tinkeros/Tinkwanios/blob/bbdf1b8c97066ffe209e8e0a47f75a27dbf5f9a1/Adam/Gr/GrScrn.HC);
see the [license](../../../../../LICENSE.Tinkwanios). We keep Aiwnios's
16-color palette and window-manager cadence, leave VGA flushing to the
host renderer, and don't bundle Tinkwanios's demo assets. This does
not add its 256-color palette or make all its demo savers compatible.

## Verify

From the repository root, against a fresh build:

```sh
python3 tests/compat/tinkwanios/desktop/screensaver/run.py \
  --binary /path/to/aiwnios --boot /path/to/boot
node wasm/node_harness.js --site /path/to/wasm_site \
  --mount tests/compat/tinkwanios/desktop/screensaver/ScreenSaver.HC:/ScreenSaver.HC \
  --cmd '#include "/ScreenSaver.HC";' --expect-file '/ScreenSaverResult:PASS' \
  --wait 14 --timeout 28
xvfb-run -a -s '-screen 0 640x480x24' \
  python3 tests/compat/tinkwanios/desktop/screensaver/run_jvm.py --jar /path/to/AiwniosGraphics.jar
```

The native and Wasm fixture checks the presented guest frame, deferred
start, keyboard/mouse wake events, worker retirement, palette and zoom
restoration, repeat activation, and disabling. The JVM test observes
the actual desktop via X11. For the unmodified upstream
`OSTestSuite.HC`, both native backends compile past
`SetScreenSaverTimeout` (line 391). Compilation still stops at the
upstream `ms_hard.timestamp = GetTSC` (line 396). Aiwnios tracks input
time in guest jiffies; a hardware cycle counter would be the wrong unit
here. Full upstream desktop completion and the older headless JVM
`adam_task` problem are separate from this regression.
