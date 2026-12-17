package aiwnios.runtime;

import air.runtime.TaskContext;
import java.lang.foreign.ValueLayout;
import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.util.List;
import java.util.Map;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.atomic.AtomicReference;

/** Lifecycle and identity checks independent of a particular compiled guest. */
public final class GuestJobsOracle {
    private static final long FS = 0xf0, GS = 0xf8;
    private static final ValueLayout.OfLong LONG = ValueLayout.JAVA_LONG_UNALIGNED;

    private enum Mode {
        RUN,
        CANCEL,
        STOP,
        STALE,
        REUSE,
        FAULT,
        ALTER_TOKEN,
        ALTER_DATA,
        DRAIN,
        AWAKE,
        REPLACE,
        ABANDON
    }

    private final DataHeap heap;
    private final ProgramLinker.Publication module;
    private final GuestJobs queue;
    private final long token, master, peer, parent, child, cell, payload;
    private final Mode mode;
    private DataHeap.TaskBinding binding;
    private GuestJobs.Job job;
    private int calls;
    private boolean done;
    private final CountDownLatch started = new CountDownLatch(1);
    private final CountDownLatch permit = new CountDownLatch(1);

    private GuestJobsOracle(DataHeap heap, ProgramLinker linker, Mode mode) throws Throwable {
        this.mode = mode;
        this.heap = heap;
        queue = new GuestJobs(linker);
        var fn = MethodHandles.lookup().findVirtual(
                getClass(), "target", MethodType.methodType(long.class, long.class));
        module = linker.publish(new ProgramLinker.Definition(
                "worker", Map.of("step", new ProgramLinker.Code(fn.bindTo(this), "J:J")), Map.of()));
        token = module.exportToken("step");
        master = DataHeap.calloc(64, 0);
        peer = DataHeap.calloc(64, 0);
        parent = heap.registerHeap();
        child = heap.registerHeap();
        heap.allocation(master).set(LONG, 40, parent);
        heap.allocation(peer).set(LONG, 40, child);
        cell = DataHeap.calloc(24, 0);
        payload = DataHeap.guestAlloc(16, parent);
        heap.viewBase(cell).set(LONG, 0, token);
        heap.viewBase(cell).set(LONG, 8, payload);
        heap.viewBase(payload).set(LONG, 0, 41L);
    }

    private MethodHandle entry(String name) throws ReflectiveOperationException {
        return MethodHandles.lookup()
                .findVirtual(getClass(), name, MethodType.methodType(void.class, long.class))
                .bindTo(this);
    }

    private static void rejected(Runnable op) {
        try {
            op.run();
        } catch (IllegalArgumentException | IllegalStateException expected) {
            return;
        }
        throw new AssertionError("Invalid job accepted");
    }

    private long target(long arg) throws InterruptedException {
        calls++;
        if (TaskContext.load(0, FS) != peer || arg != payload)
            throw new AssertionError("Wrong task or payload");
        if (mode == Mode.FAULT)
            throw new ArithmeticException("guest fault");
        if (mode == Mode.STOP)
            GuestScheduler.yieldTask();
        if (mode == Mode.DRAIN) {
            started.countDown();
            permit.await();
        }
        return heap.viewBase(arg).get(LONG, 0) + 1;
    }

    private void receive(long arg) {
        rejected(() -> job.invoke(master, token, arg));
        rejected(() -> job.invoke(peer, token + 1, arg));
        rejected(() -> job.invoke(peer, token, arg + 1));
        if (mode == Mode.STALE || mode == Mode.REUSE || mode == Mode.ALTER_TOKEN || mode == Mode.ALTER_DATA) {
            rejected(() -> job.invoke(peer, token, arg));
            return;
        }
        if (job.invoke(peer, token, arg) != 42)
            throw new AssertionError("Expected 42");
        rejected(() -> job.invoke(peer, token, arg));
        done = true;
    }

    private GuestJobs.Job submit() {
        return queue.reserve(
                token, payload, heap.viewBase(payload), new GuestJobs.Cell(heap.viewBase(cell), 16, 0, 0, 8));
    }

    private void sleeping(long arg) {
        GuestScheduler.sleepMillis(60_000);
        if (mode != Mode.AWAKE)
            throw new AssertionError("Cancelled worker resumed");
        receive(arg);
    }

    private void stale(long arg) {
        rejected(() -> job.invoke(peer, token, arg));
    }

