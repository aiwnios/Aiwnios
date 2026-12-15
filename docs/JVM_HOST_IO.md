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

Run a real HolyC fixture through the JVM emitter. The offline exporter uses
the existing native bootstrap; the produced class is exercised with an
empty PATH and no native access:

```sh
python3 tests/backend/jvm/host_io.py /path/to/aiwnios /path/to/boot \
    --jdk "$JAVA_HOME"
```

This tests real guest import calls, bounded buffers, the separate task
working directories, negative and EOF cases, symlink rejection, and
persistence across two host instances. The prototype currently admits
heap allocations, registered module strings and bounded live
emitted stack frames on the guest’s current thread. The full HCRT startup has not yet been wired to this host.
