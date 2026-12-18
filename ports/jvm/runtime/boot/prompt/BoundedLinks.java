package aiwnios.runtime;

import air.runtime.NativeMemory;
import java.io.IOException;
import java.lang.classfile.*;
import java.lang.classfile.instruction.*;
import java.lang.constant.ClassDesc;
import java.lang.constant.MethodTypeDesc;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.lang.reflect.Modifier;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.security.MessageDigest;
import java.util.*;

/** Relink the already compiled AIR code of a trusted boot module directly onto
 * checked DataHeap memory (no separate GuestArena). Only memory/service imports
 * change; the original boot class is left untouched and the prompt never calls
 * its unchecked native memory ABI with live application data. */
public final class BoundedLinks {
    private static final String ALLOC = "aiwnios/runtime/DataHeap.objectPart:(JJ)J";
    private static final String FREE = "aiwnios/runtime/HcrtDolDoc.free:(J)V";
    private static final ClassDesc RUNTIME = BoundedLinks.class.describeConstable().orElseThrow();
    private static final java.lang.constant
            .DirectMethodHandleDesc KERNEL_BOOTSTRAP = java.lang.constant.MethodHandleDesc.ofMethod(
            java.lang.constant.DirectMethodHandleDesc.Kind.STATIC, ClassDesc.of("aiwnios.runtime.KernelHost"),
            "bootstrap",
            MethodTypeDesc.ofDescriptor(
                    "(Ljava/lang/invoke/MethodHandles$Lookup;Ljava/lang/String;Ljava/lang/invoke/MethodType;)Ljava/lang/invoke/CallSite;"));

    static String frameShadowRuntimeName(InvokeInstruction edge) {
        if (edge.opcode() != Opcode.INVOKESTATIC
                || !edge.owner().asInternalName().equals("air/runtime/NativeMemory"))
            return null;
        return switch (edge.name().stringValue() + ":" + edge.type().stringValue()) {
            case "frameWordRaw:(J)J" -> "loadAligned64";
            case "storeFrameWordRaw:(JJ)V" -> "storeAligned64";
            case "frameWordExtract:(JII)J" -> "frameWordExtract";
            case "frameWordMerge:(JJII)J" -> "frameWordMerge";
            default -> null;
        };
    }

    public static long frameWordExtract(long word, int byteOffset, int mode) {
        return air.runtime.NativeMemory.frameWordExtract(word, byteOffset, mode);
    }

    public static long frameWordMerge(long word, long value, int byteOffset, int width) {
        return air.runtime.NativeMemory.frameWordMerge(word, value, byteOffset, width);
    }

    private static final Set<String> SESSION_KERNEL =
            Set.of("PutChars", "CmpCtrlNew", "CmpCtrlDel", "Lex", "PrsKeyWord");

    private static byte[] projectKernel(ClassModel klass) {
        ClassTransform edit = (builder, element) -> {
            if (element instanceof ClassFileVersion) {
                builder.withVersion(ClassFile.JAVA_24_VERSION, 0);
            } else if (element instanceof MethodModel self) {
                builder.transformMethod(self, MethodTransform.transformingCode((code, item) -> {
                    if (!(item instanceof InvokeInstruction edge) || edge.opcode() != Opcode.INVOKESTATIC) {
                        code.with(item);
                        return;
                    }
                    var owner = edge.owner().asInternalName();
                    var name = edge.name().stringValue();
                    var type = edge.typeSymbol();
                    var shadow = frameShadowRuntimeName(edge);
                    if (shadow != null) {
                        code.invokestatic(RUNTIME, shadow, type);
                    } else if (owner.equals("air/runtime/NativeMemory") || owner.equals("air/runtime/TaskContext")
                            || owner.equals("air/runtime/ModuleBlobs")) {
                        code.invokestatic(RUNTIME, name, type);
                    } else if (owner.startsWith("HcrtKernel_") && SESSION_KERNEL.contains(name)) {
                        // An HCRT call can use the current terminal's output and
                        // managed lexer even if AOT linked it directly.
                        code.invokedynamic(
                                java.lang.constant.DynamicCallSiteDesc.of(KERNEL_BOOTSTRAP, name, type));
                    } else if (owner.equals("aiwnios/runtime/KernelHost")) {
                        // Cmp can emit a recursive call as an unresolved import.
                        // Keep the exact self-edge inside this projected method:
                        // re-entering the public ABI can revalidate an internal
                        // callback as if it came from an external caller.
                        if (self.methodName().equalsString(name) && self.methodTypeSymbol().equals(type))
                            code.invokestatic(klass.thisClass().asSymbol(), name, type);
                        else
                            code.invokedynamic(
                                    java.lang.constant.DynamicCallSiteDesc.of(KERNEL_BOOTSTRAP, name, type));
                    } else {
                        code.with(item);
                    }
                }));
            } else {
                builder.with(element);
            }
        };
        return ClassFile.of(ClassFile.ConstantPoolSharingOption.NEW_POOL).transformClass(klass, edit);
    }

