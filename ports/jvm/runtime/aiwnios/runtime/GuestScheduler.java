package aiwnios.runtime;

import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodType;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Objects;
import java.util.PriorityQueue;
import java.util.concurrent.locks.Condition;
import java.util.concurrent.locks.ReentrantLock;

/**
 * One cooperative lane per guest CPU for trusted, managed HolyC task entries.
 * Each entry retains its own Java stack. Yield is an ordinary imported call;
 * the AIR emitter needs no stack copying or resumable-method transformation.
 * Runnable entries join a round-robin queue; parked entries are eligible
 * after their monotonic deadline. Separate CPUs run concurrently; there is no
 * preemption within a CPU. Only queue transitions hold the scheduler lock.
 */
public final class GuestScheduler {
    private static final MethodType SIGNATURE = MethodType.methodType(void.class, long.class);
    private static final ThreadLocal<Worker> ACTIVE = new ThreadLocal<>();

    private static final class Worker {
        final GuestScheduler scheduler;
        final Entry entry;
        final int lane;
        boolean notified;
        boolean suspended;
        volatile boolean cancelled;
        GuestJobs.Job job;
        Sleeper sleeper;

        Worker(GuestScheduler scheduler, Entry entry, int lane) {
            this.lane = lane;
            this.scheduler = scheduler;
            this.entry = entry;
        }
    }

    private record Sleeper(Worker worker, long deadline, long order) {}

    // Signed subtraction orders nanoTime values within the supported window.
    private static final long NANOS_PER_MILLI = 1_000_000;
    private static final long MAX_SLEEP_MILLIS = Long.MAX_VALUE / 2 / NANOS_PER_MILLI;

    private static final class Cancelled extends RuntimeException {
        Cancelled() {
            super("Another guest task failed", null, false, false);
        }
    }

    static final class TaskCancelled extends RuntimeException {
        TaskCancelled() {
            super("Guest task was stopped", null, false, false);
        }
    }

    /** The task and all raw pointers it uses must stay live until run returns. */
    public record Entry(long task, MethodHandle body, long argument) {
        public Entry {
            if (task == 0 || !SIGNATURE.equals(Objects.requireNonNull(body).type()))
                throw new IllegalArgumentException("Expected a live task and a (long)void entry");
        }
    }

    private final DataHeap owner;
    private final long fsOffset, gsOffset;
    private final long[] cpus;
    private final ArrayList<Thread> threads = new ArrayList<>();
    private final ArrayDeque<Worker> ready = new ArrayDeque<>();
    private final PriorityQueue<Sleeper> sleeping = new PriorityQueue<>((a, b) -> {
        int compare = Long.compare(a.deadline - b.deadline, 0);
        return compare == 0 ? Long.compare(a.order, b.order) : compare;
    });
    private long sleepOrder;
    private final HashMap<Long, Worker> live = new HashMap<>();
    private final ReentrantLock lock = new ReentrantLock();
    private final Condition changed = lock.newCondition();
    // Each non-null turn grants exclusive execution on exactly one guest CPU.
    private final Worker[] turns;
    private Throwable failure;

    private GuestScheduler(DataHeap owner, long fsOffset, long gsOffset, long[] cpus) {
        this.owner = Objects.requireNonNull(owner);
        this.fsOffset = fsOffset;
        this.gsOffset = gsOffset;
        this.cpus = cpus.clone();
        this.turns = new Worker[cpus.length];
        if (cpus.length == 0 || java.util.Arrays.stream(cpus).distinct().count() != cpus.length)
            throw new IllegalArgumentException("Expected distinct guest CPU contexts");
    }

    /**
     * Run and join the roots and all tasks they spawn. An uncaught failure
     * cancels the rest at the scheduling boundary and is rethrown after their
     * scopes have unwound. Use DataHeap.shared. Single-CPU callers retain
     * the original cooperative execution order.
     */
    public static void run(DataHeap owner, long fsOffset, long gsOffset, long cpu, List<Entry> roots)
            throws Throwable {
        run(owner, fsOffset, gsOffset, new long[] {cpu}, roots);
    }

    static void run(DataHeap owner, long fsOffset, long gsOffset, long[] cpus, List<Entry> roots)
            throws Throwable {
        new GuestScheduler(owner, fsOffset, gsOffset, cpus).runAll(List.copyOf(roots));
    }

