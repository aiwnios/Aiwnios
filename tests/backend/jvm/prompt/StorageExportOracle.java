package aiwnios.runtime;

import air.runtime.AirWordClass;
import java.lang.classfile.ClassFile;
import java.lang.classfile.instruction.InvokeInstruction;
import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;

/** Exercise the checked handles, not the unwrapped generated storage methods. */
public final class StorageExportOracle {
    private static void reject(MethodHandle method, Object... args) throws Throwable {
        try {
            method.invokeWithArguments(args);
        } catch (IndexOutOfBoundsException expected) {
            return;
        }
        throw new AssertionError("Incomplete guest operand accepted");
    }

    private static void vectors(MethodHandle sub) throws Throwable {
        try (var heap = DataHeap.shared(8192)) {
            long task = heap.registerHeap();
            try (var scope = heap.enter(task)) {
                long first = DataHeap.calloc(48, 0), second = first + 24;
                long out = DataHeap.enterFrame(24);
                try {
                    for (int i = 0; i < 3; i++) {
                        LiveDataMemory.storeF64(first + 8 * i, 10 + i);
                        LiveDataMemory.storeF64(second + 8 * i, 2 * i);
                    }
                    if ((long) sub.invokeExact(out, first, second) != out)
                        throw new AssertionError("Wrong result pointer");
                    reject(sub, out + 1, first, second);
                    reject(sub, out, second + 1, first);
                    reject(sub, out, first, second + 1);
                    reject(sub, out, first, Long.MAX_VALUE);
                    for (int i = 0; i < 3; i++)
                        if (LiveDataMemory.loadF64(out + 8 * i) != 10 - i)
                            throw new AssertionError("Bad vector result or partial write");
                    var failure = new java.util.concurrent.atomic.AtomicReference<Throwable>();
                    Thread.ofVirtual()
                            .start(() -> {
                                try (var other = heap.enter(task)) {
                                    reject(sub, out, first, second);
                                    reject(sub, first, out, second);
                                    reject(sub, first, second, out);
                                } catch (Throwable ex) {
                                    failure.set(ex);
                                }
                            })
                            .join();
                    if (failure.get() != null)
                        throw failure.get();
                    long alias = (long) sub.invokeExact(first, first, first);
                    if (alias != first || LiveDataMemory.loadF64(first) != 0)
                        throw new AssertionError("Aliased operands changed semantics");
                } finally {
                    DataHeap.leaveFrame(out);
                }
                reject(sub, first, second, out);
                DataHeap.free(first);
            }
        }
    }

    // Exercise every pointer slot in the vector module. The checked
    // target must reject short and stale records, not another accounting heap.
    private static void guardedVectors(java.util.List<KernelExports.Target> targets) throws Throwable {
        try (var heap = DataHeap.shared(1 << 20); var scope = heap.enter(heap.registerHeap())) {
            var a = new DataHeap.GuestBlocks();
            long local = DataHeap.enterFrame(24), stale = DataHeap.calloc(24, 0);
            try {
                long foreign = a.allocate(24, heap.registerHeap());
                DataHeap.free(stale);
                try (var other = heap.enter(heap.registerHeap())) {
                    var vectorClass = Class.forName("HcrtVectorMath");
                    var symbols = new java.util.HashSet<String>();
                    for (var m : vectorClass.getDeclaredMethods())
                        if (java.lang.reflect.Modifier.isPublic(m.getModifiers())
                                && java.lang.reflect.Modifier.isStatic(m.getModifiers()))
                            symbols.add(m.getName());
                    for (var target : targets) {
                        var fn = target.signature();
                        boolean vector = symbols.remove(fn.name());
                        if (target.checksRecords() != vector)
                            throw new AssertionError("Unexpected pointer policy: " + fn.name());
                        if (!vector)
                            continue;
                        var args = new Object[fn.args().size()];
                        for (int i = 0; i < args.length; i++) {
                            var arg = fn.args().get(i);
                            if (arg.depth() != 0)
                                args[i] = local;
                            else if (arg.carrier() == double.class)
                                args[i] = 1.0;
                            else
                                args[i] = 1L;
                        }
                        for (int i = 0; i < args.length; i++) {
                            var arg = fn.args().get(i);
                            if (arg.depth() == 0)
                                continue;
                            for (long bad :
                                    new long[] {0, stale, local + 25 - KernelTypes.recordBytes(arg.name())}) {
                                args[i] = bad;
                                reject(target.handle(), args);
                            }
                            args[i] = foreign;
                            target.handle().invokeWithArguments(args);
                            args[i] = local;
                        }
                    }
                    if (!symbols.isEmpty())
                        throw new AssertionError("Missing vectors " + symbols);
                }
                if (!a.release(foreign))
                    throw new AssertionError("Foreign vector owner lost the record");
            } finally {
                DataHeap.leaveFrame(local);
            }
        }
    }