    private enum Route { SELF, RUNTIME, VALUE, UNAVAILABLE }

    private static String key(InvokeInstruction edge) {
        return edge.owner().asInternalName() + "." + edge.name().stringValue() + ":"
                + edge.type().stringValue();
    }

    private static Route route(String owner, InvokeInstruction edge) {
        if (edge.opcode() != Opcode.INVOKESTATIC) {
            if (edge.opcode() == Opcode.INVOKESPECIAL
                    && Set.of("java/lang/IndexOutOfBoundsException.<init>:()V",
                                  "java/lang/ArithmeticException.<init>:()V")
                            .contains(key(edge)))
                return Route.VALUE;
            throw new IllegalStateException("Unexpected nonstatic AIR edge " + key(edge));
        }
        if (owner.equals(edge.owner().asInternalName()))
            return Route.SELF;
        if (frameShadowRuntimeName(edge) != null)
            return Route.RUNTIME;
        return switch (key(edge)) {
            case ALLOC, FREE, "aiwnios/runtime/HcrtDolDoc.copy:(JJJ)J",
                    "aiwnios/runtime/HcrtDolDoc.allocSize:(J)J",
                    "aiwnios/runtime/HcrtDolDoc.stringCopy:(JJ)J", "aiwnios/runtime/HcrtDolDoc.blkdev:()J",
                    "aiwnios/runtime/HcrtDolDoc.length:(J)J",
                    "aiwnios/runtime/HcrtDolDoc.checkViewerPath:(JJ)V",
                    "air/runtime/ModuleBlobs.address:(Ljava/lang/Class;ILjava/lang/String;I)J",
                    "HcrtCompiledGraphics.DCDel:(J)V", "air/runtime/TaskContext.load:(IJ)J",
                    "air/runtime/NativeMemory.allocateFrame:(JJ)J", "air/runtime/NativeMemory.freeFrame:(J)V",
                    "air/runtime/NativeMemory.loadAligned64:(J)J", "air/runtime/NativeMemory.storeAligned64:(JJ)V",
                    "air/runtime/NativeMemory.load64:(J)J", "air/runtime/NativeMemory.loadI32:(J)J",
                    "air/runtime/NativeMemory.loadU32:(J)J", "air/runtime/NativeMemory.loadI16:(J)J",
                    "air/runtime/NativeMemory.loadU16:(J)J", "air/runtime/NativeMemory.loadI8:(J)J",
                    "air/runtime/NativeMemory.loadU8:(J)J", "air/runtime/NativeMemory.loadF64:(J)D",
                    "air/runtime/NativeMemory.store64:(JJ)V", "air/runtime/NativeMemory.store32:(JJ)V",
                    "air/runtime/NativeMemory.store16:(JJ)V", "air/runtime/NativeMemory.store8:(JJ)V",
                    "air/runtime/NativeMemory.storeF64:(JD)V", "air/runtime/NativeMemory.bitOp:(JJI)J",
                    "air/runtime/NativeMemory.bitOpFrame:(JJIJJ)J",
                    "air/runtime/NativeMemory.copySmall:(JJI)V",
                    "air/runtime/NativeMemory.setSmall:(JII)V",
                    "air/runtime/NativeMemory.compareSmall:(JJI)J",
                    "air/runtime/NativeMemory.vectorBits:(JJJI)J",
                    "air/runtime/NativeMemory.nonNullAddress:(J)J",
                    "air/runtime/NativeMemory.copyFrameArgs:(JJJJ)[J" ->
                Route.RUNTIME;
            case "aiwnios/runtime/HcrtTaskRuntime.breakUnlock:(J)J", "HcrtCompiledGraphics.Blink:(D)J",
                    "aiwnios/runtime/HcrtDolDoc.leftClick:()J", "aiwnios/runtime/HcrtDolDoc.seconds:()D",
                    "java/lang/Double.doubleToRawLongBits:(D)J", "java/lang/Double.longBitsToDouble:(J)D",
                    "java/lang/Long.compareUnsigned:(JJ)I", "java/lang/Math.abs:(J)J",
                    "java/lang/Math.min:(JJ)J", "java/lang/Math.max:(JJ)J" ->
                Route.VALUE;
            default -> Route.UNAVAILABLE;
        };
    }

    private record Trap(String name, MethodTypeDesc type) {}

