package aiwnios.runtime;

import air.runtime.NativeCalls;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.nio.file.Files;
import java.nio.file.Path;

class HeapBootstrapOracle {
    private static void same(long got, long want) {
        if (got != want)
            throw new AssertionError(Long.toHexString(got) + " vs " + Long.toHexString(want));
    }

    private static void invalid(Runnable run, Class<? extends RuntimeException> kind) {
        try {
            run.run();
        } catch (RuntimeException e) {
            if (kind.isInstance(e))
                return;
            throw e;
        }
        throw new AssertionError("Expected " + kind.getSimpleName());
    }

    private static long read(MemorySegment segment, long offset, long width) {
        return switch ((int) width) {
            case 4 -> Integer.toUnsignedLong(segment.get(ValueLayout.JAVA_INT, offset));
            case 8 -> segment.get(ValueLayout.JAVA_LONG, offset);
            default -> throw new AssertionError("Bad native field width " + width);
        };
    }

    public static void main(String[] args) throws Throwable {
        // Java package code cannot name classes from the default package.
        var generated = MethodHandles.publicLookup().findStatic(Class.forName("HeapInit"), "callInit",
                MethodType.methodType(long.class, long.class, long.class, long.class, long.class));
        var host = MethodHandles.lookup().findVirtual(HeapBootstrap.class, "heapCtrlInit",
                MethodType.methodType(long.class, long.class, long.class, long.class));
        var spec = Files.readAllLines(Path.of(args[0]));
        int checks = 0;
        MemorySegment dataView;
        try (var data = new DataHeap(1 << 20); var scope = data.enter(data.registerHeap())) {
            long task = DataHeap.calloc(3126, 0);
            long foreign = task + 16;
            long tiny = DataHeap.calloc(16, 0);
            invalid(() -> new HeapBootstrap(data, foreign), IllegalArgumentException.class);
            invalid(() -> new HeapBootstrap(data, tiny), IllegalArgumentException.class);
            DataHeap.free(tiny);
            var ownedTask = data.allocation(task);
            ownedTask.fill((byte) 0x5a);
            MemorySegment codeView;
            try (var shim = new HeapBootstrap(data, task);
                    var reg = NativeCalls.registerManaged(host.bindTo(shim), "JJJ:J")) {
                invalid(() -> shim.heapCtrlInit(1, task, 0), IllegalArgumentException.class);
                invalid(() -> shim.heapCtrlInit(0, foreign, 0), IllegalArgumentException.class);
                invalid(() -> shim.heapCtrlInit(0, task, 2), IllegalArgumentException.class);
                long dataHandle = (long) generated.invokeExact(reg.handle(), 0L, task, 0L);
                long codeHandle = (long) generated.invokeExact(reg.handle(), 0L, task, 1L);
                if (dataHandle == codeHandle)
                    throw new AssertionError("Heap aliases");
                invalid(() -> shim.heapCtrlInit(0, task, 0), IllegalStateException.class);
                invalid(() -> shim.heapCtrlInit(0, task, 1), IllegalStateException.class);
                dataView = shim.descriptor(dataHandle);
                codeView = shim.descriptor(codeHandle);
                var sentinel = HeapBootstrap.sentinel();
                long nil = sentinel.address();
                same(read(sentinel, 0, 8), nil);
                MemorySegment h = null;
                long end = 0;
                for (String line : spec) {
                    var fields = line.split(" ");
                    if (fields[0].equals("heap")) {
                        if (h != null)
                            same(end, h.byteSize());
                        h = fields[1].equals("0") ? dataView : codeView;
                        same(h.byteSize(), Long.parseLong(fields[2]));
                        if (ownedTask.byteSize() < Long.parseLong(fields[3]))
                            throw new AssertionError("Task smaller than native layout");
                        end = 0;
                    } else {
                        long offset = Long.parseLong(fields[0]);
                        long width = Long.parseLong(fields[1]);
                        long nativeValue = Long.parseUnsignedLong(fields[3]);
                        long expected = switch (fields[2]) {
                            case "T" -> task;
                            case "H" -> h.address() + nativeValue;
                            case "N" -> nil;
                            case "L" -> nativeValue;
                            default -> throw new AssertionError(line);
                        };
                        same(offset, end);
                        same(read(h, offset, width), expected);
                        end += width;
                        ++checks;
                    }
                }
                same(end, h.byteSize());
                for (long i = 0; i < ownedTask.byteSize(); ++i)
                    same(ownedTask.get(ValueLayout.JAVA_BYTE, i), 0x5a);
                long value = DataHeap.calloc(8, dataHandle);
                if (value == 0)
                    throw new AssertionError("New data heap unusable");
                DataHeap.free(value);
                invalid(() -> DataHeap.calloc(8, codeHandle), IllegalArgumentException.class);
                DataHeap.free(task);
                invalid(() -> shim.heapCtrlInit(0, task, 0), IllegalStateException.class);
            }
            invalid(() -> read(codeView, 8, 4), IllegalStateException.class);
            same(read(dataView, 8, 4), 'H'); // Owned by DataHeap, not the bootstrap.
        }
        invalid(() -> read(dataView, 8, 4), IllegalStateException.class);
        System.out.println(
                checks + " native descriptor fields matched via emitted JVM calls; lifetimes checked");
    }
}
