import aiwnios.runtime.DataHeap;
import air.runtime.NativeCalls;
import air.runtime.NativeMemory;
import air.runtime.TaskContext;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.util.Arrays;

class HcrtHeapStartup {
    private static final long PAYLOAD = 3126;
    private static final long HEADER = 56;
    private static final long CANARY = 0x7d7d7d7d7d7d7d7dL;
    private static long expectedGs;
    private static int calls;
    private static long returned;

    static long calloc(long size, long explicitHeap) {
        if (++calls != 1 || size != PAYLOAD || explicitHeap != 0 || TaskContext.load(1, 0xf8) != expectedGs)
            throw new AssertionError("Invalid __CAlloc bootstrap call");
        return returned = DataHeap.calloc(size, explicitHeap);
    }

    interface Tail {
        void run(long bootCell, long counts) throws Exception;
    }

    private static void runCAlloc(String name, String next, long cpu, long counts, boolean shared, Tail tail)
            throws Exception {
        expectedGs = cpu;
        // A live compiler now shares its budget with the real HCRT globals
        // (asm_hash alone is 1 MiB). Keep the small initializer-only probe.
        boolean prompt = Boolean.getBoolean("hcrt.prompt") || System.getProperty("hcrt.terminal") != null;
        long heapLimit = Boolean.getBoolean("hcrt.graphics") ? 256L << 20 : (prompt ? 64L : 1L) << 20;
        try (var heap = shared ? DataHeap.shared(heapLimit) : new DataHeap(heapLimit)) {
            long otherHeap = heap.registerHeap();
            long bootHeap = heap.registerHeap();
            try (var scope = heap.enter(bootHeap)) {
                var handle = MethodHandles.lookup().findStatic(HcrtHeapStartup.class, "calloc",
                        MethodType.methodType(long.class, long.class, long.class));
                try (var managed = NativeCalls.registerManaged(handle, "JJ:J")) {
                    // Keep the allocated task live through the next initializer.
                    long storage = NativeMemory.allocate(8L * 8);
                    try {
                        long field = storage + 8, sym = storage + 24, fn = storage + 32;
                        NativeMemory.store(storage, CANARY, 8);
                        NativeMemory.store(field, 0, 8);
                        NativeMemory.store(storage + 16, CANARY, 8);
                        NativeMemory.store(sym, field, 8);
                        NativeMemory.store(fn, managed.handle(), 8);
                        Class.forName(name).getMethod("run", long.class, long.class).invoke(null, sym, fn);
                        long pointer = NativeMemory.load(field, 8);
                        if (pointer == 0 || pointer != returned || calls != 1
                                || NativeMemory.load(storage, 8) != CANARY
                                || NativeMemory.load(storage + 16, 8) != CANARY
                                || NativeMemory.load(sym, 8) != field
                                || NativeMemory.load(fn, 8) != managed.handle())
                            throw new AssertionError("AIR did not store only the allocated task pointer");
                        if (DataHeap.msize(pointer) != PAYLOAD
                                || NativeMemory.load(pointer - 40, 8) != bootHeap
                                || NativeMemory.load(pointer - 8, 8) != PAYLOAD + HEADER
                                || NativeMemory.load(otherHeap + 32, 8) != 0
                                || NativeMemory.load(bootHeap + 32, 8) != PAYLOAD + HEADER)
                            throw new AssertionError("Default heap ownership or CMemUnused ABI mismatch");
                        for (long i = 0; i < PAYLOAD; ++i)
                            if (NativeMemory.load(pointer + i, 1) != 0)
                                throw new AssertionError("CAlloc did not zero byte " + i);
                        long time = storage + 40, timeSym = storage + 48;
                        NativeMemory.store(time, CANARY, 8);
                        NativeMemory.store(timeSym, time, 8);
                        NativeMemory.store(storage + 56, CANARY, 8);
                        Class.forName(next).getMethod("run", long.class).invoke(null, timeSym);
                        if (NativeMemory.load(time, 8) != 0 || NativeMemory.load(timeSym, 8) != time
                                || NativeMemory.load(storage + 56, 8) != CANARY
                                || NativeMemory.load(field, 8) != pointer
                                || DataHeap.msize(pointer) != PAYLOAD)
                            throw new AssertionError(
                                    "local_time_offset did not initialize to 0 independently");
                        tail.run(sym, counts); // keep the original relocation cell and the boot task live
                        DataHeap.free(pointer);
                        if (NativeMemory.load(bootHeap + 32, 8) != 0)
                            throw new AssertionError("Boot allocation was not released");
                    } finally {
                        NativeMemory.free(storage);
                    }
                }
            }
        }
    }

    public static void main(String[] args) throws Exception {
        run(args, (bootCell, counts) -> {});
    }

    static void run(String[] args, Tail tail) throws Exception {
        run(args, false, tail);
    }

    static void run(String[] args, boolean shared, Tail tail) throws Exception {
        calls = 0;
        if (args.length != 14)
            throw new IllegalArgumentException("Need 14 startup entries");
        HcrtManagedStartup.run(Arrays.copyOf(args, 12),
                (cpu, counts) -> runCAlloc(args[12], args[13], cpu, counts, shared, tail));
        System.out.println(
                "JVM HCRT initializers: 14/14; owned, zeroed 3126-byte boot task and local_time_offset=0");
    }
}