    private static byte[] project(ClassModel klass, String target) {
        var traps = new LinkedHashMap<String, Trap>();
        var next = ClassDesc.of(target);
        var original = klass.thisClass().asInternalName();
        var edit =
                ClassTransform
                        .transformingMethodBodies((code, item) -> {
                            if (item instanceof InvokeDynamicInstruction || item instanceof FieldInstruction)
                                throw new IllegalStateException("Unexpected AIR instruction in " + original);
                            if (item instanceof ConstantInstruction.LoadConstantInstruction load
                                    && load.constantValue() instanceof ClassDesc type
                                    && type.descriptorString().equals("L" + original + ";")) {
                                code.ldc(next);
                                return;
                            }
                            if (!(item instanceof InvokeInstruction edge)) {
                                code.with(item);
                                return;
                            }
                            var name = edge.name().stringValue();
                            var type = edge.typeSymbol();
                            switch (route(original, edge)) {
                                case SELF -> code.invokestatic(next, name, type);
                                case RUNTIME -> {
                                    var shadow = frameShadowRuntimeName(edge);
                                    code.invokestatic(RUNTIME, shadow == null ? name : shadow, type);
                                }
                                case VALUE -> code.with(item);
                                case UNAVAILABLE -> {
                                    // A UI, device, file or callback edge in an untaken branch
                                    // does not prevent linking. Executing it always fails closed.
                                    var trap = traps.computeIfAbsent(
                                            key(edge), k -> new Trap("$missing" + traps.size(), type));
                                    code.invokestatic(next, trap.name(), trap.type());
                                }
                            }
                        })
                        .andThen(ClassTransform.endHandler(builder -> {
                            var failure = ClassDesc.of("java.lang.UnsupportedOperationException");
                            traps.forEach((edge, stub)
                                                  -> builder.withMethodBody(stub.name(), stub.type(),
                                                          Modifier.PRIVATE | Modifier.STATIC,
                                                          c
                                                          -> c.new_(failure)
                                                                  .dup()
                                                                  .ldc("Unlinked service " + edge)
                                                                  .invokespecial(failure, "<init>",
                                                                          MethodTypeDesc.ofDescriptor(
                                                                                  "(Ljava/lang/String;)V"))
                                                                  .athrow()));
                        }));
        return ClassFile.of(ClassFile.ConstantPoolSharingOption.NEW_POOL).transformClass(klass, next, edit);
    }

    private static String digest(byte[] bytes) {
        try {
            return "heap:" + HexFormat.of().formatHex(MessageDigest.getInstance("SHA-256").digest(bytes));
        } catch (java.security.NoSuchAlgorithmException e) {
            throw new AssertionError(e);
        }
    }

    private static boolean scalar(KernelExports.Type type) {
        return type.depth() == 0 && type.raw() >= 1 && type.raw() <= 8 && (type.flags() & ~1) == 0;
    }

    private static boolean record(KernelExports.Type t) {
        return t.depth() == 1 && t.raw() == 9 && t.flags() == 0 && !t.name().equals("CTask");
    }

    private static boolean eligible(KernelExports.Prototype fn, boolean constructor) {
        if ((fn.flags() & 0x3f00) != 0)
            return false;
        if (constructor)
            return record(fn.result())
                    && fn.args().stream().allMatch(t
                            -> scalar(t)
                                    || (t.flags() & ~1) == 0 && t.depth() == 1
                                            && (t.name().equals("U8i") && t.raw() == 2
                                                    || t.name().equals("CTask") && t.raw() == 9));
        return fn.result().carrier() == void.class && !fn.args().isEmpty() && record(fn.args().getFirst())
                && fn.args().stream().skip(1).allMatch(BoundedLinks::scalar);
    }

