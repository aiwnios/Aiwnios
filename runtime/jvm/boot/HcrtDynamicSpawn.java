package aiwnios.runtime;

import air.runtime.NativeMemory;
import air.runtime.TaskContext;

import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.concurrent.atomic.AtomicLong;

/**
 * JVM bindings for this ordered HCRT probe. The generated kernel still owns
 * TaskInit and queue mutations; Java supplies virtual threads instead of PCs,
 * native stacks and MakeContext. Only explicitly registered code is callable.
 */
public final class HcrtDynamicSpawn {
    private static final long FS = 0xf0, GS = 0xf8;
    private static final MethodType BODY = MethodType.methodType(void.class, long.class);
    private static final ThreadLocal<HcrtDynamicSpawn> ACTIVE = new ThreadLocal<>();
    private static final AtomicLong NEXT_HANDLE = new AtomicLong(0x4a564d5300000001L);
    private static final MethodHandle INVOKE;

    static {
        try {
            INVOKE = MethodHandles.lookup().findVirtual(
                    HcrtDynamicSpawn.class, "invoke", BODY.insertParameterTypes(0, MethodHandle.class));
        } catch (ReflectiveOperationException e) {
            throw new ExceptionInInitializerError(e);
        }
    }

    private final HcrtTaskRuntime runtime;
    private final Class<?> guest;
    private final long adam, cpu, taskBytes, addToQueue;
    private long[] cpus, seth;
    private final Map<Long, MethodHandle> entries = new HashMap<>();
    private final List<Child> children = java.util.Collections.synchronizedList(new ArrayList<>());

    private static final class Child {
        final long task, parent, launcher;
        final boolean application, service;
        HcrtTaskRuntime.ChildBootstrap bootstrap;
        long stack;
        boolean inRunQueue, inChildQueue;

        Child(long task, long parent, long launcher, boolean application, boolean service) {
            this.task = task;
            this.parent = parent;
            this.launcher = launcher;
            this.application = application;
            this.service = service;
        }
    }

    private HcrtDynamicSpawn(HcrtTaskRuntime runtime) throws Throwable {
        this.runtime = runtime;
        guest = runtime.guest();
        adam = runtime.bootTask();
        cpu = TaskContext.load(1, GS);
        cpus = new long[] {cpu};
        seth = new long[] {adam};
        taskBytes = layout(0);
        addToQueue = layout(22);
    }

    static void verify(HcrtTaskRuntime runtime) throws Throwable {
        final var host = new HcrtDynamicSpawn(runtime);
        host.verifySuccess();
        host.verifyCancellation();
        host.verifyRootReturnsFirst();
    }

    /** Run a platform entry that can spawn one registered terminal task. */
    static void runManaged(HcrtTaskRuntime runtime, MethodHandle desktop, MethodHandle terminal)
            throws Throwable {
        if (!BODY.equals(desktop.type()) || !BODY.equals(terminal.type()))
            throw new IllegalArgumentException("Invalid guest terminal entry");
        var host = new HcrtDynamicSpawn(runtime);
        long handle = NEXT_HANDLE.getAndIncrement();
        host.entries.put(handle, terminal);
        host.run(desktop, handle, 1);
    }

    /** Run the manager and shell on CPU0, and join both plus one Seth per AP. */
    static void runManaged(HcrtTaskRuntime runtime, MethodHandle desktop, MethodHandle manager,
            MethodHandle shell, long[] cpus) throws Throwable {
        if (shell == null) {
            runManaged(runtime, desktop, manager);
            return;
        }
        if (!BODY.equals(desktop.type()) || !BODY.equals(manager.type()) || !BODY.equals(shell.type()))
            throw new IllegalArgumentException("Invalid guest desktop entry");
        var host = new HcrtDynamicSpawn(runtime);
        if (cpus.length == 0 || cpus[0] != host.cpu)
            throw new IllegalArgumentException("Invalid bootstrap CPU");
        host.cpus = cpus.clone();
        host.seth = new long[cpus.length];
        host.seth[0] = host.adam;
        long handle = NEXT_HANDLE.getAndIncrement();
        host.entries.put(handle, manager);
        host.shellTarget = NEXT_HANDLE.getAndIncrement();
        host.entries.put(host.shellTarget, shell);
        host.run(desktop, handle, cpus.length + 1);
    }

    private long shellTarget;

