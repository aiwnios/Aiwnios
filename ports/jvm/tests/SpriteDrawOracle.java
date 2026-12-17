package aiwnios.runtime;

import air.runtime.NativeCalls;
import air.runtime.NativeMemory;
import java.lang.foreign.MemorySegment;
import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.util.concurrent.atomic.AtomicReference;
import static java.lang.foreign.ValueLayout.*;

/** A one-vertex mesh with repeated indices exercises callback pointer identity. */
public final class SpriteDrawOracle {
    private static long layout(int i) {
        return HcrtRaster.layout(i);
    }

    private static void require(boolean ok) {
        if (!ok)
            throw new AssertionError();
    }

    private static final class Expected extends RuntimeException {}

    private static long heapId, mesh, point, packed;
    private static MethodHandle draw;
    private static MemorySegment stale;
    private static boolean nested;

    private static long translate(long dc, long x, long y, long z) {
        var cell = DataHeap.currentOwner().allocation(x);
        cell.set(JAVA_LONG, 0, cell.get(JAVA_LONG, 0) + 5);
        return 0;
    }

    private static long lighting(long dc, long a, long b, long c, long color) throws Throwable {
        require(a == b && b == c && a != point);
        var heap = DataHeap.currentOwner();
        var borrow = heap.allocation(a);
        require(borrow.get(JAVA_INT, 0) == 17);
        if (nested)
            throw new Expected();
        nested = true;
        try {
            draw.invokeExact(dc, 2L, 0L, 0L, mesh, 0L);
            throw new AssertionError();
        } catch (Expected expected) {
        } finally {
            nested = false;
        }
        require(borrow.scope().isAlive());
        var error = new AtomicReference<Throwable>();
        Thread.ofVirtual()
                .start(() -> {
                    try (var scope = heap.enter(heapId)) {
                        require(heap.allocation(a).get(JAVA_INT, 0) == 17);
                        if (packed != 0)
                            require(heap.allocationTail(packed) == null && !heap.containsRange(packed, 1));
                    } catch (Throwable ex) {
                        error.set(ex);
                    }
                })
                .join();
        if (error.get() != null)
            throw error.get();
        stale = borrow;
        throw new Expected();
    }

    private static void depthProbe(long dc, long tr) throws Throwable {
        // After the ordinary +5 transform, the left vertex is still off screen.
        // GR_Z_ALL is also used as an origin, not just as an exact sentinel.
        var fill = HcrtRaster.checked("GrFillPoly3",
                MethodHandles.lookup().findStatic(Class.forName("HcrtRasterMesh"), "GrFillPoly3",
                        MethodType.methodType(long.class, long.class, long.class, long.class)));
        int origin = Integer.MAX_VALUE / 2;
        long width = layout(20), buffer = DataHeap.calloc(3 * width, 0);
        long db = DataHeap.calloc(64 * 4, 0);
        var context = DataHeap.currentOwner().allocation(dc);
        context.set(JAVA_LONG_UNALIGNED, layout(6), db);
        try {
            var depth = DataHeap.currentOwner().allocation(db);
            for (int i = 0; i < 64; i++)
                depth.set(JAVA_INT_UNALIGNED, 4 * i, Integer.MAX_VALUE);
            var v = DataHeap.currentOwner().allocation(buffer);
            for (int i = 0; i < 3; i++) {
                v.set(JAVA_INT_UNALIGNED, i * width, i == 0 ? -8 : 1);
                v.set(JAVA_INT_UNALIGNED, i * width + 4, i == 2 ? 6 : 2);
                v.set(JAVA_INT_UNALIGNED, i * width + 8, origin + 32 * (i - 1));
            }
            long pixels = (long) fill.invokeExact(dc, 3L, buffer);
            require(pixels > 0 && pixels <= 64 && v.get(JAVA_INT_UNALIGNED, 8) == origin - 32);
            for (int column = 0; column < 3; column++) {
                int old = v.get(JAVA_INT_UNALIGNED, 4 * column);
                v.set(JAVA_INT_UNALIGNED, 4 * column, column == 2 ? Integer.MAX_VALUE : origin);
                try {
                    pixels = (long) fill.invokeExact(dc, 3L, buffer);
                    throw new AssertionError();
                } catch (IllegalArgumentException expected) {
                }
                v.set(JAVA_INT_UNALIGNED, 4 * column, old);
            }
            v.set(JAVA_LONG_UNALIGNED, 0, 2L);
            v.set(JAVA_LONG_UNALIGNED, 8, 3L);
            v.set(JAVA_LONG_UNALIGNED, 16, origin + 123L);
            HcrtRaster.borrowTransform(tr, dc, buffer, buffer + 8, buffer + 16);
            require(v.get(JAVA_LONG_UNALIGNED, 0) == 7 && v.get(JAVA_LONG_UNALIGNED, 16) == origin + 123L);
        } finally {
            context.set(JAVA_LONG_UNALIGNED, layout(6), 0L);
            DataHeap.free(db);
            DataHeap.free(buffer);
        }
    }

