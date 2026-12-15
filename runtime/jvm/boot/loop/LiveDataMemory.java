package aiwnios.runtime;

import air.runtime.NativeMemory;
import java.lang.foreign.ValueLayout;
import java.util.HashMap;
import java.util.HashSet;
import java.util.Map;
import java.util.TreeMap;

/** Checked bindings for memory operations issued by live-compiled code.
 * Only payloads in the calling guest's current heap context are eligible. */
public final class LiveDataMemory {
    private LiveDataMemory() {
    }

    private static DataHeap.View range(long addr, long width) {
        var tail = DataHeap.currentOwner().guestTail(addr);
        if (width < 0 || tail == null || tail.byteSize() < width)
            throw new IndexOutOfBoundsException("Live HolyC access is outside a guest allocation");
        return tail;
    }

    /** Memory ABI of --checked-memory AIR modules. Only the adapter may open
     * an invocation. A checked class outside this scope cannot dereference a
     * word. Each access uses a retained allocation identity, not a new lookup
     * by numeric address; Free + reuse of the same slot invalidates the view.
     * Pure direct calls in the closure inherit the same bounds. */
    public static final class Checked {
        private Checked() {
        }

        private static final int MAX_ARGV = 256; // AIR guest argument-vector ABI, not a JVM descriptor

        /** Record edges come from validated kernel-types.tsv, not from
         * guest-provided values. Recursive shapes are wired before publish. */
        static final class Shape {
            final long width;
            final HashMap<Long, Shape> fields = new HashMap<>();
            final HashSet<Long> code = new HashSet<>();
            final boolean slots;
            boolean graph;

            // Each segment describes an array of complete elements, not a
            // capability per slot. No 64-KiB frame or result limit changes.
            record Segment(long offset, long stride, Shape pointer, Shape embedded) {}

            TreeMap<Long, Segment> segments;

            Shape target(long offset) {
                if (segments == null)
                    return fields.get(slots ? offset % 8 : offset);
                var part = segments.floorEntry(offset).getValue();
                long at = (offset - part.offset()) % part.stride();
                if (part.embedded() != null)
                    return part.embedded().fields.get(at);
                return at == 0 ? part.pointer() : null;
            }

            boolean permits(long offset, long bytes) {
                if (offset < 0 || offset > width - bytes)
                    return false;
                var part = segments.floorEntry(offset).getValue();
                return bytes <= part.stride() - (offset - part.offset()) % part.stride();
            }

            Shape(long width) {
                this(width, false);
            }

            Shape(long width, boolean slots) {
                this.width = width;
                this.slots = slots;
            }

            static Shape slots(Shape target) {
                var s = new Shape(8, true);
                s.fields.put(0L, target);
                return s;
            }
        }

        private record Span(
                long address, DataHeap.View bytes, Shape shape, DataHeap.Projection projection, long size) {
            Span(long address, DataHeap.View bytes, Shape shape) {
                this(address, bytes, shape, null, bytes.byteSize());
            }

            Span(long address, DataHeap.View bytes) {
                this(address, bytes, null);
            }

            boolean covers(long p, int width) {
                long offset = p - address;
                return offset >= 0 && offset <= size - width;
            }
        }

        static final class Global {
            final DataHeap owner = DataHeap.currentOwner();
            final Span span;

            Global(long address, long size) {
                if (address == 0 || size < 1)
                    throw new IllegalArgumentException("Invalid guest data range");
                var view = owner.viewTail(address);
                span = view != null ? new Span(address, view.asSlice(0, size))
                                    : new Span(address, null, null, owner.projection(address, size), size);
            }
        }

        // Generated HcrtSymbols methods cannot be used as process-wide
        // address getters. Each root borrows just its own relocation set.
        static long global(String name) {
            var value = scope().globals.get(name);
            if (value == null)
                throw new IllegalStateException("Undeclared global reference: " + name);
            return value.span.address;
        }

        /** Only populated for graph: contracts. A link needs an aligned
         * *field offset* (the record itself can be packed), the exact I64
         * load, no preceding guest write to the slot, and a live same-guest
         * target. Keep the first view for the call, never renew on reuse. */
        private static final class Graph {
            final TreeMap<Long, Span> links = new TreeMap<>(Long::compareUnsigned);
            // Closed intervals of modified words. A bulk write must also
            // invalidate its *middle* pointer slots, but a framebuffer-sized
            // fill must not consume one graph entry per eight bytes.
            final TreeMap<Long, Long> changed = new TreeMap<>();
            // Code remains opaque even through an overlapping typed argument,
            // a partial load/store or a borrowed result crossing the slot.
            final java.util.TreeSet<Long> code = new java.util.TreeSet<>(Long::compareUnsigned);