    static long shellTarget() {
        var active = ACTIVE.get();
        if (active == null || active.shellTarget == 0)
            throw new IllegalStateException("No guest shell entry");
        return active.shellTarget;
    }

    /** Exact 64-bit HolyC Spawn import signature. */
    public static long spawn(long target, long argument, long name, long requestedCpu, long parent,
            long stackSize, long flags) throws Throwable {
        var scope = ACTIVE.get();
        if (scope == null)
            throw new IllegalStateException("Spawn outside a scheduled HCRT task");
        return scope.spawnTask(target, argument, name, requestedCpu, parent, stackSize, flags);
    }

    private long spawnTask(long target, long argument, long name, long requestedCpu, long parent,
            long stackSize, long flags) throws Throwable {
        MethodHandle entry = entries.get(target);
        if (entry == null)
            throw new IllegalArgumentException("Unregistered JVM Spawn target");
        return spawnTask(
                target, entry, argument, name, requestedCpu, parent, stackSize, flags, null, false, false);
    }

    /** A private desktop session passed a linker-checked callback and hosted entry. */
    static long spawnApplication(long target, MethodHandle entry, GuestJobs.Job job, long argument, long name,
            long requestedCpu, long parent, long stackSize, long flags) throws Throwable {
        var host = ACTIVE.get();
        if (host == null || host.shellTarget == 0 || target == 0 || !BODY.equals(entry.type()))
            throw new IllegalArgumentException("Application Spawn needs a live JVM desktop and typed entry");
        return host.spawnTask(
                target, entry, argument, name, requestedCpu, parent, stackSize, flags, job, true, false);
    }

    /** Each AP owns its own circular task list anchored by a fresh Seth. */
    static long spawnCore(int lane, long target, MethodHandle entry) throws Throwable {
        var host = ACTIVE.get();
        if (host == null || TaskContext.load(0, FS) != host.adam || lane <= 0 || lane >= host.cpus.length
                || host.seth[lane] != 0 || !BODY.equals(entry.type()))
            throw new IllegalStateException("Invalid AP bootstrap");
        long task = host.spawnTask(
                target, entry, lane, 0, lane, host.adam, 0, host.addToQueue, null, false, true);
        if (task == 0)
            throw new OutOfMemoryError("Guest AP task");
        host.seth[lane] = task;
        return task;
    }

    /** Stop and reap only this application's linked child, after JVM unwinding. */
    static boolean stopApplication(long task, boolean wait) throws Throwable {
        return stopChild(task, wait, false);
    }

    /** The desktop owns this service even during a SettingsPush/Pop in another task. */
    static boolean stopService(long task) throws Throwable {
        return stopChild(task, true, true);
    }

    private static boolean stopChild(long task, boolean wait, boolean service) throws Throwable {
        var host = ACTIVE.get();
        if (host == null)
            throw new IllegalStateException("Application Kill needs a scheduled JVM desktop");
        long caller = TaskContext.load(0, FS);
        for (var child : List.copyOf(host.children)) {
            if (child.task != task || !child.application)
                continue;
            if (service != child.service)
                continue;
            if (!service && child.parent != caller && child.launcher != caller && caller != host.adam)
                throw new IllegalArgumentException("Application Kill requires its parent task or Adam");
            host.stopTree(child, wait);
            return true;
        }
        return false;
    }

    static void retireApplications(long launcher, boolean completedOnly) throws Throwable {
        var host = ACTIVE.get();
        if (host == null || TaskContext.load(0, FS) != launcher)
            throw new IllegalStateException("Expected the current scheduled task");
        for (var child : List.copyOf(host.children).reversed()) {
            if (child.application && !child.service && child.launcher == launcher
                    && (!completedOnly || !GuestScheduler.taskAlive(child.task)))
                host.stopTree(child, true);
        }
    }

    private void stopTree(Child child, boolean wait) throws Throwable {
        // Stop the creator before walking its descendants, so a suspended or
        // remote worker cannot enqueue another child while we retire its heap.
        GuestScheduler.stopTask(child.task, wait);
        if (!wait)
            return;
        for (var descendant : List.copyOf(children).reversed())
            if (descendant.application && (descendant.parent == child.task || descendant.launcher == child.task))
                stopTree(descendant, true);
        if (children.remove(child))
            reap(child);
    }

