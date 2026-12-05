# WASM multi-memory in aiwnios

## Current use

The auxiliary modules import two memories:

| memory | type | purpose |
|---|---|---|
| 0 (`env.memory`) | i64, program memory | static data, stack, HolyC heap; shared once `-pthread` is on |
| 1 (`env.__aiwn_scratch`) | i32, 1 page, min=max | park/resume state, late-link index at offset 0, debugger snapshot words |

The scratch memory is deliberately *outside* the program heap: generated code
never has a legitimate pointer into it, so a stray NULL store or a heap
corruption cannot clobber scheduler state.  Encodings used (verified with
wabt): `i64.store 3 1 0` -> `37 43 01 00` (align | 0x40, memidx, offset) for
memory 1; memidx 0 keeps the MVP `29 03 00`.

The AOT bundle currently places its data segment in a fixed **BSS arena in
memory 0** (`aiwn_wasm_data_arena`, 64 MiB reservation) so that the absolute
addresses baked into module code are identical in the build process and the
loading process.  That reservation shifts `__heap_base`, reduces the initial
contiguous heap, and is exactly the kind of layout coupling multi-memory can
remove.

## Proposed split (not implemented yet)

| memory | type | purpose |
|---|---|---|
| 0 | i64 | program: static data, stack, HolyC heap (grows at the end) |
| 1 | i32 | scheduler scratch (existing) |
| 2 | i64 | image data: AOT bundle data segment, placed at offset 0 |

Why memory 2 helps: the bundle's data is compile-time-addressed and never
aliases program pointers, so it can live in its own memory.  Module loads of
`DK_BYTES`/`DK_JMPTAB`/string data then carry `memidx=2` and use offsets below
`data_len`; the 64 MiB BSS reservation disappears and the program heap keeps
its full initial range (less fragmentation and fewer `memory.grow` calls).

What it requires:

1. `MIR_wasm_bundle_finish` emits the data segment into memory 2
   (`data_count` still 1; segment flags select memidx 2) and imports
   `env.__aiwn_data` as a third memory (min = ceil(data_len/64K), no max).
2. The emitter must tag the loads/stores that consume BLOB_REF addresses with
   memidx 2.  Today `MIR_AIWN_BLOB_REF` becomes an `i64.const` and the later
   `i64.load` is generic (memidx 0); the lowering that creates those loads
   (`IC_STR`, `IC_DEREF` of a blob address, jump tables, statics) must carry a
   "data-memory" flag down to the memarg.  This is the invasive part.
3. C-side pointers (`MAlloc`, task stacks, SDL buffers) stay in memory 0 and
   are never passed to a memidx-2 load.
4. The host creates `new WebAssembly.Memory({initial: pages, index: 'i64'})`
   for `env.__aiwn_data` (not shared unless module data is shared across
   workers; if workers share the bundle, make it shared and sized max).

Until 2 is done, the fixed BSS arena in memory 0 is the correct trade-off: it
is simple, verified, and keeps address identity.  Removing it is a
performance/layout optimisation, not a correctness requirement.