            // Large arguments borrow only the described prefix of a heap
            // block. Keep its tail bound even through an untyped alias.
            private record Window(Span span, long tail) {}

            java.util.ArrayList<Window> windows;

            void mask(long address, Shape type) {
                for (long offset : type.code)
                    code.add(address + offset);
                if (code.size() > 65536)
                    throw new IllegalStateException("Guest code slot limit");
            }

            Span link(long address, DataHeap.View view, Shape type) {
                if (type != null && !type.code.isEmpty()) {
                    // This is a grant for one record. Do not expose an
                    // untyped tail that could contain more code fields.
                    view = view.asSlice(0, type.width);
                    mask(address, type);
                }
                var span = new Span(address, view, type);
                if (type != null && type.segments != null) {
                    if (windows == null)
                        windows = new java.util.ArrayList<>();
                    for (var w : windows) {
                        if (w.span.address == address && w.span.shape == type)
                            return w.span;
                        if (Long.compareUnsigned(w.span.address, address + view.byteSize()) < 0
                                && Long.compareUnsigned(address, w.span.address + w.tail) < 0)
                            throw new IllegalStateException("Ambiguous segmented guest arguments");
                    }
                    span = new Span(address, view.asSlice(0, type.width), type);
                    windows.add(new Window(span, view.byteSize()));
                }
                links.putIfAbsent(address, span);
                return span;
            }

            void data(long p, long width) {
                if (windows != null)
                    for (var w : windows) {
                        long offset = p - w.span.address;
                        if (offset > -width && offset < w.tail && !w.span.shape.permits(offset, width))
                            throw new IndexOutOfBoundsException("Outside guest record element");
                    }
                if (code.isEmpty())
                    return;
                var before = code.floor(p + width - 1);
                if (before != null && Long.compareUnsigned(p, before + 8) < 0)
                    throw new IllegalStateException("Guest code slot is not data");
            }

            int budget = 1 << 20;

            void write(long p, int width) {
                long first = p >>> 3, last = (p + width - 1) >>> 3;
                var prev = changed.floorEntry(first);
                if (prev != null && prev.getValue() + 1 >= first) {
                    if (prev.getValue() >= last)
                        return;
                    first = prev.getKey();
                    changed.remove(first);
                }
                for (var next = changed.ceilingEntry(first); next != null && next.getKey() <= last + 1;
                        next = changed.ceilingEntry(first)) {
                    last = Math.max(last, next.getValue());
                    changed.remove(next.getKey());
                }
                if (changed.size() >= 65536)
                    throw new IllegalStateException("Guest graph write limit");
                changed.put(first, last);
            }

            void follow(DataHeap owner, Span s, long p, long value) {
                if (value == 0 || s.shape == null)
                    return;
                var shape = s.shape;
                var target = shape.target(p - s.address);
                // Following a back-link to an embedded queue head can leave
                // a nearer view whose untyped tail covers a later sibling.
                // Only an already-borrowed record on the very same block
                // can supply the original declaration beyond that prefix.
                if (target == null && !shape.slots && shape.segments == null
                        && p - s.address >= shape.width) {
                    for (var entry = links.lowerEntry(s.address); entry != null;
                            entry = links.lowerEntry(entry.getKey())) {
                        var outer = entry.getValue();
                        long offset = p - outer.address;
                        if (offset > 65536 - 8 || !s.bytes.sameAllocation(outer.bytes))
                            break;
                        if (--budget < 0)
                            throw new IllegalStateException("Guest graph traversal limit");
                        if (outer.shape == null || outer.shape.slots || outer.shape.segments != null
                                || offset > outer.shape.width - 8)
                            continue;
                        target = outer.shape.fields.get(offset);
                        break;
                    }
                }
                if (target == null || target.segments != null)
                    return;
                if (--budget < 0)
                    throw new IllegalStateException("Guest graph traversal limit");
                // A packed pointer field can straddle two words.
                var write = changed.floorEntry((p + 7) >>> 3);
                if (write != null && write.getValue() >= (p >>> 3))
                    return;
                if (links.containsKey(value)) {
                    // Preserve the first lease even if a scalar alias came
                    // first; the typed read can only restrict that grant.
                    if (!target.code.isEmpty())
                        mask(value, target);
                    return;
                }
                var view = owner.follow(s.bytes, value, target.width);
                // Reading an unused null/sentinel pointer is legal. The
                // generated body's actual dereference must find a grant.
                if (view != null) {
                    if (links.size() >= 65536)
                        throw new IllegalStateException("Guest graph size limit");
                    link(value, view, target);
                }
            }

