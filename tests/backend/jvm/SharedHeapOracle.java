package aiwnios.runtime;

import java.lang.foreign.ValueLayout;
import java.util.ArrayList;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.atomic.AtomicReference;

public final class SharedHeapOracle {
    private static void same(long have, long want) {
        if (have != want) throw new AssertionError(have + " != " + want);
    }

    private static void rejected(Runnable action) {
        try {
            action.run();
            throw new AssertionError("Unexpected success");
        } catch (IllegalStateException expected) {}
    }

    private static void notLive(Runnable access) {
        try {
            access.run();
            throw new AssertionError("Unexpected access to an expired or foreign frame");
        } catch(IllegalArgumentException expected) {}
    }

    private static void triples(DataHeap heap,long handle) {
        try(var scope=heap.enter(handle)) {
            long base=DataHeap.calloc(48,0),other=DataHeap.calloc(24,0),frame=DataHeap.enterFrame(24);
            long[] addresses={base,base+24,base+25,base+48,other,other+1,frame,frame+1,0,Long.MIN_VALUE,Long.MAX_VALUE};
            for(long bytes:new long[]{-1,0,1,12,24,25,48,Long.MAX_VALUE})
                for(long a:addresses) for(long b:addresses) for(long c:addresses) {
                    boolean expected=heap.containsRange(a,bytes) && heap.containsRange(b,bytes) && heap.containsRange(c,bytes);
                    if(expected!=heap.containsTriple(a,b,c,bytes))
                        throw new AssertionError("Batched check differs from single-pointer checks");
                }
            DataHeap.leaveFrame(frame);
            DataHeap.free(other);
            if(heap.containsTriple(base,base+24,other,24) || heap.containsTriple(base,frame,base,24))
                throw new AssertionError("Retired frame or chunk still visible");
            DataHeap.free(base);
        }
    }

    private static void localFrames(DataHeap heap,long handle) throws Exception {
        try (var scope = heap.enter(handle)) {
            long outer=DataHeap.enterFrame(64);
            try {
                var cell=heap.allocation(outer);
                cell.set(ValueLayout.JAVA_LONG,0,51);
                if(!heap.containsRange(outer+56,8) || heap.containsRange(outer+57,8))
                    throw new AssertionError("Wrong frame extent");
                try {
                    DataHeap.free(outer);
                    throw new AssertionError("Guest Free accepted a local frame");
                } catch(IllegalArgumentException expected) {}
                try {
                    heap.bindTask(outer,handle);
                    throw new AssertionError("Guest task bound to local frame");
                } catch(IllegalArgumentException expected) {}
                long inner=DataHeap.enterFrame(24);
                var view=heap.allocationTail(inner+8);
                try {
                    try {
                        throw new ArithmeticException();
                    } finally {
                        DataHeap.leaveFrame(inner);
                    }
                } catch(ArithmeticException expected) {}
                if(view.scope().isAlive() || heap.containsRange(inner,1))
                    throw new AssertionError("Frame survived an exceptional return");
                long active=DataHeap.enterFrame(40);
                AtomicReference<Throwable> error=new AtomicReference<>();
                Thread.ofVirtual().start(()->{
                    try(var peer=heap.enter(handle)) {
                        if(heap.containsRange(outer,8) || heap.allocationTail(outer)!=null)
                            throw new AssertionError("Peer borrowed a private frame");
                        notLive(()->heap.allocation(outer));
                        notLive(()->DataHeap.msize(outer));
                        notLive(()->DataHeap.leaveFrame(outer));
                        notLive(()->heap.allocation(active));
                        if (heap.containsRange(active, 1))
                            throw new AssertionError("Peer borrowed the newest frame");
                        long peerLocal=DataHeap.enterFrame(8);
                        try {
                            notLive(()->heap.allocation(active));
                            same(heap.allocation(peerLocal).byteSize(),8);
                        } finally { DataHeap.leaveFrame(peerLocal); }
                    } catch(Throwable t) { error.set(t); }
                }).join();
                same(heap.allocation(active).byteSize(),40);
                DataHeap.leaveFrame(active);
                if(error.get()!=null) throw new AssertionError(error.get());
                same(cell.get(ValueLayout.JAVA_LONG,0),51);
            } finally { DataHeap.leaveFrame(outer); }
            if(heap.containsRange(outer,1))
                throw new AssertionError("Released frame remained cached");
            // Out-of-order cleanup is legal for private scratch (sprite queues).
            // A live inner frame must not be hidden when its predecessor dies.
            long first=DataHeap.enterFrame(17);
            long last=DataHeap.enterFrame(29);
            var prior=heap.allocationTail(first+16);
            var finalCell=heap.allocation(last);
            same(DataHeap.msize(first),72);
            DataHeap.leaveFrame(first);
            if(prior.scope().isAlive() || heap.containsRange(first,1) || !heap.containsRange(last+28,1))
                throw new AssertionError("Out-of-order frame release");
            notLive(()->heap.allocation(first));
            notLive(()->DataHeap.leaveFrame(first));
            DataHeap.leaveFrame(last);
            if(finalCell.scope().isAlive() || heap.containsRange(last,1))
                throw new AssertionError("Last local frame survived return");
            same(heap.control(handle).get(ValueLayout.JAVA_LONG,32),0);
        }
    }

