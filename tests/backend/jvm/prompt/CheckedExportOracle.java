package aiwnios.runtime;

import java.lang.invoke.MethodHandle;
import java.util.HashMap;
import java.util.Set;

import static aiwnios.runtime.LiveDataMemory.Checked;

/** Exercise automatic closures independently of existing desktop adapters. */
public final class CheckedExportOracle {
    private interface Run {
        void invoke() throws Throwable;
    }

    private static void reject(Run run) throws Throwable {
        try {
            run.invoke();
        } catch (IndexOutOfBoundsException | IllegalStateException expected) {
            return;
        }
        throw new AssertionError("Out-of-scope HCRT access succeeded");
    }

    private static void fault(Run run) throws Throwable {
        try {
            run.invoke();
        } catch (PromptHost.SourceFailure expected) {
            if (expected.getMessage().startsWith("Guest graph:"))
                return;
            throw expected;
        }
        throw new AssertionError("Invalid graph did not produce a guest fault");
    }

    private static void graph(HashMap<String, MethodHandle> methods) throws Throwable {
        var count = methods.get("FileCnt");
        var insert = methods.get("FifoI64Ins");
        var cursor = methods.get("LinkedLstCnt");
        var shape = KernelTypes.checkedLayout("CDirEntry");
        long next = KernelTypes.memberOffset("CDirEntry", "next");
        long scalar = KernelTypes.memberOffset("CDirEntry", "user_data");
        try (var heap = DataHeap.shared(4L << 20); var task = heap.enter(heap.registerHeap())) {
            long a = DataHeap.calloc(shape.width, 0), b = DataHeap.calloc(shape.width, 0);
            long extra = DataHeap.calloc(shape.width, 0),
                 foreign = DataHeap.calloc(shape.width, heap.registerHeap());
            LiveDataMemory.store(a + next, b, 8);
            LiveDataMemory.store(a + scalar, extra, 8);
            if ((long) count.invokeExact(a) != 2 || (long) count.invokeExact(0L) != 0)
                throw new AssertionError("Native directory links not followed");
            try (var call = new Checked.Scope(
                         new long[] {shape.width}, new Object[] {a}, new Checked.Shape[] {shape})) {
                reject(() -> Checked.load64(b));
                Checked.loadF64(a + next);
                reject(() -> Checked.load64(b)); // not an integer pointer load
                Checked.load64(a + scalar);
                reject(() -> Checked.load64(extra)); // live scalar, no provenance
                Checked.load64(a + next);
                Checked.load64(b);
                Checked.store64(a + next, extra);
                Checked.load64(a + next);
                reject(() -> Checked.load64(extra)); // written pointer slot
                DataHeap.free(b);
                long replacement = DataHeap.calloc(shape.width, 0);
                reject(() -> Checked.load64(b));
                DataHeap.free(replacement);
            }
            LiveDataMemory.store(a + next, foreign, 8);
            if ((long) count.invokeExact(a) != 2)
                throw new AssertionError("Typed link failed across guest accounting heaps");
            LiveDataMemory.store(a + next, extra + 1, 8);
            fault(() -> count.invokeWithArguments(a)); // truncated target
            LiveDataMemory.store(a + next, extra, 8);
            DataHeap.free(extra);
            fault(() -> count.invokeWithArguments(a)); // stale link
            fault(() -> insert.invokeWithArguments(0L, 51L));
            long f = DataHeap.calloc(KernelTypes.recordBytes("CFifoI64"), 0);
            LiveDataMemory.store(f + KernelTypes.memberOffset("CFifoI64", "buf"), foreign, 8);
            LiveDataMemory.store(f + KernelTypes.memberOffset("CFifoI64", "mask"), 3, 8);
            insert.invokeWithArguments(f, 51L);
            if (LiveDataMemory.load(foreign, 8) != 51
                    || LiveDataMemory.load(f + KernelTypes.memberOffset("CFifoI64", "in_ptr"), 8) != 1)
                throw new AssertionError("Lost cross-heap queue write");
            LiveDataMemory.store(a + next, a, 8);
            fault(() -> cursor.invokeWithArguments(a)); // cyclic list
            LiveDataMemory.store(a + next, 0, 8);
            if ((long) cursor.invokeExact(a) != 1 || (long) count.invokeExact(a) != 1)
                throw new AssertionError("Graph failure leaked a call scope");
            DataHeap.free(f);
            DataHeap.free(a);
            DataHeap.free(foreign);
        }
        System.out.println(
                "Graph: typed links, write barrier, scalar, cross-heap, truncated, null, retired and cyclic links passed.");
    }