            Span find(long p, int width) {
                if (windows != null)
                    for (var w : windows)
                        if (w.span.covers(p, width))
                            return w.span;
                var entry = links.floorEntry(p);
                return entry != null && entry.getValue().covers(p, width) ? entry.getValue() : null;
            }
        }

        private record Frame(long raw, Span data, Frame next, boolean vector) {}

        private static final ThreadLocal<Scope> active = new ThreadLocal<>();

        // The JVM carrier for a callback is a word, never a data grant.
        // Generated helpers resolve only the caller's synchronous capabilities:
        // nested entries replace the scope and restore its predecessor on close.
        private record Callback(String abi, java.util.function.ToLongFunction<long[]> target) {}

        public static long invokeCallback(long token, String abi, long[] args) {
            var cb = scope().callbacks.get(token);
            if (cb == null || !cb.abi().equals(abi))
                throw new IllegalArgumentException("Unbound or incompatible image callback");
            return cb.target().applyAsLong(args);
        }

        /** A queue may retain the defining session's typed token and an
         * explicit data grant, never this synchronous callback adapter.
         * A frame, graph edge, opaque code slot or static projection does
         * not transfer ownership to another task. */
        static DataHeap.View queuedPayload(long token, String abi, long address) {
            var s = scope();
            var cb = s.callbacks.get(token);
            if (cb == null || !cb.abi().equals(abi))
                throw new IllegalArgumentException("Unbound or incompatible queued callback");
            if (address == 0)
                return null;
            for (var span : s.allowed) {
                if (span == null || span.shape != null || !span.covers(address, 1))
                    continue;
                if (s.graph != null)
                    s.graph.data(address, span.size - (address - span.address));
                return span.bytes.asSlice(address - span.address, span.size - (address - span.address));
            }
            throw new IllegalArgumentException("A queued job needs an explicit guest payload");
        }

        static final class Scope implements AutoCloseable {
            Map<Long, Callback> callbacks = Map.of();

            void bindCallback(long token, String abi, java.util.function.ToLongFunction<long[]> target) {
                if (scope() != this || token == 0)
                    throw new IllegalArgumentException("Invalid image callback");
                if (callbacks.isEmpty())
                    callbacks = new java.util.HashMap<>();
                var old = callbacks.putIfAbsent(token, new Callback(abi, target));
                if (old != null && !old.abi().equals(abi))
                    throw new IllegalArgumentException("Ambiguous image callback");
            }

            final DataHeap owner = DataHeap.currentOwner();
            final Scope previous = active.get();
            final Span[] allowed;
            final Graph graph;
            final Map<String, Global> globals;
            Frame top;
            private final DataHeap.GuestBlocks.Pending pending;
            private DataHeap.GuestBlocks.Access heap;

            void bindHeap(DataHeap.GuestBlocks.Access access) {
                if (scope() != this || pending != null || heap != null || access == null)
                    throw new IllegalStateException("Invalid guest heap contract");
                heap = access;
            }

            private Span fresh;

            long ownedResult(long pointer, long width) {
                if (scope() != this || pending == null || top != null)
                    throw new IllegalStateException("Invalid guest result scope");
                return pending.commit(pointer, width);
            }

            Scope(long[] widths, Object[] args) {
                this(widths, args, null);
            }

            Scope(long[] widths, Object[] args, Shape[] types) {
                this(widths, args, types, Map.of());
            }

            Scope(long[] widths, Object[] args, Shape[] types, Map<String, Global> globals) {
                this(widths, args, types, globals, null);
            }