    private long spawnTask(long target, MethodHandle entry, long argument, long name, long requestedCpu,
            long parent, long stackSize, long flags, GuestJobs.Job job, boolean application, boolean core)
            throws Throwable {
        if (requestedCpu < -1 || requestedCpu >= GuestScheduler.cpuCount() || flags != addToQueue
                || stackSize < 0 || stackSize > 1L << 18)
            throw new IllegalArgumentException(
                    "JVM Spawn needs a live CPU, a runnable task and a bounded stack");
        int lane = requestedCpu < 0 ? GuestScheduler.cpuIndex() : (int) requestedCpu;
        long caller = TaskContext.load(0, FS);
        if (!core && seth[lane] == 0)
            throw new IllegalArgumentException("Missing guest target CPU");
        if (parent == 0)
            parent = adam;
        // The probe stops before Adam's later kernel initialization sets its
        // gs field. Current Gs is already bound by boot record 12.
        if (parent != adam && (parent != caller || inspect(parent, 12) != TaskContext.load(1, GS)))
            throw new IllegalArgumentException("JVM Spawn parent must be current task or Adam");
        long task = DataHeap.calloc(taskBytes, adam);
        if (task == 0)
            return 0;
        var child = new Child(task, parent, caller, application, application && job == null);
        boolean tracked = false;
        try {
            guest.getMethod("SchedulePrepare", long.class, long.class, long.class, long.class)
                    .invoke(null, task, parent, cpus[lane], argument);
            child.bootstrap = runtime.initializeChild(task, stackSize);
            child.stack = inspect(task, 10);
            if (child.stack == 0)
                throw new IllegalStateException("JVM Spawn could not allocate its stack");
            same(DataHeap.msize(child.stack), stackSize == 0 ? layout(16) : stackSize);
            guest.getMethod("ScheduleLink", long.class, long.class).invoke(null, task, parent);
            guest.getMethod("DynamicName", long.class, long.class, long.class, long.class)
                    .invoke(null, task, name, target, argument);
            long lock = (long) guest.getMethod("BreakLock", long.class).invoke(null, caller);
            try {
                guest.getMethod("TaskQueInsChild", long.class).invoke(null, task);
                child.inChildQueue = true;
                if (!core) {
                    long predecessor = lane == GuestScheduler.cpuIndex() ? caller : seth[lane];
                    guest.getMethod("TaskQueIns", long.class, long.class).invoke(null, task, predecessor);
                    child.inRunQueue = true;
                }
            } finally {
                if (lock != 0)
                    HcrtTaskRuntime.breakUnlock(caller);
            }
            children.add(child);
            tracked = true;
            GuestScheduler.spawn(new GuestScheduler.Entry(task, wrap(entry), argument), job, lane);
            return task;
        } catch (Throwable t) {
            if (tracked)
                children.remove(child);
            try {
                reap(child);
            } catch (Throwable cleanup) {
                t.addSuppressed(cleanup);
            }
            throw t;
        }
    }

    private void invoke(MethodHandle entry, long argument) throws Throwable {
        if (ACTIVE.get() != null)
            throw new IllegalStateException("Nested HCRT worker");
        ACTIVE.set(this);
        try {
            runtime.runOnWorker(entry, argument);
        } finally {
            ACTIVE.remove();
        }
    }

    private MethodHandle wrap(MethodHandle body) {
        return MethodHandles.insertArguments(INVOKE.bindTo(this), 0, body);
    }

    private MethodHandle body(String name) throws ReflectiveOperationException {
        return MethodHandles.publicLookup().findStatic(guest, name, BODY);
    }

    private long register(String name) throws ReflectiveOperationException {
        long handle = NEXT_HANDLE.getAndIncrement();
        entries.put(handle, body(name));
        return handle;
    }

    private long layout(long key) throws ReflectiveOperationException {
        return (long) guest.getMethod("Layout", long.class).invoke(null, key);
    }

    private long inspect(long task, long field) throws ReflectiveOperationException {
        return (long) guest.getMethod("ScheduleInspect", long.class, long.class).invoke(null, task, field);
    }

