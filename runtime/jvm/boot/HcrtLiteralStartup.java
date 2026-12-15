import air.runtime.NativeMemory;
import java.lang.foreign.MemorySegment;
import java.nio.ByteOrder;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashMap;
import java.util.HexFormat;
import java.util.List;
import java.util.Map;

class HcrtLiteralStartup {
    private static final int CANARY = 0x7d, PAD = 8;
    private static final boolean LE = ByteOrder.nativeOrder() == ByteOrder.LITTLE_ENDIAN;

    private record Table(int bytes, int start) {}

    private record Write(String name, int at, int width, long bits, byte[] blob) {}

    private record Blob(MemorySegment segment, byte[] guarded, int field) {}

    interface BlobOwner {
        MemorySegment blob(byte[] bytes);
    }

    interface Tail {
        void run() throws Exception;
    }

    record LiveStorage(Map<String, Long> addresses, Map<String, Integer> sizes, List<MemorySegment> blobs) {
        long address(String name) {
            Long addr = addresses.get(name);
            if (addr == null)
                throw new IllegalStateException("Boot table absent: " + name);
            return addr;
        }
    }

    interface AtTask {
        void run(Tail rest, java.util.function.Supplier<LiveStorage> storage, Tail afterCompiler,
                Tail afterKeyboard, Tail afterMouse) throws Exception;
    }
    private static final String TASK = "#task-init", COMPILER = "#compiler-init", KEYBOARD = "#keyboard",
                                MOUSE = "#mouse";

    static void runTables(Path manifest, BlobOwner owner) throws Exception {
        runTables(manifest, owner, (rest, storage, afterCompiler, afterKeyboard, afterMouse) -> {
            rest.run();
            afterCompiler.run();
            afterKeyboard.run();
            afterMouse.run();
        });
    }

    static void runTables(Path manifest, BlobOwner owner, AtTask task) throws Exception {
        Map<String, Table> tables = new HashMap<>();
        List<Write> writes = new ArrayList<>();
        int imageSize = PAD;
        int split = -1, compilerSplit = -1, keyboardSplit = -1, mouseSplit = -1;
        for (String line : Files.readAllLines(manifest)) {
            if (line.equals(TASK)) {
                if (split != -1)
                    throw new IllegalArgumentException("Repeated task boundary");
                split = writes.size();
                continue;
            }
            if (line.equals(COMPILER)) {
                if (split == -1 || compilerSplit != -1)
                    throw new IllegalArgumentException("Invalid compiler boundary");
                compilerSplit = writes.size();
                continue;
            }
            if (line.equals(KEYBOARD)) {
                if (compilerSplit == -1 || keyboardSplit != -1)
                    throw new IllegalArgumentException("Invalid keyboard boundary");
                keyboardSplit = writes.size();
                continue;
            }
            if (line.equals(MOUSE)) {
                if (keyboardSplit == -1 || mouseSplit != -1)
                    throw new IllegalArgumentException("Invalid mouse boundary");
                mouseSplit = writes.size();
                continue;
            }
            String[] fields = line.split(" ", -1);
            if (fields.length != 6)
                throw new IllegalArgumentException("Invalid manifest row");
            int offset = Integer.parseInt(fields[2]), width = Integer.parseInt(fields[3]);
            byte[] blob = fields[4].startsWith("@") ? HexFormat.of().parseHex(fields[4].substring(1)) : null;
            if (blob != null
                    && (owner == null || width != 8 || blob.length == 0 || blob[blob.length - 1] != 0))
                throw new IllegalArgumentException("Invalid static data manifest row");
            long bits = blob == null ? Long.parseUnsignedLong(fields[4], 16) : 0;
            int bytes = Integer.parseInt(fields[5]);
            if ((width != 1 && width != 2 && width != 4 && width != 8) || offset < 0 || bytes < width
                    || offset > bytes - width)
                throw new IllegalArgumentException("Out-of-range startup literal");
            Table table = tables.get(fields[1]);
            if (table == null) {
                table = new Table(bytes, imageSize);
                tables.put(fields[1], table);
                imageSize = Math.addExact(imageSize, Math.addExact(bytes, PAD));
            } else if (bytes != table.bytes())
                throw new IllegalArgumentException("Conflicting table sizes");
            writes.add(new Write(fields[0], table.start() + offset, width, bits, blob));
        }
        List<Blob> active = new ArrayList<>();
        byte[] expected = new byte[imageSize];
        Arrays.fill(expected, (byte) CANARY);
        long storage = NativeMemory.allocate(imageSize);
        try {
            long cell = NativeMemory.allocate(8);
            try {
                for (int i = 0; i < imageSize; ++i)
                    NativeMemory.store(storage + i, CANARY, 1);
                // Both sets of writes share a single global image. The continuation
                // runs inside setTask while Fs, both heaps and the original task live.
                int boundary = split < 0 ? writes.size() : split;
                runWrites(writes.subList(0, boundary), storage, cell, expected, owner, active);
                int compilerBoundary = compilerSplit < 0 ? writes.size() : compilerSplit;
                int keyboardBoundary = keyboardSplit < 0 ? writes.size() : keyboardSplit;
                int mouseBoundary = mouseSplit < 0 ? writes.size() : mouseSplit;
                boolean[] continued = {false, false, false, false};
                Map<String, Long> addresses = new HashMap<>();
                Map<String, Integer> sizes = new HashMap<>();
                tables.forEach((name, table) -> {
                    addresses.put(name, storage + table.start());
                    sizes.put(name, table.bytes());
                });
                task.run(
                        ()
                                -> {
                            if (continued[0])
                                throw new AssertionError("Startup continuation ran twice");
                            continued[0] = true;
                            runWrites(writes.subList(boundary, compilerBoundary), storage, cell, expected,
                                    owner, active);
                        },
                        ()
                                -> new LiveStorage(Map.copyOf(addresses), Map.copyOf(sizes),
                                        active.stream().map(Blob::segment).toList()),
                        ()
                                -> {
                            if (!continued[0] || continued[1])
                                throw new AssertionError("Compiler continuation ran out of order");
                            continued[1] = true;
                            runWrites(writes.subList(compilerBoundary, keyboardBoundary), storage, cell,
                                    expected, owner, active);
                        },
                        ()
                                -> {
                            if (!continued[1] || continued[2])
                                throw new AssertionError("Keyboard continuation ran out of order");
                            continued[2] = true;
                            runWrites(writes.subList(keyboardBoundary, mouseBoundary), storage, cell,
                                    expected, owner, active);
                        },
                        () -> {
                            if (!continued[2] || continued[3])
                                throw new AssertionError("Mouse continuation ran out of order");
                            continued[3] = true;
                            runWrites(writes.subList(mouseBoundary, writes.size()), storage, cell, expected,
                                    owner, active);
                        });
                if (!continued[0] || !continued[1] || !continued[2] || !continued[3])
                    throw new AssertionError("Startup continuation was skipped");
                for (Blob blob : active)
                    if (NativeMemory.load(storage + blob.field(), 8) != blob.segment().address() + PAD)
                        throw new AssertionError("Lost a static pointer after installing Fs");
            } finally {
                NativeMemory.free(cell);
            }
        } finally {
            NativeMemory.free(storage);
        }
    }

