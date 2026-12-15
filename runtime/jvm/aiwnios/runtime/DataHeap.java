package aiwnios.runtime;

import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.util.HashMap;
import java.util.Map;
import java.util.NavigableMap;
import java.util.TreeMap;

/**
 * Bounded data-allocation host for trusted Aiwnios bytecode. Models
 * ordinary 64-bit CMemUnused blocks without the native allocator's page or
 * arena machinery. Heap pointers must belong to this explicit host context.
 */
public final class DataHeap implements AutoCloseable {
    private static final long HEADER = 56, ALIGNED_HEADER = 64;
    private static final long SIZE = 48, HEAP = 16;
    private static final long CTRL_BYTES = 1096, CTRL_SIGNATURE = 8, CTRL_USED = 32;
    private static final long SMALL_TOTAL = 1024;
    // The guest CTask in Src/KernelA.HH is not the native CTask in aiwn_mem.h.
    private static final long TASK_SIGNATURE = 8, TASK_DATA_HEAP = 40;
    private static final long TASK_PREFIX = TASK_DATA_HEAP + Long.BYTES;
    private static final ThreadLocal<Scope> current = new ThreadLocal<>();
    private final boolean shared;
    private final Map<Long, Heap> heaps = new HashMap<>();
    private final NavigableMap<Long, Block> blocks = new TreeMap<>(Long::compareUnsigned);
    private final Map<Long, TaskBinding> tasks = new HashMap<>();
    private final Thread owner = Thread.currentThread();
    private final long limit;
    private long committed;
    private int scopes;
    private boolean closed;

    private static final class Heap {
        final Arena arena;
        final MemorySegment control;
        long used;
        int scopes;

        Heap(Arena arena, MemorySegment control) {
            this.arena = arena;
            this.control = control;
        }

        void account(long difference) {
            used += difference;
            control.set(ValueLayout.JAVA_LONG, CTRL_USED, used);
        }
    }

    private record Block(Arena arena, MemorySegment payload, Heap heap, long total) {}

    /** Bound live allocation memory, including alignment and heap handles. */
    public DataHeap(long maxBytes) {
        this(maxBytes, false);
    }

    /**
     * Allow explicitly scoped guest tasks on multiple Java threads. Allocator
     * operations are serialized; the guest scheduler must separately coordinate
     * reads/writes through escaped raw addresses. Only the creating thread may
     * close this heap, after all guest scopes have left.
     */
    public static DataHeap shared(long maxBytes) {
        return new DataHeap(maxBytes, true);
    }

    private DataHeap(long maxBytes, boolean shared) {
        if (maxBytes < CTRL_BYTES) throw new IllegalArgumentException("Data-heap budget is too small");
        this.shared = shared;
        limit = maxBytes;
    }

    boolean allowsSharedTasks() { return shared; }

    private Arena arena() {
        return shared ? Arena.ofShared() : Arena.ofConfined();
    }

    /** Create and register an Aiwnios data-heap handle in this context. */
    public synchronized long registerHeap() {
        checkOpen();
        if (limit - committed < CTRL_BYTES) throw new IllegalStateException("Data-heap budget exhausted");
        Arena arena = arena();
        try {
            MemorySegment control = arena.allocate(CTRL_BYTES, 16);
            control.set(ValueLayout.JAVA_INT, CTRL_SIGNATURE, 'H');
            heaps.put(control.address(), new Heap(arena, control));
            committed += CTRL_BYTES;
            return control.address();
        } catch (RuntimeException | Error failure) {
            arena.close();
            throw failure;
        }
    }

    /**
     * Retire a heap after its guest has stopped and unbound its task. Releases
     * only allocations charged to that heap. The scheduler must already have
     * quiesced anyone with its escaped raw addresses.
     */
    public synchronized void retireHeap(long handle) {
        checkOpen();
        Heap heap = heaps.get(handle);
        if (heap == null) throw new IllegalArgumentException("Unregistered Aiwnios data heap");
        if (heap.scopes != 0)
            throw new IllegalStateException("Data heap still has active scopes");
        for (TaskBinding binding : tasks.values())
            if (binding.heap == heap)
                throw new IllegalStateException("Data heap still has a registered task");
        var it = blocks.entrySet().iterator();
        while (it.hasNext()) {
            var entry = it.next();
            Block block = entry.getValue();
            if (block.heap != heap) continue;
            // Do not reclaim another still-bound task allocated in this heap.
            if (tasks.containsKey(entry.getKey()))
                throw new IllegalStateException("Data heap still owns a registered task allocation");
        }
        it = blocks.entrySet().iterator();
        while (it.hasNext()) {
            Block block = it.next().getValue();
            if (block.heap != heap) continue;
            block.arena.close();
            it.remove();
            heap.account(-block.total);
            committed -= block.total + ALIGNED_HEADER - HEADER;
        }
        heap.arena.close();
        heaps.remove(handle);
        committed -= CTRL_BYTES;
    }