    private static void reject(Runnable draw, Class<? extends RuntimeException> kind) {
        try {
            draw.run();
        } catch (RuntimeException error) {
            if (kind.isInstance(error))
                return;
            throw error;
        }
        throw new AssertionError("Expected " + kind.getSimpleName());
    }

    private static void matrixBindings() throws Throwable {
        // Only immutable class metadata is cached. Every invocation must
        // still validate its operands in the caller's current heap.
        var set = HcrtMatrix.checked("DCMat4x4Set",
                MethodHandles.empty(MethodType.methodType(void.class, long.class, long.class)));
        try (var heap = DataHeap.shared(1 << 20); var task = heap.enter(heap.registerHeap())) {
            long dc = DataHeap.calloc(layout(0), 0);
            long src = DataHeap.calloc(128, 0), dst = DataHeap.calloc(128, 0);
            for (int i = 0; i < 16; i += 5)
                heap.store(src + i * 8, 1L << 32, 8);
            set.invokeExact(dc, src);
            require(HcrtMatrix.product(dst, src, src) == dst);
            require(heap.allocation(dst).mismatch(heap.allocation(src)) == -1);
            try {
                set.invokeExact(dc + 1, src);
                throw new AssertionError("Truncated CDC");
            } catch (IndexOutOfBoundsException expected) {
            }
            try {
                HcrtMatrix.product(dst, src, src + 1);
                throw new AssertionError("Truncated matrix");
            } catch (IndexOutOfBoundsException expected) {
            }
            try (var peer = new DataHeap(8192); var peerTask = peer.enter(peer.registerHeap())) {
                try {
                    HcrtMatrix.product(dst, src, src);
                    throw new AssertionError("Foreign matrix");
                } catch (IndexOutOfBoundsException expected) {
                }
            }
            require(HcrtMatrix.product(dst, src, src) == dst);
        }
    }

    private static long coordinateProbe(long dc, long x, long y, long z) {
        var heap = DataHeap.currentOwner();
        require((dc == 0) == (x == y) && x != z);
        heap.store(x, 17, 8);
        if (dc == 0) {
            require(heap.load(y, 8) == 17);
            return 0;
        }
        // A nested borrow spills the outer frame. Throw after restoring it.
        var inner = DataHeap.enterScratch(24);
        require(inner.address() != x && inner.get(0) == 0);
        DataHeap.leaveFrame(inner.address());
        require(heap.load(x, 8) == 17);
        throw new Expected();
    }

