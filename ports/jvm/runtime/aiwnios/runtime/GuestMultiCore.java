package aiwnios.runtime;

import air.runtime.TaskContext;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.*;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicLong;

/**
 * Real multi-core Java thread pool backing TempleOS MP primitives:
 * mp_cnt, CCPU[0..N-1] (Gs->num), cross-core JobQue/JobResGet/JobResScan,
 * Spawn, and SpawnCore on unified checked DataHeap.
 */
public final class GuestMultiCore implements AutoCloseable {
    private static final long FS_OFFSET = 0xf0L;
    private static final long GS_OFFSET = 0xf8L;
    private static final AtomicLong NEXT_JOB = new AtomicLong(0x4000_0000L);

    @FunctionalInterface
    public interface JobAction {
        long run() throws Throwable;
    }

    @FunctionalInterface
    public interface TaskAction {
        void run() throws Throwable;
    }

    private static final class PendingJob {
        final JobAction action;
        final CompletableFuture<Long> future = new CompletableFuture<>();

        PendingJob(JobAction action) {
            this.action = action;
        }
    }

    private final DataHeap heap;
    private final long durableHeap;
    private final int ncores;
    private final long cpuArrayAddr;
    private final long cpuStride;
    private final long taskSize;
    private final long taskHeapOffset;
    private final long[] coreTasks;
    private final List<LinkedBlockingQueue<PendingJob>> queues;
    private final List<Thread> coreThreads;
    private final ConcurrentHashMap<Long, PendingJob> pendingJobs = new ConcurrentHashMap<>();
    private final CopyOnWriteArrayList<Thread> spawnedThreads = new CopyOnWriteArrayList<>();
    private final AtomicBoolean closed = new AtomicBoolean(false);

    public GuestMultiCore(DataHeap heap, long durableHeap, int ncores, long cpuStride, long cpuNumOffset,
            long cpuAddrOffset, long cpuSethTaskOffset, long taskSize, long taskAddrOffset,
            long taskHeapOffset, long taskSigOffset, long taskSigValue) {
        this.heap = heap;
        this.durableHeap = durableHeap;
        this.ncores = Math.max(1, Math.min(ncores, 8));
        this.cpuStride = Math.max(cpuStride, 64L);
        this.taskSize = Math.max(taskSize, 256L);
        this.taskHeapOffset = taskHeapOffset;
        this.cpuArrayAddr = DataHeap.calloc(this.ncores * this.cpuStride, durableHeap);
        this.coreTasks = new long[this.ncores];
        this.queues = new ArrayList<>(this.ncores);
        this.coreThreads = new ArrayList<>(this.ncores);

        for (int c = 0; c < this.ncores; c++) {
            long cpuAddr = cpuArrayAddr + c * this.cpuStride;
            heap.store(cpuAddr + cpuAddrOffset, cpuAddr, 8);
            heap.store(cpuAddr + cpuNumOffset, c, 8);
            long taskAddr = DataHeap.calloc(this.taskSize, durableHeap);
            heap.store(taskAddr + taskAddrOffset, taskAddr, 8);
            heap.store(taskAddr + taskSigOffset, taskSigValue, 4);
            heap.store(taskAddr + taskHeapOffset, durableHeap, 8);
            heap.store(cpuAddr + cpuSethTaskOffset, taskAddr, 8);
            coreTasks[c] = taskAddr;
            var q = new LinkedBlockingQueue<PendingJob>();
            queues.add(q);
            final int coreId = c;
            Thread t = Thread.ofPlatform()
                               .daemon()
                               .name("Aiwnios-Core-" + coreId)
                               .start(() -> coreLoop(coreId, q));
            coreThreads.add(t);
        }
    }

    public int cpuCount() {
        return ncores;
    }

    public long cpuAddress(int core) {
        return cpuArrayAddr + Math.floorMod(core, ncores) * cpuStride;
    }

    public long coreTask(int core) {
        return coreTasks[Math.floorMod(core, ncores)];
    }

