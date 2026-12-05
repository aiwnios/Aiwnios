# WASM EH / `setjmp`-`longjmp` bootstrap diagnosis

Date: 2026-12-03
Worktree: `/tmp/opencode/wasm-impl`
Status: **fixed and verified** — the browser bootstrap now prints
`Errs:0 Warns:1696`, writes/uploads `HCRT2.BIN` (16,840,975 B) and
`HCRT2.DBG.Z` (127,710 B), and the log contains **zero**
`WebAssembly.Exception` / unhandled-rejection records.

---

## 1. Root cause (two independent bugs, same rework)

### 1.1 Every generated function is its own WebAssembly module, but each module
### defined its **own** exception tag

Exception tags are compared by **identity** (the tag instance), not by name or
signature.  In this backend one HolyC function = one wasm module:

* `c/backend.c:4139-4141` — after each compile: `MIR_wasm_pending()` →
  `AiwnWasmLateLink()` → `machine_code/call_addr = entry`.
* `wasm/runtime_glue.js:235-277` (`aiwnLateLink`) — instantiates every pending
  blob as a separate `WebAssembly.Instance`, grows the shared table by one,
  and publishes the table index.
* `vendor/mir/mir-gen-wasm.c:1845-1846` — the module exports exactly **one**
  function (`exp` vec has one entry, named after the MIR item).

Before the fix the emitter always emitted a local tag section
(`wb_u32(&tag,1); …; wb_section(&out,13,&tag)`) and used `throw 0` /
`catch_ref 0`, i.e. tag #0 of *that module*.  `throw()` lives in its own module,
so its `throw $tag` carried `throw()`'s tag instance; `CmpBuf`'s
`try_table (catch_ref $tag)` in a different module compared against a *different
tag instance* and never matched.  The exnref then unwound through every
remaining module, through the `env.__aiwn_ffi` (`WebAssembly.Suspending`)
boundary, and surfaced as the page's `Uncaught (in promise) #<Exception>` /
`REJECT: [object WebAssembly.Exception]` (see `nomm-run114.txt`).

Measured proof (Chromium, `wat2wasm` modules + page in `/tmp/opencode/ehtest/`):

| test | tag | result |
|---|---|---|
| module A catches, module B (different module) throws, plain JS call between | separate per-module tags | **not caught** |
| same, shared JS `WebAssembly.Tag` imported by both | shared | **caught, result 42** |
| 2-hop chain A→JS(Suspending/promising)→M→JS(Suspending/promising)→B, M rethrows, same shape as `aiwnFfiCall` | shared | **caught, result 42** |

The middle case is exactly the bootstrap shape: a generated HolyC call crosses
`env.__aiwn_ffi` (`c/wasm_state.c`'s `AiwnWasmCall`/`FFI_CALL_TOS_*` →
`Module.aiwnFfiCall` → `WebAssembly.promising(...)`), and JSPI correctly
re-throws a `WebAssembly.Exception` with a matching tag at the call site.  With a
shared tag the exception unwinds module→JS→module→… until the frame that armed
the `setjmp` handles it.  With per-module tags it is a plain JS rejection.

### 1.2 `MIR_AIWN_SETJMP` always returned 0, and the handler resumed at `k+1`

Even after the catch handler matches, the resumed frame must observe
`setjmp()` returning **non-zero** (HolyC's lowering is
`if(!AIWNIOS_SetJmp(SysTry())) { try-body; … } else { catch-body; … }`, see
`Src/KExcept.HC:31-38` and `Src/PrsStmt.HC:965-1010`).  The old emitter:

* stored `k+1` in the pad and in `scratch[40]` (the resume pc), and
* executed `w_set(ops[0], 0)` — always 0.

So after a longjmp the frame re-entered **after** the `SETJMP` instruction with
the result still 0: the `if` took the *try* path again instead of the catch
path.  The handler had already cleared `setjmp_resume_local` ("single shot"), so
the second throw no longer matched that frame and escaped to JS again.  This is
exactly the infinite "re-compile the same statement" loop observed in the
tag-only run (`eh1.log`: thousands of
`ERROR: Expected an expression at … FULL_PACKAGE.HC,458 Except:Compiler`, with
the catch printing `Except:Compiler` each time).  The tag fix alone therefore
reached the handler but still could not deliver a working `try/catch`.