    private static void scratchBorrow() throws Throwable {
        try (var heap = DataHeap.shared(8192)) {
            long task = heap.registerHeap();
            try (var scope = heap.enter(task)) {
                var old = DataHeap.enterScratch(24);
                long ptr = old.address();
                old.put(8, 41);
                var view = heap.viewTail(ptr + 8);
                DataHeap.leaveFrame(ptr);
                require(!heap.containsRange(ptr, 1));
                var next = DataHeap.enterScratch(24);
                require(next.address() == ptr && next.get(8) == 0);
                reject(() -> old.get(8), IllegalStateException.class);
                reject(() -> view.get(JAVA_LONG, 0), IllegalStateException.class);
                reject(view::independentBuffer, IllegalStateException.class);
                reject(() -> next.get(24), IndexOutOfBoundsException.class);
                try (var peer = heap.enter(heap.registerHeap())) {
                    reject(() -> next.put(0, 7), IllegalStateException.class);
                }
                var error = new AtomicReference<Throwable>();
                Thread.ofVirtual()
                        .start(() -> {
                            try (var foreign = heap.enter(task)) {
                                require(!heap.containsRange(ptr, 1));
                                reject(() -> next.get(0), IllegalStateException.class);
                            } catch (Throwable ex) {
                                error.set(ex);
                            }
                        })
                        .join();
                if (error.get() != null)
                    throw error.get();
                // Raw segment aliases require real revocation, not a recycled slot.
                var tail = heap.allocationTail(ptr + 8);
                DataHeap.leaveFrame(ptr);
                require(!tail.scope().isAlive());
                var lease = DataHeap.enterScratch(24);
                var raw = heap.allocation(lease.address());
                DataHeap.leaveFrame(lease.address());
                require(!raw.scope().isAlive());
                var channel = DataHeap.enterScratch(24);
                var buffer = heap.viewBase(channel.address()).independentBuffer();
                DataHeap.leaveFrame(channel.address());
                reject(() -> buffer.get(0), IllegalStateException.class);

                var fn = MethodHandles.lookup().findStatic(SpriteDrawOracle.class, "coordinateProbe",
                        MethodType.methodType(long.class, long.class, long.class, long.class, long.class));
                try (var callback = NativeCalls.registerManaged(fn, "JJJJ:J")) {
                    long frame = NativeMemory.allocateFrame(24, 0);
                    long p = (frame + 15) & ~15L;
                    try {
                        for (int i = 0; i < 3; i++)
                            NativeMemory.store(p + 8 * i, i + 1, 8);
                        reject(()
                                        -> HcrtRaster.borrowTransform(callback.handle(), 1, p, p + 8, p + 16),
                                Expected.class);
                        require(NativeMemory.load(p, 8) == 1 && heap.control(task).get(JAVA_LONG, 32) == 0);
                        HcrtRaster.borrowTransform(callback.handle(), 0, p, p, p + 16);
                        require(NativeMemory.load(p, 8) == 17 && NativeMemory.load(p + 16, 8) == 3);
                    } finally {
                        NativeMemory.freeFrame(frame);
                    }
                }
            }
            heap.retireHeap(task);
        }
        // The idle slot must not turn a previously valid allocation into OOM.
        int limit = 1096 + 136; // One heap control plus one aligned size class.
        for (boolean shared : new boolean[] {false, true}) {
            try (var heap = shared ? DataHeap.shared(limit) : new DataHeap(limit)) {
                long task = heap.registerHeap();
                try (var scope = heap.enter(task)) {
                    var only = DataHeap.enterScratch(24);
                    require(DataHeap.enterScratch(24) == null);
                    DataHeap.leaveFrame(only.address());
                    long p = DataHeap.malloc(24, 0);
                    require(p != 0);
                    DataHeap.free(p);
                    DataHeap.leaveFrame(DataHeap.enterScratch(24).address());
                }
                // Scope close must drop its idle slot even without pressure.
                try (var scope = heap.enter(task)) {
                    long p = DataHeap.malloc(24, 0);
                    require(p != 0);
                    DataHeap.free(p);
                }
            }
        }
    }