    private static void recordSlots(HashMap<String, MethodHandle> methods) throws Throwable {
        var shape = KernelTypes.checkedLayout("CTask");
        long table = KernelTypes.memberOffset("CTask", "except_callers");
        long code = KernelTypes.memberOffset("CTask", "task_end_cb");
        try (var heap = DataHeap.shared(4L << 20); var task = heap.enter(heap.registerHeap())) {
            long t = DataHeap.calloc(shape.width, 0), first = DataHeap.calloc(8, 0),
                 last = DataHeap.calloc(8, 0);
            long other = DataHeap.calloc(8, 0), foreign = DataHeap.calloc(8, heap.registerHeap());
            LiveDataMemory.store(t + table, first, 8);
            LiveDataMemory.store(t + table + 7 * 8, last, 8);
            LiveDataMemory.store(t + table + 8 * 8, other, 8); // adjacent scalar, not element eight
            LiveDataMemory.store(t + table + 8, foreign, 8);
            LiveDataMemory.store(t + code, other, 8); // even a live address in a code slot grants nothing
            try (var call = new Checked.Scope(new long[] {shape.width, 8}, new Object[] {t, t + code},
                         new Checked.Shape[] {shape, null})) {
                reject(() -> Checked.load64(t + code));
                reject(() -> Checked.loadF64(t + code));
                reject(() -> Checked.store8(t + code + 7, 51));
                reject(() -> Checked.loadI16(t + code - 1));
                reject(() -> Checked.borrowResult(t + code - 1, t, 2));
                reject(() -> Checked.load64(other));
                Checked.load64(t + table + 8 * 8);
                reject(() -> Checked.load64(other));
                Checked.load64(t + table + 8);
                Checked.load64(foreign);
                Checked.load64(t + table);
                Checked.load64(first);
                reject(() -> Checked.load64(last));
                Checked.load64(t + table + 7 * 8);
                Checked.load64(last);
                reject(() -> Checked.load64(last + 1));
                Checked.store64(t + table + 2 * 8, other);
                Checked.load64(t + table + 2 * 8);
                reject(() -> Checked.load64(other));
                DataHeap.free(last);
                long replacement = DataHeap.calloc(8, 0);
                reject(() -> Checked.load64(last));
                DataHeap.free(replacement);
            }
            reject(() -> Checked.load64(first));
            long alias = DataHeap.calloc(shape.width, 0);
            long parent = KernelTypes.memberOffset("CTask", "parent_task");
            LiveDataMemory.store(t + parent, alias, 8);
            try (var call = new Checked.Scope(new long[] {8, shape.width}, new Object[] {alias, t},
                         new Checked.Shape[] {null, shape})) {
                Checked.load64(t + parent);
                reject(() -> Checked.load64(alias + code));
                reject(() -> Checked.borrowResult(alias + code, alias, 8));
            }
            DataHeap.free(alias);
            if (LiveDataMemory.load(t + code, 8) != other)
                throw new AssertionError("Corrupt code slot");
            fault(() -> methods.get("TaskRegAddr").invokeWithArguments(t + 1, 10L, 8L));
            DataHeap.free(foreign);
            DataHeap.free(other);
            DataHeap.free(first);
            DataHeap.free(t);
        }
        System.out.println(
                "Record slots: opaque code, aliases, fixed array bounds, heap, stale and written links passed.");
    }

