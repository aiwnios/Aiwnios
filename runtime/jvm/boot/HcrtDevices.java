package aiwnios.runtime;

import java.lang.foreign.ValueLayout;
import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.util.HashMap;

/** Owns caller-created CDCs; original HolyC still creates, aliases and frees them. */
final class HcrtDevices {
    private static final ValueLayout.OfLong LONG = ValueLayout.JAVA_LONG_UNALIGNED;
    private static final ValueLayout.OfInt INT = ValueLayout.JAVA_INT_UNALIGNED;
    private final DataHeap heap = DataHeap.currentOwner();
    private final HashMap<Long, Device> devices = new HashMap<>();

    private record Device(boolean alias, long pixels, long matrix, long depth, long memoryTask,
            long sharedDepth, DataHeap.View window) {
        Device depth(long pointer) {
            return new Device(alias, pixels, matrix, pointer, memoryTask, sharedDepth, window);
        }
    }

    private static MethodHandle target(String owner, String name, Class<?> result, Class<?>... arguments) {
        try {
            return MethodHandles.publicLookup().findStatic(
                    Class.forName(owner), name, MethodType.methodType(result, arguments));
        } catch (ReflectiveOperationException ex) {
            throw new ExceptionInInitializerError(ex);
        }
    }

    private static final class Functions {
        static final String GRAPHICS = "HcrtCompiledGraphics", DEPTH = "HcrtRasterDepth";
        static final MethodHandle CREATE = target(GRAPHICS, "DCNew", long.class, long.class, long.class,
                                          long.class, long.class),
                                  ALIAS = target(GRAPHICS, "DCAlias", long.class, long.class, long.class),
                                  DROP = target(GRAPHICS, "DCDel", void.class, long.class),
                                  FILL = target(GRAPHICS, "DCFill", void.class, long.class, long.class),
                                  DEPTH_ALLOC = target(DEPTH, "DCDepthBufAlloc", long.class, long.class),
                                  DEPTH_RESET = target(DEPTH, "DCDepthBufRst", long.class, long.class);
    }

    private static long abi(int field) {
        return HcrtRaster.layout(field);
    }

    private static long field(DataHeap.View record, int i) {
        return record.get(LONG, abi(i));
    }

    private DataHeap.View device(long address) {
        HcrtRaster.context(false, address);
        return heap.viewBase(address).asSlice(0, abi(0));
    }

    private void own(long address, boolean alias) {
        var dc = device(address);
        long depth = field(dc, 6);
        devices.put(address,
                new Device(alias, field(dc, 5), field(dc, 9), alias ? 0 : depth, field(dc, 23),
                        alias ? depth : 0, null));
    }

    /** The manager lends a freshly allocated alias only for draw_it. It
     * remains responsible for DCDel, even if the frame's callback unwinds. */
    synchronized AutoCloseable borrowWindow(long task, long address) {
        var dc = device(address);
        if (task == 0 || field(dc, 23) != task || (dc.get(INT, abi(4)) & abi(24)) == 0
                || devices.containsKey(address))
            throw new IllegalArgumentException("Expected a fresh WinMgr alias for this task");
        devices.put(address, new Device(true, field(dc, 5), field(dc, 9), 0, task, field(dc, 6), dc));
        return () -> {
            synchronized (this) {
                var current = devices.get(address);
                if (current == null || current.window() != dc)
                    throw new IllegalStateException("Window loan no longer active");
                devices.remove(address);
            }
        };
    }

    private Device owned(long address) {
        var d = devices.get(address);
        if (d == null)
            throw new IllegalArgumentException("Expected a live application device");
        var dc = device(address);
        long currentDepth = field(dc, 6);
        if ((d.window() != null && !d.window().sameAllocation(dc)) || field(dc, 5) != d.pixels()
                || field(dc, 9) != d.matrix() || field(dc, 23) != d.memoryTask()
                || ((dc.get(INT, abi(4)) & abi(24)) != 0) != d.alias()
                || currentDepth != 0 && currentDepth != d.depth() && currentDepth != d.sharedDepth())
            throw new IllegalArgumentException("Application device ownership does not match the live CDC");
        return d;
    }

    synchronized long create(long width, long height, long task, long blank) throws Throwable {
        if (width < 1 || height < 1 || width > 8192 || height > 8192
                || ((width + 7) & ~7L) * height > (16L << 20))
            throw new IllegalArgumentException("Invalid HolyC device dimensions");
        long result = (long) Functions.CREATE.invokeExact(width, height, task, blank);
        own(result, false);
        return result;
    }

    synchronized long alias(long address, long task) throws Throwable {
        long source = HcrtRaster.context(false, address);
        long result = (long) Functions.ALIAS.invokeExact(source, task);
        own(result, true);
        return result;
    }

