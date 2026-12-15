package aiwnios.runtime;

import java.lang.foreign.MemorySegment;
import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.util.Arrays;
import java.util.concurrent.atomic.AtomicReference;
import static java.lang.foreign.ValueLayout.JAVA_BYTE;
import static java.lang.foreign.ValueLayout.JAVA_LONG;

/** Exercise the generated queue and the guard's exceptional and nested paths. */
public final class SpriteQueueOracle {
    private static void require(boolean ok) {
        if (!ok)
            throw new AssertionError();
    }

    private static final MethodType ABI = MethodType.methodType(long.class, long.class, long.class);

    private static MethodHandle checked(Class<?> owner, String name) throws ReflectiveOperationException {
        return HcrtSprite.checkedEdit("SpriteTransform", MethodHandles.lookup().findStatic(owner, name, ABI));
    }

    private static final class Expected extends RuntimeException {}

    private static MemorySegment stale;
    private static long first;

    private static long fail(long input, long matrix) {
        var heap = DataHeap.currentOwner();
        long node = HcrtSprite.queueNode(48);
        stale = heap.allocationTail(node + 16);
        require(stale.byteSize() == 32);
        try {
            HcrtSprite.freeQueueNode(first);
            throw new AssertionError();
        } catch (IllegalArgumentException expected) {
        }
        HcrtSprite.queueNode(64);
        throw new Expected();
    }

    private static long outer(long input, long matrix) throws Throwable {
        var heap = DataHeap.currentOwner();
        first = HcrtSprite.queueNode(32);
        var cell = heap.allocation(first);
        cell.set(JAVA_LONG, 0, 1234);
        try {
            DataHeap.free(first);
            throw new AssertionError();
        } catch (IllegalArgumentException expected) {
        }
        try {
            HcrtSprite.freeQueueNode(input);
            throw new AssertionError();
        } catch (IllegalArgumentException expected) {
        }
        try {
            long ignored = (long) checked(SpriteQueueOracle.class, "fail").invokeExact(input, matrix);
            throw new AssertionError();
        } catch (Expected expected) {
        }
        require(!stale.scope().isAlive() && cell.get(JAVA_LONG, 0) == 1234);
        try {
            stale.get(JAVA_BYTE, 0);
            throw new AssertionError();
        } catch (IllegalStateException expected) {
        }
        var error = new AtomicReference<Throwable>();
        var worker = Thread.ofVirtual().start(() -> {
            try (var scope = heap.enter(handle)) {
                require(heap.allocationTail(first) == null && !heap.containsRange(first, 1));
                try {
                    HcrtSprite.freeQueueNode(first);
                    throw new AssertionError();
                } catch (IllegalStateException expected) {
                }
                long copy = (long) real.invokeExact(input, matrix);
                verifyAndFree(copy);
            } catch (Throwable ex) {
                error.set(ex);
            }
        });
        worker.join();
        if (error.get() != null)
            throw error.get();
        require(cell.get(JAVA_LONG, 0) == 1234);
        HcrtSprite.freeQueueNode(first);
        require(!cell.scope().isAlive());
        return (long) real.invokeExact(input, matrix);
    }

    private static long handle;
    private static MethodHandle real;
    private static final byte[] COLOR = {1, 7, 1, 13, 0};

    private static void verifyAndFree(long result) {
        var bytes = DataHeap.currentOwner().allocation(result);
        // SpriteQueSelAll sets SPf_SEL on both serialized elements.
        require(Arrays.equals(bytes.toArray(JAVA_BYTE), new byte[] {(byte) 129, 7, (byte) 129, 13, 0}));
        DataHeap.free(result);
        require(!bytes.scope().isAlive());
    }

    public static void main(String[] args) throws Throwable {
        real = checked(Class.forName("HcrtSpriteEdit"), "SpriteTransform");
        try (var heap = DataHeap.shared(8192)) {
            handle = heap.registerHeap();
            try (var scope = heap.enter(handle)) {
                long input = DataHeap.calloc(COLOR.length, 0), matrix = DataHeap.calloc(128, 0);
                heap.allocation(input).copyFrom(MemorySegment.ofArray(COLOR));
                long used = heap.control(handle).get(JAVA_LONG, 32);
                long result = (long) checked(SpriteQueueOracle.class, "outer").invokeExact(input, matrix);
                try {
                    HcrtSprite.queueNode(8);
                    throw new AssertionError();
                } catch (IllegalStateException expected) {
                }
                var error = new AtomicReference<Throwable>();
                Thread.ofVirtual()
                        .start(() -> {
                            try (var other = heap.enter(handle)) {
                                verifyAndFree(result);
                            } catch (Throwable ex) {
                                error.set(ex);
                            }
                        })
                        .join();
                if (error.get() != null)
                    throw error.get();
                require(heap.control(handle).get(JAVA_LONG, 32) == used);
                // Enough room for the queue header, not all of its entries.
                long reserve = DataHeap.malloc(8192 - 1096 - used - 16 - 64 - 180, 0);
                require(reserve != 0);
                long full = heap.control(handle).get(JAVA_LONG, 32);
                try {
                    long ignored = (long) real.invokeExact(input, matrix);
                    throw new AssertionError();
                } catch (OutOfMemoryError expected) {
                }
                require(heap.control(handle).get(JAVA_LONG, 32) == full);
                DataHeap.free(reserve);
                verifyAndFree((long) real.invokeExact(input, matrix));
                DataHeap.free(matrix);
                DataHeap.free(input);
                require(heap.control(handle).get(JAVA_LONG, 32) == 0);
            }
        }
        System.out.println(
                "Sprite queue: generated bytes, nested exceptions, stale views, concurrent scopes, cross-thread Free and budget OK");
    }
}