    private static void inlineRecords(HashMap<String, MethodHandle> methods) throws Throwable {
        var count = methods.get("MeshSelCnt");
        var root = KernelTypes.checkedLayout("CMeshFrame");
        var vertex = KernelTypes.checkedLayout("CMeshEdVertex");
        long head = KernelTypes.memberOffset("CMeshFrame", "vertex_head");
        long triangles = KernelTypes.memberOffset("CMeshFrame", "tri_head");
        long next = KernelTypes.memberOffset("CMeshEdVertex", "next");
        try (var heap = DataHeap.shared(4L << 20); var task = heap.enter(heap.registerHeap())) {
            long e = DataHeap.calloc(root.width, 0),
                 foreign = DataHeap.calloc(vertex.width, heap.registerHeap());
            long v = DataHeap.calloc(vertex.width, 0);
            LiveDataMemory.store(e + triangles, e + triangles, 8);
            LiveDataMemory.store(e + head + next, v + 1, 8);
            fault(() -> count.invokeWithArguments(e));
            LiveDataMemory.store(e + head + next, foreign, 8);
            LiveDataMemory.store(foreign + next, e + head, 8);
            LiveDataMemory.store(foreign + KernelTypes.memberOffset("CMeshEdVertex", "flags"), 1, 4);
            if ((long) count.invokeExact(e) != 1)
                throw new AssertionError("Cross-heap inline traversal failed");
            LiveDataMemory.store(e + head + next, v, 8);
            LiveDataMemory.store(v + next, e + head, 8);
            LiveDataMemory.store(v + KernelTypes.memberOffset("CMeshEdVertex", "flags"), 1, 4);
            if ((long) count.invokeExact(e) != 1)
                throw new AssertionError("Inline traversal failed");
            try (var call = new Checked.Scope(
                         new long[] {root.width}, new Object[] {e}, new Checked.Shape[] {root})) {
                reject(() -> Checked.load64(v));
                Checked.load64(e + head + next);
                Checked.load64(v);
                DataHeap.free(v);
                reject(() -> Checked.load64(v));
            }
            fault(() -> count.invokeWithArguments(e));
            LiveDataMemory.store(e + head + next, e + head, 8);
            if ((long) count.invokeExact(e) != 0)
                throw new AssertionError("Inline recovery failed");
            DataHeap.free(foreign);
            DataHeap.free(e);
        }
        System.out.println(
                "Cmp inline queue: cross-heap nodes accepted; truncated and stale nodes rejected.");
    }