    // Initial cohort: record-producing allocators and their release
    // methods. Their ABIs are derived from the native compiler's type table.
    public static void main(String[] args) throws Exception {
        var root = Path.of(args[0]);
        var file = root.resolve("hcrt-auto.tsv");
        if (!Files.exists(file))
            return;
        var source = new HashSet<String>();
        for (var line : Files.readAllLines(Path.of(args[1])))
            source.add(line.split("\t", -1)[0]);
        for (var line : Files.readAllLines(Path.of(args[2])))
            source.remove(line.split("\t", -1)[0]);
        var rows = Files.readAllLines(file, StandardCharsets.US_ASCII);
        var pending = new HashMap<String, Integer>();
        for (int i = 1; i < rows.size(); i++) {
            var f = rows.get(i).split("\t", -1);
            if (source.contains(f[0]) && Set.of("compiler-rejected", "blocked-dependency").contains(f[2]))
                pending.put(f[0], i);
        }
        var enrolled = new TreeSet<String>();
        try (var files = Files.list(root)) {
            for (var path :
                    files.filter(p -> p.getFileName().toString().matches("HcrtCompiled[A-Za-z0-9_]+[.]class"))
                            .sorted()
                            .toList()) {
                var klass = ClassFile.of().parse(path);
                var owner = klass.thisClass().asInternalName();
                if (!path.getFileName().toString().equals(owner + ".class"))
                    throw new IllegalStateException("Wrong AIR owner");
                var records = new HashSet<String>();
                var release = new TreeMap<String, String>();
                var names = new TreeSet<String>();
                for (var method : klass.methods()) {
                    String name = method.methodName().stringValue();
                    if (!pending.containsKey(name) || !Modifier.isPublic(method.flags().flagsMask())
                            || !Modifier.isStatic(method.flags().flagsMask()) || method.code().isEmpty())
                        continue;
                    KernelExports.Prototype fn;
                    try {
                        fn = KernelExports.signature(name);
                        fn.defaults();
                    } catch (IllegalStateException absent) {
                        continue;
                    }
                    if (!method.methodType().stringValue().equals(fn.descriptor().descriptorString()))
                        continue;
                    boolean constructor = eligible(fn, true);
                    if (!constructor && !eligible(fn, false))
                        continue;
                    boolean approved = true, alloc = false, free = false;
                    for (var item : method.code().orElseThrow())
                        if (item instanceof InvokeInstruction edge) {
                            alloc |= key(edge).equals(ALLOC);
                            free |= key(edge).equals(FREE);
                            if (route(owner, edge) == Route.UNAVAILABLE)
                                approved = false;
                        }
                    if (!approved)
                        continue;
                    if (constructor && alloc) {
                        names.add(name);
                        records.add(fn.result().name());
                    } else if (!constructor && free)
                        release.put(name, fn.args().getFirst().name());
                }
                if (names.isEmpty())
                    continue;
                release.forEach((name, type) -> {
                    if (records.contains(type))
                        names.add(name);
                });
                String target = "HcrtBounded_" + owner.substring("HcrtCompiled".length());
                var bytes = project(klass, target);
                var fingerprint = digest(bytes);
                Files.write(root.resolve(target + ".class"), bytes);
                for (var name : names) {
                    if (!enrolled.add(name))
                        throw new IllegalStateException("Duplicate bounded AIR body " + name);
                    rows.set(pending.get(name), String.join("\t", name, target, "emitted", fingerprint));
                }
            }
        }
        Files.write(file, rows, StandardCharsets.US_ASCII);
        System.out.println("Bounded automatic AIR exports: " + enrolled);
        var kernelManifest = root.resolve("hcrt-kernel.tsv");
        if (Files.exists(kernelManifest)) {
            int projected = 0;
            try (var files = Files.list(root)) {
                for (var path :
                        files.filter(p -> p.getFileName().toString().matches("HcrtKernel_[0-9]+[.]class"))
                                .sorted()
                                .toList()) {
                    var klass = ClassFile.of().parse(path);
                    Files.write(path, projectKernel(klass));
                    projected++;
                }
            }
            System.out.println("Projected HcrtKernel classes onto DataHeap: " + projected);
        }
    }

    static KernelExports.Target bind(ClassLoader loader, KernelExports.Prototype fn, String owner,
            String fingerprint) throws ReflectiveOperationException {
        if (!owner.matches("HcrtBounded_[A-Za-z0-9_]+") || !(eligible(fn, true) || eligible(fn, false)))
            throw new IllegalStateException("Invalid bounded export " + fn.name());
        try (var in = loader.getResourceAsStream(owner + ".class")) {
            if (in == null || !fingerprint.equals(digest(in.readAllBytes())))
                throw new IllegalStateException("Invalid bounded AIR module " + owner);
        } catch (IOException e) {
            throw new IllegalStateException(e);
        }
        var body = MethodHandles.publicLookup().findStatic(
                Class.forName(owner, false, loader), fn.name(), fn.descriptor());
        var adapter = MethodHandles.lookup().findStatic(BoundedLinks.class, "invoke",
                MethodType.methodType(
                        Object.class, MethodHandle.class, KernelExports.Prototype.class, Object[].class));
        return KernelExports.target(fn.name(),
                MethodHandles.insertArguments(adapter, 0, body, fn)
                        .asCollector(Object[].class, fn.args().size())
                        .asType(fn.descriptor()));
    }

    private static Object invoke(MethodHandle body, KernelExports.Prototype fn, Object[] args)
            throws Throwable {
        return PromptHost.callBounded(body, fn, args);
    }

    // ---- Checked DataHeap runtime for projected AIR modules ----

    private record LiteralKey(Class<?> owner, int index) {}

    /** Per-session cache for read-only literal blobs and blkdev projection in DataHeap. */
    static final class Cache {
        final HashMap<LiteralKey, Long> literals = new HashMap<>();
        long blkdevAddress;
        long blkdevTmpValue;
    }

    private static final class Call {
        final DataHeap owner;
        final DataHeap.GuestBlocks application;
        final Cache cache;
        final long task, flags, breakBit;
        final String creating;
        final ArrayDeque<Long> frames = new ArrayDeque<>();
        final ArrayList<Long> created = new ArrayList<>();
        final HashSet<Long> createdSet = new HashSet<>();
        final LinkedHashSet<Long> pendingFrees = new LinkedHashSet<>();
        final HashMap<Long, byte[]> savedBlocks = new HashMap<>();
        final HashMap<Long, byte[]> inputs = new HashMap<>();
        int budget = 1_000_000;