    // Checked segment for the same-package bootstrap host, never a reinterpretation.
    synchronized MemorySegment control(long handle) {
        checkOpen();
        Heap heap = heaps.get(handle);
        if (heap == null) throw new IllegalArgumentException("Unregistered Aiwnios data heap");
        return heap.control;
    }

    // Checked payload extent for bootstrap setup. Its arena closes on Free.
    synchronized MemorySegment allocation(long pointer) {
        checkOpen();
        return lookup(pointer).payload;
    }

    // Checked remaining extent for an interior pointer. No allocator prefix
    // or unused capacity from a size class is part of the readable payload.
    synchronized MemorySegment allocationTail(long pointer) {
        checkOpen();
        var entry = blocks.floorEntry(pointer);
        if (entry == null) return null;
        MemorySegment payload = entry.getValue().payload;
        long offset = pointer - entry.getKey();
        if (Long.compareUnsigned(offset, payload.byteSize()) >= 0) return null;
        return payload.asSlice(offset);
    }

    static DataHeap currentOwner() { return active().owner; }

    /** Establish the registered heap of this initialized, live CTask. */
    public synchronized Scope enterTask(long task) {
        checkOpen();
        return enter(boundTaskHeap(task).control.address());
    }

    /**
     * Allow the ordinary CTask* route for a live guest allocation in this
     * owner. The guest must separately set CTask.data_heap to the same
     * registered handle before allocating through that task. Does not
     * initialize a task, touch code_heap, or make it the default task.
     */
    public synchronized TaskBinding bindTask(long task, long heapHandle) {
        checkOpen();
        Heap heap = heaps.get(heapHandle);
        if (heap == null) throw new IllegalArgumentException("Unregistered Aiwnios task data heap");
        MemorySegment guest = allocation(task);
        if (guest.byteSize() < TASK_PREFIX)
            throw new IllegalArgumentException("Aiwnios task has no data_heap field");
        TaskBinding binding = new TaskBinding(this, task, heap, guest);
        if (tasks.putIfAbsent(task, binding) != null)
            throw new IllegalArgumentException("Aiwnios task already has a data-heap binding");
        return binding;
    }

    /** Unbind before reassigning the task heap; freeing the task also unbinds it. */
    public static final class TaskBinding implements AutoCloseable {
        private final DataHeap owner;
        private final long address;
        private final Heap heap;
        private final MemorySegment guest;

        private TaskBinding(DataHeap owner, long address, Heap heap, MemorySegment guest) {
            this.owner = owner;
            this.address = address;
            this.heap = heap;
            this.guest = guest;
        }

        @Override public void close() {
            synchronized (owner) {
                if (!owner.shared && Thread.currentThread() != owner.owner)
                    throw new IllegalStateException("Aiwnios task must unbind on its owner thread");
                owner.tasks.remove(address, this);
            }
        }
    }

    /** Establish the registered heap that native t=0 would get from Fs. */
    public synchronized Scope enter(long defaultHeap) {
        checkOpen();
        Heap heap = heaps.get(defaultHeap);
        if (heap == null) throw new IllegalArgumentException("Unregistered default data heap");
        Scope scope = new Scope(this, defaultHeap, current.get());
        current.set(scope);
        ++heap.scopes;
        ++scopes;
        return scope;
    }

    private void checkOpen() {
        if (closed || (!shared && Thread.currentThread() != owner))
            throw new IllegalStateException("Inactive or wrong-thread Aiwnios data heap");
    }

    public static final class Scope implements AutoCloseable {
        private final DataHeap owner;
        private final long defaultHeap;
        private final Scope previous;

        private Scope(DataHeap owner, long defaultHeap, Scope previous) {
            this.owner = owner;
            this.defaultHeap = defaultHeap;
            this.previous = previous;
        }