    private static void memory(HashMap<String, MethodHandle> methods) throws Throwable {
        try (var heap = DataHeap.shared(4L << 20); var task = heap.enter(heap.registerHeap())) {
            long src = DataHeap.calloc(32, 0), dst = DataHeap.calloc(32, 0), other = DataHeap.calloc(32, 0);
            long matrix = DataHeap.calloc(128, 0), copy = DataHeap.calloc(128, 0);
            LiveDataMemory.MemSet(matrix, 255, 128);
            if ((long) methods.get("Mat4x4IdentEqu").invokeExact(matrix) != matrix
                    || (long) methods.get("Mat4x4Equ").invokeExact(copy, matrix) != copy
                    || LiveDataMemory.MemCmp(matrix, copy, 128) != 0)
                throw new AssertionError("Generated matrix operations did not call the checked imports");
            for (int i = 0; i < 16; i++)
                if (LiveDataMemory.load(copy + 8 * i, 8) != (i % 5 == 0 ? 1L << 32 : 0))
                    throw new AssertionError("Incorrect matrix element " + i);

            try (var call = new Checked.Scope(new long[] {1, 1}, new Object[] {src, dst})) {
                if (Checked.Memory.MemSet(dst, 0x1ff, 32) != dst || Checked.loadI8(dst + 31) != -1
                        || Checked.Memory.MemSetU16(dst + 1, 0x123456, 2) != dst + 1
                        || Checked.loadU16(dst + 3) != 0x3456
                        || Checked.Memory.MemSetU32(dst + 5, 0x1fedcba98L, 2) != dst + 5
                        || Checked.loadU32(dst + 9) != 0xfedcba98L || Checked.loadI32(dst + 9) != 0xfedcba98
                        || Checked.Memory.MemSetU64(dst + 13, Long.MIN_VALUE, 1) != dst + 13
                        || Checked.load64(dst + 13) != Long.MIN_VALUE
                        || Checked.Memory.MemSetI64(dst + 21, -73, 1) != dst + 21
                        || Checked.load64(dst + 21) != -73 || Checked.Memory.MemSetU16(dst, 0, -1) != dst
                        || Checked.loadU8(dst) != 255)
                    throw new AssertionError("Width, alignment or signed count mismatch");
                reject(() -> Checked.Memory.MemSetU64(dst, 0, Long.MAX_VALUE));
                reject(() -> Checked.Memory.MemSet(dst, 0, -1));
                reject(() -> Checked.Memory.MemCpy(dst, src + 31, 2));
                reject(() -> Checked.Memory.MemCpy(dst + 31, src, 2));
                reject(() -> Checked.Memory.MemCpy(dst, other, 1));
                reject(() -> Checked.Memory.StrLen(other));
                reject(() -> Checked.Memory.MemSet(other, 1, 1));
                if (Checked.loadU8(dst) != 255 || Checked.loadU8(dst + 31) != 255)
                    throw new AssertionError("Rejected copy modified the destination");
                Checked.Memory.MemSet(src, 65, 32);
                if (Checked.Memory.StrNCmp(src, src, 32) != 0)
                    throw new AssertionError("Bounded comparison read beyond count");
                reject(() -> Checked.Memory.StrNCmp(src, src, 33));
                reject(() -> Checked.Memory.StrLen(src));
                reject(() -> Checked.Memory.StrCpy(dst, src));
                Checked.store32(src, 0x00636261);
                if (Checked.Memory.StrCpy(src + 1, src) != src + 1 || Checked.loadU32(src) != 0x63626161
                        || Checked.loadU8(src + 4) != 0 || Checked.Memory.MemCpy(src, src + 1, 4) != src
                        || Checked.loadU32(src) != 0x00636261)
                    throw new AssertionError("memmove overlap or trailing NUL mismatch");
                DataHeap.free(src);
                long replacement = DataHeap.calloc(32, 0);
                reject(() -> Checked.Memory.StrLen(src));
                reject(() -> Checked.Memory.MemCpy(dst, src, 1));
                DataHeap.free(replacement);
            }

            LiveDataMemory.MemSet(dst, 65, 8);
            LiveDataMemory.MemSet(dst + 8, 0, 8);
            var mixed = new Checked.Shape(32);
            mixed.code.add(8L);
            try (var call = new Checked.Scope(
                         new long[] {32}, new Object[] {dst}, new Checked.Shape[] {mixed})) {
                if (Checked.Memory.StrNCmp(dst, dst, 8) != 0)
                    throw new AssertionError("Wrong bounded string prefix");
                reject(() -> Checked.Memory.StrLen(dst));
                reject(() -> Checked.Memory.StrNCmp(dst, dst, 9));
                reject(() -> Checked.Memory.MemSet(dst, 0, 9));
                Checked.store8(dst + 7, 0);
                if (Checked.Memory.StrLen(dst) != 7)
                    throw new AssertionError("Terminated string prefix rejected");
            }

            var shape = new Checked.Shape(24);
            shape.fields.put(8L, new Checked.Shape(1));
            LiveDataMemory.store(copy + 8, other, 8);
            try (var call = new Checked.Scope(new long[] {24, 24}, new Object[] {matrix, copy},
                         new Checked.Shape[] {shape, null})) {
                Checked.Memory.MemCpy(matrix, copy, 24);
                if (Checked.load64(matrix + 8) != other)
                    throw new AssertionError("Bulk copy lost a word");
                reject(() -> Checked.loadU8(other)); // cannot forge a link in the middle of a copy
            }
            // A contiguous write is one interval, not 131072 pointer changes.
            long bulk = DataHeap.calloc(1 << 20, 0);
            try (var call = new Checked.Scope(
                         new long[] {1}, new Object[] {bulk}, new Checked.Shape[] {new Checked.Shape(1)})) {
                Checked.Memory.MemSet(bulk, 37, 1 << 20);
                if (Checked.loadU8(bulk + (1 << 20) - 1) != 37)
                    throw new AssertionError("Short large fill");
            }
            DataHeap.free(bulk);
            DataHeap.free(dst);
            DataHeap.free(other);
            DataHeap.free(copy);
            DataHeap.free(matrix);
        }
        System.out.println(
                "Checked imports: generated matrix callers, widths, overlaps, limits, stale views and pointer slots passed.");
    }

