# Java host I/O for Aiwnios's JVM backend

The JVM backend implements drives, a console, and clocks directly in Java.
It does not use native compiler callbacks.

`GuestHostIO` supplies the imports behind `VFsSetPwd`, `VFsSetDrv`,
`VFsExists`, `VFsIsDir`, `VFsFSize`, `VFsFRead`, `VFsFWrite`,
`VFsDir`, `VFsDirMk`, `VFsDel`, `VFsFOpen`, `VFsFClose`,
`VFsFSeek`, `VFsFBlkRead`, `VFsFBlkWrite`, `VFsFTrunc`,
`FUnixTime`, `PutS`, `DbgPutS`, `PutS2`, `__GetTicksHP`,
`__GetTicks` and `UnixNow`. Mount a read-only source tree and a
separate writable host directory; the latter persists across host
instances. No computer paths are mounted implicitly. Guest drive and
working directory belong to a `Task`, not a JVM carrier thread.
Establish its DataHeap scope before entering its I/O scope. A host
instance owns its file descriptors and closes them on shutdown.

Whole-file writes keep existing trailing bytes until explicitly
truncated, just like `c/fs.c`. Reads allocate in the active guest heap
and append NUL after the contents. Relative paths cannot climb past the
drive root and symlinks are not resolved. A mounted directory is expected
to have a trusted owner and not be replaced concurrently by outside host
code; this is not an untrusted-program sandbox. The console writes the
original bytes. Monotonic time is relative to host creation in microseconds
or milliseconds, and wall time is Unix seconds.

## Pass a live local to projected FileRead

The desktop uses the stock [`FileRead`](../Src/DskFile.HC#L1) body. It
calls the Java drive adapter for host I/O, then writes the byte count
through the output pointer. A live command can pass `&n`, where `n` is
a local in an AIR frame rather than a DataHeap allocation:

```c
I64 n;
U8 *p = FileRead("T:/VfsProbe.TXT", &n);
```

[BoundedLinks](../runtime/jvm/boot/prompt/BoundedLinks.java) handles that
synchronous read or write if the addressed bytes fit a live frame on
the current thread and the active prompt owns the same heap. Otherwise
it uses the existing checked heap path. Transactional projections
remain heap-only. The address is valid only until the live caller returns. The [GUI shell test](BUILD_AND_TEST.md#verify-each-layer)
creates the fixture and checks the length along with file lookup and
directory-tree cleanup.

## Test host imports in isolation

Run a real HolyC fixture through the JVM emitter. The offline exporter uses
the existing native bootstrap; the produced class is exercised with an
empty PATH and no native access:

```sh
python3 tests/backend/jvm/host_io.py /path/to/aiwnios /path/to/boot \
    --jdk "$JAVA_HOME"
```

This tests real guest import calls, bounded buffers, the separate task
working directories, negative and EOF cases, symlink rejection, and
persistence across two host instances. This fixture exercises the host
imports in isolation. Use the GUI shell case above to verify the
projected HCRT and a live caller together.
