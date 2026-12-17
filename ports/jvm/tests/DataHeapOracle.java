import aiwnios.runtime.DataHeap;
import air.runtime.NativeCalls;
import air.runtime.NativeMemory;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.concurrent.atomic.AtomicReference;

class DataHeapOracle {
    static int checks;

    static void same(long got, long expected) {
        ++checks;
        if (got != expected)
            throw new AssertionError(got + " != " + expected);
    }

    static void invalid(Runnable fn, Class<? extends RuntimeException> expected) {
        try {
            fn.run();
        } catch (RuntimeException got) {
            if (!expected.isInstance(got))
                throw got;
            ++checks;
            return;
        }
        throw new AssertionError("Expected " + expected.getSimpleName());
    }

    static NativeCalls.Registration bind(String name, String sig, Class<?>... args)
            throws ReflectiveOperationException {
        var fn = MethodHandles.lookup().findStatic(
                DataHeap.class, name, MethodType.methodType(long.class, args));
        return NativeCalls.registerManaged(fn, sig);
    }

    public static void main(String[] args) throws Exception {
        var rows = Files.readAllLines(Path.of(args[0]));
        if (!rows.get(0).equals("layout 56 16 24 32 40 48 1096 8 32")
                || !rows.get(1).equals("native-task 8 2304") || !rows.get(2).equals("null 1 1 0")
                || !rows.getLast().equals("boot 3126"))
            throw new AssertionError("C allocator layout/startup assumptions changed");
        same(HeapTaskField.HeapTaskField(), 40);
        same(DataHeap.calloc(0, 0), 0);
        same(DataHeap.malloc(0, 0), 0);
        same(DataHeap.msize(0), 0);
        same(DataHeap.free(0), 0);
        invalid(() -> DataHeap.calloc(1, 0), IllegalStateException.class);
        long foreign = NativeMemory.allocate(8);
        try (var heap = new DataHeap(8192);
                var managedMalloc = bind("malloc", "JJ:J", long.class, long.class);
                var managedCalloc = bind("calloc", "JJ:J", long.class, long.class);
                var managedSize = bind("msize", "J:J", long.class);
                var managedFree = bind("free", "J:J", long.class)) {
            long h = heap.registerHeap(), other = heap.registerHeap();
            invalid(() -> heap.enter(foreign), IllegalArgumentException.class);
            try (var scope = heap.enter(h)) {
                invalid(() -> heap.close(), IllegalStateException.class);
                invalid(() -> DataHeap.calloc(1, foreign), IllegalArgumentException.class);
                invalid(() -> DataHeap.calloc(-1, h), IllegalArgumentException.class);
                invalid(() -> DataHeap.free(foreign), IllegalArgumentException.class);
                same(DataHeap.calloc(Long.MAX_VALUE, h), 0);
                same(HeapAllocCall.HeapAllocCall(managedCalloc.handle(), 7000, 0), 0);
                long guest = HeapAllocCall.HeapAllocCall(managedCalloc.handle(), 3126, 0);
                long tooSmall = DataHeap.calloc(41, 0);
                invalid(() -> heap.bindTask(tooSmall, other), IllegalArgumentException.class);
                DataHeap.free(tooSmall);
                invalid(() -> heap.bindTask(guest + 8, other), IllegalArgumentException.class);
                invalid(() -> heap.bindTask(foreign, other), IllegalArgumentException.class);
                invalid(() -> heap.bindTask(guest, foreign), IllegalArgumentException.class);
                invalid(() -> DataHeap.calloc(1, guest), IllegalArgumentException.class);
                long codeCanary = 0x70ca4242L, tailCanary = 0x40b01deL;
                NativeMemory.store(guest + 32, codeCanary, 8);
                NativeMemory.store(guest + 48, tailCanary, 8);
                try (var firstBinding = heap.bindTask(guest, other)) {
                    invalid(() -> heap.bindTask(guest, h), IllegalArgumentException.class);
                    // The host may bind while HeapCtrlInit is running, but
                    // the generated TaskInit assignment must occur before use.
                    invalid(()
                                    -> HeapAllocCall.HeapAllocCall(managedCalloc.handle(), 1, guest),
                            IllegalStateException.class);
                    same(HeapTaskLink.HeapTaskLink(guest, other), other);
                    same(NativeMemory.load(guest + 32, 8), codeCanary);
                    same(NativeMemory.load(guest + 48, 8), tailCanary);
                    NativeMemory.store(guest + 8, 'H', 1);
                    invalid(() -> DataHeap.calloc(1, guest), IllegalStateException.class);
                    NativeMemory.store(guest + 8, 'T', 1);
                    same(HeapTaskLink.HeapTaskLink(guest, h), h);
                    invalid(() -> DataHeap.calloc(1, guest), IllegalStateException.class);
                    same(HeapTaskLink.HeapTaskLink(guest, other), other);
                }
                invalid(() -> DataHeap.calloc(1, guest), IllegalArgumentException.class);
                int compared = 0;
                long lastChild;
                try (var binding = heap.bindTask(guest, other)) {
                    same(HeapAllocCall.HeapAllocCall(managedCalloc.handle(), 7000, guest), 0);
                    for (String line : rows.subList(3, rows.size() - 1)) {
                        String[] cells = line.split(" ");
                        long size = Long.parseLong(cells[0]), mode = Long.parseLong(cells[1]);
                        long want = Long.parseLong(cells[2]), expectedHeap = mode == 0 ? h : other;
                        long sel = mode == 0 ? 0 : mode == 1 ? other : guest;
                        long before = NativeMemory.load(expectedHeap + 32, 8);
                        long dirty = HeapAllocCall.HeapAllocCall(managedMalloc.handle(), size, sel);
                        same(HeapUnaryCall.HeapUnaryCall(managedSize.handle(), dirty), want);
                        for (int i = 0; i < size; i++)
                            NativeMemory.store(dirty + i, 0xbd, 1);
                        same(HeapUnaryCall.HeapUnaryCall(managedFree.handle(), dirty), 0);

                        long p = HeapAllocCall.HeapAllocCall(managedCalloc.handle(), size, sel);
                        if (p == 0)
                            throw new AssertionError("Unexpected allocation failure " + size);
                        same(p & 15, 0);
                        same(HeapUnaryCall.HeapUnaryCall(managedSize.handle(), p), want);
                        same(NativeMemory.load(p - 8, 8), want + 56);
                        same(NativeMemory.load(p - 16, 8), 0);
                        same(NativeMemory.load(expectedHeap + 8, 4), 'H');
                        same(NativeMemory.load(expectedHeap + 12, 4), 0);
                        same(NativeMemory.load(expectedHeap + 32, 8), before + want + 56);
                        same(HeapMetadata.HeapMetadata(p, 31, 37), expectedHeap);
                        same(NativeMemory.load(p - 32, 8), 31);
                        same(NativeMemory.load(p - 24, 8), 37);
                        for (int i = 0; i < size; i++)
                            same(NativeMemory.load(p + i, 1), 0);
                        invalid(() -> DataHeap.free(p + 1), IllegalArgumentException.class);
                        same(HeapUnaryCall.HeapUnaryCall(managedFree.handle(), p), 0);
                        same(NativeMemory.load(expectedHeap + 32, 8), before);
                        invalid(() -> DataHeap.free(p), IllegalArgumentException.class);
                        invalid(() -> DataHeap.msize(p), IllegalArgumentException.class);
                        compared++;
                    }
                    try (var unrelated = new DataHeap(4096)) {
                        long unrelatedHeap = unrelated.registerHeap();
                        invalid(() -> heap.bindTask(guest, unrelatedHeap), IllegalArgumentException.class);
                        invalid(()
                                        -> unrelated.bindTask(guest, unrelatedHeap),
                                IllegalArgumentException.class);
                        try (var nested = unrelated.enter(unrelatedHeap)) {
                            invalid(() -> DataHeap.calloc(1, guest), IllegalArgumentException.class);
                        }
                    }
                    lastChild = DataHeap.calloc(16, guest);
                    same(NativeMemory.load(lastChild - 40, 8), other);
                    // Freeing the task revokes its route, but the memory it
                    // previously allocated still belongs to the data heap.
                    DataHeap.free(guest);
                    invalid(() -> DataHeap.calloc(1, guest), IllegalArgumentException.class);
                    same(DataHeap.msize(lastChild), 72);
                }
                DataHeap.free(lastChild);
                same(compared, 3300);

                // Probe size is an ordinary call through self-hosted output,
                // not a claim that the actual HCRT initializer ran here.
                long task = HeapAllocCall.HeapAllocCall(managedCalloc.handle(), 3126, 0);
                same(DataHeap.msize(task), 3126);
                for (int i = 0; i < 3126; i++)
                    same(NativeMemory.load(task + i, 1), 0);
                try (var inner = heap.enter(other)) {
                    long p = DataHeap.calloc(8, 0);
                    same(NativeMemory.load(p - 40, 8), other);
                    invalid(() -> scope.close(), IllegalStateException.class);
                    DataHeap.free(p);
                }
                try (var unrelated = new DataHeap(4096);
                        var nested = unrelated.enter(unrelated.registerHeap())) {
                    invalid(() -> DataHeap.msize(task), IllegalArgumentException.class);
                }
                long again = DataHeap.calloc(8, 0);
                same(NativeMemory.load(again - 40, 8), h);
                AtomicReference<Throwable> failed = new AtomicReference<>();
                Thread t = new Thread(() -> {
                    try {
                        invalid(() -> heap.enter(h), IllegalStateException.class);
                        invalid(() -> DataHeap.msize(task), IllegalStateException.class);
                    } catch (Throwable ex) {
                        failed.set(ex);
                    }
                });
                t.start();
                t.join();
                if (failed.get() != null)
                    throw new AssertionError("cross-thread access", failed.get());
                DataHeap.free(task);
                // Leave 'again' live to exercise context-owned teardown.
            }
            invalid(() -> DataHeap.malloc(1, h), IllegalStateException.class);
        } finally {
            NativeMemory.free(foreign);
        }
        System.out.println(
                "Aiwnios bounded Java data heap: 3,300 native allocator rows, " + checks + " checks");
    }
}
