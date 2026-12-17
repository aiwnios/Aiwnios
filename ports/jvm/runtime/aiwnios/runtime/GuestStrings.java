package aiwnios.runtime;

import air.runtime.ModuleBlobs;

import java.lang.foreign.MemorySegment;
import java.util.LinkedHashMap;
import java.util.Map;
import java.util.NavigableMap;
import java.util.Objects;
import java.util.TreeMap;

/**
 * Thread-scoped HolyC StrNew host. Reads only current DataHeap payloads and
 * explicitly registered bounded regions, and writes only new heap allocations.
 */
public final class GuestStrings implements AutoCloseable {
    private static final ThreadLocal<GuestStrings> CURRENT = new ThreadLocal<>();
    private final GuestStrings previous;
    private final DataHeap heap;
    private final NavigableMap<Long, Source> sources = new TreeMap<>(Long::compareUnsigned);
    private final Map<Class<?>, ModuleSource> modules = new LinkedHashMap<>();

    private GuestStrings(DataHeap heap) {
        this.heap = heap;
        previous = CURRENT.get();
    }

    /** Enter inside this heap's active DataHeap scope. Close in reverse order. */
    public static GuestStrings enter(DataHeap heap) {
        if (DataHeap.currentOwner() != heap)
            throw new IllegalStateException("Guest strings need the active Aiwnios data heap");
        var scope = new GuestStrings(heap);
        CURRENT.set(scope);
        return scope;
    }

    /**
     * Allow an externally owned native segment, e.g. a static string blob.
     * Keep it live and stable while calling StrNew. This does not take ownership.
     */
    public Source registerSource(MemorySegment segment) {
        checkActive();
        if (!segment.isNative() || !segment.scope().isAlive()
                || !segment.isAccessibleBy(Thread.currentThread()) || segment.address() == 0
                || segment.byteSize() == 0) {
            throw new IllegalArgumentException("Expected a live, bounded native source");
        }
        long first = segment.address();
        long last = first + segment.byteSize() - 1;
        if (Long.compareUnsigned(last, first) < 0)
            throw new IllegalArgumentException("Native source wraps address space");
        var lower = sources.floorEntry(first);
        var higher = sources.ceilingEntry(first);
        if ((lower != null
                    && Long.compareUnsigned(first - lower.getKey(), lower.getValue().segment.byteSize()) < 0)
                || (higher != null && Long.compareUnsigned(higher.getKey(), last) <= 0))
            throw new IllegalArgumentException("Overlapping native sources");
        var source = new Source(this, segment);
        sources.put(first, source);
        return source;
    }

    /** Allow embedded blobs owned by this exact Class, not all JVM modules. */
    public ModuleSource registerModule(Class<?> owner) {
        checkActive();
        Objects.requireNonNull(owner, "owner");
        var source = new ModuleSource(this);
        if (modules.putIfAbsent(owner, source) != null)
            throw new IllegalArgumentException("Module already registered");
        return source;
    }

    public static final class ModuleSource implements AutoCloseable {
        private final GuestStrings scope;

        private ModuleSource(GuestStrings scope) {
            this.scope = scope;
        }

        /** Revoke the class registration and its strong reference in this scope. */
        @Override
        public void close() {
            scope.checkActive();
            scope.modules.values().remove(this);
        }
    }

    public static final class Source implements AutoCloseable {
        private final GuestStrings owner;
        private final long address;
        private final MemorySegment segment;

        private Source(GuestStrings owner, MemorySegment segment) {
            this.owner = owner;
            this.address = segment.address();
            this.segment = segment.asReadOnly();
        }

        /** Revoke the source registration; the original owner manages its lifetime. */
        @Override
        public void close() {
            owner.checkActive();
            owner.sources.remove(address, this);
        }
    }

    /** HolyC StrNew carrier (JJ)J. NULL is copied as an allocated empty string. */
    public static long strNew(long source, long taskOrHeap) {
        GuestStrings scope = CURRENT.get();
        if (scope == null)
            throw new IllegalStateException("No active Aiwnios guest strings");
        scope.checkActive();
        var tail = source == 0 ? null : scope.sourceTail(source);
        long bytes = tail == null ? 1 : nulSize(tail);
        long result = DataHeap.calloc(bytes, taskOrHeap);
        if (result == 0 || tail == null)
            return result;
        try {
            DataHeap.View.copy(tail, 0, scope.heap.allocation(result), 0, bytes);
            return result;
        } catch (RuntimeException | Error failure) {
            DataHeap.free(result);
            throw failure;
        }
    }

    @Override
    public void close() {
        checkActive();
        sources.clear();
        modules.clear();
        if (previous == null)
            CURRENT.remove();
        else
            CURRENT.set(previous);
    }

    private void checkActive() {
        if (CURRENT.get() != this || DataHeap.currentOwner() != heap)
            throw new IllegalStateException("Inactive or wrong-thread Aiwnios guest strings");
    }

    private DataHeap.View sourceTail(long pointer) {
        var tail = heap.inputTail(pointer);
        if (tail != null)
            return tail;
        var entry = sources.floorEntry(pointer);
        if (entry != null) {
            MemorySegment segment = entry.getValue().segment;
            long offset = pointer - entry.getKey();
            if (Long.compareUnsigned(offset, segment.byteSize()) < 0) {
                if (!segment.scope().isAlive())
                    throw new IllegalArgumentException("Aiwnios string source has expired");
                return heap.view(segment.asSlice(offset));
            }
        }
        for (Class<?> owner : modules.keySet()) {
            byte[] copy = ModuleBlobs.readCString(owner, pointer);
            if (copy != null)
                return heap.view(MemorySegment.ofArray(copy));
        }
        throw new IllegalArgumentException("Unregistered Aiwnios string source");
    }

    private static long nulSize(DataHeap.View tail) {
        long end = tail.indexOfNul(0, tail.byteSize());
        if (end >= 0)
            return end + 1;
        throw new IllegalArgumentException("Aiwnios string source has no NUL in its registered extent");
    }
}