    private void coreLoop(int coreId, LinkedBlockingQueue<PendingJob> q) {
        long fs = coreTasks[coreId];
        long gs = cpuAddress(coreId);
        try (var heapScope = heap.enter(durableHeap); var binding = heap.bindTask(fs, durableHeap);
                var ctxScope = TaskContext.enter(FS_OFFSET, fs, GS_OFFSET, gs)) {
            while (!closed.get()) {
                PendingJob job;
                try {
                    job = q.poll(25, TimeUnit.MILLISECONDS);
                } catch (InterruptedException e) {
                    if (closed.get())
                        break;
                    continue;
                }
                if (job == null)
                    continue;
                try {
                    long res = job.action.run();
                    job.future.complete(res);
                } catch (Throwable t) {
                    job.future.completeExceptionally(t);
                }
            }
        }
    }

    public long submitJob(int targetCpu, JobAction action, boolean autoFree) {
        if (closed.get())
            throw new IllegalStateException("GuestMultiCore is closed");
        int core = (targetCpu < 0) ? 0 : Math.floorMod(targetCpu, ncores);
        PendingJob job = new PendingJob(action);
        // JobQue reports successful submission even when no result is retained.
        long handle = NEXT_JOB.getAndIncrement();
        if (!autoFree)
            pendingJobs.put(handle, job);
        queues.get(core).offer(job);
        return handle;
    }

    public long awaitJob(long handle) throws Throwable {
        PendingJob job = pendingJobs.remove(handle);
        if (job == null)
            throw new IllegalArgumentException("Unknown or expired JobQue request");
        try {
            return job.future.get(30, TimeUnit.SECONDS);
        } catch (ExecutionException ex) {
            throw ex.getCause() != null ? ex.getCause() : ex;
        }
    }

    public long pollJob(long handle, long resOutPtr) throws Throwable {
        PendingJob job = pendingJobs.get(handle);
        if (job == null || !job.future.isDone() || !pendingJobs.remove(handle, job)) {
            if (resOutPtr != 0)
                heap.store(resOutPtr, 0, 8);
            return 0L;
        }
        try {
            long val = job.future.get();
            if (resOutPtr != 0)
                heap.store(resOutPtr, val, 8);
            return 1L;
        } catch (ExecutionException ex) {
            throw ex.getCause() != null ? ex.getCause() : ex;
        }
    }

    public long spawnTask(
            int targetCpu, TaskAction action, long taskAddrOffset, long taskSigOffset, long taskSigValue) {
        if (closed.get())
            throw new IllegalStateException("GuestMultiCore is closed");
        int core = (targetCpu < 0) ? 0 : Math.floorMod(targetCpu, ncores);
        long taskAddr = DataHeap.calloc(taskSize, durableHeap);
        heap.store(taskAddr + taskAddrOffset, taskAddr, 8);
        heap.store(taskAddr + taskSigOffset, taskSigValue, 4);
        heap.store(taskAddr + taskHeapOffset, durableHeap, 8);
        long gs = cpuAddress(core);
        Thread t = Thread.ofPlatform().daemon().name("Aiwnios-Spawn-" + core).start(() -> {
            try (var heapScope = heap.enter(durableHeap); var binding = heap.bindTask(taskAddr, durableHeap);
                    var ctxScope = TaskContext.enter(FS_OFFSET, taskAddr, GS_OFFSET, gs)) {
                action.run();
            } catch (Throwable ignored) {
            }
        });
        spawnedThreads.add(t);
        return taskAddr;
    }

    @Override
    public void close() {
        if (!closed.compareAndSet(false, true))
            return;
        for (Thread t : coreThreads)
            t.interrupt();
        for (Thread t : spawnedThreads) {
            try {
                t.join(500);
            } catch (InterruptedException ignored) {
                Thread.currentThread().interrupt();
            }
        }
        for (Thread t : coreThreads) {
            try {
                t.join(500);
            } catch (InterruptedException ignored) {
                Thread.currentThread().interrupt();
            }
        }
        pendingJobs.clear();
    }
}
