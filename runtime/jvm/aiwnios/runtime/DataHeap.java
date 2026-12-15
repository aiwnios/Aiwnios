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
    // Field-heavy loops repeatedly visit the same few live payloads.
    // Avoid a tree walk per element without weakening the exact extent
    // check. Cached entries share the allocator lock and lifetime.
    private final Block[] recent = new Block[8];
    // Most calls borrow one local and return before the next allocation.
    // Keep that live block out of the large address tree until another
    // frame displaces it. Memory and accounting are never cached on return.
    private Block lastFrame;
    private int nextRecent;
    private final NavigableMap<Long, StaticRead> readOnly = new TreeMap<>(Long::compareUnsigned);
    private final NavigableMap<Long, MemorySegment> writableScalars = new TreeMap<>(Long::compareUnsigned);
    private final Map<Long, TaskBinding> tasks = new HashMap<>();
    private final Thread owner = Thread.currentThread();
    private final long limit;
    // Physical budget: charge an entire page (including its empty slots) once.
    // The guest CTRL_USED field still counts just the live size classes.
    private long committed;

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
            if (next != null) next.prev = this;
            heap.pages[index] = this;
        }

        void unlink(Heap heap) {
            if (prev == null) heap.pages[index] = next;
            else prev.next = next;
            if (next != null) next.prev = prev;
            prev = next = null;
        }
    }

    private Page page(Heap heap, long total) {
        int index = Long.numberOfTrailingZeros(total) - 6; // classes 64 through 1024
        if (heap.pages[index] != null) return heap.pages[index];
        // The aligned prefix adds eight bytes; round the next slot up to 16.
        long stride = total + 16;
        if (SLOTS * stride > (limit - committed) / 2) return null;
        try {
            return new Page(index, stride);
        } catch (OutOfMemoryError unavailable) {
            return null; // Still allow the exact-size request to succeed.
        }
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
            } else if (page.available == 0) page.link(block.heap);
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
            control.set(ValueLayout.JAVA_LONG, CTRL_USED, used);
        }
    }

    // Ordinary blocks are either shared or guarded by checkOpen(). A frame
    // always has its own confined arena, even in a shared heap.
    private static final class Block {
        final Arena arena;
        final MemorySegment payload;
        final Heap heap;
        final long total;
        final Thread frameOwner;
        final Page page;
        boolean live = true;
        Block(Arena arena, MemorySegment payload, Heap heap, long total, Thread frameOwner, Page page) {
            this.arena = arena;
            this.payload = payload;
            this.heap = heap;
            this.total = total;
            this.frameOwner = frameOwner;
            this.page = page;
        }
        MemorySegment export() {
            if(page!=null) throw new IllegalArgumentException("Use a checked view for a guest allocation");
            return payload;
        }
        boolean accessible() { return frameOwner == null || frameOwner == Thread.currentThread(); }
        boolean contains(long ptr) { return Long.compareUnsigned(ptr - payload.address(), payload.byteSize()) < 0; }
    }

    private void spillFrame() {
        if (lastFrame != null) {
            blocks.put(lastFrame.payload.address(), lastFrame);
            lastFrame = null;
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
        if (lastFrame != null && lastFrame.heap == heap)
            release(lastFrame.payload.address(), true);
        java.util.Arrays.fill(recent, null);
        it = blocks.entrySet().iterator();
        while (it.hasNext()) {
            Block block = it.next().getValue();
            if (block.heap != heap) continue;
            retire(block);
            it.remove();
            heap.account(-block.total);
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
        return lookup(pointer).export();
    }

    // Checked remaining extent for an interior pointer. No allocator prefix
    // or unused capacity from a size class is part of the readable payload.
    synchronized MemorySegment allocationTail(long pointer) {
        var block=containingBlock(pointer);
        if(block==null) return null;
        var payload=block.export();
        long offset=pointer-payload.address();
        return offset==0 ? payload : payload.asSlice(offset);
    }

    /** No MemorySegment from a page leaves this wrapper. Every alias, even a
     * sliced one, retains the original allocation identity. Serialize each
     * access with Free and reject a retired slot even if its address is reused. */
    static final class View {
        private final DataHeap owner;
        private final Block token;
        private final MemorySegment bytes;
        private View(DataHeap owner,Block token,MemorySegment bytes) {
            this.owner=owner;this.token=token;this.bytes=bytes;
        }
        private MemorySegment checked() {
            if(token!=null && !token.live) throw new IllegalStateException("Expired guest allocation");
            return bytes;
        }
        long byteSize() {return bytes.byteSize();}
        View asSlice(long start,long size) {
            synchronized(owner){return new View(owner,token,checked().asSlice(start,size));}
        }
        byte get(ValueLayout.OfByte kind,long at) {synchronized(owner){return checked().get(kind,at);}}
        short get(ValueLayout.OfShort kind,long at) {synchronized(owner){return checked().get(kind,at);}}
        int get(ValueLayout.OfInt kind,long at) {synchronized(owner){return checked().get(kind,at);}}
        long get(ValueLayout.OfLong kind,long at) {synchronized(owner){return checked().get(kind,at);}}
        void set(ValueLayout.OfByte kind,long at,byte value) {synchronized(owner){checked().set(kind,at,value);}}
        void set(ValueLayout.OfShort kind,long at,short value) {synchronized(owner){checked().set(kind,at,value);}}
        void set(ValueLayout.OfInt kind,long at,int value) {synchronized(owner){checked().set(kind,at,value);}}
        void set(ValueLayout.OfLong kind,long at,long value) {synchronized(owner){checked().set(kind,at,value);}}
        void fill(byte value) {synchronized(owner){checked().fill(value);}}
        byte[] toArray(ValueLayout.OfByte kind) {synchronized(owner){return checked().toArray(kind);}}
        long mismatch(View other) {
            if(owner!=other.owner) throw new IllegalArgumentException("Foreign data heap");
            synchronized(owner){return checked().mismatch(other.checked());}
        }
        // Only independent FFM scopes may back a channel buffer directly.
        boolean grouped() {return token!=null && token.page!=null;}
        java.nio.ByteBuffer independentBuffer() {
            if(grouped()) throw new IllegalStateException("Cannot retain a shared page buffer");
            return bytes.asByteBuffer();
        }
        static void copy(View src,long from,MemorySegment dst,long to,long n) {
            synchronized(src.owner){MemorySegment.copy(src.checked(),from,dst,to,n);}
        }
        static void copy(View src,long from,View dst,long to,long n) {
            if(src.owner!=dst.owner) throw new IllegalArgumentException("Foreign data heap");
            synchronized(src.owner){MemorySegment.copy(src.checked(),from,dst.checked(),to,n);}
        }
        static void copy(MemorySegment src,long from,View dst,long to,long n) {
            synchronized(dst.owner){MemorySegment.copy(src,from,dst.checked(),to,n);}
        }
    }
    View view(MemorySegment bytes) {return new View(this,null,bytes);}
    synchronized View viewBase(long pointer) {
        checkOpen();
        var block = lookup(pointer);
        return new View(this, block, block.payload);
    }
    synchronized View viewTail(long pointer) {
        var block=containingBlock(pointer);
        if(block==null) return null;
        var bytes=block.payload;
        long offset=pointer-bytes.address();
        return new View(this,block,offset==0?bytes:bytes.asSlice(offset));
    }
    /** A pointer read from an ABI-declared field may only borrow ordinary
     * payloads of its own guest heap. Frames require an explicit root; in
     * particular an integer link cannot discover a private stack or heap. */
    synchronized View follow(View source,long address,long minimum) {
        if(source.owner!=this || source.token==null) return null;
        source.checked();
        var block=containingBlock(address);
        if(block==null || block.frameOwner!=null || block.heap!=source.token.heap ||
           !covers(block.payload,address,minimum)) return null;
        return new View(this,block,block.payload.asSlice(address-block.payload.address()));
    }

    synchronized long payloadSize(long pointer) {checkOpen();return lookup(pointer).payload.byteSize();}

    /** Validate a borrow without allocating a temporary slice per operand. */
    synchronized boolean containsRange(long pointer,long bytes) {
        return covers(containing(pointer),pointer,bytes);
    }

    private static boolean covers(MemorySegment payload,long pointer,long bytes) {
        if(payload==null || bytes<0) return false;
        long offset=pointer-payload.address();
        return offset>=0 && offset<payload.byteSize() && bytes<=payload.byteSize()-offset;
    }

    /** Three independently bounded views under one allocator lock. Adjacent
     * vertices often live in the same payload. Reuse its ownership check,
     * but never combine ranges or retain a segment beyond this validation. */
    synchronized boolean containsTriple(long a,long b,long c,long bytes) {
        var block=containing(c);
        if(!covers(block,c,bytes)) return false;
        if(!covers(block,b,bytes) && !covers(containing(b),b,bytes)) return false;
        return covers(block,a,bytes) || covers(containing(a),a,bytes);
    }

    private MemorySegment containing(long pointer) {
        var block=containingBlock(pointer);
        return block==null?null:block.payload;
    }

    private Block containingBlock(long pointer) {
        checkOpen();
        if (lastFrame != null && lastFrame.contains(pointer))
            return lastFrame.accessible() ? lastFrame : null;
        for (Block hit : recent)
            if (hit != null && hit.contains(pointer))
                return hit.accessible() ? hit : null;
        var entry = blocks.floorEntry(pointer);
        if (entry == null) return null;
        Block block = entry.getValue();
        if (!block.contains(pointer) || !block.accessible()) return null;
        recent[nextRecent++ & (recent.length-1)] = block;
        return block;
    }

    /** A scoped projection of original HCRT globals. Only the embedding can
     * publish storage, and the live compiler can only read its declared
     * bytes. Allocation, Free, stores and memory intrinsics never see it. */
    @FunctionalInterface
    interface StaticReader {
        long read(long address,int mode);
    }

    private record StaticRead(long address,long size,StaticReader reader) {}

    synchronized AutoCloseable publishReadOnly(long address,long size,StaticReader reader) {
        checkOpen();
        long end=Math.addExact(address,size);
        if(address<=0 || size<1 || size>(1L<<20))
            throw new IllegalArgumentException("Invalid guest read-only region");
        var before=readOnly.floorEntry(address);
        var after=readOnly.ceilingEntry(address);
        if((before!=null && before.getValue().address()+before.getValue().size()>address) ||
           (after!=null && after.getKey()<end))
            throw new IllegalArgumentException("Overlapping guest read-only regions");
        var publication=new StaticRead(address,size,java.util.Objects.requireNonNull(reader));
        readOnly.put(address,publication);
        return () -> {
            synchronized(DataHeap.this) {readOnly.remove(address,publication);}
        };
    }

    /** Publish host-owned storage for bounded scalar field reads and writes.
     * It never becomes a heap allocation or a target of Free or bulk intrinsics. */
    synchronized AutoCloseable publishScalars(MemorySegment segment) {
        checkOpen();
        long address=segment.address(), size=segment.byteSize(), end=Math.addExact(address,size);
        if(address<=0 || size<1 || size>(1L<<20) || segment.isReadOnly())
            throw new IllegalArgumentException("Invalid guest scalar region");
        var before=writableScalars.floorEntry(address);
        var after=writableScalars.ceilingEntry(address);
        if((before!=null && before.getKey()+before.getValue().byteSize()>address) ||
                (after!=null && after.getKey()<end))
            throw new IllegalArgumentException("Overlapping guest scalar regions");
        writableScalars.put(address,segment);
        return () -> { synchronized(DataHeap.this) { writableScalars.remove(address,segment); } };
    }

    /** Return the enclosing live region, not a new MemorySegment slice for
     * every scalar access. The caller must pass the original byte offset to
     * MemorySegment.get/set so its scope and full-width bounds are enforced. */
    private MemorySegment scalarStorage(long address) {
        var block=containing(address);
        if(block!=null) return block;
        var entry=writableScalars.floorEntry(address);
        if(entry==null || Long.compareUnsigned(address-entry.getKey(),entry.getValue().byteSize())>=0)
            return null;
        return entry.getValue();
    }

    synchronized long load(long addr,int mode) {
        var block=scalarStorage(addr);
        if(block==null) return readStatic(addr,mode);
        long offset=addr-block.address();
        return switch(mode) {
        case 1 -> Byte.toUnsignedLong(block.get(ValueLayout.JAVA_BYTE,offset));
        case 2 -> Short.toUnsignedLong(block.get(ValueLayout.JAVA_SHORT_UNALIGNED,offset));
        case 4 -> Integer.toUnsignedLong(block.get(ValueLayout.JAVA_INT_UNALIGNED,offset));
        case 8 -> block.get(ValueLayout.JAVA_LONG_UNALIGNED,offset);
        case 0x11 -> block.get(ValueLayout.JAVA_BYTE,offset);
        case 0x12 -> block.get(ValueLayout.JAVA_SHORT_UNALIGNED,offset);
        case 0x14 -> block.get(ValueLayout.JAVA_INT_UNALIGNED,offset);
        default -> throw new IllegalArgumentException("Unsupported HolyC load width");
        };
    }
    synchronized void store(long addr,long bits,int width) {
        var block=scalarStorage(addr);
        if(block==null)
            throw new IndexOutOfBoundsException("Live HolyC store is outside writable guest storage");
        long offset=addr-block.address();
        switch(width) {
        case 1 -> block.set(ValueLayout.JAVA_BYTE,offset,(byte)bits);
        case 2 -> block.set(ValueLayout.JAVA_SHORT_UNALIGNED,offset,(short)bits);
        case 4 -> block.set(ValueLayout.JAVA_INT_UNALIGNED,offset,(int)bits);
        case 8 -> block.set(ValueLayout.JAVA_LONG_UNALIGNED,offset,bits);
        default -> throw new IllegalArgumentException("Unsupported HolyC store width");
        }
    }

    synchronized long readStatic(long address,int mode) {
        checkOpen();
        int width=mode&15;
        if((mode&~31)!=0 || (width!=1 && width!=2 && width!=4 && width!=8))
            throw new IllegalArgumentException("Invalid guest static read width");
        var item=readOnly.floorEntry(address);
        if(item==null || Long.compareUnsigned(address-item.getKey(),item.getValue().size())>=0 ||
           item.getValue().size()-(address-item.getKey())<width)
            throw new IndexOutOfBoundsException("Live HolyC read is outside guest storage");
        return item.getValue().reader().read(address,mode);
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
        if (lookup(task).frameOwner != null) throw new IllegalArgumentException("A local frame cannot become a guest task");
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

    private synchronized long allocate(long bytes, long selector, boolean frame, boolean guest) {
        checkOpen();
        Heap heap = selectHeap(selector);
        if (bytes < 0) throw new IllegalArgumentException("Negative Aiwnios allocation size");
        if (bytes > Long.MAX_VALUE - ALIGNED_HEADER) return 0;
        long total = bytes + HEADER;
        if (total <= SMALL_TOTAL) total = Long.highestOneBit(total - 1) << 1;
        long reserved = total + ALIGNED_HEADER - HEADER;
        // A live guest obtains addresses, not raw FFM views. Host-visible
        // segments keep separate revocable scopes. Frames remain confined.
        Page page = guest && shared && total <= SMALL_TOTAL ? page(heap, total) : null;
        boolean fresh = page != null && page.available == -1;
        if (page == null && reserved > limit - committed) return 0;
        Arena arena = page != null ? page.arena : frame ? Arena.ofConfined() : arena();
        long ptr = 0;
        try {
            int slot = page == null ? 0 : Long.numberOfTrailingZeros(page.available);
            MemorySegment raw = page == null ? arena.allocate(reserved, 16)
                : page.cells.asSlice(slot * page.stride, reserved);
            // Fresh FFM allocations are already zero. Also clear recycled
            // headers and payloads so CAlloc never exposes a previous owner.
            if (page != null && !fresh) raw.fill((byte) 0);
            MemorySegment header = raw.asSlice(ALIGNED_HEADER - HEADER, HEADER);
            header.set(ValueLayout.JAVA_LONG, HEAP, heap.control.address());
            header.set(ValueLayout.JAVA_LONG, SIZE, total);
            ptr = raw.address() + ALIGNED_HEADER;
            var block = new Block(arena, raw.asSlice(ALIGNED_HEADER, bytes), heap, total,
                                  frame ? Thread.currentThread() : null, page);
            if (frame) {
                spillFrame();
                lastFrame = block;
            } else blocks.put(ptr, block);
            heap.account(total);
            if (page == null) committed += reserved;
            else {
                if (fresh) {
                    page.link(heap);
                    committed += page.cells.byteSize();
                }
                page.available &= ~(1L << slot);
                if (page.available == 0) page.unlink(heap);
            }
            return ptr;
        } catch (OutOfMemoryError e) {
            if (ptr != 0) {
                if (lastFrame != null && lastFrame.payload.address() == ptr) lastFrame = null;
                else blocks.remove(ptr);
            }
            if (page == null || fresh) arena.close();
            return 0;
        }
    }

    public static long malloc(long bytes, long heapOrTask) {
        if (bytes == 0) return 0;
        Scope scope = active();
        return scope.owner.allocate(bytes, heapOrTask == 0 ? scope.defaultHeap : heapOrTask, false,false);
    }

    /** Transactional allocation for a generated, non-yielding constructor.
     * Only modules importing objectPart participate. Regular malloc retains
     * the HolyC null-on-failure contract, including on untrusted inputs. */
    static final class Construction implements AutoCloseable {
        private static final ThreadLocal<Construction> current=new ThreadLocal<>();
        private final DataHeap owner=currentOwner();
        private final long[] addresses;
        private int count;
        Construction(int parts) {
            if(current.get()!=null || !Thread.holdsLock(owner))
                throw new IllegalStateException("Construction outside exclusive guest scope");
            addresses=new long[parts];
            current.set(this);
        }
        void commit() {
            if(count!=addresses.length) throw new IllegalStateException("Unexpected object layout");
            count=0;
        }
        @Override public void close() {
            current.remove();
            while(count>0) free(addresses[--count]);
        }
    }

    public static long objectPart(long bytes,long heapOrTask) {
        var scope=Construction.current.get();
        if(scope==null) return malloc(bytes,heapOrTask);
        if(scope.owner!=currentOwner() || scope.count==scope.addresses.length)
            throw new IllegalStateException("Unexpected object allocation");
        long address=malloc(bytes,heapOrTask);
        if(address==0) throw new IllegalStateException("Insufficient guest heap for object");
        scope.addresses[scope.count++]=address;
        return address;
    }

    /** Live HolyC returns addresses, never retained Java MemorySegments. */
    static long guestAlloc(long bytes,long heapOrTask) {
        if(bytes==0) return 0;
        var scope=active();
        return scope.owner.allocate(bytes,heapOrTask==0?scope.defaultHeap:heapOrTask,false,true);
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

        static void enter() { active.set(new Results()); }

        private static Results scope() {
            var scope = active.get();
            if (scope == null || scope.owner != currentOwner())
                throw new IllegalStateException("No local-result scope for this task");
            return scope;
        }

        static void arm() { scope().armed = true; }

        static long allocate(long bytes) {
            var scope = active.get();
            if (scope == null || !scope.armed) return malloc(bytes, 0);
            scope().armed = false;
            long ptr = enterFrame(Math.toIntExact(bytes));
            if (ptr == 0) throw new OutOfMemoryError("HolyC temporary result");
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
                for (long ptr : scope.live) leaveFrame(ptr);
                return value;
            } finally {
                if (scope.previous == null) active.remove();
                else active.set(scope.previous);
            }
        }
    }

    static long enterFrame(int bytes) {
        Scope scope = active();
        return scope.owner.allocate(bytes, scope.defaultHeap, true,false);
    }

    static void leaveFrame(long address) {
        active().owner.release(address, true);
    }

    public static long calloc(long bytes, long heapOrTask) {
        return malloc(bytes, heapOrTask); // MemorySegment allocations are zeroed.
    }

    private Block lookup(long ptr) {
        Block block = lastFrame != null && lastFrame.payload.address() == ptr ? lastFrame : blocks.get(ptr);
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
        if (ptr != 0) active().owner.release(ptr, false);
        return 0;
    }

    private synchronized void release(long ptr, boolean frame) {
        checkOpen();
        Block block = lookup(ptr);
        if ((block.frameOwner != null) != frame)
            throw new IllegalArgumentException("Guest allocation and frame lifetimes cannot be exchanged");
        retire(block);
        if (block == lastFrame) lastFrame = null;
        else {
            for (int i = 0; i < recent.length; i++) if (recent[i] == block) recent[i] = null;
            if (!frame) tasks.remove(ptr);
            blocks.remove(ptr);
        }
        block.heap.account(-block.total);
    }

    /** Release all live data blocks, then all registered control handles. */
    @Override public synchronized void close() {
        checkOpen();
        if (Thread.currentThread() != owner)
            throw new IllegalStateException("Only the data-heap owner may close it");
        if (scopes != 0) throw new IllegalStateException("Close active data-heap scopes first");
        if (lastFrame != null) release(lastFrame.payload.address(), true);
        java.util.Arrays.fill(recent, null);
        tasks.clear();
        readOnly.clear();
        writableScalars.clear();
        for (Block block : blocks.values()) retire(block);
        for (Heap heap : heaps.values()) heap.arena.close();
        blocks.clear();
        heaps.clear();
        closed = true;
    }
}
