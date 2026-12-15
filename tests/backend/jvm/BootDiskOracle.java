package aiwnios.runtime;

import air.runtime.TaskContext;
import java.io.OutputStream;
import java.lang.foreign.Arena;
import java.lang.foreign.ValueLayout;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.function.LongUnaryOperator;

public class BootDiskOracle {
    private static void same(long actual, long expected) {
        if (actual != expected)
            throw new AssertionError(actual + " != " + expected);
    }

    public static void main(String[] args) throws Throwable {
        Path root = Path.of(args[0]);
        Path persist = Files.createDirectory(root.resolve("persist"));
        Path image = Files.createDirectory(root.resolve("image"));
        Files.writeString(Files.createDirectory(persist.resolve("home")).resolve("payload.txt"), "works");
        Files.writeString(image.resolve("readme"), "source mount");
        Files.createSymbolicLink(persist.resolve("escape"), image);
        var layoutHandle = MethodHandles.publicLookup().findStatic(
                Class.forName("HcrtDiskLayout"), "DiskLayout", MethodType.methodType(long.class, long.class));
        LongUnaryOperator layout = i -> {
            try {
                return (long) layoutHandle.invokeExact(i);
            } catch (Throwable error) {
                throw new RuntimeException(error);
            }
        };
        var longs = ValueLayout.JAVA_LONG_UNALIGNED;
        var ints = ValueLayout.JAVA_INT_UNALIGNED;
        var types = ValueLayout.JAVA_SHORT_UNALIGNED;
        try (var heap = new DataHeap(4L << 20);
                var env = new GuestEnvironment(heap, OutputStream.nullOutputStream(), 8);
                var mem = Arena.ofConfined(); var heapScope = heap.enter(heap.registerHeap())) {
            env.io().mount('H', image, false);
            env.io().mount('T', persist, true);
            var adam = env.io().newTask(heap, 'T');
            long task = DataHeap.calloc(layout.applyAsLong(30), 0);
            var guest = Class.forName("BootDiskGuest");
            env.io().registerCode(guest);
            var globals = mem.allocate(layout.applyAsLong(0), 16);
            try (var tls = TaskContext.enter(0xf0, task, 0, 0); var platform = env.enter(adam);
                    var disk = HcrtDisk.enter(env, globals, layout, 'T')) {
                same((long) guest.getMethod("BootDisk").invoke(null), 1);
                var taskData = heap.allocation(task);
                long tDrive = taskData.get(longs, layout.applyAsLong(10));
                same(tDrive, globals.get(longs, layout.applyAsLong(7) + 8L * ('T' - 'A')));
                var tRecord = heap.allocationTail(tDrive);
                same(tRecord.get(ValueLayout.JAVA_BYTE, layout.applyAsLong(19)), 'T');
                same(tRecord.get(types, layout.applyAsLong(20)), layout.applyAsLong(26));
                long hDrive = globals.get(longs, layout.applyAsLong(7) + 8L * ('H' - 'A'));
                var hRecord = heap.allocationTail(hDrive);
                var hBlock = heap.allocationTail(hRecord.get(longs, layout.applyAsLong(22)));
                same(hBlock.get(ints, layout.applyAsLong(14)),
                        layout.applyAsLong(27) | layout.applyAsLong(28));
                if (!heap.allocation(globals.get(longs, layout.applyAsLong(9))).getString(0).equals("T:/"))
                    throw new AssertionError("home mismatch");
                long empty = DataHeap.calloc(1, 0);
                long before = taskData.get(longs, layout.applyAsLong(11));
                same(HcrtDisk.cd(empty, 1), 1);
                same(taskData.get(longs, layout.applyAsLong(11)), before);
                DataHeap.free(empty);
                same((long) guest.getMethod("BootDiskWalk").invoke(null), 7);
                same(taskData.get(longs, layout.applyAsLong(10)), tDrive);
                if (!heap.allocation(taskData.get(longs, layout.applyAsLong(11))).getString(0).equals("/"))
                    throw new AssertionError("cwd mismatch");
                if (!Files.isDirectory(persist.resolve("created")) || Files.exists(image.resolve("missing")))
                    throw new AssertionError("destination mounts disagree with guest");
            }
        }
        System.out.println(
                "JVM boot disk: AIR-emitted HolyC init/change/home/cd; task layout, distinct file mounts, symlink rejection and writable directory creation passed");
    }
}