            Scope(long[] widths, Object[] args, Shape[] types, Map<String, Global> globals,
                    DataHeap.GuestBlocks.Pending pending) {
                if (pending != null
                        && (!globals.isEmpty() || types != null
                                || java.util.Arrays.stream(widths).anyMatch(w -> w != 0)))
                    throw new IllegalStateException("An owned constructor cannot borrow inputs");
                this.pending = pending;
                this.globals = Map.copyOf(globals);
                for (var value : this.globals.values())
                    if (value.owner != owner)
                        throw new IllegalStateException("Foreign HCRT image");
                graph = types == null ? null : new Graph();
                allowed = new Span[widths.length];
                for (int i = 0; i < widths.length; i++)
                    if (widths[i] != 0) {
                        long address = (long) args[i];
                        // A null optional pointer grants no rights (even if other
                        // parameters are valid). Dereferencing it still fails.
                        if (address == 0)
                            continue;
                        var bytes = owner.inputTail(address);
                        if (widths[i] < 0 || bytes == null || bytes.byteSize() < widths[i])
                            throw new IndexOutOfBoundsException(
                                    "Live HolyC access is outside a guest allocation");
                        Shape type = types == null ? null : types[i];
                        if ((widths[i] > 65536 && (type == null || type.segments == null))
                                || (type != null && type.width != widths[i]))
                            throw new IllegalStateException("Guest graph root ABI mismatch");
                        allowed[i] =
                                graph == null ? new Span(address, bytes) : graph.link(address, bytes, type);
                    }
                active.set(this);
            }

            // The payload is a frame, never a data operand or a pointer
            // graph. An extra word does not authorize what it points at.
            long pack(long[] words) {
                if (scope() != this)
                    throw new IllegalArgumentException("Invalid guest varargs");
                long address = beginArgv(words.length);
                for (int i = 0; i < words.length; i++)
                    top.data.bytes.set(ValueLayout.JAVA_LONG_UNALIGNED, i * 8L, words[i]);
                return address;
            }

            @Override
            public void close() {
                if (scope() != this)
                    throw new IllegalStateException("Out-of-order checked memory scope");
                try {
                    while (top != null)
                        freeFrame(top.raw);
                } finally {
                    if (previous == null)
                        active.remove();
                    else
                        active.set(previous);
                }
            }
        }

        private static Scope scope() {
            Scope scope = active.get();
            if (scope == null || scope.owner != DataHeap.currentOwner())
                throw new IllegalStateException("Checked memory requires an active guest call");
            return scope;
        }

        private static Span borrow(long p, int width) {
            var scope = scope();
            if (scope.graph != null)
                scope.graph.data(p, width);
            for (var f = scope.top; f != null; f = f.next)
                if (f.data.covers(p, width))
                    return f.data;
            if (scope.fresh != null && scope.fresh.covers(p, width)) {
                scope.pending.check();
                return scope.fresh;
            }
            if (scope.graph != null) {
                var linked = scope.graph.find(p, width);
                if (linked != null)
                    return linked;
            }
            for (var span : scope.allowed)
                if (span != null && span.covers(p, width))
                    return span;
            for (var value : scope.globals.values())
                if (value.span.covers(p, width))
                    return value.span;
            throw new IndexOutOfBoundsException("Access outside checked HCRT operands");
        }

        // A frame, global or interior address is not an allocation grant.
        // Consult retained input/graph views only, never re-open by address.
        private static long heapOperation(long p, boolean release) {
            var call = scope();
            if (call.heap == null)
                throw new IllegalStateException("No guest heap contract");
            Span granted = call.graph == null ? null : call.graph.links.get(p);
            if (granted == null)
                for (var input : call.allowed)
                    if (input != null && input.address == p) {
                        granted = input;
                        break;
                    }
            return call.heap.apply(granted == null ? null : granted.bytes, p, release);
        }

        public static void freeOwned(long p) {
            heapOperation(p, true);
        }

        public static long sizeOwned(long p) {
            return heapOperation(p, false);
        }

        /** The only allocating edge in a checked leaf. Authority comes from
         * this creation site, not from resolving the returned word later. */
        public static long allocateResult(long size, long task) {
            var call = scope();
            if (call.pending == null)
                throw new IllegalStateException("No owned result contract");
            var view = call.pending.allocate(size, task);
            if (view == null)
                return 0;
            long address = view.address();
            call.fresh = new Span(address, view);
            return address;
        }

