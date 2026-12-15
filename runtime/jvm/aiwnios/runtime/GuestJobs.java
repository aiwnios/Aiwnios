package aiwnios.runtime;

import java.lang.foreign.ValueLayout;
import java.util.HashSet;
import java.util.Set;
import java.util.function.LongUnaryOperator;

/** Pending one-word guest entries owned by a session. The caller has already
 * checked the HolyC types. Keep distinct tickets even for two jobs containing
 * the same token and argument. Never publish a job as a raw callable word. */
final class GuestJobs implements AutoCloseable {
    private final DataHeap owner = DataHeap.currentOwner();
    private final ProgramLinker program;
    private final Set<Job> live = new HashSet<>();
    private boolean closed;

    GuestJobs(ProgramLinker program) {
        this.program = program;
    }

    record Cell(DataHeap.View record, long kindOffset, long kind, long codeOffset, long argOffset) {
        boolean matches(long token, long arg) {
            return record.get(ValueLayout.JAVA_LONG_UNALIGNED, kindOffset) == kind && token() == token
                    && argument() == arg;
        }

        long token() {
            return record.get(ValueLayout.JAVA_LONG_UNALIGNED, codeOffset);
        }

        long argument() {
            return record.get(ValueLayout.JAVA_LONG_UNALIGNED, argOffset);
        }
    }

    synchronized Job reserve(long token, long argument, DataHeap.View payload, Cell cell) {
        if (closed || owner != DataHeap.currentOwner() || live.size() >= 256)
            throw new IllegalStateException("Inactive, foreign or full guest job queue");
        if (cell != null && (!cell.matches(token, argument) || (argument == 0) != (payload == null)))
            throw new IllegalArgumentException("Invalid guest job descriptor");
        if (cell != null)
            for (var pending : live)
                if (pending.cell != null && pending.cell.record().address() == cell.record().address())
                    throw new IllegalStateException("Guest job already queued");
        var job = new Job(token, argument, payload, cell, program.deferWord(token));
        if (cell != null)
            owner.pinJob(cell.record(), cell.record().address());
        try {
            if (payload != null)
                owner.pinJob(payload, argument);
        } catch (Throwable failure) {
            if (cell != null)
                owner.unpinJob(cell.record());
            throw failure;
        }
        live.add(job);
        return job;
    }

    /** A nested projected call is still acting for this session only while
     * its scheduler-assigned job is actually running. */
    synchronized boolean ownsWorker() {
        var job = GuestScheduler.currentJob();
        return job != null && owner == DataHeap.currentOwner() && job.running == Thread.currentThread()
                && live.contains(job);
    }

    final class Job implements AutoCloseable {
        private final long token, argument;
        private LongUnaryOperator target;
        private DataHeap.View payload;
        private Cell cell;
        private DataHeap.TaskBinding receiver;
        private java.util.function.BooleanSupplier worker;
        private Thread running;

        private Job(long token, long argument, DataHeap.View payload, Cell cell, LongUnaryOperator target) {
            this.token = token;
            this.argument = argument;
            this.payload = payload;
            this.cell = cell;
            this.target = target;
        }

        void assign(DataHeap heap, long task, long arg) {
            synchronized (GuestJobs.this) {
                if (closed || target == null || receiver != null || owner != heap || arg != argument)
                    throw new IllegalStateException("Invalid guest job assignment");
                receiver = owner.jobTask(task);
            }
        }

        void assignExisting(long task) {
            var assigned = GuestScheduler.receiver(task);
            synchronized (GuestJobs.this) {
                assign(owner, task, argument);
                worker = assigned;
            }
        }

        long invoke(long task, long expectedToken, long arg) {
            synchronized (GuestJobs.this) {
                if (closed || target == null || running != null || token != expectedToken || argument != arg
                        || !(worker == null ? GuestScheduler.owns(this) : worker.getAsBoolean())
                        || owner != DataHeap.currentOwner() || receiver != owner.jobTask(task))
                    throw new IllegalStateException("Stale, foreign or altered guest job");
                running = Thread.currentThread();
            }
            // Yield and nested guest calls must not hold any registry lock.
            // Explicit payloads stay pinned for their lifetime, not for visibility.
            try {
                if (cell != null && !cell.matches(token, argument))
                    throw new IllegalStateException("Queued guest callback or payload changed");
                return target.applyAsLong(argument);
            } finally {
                synchronized (GuestJobs.this) {
                    running = null;
                    close();
                }
            }
        }

        @Override
        public void close() {
            synchronized (GuestJobs.this) {
                if (target == null || running != null)
                    return;
                if (payload != null)
                    owner.unpinJob(payload);
                if (cell != null)
                    owner.unpinJob(cell.record());
                cell = null;
                payload = null;
                target = null;
                receiver = null;
                worker = null;
                live.remove(this);
                GuestJobs.this.notifyAll();
            }
        }
    }

    /** Stop and join any cooperative children first. A host shutdown can
     * arrive from a separate thread and must drain already running calls. */
    @Override
    public synchronized void close() {
        for (var job : live)
            if (job.running == Thread.currentThread() || (job.running != null && GuestScheduler.scheduled()))
                throw new IllegalStateException("Join active guest tasks before leaving their scheduler");
        closed = true;
        for (var job : Set.copyOf(live))
            job.close();
        boolean interrupted = false;
        while (!live.isEmpty()) {
            try {
                wait();
            } catch (InterruptedException ignored) {
                interrupted = true;
            }
        }
        if (interrupted)
            Thread.currentThread().interrupt();
    }
}