    private static void readOnlyGlobals(DataHeap heap) throws Exception {
        try (var arena = java.lang.foreign.Arena.ofConfined()) {
            var bytes = arena.allocate(16, 8);
            long address = bytes.address();
            bytes.set(java.lang.foreign.ValueLayout.JAVA_LONG, 0, -13L);
            bytes.set(java.lang.foreign.ValueLayout.JAVA_DOUBLE, 8, 2.25);
            try (var scope =
                            heap.publishReadOnly(address, bytes.byteSize(), air.runtime.NativeMemory::load)) {
                if (LiveDataMemory.load(address, 8) != -13 || LiveDataMemory.load(address, 0x11) != -13
                        || LiveDataMemory.loadF64(address + 8) != 2.25)
                    throw new AssertionError("Wrong typed read of global view");
                try {
                    LiveDataMemory.load(address + 15, 2);
                    throw new AssertionError("Read outside a published global");
                } catch (IndexOutOfBoundsException expected) {
                }
                try {
                    LiveDataMemory.store(address, 0, 8);
                    throw new AssertionError("Write into host global permitted");
                } catch (IndexOutOfBoundsException expected) {
                }
            }
            try {
                LiveDataMemory.load(address, 8);
                throw new AssertionError("Closed global view remained readable");
            } catch (IndexOutOfBoundsException expected) {
            }
        }
    }

    private static void interiorScalars() {
        long base = DataHeap.calloc(17, 0);
        try {
            LiveDataMemory.store(base + 1, 0x80ff, 2);
            if (LiveDataMemory.load(base + 1, 2) != 0x80ff || LiveDataMemory.load(base + 1, 0x12) != -32513)
                throw new AssertionError("Unaligned signed or unsigned scalar read");
            LiveDataMemory.storeF64(base + 9, 3.5);
            if (LiveDataMemory.loadF64(base + 9) != 3.5)
                throw new AssertionError("F64 at payload end");
            try {
                LiveDataMemory.store(base + 10, 0, 8);
                throw new AssertionError("Truncated interior store");
            } catch (IndexOutOfBoundsException expected) {
            }
            if (LiveDataMemory.loadF64(base + 9) != 3.5)
                throw new AssertionError("Rejected store changed payload");
        } finally {
            DataHeap.free(base);
        }
        try {
            LiveDataMemory.load(base + 1, 2);
            throw new AssertionError("Interior access after Free");
        } catch (IndexOutOfBoundsException expected) {
        }
    }

    private static void writableGlobals(DataHeap heap, long allocation) throws Exception {
        try (var arena = java.lang.foreign.Arena.ofConfined()) {
            var bytes = arena.allocate(16, 8);
            long addr = bytes.address();
            try (var scope = heap.publishScalars(bytes)) {
                LiveDataMemory.store(addr + 3, 0xFEDC, 2);
                if (LiveDataMemory.load(addr + 3, 2) != 0xFEDC
                        || bytes.get(java.lang.foreign.ValueLayout.JAVA_SHORT_UNALIGNED, 3) != (short) 0xFEDC)
                    throw new AssertionError("Writable global offset was lost");
                LiveDataMemory.store(addr, 83, 1);
                LiveDataMemory.storeF64(addr + 8, 2.25);
                if (LiveDataMemory.load(addr, 1) != 83 || LiveDataMemory.loadF64(addr + 8) != 2.25)
                    throw new AssertionError("Wrong typed read of writable global");
                try {
                    LiveDataMemory.store(addr + 15, 0, 2);
                    throw new AssertionError("Store outside a published global");
                } catch (IndexOutOfBoundsException expected) {
                }
                try {
                    LiveDataMemory.MemCpy(addr, allocation, 1);
                    throw new AssertionError("Bulk write into published global");
                } catch (IndexOutOfBoundsException expected) {
                }
            }
            try {
                LiveDataMemory.store(addr, 0, 1);
                throw new AssertionError("Closed global view remained writable");
            } catch (IndexOutOfBoundsException expected) {
            }
        }
    }