    private void sendExisting() throws Throwable {
        job = submit();
        rejected(() -> job.assignExisting(master));
        rejected(() -> job.assignExisting(peer));
        GuestScheduler.spawn(new GuestScheduler.Entry(peer, entry("sleeping"), payload));
        GuestScheduler.yieldTask();
        job.assignExisting(peer);
        rejected(() -> job.invoke(master, token, payload));
        rejected(() -> DataHeap.free(payload));
        if (mode == Mode.AWAKE) {
            GuestScheduler.wakeTask(peer);
            GuestScheduler.wakeTask(peer);
            GuestScheduler.yieldTask();
            if (!done)
                throw new AssertionError("Wake did not interrupt the worker's sleep");
            rejected(() -> GuestScheduler.wakeTask(peer));
        } else {
            if (!GuestScheduler.stopTask(peer, true))
                throw new AssertionError("Missing worker");
            if (mode == Mode.REPLACE) {
                // Both the address and TaskBinding still match. The worker does not.
                GuestScheduler.spawn(new GuestScheduler.Entry(peer, entry("stale"), payload));
                GuestScheduler.yieldTask();
            }
            queue.close();
            rejected(() -> job.invoke(peer, token, payload));
        }
    }

    private void send(long ignored) throws Throwable {
        if (mode == Mode.AWAKE || mode == Mode.REPLACE || mode == Mode.ABANDON) {
            sendExisting();
            return;
        }
        // A cancelled ticket can never authorize a later job with identical words.
        var old = submit();
        old.close();
        job = submit();
        rejected(this::submit);
        var entry = new GuestScheduler.Entry(peer, entry("receive"), payload);
        rejected(() -> GuestScheduler.spawn(entry, old));
        GuestScheduler.spawn(entry, job);
        rejected(() -> DataHeap.free(payload));
        rejected(() -> DataHeap.free(cell));
        switch (mode) {
            case CANCEL -> GuestScheduler.stopTask(peer, true);
            case STALE -> module.close();
            case REUSE -> {
                binding.close();
                binding = heap.bindTask(peer, child);
            }
            case ALTER_TOKEN -> heap.viewBase(cell).set(LONG, 0, token + 1);
            case ALTER_DATA -> heap.viewBase(cell).set(LONG, 8, payload + 1);
            case STOP -> {
                GuestScheduler.yieldTask();
                job.close();
                rejected(() -> DataHeap.free(payload));
                GuestScheduler.stopTask(peer, true);
            }
            default -> {
            }
        }
    }