        Call(DataHeap owner, DataHeap.GuestBlocks application, Cache cache, long task, String creating) {
            this.owner = owner;
            this.application = application;
            this.cache = cache;
            this.task = task;
            this.creating = creating;
            this.flags = task + KernelTypes.taskFlagsOffset("task_flags");
            this.breakBit = KernelTypes.integerLiteral("TASKf_BREAK_LOCKED");
        }
    }

    private static final ThreadLocal<Call> CURRENT = new ThreadLocal<>();

    private static Call active() {
        var c = CURRENT.get();
        if (c == null || c.owner != DataHeap.currentOwner())
            throw new IllegalStateException("Inactive bounded DataHeap call");
        if (--c.budget < 0)
            throw new IllegalStateException("Guest memory operation budget exhausted");
        return c;
    }

    static Object call(DataHeap owner, long task, DataHeap.GuestBlocks application, Cache cache,
            MethodHandle body, KernelExports.Prototype fn, Object[] args) throws Throwable {
        // Projected modules have no scheduling or callback edges. Hold the
        // DataHeap monitor once for transactional rollback on failure.
        synchronized (owner) {
            if (CURRENT.get() != null || owner != DataHeap.currentOwner()
                    || task != air.runtime.TaskContext.load(0, 0xf0))
                throw new PromptHost.SourceFailure("Foreign AOT entry");
            String creating = fn.result().depth() == 1 ? fn.result().name() : null;
            var call = new Call(owner, application, cache, task, creating);
            long beforeFlags = owner.load(call.flags, 4);
            try {
                for (int i = 0; i < args.length; i++) {
                    var t = fn.args().get(i);
                    long value = (long) args[i];
                    if (t.depth() == 0 || value == 0)
                        continue;
                    if (t.name().equals("CTask")) {
                        if (value != task)
                            throw new IllegalArgumentException("Expected current task");
                    } else if (t.name().equals("U8i")) {
                        call.inputs.put(value, PromptHost.desktopString(value));
                    } else if (!application.contains(value)
                            || owner.payloadSize(value) < KernelTypes.recordBytes(t.name())) {
                        throw new IllegalArgumentException("Unknown guest record");
                    }
                }
                CURRENT.set(call);
                Object result = body.invokeWithArguments(args);
                if (!call.frames.isEmpty())
                    throw new IllegalStateException("Unbalanced guest frames");
                if (creating != null && (long) result != 0) {
                    long r = (long) result;
                    if (!application.contains(r) || call.pendingFrees.contains(r)
                            || owner.payloadSize(r) < KernelTypes.recordBytes(creating))
                        throw new IllegalStateException("Invalid guest record result");
                }
                for (long p : call.pendingFrees) {
                    if (!application.release(p))
                        throw new IllegalStateException("Invalid guest free");
                }
                return result;
            } catch (Throwable failure) {
                long mask = 1L << call.breakBit;
                owner.store(call.flags, (owner.load(call.flags, 4) & ~mask) | (beforeFlags & mask), 4);
                while (!call.frames.isEmpty())
                    DataHeap.leaveFrame(call.frames.pop());
                for (var entry : call.savedBlocks.entrySet()) {
                    var view = owner.viewBase(entry.getKey());
                    var bytes = entry.getValue();
                    DataHeap.View.copy(MemorySegment.ofArray(bytes), 0, view, 0, bytes.length);
                }
                for (int i = call.created.size() - 1; i >= 0; i--)
                    application.release(call.created.get(i));
                if (failure instanceof RuntimeException)
                    throw new PromptHost.SourceFailure("Bounded guest: " + failure.getMessage());
                throw failure;
            } finally {
                while (!call.frames.isEmpty())
                    DataHeap.leaveFrame(call.frames.pop());
                CURRENT.remove();
            }
        }
    }

    private static void checkNotPendingFree(Call c, long p) {
        if (c.pendingFrees.isEmpty())
            return;
        long base = c.owner.blockBase(p);
        if (base != 0 && c.pendingFrees.contains(base))
            throw new IndexOutOfBoundsException("Address outside guest region");
    }

    private static void prepareWrite(Call c, long p) {
        if (c.owner.isFrame(p))
            return;
        long base = c.owner.blockBase(p);
        if (base == 0 || c.pendingFrees.contains(base))
            throw new IndexOutOfBoundsException("Address outside guest region");
        if (!c.createdSet.contains(base) && !c.savedBlocks.containsKey(base)) {
            c.savedBlocks.put(base, c.owner.viewBase(base).toArray(ValueLayout.JAVA_BYTE));
        }
    }