    synchronized void delete(long address) throws Throwable {
        if (address == 0)
            return;
        var d = owned(address);
        if (d.window() != null)
            throw new IllegalArgumentException("WinMgr owns this window alias");
        long depth = field(device(address), 6);
        if (depth != 0 && depth == d.sharedDepth())
            throw new IllegalArgumentException("Detach shared depth before deleting an alias");
        if (!d.alias())
            for (var entry : devices.entrySet()) {
                if (entry.getKey() != address && entry.getValue().pixels() == d.pixels() && d.pixels() != 0)
                    throw new IllegalArgumentException(
                            "Delete device aliases before their shared pixel buffer");
            }
        Functions.DROP.invokeExact(address);
        devices.remove(address);
    }

    synchronized long allocateDepth(long address) throws Throwable {
        var d = owned(address);
        long depth = field(device(address), 6);
        if (depth != 0 && depth == d.sharedDepth())
            throw new IllegalArgumentException("Detach shared depth before replacing it");
        if (!d.alias() && depth != 0 && devices.values().stream().anyMatch(a -> a.sharedDepth() == depth))
            throw new IllegalArgumentException("Delete dependent aliases before replacing shared depth");
        long result = (long) Functions.DEPTH_ALLOC.invokeExact(address);
        devices.put(address, d.depth(result));
        return result;
    }

    long resetDepth(long address) throws Throwable {
        return (long) Functions.DEPTH_RESET.invokeExact(HcrtRaster.context(false, address));
    }

    void fill(long address, long color) throws Throwable {
        long dc = HcrtRaster.context(false, address);
        if (field(device(dc), 5) == 0)
            throw new IllegalArgumentException("Cannot fill a device without pixels");
        Functions.FILL.invokeExact(dc, color);
    }

    // Exercise the AOT path: the alias never goes through the host DCAlias
    // binding, and the next frame may reuse its address with a new matrix.
    private void verifyWindow(long source) throws Throwable {
        var existing = owned(source);
        var unwind = new RuntimeException("End draw callback");
        for (int frame = 0; frame < 2; frame++) {
            long dc = (long) Functions.ALIAS.invokeExact(source, 0L);
            try {
                long task = field(device(dc), 23);
                try {
                    borrowWindow(task + 1, dc);
                    throw new AssertionError("Another task borrowed this alias");
                } catch (IllegalArgumentException expected) {
                }
                try (var loan = borrowWindow(task, dc)) {
                    if (allocateDepth(dc) == 0)
                        throw new AssertionError("Window has no depth");
                    try {
                        delete(dc);
                        throw new AssertionError("Callback could destroy the manager's alias");
                    } catch (IllegalArgumentException expected) {
                    }
                    if (frame == 0)
                        throw unwind;
                } catch (RuntimeException failure) {
                    if (failure != unwind)
                        throw failure;
                }
                try {
                    owned(dc);
                    throw new AssertionError("Window loan outlived its callback");
                } catch (IllegalArgumentException expected) {
                }
            } finally {
                Functions.DROP.invokeExact(dc);
            }
            if (owned(source) != existing)
                throw new AssertionError("Source device changed");
        }
    }

    int verify() {
        try {
            long dc = create(18, 9, 0, 0), alias = 0;
            int n = 0;
            try {
                var state = device(dc);
                var pixels = heap.allocation(field(state, 5));
                var byteType = ValueLayout.JAVA_BYTE;
                fill(dc, 255);
                if (state.get(INT, abi(2)) == 24)
                    n++;
                if (Byte.toUnsignedInt(pixels.get(byteType, 0)) == 255)
                    n++;
                if (Byte.toUnsignedInt(pixels.get(byteType, 24 * 9 - 1)) == 255)
                    n++;
                verifyWindow(dc);
                long z = allocateDepth(dc);
                if (z != 0)
                    n++;
                var depth = heap.allocation(z);
                depth.setAtIndex(INT, 3, 11);
                alias = alias(dc, 0);
                var copy = device(alias);
                if (field(copy, 5) == field(state, 5))
                    n++;
                if (field(copy, 9) != field(state, 9))
                    n++;
                if (field(copy, 6) == z)
                    n++;
                resetDepth(alias);
                if (depth.getAtIndex(INT, 3) == Integer.MAX_VALUE)
                    n++;
                try {
                    delete(alias);
                    throw new AssertionError("Shared alias could retire the source depth");
                } catch (IllegalArgumentException expected) {
                }
                try {
                    delete(dc);
                    throw new AssertionError("Source could retire pixels still aliased");
                } catch (IllegalArgumentException expected) {
                }
                copy.set(LONG, abi(6), 0);
                delete(alias);
                alias = 0;
                if (Byte.toUnsignedInt(pixels.get(byteType, 0)) == 255)
                    n++;
            } finally {
                if (alias != 0) {
                    device(alias).set(LONG, abi(6), 0);
                    delete(alias);
                }
                delete(dc);
            }
            return n;
        } catch (RuntimeException | Error failure) {
            throw failure;
        } catch (Throwable failure) {
            throw new IllegalStateException("Verify original HolyC devices", failure);
        }
    }
}