    private static void meshValidationBatches() {
        int count = 129;
        long pointWidth = layout(20), faceWidth = layout(21), member = layout(22);
        try (var heap = DataHeap.shared(1 << 20); var task = heap.enter(heap.registerHeap())) {
            var app = new DataHeap.GuestBlocks();
            {
                long p = app.allocate(count * pointWidth, 0), f = app.allocate(count * faceWidth, 0);
                var points = heap.viewBase(p);
                var faces = heap.viewBase(f);
                points.fill((byte) 0);
                faces.fill((byte) 0);
                HcrtRaster.vertices(count, points);
                HcrtRaster.indices(count, count, faces);

                // Verify every batch, including the final one-element block.
                for (int i : new int[] {63, 64, 128}) {
                    long coord = i * pointWidth + 8;
                    long index = i * faceWidth + member + 8;
                    points.set(JAVA_INT_UNALIGNED, coord, Integer.MAX_VALUE);
                    reject(() -> HcrtRaster.vertices(count, points), IllegalArgumentException.class);
                    points.set(JAVA_INT_UNALIGNED, coord, 0);
                    for (int invalid : new int[] {-1, count}) {
                        faces.set(JAVA_INT_UNALIGNED, index, invalid);
                        reject(() -> HcrtRaster.indices(count, count, faces), IllegalArgumentException.class);
                    }
                    faces.set(JAVA_INT_UNALIGNED, index, 0);
                }
                reject(()
                                -> HcrtRaster.vertices(count, points.asSlice(0, (count - 1) * pointWidth)),
                        IndexOutOfBoundsException.class);
                try (var peer = heap.enter(heap.registerHeap())) {
                    HcrtRaster.vertices(count, points);
                    HcrtRaster.indices(count, count, faces);
                }
                require(app.release(p) && app.release(f));
                reject(() -> HcrtRaster.vertices(count, points), IllegalStateException.class);
                reject(() -> HcrtRaster.indices(count, count, faces), IllegalStateException.class);
            }
        }
    }

    private static long unexpected(long first, long second) {
        throw new AssertionError("Invalid sprite reached generated code");
    }

    private static void packedOperands() throws Throwable {
        try (var heap = DataHeap.shared(4 << 20); var task = heap.enter(heap.registerHeap())) {
            // SPT_COLOR + SPT_MESH + SPT_END: neither array begins at the
            // start of the view. A second walk must not be needed to reject
            // a malformed later record before calling generated code.
            long size = 2 + 9 + layout(20) + layout(21) + 1;
            long p = DataHeap.guestAlloc(size, 0), q = DataHeap.guestAlloc(size, 0);
            long matrix = DataHeap.guestAlloc(128, 0);
            var data = heap.viewBase(p);
            data.fill((byte) 0);
            data.set(JAVA_BYTE, 0, (byte) 1);
            data.set(JAVA_BYTE, 2, (byte) 24);
            data.set(JAVA_INT_UNALIGNED, 3, 1);
            data.set(JAVA_INT_UNALIGNED, 7, 1);
            require(HcrtSprite.typeMask(p) == (2L | (1L << 24)));
            require(HcrtSprite.copy(q, p, size) == q);
            var other = heap.viewBase(q);
            require(data.mismatch(other) == -1);
            reject(() -> HcrtSprite.copy(q + 1, p, size), IndexOutOfBoundsException.class);
            reject(() -> HcrtSprite.copy(q, p + 1, size), IndexOutOfBoundsException.class);
            require(data.mismatch(other) == -1);

            var fn = MethodHandles.lookup().findStatic(SpriteDrawOracle.class, "unexpected",
                    MethodType.methodType(long.class, long.class, long.class));
            var transform = HcrtSprite.checkedEdit("SpriteTransform", fn);
            var interpolate = HcrtSprite.checkedEdit(
                    "SpriteInterpolate", MethodHandles.dropArguments(fn, 0, double.class));
            long index = 11 + layout(20) + layout(22) + 8;
            other.set(JAVA_INT_UNALIGNED, index, 1);
            try {
                long ignored = (long) interpolate.invokeExact(0.5, p, q);
                throw new AssertionError();
            } catch (IllegalArgumentException expected) {
            }
            other.set(JAVA_INT_UNALIGNED, index, 0);
            other.set(JAVA_INT_UNALIGNED, 11, Integer.MAX_VALUE);
            try {
                long ignored = (long) transform.invokeExact(q, matrix);
                throw new AssertionError();
            } catch (IllegalArgumentException expected) {
            }
            other.set(JAVA_INT_UNALIGNED, 11, 0);
            other.set(JAVA_BYTE, size - 1, (byte) 1);
            try {
                long ignored = (long) interpolate.invokeExact(0.5, q, p);
                throw new AssertionError();
            } catch (IllegalArgumentException expected) {
            }

            // The final SPT_END cannot sit one byte beyond MAX_BYTES,
            // even if the underlying allocation contains it.
            int limit = 1 << 20;
            long big = DataHeap.guestAlloc(limit + 1, 0);
            var text = heap.viewBase(big);
            text.fill((byte) 'A');
            text.set(JAVA_BYTE, 0, (byte) 27); // SPT_TEXT
            text.set(JAVA_LONG_UNALIGNED, 1, 0);
            text.set(JAVA_BYTE, limit - 1, (byte) 0);
            text.set(JAVA_BYTE, limit, (byte) 0);
            try {
                long ignored = (long) transform.invokeExact(big, matrix);
                throw new AssertionError();
            } catch (IllegalArgumentException expected) {
            }
            text.set(JAVA_BYTE, limit - 2, (byte) 0);
            require(HcrtSprite.typeMask(big) == 1L << 27);

            var app = new DataHeap.GuestBlocks();
            long peer = app.allocate(16, heap.registerHeap());
            HcrtSprite.copy(peer + 1, p + 1, 15);
            HcrtSprite.copy(q, peer, 8);
            HcrtSprite.copy(peer, p, 8);
            require(app.release(peer));
        }
    }