    private void test() throws Throwable {
        var roots = List.of(new GuestScheduler.Entry(master, entry("send"), 0));
        long frame = DataHeap.enterFrame(8);
        try {
            rejected(() -> queue.reserve(token, frame, heap.viewBase(frame), null));
            rejected(() -> queue.reserve(0, payload, heap.viewBase(payload), null));
            rejected(() -> queue.reserve(42, payload, heap.viewBase(payload), null));
            try (var other = new ProgramLinker(); var foreign = new GuestJobs(other)) {
                rejected(() -> foreign.reserve(token, payload, heap.viewBase(payload), null));
            }
            try (var other = DataHeap.shared(1L << 20); var scope = other.enter(other.registerHeap())) {
                rejected(() -> queue.reserve(token, payload, heap.viewBase(payload), null));
            }
            var stale = heap.viewBase(payload);
            // Hold the page open so slot reuse is deterministic. Freeing the
            // last slot releases its arena and the OS can pick a new address.
            long neighbor = DataHeap.guestAlloc(16, parent);
            DataHeap.free(payload);
            if (DataHeap.guestAlloc(16, parent) != payload)
                throw new AssertionError("Did not reuse payload address");
            rejected(() -> queue.reserve(token, payload, stale, null));
            DataHeap.free(neighbor);
            heap.viewBase(payload).set(LONG, 0, 41L);
        } finally {
            DataHeap.leaveFrame(frame);
        }
        // A queued interior pointer must pin the whole owned block, even
        // through a separate checked Free import. Do not lose the ledger
        // entry on rejection or suppress read-only MSize while it is pinned.
        try (var scope = heap.enter(parent)) {
            var blocks = new DataHeap.GuestBlocks();
            long address = DataHeap.guestAlloc(16, 0);
            blocks.add(address);
            try (var call = new LiveDataMemory.Checked.Scope(new long[] {1}, new Object[] {address})) {
                call.bindHeap(blocks.new Access(null, () -> true, true, true));
                try (var ticket = queue.reserve(token, address + 1, blocks.jobPayload(address + 1), null)) {
                    if (blocks.release(address))
                        throw new AssertionError("Released queued block");
                    rejected(() -> LiveDataMemory.Checked.freeOwned(address));
                    if (LiveDataMemory.Checked.sizeOwned(address) != DataHeap.msize(address))
                        throw new AssertionError("Lost in-flight allocation");
                }
                LiveDataMemory.Checked.freeOwned(address);
                rejected(() -> LiveDataMemory.Checked.sizeOwned(address));
            }
        }
        binding = heap.bindTask(peer, child);
        try (var owner = heap.bindTask(master, parent)) {
            if (mode == Mode.DRAIN) {
                var failure = new AtomicReference<Throwable>();
                var runner = Thread.ofVirtual().start(() -> {
                    try {
                        GuestScheduler.run(heap, FS, GS, 1, roots);
                    } catch (Throwable t) {
                        failure.set(t);
                        started.countDown();
                    }
                });
                started.await();
                var closer = Thread.ofVirtual().start(queue::close);
                try {
                    while (closer.isAlive() && closer.getState() != Thread.State.WAITING)
                        Thread.yield();
                    if (!closer.isAlive())
                        throw new AssertionError("Queue exited while callback was running");
                    module.close();
                    owner.close();
                    rejected(() -> heap.retireHeap(parent));
                    rejected(() -> DataHeap.free(payload));
                } finally {
                    permit.countDown();
                }
                closer.join();
                runner.join();
                if (failure.get() != null)
                    throw failure.get();
            } else {
                try {
                    GuestScheduler.run(heap, FS, GS, 1, roots);
                } catch (ArithmeticException expected) {
                    if (mode != Mode.FAULT)
                        throw expected;
                }
            }
        } finally {
            binding.close();
        }
        boolean success = mode == Mode.DRAIN || mode == Mode.RUN || mode == Mode.AWAKE;
        if (done != success || calls != ((success || mode == Mode.STOP || mode == Mode.FAULT) ? 1 : 0))
            throw new AssertionError(mode + " done=" + done + " calls=" + calls);
        if (mode == Mode.RUN) {
            long address = DataHeap.calloc(32, parent);
            var view = heap.hideJob(address);
            if (heap.viewTail(address) != null || heap.deletedJob(view))
                throw new AssertionError("Exposed an active queue descriptor");
            rejected(() -> DataHeap.free(address));
            rejected(() -> heap.reclaimJob(view));
            rejected(() -> heap.retireHeap(parent));
            heap.kernelFree(address);
            if (!heap.deletedJob(view))
                throw new AssertionError("JobDel did not retire the descriptor");
            rejected(() -> heap.kernelFree(address));
            rejected(() -> heap.reuseAutoJob(view, 32, parent)); // Never reuse a result handle.
            heap.reclaimJob(view);
            rejected(() -> heap.deletedJob(view));

            long slot = DataHeap.calloc(32, parent);
            var prior = heap.hideJob(slot, true);
            prior.fill((byte) 0x5a);
            rejected(() -> heap.reuseAutoJob(prior, 32, parent)); // JobDel not yet observed.
            heap.kernelFree(slot);
            rejected(() -> heap.reuseAutoJob(prior, 24, parent));
            rejected(() -> heap.reuseAutoJob(prior, 32, child));
            var next = heap.reuseAutoJob(prior, 32, parent);
            if (next.address() != slot || next.sameAllocation(prior) || heap.deletedJob(next)
                    || heap.viewTail(slot) != null
                    || !java.util.Arrays.equals(next.toArray(ValueLayout.JAVA_BYTE), new byte[32]))
                throw new AssertionError("Auto-free job did not get a fresh private zeroed generation");
            rejected(() -> prior.get(LONG, 0));
            rejected(() -> heap.reclaimJob(prior));
            heap.kernelFree(slot);
            rejected(() -> heap.reuseAutoJob(prior, 32, parent));
            heap.reclaimJob(next);
            var pending = submit();
            rejected(() -> heap.retireHeap(parent));
            queue.close();
            rejected(() -> pending.invoke(peer, token, payload));
        }
        DataHeap.free(payload);
        DataHeap.free(cell);
        queue.close();
        module.close();
        heap.retireHeap(parent);
        heap.retireHeap(child);
    }

    public static void main(String[] args) throws Throwable {
        for (var mode : Mode.values()) {
            try (var heap = DataHeap.shared(1L << 20); var boot = heap.enter(heap.registerHeap());
                    var linker = new ProgramLinker()) {
                new GuestJobsOracle(heap, linker, mode).test();
            }
        }
        System.out.println(
                "Queued calls: delivery, cancellation before and during dispatch, stale publication, reused task and payload, altered fields, fault, sleeping worker, recycled worker and shutdown passed.");
    }
}
