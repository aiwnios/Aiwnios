package aiwnios.runtime;

import air.runtime.NativeMemory;
import air.runtime.TaskContext;
import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.util.List;

/** One Java-host scheduling turn for the first real child of initialized Adam.
 * Semantic pieces from HolyC remain guest bytecode. No native PC or stack is
 * restored by the JVM host. */
public final class HcrtSecondScheduler {
    private static final long FS = 0xf0, GS = 0xf8;
    private static final int OBSERVATIONS = 9;
    private final HcrtTaskRuntime runtime;
    private final Class<?> guest;
    private final MethodHandle entry;
    private final long adam, cpu;
    private final MethodHandle live;
    private final long liveNonce;

    private HcrtSecondScheduler(HcrtTaskRuntime runtime, MethodHandle live, long liveNonce)
            throws ReflectiveOperationException {
        this.runtime = runtime;
        this.live = live;
        this.liveNonce = liveNonce;
        guest = runtime.guest();
        adam = runtime.bootTask();
        cpu = TaskContext.load(1, GS);
        entry = MethodHandles.publicLookup().findStatic(guest, "SecondTask",
                MethodType.methodType(void.class, long.class));
    }

    public static void verify(HcrtTaskRuntime runtime, MethodHandle live, long liveNonce) throws Exception {
        try {
            new HcrtSecondScheduler(runtime, live, liveNonce).run();
            HcrtDynamicSpawn.verify(runtime);
        } catch (Exception e) {
            throw e;
        } catch (Error e) {
            throw e;
        } catch (Throwable t) {
            throw new IllegalStateException("Second task did not complete", t);
        }
    }

    private long inspect(long task, long field) throws ReflectiveOperationException {
        return (long)guest.getMethod("ScheduleInspect", long.class, long.class).invoke(null, task, field);
    }

