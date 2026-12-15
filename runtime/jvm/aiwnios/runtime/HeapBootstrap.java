package aiwnios.runtime;

import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.util.Objects;

/**
 * The two x86-64 Linux HeapCtrlInit(NULL, task, flag) calls needed by guest
 * TaskInit. The code heap is a descriptor only, never an executable allocator.
 */
public final class HeapBootstrap implements AutoCloseable {
    // Verified against c/aiwn_mem.h and HeapCtrlInit in c/mem.c.
    private static final long TASK_BYTES_MIN = 2320, CTRL_BYTES = 1096;
    private static final long SIGNATURE = 8, CODE_HEAP = 12, MEM_TASK = 40;
    private static final long ARENAS = 56, ARENA_BYTES = 64, USED = 40, FREE_LIST = 56;
    private static final long MEM_BLOCKS = 1080;
    private static final int ARENA_COUNT = 16, HEAP_BUCKETS = 5;

    // Retained by this class for both descriptor lifetimes, as &new_nul is in C.
    private static final MemorySegment NIL = newSentinel();
    private final DataHeap data;
    private final MemorySegment task;
    private final Arena codeArena;
    private final Thread owner = Thread.currentThread();
    private MemorySegment dataControl;
    private MemorySegment codeControl;
    private boolean closed;

    /** Task must be the exact base of a live task allocation in this data host. */
    public HeapBootstrap(DataHeap data, long taskAddress) {
        this.data = Objects.requireNonNull(data, "data");
        String arch = System.getProperty("os.arch");
        if (!System.getProperty("os.name").equals("Linux")
                || !(arch.equals("amd64") || arch.equals("x86_64"))) {
            throw new UnsupportedOperationException("Heap bootstrap requires the x86-64 Linux layout");
        }
        task = data.allocation(taskAddress);
        if (task.byteSize() < TASK_BYTES_MIN) {
            throw new IllegalArgumentException("Expected a complete owned Aiwnios task allocation");
        }
        codeArena = data.allowsSharedTasks() ? Arena.ofShared() : Arena.ofConfined();
    }

    /**
     * Managed AIR import ABI JJJ:J after binding this instance. Creates one
     * data descriptor and one code descriptor per task. Never writes task fields.
     */
    public synchronized long heapCtrlInit(long control, long taskAddress, long kind) {
        checkOpen();
        if (control != 0 || taskAddress != task.address() || (kind != 0 && kind != 1)) {
            throw new IllegalArgumentException("Expected HeapCtrlInit(NULL, owned task, 0 or 1)");
        }

        MemorySegment descriptor;
        if (kind == 0) {
            if (dataControl != null)
                throw new IllegalStateException("Data heap already initialized");
            descriptor = data.control(data.registerHeap());
        } else {
            if (codeControl != null)
                throw new IllegalStateException("Code descriptor already initialized");
            descriptor = codeArena.allocate(CTRL_BYTES, Long.BYTES);
        }
        initialize(descriptor, taskAddress, kind);
        if (kind == 0)
            dataControl = descriptor;
        else
            codeControl = descriptor;
        return descriptor.address();
    }

    /** Read-only view for this host's descriptor; lifetime belongs to its owning arena. */
    public synchronized MemorySegment descriptor(long address) {
        checkOpen();
        if (dataControl != null && address == dataControl.address())
            return dataControl.asReadOnly();
        if (codeControl != null && address == codeControl.address())
            return codeControl.asReadOnly();
        throw new IllegalArgumentException("Unknown heap descriptor");
    }

    private void checkOwner() {
        if (Thread.currentThread() != owner || closed)
            throw new IllegalStateException("Inactive or wrong-thread Aiwnios heap bootstrap");
    }

    private void checkOpen() {
        checkOwner();
        if (!task.scope().isAlive())
            throw new IllegalStateException("Aiwnios task has been released");
    }

    /**
     * Release the code descriptor after the guest stops using it. For a shared
     * DataHeap this may be the scheduler coordinator, not the spawning worker.
     * The data host separately owns its data heap.
     */
    @Override
    public synchronized void close() {
        if (closed || (!data.allowsSharedTasks() && Thread.currentThread() != owner))
            throw new IllegalStateException("Inactive or wrong-thread Aiwnios heap bootstrap");
        codeArena.close();
        closed = true;
    }

    static MemorySegment sentinel() {
        return NIL.asReadOnly();
    }

    private static MemorySegment newSentinel() {
        MemorySegment sentinel = Arena.ofAuto().allocate(ValueLayout.JAVA_LONG);
        pointer(sentinel, 0, sentinel.address());
        return sentinel;
    }

    private static void pointer(MemorySegment segment, long offset, long address) {
        segment.set(ValueLayout.JAVA_LONG, offset, address);
    }

    private static void emptyQueue(MemorySegment descriptor, long offset) {
        long self = descriptor.address() + offset;
        pointer(descriptor, offset, self);
        pointer(descriptor, offset + Long.BYTES, self);
    }

    private static void initialize(MemorySegment descriptor, long taskAddress, long kind) {
        descriptor.set(ValueLayout.JAVA_INT, SIGNATURE, 'H');
        descriptor.set(ValueLayout.JAVA_INT, CODE_HEAP, (int) kind);
        pointer(descriptor, MEM_TASK, taskAddress);
        for (int i = 0; i < ARENA_COUNT; ++i) {
            long arena = ARENAS + i * ARENA_BYTES;
            for (int j = 0; j < HEAP_BUCKETS; ++j) {
                pointer(descriptor, arena + (long) j * Long.BYTES, NIL.address());
            }
            emptyQueue(descriptor, arena + USED);
            pointer(descriptor, arena + FREE_LIST, NIL.address());
        }
        emptyQueue(descriptor, MEM_BLOCKS);
    }
}