    public static long load(int segment, long offset) {
        var c = CURRENT.get();
        if (c != null) {
            if (segment != 0 || offset != 0xf0)
                throw new IllegalArgumentException("Unknown task segment");
            return active().task;
        }
        return air.runtime.TaskContext.load(segment, offset);
    }

    public static long objectPart(long n, long task) {
        var c = active();
        if (task != 0 && task != c.task)
            throw new IllegalArgumentException("Expected current task");
        if (n < 1)
            throw new IllegalArgumentException("Invalid guest allocation size");
        long p = c.application.allocate(n, 0);
        if (p == 0)
            throw new IllegalArgumentException("Guest heap exhausted");
        c.created.add(p);
        c.createdSet.add(p);
        return p;
    }

    public static void free(long p) {
        if (p == 0)
            return;
        var c = active();
        if (!c.application.contains(p) || !c.pendingFrees.add(p))
            throw new IllegalArgumentException("Invalid guest free");
    }

    public static long allocSize(long p) {
        if (p == 0)
            return 0;
        var c = active();
        checkNotPendingFree(c, p);
        return DataHeap.msize(p);
    }

    public static long allocateFrame(long n, long pad) {
        if (n < 0 || pad < 0)
            throw new IllegalArgumentException("Invalid guest frame");
        long total = Math.addExact(n, pad);
        if (total < 1 || total > (1 << 20))
            throw new IllegalArgumentException("Invalid guest frame");
        long p = DataHeap.enterFrame(Math.toIntExact(total));
        if (p == 0)
            throw new IllegalArgumentException("Guest stack exhausted");
        var c = CURRENT.get();
        if (c != null) {
            active();
            c.frames.push(p);
        }
        return p;
    }

    public static long beginArgv(long count) {
        if (count <= 0)
            return 0L;
        if (count > 256)
            throw new IllegalArgumentException("Guest varargs count exceeds limit");
        long p = DataHeap.enterFrame(Math.toIntExact(Math.multiplyExact(count, Long.BYTES)));
        if (p == 0)
            throw new OutOfMemoryError("Guest varargs frame");
        return p;
    }

    public static void endArgv(long argv) {
        if (argv != 0)
            DataHeap.leaveFrame(argv);
    }

    public static void requireArgv(long argc, long argv) {
        if (argc < 0 || argc > 256)
            throw new IllegalArgumentException("Invalid guest varargs count");
        if (argc > 0 && !DataHeap.currentOwner().containsRange(argv, argc * Long.BYTES))
            throw new IndexOutOfBoundsException("Guest varargs vector outside guest memory");
    }

    public static void freeFrame(long p) {
        var c = CURRENT.get();
        if (c != null) {
            active();
            if (c.frames.isEmpty() || c.frames.peek() != p)
                throw new IllegalStateException("Invalid guest frame");
            c.frames.pop();
        }
        DataHeap.leaveFrame(p);
    }

    public static long blkdev() throws Throwable {
        var c = active();
        var accessor =
                MethodHandles.publicLookup().findStatic(Class.forName("aiwnios.runtime.HcrtTaskRuntime"),
                        "blkdevSegment", MethodType.methodType(MemorySegment.class));
        var disk = (MemorySegment) accessor.invokeExact();
        long off = KernelTypes.memberOffset("CBlkDevGlbls", "tmp_filename");
        long value = disk.get(DataHeap.LE_LONG, off);
        if (c.cache.blkdevAddress != 0 && c.cache.blkdevTmpValue == value)
            return c.cache.blkdevAddress;
        byte[] mirror = new byte[(int) off + Long.BYTES];
        long strPtr = value == 0 ? 0 : c.owner.publishLiteral(PromptHost.desktopString(value));
        MemorySegment.ofArray(mirror).set(DataHeap.LE_LONG, off, strPtr);
        long addr = c.owner.publishBlob(mirror, 8);
        c.cache.blkdevAddress = addr;
        c.cache.blkdevTmpValue = value;
        return addr;
    }

    public static long length(long p) {
        long n = 0;
        while (loadU8(p + n) != 0)
            n++;
        return n;
    }

    public static void checkViewerPath(long name, long flags) {
        if (flags != 0 || length(name) >= 256)
            throw new IllegalArgumentException("Invalid guest pathname");
    }

    public static long address(Class<?> owner, int index, String hex, int align) {
        var c = CURRENT.get();
        var cache = c != null ? active().cache : PromptHost.boundedCache();
        var heap = c != null ? c.owner : DataHeap.currentOwner();
        var key = new LiteralKey(owner, index);
        synchronized (heap) {
            var known = cache.literals.get(key);
            if (known != null)
                return known;
            if (index < 0 || align < 1 || align > 16 || (align & (align - 1)) != 0 || hex.isEmpty()
                    || hex.length() > 65536)
                throw new IllegalArgumentException("Invalid guest literal");
            var data = HexFormat.of().parseHex(hex);
            long p = heap.publishBlob(data, align);
            cache.literals.put(key, p);
            return p;
        }
    }