    /** Early HCRT boot runs on the bootstrap processor before the APs are started. */
    public static long cpuCount() {
        var current = ACTIVE.get();
        return current == null ? 1 : current.scheduler.cpus.length;
    }

    static int cpuIndex() {
        return active().lane;
    }

    static long cpuAddress(int lane) {
        return active().scheduler.cpus[lane];
    }

    /** JVM import for HolyC U0 Yield(). A solitary runnable task continues. */
    public static void yieldTask() {
        var worker = active();
        worker.scheduler.handoff(worker);
    }

    /** Park the active guest instead of taking the cooperative CPU with it. */
    public static void sleepMillis(long milliseconds) {
        var worker = active();
        if (milliseconds <= 0) {
            worker.scheduler.handoff(worker);
            return;
        }
        if (milliseconds > MAX_SLEEP_MILLIS)
            throw new IllegalArgumentException("Guest sleep interval is too large");
        worker.scheduler.park(worker, milliseconds * NANOS_PER_MILLI);
    }

    /** Enqueue an initialized task on the current guest CPU, without yielding. */
    public static void spawn(Entry entry) {
        spawn(entry, null);
    }

    static boolean scheduled() {
        return ACTIVE.get() != null;
    }

    static boolean owns(GuestJobs.Job job) {
        Worker worker = ACTIVE.get();
        return worker != null && worker.job == job;
    }

    static void spawn(Entry entry, GuestJobs.Job job) {
        spawn(entry, job, cpuIndex());
    }

    static void spawn(Entry entry, GuestJobs.Job job, int lane) {
        var worker = active();
        var scheduler = worker.scheduler;
        scheduler.lock.lock();
        try {
            scheduler.checkRunning(worker);
            scheduler.launch(Objects.requireNonNull(entry), job, lane);
            if (scheduler.turns[lane] == null)
                scheduler.dispatch();
        } finally {
            scheduler.lock.unlock();
        }
    }

    /** The target CPU's Seth is an existing, long-lived worker.  Capture its identity,
     * not just a reusable CTask address, before publishing any job. */
    static java.util.function.BooleanSupplier receiver(long task) {
        var scheduler = active().scheduler;
        scheduler.lock.lock();
        try {
            scheduler.checkRunning(active());
            var target = scheduler.live.get(task);
            if (target == null || target.cancelled || target.suspended || target == active())
                throw new IllegalStateException("No available guest queue worker");
            return () -> ACTIVE.get() == target && !target.cancelled;
        } finally {
            scheduler.lock.unlock();
        }
    }

    /** MPAwake interrupts a sleep, not a suspension. JobQue calls this twice
     * while publishing; do not hand off mid-update or queue a worker twice. */
    static void wakeTask(long task) {
        var scheduler = active().scheduler;
        scheduler.lock.lock();
        try {
            scheduler.checkRunning(active());
            var target = scheduler.live.get(task);
            if (target == null || target.cancelled || target.suspended)
                throw new IllegalStateException("No available guest queue worker");
            target.notified = true;
            if (target.sleeper != null) {
                scheduler.sleeping.remove(target.sleeper);
                target.sleeper = null;
            }
            if (target != scheduler.turns[target.lane] && !scheduler.ready.contains(target)) {
                scheduler.ready.addLast(target);
                if (scheduler.turns[target.lane] == null)
                    scheduler.dispatch();
            }
        } finally {
            scheduler.lock.unlock();
        }
    }

    /** Sleep until a producer publishes another job, including a notification
     * that raced the consumer between checking its queue and parking. */
    static void waitForWork() {
        var who = active();
        var scheduler = who.scheduler;
        scheduler.lock.lock();
        try {
            scheduler.checkRunning(who);
            if (!who.notified) {
                scheduler.advance(who);
                scheduler.awaitTurn(who);
            }
            who.notified = false;
        } finally {
            scheduler.lock.unlock();
        }
    }

