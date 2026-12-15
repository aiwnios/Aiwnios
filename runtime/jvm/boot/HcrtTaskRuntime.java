package aiwnios.runtime;

import air.runtime.NativeMemory;
import air.runtime.TaskContext;
import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;

/** Java host for the ordered HCRT probe. The real startup record initializes
 * Adam, and an explicitly requested scheduling test can initialize a child. */
public final class HcrtTaskRuntime implements AutoCloseable {
    private static final ThreadLocal<HcrtTaskRuntime> active = new ThreadLocal<>();
    private final Arena globals = Arena.ofShared();
    private final DataHeap data;
    private final MemorySegment text, blkdev;
    private final long counts, task;
    private final Class<?> guest;
    private final HeapBootstrap heaps;
    private final GuestStrings strings;
    private final GuestStrings.ModuleSource module;
    private final MethodHandle body;
    private DataHeap.TaskBinding binding;
    private ChildBootstrap initializingChild;
    private int calls;
    private long adamData;

    private HcrtTaskRuntime(long task, long counts, Class<?> guest) throws Throwable {
        if (task == 0 || counts == 0 || TaskContext.load(0, 0xf0) != task)
            throw new IllegalStateException("Boot task and its actual TLS binding are required");
        this.task = task;
        this.counts = counts;
        this.guest = guest;
        data = DataHeap.currentOwner();
        body = MethodHandles.publicLookup().findStatic(
                guest, "TaskInit", MethodType.methodType(long.class, long.class, long.class));
        long textBytes = layout(1), blkdevBytes = layout(2);
        // KGlbls declares these as zeroed storage. No earlier IET_MAIN initializes them.
        text = globals.allocate(textBytes, 16);
        blkdev = globals.allocate(blkdevBytes, 16);
        heaps = new HeapBootstrap(data, task);
        strings = GuestStrings.enter(data);
        module = strings.registerModule(guest);
    }

    public static HcrtTaskRuntime enter(long task, long counts, Class<?> guest) throws Exception {
        if (active.get() != null)
            throw new IllegalStateException("Nested HCRT task binding");
        try {
            var next = new HcrtTaskRuntime(task, counts, guest);
            active.set(next);
            return next;
        } catch (Exception e) {
            throw e;
        } catch (Error e) {
            throw e;
        } catch (Throwable t) {
            throw new IllegalStateException("Can't bind generated TaskInit", t);
        }
    }

    private long layout(long key) throws Exception {
        return (long) guest.getMethod("Layout", long.class).invoke(null, key);
    }

    private static HcrtTaskRuntime current() {
        var scope = active.get();
        if (scope == null)
            throw new IllegalStateException("No HCRT task runtime");
        return scope;
    }

    public static long text() {
        return current().text.address();
    }

    public static MemorySegment blkdevSegment() {
        return current().blkdev;
    }

    public static long blkdev() {
        return current().blkdev.address();
    }

    public static long counts() {
        return current().counts;
    }

    /** TaskInit queries the current boot drive's border color. */
    public static long driveTextAttr(long letter) throws Exception {
        var s = current();
        if (letter != ':')
            throw new IllegalArgumentException("Expected the boot drive");
        int drive = Byte.toUnsignedInt(s.blkdev.get(ValueLayout.JAVA_BYTE, s.layout(5)));
        if (drive == 0)
            return 15; // Native DrvTextAttrGet: BLACK on WHITE before drive setup.
        if (drive >= 'C' && drive <= 'L' || drive >= 'T' && drive <= 'Z') {
            // Src/DskDrv.HC: BDT_VIRT uses GREEN and the letter selects BLACK/BLUE/RED.
            return 0x20 | switch (drive % 3) {
                case 0 -> 0;
                case 1 -> 1;
                default -> 4;
            };
        }
        throw new IllegalStateException("Only virtual boot drives are implemented");
    }

    public static long heapCtrlInit(long control, long task, long kind) {
        var scope = current();
        ChildBootstrap child = scope.initializingChild;
        if (child != null) {
            long result = child.heaps.heapCtrlInit(control, task, kind);
            if (kind == 0) {
                child.dataHandle = result;
                child.binding = scope.data.bindTask(task, result);
            }
            return result;
        }
        long result = scope.heaps.heapCtrlInit(control, task, kind);
        if (kind == 0) {
            scope.binding = scope.data.bindTask(task, result);
            scope.adamData = result;
        }
        return result;
    }

    /** Explicit JVM import of the actual native short relocation in record 615. */
    public static long taskInit(long task, long stack) throws Throwable {
        var scope = current();
        if (task != scope.task || stack != 0 || scope.calls++ != 0)
            throw new IllegalStateException("Wrong ordered HCRT task call");
        long result = (long) scope.body.invokeExact(task, stack);
        same(result, task);
        return result;
    }

