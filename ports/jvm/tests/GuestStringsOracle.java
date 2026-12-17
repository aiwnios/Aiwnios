package aiwnios.runtime;

import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;

class GuestStringsOracle {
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

    private static long used(DataHeap heap, long handle) {
        return heap.control(handle).get(ValueLayout.JAVA_LONG, 32);
    }

    private static List<Integer> show(MemorySegment str) {
        var bytes = new ArrayList<Integer>();
        for (long i = 0; i < str.byteSize(); ++i)
            bytes.add(Byte.toUnsignedInt(str.get(ValueLayout.JAVA_BYTE, i)));
        return bytes;
    }

    private static final class IsolatedModule extends ClassLoader {
        Class<?> loadBlobClass(byte[] image) {
            return defineClass("ModuleData", image, 0, image.length);
        }
    }

    private static boolean checkModule(GuestStrings strings, DataHeap heap, long task, Path path,
            MethodHandle generated) throws Throwable {
        if (!Files.isRegularFile(path))
            return false;
        byte[] image = Files.readAllBytes(path);
        Class<?> a = new IsolatedModule().loadBlobClass(image);
        Class<?> b = new IsolatedModule().loadBlobClass(image);
        long head = (long) a.getMethod("base").invoke(null);
        long otherHead = (long) b.getMethod("base").invoke(null);
        if (head == otherHead)
            throw new AssertionError("Module instances share storage");
        invalid(() -> GuestStrings.strNew(head, task), IllegalArgumentException.class);
        try (var source = strings.registerModule(a)) {
            long copy = (long) generated.invokeExact(head + 1, task);
            if (!show(heap.allocation(copy)).equals(List.of(128, 0)))
                throw new AssertionError("AIR-owned interior CString was not copied");
            DataHeap.free(copy);
            invalid(() -> GuestStrings.strNew(otherHead, task), IllegalArgumentException.class);
            invalid(() -> GuestStrings.strNew(head + 3, task), IllegalArgumentException.class);
        }
        invalid(() -> GuestStrings.strNew(head, task), IllegalArgumentException.class);
        return true;
    }

    public static void main(String[] args) throws Throwable {
        var copy = MethodHandles.publicLookup().findStatic(Class.forName("StrCopy"), "CopyGuestCString",
                MethodType.methodType(long.class, long.class, long.class));
        List<List<Integer>> nativeRows = new ArrayList<>();
        for (String line : Files.readAllLines(Path.of(args[0]))) {
            var fields = line.split(" ");
            int bytes = Integer.parseInt(fields[1]) + 1;
            var expected = new ArrayList<Integer>();
            for (int i = 0; i < bytes; ++i)
                expected.add(Integer.parseInt(fields[i + 2]));
            nativeRows.add(expected);
        }

        invalid(() -> GuestStrings.strNew(0, 0), IllegalStateException.class);
        try (var heap = new DataHeap(1 << 20); var scope = heap.enter(heap.registerHeap());
                var strings = GuestStrings.enter(heap); var globals = Arena.ofConfined()) {
            long task = DataHeap.calloc(3126, 0);
            long taskHeap = heap.registerHeap();
            var ownedTask = heap.allocation(task);
            ownedTask.set(ValueLayout.JAVA_LONG, 40, taskHeap);
            try (var taskRoute = heap.bindTask(task, taskHeap)) {
                long buf = DataHeap.calloc(8, 0);
                var payload = heap.allocation(buf);
                payload.set(ValueLayout.JAVA_BYTE, 0, (byte) 'x');
                payload.set(ValueLayout.JAVA_BYTE, 1, (byte) 0x80);
                payload.set(ValueLayout.JAVA_BYTE, 2, (byte) 0xfe);
                payload.set(ValueLayout.JAVA_BYTE, 4, (byte) 'z');

                var home = globals.allocateFrom("/Home");
                long literal = home.address();
                try (var region = strings.registerSource(home)) {
                    invalid(() -> strings.registerSource(home.asSlice(1)), IllegalArgumentException.class);
                    long[] pointers = {0, literal, buf + 1, buf + 3};
                    long[] targets = {task, 0, task, task};
                    for (int i = 0; i < pointers.length; ++i) {
                        long before = used(heap, taskHeap);
                        long result = (long) copy.invokeExact(pointers[i], targets[i]);
                        if (result == 0 || result == pointers[i])
                            throw new AssertionError("StrNew did not allocate a deep copy");
                        var out = heap.allocation(result);
                        var expected = nativeRows.get(i);
                        if (!show(out).equals(expected))
                            throw new AssertionError(show(out) + " vs native " + expected);
                        if ((used(heap, taskHeap) > before) != (targets[i] != 0))
                            throw new AssertionError("StrNew routed to the wrong destination heap");
                        if (i == 2) {
                            payload.set(ValueLayout.JAVA_BYTE, 1, (byte) 1);
                            if (!show(out).equals(expected))
                                throw new AssertionError("Copy still aliases source");
                        }
                        DataHeap.free(result);
                        if (used(heap, taskHeap) != before)
                            throw new AssertionError("StrNew leaked allocation accounting");
                    }
                    long inside = (long) copy.invokeExact(literal + 1, task);
                    if (!show(heap.allocation(inside)).equals(List.of(72, 111, 109, 101, 0)))
                        throw new AssertionError("Static blob interior was not copied");
                    DataHeap.free(inside);

                    // A CTask is also an owned source, bounded to its payload.
                    ownedTask.set(ValueLayout.JAVA_BYTE, 130, (byte) 't');
                    long taskString = (long) copy.invokeExact(task + 130, task);
                    if (!show(heap.allocation(taskString)).equals(List.of(116, 0)))
                        throw new AssertionError("Task interior was not copied");
                    DataHeap.free(taskString);
                }
                invalid(() -> GuestStrings.strNew(literal, task), IllegalArgumentException.class);
                invalid(() -> GuestStrings.strNew(buf + 8, task), IllegalArgumentException.class);
                payload.fill((byte) 0x55);
                invalid(() -> GuestStrings.strNew(buf + 1, task), IllegalArgumentException.class);
                DataHeap.free(buf);
                invalid(() -> GuestStrings.strNew(buf, task), IllegalArgumentException.class);

                if (checkModule(
                            strings, heap, task, Path.of(args[0]).resolveSibling("ModuleData.class"), copy))
                    System.out.println(
                            "AIR module CString copied; sibling class and expired registrations rejected");

                GuestStrings.Source expired;
                long gone;
                try (var dead = Arena.ofConfined()) {
                    var p = dead.allocateFrom("expired");
                    gone = p.address();
                    expired = strings.registerSource(p);
                }
                try (expired) {
                    invalid(() -> GuestStrings.strNew(gone, task), IllegalArgumentException.class);
                }
            }
            DataHeap.free(task);
        }
        try (var heap = new DataHeap(1096); var scope = heap.enter(heap.registerHeap());
                var strings = GuestStrings.enter(heap)) {
            long result = (long) copy.invokeExact(0L, 0L);
            if (result != 0)
                throw new AssertionError("StrNew did not respect heap budget");
        }
        System.out.println(
                "4 native HolyC StrNew results matched emitted JVM import; ownership, bounds and budget checked");
    }
}