    public static void DCDel(long dc) throws Throwable {
        if (dc != 0)
            throw new IllegalArgumentException("Guest does not own a graphics device");
        var release = MethodHandles.publicLookup().findStatic(Class.forName("HcrtCompiledGraphics"), "DCDel",
                MethodType.methodType(void.class, long.class));
        release.invokeExact(dc);
    }

    public static long stringCopy(long dst, long src) {
        var c = active();
        byte[] data = c.inputs.get(src);
        if (data == null) {
            int len = Math.toIntExact(length(src));
            data = new byte[len + 1];
            for (int i = 0; i <= len; i++)
                data[i] = (byte) loadU8(src + i);
        }
        prepareWrite(c, dst);
        if (c.creating != null) {
            long base = c.owner.blockBase(dst);
            if (base != 0 && c.createdSet.contains(base)
                    && KernelTypes.byteArrayCapacity(c.creating, dst - base) < data.length)
                throw new IllegalArgumentException("Input exceeds guest record field");
        }
        for (int i = 0; i < data.length; i++)
            c.owner.store(dst + i, data[i] & 0xffL, 1);
        return dst;
    }

    public static long copy(long dst, long src, long n) {
        var c = active();
        if (n == 0)
            return dst;
        if (n < 0 || n > (1 << 24))
            throw new IndexOutOfBoundsException("Invalid guest copy size");
        checkNotPendingFree(c, src);
        prepareWrite(c, dst);
        byte[] tmp = new byte[(int) n];
        for (int i = 0; i < tmp.length; i++)
            tmp[i] = (byte) loadU8(src + i);
        for (int i = 0; i < tmp.length; i++)
            c.owner.store(dst + i, tmp[i] & 0xffL, 1);
        return dst;
    }

    private static long checkedLoad(long p, int mode) {
        var c = CURRENT.get();
        if (c != null) {
            active();
            checkNotPendingFree(c, p);
            try {
                return c.owner.load(p, mode);
            } catch (IndexOutOfBoundsException e) {
                throw new IndexOutOfBoundsException("Address outside guest region");
            }
        }
        // A live caller can pass a local by address to projected HCRT. Its frame
        // belongs to AIR, not DataHeap. Transactional calls above stay heap-only.
        var owner = DataHeap.currentOwner();
        int width = mode & 15;
        if (PromptHost.ownsLiveFrame(owner, p, width))
            return DataHeap.loadSegment(MemorySegment.ofArray(NativeMemory.readFrame(p, width)), 0, mode);
        return owner.load(p, mode);
    }

    private static void checkedStore(long p, long v, int width) {
        var c = CURRENT.get();
        if (c != null) {
            active();
            prepareWrite(c, p);
            try {
                c.owner.store(p, v, width);
            } catch (IndexOutOfBoundsException e) {
                throw new IndexOutOfBoundsException("Address outside guest region");
            }
            return;
        }
        var owner = DataHeap.currentOwner();
        if (PromptHost.ownsLiveFrame(owner, p, width)) {
            byte[] data = new byte[width];
            DataHeap.storeSegment(MemorySegment.ofArray(data), 0, v, width);
            NativeMemory.writeFrame(p, data, width);
            return;
        }
        owner.store(p, v, width);
    }

    // Projection always uses checked guest accesses, even for static AIR frame slots.
    public static long loadAligned64(long p) {
        return load64(p);
    }

    public static void storeAligned64(long p, long v) {
        store64(p, v);
    }

    public static long load64(long p) {
        long taskHash = PromptHost.kernelTaskHash(p);
        return taskHash != 0 ? taskHash : checkedLoad(p, 8);
    }

    public static long loadI32(long p) {
        return checkedLoad(p, 0x14);
    }

    public static long loadU32(long p) {
        return checkedLoad(p, 4);
    }

    public static long loadI16(long p) {
        return checkedLoad(p, 0x12);
    }

    public static long loadU16(long p) {
        return checkedLoad(p, 2);
    }

    public static long loadI8(long p) {
        return checkedLoad(p, 0x11);
    }

    public static long loadU8(long p) {
        return checkedLoad(p, 1);
    }

    public static float loadF32(long p) {
        return Float.intBitsToFloat((int) loadI32(p));
    }

    public static double loadF64(long p) {
        return Double.longBitsToDouble(load64(p));
    }

    public static void store64(long p, long v) {
        checkedStore(p, v, 8);
    }

    public static void store32(long p, long v) {
        checkedStore(p, v, 4);
    }

    public static void store16(long p, long v) {
        checkedStore(p, v, 2);
    }

    public static void store8(long p, long v) {
        checkedStore(p, v, 1);
    }