    private static void segmented(HashMap<String, MethodHandle> methods) throws Throwable {
        var shape = KernelTypes.checkedLayout("CArcCtrl");
        long table = KernelTypes.memberOffset("CArcCtrl", "compress");
        long hash = KernelTypes.memberOffset("CArcCtrl", "hash");
        long last = hash + 4095 * 8;
        if (shape.width != 98456 || shape.segments.size() != 21 || !shape.fields.isEmpty())
            throw new AssertionError("Large array was flattened or padded");
        try (var heap = DataHeap.shared(4L << 20); var task = heap.enter(heap.registerHeap())) {
            long a = DataHeap.calloc(shape.width + 8, 0), v = DataHeap.calloc(16, 0),
                 w = DataHeap.calloc(16, 0);
            long shortByOne = DataHeap.calloc(shape.width - 1, 0);
            fault(() -> methods.get("ArcEntryGet").invokeWithArguments(shortByOne));
            reject(() -> new Checked.Scope(new long[] {shape.width}, new Object[] {a}));
            LiveDataMemory.store(a + last, v, 8);
            LiveDataMemory.store(a + table + 4095 * 16, w, 8);
            // Put an untyped alias first, and a second one across the seam.
            try (var call = new Checked.Scope(new long[] {8, 8, shape.width},
                         new Object[] {a, a + hash - 4, a}, new Checked.Shape[] {null, null, shape})) {
                Checked.load64(a + 65535); // straddles 64 KiB, within the same 16-byte element
                reject(() -> Checked.load64(a + 65537)); // crosses into the next element
                reject(() -> Checked.load64(a + hash - 4));
                reject(() -> Checked.store32(a + last + 5, 7));
                reject(() -> Checked.loadU8(a + shape.width));
                reject(() -> Checked.Memory.MemSet(a + last, 0, 9));
                reject(() -> Checked.Memory.MemCpy(a + last, a + hash - 4, 8));
                reject(() -> Checked.Memory.MemCpy(a + hash - 4, a + last, 8));
                reject(() -> Checked.borrowResult(a + last + 1, a, 8));
                reject(() -> Checked.load64(v));
                Checked.load64(a + last);
                Checked.load64(v);
                reject(() -> Checked.load64(w));
                Checked.load64(a + table + 4095 * 16);
                Checked.load64(w);
                DataHeap.free(w);
                reject(() -> Checked.load64(w));
            }
            if (LiveDataMemory.load(a + last, 8) != v)
                throw new AssertionError("Crossing store committed");
            DataHeap.free(v);
            DataHeap.free(shortByOne);
            DataHeap.free(a);
        }
        System.out.println(
                "Segmented arguments: aliases, 64 KiB seam, last element, partial and stale access passed.");
    }

    private static void globals() throws Throwable {
        try (var heap = DataHeap.shared(4L << 20); var task = heap.enter(heap.registerHeap())) {
            long p = DataHeap.calloc(16, 0);
            var cells = java.util.Map.of("counter", new Checked.Global(p, 8));
            reject(() -> Checked.global("counter"));
            try (var call = new Checked.Scope(new long[0], new Object[0], null, cells)) {
                if (Checked.global("counter") != p)
                    throw new AssertionError("Global address changed");
                Checked.store64(p, 17);
                if (LiveDataMemory.load(p, 8) != 17)
                    throw new AssertionError("AOT write missing");
                LiveDataMemory.store(p, 29, 8);
                if (Checked.load64(p) != 29)
                    throw new AssertionError("JIT write missing");
                reject(() -> Checked.global("other"));
                reject(() -> Checked.load64(p + 1)); // allocation is bigger than the declared symbol
                try (var nested = new Checked.Scope(new long[0], new Object[0])) {
                    reject(() -> Checked.global("counter"));
                    reject(() -> Checked.load64(p));
                }
                try (var other = new DataHeap(4L << 20); var foreign = other.enter(other.registerHeap())) {
                    reject(() -> new Checked.Scope(new long[0], new Object[0], null, cells));
                    reject(() -> Checked.load64(p));
                }
                if (Checked.load64(p) != 29)
                    throw new AssertionError("Outer relocation scope lost");
                DataHeap.free(p);
                reject(() -> Checked.load64(p));
            }
            long slot = 0x04000000L;
            Checked.Global ref;
            try (var publication = heap.publishGlobal("boot", slot, 8, (address, mode) -> 53)) {
                reject(() -> heap.publishGlobal("boot", slot + 8, 8, (address, mode) -> 61));
                reject(() -> heap.bootSymbol("boot", 4));
                if (heap.bootSymbol("boot", 8) != slot || heap.bootSymbol("boot", 8) != slot)
                    throw new AssertionError("Boot alias missing");
                ref = new Checked.Global(slot, 8);
                try (var call = new Checked.Scope(
                             new long[0], new Object[0], null, java.util.Map.of("boot", ref))) {
                    if (Checked.load64(slot) != 53)
                        throw new AssertionError("Boot projection not read");
                    reject(() -> Checked.store64(slot, 1));
                    reject(() -> Checked.Memory.MemSet(slot, 1, 8));
                    reject(() -> Checked.Memory.StrLen(slot));
                }
            }
            if (heap.bootSymbol("boot", 8) != 0)
                throw new AssertionError("Stale boot symbol");
            try (var replacement = heap.publishGlobal("boot", slot, 8, (address, mode) -> 67);
                    var call = new Checked.Scope(
                            new long[0], new Object[0], null, java.util.Map.of("boot", ref))) {
                if (heap.bootSymbol("boot", 8) != slot)
                    throw new AssertionError("Boot rebind failed");
                reject(() -> Checked.load64(slot)); // same address, different lifetime
            }
        }
    }