    private static void runWrites(List<Write> writes, long storage, long cell, byte[] expected,
            BlobOwner owner, List<Blob> active) throws Exception {
        for (Write write : writes) {
            long target = storage + write.at();
            NativeMemory.store(cell, target, 8);
            Class<?> init = Class.forName(write.name());
            long bits = write.bits();
            if (write.blob() == null) {
                init.getMethod("run", long.class).invoke(null, cell);
            } else {
                byte[] guarded = new byte[write.blob().length + 2 * PAD];
                Arrays.fill(guarded, (byte) CANARY);
                System.arraycopy(write.blob(), 0, guarded, PAD, write.blob().length);
                MemorySegment blob = owner.blob(guarded);
                bits = blob.address() + PAD;
                init.getMethod("run", long.class, long.class).invoke(null, cell, bits);
                active.add(new Blob(blob, guarded, write.at()));
            }
            for (int i = 0; i < write.width(); ++i) {
                int shift = 8 * (LE ? i : write.width() - 1 - i);
                expected[write.at() + i] = (byte) (bits >>> shift);
            }
            // Verify every table byte and every intervening canary after every write.
            for (int i = 0; i < expected.length; ++i)
                if (NativeMemory.load(storage + i, 1) != Byte.toUnsignedInt(expected[i]))
                    throw new AssertionError(write.name() + " touched unexpected byte " + i);
            // Read every escaped pointer after its initializer returned, and after
            // every later initializer, through the actual stored global value.
            for (Blob blob : active) {
                long pointer = NativeMemory.load(storage + blob.field(), 8);
                if (pointer != blob.segment().address() + PAD)
                    throw new AssertionError("Static data pointer did not survive its initializer");
                for (int i = 0; i < blob.guarded().length; ++i)
                    if (NativeMemory.load(pointer - PAD + i, 1) != Byte.toUnsignedInt(blob.guarded()[i]))
                        throw new AssertionError("Changed static payload or guard byte " + i);
            }
            if (NativeMemory.load(cell, 8) != target)
                throw new AssertionError("Initializer overwrote its relocation cell");
        }
    }

    public static void main(String[] args) throws Exception {
        if (args.length != 15)
            throw new IllegalArgumentException("Need 14 startup entries and table manifest");
        Path manifest = Path.of(args[14]);
        HcrtHeapStartup.run(Arrays.copyOf(args, 14), (bootCell, counts) -> runTables(manifest, null));
        report(manifest, 0);
    }

    static void report(Path manifest, int extra) throws Exception {
        var lines = Files.readAllLines(manifest);
        long blobs = lines.stream().filter(s -> s.contains(" @")).count();
        int n = (int) lines.stream()
                        .filter(s
                                -> !s.equals(TASK) && !s.equals(COMPILER) && !s.equals(KEYBOARD)
                                        && !s.equals(MOUSE))
                        .count();
        System.out.printf(
                "JVM HCRT initializers: %d/%d; %d scalar literal stores and %d persistent blob pointers matched source%n",
                14 + n + extra, 14 + n + extra, n - blobs, blobs);
    }
}
