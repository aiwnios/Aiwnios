package aiwnios.runtime;

import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.util.ArrayList;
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
    public static final ValueLayout.OfShort LE_SHORT =
            ValueLayout.JAVA_SHORT_UNALIGNED.withOrder(java.nio.ByteOrder.LITTLE_ENDIAN);
    public static final ValueLayout.OfInt LE_INT =
            ValueLayout.JAVA_INT_UNALIGNED.withOrder(java.nio.ByteOrder.LITTLE_ENDIAN);
    public static final ValueLayout.OfLong LE_LONG =
            ValueLayout.JAVA_LONG_UNALIGNED.withOrder(java.nio.ByteOrder.LITTLE_ENDIAN);
    private static final ValueLayout.OfInt LE_INT_ALIGNED =
            ValueLayout.JAVA_INT.withOrder(java.nio.ByteOrder.LITTLE_ENDIAN);
    private static final ValueLayout.OfLong LE_LONG_ALIGNED =
            ValueLayout.JAVA_LONG.withOrder(java.nio.ByteOrder.LITTLE_ENDIAN);
    private static final long HEADER = 56, ALIGNED_HEADER = 64;
    private static final long SIZE = 48, HEAP = 16;
    private static final long CTRL_BYTES = 1096, CTRL_SIGNATURE = 8, CTRL_USED = 32;
    private static final long SMALL_TOTAL = 1024;
    // The guest CTask in Src/KernelA.HH is not the native CTask in aiwn_mem.h.
    private static final long TASK_SIGNATURE = 8, TASK_DATA_HEAP = 40;
    private static final long TASK_PREFIX = TASK_DATA_HEAP + Long.BYTES;
    private static final ThreadLocal<Scope> current = new ThreadLocal<>();
    static volatile long jiffiesAddress;
    static volatile java.util.function.LongSupplier jiffiesClock;
    private final boolean shared;
    private final Map<Long, Heap> heaps = new HashMap<>();
    private long lastHeapAddress;
    private Heap lastHeap;
    private final BlockIndex blocks = new BlockIndex();
    // Field-heavy loops repeatedly visit the same few live payloads.
    // Avoid a directory lookup without weakening the exact extent
    // check. Cached entries share the allocator lock and lifetime.
    private final Block[] recent = new Block[8];
    private int nextRecent;
    private final NavigableMap<Long, StaticRead> readOnly = new TreeMap<>(Long::compareUnsigned);
    private final NavigableMap<Long, MemorySegment> writableScalars = new TreeMap<>(Long::compareUnsigned);
    // Removing a reader or inserting a higher-priority mapping revokes
    // previously linked static reads. Ordinary writes don't invalidate them.
    private long readerEpoch;
    private final Map<Long, TaskBinding> tasks = new HashMap<>();
    private final Thread owner = Thread.currentThread();
    private final long limit;
    // Physical budget: charge an entire page (including its empty slots) once.
    // The guest CTRL_USED field still counts just the live size classes.
    private long committed;
    private Arena literalArena;

    // One bit per free slot, one FFM scope per page. Only pages with spare
    // slots are linked; full pages are reachable through their live blocks.
    private static final int SLOTS = Long.SIZE;

    private static final class Page {
        final Arena arena;
        final MemorySegment cells;
        final int index;
        final long stride;
        long available = -1;
        Page prev, next;

        Page(int index, long stride) {
            this.index = index;
            this.stride = stride;
            arena = Arena.ofShared();
            try {
                cells = arena.allocate(SLOTS * stride, 16);
            } catch (RuntimeException | Error failure) {
                arena.close();
                throw failure;
            }
        }

        void link(Heap heap) {
            next = heap.pages[index];
            if (next != null)
                next.prev = this;
            heap.pages[index] = this;
        }

        void unlink(Heap heap) {
            if (prev == null)
                heap.pages[index] = next;
            else
                prev.next = next;
            if (next != null)
                next.prev = prev;
            prev = next = null;
        }
    }

    private Page page(Heap heap, long total) {
        int index = Long.numberOfTrailingZeros(total) - 6; // classes 64 through 1024
        if (heap.pages[index] != null)
            return heap.pages[index];
        // The aligned prefix adds eight bytes; round the next slot up to 16.
        long stride = total + 16;
        if (SLOTS * stride > (limit - committed) / 2)
            return null;
        try {
            return new Page(index, stride);
        } catch (OutOfMemoryError unavailable) {
            return null; // Still allow the exact-size request to succeed.
        }
    }

    // A cached scratch slot still counts against the physical budget.
    // Reclaim this thread's idle slots before denying a request.
    private boolean fits(long bytes) {
        if (bytes <= limit - committed)
            return true;
        for (Scope scope = current.get(); scope != null; scope = scope.previous) {
            if (scope.owner == this)
                scope.dropScratch();
            if (bytes <= limit - committed)
                return true;
        }
        return false;
    }

    private void retire(Block block) {
        Page page = block.page;
        if (page == null) {
            block.arena.close();
            committed -= block.total + ALIGNED_HEADER - HEADER;
        } else {
            long slot = (block.payload.address() - page.cells.address() - ALIGNED_HEADER) / page.stride;
            long after = page.available | (1L << slot);
            if (after == -1) {
                page.arena.close();
                page.unlink(block.heap);
                committed -= page.cells.byteSize();
            } else if (page.available == 0)
                page.link(block.heap);
            page.available = after;
        }
        block.live = false;
    }

    private int scopes;
    private boolean closed;

    private static final class Heap {
        final Arena arena;
        final MemorySegment control;
        final Page[] pages = new Page[5];
        long used;
        int scopes;

        Heap(Arena arena, MemorySegment control) {
            this.arena = arena;
            this.control = control;
        }

        void account(long difference) {
            used += difference;
            control.set(LE_LONG_ALIGNED, CTRL_USED, used);
        }
    }

    // A scratch borrower gets bounded word access, never the underlying
    // segment; nested callbacks may still request a normal raw export.
    interface Scratch {
        long address();
        long get(int offset);
        void put(int offset, long value);
    }

    // Ordinary blocks are either shared or guarded by checkOpen(). A frame
    // always has its own confined arena, even in a shared heap.
    private static final class Block implements Scratch {
        final Arena arena;
        final MemorySegment raw;
        final MemorySegment payload;
        final Heap heap;
        final long total;
        final Thread frameOwner;
        final Page page;
        boolean live = true;
        boolean reusable;
        boolean viewed;
        int jobPins;
        boolean privateJob, jobDeleted, autoJob, taskDetached, taskBound;
        boolean guestObject;

        Block(Arena arena, MemorySegment raw, MemorySegment payload, Heap heap, long total,
                Thread frameOwner, Page page) {
            this.arena = arena;
            this.raw = raw;
            this.payload = payload;
            this.heap = heap;
            this.total = total;
            this.frameOwner = frameOwner;
            this.page = page;
        }

        private MemorySegment scratch() {
            if (!live || frameOwner != Thread.currentThread()
                    || active().defaultHeap != heap.control.address())
                throw new IllegalStateException("Inactive or foreign scratch frame");
            return payload;
        }

        public long address() {
            return scratch().address();
        }

        public long get(int offset) {
            return scratch().get(LE_LONG_ALIGNED, offset);
        }

        public void put(int offset, long value) {
            scratch().set(LE_LONG_ALIGNED, offset, value);
        }

        MemorySegment export() {
            if (page != null)
                throw new IllegalArgumentException("Use a checked view for a guest allocation");
            // An escaped segment must die with the allocation. Views use
            // the allocation token instead and cannot prolong this lease.
            reusable = false;
            return payload;
        }

        boolean accessible() {
            return !privateJob && (frameOwner == null || frameOwner == Thread.currentThread());
        }

        boolean contains(long ptr) {
            return Long.compareUnsigned(ptr - payload.address(), payload.byteSize()) < 0;
        }
    }

    // All raw allocations (including spilled zero-length frames) reserve
    // ALIGNED_HEADER bytes before the payload. Packed slots reserve at least
    // that much too. Thus no 64-byte cell can contain two starts, or even
    // the end of one payload and the start of the next. Identifying a block
    // does not extend the allocation lifetime or grant access to confined frames.
    private static final class BlockIndex {
        private static final int CELL = 6, SHIFT = CELL + 6; // 64 cells per 4 KiB

        // Primitive page numbers avoid allocating a boxed Long on a lookup.
        private static final class Leaf {
            final long number;
            Leaf next;
            long starts;
            Block[] cells;
            Block carry; // At most one allocation begins on an earlier page.

            Leaf(long number, Leaf next) {
                this.number = number;
                this.next = next;
            }
        }

        private Leaf[] pages = new Leaf[16];
        private int size;

        private int bucket(long number) {
            int hash = Long.hashCode(number);
            return (hash ^ (hash >>> 16)) & (pages.length - 1);
        }

        private Leaf find(long number) {
            for (Leaf p = pages[bucket(number)]; p != null; p = p.next)
                if (p.number == number)
                    return p;
            return null;
        }

        private Leaf ensure(long number) {
            Leaf page = find(number);
            if (page != null)
                return page;
            if (size == pages.length) {
                Leaf[] old = pages;
                pages = new Leaf[Math.multiplyExact(old.length, 2)];
                for (Leaf head : old) {
                    for (Leaf p = head; p != null;) {
                        Leaf next = p.next;
                        int i = bucket(p.number);
                        p.next = pages[i];
                        pages[i] = p;
                        p = next;
                    }
                }
            }
            int i = bucket(number);
            pages[i] = new Leaf(number, pages[i]);
            size++;
            return pages[i];
        }

        private void prune(Leaf page) {
            if (page.starts != 0 || page.carry != null)
                return;
            int i = bucket(page.number);
            if (pages[i] == page)
                pages[i] = page.next;
            else {
                Leaf p = pages[i];
                while (p.next != page)
                    p = p.next;
                p.next = page.next;
            }
            size--;
        }

        private static int cell(long pointer) {
            return (int) (pointer >>> CELL) & 63;
        }

        Block containing(long pointer) {
            Leaf page = find(pointer >>> SHIFT);
            if (page == null)
                return null;
            long candidates = page.starts & (-1L >>> (63 - cell(pointer)));
            Block block =
                    candidates == 0 ? page.carry : page.cells[63 - Long.numberOfLeadingZeros(candidates)];
            return block != null && block.contains(pointer) ? block : null;
        }

        Block get(long base) {
            Leaf page = find(base >>> SHIFT);
            if (page == null || page.cells == null)
                return null;
            Block block = page.cells[cell(base)];
            return block != null && block.payload.address() == base ? block : null;
        }

        private static long last(Block block) {
            long base = block.payload.address();
            long end = base + Math.max(0, block.payload.byteSize() - 1);
            if (Long.compareUnsigned(end, base) < 0)
                throw new IllegalStateException("Guest allocation wraps the address space");
            return end >>> SHIFT;
        }

        void put(Block block) {
            long base = block.payload.address(), key = base >>> SHIFT, end = last(block);
            int slot = cell(base);
            Leaf head = ensure(key);
            if (head.cells == null)
                head.cells = new Block[64];
            Block old = head.cells[slot];
            // Only the queue may replace an expired identity in-place.
            if (old != null && (old.live || old.payload != block.payload))
                throw new IllegalStateException("Overlapping guest allocation");
            head.cells[slot] = block;
            head.starts |= 1L << slot;
            try {
                for (long p = key + 1; p <= end; p++)
                    ensure(p).carry = block;
            } catch (OutOfMemoryError failure) {
                remove(base);
                throw failure;
            }
        }

        void remove(long base) {
            long key = base >>> SHIFT;
            Leaf head = find(key);
            int slot = cell(base);
            if (head == null || head.cells == null)
                return;
            Block block = head.cells[slot];
            if (block == null || block.payload.address() != base)
                return;
            head.cells[slot] = null;
            head.starts &= ~(1L << slot);
            prune(head);
            long end = last(block);
            for (long p = key + 1; p <= end; p++) {
                Leaf tail = find(p);
                if (tail == null || tail.carry != block)
                    break;
                tail.carry = null;
                prune(tail);
            }
        }

        void clear() {
            java.util.Arrays.fill(pages, null);
            size = 0;
        }

        void forEach(java.util.function.Consumer<Block> visitor) {
            for (Leaf head : pages)
                for (Leaf page = head; page != null; page = page.next)
                    for (long bits = page.starts; bits != 0; bits &= bits - 1)
                        visitor.accept(page.cells[Long.numberOfTrailingZeros(bits)]);
        }

        // Retirement invalidates blocks under the heap monitor. Drop each
        // start and every carried reference, without revisiting the payload.
        void purgeRetired() {
            for (Leaf head : pages)
                for (Leaf page = head; page != null; page = page.next) {
                    if (page.carry != null && !page.carry.live)
                        page.carry = null;
                    for (long bits = page.starts; bits != 0; bits &= bits - 1) {
                        int slot = Long.numberOfTrailingZeros(bits);
                        if (page.cells[slot].live)
                            continue;
                        page.cells[slot] = null;
                        page.starts &= ~(1L << slot);
                    }
                    prune(page);
                }
        }
    }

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
        if (maxBytes < CTRL_BYTES)
            throw new IllegalArgumentException("Data-heap budget is too small");
        this.shared = shared;
        limit = maxBytes;
    }

    boolean allowsSharedTasks() {
        return shared;
    }

    private Arena arena() {
        return shared ? Arena.ofShared() : Arena.ofConfined();
    }

    /** Create and register an Aiwnios data-heap handle in this context. */
    public synchronized long registerHeap() {
        checkOpen();
        if (!fits(CTRL_BYTES))
            throw new IllegalStateException("Data-heap budget exhausted");
        Arena arena = arena();
        try {
            MemorySegment control = arena.allocate(CTRL_BYTES, 16);
            control.set(LE_INT_ALIGNED, CTRL_SIGNATURE, 'H');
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
        if (heap == null)
            throw new IllegalArgumentException("Unregistered Aiwnios data heap");
        if (heap.scopes != 0)
            throw new IllegalStateException("Data heap still has active scopes");
        for (TaskBinding binding : tasks.values())
            if (binding.heap == heap)
                throw new IllegalStateException("Data heap still has a registered task");
        blocks.forEach(block -> {
            if (block.heap != heap)
                return;
            if (block.jobPins != 0)
                throw new IllegalStateException("Data heap still has queued payloads");
            // Do not reclaim another still-bound task allocated in this heap.
            if (tasks.containsKey(block.payload.address()))
                throw new IllegalStateException("Data heap still owns a registered task allocation");
        });
        java.util.Arrays.fill(recent, null);
        try {
            blocks.forEach(block -> {
                if (block.heap != heap)
                    return;
                retire(block);
                heap.account(-block.total);
            });
        } finally {
            blocks.purgeRetired();
        }
        heap.arena.close();
        heaps.remove(handle);
        if (lastHeap == heap)
            lastHeap = null;
        committed -= CTRL_BYTES;
    }

    // Checked segment for the same-package bootstrap host, never a reinterpretation.
    synchronized MemorySegment control(long handle) {
        checkOpen();
        Heap heap = heaps.get(handle);
        if (heap == null)
            throw new IllegalArgumentException("Unregistered Aiwnios data heap");
        return heap.control;
    }

    // Checked payload extent for bootstrap setup. Its arena closes on Free.
    MemorySegment allocation(long pointer) {
        var local = findLocalFrame(pointer, true);
        if (local != null)
            return local.export();
        synchronized (this) {
            checkOpen();
            return indexedBase(pointer).export();
        }
    }

    // Checked remaining extent for an interior pointer. No allocator prefix
    // or unused capacity from a size class is part of the readable payload.
    synchronized MemorySegment allocationTail(long pointer) {
        var block = containingBlock(pointer);
        if (block == null)
            return null;
        var payload = block.export();
        long offset = pointer - payload.address();
        return offset == 0 ? payload : payload.asSlice(offset);
    }

    /** No MemorySegment from a page leaves this wrapper. Every alias, even a
     * sliced one, retains the original allocation identity. Serialize each
     * access with Free and reject a retired slot even if its address is reused. */
    static final class View {
        private final DataHeap owner;
        private final Block token;
        private final MemorySegment bytes;

        private View(DataHeap owner, Block token, MemorySegment bytes) {
            this.owner = owner;
            this.token = token;
            this.bytes = bytes;
            if (token != null)
                token.viewed = true;
        }

        private MemorySegment checked() {
            if (token != null && !token.live)
                throw new IllegalStateException("Expired or foreign guest allocation");
            return bytes;
        }

        boolean sameAllocation(View other) {
            return token != null && owner == other.owner && token == other.token;
        }

        long byteSize() {
            return bytes.byteSize();
        }

        long address() {
            synchronized (owner) {
                return checked().address();
            }
        }

        View asSlice(long start, long size) {
            synchronized (owner) {
                return new View(owner, token, checked().asSlice(start, size));
            }
        }

        byte get(ValueLayout.OfByte kind, long at) {
            synchronized (owner) {
                return checked().get(kind, at);
            }
        }

        short get(ValueLayout.OfShort kind, long at) {
            synchronized (owner) {
                return checked().get(kind, at);
            }
        }

        int get(ValueLayout.OfInt kind, long at) {
            synchronized (owner) {
                return checked().get(kind, at);
            }
        }

        long get(ValueLayout.OfLong kind, long at) {
            synchronized (owner) {
                return checked().get(kind, at);
            }
        }

        // Reading little-endian makes the earliest byte the least significant.
        // Borrow propagation can mark later bytes, never any before the first NUL.
        private static final ValueLayout.OfLong WORD =
                ValueLayout.JAVA_LONG_UNALIGNED.withOrder(java.nio.ByteOrder.LITTLE_ENDIAN);

        // The live lease covers one bounded batch under the owner lock.
        // Keep the counted loop separate so C2 can optimize its int index.
        long indexOfNul(long start, long limit) {
            if (start < 0)
                throw new IndexOutOfBoundsException("Negative string offset");
            long end = Math.min(limit, bytes.byteSize());
            for (long i = start; i < end;) {
                int count = (int) Math.min(512L, end - i);
                synchronized (owner) {
                    long found = findNul(checked(), i, count);
                    if (found >= 0)
                        return found;
                }
                i += count;
            }
            return -1;
        }

        private static long findNul(MemorySegment data, long i, int count) {
            int j = 0;
            for (; j <= count - Long.BYTES; j += Long.BYTES) {
                long word = data.get(WORD, i + j);
                long mask = (word - 0x0101010101010101L) & ~word & 0x8080808080808080L;
                if (mask != 0)
                    return i + j + (Long.numberOfTrailingZeros(mask) >>> 3);
            }
            for (; j < count; j++)
                if (data.get(ValueLayout.JAVA_BYTE, i + j) == 0)
                    return i + j;
            return -1;
        }

        byte[] cString(long limit, boolean includeNul) {
            long end = indexOfNul(0, limit);
            if (end < 0)
                return null;
            byte[] result = new byte[Math.toIntExact(includeNul ? end + 1 : end)];
            synchronized (owner) {
                MemorySegment.copy(checked(), ValueLayout.JAVA_BYTE, 0, result, 0, result.length);
            }
            return result;
        }

        @FunctionalInterface
        interface IntTriple {
            void accept(int a, int b, int c);
        }

        // Keep a checked, potentially recycled payload inside the monitor.
        // Small batches limit lock hold time when a second guest CPU is active.
        void visitIntTriples(long offset, long count, long stride, long member, IntTriple visitor) {
            if (stride < 12 || member < 0 || member > stride - 12)
                throw new IllegalArgumentException("Invalid guest triple layout");
            java.util.Objects.checkFromIndexSize(offset, Math.multiplyExact(count, stride), bytes.byteSize());
            // A zero-length subrange still requires a live borrow.
            if (count == 0) {
                synchronized (owner) {
                    checked();
                }
                return;
            }
            visitIntTriples(count, stride, offset + member, visitor);
        }

        private void visitIntTriples(long count, long stride, long member, IntTriple visitor) {
            for (long first = 0; first < count;) {
                long end = Math.min(count, first + 64);
                synchronized (owner) {
                    var view = checked();
                    var layout = LE_INT;
                    for (; first < end; first++) {
                        long at = member + first * stride;
                        visitor.accept(
                                view.get(layout, at), view.get(layout, at + 4), view.get(layout, at + 8));
                    }
                }
            }
        }

        void set(ValueLayout.OfByte kind, long at, byte value) {
            synchronized (owner) {
                checked().set(kind, at, value);
            }
        }

        void set(ValueLayout.OfShort kind, long at, short value) {
            synchronized (owner) {
                checked().set(kind, at, value);
            }
        }

        void set(ValueLayout.OfInt kind, long at, int value) {
            synchronized (owner) {
                checked().set(kind, at, value);
            }
        }

        void set(ValueLayout.OfLong kind, long at, long value) {
            synchronized (owner) {
                checked().set(kind, at, value);
            }
        }

        void fill(byte value) {
            synchronized (owner) {
                checked().fill(value);
            }
        }

        byte[] toArray(ValueLayout.OfByte kind) {
            synchronized (owner) {
                return checked().toArray(kind);
            }
        }

        long mismatch(View other) {
            if (owner != other.owner)
                throw new IllegalArgumentException("Foreign data heap");
            synchronized (owner) {
                return checked().mismatch(other.checked());
            }
        }

        // Only independent FFM scopes may back a channel buffer directly.
        boolean grouped() {
            return token != null && token.page != null;
        }

        java.nio.ByteBuffer independentBuffer() {
            if (grouped())
                throw new IllegalStateException("Cannot retain a shared page buffer");
            synchronized (owner) {
                checked();
                if (token != null)
                    token.export(); // A ByteBuffer can also outlive the callback.
                return bytes.asByteBuffer();
            }
        }

        static void copy(View src, long from, MemorySegment dst, long to, long n) {
            synchronized (src.owner) {
                MemorySegment.copy(src.checked(), from, dst, to, n);
            }
        }

        static void copy(View src, long from, View dst, long to, long n) {
            if (src.owner != dst.owner)
                throw new IllegalArgumentException("Foreign data heap");
            synchronized (src.owner) {
                MemorySegment.copy(src.checked(), from, dst.checked(), to, n);
            }
        }

        static void copy(MemorySegment src, long from, View dst, long to, long n) {
            synchronized (dst.owner) {
                MemorySegment.copy(src, from, dst.checked(), to, n);
            }
        }
    }

    View view(MemorySegment bytes) {
        return new View(this, null, bytes);
    }

    synchronized View viewBase(long pointer) {
        checkOpen();
        var block = lookup(pointer);
        return new View(this, block, block.payload);
    }

    synchronized View viewTail(long pointer) {
        var block = containingBlock(pointer);
        return block == null ? null : viewTail(block, pointer);
    }

    /** Zero-allocation C-string length for DataHeap payloads. Returns >= 0 if
     * found, -1 if in DataHeap but unterminated within limit, -2 if not owned. */
    synchronized long cStringLength(long pointer, long limit) {
        var block = containingBlock(pointer);
        if (block == null)
            return -2;
        var data = block.payload;
        long offset = pointer - data.address();
        long end = Math.min(data.byteSize(), offset + limit);
        for (long i = offset; i < end;) {
            int count = (int) Math.min(512L, end - i);
            long found = View.findNul(data, i, count);
            if (found >= 0)
                return found - offset;
            i += count;
        }
        return -1;
    }

    /** Zero-allocation unsigned C-string compare when both pointers live in
     * this DataHeap. Returns Integer.MIN_VALUE if either pointer is outside
     * this heap or unterminated within limit. */
    synchronized int cStringCompare(long a, long b, long limit) {
        var ba = containingBlock(a);
        if (ba == null)
            return Integer.MIN_VALUE;
        var sa = ba.payload;
        long oa = a - sa.address();
        long maxA = Math.min(limit, sa.byteSize() - oa);
        if (a == b) {
            for (long i = oa, end = oa + maxA; i < end;) {
                int count = (int) Math.min(512L, end - i);
                if (View.findNul(sa, i, count) >= 0)
                    return 0;
                i += count;
            }
            return Integer.MIN_VALUE;
        }
        var bb = ba.contains(b) ? ba : containingBlock(b);
        if (bb == null)
            return Integer.MIN_VALUE;
        var sb = bb.payload;
        long ob = b - sb.address();
        long max = Math.min(maxA, Math.min(limit, sb.byteSize() - ob));
        for (long i = 0; i < max; i++) {
            int ca = sa.get(ValueLayout.JAVA_BYTE, oa + i) & 0xff;
            int cb = sb.get(ValueLayout.JAVA_BYTE, ob + i) & 0xff;
            if (ca != cb)
                return ca - cb;
            if (ca == 0)
                return 0;
        }
        return Integer.MIN_VALUE;
    }

    /** One lookup and borrow for a fixed-size range, without a temporary
     * tail view. Use containsRange instead for validation-only calls. */
    synchronized View viewRange(long pointer, long bytes) {
        var block = containingBlock(pointer);
        if (block == null || !covers(block.payload, pointer, bytes))
            return null;
        var payload = block.payload;
        return new View(this, block,
                payload.byteSize() == bytes ? payload : payload.asSlice(pointer - payload.address(), bytes));
    }

    private View viewTail(Block block, long pointer) {
        var bytes = block.payload;
        long offset = pointer - bytes.address();
        return new View(this, block, offset == 0 ? bytes : bytes.asSlice(offset));
    }

    /** A pointer read from an ABI-declared field may only borrow ordinary
     * payloads in the same guest address space, regardless of which heap
     * they are charged to. Confined frames require an explicit root. */
    synchronized View follow(View source, long address, long minimum) {
        if (source.owner != this || source.token == null)
            return null;
        source.checked();
        var block = containingBlock(address);
        if (block == null || block.frameOwner != null || !covers(block.payload, address, minimum))
            return null;
        return new View(this, block, block.payload.asSlice(address - block.payload.address()));
    }

    synchronized long payloadSize(long pointer) {
        checkOpen();
        return lookup(pointer).payload.byteSize();
    }

    /** Validate a borrow without allocating a temporary slice per operand. */
    boolean containsRange(long pointer, long bytes) {
        var local = localFrame(pointer);
        if (local != null)
            return covers(local.payload, pointer, bytes);
        synchronized (this) {
            return covers(sharedStorage(pointer), pointer, bytes);
        }
    }

    static boolean containsRangeActive(long pointer, long bytes) {
        Scope scope = active();
        DataHeap owner = scope.owner;
        var local = owner.findLocalFrame(scope, pointer, false);
        if (local != null)
            return covers(local.payload, pointer, bytes);
        synchronized (owner) {
            return covers(owner.sharedStorage(pointer), pointer, bytes);
        }
    }

    static boolean containsPairActive(long a, long b, long bytes) {
        Scope scope = active();
        DataHeap owner = scope.owner;
        var lb = owner.findLocalFrame(scope, b, false);
        if (lb != null) {
            if (!covers(lb.payload, b, bytes))
                return false;
            if (covers(lb.payload, a, bytes))
                return true;
            var la = owner.findLocalFrame(scope, a, false);
            if (la != null)
                return covers(la.payload, a, bytes);
            synchronized (owner) {
                return covers(owner.sharedStorage(a), a, bytes);
            }
        }
        synchronized (owner) {
            var block = owner.sharedStorage(b);
            if (!covers(block, b, bytes))
                return false;
            if (covers(block, a, bytes))
                return true;
            var la = owner.findLocalFrame(scope, a, false);
            return la != null ? covers(la.payload, a, bytes) : covers(owner.sharedStorage(a), a, bytes);
        }
    }

    static boolean containsTripleActive(long a, long b, long c, long bytes) {
        Scope scope = active();
        DataHeap owner = scope.owner;
        var lc = owner.findLocalFrame(scope, c, false);
        if (lc != null) {
            MemorySegment sc = lc.payload;
            if (!covers(sc, c, bytes))
                return false;
            boolean okB = covers(sc, b, bytes);
            if (!okB) {
                var lb = owner.findLocalFrame(scope, b, false);
                if (lb != null) {
                    if (!covers(lb.payload, b, bytes))
                        return false;
                    okB = true;
                }
            }
            boolean okA = covers(sc, a, bytes);
            if (!okA) {
                var la = owner.findLocalFrame(scope, a, false);
                if (la != null) {
                    if (!covers(la.payload, a, bytes))
                        return false;
                    okA = true;
                }
            }
            if (okA && okB)
                return true;
            synchronized (owner) {
                if (!okB && !covers(owner.sharedStorage(b), b, bytes))
                    return false;
                return okA || covers(owner.sharedStorage(a), a, bytes);
            }
        }
        synchronized (owner) {
            var block = owner.sharedStorage(c);
            if (!covers(block, c, bytes))
                return false;
            if (!covers(block, b, bytes)) {
                var lb = owner.findLocalFrame(scope, b, false);
                if (lb != null ? !covers(lb.payload, b, bytes) : !covers(owner.sharedStorage(b), b, bytes))
                    return false;
            }
            if (covers(block, a, bytes))
                return true;
            var la = owner.findLocalFrame(scope, a, false);
            return la != null ? covers(la.payload, a, bytes) : covers(owner.sharedStorage(a), a, bytes);
        }
    }

    private static boolean covers(MemorySegment payload, long pointer, long bytes) {
        if (payload == null || bytes < 0)
            return false;
        long offset = pointer - payload.address();
        return offset >= 0 && offset < payload.byteSize() && bytes <= payload.byteSize() - offset;
    }

    // Check both guest operands and copy under one retirement guard. The
    // payload segments exclude allocator padding; FFM enforces both bounds.
    synchronized boolean copyPayload(long dst, long src, long size) {
        var source = containing(src);
        var target = containing(dst);
        if (source == null || target == null)
            return false;
        MemorySegment.copy(source, src - source.address(), target, dst - target.address(), size);
        return true;
    }

    /** Three independently bounded views under one allocator lock. Adjacent
     * vertices often live in the same payload. Reuse its ownership check,
     * but never combine ranges or retain a segment beyond this validation. */
    synchronized boolean containsTriple(long a, long b, long c, long bytes) {
        var block = containing(c);
        if (!covers(block, c, bytes))
            return false;
        if (!covers(block, b, bytes) && !covers(containing(b), b, bytes))
            return false;
        return covers(block, a, bytes) || covers(containing(a), a, bytes);
    }

    private MemorySegment containing(long pointer) {
        var block = containingBlock(pointer);
        return block == null ? null : block.payload;
    }

    private Block containingBlock(long pointer) {
        var local = localFrame(pointer);
        return local != null ? local : sharedBlock(pointer);
    }

    private MemorySegment sharedStorage(long pointer) {
        var block = sharedBlock(pointer);
        return block == null ? null : block.payload;
    }

    private Block sharedBlock(long pointer) {
        checkOpen();
        var block = indexedBlock(pointer);
        return block != null && block.accessible() ? block : null;
    }

    // Called with the heap monitor. Cache an allocation identity only;
    // thread-confined frames and runtime job records still require checks.
    private Block indexedBlock(long pointer) {
        for (Block hit : recent)
            if (hit != null && hit.contains(pointer))
                return hit;
        Block block = blocks.containing(pointer);
        if (block == null)
            return null;
        recent[nextRecent++ & (recent.length - 1)] = block;
        return block;
    }

    /** A scoped projection of original HCRT globals. Only the embedding can
     * publish storage, and the live compiler can only read its declared
     * bytes. Allocation, Free, stores and memory intrinsics never see it. */
    @FunctionalInterface
    interface StaticReader {
        long read(long address, int mode);
    }

    private record StaticRead(long address, long size, StaticReader reader) {}

    private record Literal(MemorySegment bytes) implements StaticReader {
        @Override
        public long read(long address, int mode) {
            return loadSegment(bytes, address - bytes.address(), mode);
        }
    }

    /** An HCRT literal passed to a checked callee is an immutable input, not
     * an allocation. Do not expose arbitrary static readers as guest memory. */
    synchronized View inputTail(long pointer) {
        var block = containingBlock(pointer);
        if (block != null)
            return viewTail(block, pointer);
        var entry = readOnly.floorEntry(pointer);
        if (entry == null || !(entry.getValue().reader() instanceof Literal literal))
            return null;
        var bytes = literal.bytes();
        long offset = pointer - bytes.address();
        return Long.compareUnsigned(offset, bytes.byteSize()) < 0 ? view(bytes.asSlice(offset)) : null;
    }

    /** Private image constants are visible only through bounded read-only
     * projections, never the writable allocation or free tables. */
    synchronized long publishLiteral(byte[] bytes) {
        if (bytes.length < 1 || bytes.length > (1 << 20) || bytes[bytes.length - 1] != 0)
            throw new IllegalArgumentException("Invalid guest literal");
        return publishBlob(bytes, 1);
    }

    synchronized long publishBlob(byte[] bytes, int align) {
        checkOpen();
        if (bytes.length < 1 || bytes.length > (1 << 20) || align < 1 || align > 16
                || (align & (align - 1)) != 0)
            throw new IllegalArgumentException("Invalid guest blob");
        if (!fits(bytes.length))
            throw new IllegalStateException("Data-heap budget exhausted");
        if (literalArena == null)
            literalArena = arena();
        var payload = literalArena.allocate(bytes.length, align);
        MemorySegment.copy(MemorySegment.ofArray(bytes), 0, payload, 0, bytes.length);
        var ro = payload.asReadOnly();
        committed += bytes.length;
        long base = ro.address();
        publishReadOnly(base, bytes.length, new Literal(ro));
        return base;
    }

    synchronized AutoCloseable publishReadOnly(long address, long size, StaticReader reader) {
        checkOpen();
        long end = Math.addExact(address, size);
        if (address <= 0 || size < 1 || size > (1L << 20))
            throw new IllegalArgumentException("Invalid guest read-only region");
        var before = readOnly.floorEntry(address);
        var after = readOnly.ceilingEntry(address);
        if ((before != null && before.getValue().address() + before.getValue().size() > address)
                || (after != null && after.getKey() < end))
            throw new IllegalArgumentException("Overlapping guest read-only regions");
        var publication = new StaticRead(address, size, java.util.Objects.requireNonNull(reader));
        readOnly.put(address, publication);
        return () -> {
            synchronized (DataHeap.this) {
                if (readOnly.get(address) == publication) {
                    readOnly.remove(address);
                    readerEpoch++;
                }
            }
        };
    }

    /** Publish host-owned storage for bounded scalar field reads and writes.
     * It never becomes a heap allocation or a target of Free or bulk intrinsics. */
    synchronized AutoCloseable publishScalars(MemorySegment segment) {
        checkOpen();
        long address = segment.address(), size = segment.byteSize(), end = Math.addExact(address, size);
        if (address <= 0 || size < 1 || size > (1L << 20) || segment.isReadOnly())
            throw new IllegalArgumentException("Invalid guest scalar region");
        var before = writableScalars.floorEntry(address);
        var after = writableScalars.ceilingEntry(address);
        if ((before != null && before.getKey() + before.getValue().byteSize() > address)
                || (after != null && after.getKey() < end))
            throw new IllegalArgumentException("Overlapping guest scalar regions");
        writableScalars.put(address, segment);
        readerEpoch++;
        return () -> {
            synchronized (DataHeap.this) {
                writableScalars.remove(address, segment);
            }
        };
    }

    // Only expose published boot storage when its name AND full extent
    // have been verified against a typed guest declaration.
    private static final class BootSymbol {
        final long address, size;
        final StaticReader reader;
        AutoCloseable lease;

        BootSymbol(long address, long size, StaticReader reader) {
            this.address = address;
            this.size = size;
            this.reader = java.util.Objects.requireNonNull(reader);
        }
    }

    private final Map<String, BootSymbol> bootSymbols = new HashMap<>();

    synchronized long bootSymbol(String name, long size) {
        checkOpen();
        var binding = bootSymbols.get(name);
        if (binding == null)
            return 0;
        if (size != binding.size)
            throw new IllegalStateException("Boot symbol extent mismatch: " + name);
        if (binding.lease == null)
            binding.lease = publishReadOnly(binding.address, size, binding.reader);
        return binding.address;
    }

    synchronized AutoCloseable publishGlobal(String name, long address, long size, StaticReader reader) {
        checkOpen();
        if (address <= 0 || size < 1)
            throw new IllegalArgumentException("Invalid boot symbol: " + name);
        var binding = new BootSymbol(address, size, reader);
        if (bootSymbols.putIfAbsent(name, binding) != null)
            throw new IllegalStateException("Boot symbol already published: " + name);
        return () -> {
            synchronized (DataHeap.this) {
                if (bootSymbols.remove(name, binding) && binding.lease != null)
                    binding.lease.close();
            }
        };
    }

    /** Capture exactly one published projection, not the address of an
     * unrelated object that might be registered there after teardown. */
    final class Projection {
        private final long address;
        private final Object identity;

        private Projection(long address, Object identity) {
            this.address = address;
            this.identity = identity;
        }

        private void validate() {
            if (identity != readOnly.get(address) && identity != writableScalars.get(address))
                throw new IllegalStateException("Expired guest symbol projection");
        }

        long get(long p, int mode) {
            synchronized (DataHeap.this) {
                validate();
                if (identity instanceof StaticRead)
                    return readStatic(p, mode);
                return load(p, mode);
            }
        }

        void set(long p, long bits, int width) {
            synchronized (DataHeap.this) {
                validate();
                if (identity instanceof StaticRead)
                    throw new IndexOutOfBoundsException("Read-only HCRT data symbol");
                store(p, bits, width);
            }
        }
    }

    synchronized Projection projection(long address, long size) {
        checkOpen();
        var read = readOnly.get(address);
        if (read != null && read.size() >= size)
            return new Projection(address, read);
        var write = writableScalars.get(address);
        if (write != null && write.byteSize() >= size)
            return new Projection(address, write);
        throw new IllegalArgumentException("Unpublished or truncated HCRT data symbol");
    }

    /** One live module namespace. Resolve constant scalar addresses once,
     * never their values. Neither a name nor a raw pointer grants access. */
    final class GlobalReads implements AutoCloseable {
        private record Extent(long base, long size) {}

        private final ArrayList<Extent> globals = new ArrayList<>();
        private boolean retired;

        void declare(long base, long size) {
            if (base > 0 && size > 0 && size <= Long.MAX_VALUE - base)
                globals.add(new Extent(base, size));
        }

        @Override
        public void close() {
            synchronized (DataHeap.this) {
                retired = true;
            }
        }

        private void checkSession(Scope scope) {
            if (retired || scope.owner != DataHeap.this)
                throw new IllegalStateException("Expired or foreign global binding");
        }

        /** A read site is linked once to a range, not to the scalar value.
         * The emitted method loads this receiver directly from hidden class data. */
        final class Reader {
            private final long address, offset, version;
            private final int mode;
            private final Block block;
            private final StaticRead read;
            private final boolean isJiffies;

            private Reader(long address, int mode, Block block, long offset, StaticRead read) {
                this.address = address;
                this.mode = mode;
                this.block = block;
                this.offset = offset;
                this.read = read;
                this.version = readerEpoch;
                long j = jiffiesAddress;
                this.isJiffies = j != 0 && read != null && Long.compareUnsigned(address - j, Long.BYTES) < 0;
            }

            long readWord() {
                if (isJiffies) {
                    if (mode == 8)
                        return jiffiesClock.getAsLong();
                    return read.reader().read(address, mode);
                }
                return mode == 8
                        ? air.runtime.NativeMemory.load64(address)
                        : air.runtime.NativeMemory.load(address, mode);
            }

            double readDouble() {
                return Double.longBitsToDouble(readWord());
            }
        }

        // Compiler thread only. Reject partial ranges and overlapping symbols.
        Reader bind(long p, int mode) {
            int width = mode & 15;
            if (p <= 0 || p > Long.MAX_VALUE - width
                    || (mode != 1 && mode != 2 && mode != 4 && mode != 8 && mode != 17 && mode != 18
                            && mode != 20))
                return null;
            Extent match = null;
            for (var symbol : globals) {
                if (p + width <= symbol.base || p >= symbol.base + symbol.size)
                    continue;
                if (match != null || p < symbol.base || p + width > symbol.base + symbol.size)
                    return null;
                match = symbol;
            }
            if (match == null)
                return null;
            synchronized (DataHeap.this) {
                checkSession(active());
                if (localFrame(p) != null)
                    return null;
                var writable = writableScalars.floorEntry(p + width - 1);
                if (writable != null && writable.getKey() + writable.getValue().byteSize() > p)
                    return null;
                var block = blocks.containing(p);
                if (block != null) {
                    var ro = readOnly.floorEntry(p + width - 1);
                    if (ro != null && ro.getKey() + ro.getValue().size() > p)
                        return null;
                    if (!block.accessible() || block.frameOwner != null
                            || block.payload.address() != match.base || block.payload.byteSize() < match.size)
                        return null;
                    return new Reader(p, mode, block, p - match.base, null);
                }
                var read = readOnly.get(match.base);
                if (read == null || read.size() < match.size)
                    return null;
                return new Reader(p, mode, null, 0, read);
            }
        }
    }

    /** Return the enclosing live region, not a new MemorySegment slice for
     * every scalar access. The caller must pass the original byte offset to
     * MemorySegment.get/set so its scope and full-width bounds are enforced. */
    private MemorySegment scalarStorage(long address) {
        var block = sharedStorage(address);
        if (block != null)
            return block;
        var entry = writableScalars.floorEntry(address);
        if (entry == null || Long.compareUnsigned(address - entry.getKey(), entry.getValue().byteSize()) >= 0)
            return null;
        return entry.getValue();
    }

    View guestTail(long pointer) {
        return viewTail(pointer);
    }

    synchronized long blockBase(long pointer) {
        var block = containingBlock(pointer);
        if (block == null || block.frameOwner != null || !block.guestObject)
            return 0;
        return block.payload.address();
    }

    boolean isFrame(long pointer) {
        if (localFrame(pointer) != null)
            return true;
        synchronized (this) {
            var block = sharedBlock(pointer);
            return block != null && block.frameOwner != null;
        }
    }

    static long loadActive(long addr, int mode) {
        Scope scope = active();
        var local = scope.owner.findLocalFrame(scope, addr, false);
        if (local != null)
            return loadSegment(local.payload, addr - local.payload.address(), mode);
        return scope.owner.loadShared(addr, mode);
    }

    long load(long addr, int mode) {
        var local = localFrame(addr);
        if (local != null)
            return loadSegment(local.payload, addr - local.payload.address(), mode);
        return loadShared(addr, mode);
    }

    private synchronized long loadShared(long addr, int mode) {
        var block = scalarStorage(addr);
        if (block == null)
            return readStatic(addr, mode);
        return loadSegment(block, addr - block.address(), mode);
    }

    static long loadSegment(MemorySegment block, long offset, int mode) {
        return switch (mode) {
            case 1 -> Byte.toUnsignedLong(block.get(ValueLayout.JAVA_BYTE, offset));
            case 2 -> Short.toUnsignedLong(block.get(LE_SHORT, offset));
            case 4 -> Integer.toUnsignedLong(block.get(LE_INT, offset));
            case 8 -> block.get(LE_LONG, offset);
            case 0x11 -> block.get(ValueLayout.JAVA_BYTE, offset);
            case 0x12 -> block.get(LE_SHORT, offset);
            case 0x14 -> block.get(LE_INT, offset);
            default -> throw new IllegalArgumentException("Unsupported HolyC load width");
        };
    }

    static final class ReadOnlyStore extends IndexOutOfBoundsException {
        ReadOnlyStore() {
            super("Read-only HCRT data symbol");
        }
    }

    static void storeActive(long addr, long bits, int width) {
        Scope scope = active();
        var local = scope.owner.findLocalFrame(scope, addr, false);
        if (local != null)
            storeSegment(local.payload, addr - local.payload.address(), bits, width);
        else
            scope.owner.storeShared(addr, bits, width);
    }

    void store(long addr, long bits, int width) {
        var local = localFrame(addr);
        if (local != null)
            storeSegment(local.payload, addr - local.payload.address(), bits, width);
        else
            storeShared(addr, bits, width);
    }

    private synchronized void storeShared(long addr, long bits, int width) {
        var block = scalarStorage(addr);
        if (block == null) {
            // HolyC's MAllocIdent stores Caller() in CMemUnused.caller1/caller2
            // (payload-32 / payload-24). Expose only those two guest header
            // words; HEAP, SIZE and all other host metadata stay protected.
            if (width == Long.BYTES && storeCallerHeader(addr, bits))
                return;
            var entry = readOnly.floorEntry(addr);
            if (entry != null && Long.compareUnsigned(addr - entry.getKey(), entry.getValue().size()) < 0)
                throw new ReadOnlyStore();
            throw new IndexOutOfBoundsException("Live HolyC store is outside writable guest storage");
        }
        storeSegment(block, addr - block.address(), bits, width);
    }

    private boolean storeCallerHeader(long addr, long bits) {
        for (long delta : new long[] {32, 24}) {
            Block hit = blocks.containing(addr + delta);
            if (hit == null || !hit.accessible() || hit.frameOwner != null || hit.privateJob)
                continue;
            long offset = addr - (hit.payload.address() - ALIGNED_HEADER);
            if (offset != ALIGNED_HEADER - delta)
                continue;
            hit.raw.set(LE_LONG, offset, bits);
            return true;
        }
        return false;
    }

    static void storeSegment(MemorySegment block, long offset, long bits, int width) {
        switch (width) {
            case 1 -> block.set(ValueLayout.JAVA_BYTE, offset, (byte) bits);
            case 2 -> block.set(LE_SHORT, offset, (short) bits);
            case 4 -> block.set(LE_INT, offset, (int) bits);
            case 8 -> block.set(LE_LONG, offset, bits);
            default -> throw new IllegalArgumentException("Unsupported HolyC store width");
        }
    }

    synchronized long readStatic(long address, int mode) {
        checkOpen();
        int width = mode & 15;
        if ((mode & ~31) != 0 || (width != 1 && width != 2 && width != 4 && width != 8))
            throw new IllegalArgumentException("Invalid guest static read width");
        var item = readOnly.floorEntry(address);
        if (item == null || Long.compareUnsigned(address - item.getKey(), item.getValue().size()) >= 0
                || item.getValue().size() - (address - item.getKey()) < width)
            throw new IndexOutOfBoundsException("Live HolyC read is outside guest storage: address="
                    + Long.toHexString(address) + " width=" + width);
        return item.getValue().reader().read(address, mode);
    }

    static DataHeap currentOwner() {
        return active().owner;
    }

    // Allocation kind is not a visibility rule. This only prevents
    // guest-constructed records from entering legacy unchecked adapters.
    synchronized boolean isGuestObject(long address) {
        var block = indexedBlock(address);
        return block != null && block.guestObject;
    }

    /** Capture the binding itself. A caller reusing a CTask address must not
     * inherit work assigned to the previous occupant of that address. */
    synchronized TaskBinding jobTask(long task) {
        checkOpen();
        return boundTask(task);
    }

    synchronized boolean chargedTo(View view, long heap) {
        return view != null && view.owner == this && view.token != null && view.token.heap == heaps.get(heap);
    }

    /** A queued CJob contains intrusive links and an AIR call capability.
     * Keep its real guest address, but never export writable storage to the
     * prompt. Result-bearing addresses stay quarantined until session exit:
     * an old CJob* must never consume another request. */
    View hideJob(long address) {
        return hideJob(address, false);
    }

    synchronized View hideJob(long address, boolean auto) {
        var view = viewBase(address);
        if (!shared || view.token.frameOwner != null || view.token.jobPins != 0)
            throw new IllegalArgumentException("Expected a shared job descriptor");
        view.token.privateJob = true;
        view.token.autoJob = auto;
        view.token.jobPins++;
        return view;
    }

    synchronized void kernelFree(long address) {
        var block = blocks.get(address);
        if (block == null || !block.privateJob) {
            release(address, false);
            return;
        }
        if (block.jobDeleted)
            throw new IllegalStateException("Guest job already deleted");
        block.jobDeleted = true;
    }

    synchronized boolean deletedJob(View view) {
        if (view.owner != this || view.token == null || !view.token.privateJob || !view.token.live)
            throw new IllegalStateException("Unknown guest job record");
        return view.token.jobDeleted;
    }

    /** Reissue a private auto-free CJob only to the same queue allocator.
     * JobDel must have completed. Neither a result handle nor ordinary CAlloc
     * may ever receive this address. Renew allocation identity so an old View
     * cannot observe or release the replacement, even on the same thread. */
    synchronized View reuseAutoJob(View prior, long bytes, long selector) {
        checkOpen();
        if (!deletedJob(prior) || !prior.token.autoJob || prior.token.jobPins != 1
                || prior.token.payload.byteSize() != bytes || prior.token.heap != selectHeap(selector))
            throw new IllegalStateException("Expected a retired auto-free job in the same heap");
        var old = prior.token;
        long ptr = old.payload.address();
        if (blocks.get(ptr) != old || old.frameOwner != null || old.guestObject)
            throw new IllegalStateException("Unexpected auto-free job owner");
        var next = new Block(old.arena, old.raw, old.payload, old.heap, old.total, null, old.page);
        next.privateJob = next.autoJob = true;
        next.jobPins = 1;
        var view = new View(this, next, next.payload);
        next.payload.fill((byte) 0);
        old.live = false;
        old.jobPins = 0;
        for (int i = 0; i < recent.length; i++)
            if (recent[i] == old)
                recent[i] = null;
        blocks.put(next);
        return view;
    }

    synchronized void reclaimJob(View view) {
        if (!deletedJob(view))
            throw new IllegalStateException("Guest job still linked");
        view.token.privateJob = false;
        view.token.jobPins--;
        release(view.address(), false);
    }

    /** Keep a queued live payload until the receiver finishes.
     * Hold the allocation identity, not just its address or its heap number. */
    synchronized void pinJob(View view, long argument) {
        checkOpen();
        if (!shared || currentOwner() != this || view.owner != this || view.token == null
                || view.token.frameOwner != null || view.checked().address() != argument
                || view.byteSize() < 1)
            throw new IllegalArgumentException("Expected a live shared guest payload");
        view.token.jobPins++;
    }

    synchronized void unpinJob(View view) {
        if (view.owner != this || view.token.jobPins == 0)
            throw new IllegalStateException("Unbalanced job pin");
        view.token.jobPins--;
    }

    /** Establish the registered heap of this initialized, live CTask. */
    public synchronized Scope enterTask(long task) {
        checkOpen();
        return enter(boundTask(task).heap.control.address());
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
        if (heap == null)
            throw new IllegalArgumentException("Unregistered Aiwnios task data heap");
        var block = lookup(task);
        if (block.frameOwner != null)
            throw new IllegalArgumentException("A local frame cannot become a guest task");
        MemorySegment guest = block.export();
        if (guest.byteSize() < TASK_PREFIX)
            throw new IllegalArgumentException("Aiwnios task has no data_heap field");
        TaskBinding binding = new TaskBinding(this, task, heap, guest);
        if (tasks.putIfAbsent(task, binding) != null)
            throw new IllegalArgumentException("Aiwnios task already has a data-heap binding");
        block.taskBound = true;
        return binding;
    }

    synchronized TaskBinding taskBinding(long task) {
        return tasks.get(task);
    }

    /** Temporarily rebind a task to another registered heap (e.g. a prompt
     * session's durable heap), retiring the previous task/heap binding. */
    public synchronized TaskBinding replaceTask(long task, long heapHandle) {
        TaskBinding prior = tasks.get(task);
        if (prior != null)
            prior.close();
        return bindTask(task, heapHandle);
    }

    /** Restore the exact prior TaskBinding so its original owner can retire it. */
    synchronized void restoreTask(TaskBinding binding) {
        checkOpen();
        if (tasks.putIfAbsent(binding.address, binding) != null)
            throw new IllegalStateException("Aiwnios task already has a data-heap binding");
        var block = blocks.get(binding.address);
        if (block != null)
            block.taskBound = true;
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

        @Override
        public void close() {
            synchronized (owner) {
                if (!owner.shared && Thread.currentThread() != owner.owner)
                    throw new IllegalStateException("Aiwnios task must unbind on its owner thread");
                // A stale close must not revoke another binding at this address.
                if (owner.tasks.remove(address, this))
                    owner.blocks.get(address).taskDetached = true;
            }
        }
    }

    /** Establish the registered heap that native t=0 would get from Fs. */
    public synchronized Scope enter(long defaultHeap) {
        checkOpen();
        Heap heap = heaps.get(defaultHeap);
        if (heap == null)
            throw new IllegalArgumentException("Unregistered default data heap");
        Scope scope = new Scope(this, defaultHeap, heap, current.get());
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
        private static final int FRAME_STACK_LIMIT = 16;
        private static final int IDLE_FRAME_POOL = 8;
        private final DataHeap owner;
        private final long defaultHeap;
        private final Heap defaultHeapObj;
        private final Scope previous;
        private final Block[] frames = new Block[FRAME_STACK_LIMIT];
        private int frameDepth;
        private final Block[] idleFrames = new Block[IDLE_FRAME_POOL];
        private int idleCount;

        private void dropScratch() {
            for (int i = 0; i < idleCount; i++) {
                owner.retire(idleFrames[i]);
                idleFrames[i] = null;
            }
            idleCount = 0;
        }

        private Block takeIdle(int bytes) {
            for (int i = idleCount - 1; i >= 0; i--) {
                Block b = idleFrames[i];
                if (b.payload.byteSize() == bytes && b.heap == defaultHeapObj) {
                    idleFrames[i] = idleFrames[--idleCount];
                    idleFrames[idleCount] = null;
                    return b;
                }
            }
            return null;
        }

        private boolean stashIdle(Block block) {
            if (idleCount >= IDLE_FRAME_POOL)
                return false;
            block.live = false;
            idleFrames[idleCount++] = block;
            return true;
        }

        private void pushFrame(Block block) {
            if (frameDepth == FRAME_STACK_LIMIT) {
                owner.blocks.put(frames[0]);
                System.arraycopy(frames, 1, frames, 0, FRAME_STACK_LIMIT - 1);
                frameDepth--;
            }
            frames[frameDepth++] = block;
        }

        private Block findFrame(long pointer, boolean exact) {
            int depth = frameDepth;
            if (depth == 1) {
                Block f = frames[0];
                return (exact ? f.payload.address() == pointer : f.contains(pointer)) ? f : null;
            }
            for (int i = depth - 1; i >= 0; i--) {
                Block f = frames[i];
                if (exact ? f.payload.address() == pointer : f.contains(pointer))
                    return f;
            }
            return null;
        }

        private Block removeFrame(long pointer) {
            for (int i = frameDepth - 1; i >= 0; i--) {
                Block f = frames[i];
                if (f.payload.address() == pointer) {
                    int last = --frameDepth;
                    if (i != last)
                        System.arraycopy(frames, i + 1, frames, i, last - i);
                    frames[last] = null;
                    return f;
                }
            }
            return null;
        }

        private Scope(DataHeap owner, long defaultHeap, Heap defaultHeapObj, Scope previous) {
            this.owner = owner;
            this.defaultHeap = defaultHeap;
            this.defaultHeapObj = defaultHeapObj;
            this.previous = previous;
        }

        // Called with the heap monitor. Keep outstanding frames visible
        // for out-of-order cleanup and eventual heap teardown.
        private void spillFrames() {
            for (int i = 0; i < frameDepth; i++) {
                owner.blocks.put(frames[i]);
                frames[i] = null;
            }
            frameDepth = 0;
        }

        @Override
        public void close() {
            if (current.get() != this)
                throw new IllegalStateException("Data-heap scopes must close in reverse order");
            synchronized (owner) {
                spillFrames();
                dropScratch();
                --defaultHeapObj.scopes;
                --owner.scopes;
            }
            if (previous == null)
                current.remove();
            else
                current.set(previous);
        }
    }

    // Only the owning thread can see its live stack frames. They are confined
    // by FFM, cannot be shared or pinned, and an active scope prevents heap
    // retirement. Spilled frames and shared storage still use the locked index.
    private Block findLocalFrame(long pointer, boolean exact) {
        return findLocalFrame(current.get(), pointer, exact);
    }

    private Block findLocalFrame(Scope start, long pointer, boolean exact) {
        if (start == null)
            return null;
        if (start.owner == this && start.frameDepth != 0) {
            Block hit = start.findFrame(pointer, exact);
            if (hit != null)
                return hit;
        }
        for (Scope scope = start.previous; scope != null; scope = scope.previous) {
            if (scope.owner == this && scope.frameDepth != 0) {
                Block hit = scope.findFrame(pointer, exact);
                if (hit != null)
                    return hit;
            }
        }
        return null;
    }

    private Block localFrame(long pointer) {
        return findLocalFrame(current.get(), pointer, false);
    }

    private static Scope active() {
        Scope scope = current.get();
        if (scope == null)
            throw new IllegalStateException("No active Aiwnios data heap");
        return scope;
    }

    private Heap selectHeap(long selector) {
        if (lastHeap != null && lastHeapAddress == selector)
            return lastHeap;
        Heap heap = heaps.get(selector);
        if (heap != null) {
            lastHeapAddress = selector;
            lastHeap = heap;
            return heap;
        }
        return boundTask(selector).heap;
    }

    private TaskBinding boundTask(long task) {
        TaskBinding binding = tasks.get(task);
        if (binding == null) {
            // TaskInit allocates its own structures before the scheduler has
            // handed the new task to the binding table. Only adopt a fresh
            // allocation. Detaching a task does not erase its guest fields.
            var block = blocks.get(task);
            if (block != null && !block.taskDetached && block.frameOwner == null && block.page == null
                    && block.accessible() && block.payload.byteSize() >= TASK_PREFIX) {
                var guest = block.payload;
                long handle = guest.get(LE_LONG_ALIGNED, TASK_DATA_HEAP);
                if (guest.get(ValueLayout.JAVA_BYTE, TASK_SIGNATURE) != 'H' && heaps.containsKey(handle))
                    binding = bindTask(task, handle);
            }
        }
        if (binding == null)
            throw new IllegalArgumentException("Unregistered Aiwnios data heap or task");
        if (binding.guest.get(ValueLayout.JAVA_BYTE, TASK_SIGNATURE) == 'H'
                || binding.guest.get(LE_LONG_ALIGNED, TASK_DATA_HEAP) != binding.heap.control.address())
            throw new IllegalStateException("Guest Aiwnios task does not point to its registered data heap");
        return binding;
    }

    static long allocationCapacity(long bytes) {
        if (bytes < 0 || bytes > SMALL_TOTAL - HEADER)
            return bytes;
        return (Long.highestOneBit(bytes + HEADER - 1) << 1) - HEADER;
    }

    private long allocate(long bytes, long selector, Scope scratch, boolean guest) {
        return allocate(bytes, selector, scratch, guest, false);
    }

    private synchronized long allocate(
            long bytes, long selector, Scope scratch, boolean guest, boolean guestObject) {
        checkOpen();
        Heap heap = selectHeap(selector);
        if (bytes < 0)
            throw new IllegalArgumentException("Negative Aiwnios allocation size");
        if (bytes > Long.MAX_VALUE - ALIGNED_HEADER)
            return 0;
        long total = allocationCapacity(bytes) + HEADER;
        long reserved = total + ALIGNED_HEADER - HEADER;
        // A live guest obtains addresses, not raw FFM views. Host-visible
        // segments keep separate revocable scopes. Frames remain confined.
        Page page = guest && shared && total <= SMALL_TOTAL ? page(heap, total) : null;
        boolean fresh = page != null && page.available == -1;
        if (page == null && !fits(reserved))
            return 0;
        Arena arena = page != null ? page.arena : scratch != null ? Arena.ofConfined() : arena();
        long ptr = 0;
        try {
            int slot = page == null ? 0 : Long.numberOfTrailingZeros(page.available);
            MemorySegment raw = page == null ? arena.allocate(reserved, 16)
                                             : page.cells.asSlice(slot * page.stride, reserved);
            // Fresh FFM allocations are already zero. Also clear recycled
            // headers and payloads so CAlloc never exposes a previous owner.
            if (page != null && !fresh)
                raw.fill((byte) 0);
            raw.set(LE_LONG_ALIGNED, ALIGNED_HEADER - HEADER + HEAP, heap.control.address());
            raw.set(LE_LONG_ALIGNED, ALIGNED_HEADER - HEADER + SIZE, total);
            ptr = raw.address() + ALIGNED_HEADER;
            var block = new Block(arena, raw, raw.asSlice(ALIGNED_HEADER, bytes), heap, total,
                    scratch != null ? Thread.currentThread() : null, page);
            block.guestObject = guestObject;
            if (scratch != null)
                scratch.pushFrame(block);
            else
                blocks.put(block);
            heap.account(total);
            if (page == null)
                committed += reserved;
            else {
                if (fresh) {
                    page.link(heap);
                    committed += page.cells.byteSize();
                }
                page.available &= ~(1L << slot);
                if (page.available == 0)
                    page.unlink(heap);
            }
            return ptr;
        } catch (OutOfMemoryError e) {
            if (ptr != 0) {
                if (scratch == null)
                    blocks.remove(ptr);
                else
                    scratch.removeFrame(ptr);
            }
            if (page == null || fresh)
                arena.close();
            return 0;
        }
    }

    public static long malloc(long bytes, long heapOrTask) {
        if (bytes == 0)
            return 0;
        Scope scope = active();
        return scope.owner.allocate(bytes, heapOrTask == 0 ? scope.defaultHeap : heapOrTask, null, false);
    }

    /** Transactional allocation for a generated, non-yielding constructor.
     * Only modules importing objectPart participate. Regular malloc retains
     * the HolyC null-on-failure contract, including on untrusted inputs. */
    static final class Construction implements AutoCloseable {
        private static final ThreadLocal<Construction> current = new ThreadLocal<>();
        private final DataHeap owner = currentOwner();
        private final long[] addresses;
        private int count;

        Construction(int parts) {
            if (current.get() != null || !Thread.holdsLock(owner))
                throw new IllegalStateException("Construction outside exclusive guest scope");
            addresses = new long[parts];
            current.set(this);
        }

        void commit() {
            if (count != addresses.length)
                throw new IllegalStateException("Unexpected object layout");
            count = 0;
        }

        @Override
        public void close() {
            current.remove();
            while (count > 0)
                free(addresses[--count]);
        }
    }

    public static long objectPart(long bytes, long heapOrTask) {
        var scope = Construction.current.get();
        if (scope == null)
            return malloc(bytes, heapOrTask);
        if (scope.owner != currentOwner() || scope.count == scope.addresses.length)
            throw new IllegalStateException("Unexpected object allocation");
        long address = malloc(bytes, heapOrTask);
        if (address == 0)
            throw new IllegalStateException("Insufficient guest heap for object");
        scope.addresses[scope.count++] = address;
        return address;
    }

    /** Live HolyC returns addresses, never retained Java MemorySegments. */
    static long guestAlloc(long bytes, long heapOrTask) {
        if (bytes == 0)
            return 0;
        var scope = active();
        return scope.owner.allocate(bytes, heapOrTask == 0 ? scope.defaultHeap : heapOrTask, null, true);
    }

    /** Embedder-facing allocation operations. Ordinary payloads in this
     * DataHeap are shared across guest tasks. Heap handles decide accounting
     * and retirement only. Host-managed records are not guest Free operands. */
    static final class GuestBlocks {
        private final Scope durable = active();
        private final DataHeap owner = durable.owner;

        long allocate(long bytes, long selector) {
            if (owner != currentOwner())
                throw new IllegalStateException("Foreign allocation address space");
            return bytes == 0
                    ? 0
                    : owner.allocate(bytes, selector == 0 ? durable.defaultHeap : selector, null, true, true);
        }

        // Adopt an ordinary result from a trusted host adapter. Keep the
        // kind on the allocation identity, not in an address-keyed ledger.
        boolean add(long address) {
            synchronized (owner) {
                if (owner != currentOwner())
                    throw new IllegalStateException("Foreign allocation address space");
                var block = owner.indexedBase(address);
                if (block.frameOwner != null || block.guestObject)
                    return false;
                block.guestObject = true;
                return true;
            }
        }

        private boolean guestObject(Block block) {
            return block != null && block.guestObject && block.live && !block.privateJob;
        }

        boolean contains(long address) {
            synchronized (owner) {
                return owner == currentOwner() && guestObject(owner.blocks.get(address));
            }
        }

        View jobPayload(long address) {
            synchronized (owner) {
                var block = owner.containingBlock(address);
                if (owner != currentOwner() || !guestObject(block))
                    throw new IllegalArgumentException("Expected a live guest payload");
                return owner.viewTail(block, address);
            }
        }

        boolean release(long address) {
            synchronized (owner) {
                if (owner != currentOwner())
                    return false;
                var block = owner.blocks.get(address);
                if (!guestObject(block) || block.jobPins != 0)
                    return false;
                owner.release(address, false);
                return true;
            }
        }

        private Scope caller(Scope compiler) {
            var scope = active();
            if (scope != durable && (scope != compiler || scope.previous != durable || scope.owner != owner))
                throw new IllegalStateException("Foreign application scope");
            return scope;
        }

        /** Keep the typed host-service operand lease. Compare its token and
         * act under one retirement guard, even when a slot was reused. */
        final class Access {
            private final Scope scope;
            private final java.util.function.BooleanSupplier principal;
            private final boolean canFree, canSize;

            Access(Scope compiler, java.util.function.BooleanSupplier principal, boolean canFree,
                    boolean canSize) {
                this.scope = caller(compiler);
                this.principal = principal;
                this.canFree = canFree;
                this.canSize = canSize;
            }

            long apply(View operand, long address, boolean release) {
                if (active() != scope || !principal.getAsBoolean() || !(release ? canFree : canSize))
                    throw new IllegalStateException("Unauthorized guest heap operation");
                synchronized (owner) {
                    if (address == 0)
                        return 0;
                    var block = owner.blocks.get(address);
                    if (operand == null || operand.owner != owner || !guestObject(block)
                            || operand.token != block || operand.address() != address)
                        throw new IllegalStateException("Expected a live guest allocation base");
                    if (!release)
                        return block.total - HEADER;
                    owner.release(address, false);
                    return 0;
                }
            }
        }

        /** One fresh root per checked invocation. Always charge the durable
         * application heap, never a transient parser heap. Only the exact
         * owning session may name its temporary compiler scope. */
        final class Pending implements AutoCloseable {
            private final Scope caller;
            private Block block;
            private boolean used, finished;

            Pending(Scope compiler) {
                caller = caller(compiler);
            }

            void check() {
                if (finished || active() != caller)
                    throw new IllegalStateException("Expired application call");
            }

            View allocate(long bytes, long task) {
                synchronized (owner) {
                    check();
                    if (used || task != 0)
                        throw new IllegalStateException("Unexpected allocation or task");
                    used = true;
                    long p = guestAlloc(bytes, durable.defaultHeap);
                    if (p == 0)
                        return null;
                    block = owner.lookup(p);
                    return new View(owner, block, block.payload);
                }
            }

            long commit(long pointer, long width) {
                synchronized (owner) {
                    check();
                    if (pointer == 0) {
                        if (block != null)
                            throw new IllegalStateException("Missing owned result");
                    } else {
                        if (block == null || !block.live || block.frameOwner != null
                                || block.heap != owner.heaps.get(durable.defaultHeap)
                                || block.payload.address() != pointer || width < 1 || width > 65536
                                || width > block.payload.byteSize())
                            throw new IllegalStateException("Not a live owned guest result");
                        if (!add(pointer))
                            throw new IllegalStateException("Duplicate application result");
                        block = null;
                    }
                    finished = true;
                    return pointer;
                }
            }

            @Override
            public void close() {
                synchronized (owner) {
                    if (block != null && block.live)
                        owner.release(block.payload.address(), false);
                    block = null;
                    finished = true;
                }
            }
        }
    }

    // The JIT can grant one producer permission to return a frame block
    // when it has proved all reads and the exact freeing call. This is
    // deliberately separate from malloc/free and their ordinary ABI.
    static final class Results {
        private static final ThreadLocal<Results> active = new ThreadLocal<>();
        private final DataHeap owner = currentOwner();
        private final Results previous = active.get();
        private final java.util.Set<Long> live = new java.util.HashSet<>();
        private boolean armed;

        static void enter() {
            active.set(new Results());
        }

        private static Results scope() {
            var scope = active.get();
            if (scope == null || scope.owner != currentOwner())
                throw new IllegalStateException("No local-result scope for this task");
            return scope;
        }

        static void arm() {
            scope().armed = true;
        }

        static long allocate(long bytes) {
            var scope = active.get();
            if (scope == null || !scope.armed)
                return malloc(bytes, 0);
            scope().armed = false;
            long ptr = enterFrame(Math.toIntExact(bytes));
            if (ptr == 0)
                throw new OutOfMemoryError("HolyC temporary result");
            try {
                scope.live.add(ptr);
                return ptr;
            } catch (Throwable failure) {
                leaveFrame(ptr);
                throw failure;
            }
        }

        static boolean owns(long ptr) {
            var scope = active.get();
            return scope != null && scope.owner == currentOwner() && scope.live.contains(ptr);
        }

        static long release(long ptr) {
            var scope = scope();
            if (!scope.live.remove(ptr))
                throw new IllegalArgumentException("Not a live result of this invocation");
            leaveFrame(ptr);
            return 0;
        }

        static long exit(Throwable ignored, long value) {
            var scope = scope();
            try {
                for (long ptr : scope.live)
                    leaveFrame(ptr);
                return value;
            } finally {
                if (scope.previous == null)
                    active.remove();
                else
                    active.set(scope.previous);
            }
        }
    }

    // Thread-confined reusable frame pool per task scope. When no View or
    // Scratch reference escaped from a frame, reuse the Block directly;
    // otherwise allocate a fresh Block so escaped Views still observe !live.
    // Block.export() clears reusable so escaped raw segments still close.
    private static Block enterPooledFrame(Scope scope, int bytes, boolean scratch) {
        synchronized (scope.owner) {
            scope.owner.checkOpen();
            Block idle = scope.takeIdle(bytes);
            if (idle != null) {
                Block block;
                if (!scratch && !idle.viewed) {
                    block = idle;
                    block.live = true;
                } else {
                    block = new Block(idle.arena, idle.raw, idle.payload, idle.heap, idle.total,
                            idle.frameOwner, null);
                }
                block.payload.fill((byte) 0);
                block.heap.account(block.total);
                block.reusable = true;
                if (scratch)
                    block.viewed = true;
                scope.pushFrame(block);
                return block;
            }
        }
        long ptr = scope.owner.allocate(bytes, scope.defaultHeap, scope, false);
        if (ptr == 0)
            return null;
        Block created = scope.frames[scope.frameDepth - 1];
        if (created.total <= SMALL_TOTAL)
            created.reusable = true;
        if (scratch)
            created.viewed = true;
        return created;
    }

    static Scratch enterScratch(int bytes) {
        return enterPooledFrame(active(), bytes, true);
    }

    static long enterFrame(int bytes) {
        Block block = enterPooledFrame(active(), bytes, false);
        return block == null ? 0 : block.payload.address();
    }

    static void leaveFrame(long address) {
        Scope scope = active();
        scope.owner.release(scope, address, true);
    }

    public static long calloc(long bytes, long heapOrTask) {
        return malloc(bytes, heapOrTask); // MemorySegment allocations are zeroed.
    }

    private Block lookup(long ptr) {
        var local = findLocalFrame(ptr, true);
        return local != null ? local : indexedBase(ptr);
    }

    private Block indexedBase(long ptr) {
        Block block = blocks.get(ptr);
        if (block == null || !block.accessible())
            throw new IllegalArgumentException("Not a live allocation base in this Aiwnios data heap");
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
        if (ptr != 0) {
            Scope scope = active();
            scope.owner.release(scope, ptr, false);
        }
        return 0;
    }

    private void release(long ptr, boolean frame) {
        release(current.get(), ptr, frame);
    }

    private synchronized void release(Scope start, long ptr, boolean frame) {
        checkOpen();
        Scope ownerScope = null;
        Block block = null;
        if (frame) {
            for (Scope s = start; s != null; s = s.previous) {
                if (s.owner == this && s.frameDepth != 0) {
                    block = s.removeFrame(ptr);
                    if (block != null) {
                        ownerScope = s;
                        break;
                    }
                }
            }
        }
        if (block == null)
            block = indexedBase(ptr);
        if ((block.frameOwner != null) != frame)
            throw new IllegalArgumentException("Guest allocation and frame lifetimes cannot be exchanged");
        if (block.jobPins != 0)
            throw new IllegalStateException("Queued guest payload is still in use");
        if (ownerScope != null && block.reusable && ownerScope.stashIdle(block)) {
            block.heap.account(-block.total);
            return;
        }
        retire(block);
        block.heap.account(-block.total);
        if (ownerScope != null)
            return;
        if (!frame && block.taskBound)
            tasks.remove(ptr);
        for (int i = 0; i < recent.length; i++)
            if (recent[i] == block)
                recent[i] = null;
        blocks.remove(ptr);
    }

    /** Release all live data blocks, then all registered control handles. */
    @Override
    public synchronized void close() {
        checkOpen();
        if (Thread.currentThread() != owner)
            throw new IllegalStateException("Only the data-heap owner may close it");
        if (scopes != 0)
            throw new IllegalStateException("Close active data-heap scopes first");
        blocks.forEach(block -> {
            if (block.jobPins != 0)
                throw new IllegalStateException("Drain queued guest payloads first");
        });
        java.util.Arrays.fill(recent, null);
        tasks.clear();
        bootSymbols.clear();
        readOnly.clear();
        if (literalArena != null)
            literalArena.close();
        writableScalars.clear();
        blocks.forEach(this::retire);
        for (Heap heap : heaps.values())
            heap.arena.close();
        blocks.clear();
        heaps.clear();
        lastHeap = null;
        closed = true;
    }
}