    private static void retiredSubrange() throws Exception {
        try (var heap = DataHeap.shared(1 << 20); var task = heap.enter(heap.registerHeap())) {
            long p = DataHeap.guestAlloc(48, 0);
            DataHeap.guestAlloc(48, 0); // Keep the page present across Free.
            var old = heap.viewBase(p);
            HcrtRaster.vertices(1, old, 3);
            reject(() -> HcrtRaster.vertices(1, old, 49 - layout(20)), IndexOutOfBoundsException.class);
            reject(() -> HcrtRaster.vertices(1, old, Long.MAX_VALUE), IndexOutOfBoundsException.class);
            var error = new AtomicReference<Throwable>();
            var ready = new java.util.concurrent.CountDownLatch(1);
            Thread peer;
            synchronized (heap) {
                peer = Thread.ofVirtual().start(() -> {
                    ready.countDown();
                    try {
                        reject(() -> HcrtRaster.vertices(1, old, 3), IllegalStateException.class);
                    } catch (Throwable ex) {
                        error.set(ex);
                    }
                });
                ready.await();
                DataHeap.free(p);
                require(DataHeap.guestAlloc(48, 0) == p);
            }
            peer.join();
            if (error.get() != null)
                throw new AssertionError(error.get());
            reject(() -> HcrtRaster.vertices(0, old, 0), IllegalStateException.class);
            HcrtRaster.vertices(1, heap.viewBase(p), 3);
        }
    }