        /** Called at every generated pointer return, including direct calls
         * inside an AOT closure. Reuse an existing typed grant: looking up
         * the numeric result in the heap could silently change its parent,
         * authorize a stale/reused slot, or let a local escape its frame. */
        public static long borrowResult(long p, long parent, long width) {
            var active = scope();
            if (width <= 0 || width > 65536)
                throw new IllegalArgumentException("Invalid guest result width");
            if (p == 0)
                return 0;
            if (parent == 0 || Long.compareUnsigned(p, parent) < 0)
                throw new IndexOutOfBoundsException("Result precedes its guest parent");
            var span = borrow(parent, 1);
            if (span == active.fresh || span.projection != null || !span.covers(p, (int) width))
                throw new IndexOutOfBoundsException("Result outside its guest parent");
            for (var frame = active.top; frame != null; frame = frame.next)
                if (frame.data == span)
                    throw new IllegalStateException("Checked frame result");
            // asSlice validates the retained allocation's identity under
            // the heap lock, even when the slot was freed and recycled.
            if (active.graph != null)
                active.graph.data(p, width);
            span.bytes.asSlice(p - span.address, width);
            return p;
        }

        /** Checked argument storage for direct calls and synchronous callbacks.
         * A live callback reads through DataHeap rather than the checked view:
         * never expose the alignment slack of an ordinary AIR private frame. */
        public static long beginArgv(long count) {
            if (count < 0 || count > MAX_ARGV)
                throw new IllegalArgumentException("Invalid guest varargs count");
            var scope = scope();
            // The allocator provides a distinct base even for a zero-byte
            // payload. An empty argv must not grant even a byte via U8*.
            long address = DataHeap.enterFrame((int) count * Long.BYTES);
            if (address == 0)
                throw new OutOfMemoryError("HolyC argument vector");
            try {
                var data = new Span(address, DataHeap.currentOwner().viewBase(address));
                scope.top = new Frame(address, data, scope.top, true);
                return address;
            } catch (Throwable failure) {
                DataHeap.leaveFrame(address);
                throw failure;
            }
        }

        /** Entry guard for every variadic body, including a direct call inside
         * a checked closure. Skip private prologue spills, not an intervening
         * vector or a callback scope. Matching a readable range is insufficient:
         * the hidden parameters must designate this exact, still-live lease. */
        public static void requireArgv(long count, long address) {
            var f = scope().top;
            while (f != null && !f.vector)
                f = f.next;
            if (count < 0 || count > MAX_ARGV || f == null || f.data.address != address
                    || f.data.size != Long.BYTES * count)
                throw new IllegalArgumentException("Invalid guest argument vector");
            f.data.bytes.asSlice(0, f.data.size);
        }

        public static void endArgv(long address) {
            var f = scope().top;
            if (f == null || !f.vector || f.data.address != address)
                throw new IllegalStateException("Unbalanced guest argument vector");
            freeFrame(f.raw);
        }

        public static long allocateFrame(long size, long padding) {
            if (size < 1 || size > 65536 || padding < 0 || padding > 15)
                throw new IllegalArgumentException("Invalid checked frame");
            var scope = scope();
            long raw = DataHeap.enterFrame((int) (size + 15 + padding));
            if (raw == 0)
                throw new OutOfMemoryError("HolyC checked frame");
            try {
                long low = ((raw + 15) & ~15L) + padding;
                var frame = new Span(low, range(low, size).asSlice(0, size));
                scope.top = new Frame(raw, frame, scope.top, false);
                return raw;
            } catch (Throwable failure) {
                DataHeap.leaveFrame(raw);
                throw failure;
            }
        }

        public static void freeFrame(long raw) {
            var scope = scope();
            // The AIR catch-all frees its own private frame on an exception
            // before the outer Scope closes. Only compiler-created argument
            // vectors above that exact frame may be unwound with it.
            var target = scope.top;
            while (target != null && target.raw != raw && target.vector)
                target = target.next;
            if (target == null || target.raw != raw)
                throw new IllegalStateException("Unbalanced checked frame");
            while (scope.top != target) {
                DataHeap.leaveFrame(scope.top.raw);
                scope.top = scope.top.next;
            }
            scope.top = scope.top.next;
            DataHeap.leaveFrame(raw);
        }

        /** Native STK_ memory/string imports. All operations retain the
         * invoking scope's original views, including calls on stack locals.
         * Do not use range(): that would re-authorize arbitrary live data
         * by its numeric address and forget graph and global boundaries. */
        public static final class Memory {
            private Memory() {
            }