    private void run() throws Throwable {
        same(TaskContext.load(0, FS), adam);
        same(inspect(adam, 0), adam);
        same(inspect(adam, 1), adam);
        long childSentinel = inspect(adam, 3);
        same(inspect(adam, 4), childSentinel);
        long parentHash = inspect(adam, 8), parentHeap = inspect(adam, 7);
        long sizeofTask = (long)guest.getMethod("Layout", long.class).invoke(null, 0L);
        long output = DataHeap.calloc(OBSERVATIONS*8L, adam);
        long child = DataHeap.calloc(sizeofTask, adam);
        if (child == 0 || output == 0 || child == adam) {
            if (child != adam) DataHeap.free(child);
            DataHeap.free(output);
            throw new AssertionError("Host could not allocate child");
        }
        try {
            guest.getMethod("SchedulePrepare", long.class, long.class, long.class, long.class)
                    .invoke(null, child, adam, cpu, output);
            long childStack;
            try (var state = runtime.initializeChild(child, 0)) {
                long fields = (long)guest.getMethod("TaskInspect", long.class).invoke(null, child);
                same(fields, (long)guest.getMethod("ExpectedCount").invoke(null));
                long childHeap = inspect(child, 7);
                childStack = inspect(child, 10);
                if (childHeap == parentHeap || childHeap == 0 || childStack == 0)
                    throw new AssertionError("Child lacks its own heap or stack");
                guest.getMethod("ScheduleLink", long.class, long.class).invoke(null, child, adam);
                long flagsOff = (long)guest.getMethod("Layout", long.class).invoke(null, 7L);
                long parentFlags = NativeMemory.load(adam+flagsOff, 4);
                boolean linkedChild = false, linkedRunQueue = false;
                try {
                    // Spawn holds an outer BreakLock across both queue inserts.
                    long lock = (long)guest.getMethod("BreakLock", long.class).invoke(null, adam);
                    try {
                        guest.getMethod("TaskQueInsChild", long.class).invoke(null, child);
                        linkedChild = true;
                        guest.getMethod("TaskQueIns", long.class, long.class).invoke(null, child, adam);
                        linkedRunQueue = true;
                    } finally {
                        if (lock != 0) HcrtTaskRuntime.breakUnlock(adam);
                    }
                    same(NativeMemory.load(adam+flagsOff, 4), parentFlags);
                    same(inspect(adam, 0), child);
                    same(inspect(adam, 1), child);
                    same(inspect(adam, 3), child);
                    same(inspect(adam, 4), child);
                    same(inspect(child, 0), adam);
                    same(inspect(child, 1), adam);
                    same(inspect(child, 2), adam);
                    same(inspect(child, 5), childSentinel);
                    same(inspect(child, 6), childSentinel);
                    same(inspect(child, 9), parentHash);
                    same(inspect(child, 12), cpu);
                    same(NativeMemory.load(output, 8), 0);
                    // Choose actual guest run-queue head and schedule its
                    // real compiled function on the same host thread.
                    long selected = inspect(adam, 0);
                    same(selected, child);
                    TaskDispatch.run(runtime.data(), FS, selected, GS, cpu, entry, output);
                    verifyRejectedOrThrowingTurn(selected);
                    if (live != null) verifyLiveEntry(selected, output);
                    verifyYieldingGuest(adam, selected);
                    verifyFailureUnwinds(adam, selected);
                    same(TaskContext.load(0, FS), adam);
                    same(TaskContext.load(1, GS), cpu);
                    same(NativeMemory.load(output, 8), 1);
                    same(NativeMemory.load(output+8, 8), child);
                    same(NativeMemory.load(output+16, 8), cpu);
                    same(NativeMemory.load(output+24, 8), adam);
                    same(NativeMemory.load(output+32, 8), parentHash);
                    same(NativeMemory.load(output+40, 8), childHeap);
                    same(NativeMemory.load(output+48, 8), 72);
                    same(NativeMemory.load(output+56, 8), 1);
                    same(NativeMemory.load(output+64, 8), 0);
                    System.out.println("task-second 1 1 1 1 1 1 1 0 72");
                } finally {
                    if (linkedRunQueue) guest.getMethod("TaskQueRem", long.class).invoke(null, child);
                    if (linkedChild) guest.getMethod("ScheduleRemoveChild", long.class).invoke(null, child);
                }
                same(inspect(adam, 0), adam);
                same(inspect(adam, 1), adam);
                same(inspect(adam, 3), childSentinel);
                same(inspect(adam, 4), childSentinel);
                same(NativeMemory.load(adam+flagsOff, 4), parentFlags);
                System.out.printf("Second HolyC task ran exactly once: %d TaskInit checks, child heap, Adam links restored%n", fields);
            }
            try {
                DataHeap.msize(childStack);
                throw new AssertionError("Finished child stack allocation was not reclaimed");
            } catch (IllegalArgumentException expected) {}
        } finally {
            // The child-owned heap was retired after guest unlinking.
            // These two allocations belong to Adam's heap.
            DataHeap.free(output);
            DataHeap.free(child);
        }
    }

    private static void verifyLiveResult(long expected, long value) {
        same(value, expected);
    }

    private void verifyLiveEntry(long child, long argument) throws Throwable {
        MethodHandle expect = MethodHandles.lookup().findStatic(HcrtSecondScheduler.class,
                "verifyLiveResult", MethodType.methodType(void.class, long.class, long.class));
        MethodHandle check = MethodHandles.insertArguments(expect, 0, child ^ argument ^ liveNonce);
        TaskDispatch.run(runtime.data(), FS, child, GS, cpu,
                         MethodHandles.filterReturnValue(live, check), argument);
        System.out.println("live-child: the second task ran code compiled after JVM startup");
    }

    private static final int TURNS_A = 16, TURNS_B = 31;