        @Override public void close() {
            if (current.get() != this) throw new IllegalStateException("Data-heap scopes must close in reverse order");
            if (previous == null) current.remove();
            else current.set(previous);
            synchronized (owner) {
                --owner.heaps.get(defaultHeap).scopes;
                --owner.scopes;
            }
        }
    }

    private static Scope active() {
        Scope scope = current.get();
        if (scope == null) throw new IllegalStateException("No active Aiwnios data heap");
        return scope;
    }

    private Heap selectHeap(long selector) {
        Heap heap = heaps.get(selector);
        return heap != null ? heap : boundTaskHeap(selector);
    }

    private Heap boundTaskHeap(long task) {
        TaskBinding binding = tasks.get(task);
        if (binding == null)
            throw new IllegalArgumentException("Unregistered Aiwnios data heap or task");
        if (binding.guest.get(ValueLayout.JAVA_BYTE, TASK_SIGNATURE) == 'H' ||
            binding.guest.get(ValueLayout.JAVA_LONG, TASK_DATA_HEAP) != binding.heap.control.address())
            throw new IllegalStateException("Guest Aiwnios task does not point to its registered data heap");
        return binding.heap;
    }

    private synchronized long allocate(long bytes, long selector) {
        checkOpen();
        Heap heap = selectHeap(selector);
        if (bytes < 0) throw new IllegalArgumentException("Negative Aiwnios allocation size");
        if (bytes > Long.MAX_VALUE - ALIGNED_HEADER) return 0;
        long total = bytes + HEADER;
        if (total <= SMALL_TOTAL) total = Long.highestOneBit(total - 1) << 1;
        long reserved = total + ALIGNED_HEADER - HEADER;
        if (reserved > limit - committed) return 0;

        Arena arena = arena();
        long ptr = 0;
        try {
            // FFM freshly initializes the storage to zero. CAlloc requires
            // exactly the requested span be zero; MAlloc and tail bytes are
            // unspecified. Keep the payload 16-byte aligned, prefix contiguous.
            MemorySegment raw = arena.allocate(reserved, 16);
            MemorySegment header = raw.asSlice(ALIGNED_HEADER - HEADER, HEADER);
            header.set(ValueLayout.JAVA_LONG, HEAP, heap.control.address());
            header.set(ValueLayout.JAVA_LONG, SIZE, total);
            ptr = raw.address() + ALIGNED_HEADER;
            blocks.put(ptr, new Block(arena, raw.asSlice(ALIGNED_HEADER, bytes), heap, total));
            heap.account(total);
            committed += reserved;
            return ptr;
        } catch (OutOfMemoryError e) {
            if (ptr != 0) blocks.remove(ptr);
            arena.close();
            return 0;
        }
    }

    public static long malloc(long bytes, long heapOrTask) {
        if (bytes == 0) return 0;
        Scope scope = active();
        return scope.owner.allocate(bytes, heapOrTask == 0 ? scope.defaultHeap : heapOrTask);
    }

    public static long calloc(long bytes, long heapOrTask) {
        return malloc(bytes, heapOrTask); // MemorySegment allocations are zeroed.
    }

    private Block lookup(long ptr) {
        Block block = blocks.get(ptr);
        if (block == null) throw new IllegalArgumentException("Not a live allocation base in this Aiwnios data heap");
        return block;
    }

    public static long msize(long ptr) {
        return ptr == 0 ? 0 : active().owner.sizeOf(ptr);
    }

    private synchronized long sizeOf(long ptr) {
        checkOpen();
        return lookup(ptr).total - HEADER;
    }

    /** Native Free returns no value; zero is the ignored JVM long carrier. */
    public static long free(long ptr) {
        if (ptr != 0) active().owner.release(ptr);
        return 0;
    }

    private synchronized void release(long ptr) {
        checkOpen();
        Block block = lookup(ptr);
        block.arena.close();
        tasks.remove(ptr);
        blocks.remove(ptr);
        block.heap.account(-block.total);
        committed -= block.total + ALIGNED_HEADER - HEADER;
    }

    /** Release all live data blocks, then all registered control handles. */
    @Override public synchronized void close() {
        checkOpen();
        if (Thread.currentThread() != owner)
            throw new IllegalStateException("Only the data-heap owner may close it");
        if (scopes != 0) throw new IllegalStateException("Close active data-heap scopes first");
        tasks.clear();
        for (Block block : blocks.values()) block.arena.close();
        for (Heap heap : heaps.values()) heap.arena.close();
        blocks.clear();
        heaps.clear();
        closed = true;
    }
}