    private static void frameBudget() {
        // Exactly enough for the control block and one 8-byte payload.
        var heap=DataHeap.shared(1096+72);
        java.lang.foreign.MemorySegment last;
        try (heap) {
            long handle=heap.registerHeap();
            try (var scope=heap.enter(handle)) {
                long address=DataHeap.enterFrame(8);
                last=heap.allocation(address);
                same(DataHeap.enterFrame(8),0);
                same(DataHeap.malloc(1,0),0);
                same(heap.allocation(address).byteSize(),8);
            }
            heap.retireHeap(handle);
            if(last.scope().isAlive()) throw new AssertionError("Retired frame is alive");
            handle=heap.registerHeap();
            try (var scope=heap.enter(handle)) {
                last=heap.allocation(DataHeap.enterFrame(8));
            }
        }
        if(last.scope().isAlive()) throw new AssertionError("Frame survived heap close");
    }

    private static void guestPages() throws Exception {
        DataHeap.View onClose;
        try (var heap = DataHeap.shared(1 << 20)) {
            long task = heap.registerHeap(), other = heap.registerHeap();
            try (var scope = heap.enter(task)) {
                long first = DataHeap.guestAlloc(24, 0), second = DataHeap.guestAlloc(24, 0);
                same(first % 16, 0);
                same(DataHeap.msize(first), 72);
                var cell = heap.viewTail(first + 8).asSlice(0, 8);
                var neighbor = heap.viewBase(second);
                same(neighbor.byteSize(), 24);
                notLive(() -> heap.allocation(first));
                notLive(() -> heap.allocationTail(first + 8));
                rejected(cell::independentBuffer);
                cell.set(ValueLayout.JAVA_LONG, 0, 51);
                var error = new AtomicReference<Throwable>();
                Thread.ofVirtual().start(() -> {
                    try (var worker = heap.enter(other)) {
                        same(heap.load(first + 8, 8), 51);
                        DataHeap.View.copy(cell, 0, neighbor, 0, 8);
                        DataHeap.free(first);
                    } catch (Throwable t) { error.set(t); }
                }).join();
                if (error.get() != null) throw new AssertionError(error.get());
                if (heap.containsRange(first, 1)) throw new AssertionError("Retired cache entry");
                same(neighbor.get(ValueLayout.JAVA_LONG, 0), 51);
                long again = DataHeap.guestAlloc(17, 0);
                same(again, first); // Same address, distinct allocation identity.
                same(heap.load(again + 8, 8), 0);
                rejected(() -> cell.get(ValueLayout.JAVA_LONG, 0));
                rejected(() -> cell.set(ValueLayout.JAVA_LONG, 0, 1));
                rejected(() -> DataHeap.View.copy(neighbor, 0, cell, 0, 8));
                rejected(() -> DataHeap.View.copy(cell, 0, neighbor, 0, 8));
                same(heap.load(again + 8, 8), 0);
                same(heap.load(second, 8), 51);
                DataHeap.free(again);
                DataHeap.free(second);
                rejected(() -> neighbor.fill((byte) 0));

                // Full and partially full pages, reused slots, and heap teardown.
                var ptrs = new long[130];
                for (int i = 0; i < ptrs.length; i++) ptrs[i] = DataHeap.guestAlloc(16, other);
                for (int i = 0; i < ptrs.length; i += 2) DataHeap.free(ptrs[i]);
                for (int i = 0; i < ptrs.length; i += 2) ptrs[i] = DataHeap.guestAlloc(16, other);
                same(heap.control(other).get(ValueLayout.JAVA_LONG, 32), 130L * 128);
                var retired = heap.viewBase(ptrs[129]);
                onClose = heap.viewBase(DataHeap.guestAlloc(16, 0));
                heap.retireHeap(other);
                rejected(() -> retired.get(ValueLayout.JAVA_LONG, 0));
                same(onClose.get(ValueLayout.JAVA_LONG, 0), 0);
            }
        }
        rejected(() -> onClose.get(ValueLayout.JAVA_LONG, 0));

        // Never charge only the occupied portion of a partially used page.
        try (var heap = DataHeap.shared(1096 + 2 * 64 * 80);
             var scope = heap.enter(heap.registerHeap())) {
            long first = DataHeap.guestAlloc(8, 0);
            same(DataHeap.malloc(5057, 0), 0);
            long large = DataHeap.malloc(5056, 0);
            if (large == 0) throw new AssertionError("Page charged twice");
            long second = DataHeap.guestAlloc(8, 0);
            if (second == 0) throw new AssertionError("Existing slot charged twice");
            DataHeap.free(first);
            DataHeap.free(second);
            if (DataHeap.malloc(5056, 0) == 0) throw new AssertionError("Page budget leaked");
        }
    }