    /** Single-host queue operation. Native pending Break delivery is not
     * emulated; fail closed if one is ever requested in the test. */
    public static long breakUnlock(long task) throws Exception {
        var scope = current();
        long self = TaskContext.load(0, 0xf0);
        if (task == 0)
            task = self;
        if (task != self)
            throw new IllegalStateException("Unlock requires the active JVM task");
        var area = scope.data.allocation(task);
        long off = scope.layout(7);
        var type = ValueLayout.JAVA_INT_UNALIGNED;
        int flags = area.get(type, off);
        int lock = Math.toIntExact(scope.layout(20)), pending = Math.toIntExact(scope.layout(21));
        if ((flags & (1 << pending)) != 0)
            throw new IllegalStateException("Pending native Break is unsupported");
        area.set(type, off, flags & ~(1 << lock));
        return (flags >>> lock) & 1;
    }

    public static void free(long pointer) {
        DataHeap.free(pointer);
    }

    static final class ChildBootstrap implements AutoCloseable {
        private final DataHeap owner;
        private final HeapBootstrap heaps;
        private long dataHandle;
        private DataHeap.TaskBinding binding;

        ChildBootstrap(DataHeap owner, long address) {
            this.owner = owner;
            heaps = new HeapBootstrap(owner, address);
        }

        @Override
        public void close() {
            try {
                if (binding != null)
                    binding.close();
                if (dataHandle != 0)
                    owner.retireHeap(dataHandle);
            } finally {
                heaps.close();
            }
        }
    }

    ChildBootstrap initializeChild(long child, long stack) throws Throwable {
        if (current() != this || calls != 1 || binding == null || initializingChild != null || child == task
                || TaskContext.load(0, 0xf0) == 0 || DataHeap.currentOwner() != data)
            throw new IllegalStateException("Initialize children from the active guest task");
        ChildBootstrap state = new ChildBootstrap(data, child);
        initializingChild = state;
        try {
            same((long) body.invokeExact(child, stack), child);
            if (state.binding == null)
                throw new AssertionError("Missing second task data heap");
            return state;
        } catch (Throwable t) {
            state.close();
            throw t;
        } finally {
            initializingChild = null;
        }
    }

    void runOnWorker(MethodHandle entry, long argument) throws Throwable {
        if (active.get() != null || DataHeap.currentOwner() != data)
            throw new IllegalStateException("Guest worker needs its own active task scope");
        active.set(this);
        try (var workerStrings = GuestStrings.enter(data);
                var workerModule = workerStrings.registerModule(guest)) {
            entry.invokeExact(argument);
        } finally {
            active.remove();
        }
    }

    public GuestDisplay createDisplay() {
        return new GuestDisplay(data, 4096);
    }

    public DataHeap.Scope enterAdamHeap() {
        return data.enter(adamData);
    }

    public GuestStrings stringScope() {
        return strings;
    }

    Class<?> guest() {
        return guest;
    }

    long bootTask() {
        return task;
    }

    public DataHeap data() {
        return data;
    }

    long runnableFlag() throws ReflectiveOperationException {
        return (long) guest.getMethod("Layout", long.class).invoke(null, 22L);
    }

    public void verify() throws Exception {
        if (current() != this || calls != 1 || binding == null)
            throw new AssertionError("Startup record did not execute TaskInit exactly once");
        long count = (long) guest.getMethod("TaskInspect", long.class).invoke(null, task);
        long expected = (long) guest.getMethod("ExpectedCount").invoke(null);
        same(count, expected);
        var t = data.allocation(task);
        var l = ValueLayout.JAVA_LONG_UNALIGNED;
        long stack = t.get(l, layout(8));
        long directory = t.get(l, layout(12));
        same(DataHeap.msize(stack), layout(16));
        same(t.get(l, layout(10)), -2);
        same(t.get(l, layout(11)), -2);
        same(t.get(ValueLayout.JAVA_BYTE, layout(9)), 15);
        same(t.get(l, layout(6)), NativeMemory.load(counts + layout(19), 8));
        if (!data.allocation(directory).getString(0).equals("/Home"))
            throw new AssertionError("Boot task has wrong working directory");
        System.out.printf(
                "TaskInit initialized the original boot task: %d state checks, %d stack bytes, /Home%n",
                count, DataHeap.msize(stack));
    }

    private static void same(long actual, long expected) {
        if (actual != expected)
            throw new AssertionError(actual + " != " + expected);
    }

    @Override
    public void close() {
        if (current() != this)
            throw new IllegalStateException("Wrong HCRT task scope");
        try {
            if (binding != null)
                binding.close();
            module.close();
            strings.close();
            heaps.close();
            globals.close();
        } finally {
            active.remove();
        }
    }
}