    public static void main(String[] args) throws Throwable {
        matrixBindings();
        scratchBorrow();
        meshValidationBatches();
        packedOperands();
        retiredSubrange();
        var lookup = MethodHandles.lookup();
        var fn = lookup.findStatic(Class.forName("HcrtSpriteRaster"), "Sprite3",
                MethodType.methodType(
                        void.class, long.class, long.class, long.class, long.class, long.class, long.class));
        draw = HcrtSprite.checked(fn);
        var transform = lookup.findStatic(SpriteDrawOracle.class, "translate",
                MethodType.methodType(long.class, long.class, long.class, long.class, long.class));
        var light = lookup.findStatic(SpriteDrawOracle.class, "lighting",
                MethodType.methodType(
                        long.class, long.class, long.class, long.class, long.class, long.class));
        try (var heap = DataHeap.shared(8192); var tr = NativeCalls.registerManaged(transform, "JJJJ:J");
                var lt = NativeCalls.registerManaged(light, "JJJJJ:J")) {
            heapId = heap.registerHeap();
            try (var scope = heap.enter(heapId)) {
                long address = DataHeap.calloc(layout(0), 0);
                var dc = heap.allocation(address);
                dc.set(JAVA_INT_UNALIGNED, layout(17), (int) layout(18));
                dc.set(JAVA_INT_UNALIGNED, layout(4), (int) layout(15));
                for (int i = 1; i <= 3; i++)
                    dc.set(JAVA_INT_UNALIGNED, layout(i), 8);
                dc.set(JAVA_LONG_UNALIGNED, layout(5), DataHeap.calloc(64, 0));
                dc.set(JAVA_LONG_UNALIGNED, layout(9), DataHeap.calloc(128, 0));
                dc.set(JAVA_LONG_UNALIGNED, layout(10), tr.handle());
                // In CDC, lighting immediately follows transform.
                dc.set(JAVA_LONG_UNALIGNED, layout(10) + 8, lt.handle());
                depthProbe(address, tr.handle());
                mesh = DataHeap.calloc(9 + layout(20) + layout(21) + 1, 0);
                var data = heap.allocation(mesh);
                data.set(JAVA_BYTE, 0, (byte) 24); // SPT_MESH
                data.set(JAVA_INT_UNALIGNED, 1, 1);
                data.set(JAVA_INT_UNALIGNED, 5, 1);
                data.set(JAVA_INT_UNALIGNED, 9, 10);
                point = mesh + 9;
                long before = heap.control(heapId).get(JAVA_LONG, 32);
                try {
                    draw.invokeExact(address, 2L, 0L, 0L, mesh, 0L);
                    throw new AssertionError();
                } catch (Expected expected) {
                }
                require(stale != null && data.get(JAVA_INT_UNALIGNED, 9) == 10);
                long held = heap.control(heapId).get(JAVA_LONG, 32) - before;
                if (held != 0)
                    throw new AssertionError("Leaked " + held + " bytes after nested lighting exception");
                require(!stale.scope().isAlive());
                try {
                    stale.get(JAVA_BYTE, 0);
                    throw new AssertionError();
                } catch (IllegalStateException expected) {
                }

                // Lighting may retain a checked vertex view during the draw,
                // but never gets the packed result. Throw during a nested
                // draw and verify that both independent lifetimes unwind.
                DataHeap.Results.enter();
                MemorySegment serialized;
                try {
                    DataHeap.Results.arm();
                    packed = HcrtSprite.result(data.byteSize());
                    serialized = heap.allocation(packed);
                    serialized.copyFrom(data);
                    try {
                        draw.invokeExact(address, 2L, 0L, 0L, packed, 0L);
                        throw new AssertionError();
                    } catch (Expected expected) {
                    }
                    require(!stale.scope().isAlive() && serialized.get(JAVA_INT_UNALIGNED, 9) == 10);
                } finally {
                    packed = 0;
                    DataHeap.Results.exit(null, 0);
                }
                require(!serialized.scope().isAlive() && heap.control(heapId).get(JAVA_LONG, 32) == before);

                // Public Gr3Mesh must not use Sprite3's in-place specialization.
                var publicMesh = HcrtRaster.checked("Gr3Mesh",
                        lookup.findStatic(Class.forName("HcrtRasterMesh"), "Gr3Mesh",
                                MethodType.methodType(long.class, long.class, long.class, long.class,
                                        long.class, long.class)));
                long drawn = (long) publicMesh.invokeExact(address, 1L, point, 0L, 0L);
                require(drawn == 0 && data.get(JAVA_INT_UNALIGNED, 9) == 10);

                // Four existing blocks have 8 bytes of extra alignment each.
                // Leave room for the point copy, not the coordinate borrow.
                long reserve = DataHeap.malloc(8192 - 1096 - before - 4 * 8 - 64 - 180, 0);
                require(reserve != 0);
                long full = heap.control(heapId).get(JAVA_LONG, 32);
                try {
                    draw.invokeExact(address, 2L, 0L, 0L, mesh, 0L);
                    throw new AssertionError();
                } catch (OutOfMemoryError expected) {
                }
                require(heap.control(heapId).get(JAVA_LONG, 32) == full);
                DataHeap.free(reserve);
                require(heap.control(heapId).get(JAVA_LONG, 32) == before);
            }
        }
        System.out.println(
                "Sprite draw: preserved input, shared aliases, nested exceptions, stale view and heap budget OK");
    }
}