    // Exercise the real AIR import path as well as the heap guard. Scalar
    // aliases use an address argument and must never become bound readers.
    private enum Source { RELOCATED, RAW, POINTER }

    private static MethodHandle emitRead(DataHeap.GlobalReads globals, String name, long p, int mode,
            boolean floating, Source source, boolean expect) throws Throwable {
        boolean direct = source != Source.POINTER;
        var type = floating ? AirWordClass.Type.F64 : AirWordClass.Type.I64;
        var arg = direct ? AirWordClass.Op.IMM : AirWordClass.Op.ARG;
        var load = floating ? AirWordClass.Op.FLOAD : AirWordClass.Op.LOAD;
        var code = List.of(
                new AirWordClass.Value(arg, 0, 0, direct ? p : 0), new AirWordClass.Value(load, 0, 0, mode));
        var block = new AirWordClass.Block(code, AirWordClass.Exit.RET, 1, 0, 0);
        var inputs = new ArrayList<>(List.of(new AirWordClass.Function(
                name, 1, 0, List.of(block), List.of(), type, List.of(AirWordClass.Type.I64), List.of())));
        var readers = new ArrayList<DataHeap.GlobalReads.Reader>();
        var relocations = source == Source.RELOCATED ? java.util.Set.of(code.getFirst())
                                                     : java.util.Set.<AirWordClass.Value>of();
        PromptHost.linkGlobalReads(globals, relocations, inputs, readers);
        if (readers.size() != (expect ? 1 : 0) || inputs.size() != 1 || !inputs.getFirst().calls().isEmpty())
            throw new AssertionError("Unexpected reader for " + name);
        var emitted = LoopHost.emit("TestRead", inputs, List.of(), List.of(), readers, true);
        String reader = floating ? "readDouble" : "readWord";
        String generic = floating ? "loadF64" : "load";
        assertOnlyCalls(emitted.bytes(), List.of(expect ? reader : generic));
        return MethodHandles.lookup().findStatic(emitted.type(), name,
                MethodType.methodType(floating ? double.class : long.class, long.class));
    }

    private static void assertOnlyCalls(byte[] bytes, List<String> expected) {
        var calls = new ArrayList<String>();
        for (var method : ClassFile.of().parse(bytes).methods())
            for (var insn : method.code().orElseThrow())
                if (insn instanceof InvokeInstruction call)
                    calls.add(call.name().stringValue());
        if (!calls.equals(expected))
            throw new AssertionError("Unexpected scalar bytecode calls: " + calls + " vs " + expected);
    }

    private static long offset() {
        return 40;
    }

    private static void mixedReadAndCall(DataHeap.GlobalReads globals, long p) throws Throwable {
        var reloc = new AirWordClass.Value(AirWordClass.Op.IMM, 0, 0, p);
        var load = new AirWordClass.Value(AirWordClass.Op.LOAD, 0, 0, 8);
        var code = List.of(reloc, load, new AirWordClass.Value(AirWordClass.Op.CALL, 0, 0, 0), load,
                new AirWordClass.Value(AirWordClass.Op.ADD, 1, 2, 0),
                new AirWordClass.Value(AirWordClass.Op.ADD, 3, 4, 0));
        var block = new AirWordClass.Block(code, AirWordClass.Exit.RET, 5, 0, 0);
        var inputs = new ArrayList<>(List.of(
                new AirWordClass.Function("Mixed", 0, 0, List.of(block),
                        List.of(new AirWordClass.Call(1, List.of()))),
                new AirWordClass.Function("Offset", 0, 0, List.of(), List.of())));
        var readers = new ArrayList<DataHeap.GlobalReads.Reader>();
        PromptHost.linkGlobalReads(globals, java.util.Set.of(reloc), inputs, readers);
        if (readers.size() != 1 || inputs.size() != 2 || inputs.getFirst().calls().size() != 1)
            throw new AssertionError("Linked read inflated callable imports");
        var offset = MethodHandles.lookup().findStatic(
                StorageExportOracle.class, "offset", MethodType.methodType(long.class));
        var emitted = LoopHost.emit("MixedGlobalAndImport", inputs, List.of(1), List.of(offset), readers, true);
        assertOnlyCalls(emitted.bytes(), List.of("readWord", "invokeExact", "readWord"));
        var result = MethodHandles.lookup().findStatic(emitted.type(), "Mixed", MethodType.methodType(long.class));
        if ((long) result.invokeExact() != 43 || (long) result.invokeExact() != 47)
            throw new AssertionError("Read result hoisted, cached or associated with the wrong class data");
    }