The earlier notes in `WASM_STATUS.md` ("local-index overlap", "SysTry frame
suspect") are red herrings: the i32 PC local is 16 and MIR i64 locals start at
17, so the reserved locals (`nlocals+17 …`) never overlap (verified against an
emitted module with `wasm2wat`: `(local i32 i64 … i64 exnref v128)`).

### 1.3 The compile error that was being thrown was a leftover debug print

`Src/FULL_PACKAGE.HC:457-459` (commit `b5221a7`) had

```c
#ifdef TARGET_WASM
Print("AIWN CMDMODE=%d hcrt=%X\n",IsCmdLineMode,hcrt);
#endif
```

`hcrt` does not exist in the compile-time symbol table, so pass 2 always hit
`Unknown symbol at hcrt` → `LexExcept` → `throw('Compiler')`.  That is the
exception that was escaping.  The debug print is unrelated to the EH work and
was removed.

---

## 2. Fix applied

### 2.1 Shared exception tag (root-cause fix)

`vendor/mir/mir-gen-wasm.c`:
* runtime modules now import `env.__aiwn_exn_tag` (tag import, type 3 =
  `(i64,i64)->()`), import count 7→8 (`:1764-1769`);
* the module-local tag section is emitted only for standalone probe modules
  (`runtime_stack == 0`), so tag index 0 is the shared import on the runtime
  (`:1776-1782`, section still at `:1855`).

`wasm/runtime_glue.js`:
* one `Module.aiwnExnTag = new WebAssembly.Tag({parameters:['i64','i64']})`
  (`:251-252`), passed to every aux instance (`:267`).

`aiwnios.js` is regenerated from this `--pre-js` file by the normal build.

### 2.2 Faithful `setjmp` second return

`vendor/mir/mir-gen-wasm.c`:
* new per-frame i64 local `setjmp_result_local` (`:1398`, locals count +1);
* `MIR_AIWN_SETJMP` (`:1151-1201`) now:
  * if `setjmp_result_local == 0`: arm the frame (`setjmp_resume_local = area`)
    and stamp `pad[0] = area` (cookie) and `pad[1] = k` (the SETJMP insn);
  * result = `setjmp_result_local`, then clear it;
* the catch handler (`:1621-1627`) sets `setjmp_result_local = 1` before
  `br $reenter`, so the re-executed SETJMP yields 1 and the catch branch runs.
  The pad is deliberately **not** re-armed on the second return (throw() already
  ran `SysUntry`).

### 2.3 Removed the `hcrt` debug print

`Src/FULL_PACKAGE.HC`: deleted the `#ifdef TARGET_WASM` `AIWN CMDMODE` print.

---

## 3. Run evidence

Build:
```
export PATH=$PATH:/usr/lib/emscripten
rm -f aiwnios.wasm aiwnios.js aiwnios.html
cmake --build build-wasm-nomm -j16        # EXIT=0
```
(`vendor/mir/mir-gen-wasm.c` is `#include`d from `vendor/mir/mir-gen.cc:503`, so
rebuilding `mir-gen.cc.o` is sufficient.)

Run:
```
rm -f HCRT2.BIN HCRT2.DBG.Z
DISPLAY=:99 timeout 900 wasm/browser.sh \
  http://127.0.0.1:8114/wasm/runtime-bootstrap.html /tmp/opencode/chrome-eh3 dump-dom \
  > /tmp/opencode/eh3.log 2>&1
```

`eh3.log`:
```
Errs:0 Warns:1696
Errs:0 Warns:1696
saved /HCRT2.BIN (16840975 bytes)
saved /HCRT2.DBG.Z (127710 bytes)
WebAssembly.Exception count: 0
```
and on disk in the worktree:
```
-rw-r--r-- 1 user user 16840975 HCRT2.BIN
-rw-r--r-- 1 user user   127710 HCRT2.DBG.Z
```

Intermediate runs (useful evidence):
* tag fix only (`eh1.log`): the handler **was** reached
  (`Except:Compiler` + `PutExcept` output) proving tag identity was the
  cross-module blocker, but it looped re-running the failed statement because
  SETJMP still returned 0 (bug 1.2).
* tag + second-return fix (`eh2.log`): `Errs:1 Warns:1696`, **zero**
  exceptions, handler ran once (`Except:Compiler`), and the one error was
  `Unknown symbol at hcrt` (bug 1.3).
* all three fixed (`eh3.log`): `Errs:0 Warns:1696` + image uploaded.

---

## 4. Files changed

```
vendor/mir/mir-gen-wasm.c   shared tag import; SETJMP second return; local layout
wasm/runtime_glue.js        Module.aiwnExnTag + __aiwn_exn_tag import
Src/FULL_PACKAGE.HC         remove stale "AIWN CMDMODE" debug print
CMakeLists.txt              NOT part of this fix — it was modified concurrently
                            at 02:14 (adds "-O3"); left untouched
```

## 5. Remaining (pre-existing) limitations, not needed for this bug

* `setjmp_resume_local` stores only the most recent armed pad.  Nested `try`s in
  the *same* HolyC function keep only the inner pad; a later throw to the outer
  pad would not be recognised by that frame.  `Cmp`'s try is not nested, so the
  bootstrap is unaffected.
* `w_emit_resume()` restores `setjmp_resume_local` from `WASM_STATE_RESUME`
  (which is 0 for a yield), so an armed `try` does not survive a `Yield()`.
* A normally-completed `try` (`SysUntry`) does not clear `setjmp_resume_local`;
  a recycled `CExcept` address could in principle look like a stale match.  The
  cookie+`throw()` copy protocol makes this very unlikely, but clearing the
  local on trust exit would be the clean follow-up if `SysUntry` ever gets a
  per-task hook.

A cross-module EH regression (two modules sharing an imported tag, plus a
rethrow through an intermediate module) is worth adding under `wasm/`; the
standalone `a.wat`/`b.wat`/`m.wat` harness used for this diagnosis lives in
`/tmp/opencode/ehtest/` and validates in Chromium today.