    private void reap(Child child) throws Throwable {
        try {
            if (child.inRunQueue)
                guest.getMethod("TaskQueRem", long.class).invoke(null, child.task);
            if (child.inChildQueue)
                guest.getMethod("ScheduleRemoveChild", long.class).invoke(null, child.task);
        } finally {
            try {
                if (child.bootstrap != null)
                    child.bootstrap.close();
            } finally {
                DataHeap.free(child.task);
            }
        }
        checkNotAllocated(child.stack);
        checkNotAllocated(child.task);
    }

    private static void checkNotAllocated(long address) {
        if (address == 0)
            return;
        try {
            DataHeap.msize(address);
            throw new AssertionError("Guest Spawn left a live stack or CTask");
        } catch (IllegalArgumentException expected) {
        }
    }

    private void run(String name, long argument, int expectedChildren) throws Throwable {
        run(body(name), argument, expectedChildren);
    }

    private void run(MethodHandle root, long argument, int expectedChildren) throws Throwable {
        long childSentinel = inspect(adam, 3);
        Throwable failure = null;
        try {
            GuestScheduler.run(runtime.data(), FS, GS, cpus,
                    List.of(new GuestScheduler.Entry(adam, wrap(root), argument)));
        } catch (Throwable t) {
            failure = t;
        }
        // Keep each parent alive until all possible descendants are joined.
        // Then retire from newest descendant outwards, including failed runs.
        long count = children.stream().filter(child -> !child.application).count();
        while (!children.isEmpty()) {
            try {
                reap(children.removeLast());
            } catch (Throwable t) {
                failure = combine(failure, t);
            }
        }
        entries.clear();
        try {
            same(count, expectedChildren);
            same(inspect(adam, 0), adam);
            same(inspect(adam, 1), adam);
            same(inspect(adam, 3), childSentinel);
            same(inspect(adam, 4), childSentinel);
            same(TaskContext.load(0, FS), adam);
            same(TaskContext.load(1, GS), cpu);
        } catch (Throwable t) {
            failure = combine(failure, t);
        }
        if (failure != null)
            throw failure;
    }

    private void verifySuccess() throws Throwable {
        long output = DataHeap.calloc(14 * 8L, adam);
        if (output == 0)
            throw new AssertionError("No dynamic test scratch");
        try {
            NativeMemory.store(output, register("DynamicChild"), 8);
            NativeMemory.store(output + 8, register("DynamicGrandchild"), 8);
            run("DynamicParent", output, 2);
            same(load(output, 5), 1);
            same(load(output, 7), 23);
            same(load(output, 10), 1);
            same(load(output, 11), 43);
            same(load(output, 13), 85);
            System.out.printf("task-spawn %d %d %d %d %d%n", load(output, 5), load(output, 7),
                    load(output, 10), load(output, 11), load(output, 13));
        } finally {
            DataHeap.free(output);
        }
    }

    private void verifyCancellation() throws Throwable {
        long output = DataHeap.calloc(14 * 8L, adam);
        if (output == 0)
            throw new AssertionError("No cancellation scratch");
        try {
            NativeMemory.store(output, register("CancelChild"), 8);
            try {
                run("CancelParent", output, 1);
                throw new AssertionError("Unregistered Spawn target accepted");
            } catch (IllegalArgumentException e) {
                if (!"Unregistered JVM Spawn target".equals(e.getMessage()) || e.getSuppressed().length != 0)
                    throw e;
            }
            if (load(output, 8) == 0)
                throw new AssertionError("Real child was not registered");
            same(load(output, 13), 0); // suspended parent was cancelled, not resumed
        } finally {
            DataHeap.free(output);
        }
    }

    private void verifyRootReturnsFirst() throws Throwable {
        long output = DataHeap.calloc(14 * 8L, adam);
        if (output == 0)
            throw new AssertionError("No detached test scratch");
        try {
            NativeMemory.store(output, register("DynamicGrandchild"), 8);
            run("DetachedParent", output, 1);
            same(load(output, 13), 1); // child had not started when parent returned
            same(load(output, 8), load(output, 9));
            same(load(output, 10), 1);
            same(load(output, 11), 43);
        } finally {
            DataHeap.free(output);
        }
    }

    private static Throwable combine(Throwable first, Throwable next) {
        if (first == null)
            return next;
        if (first != next)
            first.addSuppressed(next);
        return first;
    }

    private static long load(long output, int index) {
        return NativeMemory.load(output + 8L * index, 8);
    }

    private static void same(long have, long want) {
        if (have != want)
            throw new AssertionError(have + " != " + want);
    }
}