    private void verifyYieldingGuest(long a, long b) throws Throwable {
        // Both actual initialized CTasks stay live and linked in the guest ring.
        same(inspect(a, 0), b);
        same(inspect(b, 0), a);
        var body = MethodHandles.publicLookup().findStatic(guest, "YieldBody",
            MethodType.methodType(void.class, long.class));
        long trace = DataHeap.calloc(8L * (1 + TURNS_A + TURNS_B), a);
        long argA = DataHeap.calloc(56, a), argB = DataHeap.calloc(56, b);
        try {
            if (trace == 0 || argA == 0 || argB == 0) throw new AssertionError("Yield allocations failed");
            long[] payloads = {argA, argB}, turns = {TURNS_A, TURNS_B}, taskIds = {a, b};
            for (int i = 0; i < 2; i++) {
                NativeMemory.store(payloads[i], trace, 8);
                NativeMemory.store(payloads[i]+8, i+1, 8);
                NativeMemory.store(payloads[i]+16, turns[i], 8);
            }
            GuestScheduler.run(runtime.data(), FS, GS, cpu, List.of(
                new GuestScheduler.Entry(a, body, argA), new GuestScheduler.Entry(b, body, argB)));
            same(NativeMemory.load(trace, 8), TURNS_A + TURNS_B);
            int next = 1;
            for (int i = 0; i < TURNS_B; i++) {
                if (i < TURNS_A) same(NativeMemory.load(trace+8L*next++, 8), 1000+i);
                same(NativeMemory.load(trace+8L*next++, 8), 2000+i);
            }
            for (int i = 0; i < 2; i++) {
                same(NativeMemory.load(payloads[i]+24, 8), 1); // entry was not restarted
                same(NativeMemory.load(payloads[i]+32, 8), 800+2L*(i+1)+turns[i]);
                same(NativeMemory.load(payloads[i]+40, 8), taskIds[i]);
                same(NativeMemory.load(payloads[i]+48, 8), cpu);
            }
            same(TaskContext.load(0, FS), a);
            same(TaskContext.load(1, GS), cpu);
            System.out.printf("task-yield %d %d %d %d %d %d%n", TURNS_A, TURNS_B,
                NativeMemory.load(argA+32, 8), NativeMemory.load(argB+32, 8),
                NativeMemory.load(argA+24, 8), NativeMemory.load(argB+24, 8));
        } finally {
            DataHeap.free(argB); DataHeap.free(argA); DataHeap.free(trace);
        }
    }

    private static void waitForFailure(long flag) {
        try {
            if (!Thread.currentThread().isVirtual()) throw new AssertionError("Not a virtual thread");
            GuestScheduler.yieldTask();
            throw new AssertionError("Cancelled worker reentered guest code");
        } finally {
            NativeMemory.store(flag, 1, 8);
        }
    }

    private void verifyFailureUnwinds(long a, long b) throws Throwable {
        var type = MethodType.methodType(void.class, long.class);
        var lookup = MethodHandles.lookup();
        var wait = lookup.findStatic(HcrtSecondScheduler.class, "waitForFailure", type);
        var stop = lookup.findStatic(HcrtSecondScheduler.class, "throwInTask", type);
        long flag = DataHeap.calloc(8, a);
        try {
            if (flag == 0) throw new AssertionError("Missing test scratch");
            try {
                GuestScheduler.run(runtime.data(), FS, GS, cpu, List.of(
                    new GuestScheduler.Entry(a, wait, flag), new GuestScheduler.Entry(b, stop, b)));
                throw new AssertionError("Worker failure lost");
            } catch (IllegalStateException t) { if (t != STOP) throw t; }
            same(NativeMemory.load(flag, 8), 1);
            try {
                GuestScheduler.yieldTask();
                throw new AssertionError("Unbound Yield accepted");
            } catch (IllegalStateException expected) {}
        } finally { DataHeap.free(flag); }
    }

    private static final IllegalStateException STOP = new IllegalStateException("test stop");

    private static void throwInTask(long expectedTask) {
        same(TaskContext.load(0, FS), expectedTask);
        throw STOP;
    }

    private void verifyRejectedOrThrowingTurn(long selected) throws Throwable {
        MethodHandle stop = MethodHandles.lookup().findStatic(HcrtSecondScheduler.class,
                "throwInTask", MethodType.methodType(void.class, long.class));
        try {
            TaskDispatch.run(runtime.data(), FS, selected, GS, cpu, stop, selected);
            throw new AssertionError("Expected guest exception");
        } catch (IllegalStateException failure) {
            if (failure != STOP) throw failure;
        }
        try {
            TaskDispatch.run(runtime.data(), FS, 1, GS, cpu, stop, 1);
            throw new AssertionError("Unregistered task was dispatched");
        } catch (IllegalArgumentException expected) {}
    }

    private static void same(long got, long expected) {
        if (got != expected) throw new AssertionError(got + " != " + expected);
    }
}