            private static int extent(long count, int stride) {
                if (count < 0 || count > Integer.MAX_VALUE / stride)
                    throw new IndexOutOfBoundsException("Invalid guest byte count");
                return (int) count * stride;
            }

            public static long MemCpy(long dst, long src, long count) {
                if (count == 0)
                    return dst;
                int n = extent(count, 1);
                var from = borrow(src, n);
                var to = writable(dst, n);
                if (from.projection == null && to.projection == null) {
                    DataHeap.View.copy(from.bytes, src - from.address, to.bytes, dst - to.address, n);
                } else
                    synchronized (scope().owner) {
                        // A boot projection is not a guest heap segment. Keep
                        // memmove overlap semantics and its access checks.
                        boolean backward = dst > src && dst - src < n;
                        for (int i = 0; i < n; i++) {
                            long off = backward ? n - 1 - i : i;
                            long b = octet(from, src + off);
                            if (to.projection == null)
                                to.bytes.set(ValueLayout.JAVA_BYTE, dst + off - to.address, (byte) b);
                            else
                                to.projection.set(dst + off, b, 1);
                        }
                    }
                return dst;
            }

            private static long fill(long dst, long value, long count, int stride) {
                if (count == 0 || (stride > 1 && count < 0))
                    return dst;
                int n = extent(count, stride);
                var to = writable(dst, n);
                if (to.projection == null)
                    fillBlock(to.bytes.asSlice(dst - to.address, n), value, stride);
                else
                    synchronized (scope().owner) {
                        for (int i = 0; i < n; i += stride)
                            to.projection.set(dst + i, value, stride);
                    }
                return dst;
            }

            public static long MemSet(long d, long v, long n) {
                return fill(d, v, n, 1);
            }

            public static long MemSetU16(long d, long v, long n) {
                return fill(d, v, n, 2);
            }

            public static long MemSetU32(long d, long v, long n) {
                return fill(d, v, n, 4);
            }

            public static long MemSetU64(long d, long v, long n) {
                return fill(d, v, n, 8);
            }

            public static long MemSetI64(long d, long v, long n) {
                return fill(d, v, n, 8);
            }

            private static int octet(Span span, long p) {
                if (!span.covers(p, 1))
                    throw new IndexOutOfBoundsException("Unterminated guest string");
                var graph = scope().graph;
                if (graph != null)
                    graph.data(p, 1);
                return span.projection == null ? span.bytes.get(ValueLayout.JAVA_BYTE, p - span.address) & 255
                                               : (int) span.projection.get(p, 1) & 255;
            }

            public static long StrLen(long p) {
                var s = borrow(p, 1);
                long n = 0;
                while (octet(s, p + n) != 0)
                    n++;
                return n;
            }

            public static long StrCpy(long dst, long src) {
                return MemCpy(dst, src, StrLen(src) + 1);
            }

            private static int fold(int b, boolean insensitive) {
                // HolyC strings are bytes. Use native C locale folding,
                // not Java Unicode case conversion or the default locale.
                return insensitive && b >= 'A' && b <= 'Z' ? b + 32 : b;
            }

            private static long compare(long a, long b, long count, boolean insensitive) {
                if (count == 0)
                    return 0;
                var left = borrow(a, 1);
                var right = borrow(b, 1);
                for (long i = 0; i != count; i++) {
                    int x = fold(octet(left, a + i), insensitive), y = fold(octet(right, b + i), insensitive);
                    if (x != y || x == 0)
                        return x - y;
                }
                return 0;
            }

            public static long StrCmp(long a, long b) {
                return compare(a, b, -1, false);
            }

            public static long StrNCmp(long a, long b, long n) {
                return compare(a, b, n, false);
            }

            public static long StrICmp(long a, long b) {
                return compare(a, b, -1, true);
            }

            public static long StrNICmp(long a, long b, long n) {
                return compare(a, b, n, true);
            }

            private static long match(long needle, long text, boolean insensitive) {
                var pat = borrow(needle, 1);
                var hay = borrow(text, 1);
                int first = fold(octet(pat, needle), insensitive);
                if (first == 0)
                    return text;
                for (long p = text;; p++) {
                    int b = fold(octet(hay, p), insensitive);
                    if (b == 0)
                        return 0;
                    if (b != first)
                        continue;
                    for (long j = 1;; j++) {
                        int c = fold(octet(pat, needle + j), insensitive);
                        if (c == 0)
                            return p;
                        if (c != fold(octet(hay, p + j), insensitive))
                            break;
                    }
                }
            }