    public static void main(String[] args) throws Exception {
        frameBudget();
        guestPages();
        try (var confined = new DataHeap(8192)) {
            long handle = confined.registerHeap();
            AtomicReference<Throwable> error = new AtomicReference<>();
            Thread.ofVirtual().start(() -> {
                try { rejected(() -> confined.enter(handle)); }
                catch (Throwable t) { error.set(t); }
            }).join();
            if (error.get() != null) throw new AssertionError(error.get());
        }

        try (var shared = DataHeap.shared(1 << 20)) {
            long parent = shared.registerHeap();
            long child = shared.registerHeap();
            localFrames(shared, parent);
            triples(shared, parent);
            long task, payload;
            try (var scope = shared.enter(parent)) {
                task = DataHeap.calloc(64, 0);
                payload = DataHeap.calloc(8, 0);
                shared.allocation(task).set(ValueLayout.JAVA_LONG, 40, child);
            }
            try (var binding = shared.bindTask(task, child)) {
                AtomicReference<Throwable> error = new AtomicReference<>();
                var entered = new CountDownLatch(1);
                var resume = new CountDownLatch(1);
                var workers = new ArrayList<Thread>();
                for (int n = 0; n < 8; n++) {
                    final int worker = n;
                    workers.add(Thread.ofVirtual().start(() -> {
                        try (var scope = shared.enterTask(task)) {
                            if (worker == 0) {
                                rejected(shared::close);
                                shared.allocation(payload).set(ValueLayout.JAVA_LONG, 0, 0x1234);
                                entered.countDown();
                                resume.await();
                            }
                            for (int i = 0; i < 200; i++) {
                                long ptr = DataHeap.calloc(16, 0);
                                if (ptr == 0) throw new AssertionError("Allocator exhausted");
                                same(DataHeap.msize(ptr), 72);
                                shared.allocation(ptr).set(ValueLayout.JAVA_LONG, 0, worker);
                                same(shared.allocationTail(ptr + 8).byteSize(), 8);
                                DataHeap.free(ptr);
                            }
                        } catch (Throwable t) {
                            error.compareAndSet(null, t);
                            entered.countDown();
                        }
                    }));
                }
                entered.await();
                try {
                    if (error.get() == null) {
                        rejected(shared::close);
                        same(shared.allocation(payload).get(ValueLayout.JAVA_LONG, 0), 0x1234);
                    }
                } finally {
                    resume.countDown();
                }
                for (var worker : workers) worker.join();
                if (error.get() != null) throw new AssertionError(error.get());
                same(shared.control(child).get(ValueLayout.JAVA_LONG, 32), 0);
            }
            try (var scope = shared.enter(parent)) {
                DataHeap.free(payload);
                DataHeap.free(task);
            }
        }
        try (var owner = DataHeap.shared(8192)) {
            long parent = owner.registerHeap();
            long child = owner.registerHeap();
            long task;
            long childAllocation;
            var control = owner.control(child);
            try (var main = owner.enter(parent)) {
                task = DataHeap.calloc(64, 0);
                owner.allocation(task).set(ValueLayout.JAVA_LONG, 40, child);
                try (var binding = owner.bindTask(task, child)) {
                    rejected(() -> owner.retireHeap(child));
                    rejected(() -> owner.retireHeap(parent));
                    try (var scope = owner.enterTask(task)) {
                        childAllocation = DataHeap.calloc(4096, 0);
                        same(DataHeap.msize(childAllocation), 4096);
                        same(owner.allocationTail(childAllocation+1).byteSize(),4095);
                        rejected(() -> owner.retireHeap(child));
                    }
                }
                owner.retireHeap(child);
                if(owner.containsRange(childAllocation,1)) throw new AssertionError("Retired cache entry");
                if (control.scope().isAlive()) throw new AssertionError("Retired heap control remains alive");
                same(DataHeap.msize(task), 72);
                try {
                    DataHeap.msize(childAllocation);
                    throw new AssertionError("Child allocation survived retirement");
                } catch (IllegalArgumentException expected) {}
                same(owner.allocation(task).byteSize(), 64);
                long returnedBudget = DataHeap.calloc(4096, 0);
                if (returnedBudget == 0) throw new AssertionError("Heap budget was not reclaimed");
                DataHeap.free(returnedBudget);
                DataHeap.free(task);
            }
            owner.retireHeap(parent);
        }
        System.out.println("Shared JVM heap: 1,600 allocations, eight virtual threads, ownership, retirement and close checks passed");
    }
}
