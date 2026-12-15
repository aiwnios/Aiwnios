package aiwnios.runtime;

import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodType;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.HashSet;
import java.util.List;
import java.util.Objects;
import java.util.concurrent.locks.Condition;
import java.util.concurrent.locks.ReentrantLock;

/**
 * Cooperative single-CPU scheduler for trusted, managed HolyC task entries.
 * Each entry retains its own Java stack. Yield is an ordinary imported call;
 * the AIR emitter needs no stack copying or resumable-method transformation.
 * Runnable entries join a round-robin queue, without timers or preemption.
 */
public final class GuestScheduler {
    private static final MethodType SIGNATURE = MethodType.methodType(void.class, long.class);
    private static final ThreadLocal<Worker> ACTIVE = new ThreadLocal<>();
    private record Worker(GuestScheduler scheduler, Entry entry) {}
    private static final class Cancelled extends RuntimeException {
        Cancelled() { super("Another guest task failed", null, false, false); }
    }

    /** The task and all raw pointers it uses must stay live until run returns. */
    public record Entry(long task, MethodHandle body, long argument) {
        public Entry {
            if (task == 0 || !SIGNATURE.equals(Objects.requireNonNull(body).type()))
                throw new IllegalArgumentException("Expected a live task and a (long)void entry");
        }
    }

    private final DataHeap owner;
    private final long fsOffset, gsOffset, cpu;
    private final ArrayList<Thread> threads = new ArrayList<>();
    private final ArrayDeque<Worker> ready = new ArrayDeque<>();
    private final HashSet<Long> live = new HashSet<>();
    private final ReentrantLock lock = new ReentrantLock();
    private final Condition changed = lock.newCondition();
    // turn is a predicate protected by lock, not a notification token.
    private Worker turn;
    private Throwable failure;

    private GuestScheduler(DataHeap owner, long fsOffset, long gsOffset, long cpu) {
        this.owner = Objects.requireNonNull(owner);
        this.fsOffset = fsOffset;
        this.gsOffset = gsOffset;
        this.cpu = cpu;
    }

    /**
     * Run and join the roots and all tasks they spawn. An uncaught failure
     * cancels the rest at the scheduling boundary and is rethrown after their
     * scopes have unwound. Use DataHeap.shared and do not access guest objects
     * concurrently.
     */
    public static void run(DataHeap owner, long fsOffset, long gsOffset, long cpu,
                           List<Entry> roots) throws Throwable {
        new GuestScheduler(owner, fsOffset, gsOffset, cpu).runAll(List.copyOf(roots));
    }

    /** JVM import for HolyC U0 Yield(). A solitary runnable task continues. */
    public static void yieldTask() {
        var worker = active();
        worker.scheduler.handoff(worker);
    }

    /** Enqueue an initialized task on the current guest CPU, without yielding. */
    public static void spawn(Entry entry) {
        var worker = active();
        var scheduler = worker.scheduler;
        scheduler.lock.lock();
        try {
            if (scheduler.failure != null) throw new Cancelled();
            scheduler.launch(Objects.requireNonNull(entry));
        } finally { scheduler.lock.unlock(); }
    }

    private static Worker active() {
        var worker = ACTIVE.get();
        if (worker == null) throw new IllegalStateException("No active scheduled guest task");
        return worker;
    }

    // Only called under lock. A new task has no permit until selected by advance.
    private void launch(Entry entry) {
        if (!live.add(entry.task)) throw new IllegalArgumentException("Duplicate scheduled task");
        var worker = new Worker(this, entry);
        try {
            Thread thread = Thread.ofVirtual().name("HolyC-" + threads.size()).unstarted(() -> worker(worker));
            ready.addLast(worker);
            threads.add(thread);
            try {
                thread.start();
            } catch (Throwable t) {
                threads.removeLast();
                throw t;
            }
        } catch (Throwable t) {
            ready.removeLastOccurrence(worker);
            live.remove(entry.task);
            throw t;
        }
    }

    private void start(List<Entry> roots) {
        lock.lock();
        try {
            for (var entry : roots) launch(entry);
        } catch (Throwable t) {
            failure = t;
        } finally {
            advance();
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
                    if (i == threads.size()) break;
                    thread = threads.get(i);
                } finally { lock.unlock(); }
                for (;;) {
                    try { thread.join(); break; }
                    catch (InterruptedException e) { interrupted = true; }
                }
            }
        } finally {
            if (interrupted) Thread.currentThread().interrupt();
        }
        if (failure != null) throw failure;
    }

    // Only the owner of the announced turn may enter, execute or unwind guest
    // code. Spurious wakeups and thread interrupts are not scheduling events.
    private void awaitTurn(Worker worker) {
        while (turn != worker) changed.awaitUninterruptibly();
        if (failure != null) throw new Cancelled();
    }

    private void advance() {
        turn = ready.pollFirst();
        if (turn != null) changed.signalAll();
    }

    private void handoff(Worker worker) {
        lock.lock();
        try {
            if (failure != null) throw new Cancelled();
            if (ready.isEmpty()) return;
            ready.addLast(worker);
            advance();
            awaitTurn(worker);
        } finally { lock.unlock(); }
    }

    private void worker(Worker worker) {
        Throwable error = null;
        var entry = worker.entry;
        try {
            lock.lock();
            try { awaitTurn(worker); }
            finally { lock.unlock(); }
            ACTIVE.set(worker);
            try (var scope = owner.enterTask(entry.task)) {
                TaskDispatch.run(owner, fsOffset, entry.task, gsOffset, cpu, entry.body, entry.argument);
            } finally { ACTIVE.remove(); }
        } catch (Throwable t) {
            error = t;
        } finally {
            lock.lock();
            try {
                if (failure == null && error != null) failure = error;
                live.remove(entry.task);
                advance();
            } finally { lock.unlock(); }
        }
    }
}