    public static void storeF32(long p, float v) {
        store32(p, Float.floatToRawIntBits(v));
    }

    public static void storeF64(long p, double v) {
        store64(p, Double.doubleToRawLongBits(v));
    }

    public static void copyMemory(long dst, long src, long n) {
        LiveDataMemory.MemCpy(dst, src, n);
    }

    public static void fillMemory(long dst, long value, long n) {
        LiveDataMemory.MemSet(dst, value, n);
    }

    public static long compareMemory(long a, long b, long n) {
        return LiveDataMemory.MemCmp(a, b, n);
    }

    // Small bounded memory helpers emitted by AIR for fixed-size aggregate
    // copies/fills/compares and 16-byte vector bit ops; route every byte
    // through checked loads/stores so both DataHeap blocks and live frames stay
    // bounds-checked.
    private static void smallSize(int n) {
        if (n < 1 || n > 128)
            throw new IllegalArgumentException("Expected 1..128 bytes");
    }

    public static void copySmall(long dst, long src, int n) {
        smallSize(n);
        if (dst == 0 || src == 0)
            throw new IllegalArgumentException("Null guest-memory address");
        if (Long.compareUnsigned(dst, src) > 0) {
            for (int i = n - 1; i >= 0; --i)
                store8(dst + i, loadU8(src + i));
        } else {
            for (int i = 0; i < n; ++i)
                store8(dst + i, loadU8(src + i));
        }
    }

    public static void setSmall(long dst, int value, int n) {
        smallSize(n);
        if ((value & ~255) != 0)
            throw new IllegalArgumentException("Expected an unsigned byte");
        if (dst == 0)
            throw new IllegalArgumentException("Null guest-memory address");
        for (int i = 0; i < n; ++i)
            store8(dst + i, value);
    }

    public static long compareSmall(long lhs, long rhs, int n) {
        smallSize(n);
        if (lhs == 0 || rhs == 0)
            throw new IllegalArgumentException("Null guest-memory address");
        long diff = 0;
        for (int i = 0; i < n; ++i)
            diff |= loadU8(lhs + i) ^ loadU8(rhs + i);
        return diff == 0 ? 0L : 1L;
    }

    public static long vectorBits(long dst, long lhs, long rhs, int op) {
        if (dst == 0 || lhs == 0 || rhs == 0)
            throw new IllegalArgumentException("Null guest-memory address");
        long a = load64(lhs), b = load64(lhs + 8);
        long c = load64(rhs), d = load64(rhs + 8);
        switch (op) {
            case 0 -> { a &= c; b &= d; }
            case 1 -> { a |= c; b |= d; }
            case 2 -> { a ^= c; b ^= d; }
            default -> throw new IllegalArgumentException("Invalid AIR vector bit operation");
        }
        store64(dst, a);
        store64(dst + 8, b);
        return dst;
    }

    public static long nonNullAddress(long addr) {
        if (addr == 0)
            throw new IllegalArgumentException("Null guest-memory address");
        return addr;
    }

    public static long[] copyFrameArgs(long count, long argv, long base, long size) {
        if (count < 0 || count > 256 || size < 0 || count * 8 > size
                || Long.compareUnsigned(argv - base, size - count * 8) > 0)
            throw new IndexOutOfBoundsException("Packed JVM arguments exceed the private frame");
        long[] words = new long[(int) count];
        for (int i = 0; i < words.length; i++)
            words[i] = load64(argv + i * 8L);
        return words;
    }

    public static long bitOpFrame(long p, long bit, int mode, long frame, long n) {
        long selected = p + (bit >> 3);
        boolean locked = (mode >>> 1) != 0 && (mode & 1) != 0;
        int width = locked ? 4 : 1;
        if (n < width || Long.compareUnsigned((locked ? selected & ~3L : selected) - frame, n - width) > 0)
            throw new IndexOutOfBoundsException("Guest bit operation exceeds private frame");
        return bitOp(p, bit, mode);
    }

    public static long bitOp(long p, long bit, int mode) {
        var c = CURRENT.get();
        int op = mode >>> 1;
        if (c != null) {
            active();
            if (p == c.flags && bit == c.breakBit && op == 1) {
                long old = c.owner.load(p, 4);
                c.owner.store(p, old | (1L << bit), 4);
                return old >>> bit & 1L;
            }
        }
        var heap = DataHeap.currentOwner();
        synchronized (heap) {
            long a = p + (bit >> 3), old = loadU8(a), mask = 1L << (bit & 7);
            switch (op) {
                case 0 -> {
                }
                case 1 -> store8(a, old | mask);
                case 2 -> store8(a, old & ~mask);
                case 3 -> store8(a, old ^ mask);
                default -> throw new IllegalArgumentException("Invalid guest bit operation");
            }
            return (old & mask) == 0 ? 0 : 1;
        }
    }
}
