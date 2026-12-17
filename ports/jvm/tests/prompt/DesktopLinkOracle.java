package aiwnios.runtime;

/** Flat guest pointers, independent heap accounting and retirement,
 * and low-budget constructor rollback. */
public final class DesktopLinkOracle {
    private static void reject(Runnable operation) {
        try {
            operation.run();
        } catch (IllegalArgumentException | IllegalStateException | IndexOutOfBoundsException expected) {
            return;
        }
        throw new AssertionError("Unexpected guest heap authority");
    }

    private static void flatAddressSpace() throws Exception {
        try (var heap = DataHeap.shared(1 << 20)) {
            long adamHeap = heap.registerHeap(), producer = heap.registerHeap(),
                 consumer = heap.registerHeap();
            try (var root = heap.enter(adamHeap)) {
                long adam = DataHeap.calloc(96, 0), task = DataHeap.calloc(96, 0);
                heap.store(adam + 40, adamHeap, 8);
                heap.store(task + 40, consumer, 8);
                try (var adamBind = heap.bindTask(adam, adamHeap);
                        var consBind = heap.bindTask(task, consumer)) {
                    long local, shared;
                    DataHeap.View stale;
                    try (var source = heap.enter(producer)) {
                        var blocks = new DataHeap.GuestBlocks();
                        local = blocks.allocate(16, 0);
                        shared = blocks.allocate(16, adam); // explicit CTask must still charge its heap
                        stale = heap.viewBase(shared);
                        if (!heap.chargedTo(heap.viewBase(local), producer)
                                || !heap.chargedTo(stale, adamHeap))
                            throw new AssertionError("Wrong heap charge");
                        heap.store(local, 11, 8);
                        heap.store(local + 8, shared, 8);
                        heap.store(shared + 8, 12, 8);
                    }
                    var cross = new java.util.concurrent.FutureTask<Void>(() -> {
                        try (var receiver = heap.enterTask(task)) {
                            var blocks = new DataHeap.GuestBlocks();
                            var link = heap.follow(heap.viewBase(local), heap.load(local + 8, 8), 16);
                            if (link == null || heap.load(local, 8) != 11 || heap.load(shared + 8, 8) != 12
                                    || DataHeap.msize(shared) != 72 || !blocks.contains(local))
                                throw new AssertionError("Distinct heap hid an ordinary guest allocation");
                            reject(() -> heap.store(shared + 9, 0, 8));
                            heap.store(shared + 8, 97, 8);
                            if (link.get(java.lang.foreign.ValueLayout.JAVA_LONG, 8) != 97)
                                throw new AssertionError("Peer write lost");
                            long charged = blocks.allocate(16, producer);
                            if (!heap.chargedTo(heap.viewBase(charged), producer) || !blocks.release(charged)
                                    || !blocks.release(shared) || blocks.release(shared))
                                throw new AssertionError("Peer alloc/free did not honor the selected heap");
                            reject(() -> heap.load(shared + 8, 8));
                            reject(() -> stale.get(java.lang.foreign.ValueLayout.JAVA_LONG, 8));
                        }
                        return null;
                    });
                    Thread.ofPlatform().start(cross);
                    cross.get(10, java.util.concurrent.TimeUnit.SECONDS);
                    try (var foreign = DataHeap.shared(1 << 18);
                            var foreignScope = foreign.enter(foreign.registerHeap())) {
                        reject(() -> foreign.load(local, 8));
                        reject(() -> foreign.store(local, 77, 8));
                        reject(() -> PromptHost.hostPointer(local));
                    }
                    if (heap.load(local, 8) != 11)
                        throw new AssertionError("A separate JVM guest could write these bytes");
                    heap.retireHeap(producer);
                    if (heap.containsRange(local, 1) || heap.containsRange(shared, 1))
                        throw new AssertionError("Retirement or release left a live allocation");
                }
            }
            heap.retireHeap(consumer);
            heap.retireHeap(adamHeap);
        }
        System.out.println(
                "Flat guest: cross-task reads, writes, graph edges, MSize and Free; distinct guests, bounds and retirement preserved.");
    }

    public static void main(String[] args) throws Exception {
        flatAddressSpace();
        try (var heap = new DataHeap(1500); var scope = heap.enter(heap.registerHeap())) {
            synchronized (heap) {
                long first = 0;
                DataHeap.View alias = null;
                try (var parts = new DataHeap.Construction(2)) {
                    first = DataHeap.objectPart(128, 0);
                    alias = heap.viewBase(first);
                    DataHeap.objectPart(128, 0);
                    throw new AssertionError("Unexpected allocation past guest budget");
                } catch (IllegalStateException expected) {
                    if (!expected.getMessage().contains("Insufficient guest heap"))
                        throw expected;
                }
                if (first == 0 || alias == null || heap.containsRange(first, 1))
                    throw new AssertionError("Partially allocated object leaked");
                try (var parts = new DataHeap.Construction(1)) {
                    long next = DataHeap.objectPart(128, 0);
                    parts.commit();
                    if (!heap.containsRange(next, 128))
                        throw new AssertionError("Lost committed allocation");
                    try {
                        alias.get(java.lang.foreign.ValueLayout.JAVA_BYTE, 0);
                        throw new AssertionError("Stale alias read a recycled object");
                    } catch (IllegalStateException expected) {
                        if (!expected.getMessage().contains("Expired"))
                            throw expected;
                    }
                    DataHeap.free(next);
                }
            }
        }
        System.out.println("Desktop constructor budget, partial rollback and stale alias: OK");
    }
}