            public static long StrMatch(long needle, long text) {
                return match(needle, text, false);
            }

            public static long StrIMatch(long needle, long text) {
                return match(needle, text, true);
            }
        }

        public static long loadI8(long p) {
            var s = borrow(p, 1);
            return s.projection == null ? s.bytes.get(ValueLayout.JAVA_BYTE, p - s.address)
                                        : s.projection.get(p, 0x11);
        }

        public static long loadI16(long p) {
            var s = borrow(p, 2);
            return s.projection == null ? s.bytes.get(ValueLayout.JAVA_SHORT_UNALIGNED, p - s.address)
                                        : s.projection.get(p, 0x12);
        }

        public static long loadI32(long p) {
            var s = borrow(p, 4);
            return s.projection == null ? s.bytes.get(ValueLayout.JAVA_INT_UNALIGNED, p - s.address)
                                        : s.projection.get(p, 0x14);
        }

        public static long load64(long p) {
            var s = borrow(p, 8);
            if (s.projection != null)
                return s.projection.get(p, 8);
            if (s.shape == null)
                return s.bytes.get(ValueLayout.JAVA_LONG_UNALIGNED, p - s.address);
            var active = scope();
            synchronized (active.owner) {
                long value = s.bytes.get(ValueLayout.JAVA_LONG_UNALIGNED, p - s.address);
                active.graph.follow(active.owner, s, p, value);
                return value;
            }
        }

        public static long loadU8(long p) {
            return loadI8(p) & 255L;
        }

        public static long loadU16(long p) {
            return loadI16(p) & 65535L;
        }

        public static long loadU32(long p) {
            return loadI32(p) & 0xffffffffL;
        }

        public static float loadF32(long p) {
            return Float.intBitsToFloat((int) loadI32(p));
        }

        public static double loadF64(long p) {
            var s = borrow(p, 8);
            return Double.longBitsToDouble(s.projection == null
                            ? s.bytes.get(ValueLayout.JAVA_LONG_UNALIGNED, p - s.address)
                            : s.projection.get(p, 8));
        }

        private static Span writable(long p, int width) {
            var s = borrow(p, width);
            var graph = scope().graph;
            if (graph != null)
                graph.write(p, width);
            return s;
        }

        public static void store8(long p, long n) {
            var s = writable(p, 1);
            if (s.projection != null)
                s.projection.set(p, n, 1);
            else
                s.bytes.set(ValueLayout.JAVA_BYTE, p - s.address, (byte) n);
        }

        public static void store16(long p, long n) {
            var s = writable(p, 2);
            if (s.projection != null)
                s.projection.set(p, n, 2);
            else
                s.bytes.set(ValueLayout.JAVA_SHORT_UNALIGNED, p - s.address, (short) n);
        }

        public static void store32(long p, long n) {
            var s = writable(p, 4);
            if (s.projection != null)
                s.projection.set(p, n, 4);
            else
                s.bytes.set(ValueLayout.JAVA_INT_UNALIGNED, p - s.address, (int) n);
        }

        public static void store64(long p, long n) {
            var s = writable(p, 8);
            if (s.projection != null)
                s.projection.set(p, n, 8);
            else
                s.bytes.set(ValueLayout.JAVA_LONG_UNALIGNED, p - s.address, n);
        }

        public static void storeF32(long p, float n) {
            store32(p, Float.floatToRawIntBits(n));
        }

        public static void storeF64(long p, double n) {
            store64(p, Double.doubleToRawLongBits(n));
        }
    }

    public static long MemCpy(long dst, long src, long count) {
        NativeMemory.copyFast(dst, src, count);
        return dst;
    }

    public static long MemCmp(long a, long b, long count) {
        for (long i = 0; i < count; i++) {
            int ca = (int) NativeMemory.loadU8(a + i);
            int cb = (int) NativeMemory.loadU8(b + i);
            if (ca != cb)
                return ca - cb;
        }
        return 0;
    }