    /** Update a single live worker without inadvertent resumption at its timer. */
    public static boolean suspendTask(long task, boolean suspended) {
        var who = active();
        var scheduler = who.scheduler;
        scheduler.lock.lock();
        try {
            scheduler.checkRunning(who);
            var worker = scheduler.live.get(task);
            if (worker == null || worker.cancelled)
                return false;
            boolean prior = worker.suspended;
            if (prior == suspended)
                return prior;
            worker.suspended = suspended;
            if (suspended)
                scheduler.ready.remove(worker);
            else if (worker != scheduler.turns[worker.lane] && worker.sleeper == null) {
                scheduler.ready.addLast(worker);
                if (scheduler.turns[worker.lane] == null)
                    scheduler.dispatch();
            }
            return prior;
        } finally {
            scheduler.lock.unlock();
        }
    }

    static GuestJobs.Job currentJob() {
        var worker = ACTIVE.get();
        return worker == null ? null : worker.job;
    }

    static boolean taskAlive(long task) {
        var scheduler = active().scheduler;
        scheduler.lock.lock();
        try {
            return scheduler.live.containsKey(task);
        } finally {
            scheduler.lock.unlock();
        }
    }

    /** Stop only the selected worker, at its next scheduling boundary. */
    public static boolean stopTask(long task, boolean wait) {
        var who = active();
        var scheduler = who.scheduler;
        scheduler.lock.lock();
        try {
            scheduler.checkRunning(who);
            var worker = scheduler.live.get(task);
            if (worker == null)
                return false;
            if (!worker.cancelled) {
                worker.cancelled = true;
                worker.suspended = false;
                if (worker.sleeper != null) {
                    scheduler.sleeping.remove(worker.sleeper);
                    worker.sleeper = null;
                }
                if (worker == who)
                    throw new TaskCancelled();
                if (worker != scheduler.turns[worker.lane] && !scheduler.ready.contains(worker)) {
                    scheduler.ready.addLast(worker);
                    if (scheduler.turns[worker.lane] == null)
                        scheduler.dispatch();
                }
            }
            if (wait && who.lane != worker.lane) {
                // A turn on our CPU says nothing about a worker on another.
                // Its task, stack and heap cannot be retired until it unwinds.
                while (scheduler.live.get(task) == worker) {
                    scheduler.checkRunning(who);
                    scheduler.changed.awaitUninterruptibly();
                }
            } else if (wait) {
                // All entries ahead of this worker (including the stopped
                // task's single turn to unwind) run before we regain the CPU.
                if (!who.suspended)
                    scheduler.ready.addLast(who);
                scheduler.advance(who);
                scheduler.awaitTurn(who);
                if (scheduler.live.containsKey(task))
                    throw new IllegalStateException("Stopped guest task did not unwind");
            }
            return true;
        } finally {
            scheduler.lock.unlock();
        }
    }

    private static Worker active() {
        var worker = ACTIVE.get();
        if (worker == null)
            throw new IllegalStateException("No active scheduled guest task");
        return worker;
    }

    // Only called under lock. A new task has no permit until selected by advance.
    private void launch(Entry entry, GuestJobs.Job job, int lane) {
        Objects.checkIndex(lane, cpus.length);
        var worker = new Worker(this, entry, lane);
        if (live.putIfAbsent(entry.task, worker) != null)
            throw new IllegalArgumentException("Duplicate scheduled task");
        try {
            if (job != null) {
                job.assign(owner, entry.task(), entry.argument());
                worker.job = job;
            }
            Thread thread =
                    Thread.ofVirtual().name("HolyC-" + threads.size()).unstarted(() -> worker(worker));
            ready.addLast(worker);
            threads.add(thread);
            try {
                thread.start();
            } catch (Throwable t) {
                threads.removeLast();
                throw t;
            }
        } catch (Throwable t) {
            if (worker.job != null)
                worker.job.close();
            ready.removeLastOccurrence(worker);
            live.remove(entry.task);
            throw t;
        }
    }

    private void start(List<Entry> roots) {
        lock.lock();
        try {
            for (var entry : roots)
                launch(entry, null, 0);
        } catch (Throwable t) {
            failure = t;
        } finally {
            dispatch();
            lock.unlock();
        }
    }

    private void runAll(List<Entry> roots) throws Throwable {
        start(roots);
        boolean interrupted = false;
        try {
            for (int i = 0;; i++) {
                Thread thread;
                lock.lock();
                try {
                    // Every task that could add another entry is joined now.
                    if (i == threads.size())
                        break;
                    thread = threads.get(i);
                } finally {
                    lock.unlock();
                }
                for (;;) {
                    try {
                        thread.join();
                        break;
                    } catch (InterruptedException e) {
                        interrupted = true;
                    }
                }
            }
        } finally {
            if (interrupted)
                Thread.currentThread().interrupt();
        }
        if (failure != null)
            throw failure;
    }