    public static void main(String[] args) throws Throwable {
        globals();
        var loader = CheckedExportOracle.class.getClassLoader();
        var methods = new HashMap<String, MethodHandle>();
        for (var target : KernelExports.automatic(loader, Set.of()))
            methods.put(target.signature().name(), target.handle());
        for (var target : KernelExports.automatic(loader, Set.of("D3DistSqr")))
            if (target.signature().name().equals("D3DistSqr"))
                throw new AssertionError("A checked platform binding was replaced");
        // The portable tS wrapper must call this task's monotonic clock, not
        // a native time pointer or a hard-coded stub returning a constant.
        try (var heap = new DataHeap(4L << 20); var task = heap.enter(heap.registerHeap());
                var env = new GuestEnvironment(heap, System.in, System.out, 16)) {
            env.io().mount('T', java.nio.file.Path.of(".").toRealPath(), false);
            try (var platform = env.enter(env.io().newTask(heap, 'T'))) {
                double before = GuestHostIO.ticksMicros() / 1_000_000.;
                double t = (double) methods.get("tS").invokeExact();
                double after = GuestHostIO.ticksMicros() / 1_000_000.;
                if (!(before <= t && t <= after))
                    throw new AssertionError("Wrong imported guest clock");
            }
        }
        graph(methods);
        recordSlots(methods);
        inlineRecords(methods);
        memory(methods);
        segmented(methods);
        var distance = methods.get("D3DistSqr");
        var swap = methods.get("SwapI64");
        var count = methods.get("StrOcc");
        try (var heap = DataHeap.shared(64L * 1024); var task = heap.enter(heap.registerHeap())) {
            long a = DataHeap.calloc(24, 0), b = DataHeap.calloc(24, 0);
            LiveDataMemory.storeF64(a, 3.);
            LiveDataMemory.storeF64(a + 8, 4.);
            if ((double) distance.invokeExact(a, b) != 25.)
                throw new AssertionError("Wrong result from a checked frame");
            reject(() -> distance.invokeWithArguments(a, b + 1));
            reject(() -> distance.invokeWithArguments(a, Long.MAX_VALUE));
            // An unconditionally dereferenced null fails *inside* the generated
            // method. Repetition exceeds this heap's budget if a frame leaks.
            for (int i = 0; i < 1024; i++)
                reject(() -> distance.invokeWithArguments(0L, b));
            if ((double) distance.invokeExact(a, b) != 25. || (long) count.invokeExact(0L, 5L) != 0L)
                throw new AssertionError("Failed to restore the previous invocation");
            LiveDataMemory.store(a, 51, 8);
            reject(() -> swap.invokeWithArguments(a, b + 17));
            if (LiveDataMemory.load(a, 8) != 51 || (long) swap.invokeExact(a, a) != 0
                    || LiveDataMemory.load(a, 8) != 51 || (long) swap.invokeExact(a, b) != 0
                    || LiveDataMemory.load(b, 8) != 51)
                throw new AssertionError("Bad aliasing, preflight or U0 convention");
            reject(() -> Checked.load64(b));
            try (var outer = new Checked.Scope(new long[] {1}, new Object[] {b + 1})) {
                reject(() -> Checked.loadU8(b));
                reject(() -> Checked.loadU8(a)); // live, but not a declared operand
                reject(() -> Checked.store64(b + 17, 42));
                try (var inner = new Checked.Scope(new long[] {1}, new Object[] {a})) {
                    reject(() -> Checked.load64(b + 1));
                    Checked.store16(a + 1, -1);
                    if (Checked.loadI16(a + 1) != -1 || Checked.loadU16(a + 1) != 65535)
                        throw new AssertionError("Unaligned signed/unsigned halfword mismatch");
                }
                Checked.loadU8(b + 1);
                DataHeap.free(b);
                long replacement = DataHeap.calloc(24, 0);
                reject(() -> Checked.loadU8(b + 1));
                DataHeap.free(replacement);
            }
            reject(() -> Checked.load64(a));
            DataHeap.free(a);
        }
        System.out.println(
                "Checked HCRT: aliases, isolated operands, retired views, 1024 exceptional frames and recovery passed.");
    }
}
