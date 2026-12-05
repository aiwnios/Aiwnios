# WASM threads for aiwnios

Status: probe verified; runtime integration pending (the current runtime drives
HolyC tasks cooperatively on one wasm stack through JSPI).

## Verified probe

`wasm/evidence/threads-probe.txt` (Chromium 158 + Node 26, emcc 7.0.1-git):

```
emcc t.c -o t.html --target=wasm64 -pthread -sPTHREAD_POOL_SIZE=3 \
     -sALLOW_MEMORY_GROWTH=1 -sMAXIMUM_MEMORY=8589934592 -O1
memory[0] pages: initial=256 max=131072 shared i64
worker 1 counter=1 / worker 2 counter=3 / worker 3 counter=6 / total=6
```

So all three ingredients work together today: memory64, shared memory, a fixed
pthread pool, and C11 atomics.  The page was served with COOP/COEP
(`wasm/serve.py ... isolated` already sets these headers), because
`SharedArrayBuffer` requires `crossOriginIsolated`.

## Required build settings

- Compile/link with `-pthread` (clang) and `-sPTHREAD_POOL_SIZE=<n>` for the
  browser.  `-sPTHREAD_POOL_SIZE` must be >= the maximum number of concurrent
  cores because pool creation is synchronous at startup.
- Keep `--target=wasm64` and `-sMAXIMUM_MEMORY=8589934592`; threads forces the
  memory to be shared (`shared i64`).
- `-sALLOW_MEMORY_GROWTH=1` is allowed with threads, but growth must be
  serialized by the runtime (Emscripten does this); prefer a large initial
  memory and the `MEMORY_GROWTH_LINEAR_STEP` to avoid frequent growth.
- `Atomics.wait` is illegal on the browser main thread; workers use it, the
  main thread must use `Atomics.waitAsync` (or never block).
- No polyfill: if `!crossOriginIsolated || typeof SharedArrayBuffer !==
  'function'` the page must hard-fail with a clear message (older browsers are
  not supported).

## Runtime mapping

- HolyC `Spawn`/`SpawnCore`/`mp_cnt`: one Web Worker per worker core.  Each
  worker owns a JSPI-capable wasm activation (`wasmExports.EMMainLoop` is
  already exported with `-sJSPI_EXPORTS`).  The main thread never runs HolyC
  blocking code; it only services the DOM/SDL pump.
- The task scheduler keeps using `AIWNIOS_SetJmp`/`AIWNIOS_LongJmp` for
  context switches *within* a wasm stack, and uses shared-memory queues +
  `Atomics.notify` for cross-worker wakeups.  Ctrl+Alt+C/X (kill/cancel) is an
  atomic flag checked by the scheduler at the same points as `Yield()`.
- `__aiwn_scratch` (the aux 32-bit memory used for park/resume state, the
  late-link index and debugger snapshots) must be created with `shared: true`
  so all workers see the same state.  The program memory (`env.memory`) is
  already shared once `-pthread` is enabled.
- Code: the single AOT bundle module stays one instance; Web Workers share the
  wasm module (and its table) after the *main* thread instantiates it, or each
  worker instantiates the same bytes (same table/memory imports).  Instances
  are cheap once the module is compiled; prefer `postMessage` of the compiled
  `WebAssembly.Module` to workers per the structured-clone rules.
- Function pointers are table indices into the shared table; the bundle's
  active element segment installs them before workers start.

## Constraints discovered

- Emscripten's worker bootstrap needs the `.worker.js`/`.wasm` files served
  with the same MIME types; `wasm/serve.py` handles this.
- `-sPTHREAD_POOL_SIZE` workers exist even when HolyC runs single-core in
  bootstrap mode; keep the pool small when `-b` (it is not used there), or
  create workers lazily with `PThread.create` (requires `-sPTHREAD_POOL_SIZE=0`
  and `-sPROXY_TO_PTHREAD`/manual creation).  Bootstrap must remain
  single-core.