    private static void fillBlock(DataHeap.View block, long value, int stride) {
        if (value == 0 || stride == 1)
            block.fill((byte) value);
        else
            for (long i = 0; i < block.byteSize(); i += stride) {
                switch (stride) {
                    case 2 -> block.set(ValueLayout.JAVA_SHORT_UNALIGNED, i, (short) value);
                    case 4 -> block.set(ValueLayout.JAVA_INT_UNALIGNED, i, (int) value);
                    case 8 -> block.set(ValueLayout.JAVA_LONG_UNALIGNED, i, value);
                    default -> throw new AssertionError("Invalid HolyC fill width");
                }
            }
    }

    public static long MemSet(long dst, long value, long count) {
        NativeMemory.setFast(dst, value, count);
        return dst;
    }

    public static long MemSetU16(long dst, long value, long count) {
        NativeMemory.fillU16(dst, value, count);
        return dst;
    }

    public static long MemSetU32(long dst, long value, long count) {
        NativeMemory.fillU32(dst, value, count);
        return dst;
    }

    public static long MemSetU64(long dst, long value, long count) {
        NativeMemory.fillU64(dst, value, count);
        return dst;
    }

    public static long Bt(long base, long index) {
        return NativeMemory.bitOp(base, index, 0);
    }

    public static long Bts(long base, long index) {
        return NativeMemory.bitOp(base, index, 2);
    }

    public static long Btr(long base, long index) {
        return NativeMemory.bitOp(base, index, 4);
    }

    public static long Btc(long base, long index) {
        return NativeMemory.bitOp(base, index, 6);
    }

    public static long LBEqu(long base, long index, long value) {
        return NativeMemory.bitOp(base, index, value == 0 ? 5 : 3);
    }

    public static long enterFrame(int bytes) {
        return NativeMemory.allocateZeroedFrame(bytes);
    }

    public static void leaveFrame(long address) {
        NativeMemory.freeFrame(address);
    }

    public static double loadF64(long addr) {
        return NativeMemory.loadF64(addr);
    }

    public static void storeF64(long addr, double value) {
        NativeMemory.storeF64(addr, value);
    }

    public static long loadU8(long addr) {
        return NativeMemory.loadU8(addr);
    }

    public static long loadU16(long addr) {
        return NativeMemory.loadU16(addr);
    }

    public static long loadU32(long addr) {
        return NativeMemory.loadU32(addr);
    }

    public static long loadI8(long addr) {
        return NativeMemory.loadI8(addr);
    }

    public static long loadI16(long addr) {
        return NativeMemory.loadI16(addr);
    }

    public static long loadI32(long addr) {
        return NativeMemory.loadI32(addr);
    }

    public static long load64(long addr) {
        if (addr == DataHeap.jiffiesAddress)
            return DataHeap.jiffiesClock.getAsLong();
        return NativeMemory.load64(addr);
    }

    public static void store8(long addr, long bits) {
        NativeMemory.store8(addr, bits);
    }

    public static void store16(long addr, long bits) {
        NativeMemory.store16(addr, bits);
    }

    public static void store32(long addr, long bits) {
        NativeMemory.store32(addr, bits);
    }

    public static void store64(long addr, long bits) {
        NativeMemory.store64(addr, bits);
    }

    public static long load(long addr, int mode) {
        long j = DataHeap.jiffiesAddress;
        if (j != 0 && Long.compareUnsigned(addr - j, Long.BYTES) < 0) {
            long now = DataHeap.jiffiesClock.getAsLong();
            if (addr == j && (mode & 15) == Long.BYTES)
                return now;
            NativeMemory.store64(j, now);
        }
        return NativeMemory.load(addr, mode);
    }

    public static void store(long addr, long bits, int width) {
        NativeMemory.store(addr, bits, width);
    }

    public static long atomicRmw(long addr, long mode, long opCode, long rhs) {
        int loadMode = (int) (mode & 31);
        int width = loadMode & 15;
        boolean returnOld = (mode & 32) != 0;
        var heap = DataHeap.currentOwner();
        synchronized (heap) {
            long old = heap.load(addr, loadMode);
            long next = switch ((int) opCode) {
                case 0 -> old + rhs;
                case 1 -> old - rhs;
                case 2 -> old & rhs;
                case 3 -> old | rhs;
                case 4 -> old ^ rhs;
                case 5 -> rhs;
                default -> throw new IllegalArgumentException("Unsupported atomic RMW op: " + opCode);
            };
            heap.store(addr, next, width);
            return returnOld ? old : heap.load(addr, loadMode);
        }
    }
}