    private static void linkedGlobals() throws Throwable {
        var invalidRead = new AirWordClass.Value(AirWordClass.Op.LINKED_READ, 0, 0, 0);
        var invalidBlock = new AirWordClass.Block(List.of(invalidRead), AirWordClass.Exit.RET, 0, 0, 0);
        var invalid = new AirWordClass.Function("Unbound", 0, 0, List.of(invalidBlock), List.of());
        try {
            LoopHost.emit("InvalidGlobal", List.of(invalid), List.of(), List.of(), true);
            throw new AssertionError("Missing linked read binding accepted");
        } catch (IllegalArgumentException ex) {
            if (!ex.getMessage().contains("linked read"))
                throw ex;
        }
        try (var heap = DataHeap.shared(1 << 20); var scope = heap.enter(heap.registerHeap());
                var arena = java.lang.foreign.Arena.ofShared(); var globals = heap.new GlobalReads()) {
            long base = DataHeap.calloc(17, 0);
            globals.declare(base, 17);
            for (int mode : new int[] {1, 2, 4, 8, 0x11, 0x12, 0x14}) {
                long p = base + 17 - (mode & 15);
                var read = emitRead(globals, "Sample" + mode, p, mode, false, Source.RELOCATED, true);
                for (long value : new long[] {-123, 0, 51}) {
                    heap.store(p, value, mode & 15);
                    if ((long) read.invokeExact(0L) != heap.load(p, mode))
                        throw new AssertionError("Wrong linked width");
                }
            }
            var real = emitRead(globals, "Amplitude", base + 9, 8, true, Source.RELOCATED, true);
            LiveDataMemory.storeF64(base + 9, -3.25);
            if ((double) real.invokeExact(0L) != -3.25)
                throw new AssertionError("Linked F64");
            long signedNan = 0xfff8000000000033L;
            heap.store(base + 9, signedNan, 8);
            if (Double.doubleToRawLongBits((double) real.invokeExact(0L)) != signedNan)
                throw new AssertionError("Linked F64 changed the NaN payload");
            LiveDataMemory.storeF64(base + 9, -3.25);
            reject(emitRead(globals, "Truncated", base + 10, 8, false, Source.RELOCATED, false), 0L);
            emitRead(globals, "RawBits", base, 8, false, Source.RAW, false);
            var indirect = emitRead(globals, "Pointer", base, 8, false, Source.POINTER, false);
            if ((long) indirect.invokeExact(base + 9) != Double.doubleToRawLongBits(-3.25))
                throw new AssertionError("Pointer no longer follows its argument");
            globals.declare(base + 8, 9);
            emitRead(globals, "Ambiguous", base + 9, 8, false, Source.RELOCATED, false);

            var app = new DataHeap.GuestBlocks();
            {
                long p = app.allocate(8, 0);
                globals.declare(p, 8);
                var value = emitRead(globals, "Counter", p, 8, false, Source.RELOCATED, true);
                heap.store(p, 123, 8);
                try (var nested = heap.enter(heap.registerHeap())) {
                    if ((long) value.invokeExact(0L) != 123)
                        throw new AssertionError("Same guest lost a published global");
                }
                if ((long) value.invokeExact(0L) != 123)
                    throw new AssertionError("Lost owner");
                app.release(p);
                reject(value, 0L);
            }
            var bytes = arena.allocate(16, 8);
            DataHeap.free(base);
            reject(real, 0L);
            long addr = bytes.address();
            globals.declare(addr, 16);
            int[] reads = {0};
            var lease = heap.publishReadOnly(addr, 16, (p, mode) -> ++reads[0]);
            if (heap.inputTail(addr) != null)
                throw new AssertionError("Static reader exposed as guest memory");
            mixedReadAndCall(globals, addr);
            if (reads[0] != 4)
                throw new AssertionError("Linked read called its provider multiple times");
            reads[0] = 0;
            var tick = emitRead(globals, "Event", addr, 8, false, Source.RELOCATED, true);
            if ((long) tick.invokeExact(0L) != 1 || (long) tick.invokeExact(0L) != 2)
                throw new AssertionError("Cached mutable value");
            try (var peer = new DataHeap(8192); var nested = peer.enter(peer.registerHeap())) {
                try {
                    long ignored = (long) tick.invokeExact(0L);
                    throw new AssertionError("Foreign global binding");
                } catch (IllegalStateException expected) {
                }
            }
            try (var overlap = heap.publishScalars(bytes)) {
                heap.store(addr, 77, 8);
                if ((long) tick.invokeExact(0L) != 77 || reads[0] != 2)
                    throw new AssertionError("Wrong mapping precedence");
                emitRead(globals, "Overlap", addr, 8, false, Source.RELOCATED, false);
            }
            if ((long) tick.invokeExact(0L) != 3)
                throw new AssertionError("Reader not restored");
            var stale = emitRead(globals, "Sample", addr, 8, false, Source.RELOCATED, true);
            lease.close();
            reject(stale, 0L);
            try (var next = heap.publishReadOnly(addr, 16, (p, mode) -> 88)) {
                if ((long) stale.invokeExact(0L) != 88 || reads[0] != 3)
                    throw new AssertionError("Stale callback");
                globals.close();
                try {
                    long ignored = (long) stale.invokeExact(0L);
                    throw new AssertionError("Closed session");
                } catch (IllegalStateException expected) {
                }
            }
        }
    }