    // Only the owner of the announced turn may enter, execute or unwind guest
    // code. Spurious wakeups and thread interrupts are not scheduling events.
    private void awaitTurn(Worker worker) {
        boolean interrupted = false;
        try {
            while (turns[worker.lane] != worker) {
                if (turns[worker.lane] != null || sleeping.isEmpty()) {
                    changed.awaitUninterruptibly();
                } else {
                    long remaining = sleeping.peek().deadline - System.nanoTime();
                    if (remaining <= 0)
                        dispatch();
                    else
                        try {
                            changed.awaitNanos(remaining);
                        } catch (InterruptedException cleared) {
                            interrupted = true;
                        }
                }
            }
            checkRunning(worker);
        } finally {
            if (interrupted)
                Thread.currentThread().interrupt();
        }
    }

    private void checkRunning(Worker worker) {
        if (failure != null)
            throw new Cancelled();
        if (worker.cancelled)
            throw new TaskCancelled();
    }

    // Only called under lock. Global failure releases everyone immediately
    // so each is chosen once to unwind without running further guest code.
    private void wakeReady() {
        if (failure != null) {
            for (var worker : live.values()) {
                worker.sleeper = null;
                if (worker != turns[worker.lane] && !ready.contains(worker))
                    ready.addLast(worker);
            }
            sleeping.clear();
            return;
        }
        long now = System.nanoTime();
        while (!sleeping.isEmpty() && sleeping.peek().deadline - now <= 0) {
            var worker = sleeping.poll().worker;
            worker.sleeper = null;
            if (!worker.suspended)
                ready.addLast(worker);
        }
    }

    // A global FIFO preserves round-robin order within each CPU. A blocked
    // CPU must not prevent a ready task on a different CPU from starting.
    private void dispatch() {
        wakeReady();
        if (turns.length == 1) {
            if (turns[0] == null)
                turns[0] = ready.pollFirst();
        } else {
            for (var it = ready.iterator(); it.hasNext();) {
                var next = it.next();
                if (turns[next.lane] == null) {
                    turns[next.lane] = next;
                    it.remove();
                }
            }
        }
        changed.signalAll();
    }

    private void advance(Worker worker) {
        if (turns[worker.lane] != worker)
            throw new IllegalStateException("Guest CPU turn lost");
        turns[worker.lane] = null;
        dispatch();
    }

    private void handoff(Worker worker) {
        lock.lock();
        try {
            checkRunning(worker);
            wakeReady();
            if (ready.isEmpty() && !worker.suspended)
                return;
            if (!worker.suspended)
                ready.addLast(worker);
            advance(worker);
            awaitTurn(worker);
        } finally {
            lock.unlock();
        }
    }

    private void park(Worker worker, long nanos) {
        lock.lock();
        try {
            checkRunning(worker);
            worker.sleeper = new Sleeper(worker, System.nanoTime() + nanos, sleepOrder++);
            sleeping.add(worker.sleeper);
            advance(worker);
            awaitTurn(worker);
        } finally {
            lock.unlock();
        }
    }

    private void worker(Worker worker) {
        Throwable error = null;
        var entry = worker.entry;
        try {
            lock.lock();
            try {
                awaitTurn(worker);
            } finally {
                lock.unlock();
            }
            ACTIVE.set(worker);
            try (var scope = owner.enterTask(entry.task)) {
                TaskDispatch.run(
                        owner, fsOffset, entry.task, gsOffset, cpus[worker.lane], entry.body, entry.argument);
            } finally {
                ACTIVE.remove();
            }
        } catch (TaskCancelled expected) {
            // The individual worker still unwinds its guest scopes.
        } catch (Throwable t) {
            error = t;
        } finally {
            // A task cancelled before its first turn never entered the body.
            // Reclaim its work here, before waking a joiner or retiring heaps.
            if (worker.job != null)
                worker.job.close();
            lock.lock();
            try {
                if (failure == null && error != null)
                    failure = error;
                live.remove(entry.task);
                advance(worker);
            } finally {
                lock.unlock();
            }
        }
    }
}