    private static void guestMemory() {
        try (var heap = DataHeap.shared(1 << 20); var scope = heap.enter(heap.registerHeap())) {
            long literal = heap.publishLiteral(new byte[] {'a', 'b', 0});
            if (heap.inputTail(literal + 3) != null || heap.viewTail(literal) != null)
                throw new AssertionError("Literal was writable or unbounded");
            try (var checked = new LiveDataMemory.Checked.Scope(new long[] {1}, new Object[] {literal + 1})) {
                if (LiveDataMemory.Checked.loadU8(literal + 1) != 'b')
                    throw new AssertionError("Interior literal input");
                try {
                    LiveDataMemory.Checked.store8(literal + 1, 'z');
                    throw new AssertionError("Modified guest literal");
                } catch (IllegalArgumentException | UnsupportedOperationException expected) {
                }
                try {
                    LiveDataMemory.Checked.loadU8(literal + 3);
                    throw new AssertionError("Read past literal");
                } catch (IndexOutOfBoundsException expected) {
                }
            }
            long head = DataHeap.guestAlloc(24, 0), node = DataHeap.guestAlloc(24, 0);
            LiveDataMemory.MemSetU64(head, 51, 3);
            LiveDataMemory.MemCpy(node, head, 24);
            if (LiveDataMemory.MemCmp(head, node, 24) != 0 || LiveDataMemory.Bts(node, 2) != 0
                    || LiveDataMemory.load(node, 8) != 55 || LiveDataMemory.load(head, 8) != 51)
                throw new AssertionError("Guest copy or bit operation crossed a slot boundary");
            DataHeap.free(node);
            try {
                LiveDataMemory.MemCpy(node, head, 8);
                throw new AssertionError("Bulk write to a released slot");
            } catch (IndexOutOfBoundsException expected) {
            }
            DataHeap.free(head);
        }
    }

    private static void matrixBorrows() throws Throwable {
        // Exercise the real argument filter without handing an unchecked
        // native method a pointer when testing invalid inputs.
        var id = HcrtMatrix.checked("Mat4x4IdentEqu", MethodHandles.identity(long.class));
        try (var heap = DataHeap.shared(1 << 20)) {
            long task = heap.registerHeap();
            try (var scope = heap.enter(task)) {
                var app = new DataHeap.GuestBlocks();
                {
                    long p = app.allocate(129, 0);
                    if ((long) id.invokeExact(p + 1) != p + 1)
                        throw new AssertionError("Interior matrix");
                    reject(id, p + 2);
                    try (var other = heap.enter(heap.registerHeap())) {
                        if ((long) id.invokeExact(p) != p)
                            throw new AssertionError("Matrix was hidden across guest tasks");
                    }
                    if (!app.release(p))
                        throw new AssertionError("Lost owner");
                    reject(id, p);
                }
                long frame = DataHeap.enterFrame(128);
                long raw = air.runtime.NativeMemory.allocateFrame(128, 0);
                long nativeFrame = (raw + 15) & ~15L;
                try {
                    if ((long) id.invokeExact(frame) != frame
                            || (long) id.invokeExact(nativeFrame) != nativeFrame)
                        throw new AssertionError("Frame matrix");
                    reject(id, frame + 1);
                    reject(id, nativeFrame + 1);
                    var error = new java.util.concurrent.atomic.AtomicReference<Throwable>();
                    Thread.ofVirtual()
                            .start(() -> {
                                try (var other = heap.enter(task)) {
                                    reject(id, frame);
                                    reject(id, nativeFrame);
                                } catch (Throwable e) {
                                    error.set(e);
                                }
                            })
                            .join();
                    if (error.get() != null)
                        throw error.get();
                    HcrtMatrix.set(frame, 0x55, 128);
                    HcrtMatrix.copy(nativeFrame, frame, 128);
                    HcrtMatrix.set(frame, 0, 128);
                    HcrtMatrix.copy(frame, nativeFrame, 128);
                    if (heap.load(frame + 120, 8) != 0x5555555555555555L)
                        throw new AssertionError("Matrix copy");
                } finally {
                    air.runtime.NativeMemory.freeFrame(raw);
                    DataHeap.leaveFrame(frame);
                }
                reject(id, frame);
                reject(id, nativeFrame);
            }
        }
    }

    public static void main(String[] args) throws Throwable {
        matrixBorrows();
        linkedGlobals();
        var loader = StorageExportOracle.class.getClassLoader();
        var methods = new HashMap<String, MethodHandle>();
        var targets = KernelExports.desktop(loader, Class.forName("HcrtGamePrimitives"));
        guardedVectors(targets);
        for (var entry : targets)
            methods.put(entry.signature().name(), entry.handle());
        vectors(methods.get("D3Sub"));
        guestMemory();
        try (var heap = new DataHeap(256L * 1024); var scope = heap.enter(heap.registerHeap())) {
            long left = DataHeap.calloc(8, 0), right = DataHeap.calloc(8, 0);
            interiorScalars();
            readOnlyGlobals(heap);
            writableGlobals(heap, left);
            LiveDataMemory.store(left, 51, 8);
            for (String name : new String[] {"SwapU8", "SwapU16", "SwapU32", "SwapI64"}) {
                int width = switch (name) {
                    case "SwapU8" -> 1;
                    case "SwapU16" -> 2;
                    case "SwapU32" -> 4;
                    default -> 8;
                };
                long truncated = right + 9 - width;
                reject(methods.get(name), left, truncated);
                reject(methods.get(name), truncated, left);
            }
            reject(methods.get("DCSymmetrySet"), right, 1L, 2L, 4L, 8L);
            reject(methods.get("DCReflect"), 0L, left, left, left);
            reject(methods.get("ClipLine"), left, left, right, right + 1, 0L, 0L, 10L, 10L);
            DataHeap.free(right);
            reject(methods.get("SwapI64"), left, right);
            if (LiveDataMemory.load(left, 8) != 51)
                throw new AssertionError("A rejected operation modified its first operand");
        }
        System.out.println("Storage exports rejected truncated and expired operands before writes.");
    }
}
