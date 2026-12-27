package aiwnios.runtime;

import air.runtime.AirWordClass;
import air.runtime.ModuleBlobs;
import air.runtime.NativeCalls;
import air.runtime.TaskContext;

import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.HashSet;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.concurrent.atomic.AtomicLong;

import static aiwnios.runtime.HolyCLexHost.method;

/** Terminal entry to the original HolyC ExeCmdLine loop. */
public final class PromptHost {
    private static final long FS = 0xf0;
    private static final long COMPILER = 0x72656c69706d6f43L; // HolyC 'Compiler', low byte first
    private static final AtomicLong NEXT = new AtomicLong();
    private static final ThreadLocal<Session> ACTIVE = new ThreadLocal<>();
    private static final ValueLayout.OfLong LONG = DataHeap.LE_LONG;

    public record Result(long returned, long answer, long type, boolean newAnswer, double seconds) {}

    public record SessionResult(int commands, int errors, Result last, int definitions) {}

    // Keep compiler-dependent defaults as flags, not the zero stored in dft_val.
    // PromptBindSymbol masks these with the guest's own MLF_* definitions.
    private record Parameter(long raw, String name, long depth, long flags) {
        Parameter(long raw, String name, long depth) {
            this(raw, name, depth, 0);
        }

        Parameter withFlags(long value) {
            return new Parameter(raw, name, depth, value);
        }
    }

    private record Field(String name, Parameter type, long offset, long size, long count, long bitLayout) {}

    private record RecordType(String name, long size, Parameter parent, List<Field> fields) {}

    private record Definition(AirWordClass.Function prototype, MethodHandle handle, Parameter returnType,
            List<Parameter> parameters, Map<Integer, Long> defaults, long token) {}

    private record Global(String name, long address, Parameter parameter, List<Long> shape, long extent,
            long width, AirWordClass.Type type, Map<String, RecordType> records) {
        void declare(DataHeap.GlobalReads reads) {
            reads.declare(address, width * Math.max(1, extent));
        }
    }

    /** Only explicit source diagnostics take the guest compiler recovery path. */
    static final class SourceFailure extends IllegalArgumentException {
        SourceFailure(String message) {
            super(message);
        }
    }

    private record Forward(int slot, java.lang.invoke.VolatileCallSite site) {}

    private static final class Session {
        final BoundedLinks.Cache boundedCache = new BoundedLinks.Cache();
        double volume = 1.0;
        byte[] clipboard = new byte[] {0};
        final Map<String, Forward> forwards = new LinkedHashMap<>();
        final DataHeap heap;
        final DataHeap.GlobalReads globalReads;
        final GuestTerminal terminal;
        final GuestEnvironment.Registry registry;
        final Class<?> guest, lexer;
        final ProgramLinker program;
        final ProgramLinker.Publication platform;
        final long bitmap, durableHeap;
        final MethodHandle prompt, active, node, opcode, control, detail, count, valid, answer, typeInfo,
                typeResolve, recordNew, recordMember, reflectType;
        final Map<String, MethodHandle> variadicTargets = new LinkedHashMap<>();
        final LinkedHashMap<String, Definition> platformFunctions = new LinkedHashMap<>();
        final LinkedHashMap<String, Definition> definitions = new LinkedHashMap<>();
        // KCAL ordinals stay stable for the whole session, independently
        // of the compact import table of each live body.
        final ArrayList<Definition> functions = new ArrayList<>();
        final ArrayList<ProgramLinker.Publication> code = new ArrayList<>();
        Map<Long, Definition> projectedTasks = Map.of();
        final DataHeap.GuestBlocks ownedBlocks = new DataHeap.GuestBlocks();
        final long task = currentTask();
        boolean reportedExports;
        final GuestJobs jobs;
        JobQueue queue;
        GuestMultiCore multiCore;
        MethodHandle appSpawn, appRetire, appDraw;
        long voidType;
        final LinkedHashMap<String, Global> globals = new LinkedHashMap<>();
        final LinkedHashMap<String, Global> platformGlobals = new LinkedHashMap<>();
        final LinkedHashMap<String, Long> hostStorage = new LinkedHashMap<>();
        final Map<String, Long> stringDefaults = new LinkedHashMap<>();
        boolean stockVfsUsed;
        final LinkedHashMap<String, RecordType> records = new LinkedHashMap<>();
        final Set<Long> scanners = new HashSet<>();
        final Map<Long, Map<Integer, Attachment>> sourceAttachments = new LinkedHashMap<>();
        Set<String> externalRecordNames = Set.of();
        Global pendingGlobal;
        final ArrayList<Long> pendingStatics = new ArrayList<>();
        long cc, token;
        int reads, compiled, errors, sourceBytes, sourceTextBytes, sourceFiles, registryDepth;
        final LinkedHashMap<String, String> defines = new LinkedHashMap<>();
        long taskHashSlot, taskHashTable;
        final LinkedHashMap<String, byte[]> compiledClassBytes = new LinkedHashMap<>();
        final LinkedHashMap<String, String> compiledMethodNames = new LinkedHashMap<>();
        final LinkedHashMap<String, String> platformClassNames = new LinkedHashMap<>();
        long literalBytes, defineBytes;
        final boolean continuous;
        boolean eof, guestFailure;
        String diagnostic;
        Result last;
        DataHeap.Scope compilerScope;
        long compilerHeap;
        ProgramLinker.Publication pending;

        Session(DataHeap heap, Class<?> guest, Class<?> lexer, ProgramLinker program,
                ProgramLinker.Publication platform, long bitmap, long durableHeap, boolean continuous,
                GuestTerminal terminal, GuestEnvironment.Registry registry)
                throws ReflectiveOperationException {
            this.heap = heap;
            this.guest = guest;
            this.lexer = lexer;
            this.program = program;
            this.platform = platform;
            this.bitmap = bitmap;
            globalReads = heap.new GlobalReads();
            jobs = new GuestJobs(program);
            this.continuous = continuous;
            this.terminal = terminal;
            this.registry = registry;
            this.durableHeap = durableHeap;
            prompt = method(guest, "CmdLinePmt", long.class, 0);
            active = method(guest, "PromptActive", void.class, 2);
            node = method(guest, "ExpressionNode", long.class, 3);
            opcode = method(guest, "ExpressionOpcode", long.class, 1);
            control = method(guest, "LoopOpcode", long.class, 1);
            detail = method(guest, "LoopData", long.class, 3);
            count = method(guest, "ExpressionCount", long.class, 1);
            valid = method(guest, "FoldArenaOK", long.class, 2);
            answer = method(guest, "PromptAnswer", long.class, 1);
            typeInfo = method(lexer, "PromptTypeInfo", long.class, 2);
            typeResolve = method(lexer, "PromptTypeResolve", long.class, 4);
            recordNew = method(lexer, "PromptRecordNew", long.class, 4);
            recordMember = method(lexer, "PromptRecordMember", void.class, 8);
            reflectType = method(lexer, "PromptReflectType", long.class, 2);
            try {
                long i64 = (long) typeInfo.invokeExact(0L, 19L), f64 = (long) typeInfo.invokeExact(0L, 18L);
                registerPlatform(this, "SqrI64", method(lexer, "SqrI64", long.class, 1),
                        new Parameter(i64, null, 0), AirWordClass.Type.I64,
                        List.of(new Parameter(i64, null, 0)), List.of(AirWordClass.Type.I64), Map.of());
                registerPlatform(this, "Sqrt",
                        MethodHandles.publicLookup().findStatic(
                                Math.class, "sqrt", MethodType.methodType(double.class, double.class)),
                        new Parameter(f64, null, 0), AirWordClass.Type.F64,
                        List.of(new Parameter(f64, null, 0)), List.of(AirWordClass.Type.F64), Map.of());
                // IC_POWER is rewritten by the original parser to an
                // indirect call through the ordinary Pow kernel import.
                var d = new Parameter(f64, null, 0);
                registerPlatform(this, "Pow",
                        MethodHandles.publicLookup().findStatic(Math.class, "pow",
                                MethodType.methodType(double.class, double.class, double.class)),
                        d, AirWordClass.Type.F64, List.of(d, d),
                        List.of(AirWordClass.Type.F64, AirWordClass.Type.F64), Map.of());
                var lookup = MethodHandles.lookup();
                var word = AirWordClass.Type.I64;
                long bool = (long) typeInfo.invokeExact(0L, 21L), u8 = (long) typeInfo.invokeExact(0L, 24L);
                var str = new Parameter(u8, null, 1);
                var dft = lookup.findStatic(PromptHost.class, "registryDefault",
                        MethodType.methodType(long.class, long.class, long.class, long.class));
                var exe = lookup.findStatic(
                        PromptHost.class, "registryExecute", MethodType.methodType(long.class, long.class));
                registerPlatform(this, "RegDft", dft, new Parameter(bool, null, 0), word,
                        List.of(str, str, new Parameter(bool, null, 0)), List.of(word, word, word),
                        Map.of(2, 0L), true);
                registerPlatform(this, "RegExe", exe, new Parameter(i64, null, 0), word, List.of(str),
                        List.of(word), Map.of(), true);
                registerPlatform(this, "mp_cnt",
                        lookup.findStatic(PromptHost.class, "mpCount",
                                      MethodType.methodType(long.class, Session.class))
                                .bindTo(this),
                        new Parameter(i64, null, 0), word, List.of(), List.of(), Map.of());

            } catch (ReflectiveOperationException e) {
                throw e;
            } catch (Throwable failure) {
                throw new IllegalStateException("Could not register managed HolyC platform math", failure);
            }
        }

        Result answer(long returned) throws Throwable {
            return new Result(returned, (long) answer.invokeExact(1L), (long) answer.invokeExact(2L),
                    (long) answer.invokeExact(4L) != 0,
                    Double.longBitsToDouble((long) answer.invokeExact(3L)));
        }

        void release() {
            if (pending != null)
                pending.close();
            pending = null;
            token = 0;
        }
    }

    /** Copy real compiler literal bytes into storage owned by this prompt.
     * Successful functions can retain them after the parser heap is retired. */
    private static final class LiveOperands implements CirLoopLowering.SourceOperands, AutoCloseable {
        private static final long MAX_LITERAL = 1024 * 1024L, MAX_SESSION_LITERAL_BYTES = 16 * 1024 * 1024L;
        private final Session session;
        private final List<Definition> definitions;
        private final ArrayList<Long> pending = new ArrayList<>();

        private record Indirect(List<AirWordClass.Type> arguments, AirWordClass.Type result) {}

        private record Variadic(int callee, List<AirWordClass.Type> extras) {}

        private final Map<Object, Integer> slots = new LinkedHashMap<>();
        private final ArrayList<Definition> imports = new ArrayList<>();
        // An integer with the same bits as a relocation isn't a symbol.
        private final Set<AirWordClass.Value> relocations =
                java.util.Collections.newSetFromMap(new java.util.IdentityHashMap<>());
        private long bytes;
        private boolean keep;

        LiveOperands(Session session) {
            this.session = session;
            definitions = session.functions;
        }

        @Override
        public void relocatedGlobal(AirWordClass.Value address) {
            relocations.add(address);
        }

        // Index zero in this class is always the new body (self recursion).
        // The guest uses a different, session-wide ordinal space. Never let
        // the first indirect/variadic adapter alias the function being built.
        private int bind(Object key, Definition target) {
            if (imports.size() >= CirLoopLowering.MODULE_SLOTS - 1)
                throw new SourceFailure("Too many JVM call signatures");
            imports.add(target);
            slots.put(key, imports.size());
            return imports.size();
        }

        @Override
        public int directSlot(int slot) {
            if (slot >= CirLoopLowering.ANY_BUILTIN)
                return slot;
            if (slot == definitions.size())
                return 0;
            if (slot < 0 || slot > definitions.size())
                throw new SourceFailure("Unknown function slot");
            var prior = slots.get(slot);
            return prior != null ? prior : bind(slot, definitions.get(slot));
        }

        @Override
        public long codeToken(int slot) {
            if (slot >= definitions.size())
                return 0;
            var fn = definitions.get(slot);
            if (fn.token() != 0 || session.variadicTargets.containsKey(fn.prototype().name()))
                return fn.token();
            // An addressable HCRT function is an ordinary typed guest
            // capability, with the same lifetime as live definitions.
            long token = publishCode(session, fn.prototype(), fn.handle());
            var bound = new Definition(
                    fn.prototype(), fn.handle(), fn.returnType(), fn.parameters(), fn.defaults(), token);
            session.platformFunctions.put(fn.prototype().name(), bound);
            definitions.set(slot, bound);
            return token;
        }

        @Override
        public int missingCaseSlot(AirWordClass.Type result) {
            var prior = slots.get("$MissingCase");
            if (prior != null)
                return prior;
            Class<?> type = result == AirWordClass.Type.F64 ? double.class : long.class;
            var handle = MethodHandles.throwException(type, SourceFailure.class)
                                 .bindTo(new SourceFailure(
                                         "Unmatched switch would read an uninitialized HolyC local"));
            var prototype = new AirWordClass.Function(
                    "$MissingCase", 0, 0, List.of(), List.of(), result, List.of(), List.of());
            return bind("$MissingCase", new Definition(prototype, handle, null, List.of(), Map.of(), 0));
        }

        @Override
        public int reinterpretSlot(AirWordClass.Type result) throws Throwable {
            var prior = slots.get(result);
            if (prior != null)
                return prior;
            boolean toFloat = result == AirWordClass.Type.F64;
            var input = toFloat ? AirWordClass.Type.I64 : AirWordClass.Type.F64;
            var handle = MethodHandles.publicLookup().findStatic(Double.class,
                    toFloat ? "longBitsToDouble" : "doubleToRawLongBits",
                    toFloat ? MethodType.methodType(double.class, long.class)
                            : MethodType.methodType(long.class, double.class));
            var prototype = new AirWordClass.Function("$GuestCast" + imports.size(), 1, 0, List.of(),
                    List.of(), result, List.of(input), List.of());
            return bind(result, new Definition(prototype, handle, null, List.of(), Map.of(), 0));
        }

        @Override
        public int atomicRmwSlot() throws Throwable {
            var prior = slots.get("$AtomicRmw");
            if (prior != null)
                return prior;
            var handle = MethodHandles.publicLookup().findStatic(LiveDataMemory.class, "atomicRmw",
                    MethodType.methodType(long.class, long.class, long.class, long.class, long.class));
            var params = List.of(AirWordClass.Type.I64, AirWordClass.Type.I64, AirWordClass.Type.I64,
                    AirWordClass.Type.I64);
            var prototype = new AirWordClass.Function(
                    "$AtomicRmw", 4, 0, List.of(), List.of(), AirWordClass.Type.I64, params, List.of());
            return bind("$AtomicRmw", new Definition(prototype, handle, null, List.of(), Map.of(), 0));
        }

        @Override
        public int indirectSlot(List<AirWordClass.Type> arguments, AirWordClass.Type result)
                throws Throwable {
            var key = new Indirect(arguments, result);
            var prior = slots.get(key);
            if (prior != null)
                return prior;
            var signature = new StringBuilder();
            for (var t : arguments)
                signature.append(t == AirWordClass.Type.F64 ? 'D' : 'J');
            signature.append(':').append(result == AirWordClass.Type.F64 ? 'D' : 'J');
            var lookup = MethodHandles.lookup();
            var dispatch = lookup.findStatic(PromptHost.class, "invokeGuestToken",
                    MethodType.methodType(long.class, ProgramLinker.class, ProgramLinker.CallType.class,
                            long.class, long[].class));
            dispatch = MethodHandles
                               .insertArguments(dispatch, 0, session.program,
                                       new ProgramLinker.CallType(signature.toString()))
                               .asCollector(long[].class, arguments.size());
            var toBits = lookup.findStatic(
                    Double.class, "doubleToRawLongBits", MethodType.methodType(long.class, double.class));
            for (int j = 0; j < arguments.size(); j++)
                if (arguments.get(j) == AirWordClass.Type.F64)
                    dispatch = MethodHandles.filterArguments(dispatch, j + 1, toBits);
            if (result == AirWordClass.Type.F64) {
                var toDouble = lookup.findStatic(
                        Double.class, "longBitsToDouble", MethodType.methodType(double.class, long.class));
                dispatch = MethodHandles.filterReturnValue(dispatch, toDouble);
            }
            var types = new ArrayList<AirWordClass.Type>();
            types.add(AirWordClass.Type.I64);
            types.addAll(arguments);
            var prototype = new AirWordClass.Function("$GuestIndirect" + imports.size(), types.size(), 0,
                    List.of(), List.of(), result, types, List.of());
            return bind(key, new Definition(prototype, dispatch, null, List.of(), Map.of(), 0));
        }

        @Override
        public int variadicSlot(int callee, List<AirWordClass.Type> fixed, List<AirWordClass.Type> extras,
                AirWordClass.Type result) throws Throwable {
            if (callee < 0 || callee >= definitions.size())
                throw new SourceFailure("Unknown variadic target");
            var fn = definitions.get(callee).prototype();
            var target = session.variadicTargets.get(fn.name());
            if (target == null || !fn.arguments().equals(fixed) || fn.result() != result)
                throw new SourceFailure("Unbound variadic ABI for " + fn.name());
            var key = new Variadic(callee, extras);
            var prior = slots.get(key);
            if (prior != null)
                return prior;
            var handle = target.asCollector(long[].class, extras.size());
            var toBits = MethodHandles.publicLookup().findStatic(
                    Double.class, "doubleToRawLongBits", MethodType.methodType(long.class, double.class));
            for (int j = 0; j < extras.size(); j++)
                if (extras.get(j) == AirWordClass.Type.F64)
                    handle = MethodHandles.filterArguments(handle, fixed.size() + j, toBits);
            var types = new ArrayList<>(fixed);
            types.addAll(extras);
            var prototype = new AirWordClass.Function("$GuestVariadic" + imports.size(), types.size(), 0,
                    List.of(), List.of(), result, types, List.of());
            return bind(key, new Definition(prototype, handle, null, List.of(), Map.of(), 0));
        }

        @Override
        public long stringLiteral(long source, long count) {
            if (count < 0 || count > MAX_LITERAL
                    || session.literalBytes + bytes + count + 1 > MAX_SESSION_LITERAL_BYTES)
                throw new SourceFailure("HolyC literal storage exceeds the JVM session budget");
            var from = session.heap.allocationTail(source);
            if (from == null || from.byteSize() < count)
                throw new IllegalStateException("HolyC literal points outside the active compiler heap");
            long address = DataHeap.calloc(count + 1, session.durableHeap);
            if (address == 0)
                throw new OutOfMemoryError("HolyC string literal");
            pending.add(address);
            bytes += count + 1;
            MemorySegment.copy(from, 0, session.heap.allocation(address), 0, count);
            return address;
        }

        void publish() {
            session.literalBytes += bytes;
            keep = true;
        }

        @Override
        public void close() {
            if (!keep)
                for (long address : pending)
                    DataHeap.free(address);
        }
    }

    private static long invokeGuestToken(
            ProgramLinker program, ProgramLinker.CallType type, long token, long[] arguments) {
        try {
            return program.invoke(token, type, arguments);
        } catch (ProgramLinker.InvalidCall rejected) {
            throw new SourceFailure("Invalid, stale, or wrong-signature guest callback");
        }
    }

    /** A raw word is never enough to call through a HolyC function pointer.
     * Match Cmp's full scalar/pointer ABI before handing the active scope
     * an adapter. ProgramLinker separately verifies publication and carriers
     * on every invocation, including recursive callbacks and teardown. */
    static java.util.function.ToLongFunction<long[]> imageCallback(long token, String key) {
        return imageCallback(current(), token, key);
    }

    static java.util.function.ToLongFunction<long[]> imageCallback(Session s, long token, String key) {
        return imageCallback(s, token, key, true);
    }

    private static String abiCarriers(String key) {
        String[] fields = key.split("_");
        if (fields.length < 2 || !fields[0].equals("callback"))
            throw new SourceFailure("Malformed HolyC callback ABI");
        String raw = fields[1];
        var arguments = new StringBuilder();
        for (int i = 2; i < fields.length; i++) {
            String field = fields[i];
            if (field.equals("va")) {
                arguments.append("va");
                continue;
            }
            boolean pointer = field.startsWith("p");
            String argument = pointer ? field.substring(1) : field;
            arguments.append(pointer ? 'p' : '-').append(argument.equals("10") ? 'D' : 'J');
        }
        return arguments + ":" + (raw.equals("v") || !raw.equals("10") ? "J" : "D");
    }

    /** JOBT_CALL stores a canonical I64 (U8 *) ABI in CJob.addr, while the
     * queued HolyC routine may declare a different pointer spelling. The
     * machine carriers still have to agree exactly. */
    static java.util.function.ToLongFunction<long[]> imageCallback(
            Session s, long token, String key, boolean strictAbi) {
        var fn = token == 0 ? null
                            : s.functions.stream().filter(f -> f.token() == token).findFirst().orElse(null);
        boolean variadic = key.endsWith("_va");
        if (fn == null || s.heap != DataHeap.currentOwner() || s.forwards.containsKey(fn.prototype().name())
                || s.variadicTargets.containsKey(fn.prototype().name()) != variadic
                || s.platformFunctions.containsKey(fn.prototype().name())
                        && (variadic || KernelExports.takesCallback(fn.prototype().name())))
            throw new SourceFailure("Invalid or stale guest callback");
        var result = fn.returnType();
        if (result.depth() != 0)
            throw new SourceFailure("Guest callback cannot return a pointer");
        var abi = new StringBuilder("callback_");
        abi.append(result.raw() == s.voidType ? "v" : Long.toString(result.raw()));
        var carriers = new StringBuilder();
        var widths = new int[fn.parameters().size()];
        for (int i = 0; i < widths.length; i++) {
            var param = fn.parameters().get(i);
            if (param.depth() != 0 && param.depth() != 1)
                throw new SourceFailure("Unsupported callback pointer depth=" + param.depth()
                        + " raw=" + param.raw() + " type=" + param.name());
            abi.append(param.depth() == 1 ? "_p" : "_").append(param.raw());
            carriers.append(fn.prototype().arguments().get(i) == AirWordClass.Type.F64 ? 'D' : 'J');
            if (param.depth() != 0)
                widths[i] = switch ((int) param.raw()) {
                    case 1, 2 -> 1;
                    case 3, 4 -> 2;
                    case 5, 6 -> 4;
                    case 7, 8, 10 -> 8;
                    // A pointer to a named record is checked over the whole record,
                    // not over the eight-byte pointer cell.
                    default -> {
                        if (param.name() == null)
                            yield 8;
                        try {
                            yield(int) KernelTypes.recordBytes(param.name());
                        } catch (IllegalStateException unknown) {
                            yield 8;
                        }
                    }
                };
        }
        if (variadic) {
            // Live function tokens publish the lowered pair, not the
            // long[] adapter used at an ordinary prompt call site.
            abi.append("_va");
            carriers.append("JJ");
        }
        carriers.append(':').append(fn.prototype().result() == AirWordClass.Type.F64 ? 'D' : 'J');
        if (strictAbi ? !key.contentEquals(abi) : !abiCarriers(key).equals(abiCarriers(abi.toString())))
            throw new SourceFailure("Wrong HolyC callback signature");
        var type = new ProgramLinker.CallType(carriers.toString());
        return args -> {
            // Queued callbacks run on the scheduler's worker task, which has
            // no prompt context of its own. The application heap domain still
            // identifies the session; a different active prompt is foreign.
            if (args.length != widths.length + (variadic ? 2 : 0)
                    || (ACTIVE.get() != null && ACTIVE.get() != s) || DataHeap.currentOwner() != s.heap)
                throw new SourceFailure("Foreign guest callback");
            if (variadic)
                LiveDataMemory.Checked.requireArgv(args[widths.length], args[widths.length + 1]);
            for (int i = 0; i < widths.length; i++)
                if (widths[i] != 0)
                    LiveDataMemory.Checked.borrowResult(args[i], args[i], widths[i]);
            return invokeGuestToken(s.program, type, token, args);
        };
    }

    private record CompiledBody(AirWordClass.Function function, MethodHandle handle) {}

    // Prove the narrow "produce; local = result; borrow(local); Free(local)"
    // pattern on the final AIR graph. A VGET in another block, any alias
    // (including a second argument to a trusted call), or a path around
    // Free keeps the ordinary shared ABI. Never infer effects from source names.
    static Map<Integer, Integer> localResults(AirWordClass.Function fn, List<String> effects) {
        var found = new LinkedHashMap<Integer, Integer>();
        if (fn.result() != AirWordClass.Type.I64 || !fn.exceptions().isEmpty()
                || fn.calls().stream().anyMatch(c -> c.target() == 0))
            return found;
        int[] accesses = new int[fn.variables()], sites = new int[fn.calls().size()];
        for (var block : fn.blocks())
            for (var op : block.code())
                switch (op.op()) {
                    case VGET, VSET -> accesses[Math.toIntExact(op.imm())]++;
                    case CALL -> sites[Math.toIntExact(op.imm())]++;
                    default -> {
                    }
                }
        for (var block : fn.blocks()) {
            var code = block.code();
            for (int i = 0; i + 1 < code.size(); i++) {
                if (code.get(i).op() != AirWordClass.Op.CALL)
                    continue;
                int index = Math.toIntExact(code.get(i).imm());
                int target = fn.calls().get(index).target();
                if (sites[index] != 1 || target > effects.size())
                    continue;
                var producer = effects.get(target - 1);
                if (!producer.equals("SpriteInterpolate") && !producer.equals("SpriteTransform"))
                    continue;
                var set = code.get(i + 1);
                if (set.op() != AirWordClass.Op.VSET || set.a() != i || set.imm() < fn.argc()
                        || accesses[Math.toIntExact(set.imm())] != 3)
                    continue;
                int free = localFree(fn, block, effects, i, set.imm(), producer.equals("SpriteTransform"));
                if (free >= 0 && sites[free] == 1)
                    found.put(index, free);
            }
        }
        return found;
    }

    private static int localFree(AirWordClass.Function fn, AirWordClass.Block block, List<String> effects,
            int producer, long local, boolean transformed) {
        // Transform reads its packed input; Sprite3 on transformable elements
        // only passes copies of vertices to lighting, not the packed sprite.
        var code = block.code();
        boolean[] pointer = new boolean[code.size()];
        pointer[producer] = true;
        int reads = 0, borrow = -1, free = -1;
        for (int i = producer + 2; i < code.size(); i++) {
            var op = code.get(i);
            switch (op.op()) {
                case VGET -> {
                    if (op.imm() == local) {
                        if (free >= 0)
                            return -1;
                        pointer[i] = true;
                        reads++;
                    }
                }
                case CALL -> {
                    int index = Math.toIntExact(op.imm());
                    var call = fn.calls().get(index);
                    for (int arg = 0; arg < call.args().size(); arg++) {
                        int value = call.args().get(arg);
                        if (!pointer[value])
                            continue;
                        if (value == producer || free >= 0 || call.target() > effects.size())
                            return -1;
                        String effect = effects.get(call.target() - 1);
                        if (effect.equals("Free") && arg == 0 && borrow >= 0 && value > borrow)
                            free = index;
                        else if (borrow < 0
                                && (transformed ? effect.equals("Sprite3") && arg == 4
                                                : effect.equals("SpriteTransform") && arg == 0))
                            borrow = i;
                        else
                            return -1;
                    }
                }
                case ARG, IMM, FIMM, FRAME_ADDR -> {
                }
                default -> {
                    if (pointer[op.a()] || pointer[op.b()])
                        return -1;
                }
            }
        }
        if (block.exit() != AirWordClass.Exit.JUMP && pointer[block.value()])
            return -1;
        return reads == 2 ? free : -1;
    }

    private static MethodHandle emitScoped(LiveOperands operands, AirWordClass.Function fn) throws Throwable {
        var s = operands.session;
        var imports = operands.imports;
        if (imports.stream().noneMatch(d -> d.prototype().name().equals("SpriteTransform")))
            return emit(operands, fn);
        var effects = imports.stream()
                              .map(d -> {
                                  String name = d.prototype().name();
                                  var platform = s.platformFunctions.get(name);
                                  return platform != null && platform.handle() == d.handle() ? name : "";
                              })
                              .toList();
        var pairs = localResults(fn, effects);
        if (pairs.isEmpty() || imports.size() + 4 >= CirLoopLowering.MODULE_SLOTS)
            return emit(operands, fn);
        var lookup = MethodHandles.lookup();
        var arm = lookup.findStatic(DataHeap.Results.class, "arm", MethodType.methodType(void.class));
        var release = lookup.findStatic(
                DataHeap.Results.class, "release", MethodType.methodType(long.class, long.class));
        var calls = new ArrayList<>(fn.calls());
        var aliases = new LinkedHashMap<Integer, Integer>();
        for (var pair : pairs.entrySet())
            for (int index : List.of(pair.getKey(), pair.getValue())) {
                var call = calls.get(index);
                var alias = aliases.computeIfAbsent(call.target(), slot -> {
                    var def = imports.get(slot - 1);
                    var p = def.prototype();
                    var prototype = new AirWordClass.Function("$Local" + p.name(), p.argc(), 0, List.of(),
                            List.of(), p.result(), p.arguments(), List.of());
                    var target = p.name().equals("Free") ? release
                                                         : MethodHandles.foldArguments(def.handle(), arm);
                    imports.add(new Definition(
                            prototype, target, def.returnType(), def.parameters(), def.defaults(), 0));
                    return imports.size();
                });
                calls.set(index, new AirWordClass.Call(alias, call.args()));
            }
        var body = new AirWordClass.Function(fn.name(), fn.argc(), fn.variables(), fn.blocks(), calls,
                fn.result(), fn.arguments(), fn.locals(), fn.exceptions());
        var enter = lookup.findStatic(DataHeap.Results.class, "enter", MethodType.methodType(void.class));
        var exit = lookup.findStatic(DataHeap.Results.class, "exit",
                MethodType.methodType(long.class, Throwable.class, long.class));
        return MethodHandles.foldArguments(MethodHandles.tryFinally(emit(operands, body), exit), enter);
    }

    private static CompiledBody compileBody(Session s, String name, int args, List<Long> locals,
            List<AirWordClass.Type> types, AirWordClass.Type result, long count, int frame) throws Throwable {
        try (var operands = new LiveOperands(s)) {
            var function = CirLoopLowering.lower(name, args, locals, types, result, s.cc, count, s.opcode,
                    s.node, s.control, s.detail, frame, operands);
            var handle = emitScoped(operands, function);
            operands.publish();
            return new CompiledBody(function, handle);
        } catch (UnsupportedOperationException rejected) {
            throw new SourceFailure(rejected.getMessage());
        }
    }

    /** GrUpdateTaskWin dispatches task->draw_it on the manager's thread, not
     * the prompt's. Only the matching live callback can borrow its owner's
     * domain. Ordinary indirect calls retain the caller's existing grants. */
    private static final class WindowDraw {
        final Session session;
        final MethodHandle body;
        final long drawOffset;
        volatile long token;

        WindowDraw(Session s, MethodHandle body) {
            session = s;
            this.body = body;
            drawOffset = KernelTypes.memberOffset("CTask", "draw_it");
        }

        long invoke(long task, long dc) throws Throwable {
            var s = session;
            if (task != s.task || s.heap != DataHeap.currentOwner() || token == 0
                    || s.heap.load(task + drawOffset, 8) != token)
                return (long) body.invokeExact(task, dc);
            try (var window = (AutoCloseable) s.appDraw.invokeExact(task, dc)) {
                if (window == null)
                    return (long) body.invokeExact(task, dc);
                try (var scope = s.heap.enter(s.durableHeap)) {
                    return (long) body.invokeExact(task, dc);
                }
            }
        }
    }

    private static long publishFunction(Session s, AirWordClass.Function prototype, MethodHandle body,
            Parameter result, List<Parameter> params) throws ReflectiveOperationException {
        if (s.queue == null || result.raw() != s.voidType || result.depth() != 0 || params.size() != 2
                || params.get(0).depth() != 1 || !"CTask".equals(params.get(0).name())
                || params.get(1).depth() != 1 || !"CDC".equals(params.get(1).name()))
            return publishCode(s, prototype, body);
        var draw = new WindowDraw(s, body);
        var entry = MethodHandles.lookup().findVirtual(WindowDraw.class, "invoke", body.type()).bindTo(draw);
        draw.token = publishCode(s, prototype, entry);
        return draw.token;
    }

    private static long publishCode(Session s, AirWordClass.Function prototype, MethodHandle handle) {
        var id = NEXT.getAndIncrement();
        String symbol = "$PromptFunction" + id;
        var carrier = new StringBuilder();
        for (var arg : prototype.arguments())
            carrier.append(arg == AirWordClass.Type.F64 ? 'D' : 'J');
        carrier.append(':').append(prototype.result() == AirWordClass.Type.F64 ? 'D' : 'J');
        var publication = s.program.publish(new ProgramLinker.Definition("prompt.function." + id,
                Map.of(symbol, new ProgramLinker.Code(handle, carrier.toString())), Map.of()));
        long token = publication.exportToken(symbol);
        s.code.add(publication);
        return token;
    }

    /** A managed descriptor and an exact typed method constitute a binding.
     * No native symbol lookup or host address can be supplied by HolyC source. */
    private static void registerPlatform(Session s, String name, MethodHandle target, Parameter returnType,
            AirWordClass.Type result, List<Parameter> params, List<AirWordClass.Type> arguments,
            Map<Integer, Long> defaults) {
        registerPlatform(s, name, target, returnType, result, params, arguments, defaults, false);
    }

    static long hostPointer(long value) {
        return value;
    }

    private static long kernelDocumentPointer(long value) {
        return value;
    }

    private static final MethodHandle HOST_POINTER, KERNEL_DOC_POINTER;
    static {
        try {
            HOST_POINTER = MethodHandles.lookup().findStatic(
                    PromptHost.class, "hostPointer", MethodType.methodType(long.class, long.class));
            KERNEL_DOC_POINTER = MethodHandles.lookup().findStatic(
                    PromptHost.class, "kernelDocumentPointer", MethodType.methodType(long.class, long.class));
        } catch (ReflectiveOperationException ex) {
            throw new ExceptionInInitializerError(ex);
        }
    }

    private static void registerPlatform(Session s, String name, MethodHandle target, Parameter returnType,
            AirWordClass.Type result, List<Parameter> params, List<AirWordClass.Type> arguments,
            Map<Integer, Long> defaults, boolean guestMemory) {
        if (s.platformFunctions.containsKey(name) || s.functions.size() >= CirLoopLowering.MODULE_SLOTS - 1
                || params.size() != arguments.size() || params.size() > 16
                || defaults.keySet().stream().anyMatch(i -> i < 0 || i >= params.size()))
            throw new IllegalArgumentException("Invalid HolyC platform signature for " + name);
        var signature = MethodType.methodType(result == AirWordClass.Type.F64 ? double.class : long.class,
                arguments.stream()
                        .map(t -> t == AirWordClass.Type.F64 ? double.class : long.class)
                        .toArray(Class<?>[] ::new));
        if (!signature.equals(target.type()))
            throw new IllegalArgumentException("Wrong managed target descriptor for " + name);
        var prototype = new AirWordClass.Function(
                name, params.size(), 0, List.of(), List.of(), result, arguments, List.of());
        var binding = new Definition(prototype, target, returnType, params, defaults, 0);
        s.platformFunctions.put(name, binding);
        s.functions.add(binding);
    }

    private static Parameter parameter(KernelExports.Type type) {
        return new Parameter(type.raw(), type.raw() == 9 ? type.name() : null, type.depth(), type.flags());
    }

    private static AirWordClass.Type carrier(KernelExports.Type type) {
        return type.carrier() == double.class ? AirWordClass.Type.F64 : AirWordClass.Type.I64;
    }

    // Only addresses allocated to HolyC callers may be released,
    // not arbitrary task or compiler allocations.
    private static long allocationHeap(Session s, long task) {
        return task == 0 ? s.durableHeap : task;
    }

    private static long rememberAllocation(Session s, long address) {
        if (address != 0 && !s.ownedBlocks.add(address))
            throw new IllegalStateException("Duplicate live HolyC allocation");
        return address;
    }

    private static long rememberDirectory(Session s, long table) {
        if (table == 0)
            return 0;
        var entries = s.heap.allocation(table);
        for (long offset = 0; offset < entries.byteSize(); offset += Long.BYTES) {
            long address = entries.get(LONG, offset);
            if (address == 0)
                return rememberAllocation(s, table);
            rememberAllocation(s, address);
        }
        throw new IllegalStateException("Host VFS directory must be NULL-terminated");
    }

    private static void freeAllocation(Session s, long address) {
        if (address == 0)
            return;
        if (!s.ownedBlocks.release(address))
            throw new SourceFailure("Free requires a live ordinary guest allocation");
    }

    static DataHeap.GuestBlocks.Access heapAccess(boolean canFree, boolean canSize) {
        var s = current();
        return s.ownedBlocks.new Access(
                s.compilerScope, () -> s == current() && s.task == currentTask(), canFree, canSize);
    }

    static DataHeap.GuestBlocks.Pending beginOwnedResult() {
        var s = current();
        if (s.task != currentTask())
            throw new SourceFailure("Foreign application task");
        return s.ownedBlocks.new Pending(s.compilerScope);
    }

    private static long spriteTransform(Session s, MethodHandle transform, long source, long matrix)
            throws Throwable {
        try (var scope = s.heap.enter(s.durableHeap)) {
            long address = (long) transform.invokeExact(source, matrix);
            return DataHeap.Results.owns(address) ? address : rememberAllocation(s, address);
        }
    }

    private static long spriteInterpolate(
            Session s, MethodHandle interpolate, double factor, long first, long second) throws Throwable {
        try (var scope = s.heap.enter(s.durableHeap)) {
            long address = (long) interpolate.invokeExact(factor, first, second);
            return DataHeap.Results.owns(address) ? address : rememberAllocation(s, address);
        }
    }

    private static void registerExport(Session s, KernelExports.Target target)
            throws ReflectiveOperationException {
        registerExport(s, target, target.checksRecords());
    }

    private static void registerExport(Session s, KernelExports.Target target, boolean guestMemory)
            throws ReflectiveOperationException {
        registerExport(s, target, guestMemory, target.signature().defaults());
    }

    private static void registerExport(Session s, KernelExports.Target target, boolean guestMemory,
            Map<Integer, Long> defaults) throws ReflectiveOperationException {
        var fn = target.signature();
        var handle = target.handle();
        if (fn.name().equals("DirCur") || fn.name().equals("StrNew") || fn.name().equals("__StrNew")
                || fn.name().startsWith("Mat4x4") && fn.name().endsWith("New")) {
            var lookup = MethodHandles.lookup();
            var unary = MethodType.methodType(long.class, Session.class, long.class);
            var heap = lookup.findStatic(PromptHost.class, "allocationHeap", unary).bindTo(s);
            var owned = lookup.findStatic(PromptHost.class, "rememberAllocation", unary).bindTo(s);
            handle = MethodHandles.filterArguments(handle, fn.args().size() - 1, heap);
            handle = MethodHandles.filterReturnValue(handle, owned);
        } else if (fn.name().equals("SpriteTransform") || fn.name().equals("SpriteInterpolate")) {
            var method = fn.name().equals("SpriteTransform") ? "spriteTransform" : "spriteInterpolate";
            var wrapper = MethodHandles.lookup().findStatic(PromptHost.class, method,
                    handle.type().insertParameterTypes(0, Session.class, MethodHandle.class));
            handle = MethodHandles.insertArguments(wrapper, 0, s, handle);
        }
        registerPlatform(s, fn.name(), handle, parameter(fn.result()), carrier(fn.result()),
                fn.args().stream().map(PromptHost::parameter).toList(),
                fn.args().stream().map(PromptHost::carrier).toList(), defaults, guestMemory);
    }

    private static long durableBytes(Session s, byte[] data) {
        long address = DataHeap.calloc(data.length, s.durableHeap);
        if (address == 0)
            throw new OutOfMemoryError("HolyC define");
        MemorySegment.copy(MemorySegment.ofArray(data), 0, s.heap.allocation(address), 0, data.length);
        return address;
    }

    // Src/KDefine.HC uses Fs->hash_table. Keep this table alive across
    // UserTaskCont compiler resets, without giving the raw parser guest-owned
    // bucket pointers or modifying an inherited boot table.
    private static void openTaskHash(Session s) throws Throwable {
        try (var scope = s.heap.enter(s.durableHeap)) {
            long slot = s.task + KernelTypes.memberOffset("CTask", "hash_table");
            long table = (long) method(s.guest, "HashTableNew", long.class, 2).invokeExact(1024L, 0L);
            KernelTypes.bindLiterals(s.guest, s.heap, table, KernelTypes.literals());
            long inherited = s.heap.load(slot, 8);
            s.heap.store(table + KernelTypes.memberOffset("CHashTable", "next"), inherited, 8);
            s.taskHashSlot = slot;
            s.taskHashTable = table;
        }
    }

    // A renderer on another guest task may read this CTask concurrently.
    // Only projected code in the owning prompt sees the session hash;
    // never publish pointers from the compiler domain into the live task.
    static long kernelTaskHash(long address) {
        var s = ACTIVE.get();
        return s != null && address == s.taskHashSlot && s.task == currentTask() ? s.taskHashTable : 0;
    }

    static boolean ownsLiveFrame(DataHeap owner, long address, int width) {
        // AIR only reports the current thread's frames until their matching return.
        return air.runtime.NativeMemory.frameBytesRemaining(address) >= width && current().heap == owner;
    }

    // Only copy expansion text to the separate, short-lived compiler heap.
    // The projected HCRT owns the actual record, lookup, list and formatting.
    private static void publishDefine(Session s, String key, long data, long bytes) throws Throwable {
        if (s.task != currentTask() || s.compilerScope == null)
            return;
        String value = identifier(s, data);
        if (s.defineBytes + bytes + value.length() + 1 > LiveOperands.MAX_SESSION_LITERAL_BYTES)
            throw new SourceFailure("Oversized HolyC define");
        s.defineBytes += bytes + value.length() + 1;
        s.defines.put(key, value);
        try (var scope = s.heap.enter(s.compilerHeap)) {
            KernelTypes.bindLiterals(
                    s.guest, s.heap, KernelTypes.defineTable(s.heap, s.cc), Map.of(key, value));
        }
    }

    private static String defineName(Session s, long name) {
        String key = identifier(s, name);
        if (key.isEmpty() || key.length() > 144)
            throw new SourceFailure("Invalid or oversized HolyC define");
        return key;
    }

    // A source #define comes from Lex rather than a prompt invocation.
    // Publish it through exactly the same HCRT path as DefineLoad.
    public static void lexHashAdd(long entry, long table) throws Throwable {
        var s = ACTIVE.get();
        if (s != null && s.taskHashSlot != 0
                && s.heap.load(entry + KernelTypes.memberOffset("CHash", "type"), 4)
                        == KernelTypes.integerLiteral("HTT_DEFINE_STR")) {
            long name = s.heap.load(entry + KernelTypes.memberOffset("CHash", "str"), 8);
            long data = s.heap.load(entry + KernelTypes.memberOffset("CHashDefineStr", "data"), 8);
            long installed = (long) s.platformFunctions.get("DefineLoad").handle().invokeExact(name, data);
            if (installed == 0)
                throw new SourceFailure("Could not publish HolyC define");
        } else {
            LoopHost.HashAdd(entry, table);
        }
    }

    private static long writeDefine(MethodHandle body, boolean list, long name, long data) throws Throwable {
        var s = current();
        String key = defineName(s, name);
        long bytes = key.length() + 1 + KernelTypes.recordBytes("CHashDefineStr");
        long length = cString(s, data).length;
        if (list) {
            // KDefine indexes the caller's list, not the copy in entry->data.
            // A live caller may supply a stack array or free it immediately.
            var tail = s.heap.guestTail(data);
            long cursor = 0;
            while (true) {
                long end = tail == null
                        ? -1
                        : tail.indexOfNul(cursor, Math.min(tail.byteSize(), LiveOperands.MAX_LITERAL));
                if (end < 0)
                    throw new SourceFailure("Unterminated or oversized HolyC define list");
                if (end == cursor)
                    break;
                cursor = end + 1;
                bytes += Long.BYTES;
            }
            bytes += (cursor + 1) * 2 - length;
            if (s.defineBytes + bytes + length > LiveOperands.MAX_SESSION_LITERAL_BYTES)
                throw new SourceFailure("Oversized HolyC define list");
            long copy = DataHeap.calloc(cursor + 1, s.durableHeap);
            if (copy == 0)
                throw new OutOfMemoryError("HolyC define list");
            DataHeap.View.copy(tail, 0, s.heap.viewTail(copy), 0, cursor + 1);
            data = copy;
        } else if (s.defineBytes + bytes + length > LiveOperands.MAX_SESSION_LITERAL_BYTES)
            throw new SourceFailure("Oversized HolyC define");
        long entry = (long) body.invokeExact(name, data);
        publishDefine(
                s, key, s.heap.load(entry + KernelTypes.memberOffset("CHashDefineStr", "data"), 8), bytes);
        return entry;
    }

    private static void printDefine(MethodHandle body, long name, long format, long argc, long argv)
            throws Throwable {
        var s = current();
        String key = defineName(s, name);
        body.invokeExact(name, format, argc, argv);
        long data = (long) s.platformFunctions.get("Define").handle().invokeExact(name);
        publishDefine(s, key, data, key.length() + 1 + KernelTypes.recordBytes("CHashDefineStr"));
    }

    private static long readDefine(MethodHandle body, long absent, long sub, long name) throws Throwable {
        if (name == 0)
            return absent;
        if (cString(current(), name).length > 145)
            throw new SourceFailure("Oversized define name");
        return body.type().parameterCount() == 1 ? (long) body.invokeExact(name)
                                                 : (long) body.invokeExact(sub, name);
    }

    private static Object useStockFileIO(MethodHandle body, boolean mask, Object[] args) throws Throwable {
        var s = current();
        s.stockVfsUsed = true;
        long curDir = s.task + KernelTypes.memberOffset("CTask", "cur_dir");
        var old = s.heap.viewTail(s.heap.load(curDir, 8));
        try (var selection = GuestHostIO.savePathSelection()) {
            GuestHostIO.validateRequestedPath((long) args[0]);
            return body.invokeWithArguments(args);
        } catch (GuestHostIO.PathDenied denied) {
            throw new SourceFailure((mask ? "Cannot enumerate the guest directory: " : "") + denied.getMessage());
        } finally {
            var now = s.heap.viewTail(s.heap.load(curDir, 8));
            if (now == null ? old != null : old == null || !old.sameAllocation(now))
                GuestHostIO.restoreTaskDirectory();
        }
    }

    private static MethodHandle kernelMethod(Session s, String name, Class<?> result, int arity)
            throws ReflectiveOperationException {
        return method(
                Class.forName("HolyCKernelTypes", false, s.guest.getClassLoader()), name, result, arity);
    }

    private static final java.security.SecureRandom ENTROPY = new java.security.SecureRandom();

    private static long csprng(long buf, long sz) {
        if (buf == 0 || sz < 0)
            return 0;
        if (sz == 0)
            return 1;
        if (sz > (1 << 20))
            throw new IllegalArgumentException("CSPRNG request exceeds limit");
        var view = DataHeap.currentOwner().viewTail(buf);
        if (view == null || view.byteSize() < sz)
            throw new IndexOutOfBoundsException("CSPRNG buffer outside guest memory");
        byte[] bytes = new byte[(int) sz];
        ENTROPY.nextBytes(bytes);
        DataHeap.View.copy(MemorySegment.ofArray(bytes), 0, view, 0, bytes.length);
        return 1;
    }

    private static long isCmdLineMode(Session s) {
        return s.terminal == null ? 1L : 0L;
    }

    private static long isValidPtr(long p) {
        return p != 0 && DataHeap.currentOwner().containsRange(p, 1) ? 1L : 0L;
    }

    private static double getVolume(Session s) {
        return s.volume;
    }

    private static void setVolume(Session s, double v) {
        s.volume = Math.max(0.0, Math.min(1.0, Double.isFinite(v) ? v : 0.0));
    }

    private static long sixtyFps() {
        return 1L;
    }

    private static void sleepMillis(long ms) {
        if (ms <= 0)
            return;
        try {
            Thread.sleep(Math.min(ms, 60_000L));
        } catch (InterruptedException ex) {
            Thread.currentThread().interrupt();
        }
    }

    private static void sleepMicros(long us) {
        if (us <= 0)
            return;
        long capped = Math.min(us, 60_000_000L);
        try {
            Thread.sleep(capped / 1000L, (int) ((capped % 1000L) * 1000L));
        } catch (InterruptedException ex) {
            Thread.currentThread().interrupt();
        }
    }

    private static void writeProtectMemCpy(long dst, long src, long n) {
        LiveDataMemory.MemCpy(dst, src, n);
    }

    private static void vfsTruncate(long ptr, long size) {
        GuestHostIO.truncate(ptr, size);
    }

    private static synchronized GuestMultiCore ensureMultiCore(Session s) {
        if (s.multiCore != null)
            return s.multiCore;
        int requested = Integer.getInteger("aiwnios.mpCnt", 0);
        int ncores = requested > 0 ? requested
                                   : Math.min(Math.max(Runtime.getRuntime().availableProcessors(), 2), 4);
        long taskSigOff = KernelTypes.memberOffset("CTask", "task_signature");
        long taskSigVal = s.heap.load(s.task + taskSigOff, 4);
        s.multiCore = new GuestMultiCore(s.heap, s.durableHeap, ncores, KernelTypes.recordBytes("CCPU"),
                KernelTypes.memberOffset("CCPU", "num"), KernelTypes.memberOffset("CCPU", "addr"),
                KernelTypes.memberOffset("CCPU", "seth_task"), KernelTypes.recordBytes("CTask"),
                KernelTypes.memberOffset("CTask", "addr"), KernelTypes.memberOffset("CTask", "data_heap"),
                taskSigOff, taskSigVal);
        return s.multiCore;
    }

    private static long mpCount(Session s) {
        // A desktop session must not advertise CPUs owned by the independent
        // headless pool: its globals point into the actual boot CCPU array.
        if (s.queue != null)
            return GuestScheduler.cpuCount();
        return ensureMultiCore(s).cpuCount();
    }

    private static long invokeOnMultiCore(Session s, long token, long arg) throws Throwable {
        // The worker has its own Fs but shares the same guest address space.
        ACTIVE.set(s);
        try {
            return air.runtime.NativeCalls.invokeManaged(token, new long[] {arg}, "J:J");
        } finally {
            ACTIVE.remove();
        }
    }

    private static long mpJobQue(
            Session s, long addr, long arg, long targetCpu, long flags, long a4, long a5, long a6, long a7) {
        boolean autoFree = (flags & (1L << KernelTypes.integerLiteral("JOBf_FREE_ON_COMPLETE"))) != 0;
        return ensureMultiCore(s).submitJob((int) targetCpu, () -> invokeOnMultiCore(s, addr, arg), autoFree);
    }

    private static long mpJobResGet(Session s, long job) throws Throwable {
        return ensureMultiCore(s).awaitJob(job);
    }

    private static long mpJobResScan(Session s, long job, long resOut) throws Throwable {
        return ensureMultiCore(s).pollJob(job, resOut);
    }

    private static void mpSpawnCore(Session s, long fp, long arg, long cpu) {
        long taskSigOff = KernelTypes.memberOffset("CTask", "task_signature");
        ensureMultiCore(s).spawnTask((int) cpu,
                ()
                        -> invokeOnMultiCore(s, fp, arg),
                KernelTypes.memberOffset("CTask", "addr"), taskSigOff, s.heap.load(s.task + taskSigOff, 4));
    }

    private static void mpYield() {
        if (GuestScheduler.scheduled())
            GuestScheduler.yieldTask();
        else
            Thread.yield();
    }

    private static void mpSleep(long ms) {
        if (GuestScheduler.scheduled())
            GuestScheduler.sleepMillis(ms);
        else
            sleepMillis(ms);
    }

    private static void mpSleepUntil(long wakeJiffy) {
        mpSleep(wakeJiffy - GuestHostIO.ticksMillis());
    }

    private static void mpExit() {
        if (GuestScheduler.scheduled())
            GuestScheduler.stopTask(currentTask(), false);
        throw new SourceFailure("Exit requires a scheduled guest task");
    }

    private static void hostNoop0() {
    }

    private static void hostNoop1(long a) {
    }

    private static void hostNoop2(long a, long b) {
    }

    private static void hostNoop3(long a, long b, long c) {
    }

    private static long zero0() {
        return 0L;
    }

    private static long zero1(long a) {
        return 0L;
    }

    private static long zero2(long a, long b) {
        return 0L;
    }

    private static long zero3(long a, long b, long c) {
        return 0L;
    }

    private static void termSize(long colsPtr, long rowsPtr) {
        var heap = DataHeap.currentOwner();
        if (colsPtr != 0)
            heap.store(colsPtr, 80L, 8);
        if (rowsPtr != 0)
            heap.store(rowsPtr, 60L, 8);
    }

    private static long getClipboard(Session s) {
        long p = s.ownedBlocks.allocate(s.clipboard.length, 0);
        if (p != 0) {
            var heap = DataHeap.currentOwner();
            for (int i = 0; i < s.clipboard.length; i++)
                heap.store(p + i, s.clipboard[i] & 0xffL, 1);
        }
        return p;
    }

    private static void setClipboard(Session s, long ptr) {
        if (ptr == 0) {
            s.clipboard = new byte[] {0};
            return;
        }
        s.clipboard = cString(s, ptr);
    }

    private static long callToken0(long token) throws Throwable {
        return air.runtime.NativeCalls.invokeManaged(token, new long[0], ":J");
    }

    private static long callTokenArgs(long token, long argc, long argv) throws Throwable {
        if (argc < 0 || argc > 16)
            throw new IllegalArgumentException("Invalid CallArgs count: " + argc);
        var heap = DataHeap.currentOwner();
        long[] args = new long[(int) argc];
        for (int i = 0; i < args.length; i++)
            args[i] = heap.load(argv + 8L * i, 8);
        return air.runtime.NativeCalls.invokeManaged(token, args, "J".repeat(args.length) + ":J");
    }

    private static long callTokenVaArgs(long token, long argc1, long argv1, long[] vaArgs) throws Throwable {
        if (argc1 < 0 || argc1 + vaArgs.length > 16)
            throw new IllegalArgumentException("Invalid CallVaArgs count: " + (argc1 + vaArgs.length));
        int n1 = (int) argc1;
        long[] args = new long[n1 + vaArgs.length];
        if (n1 > 0) {
            var heap = DataHeap.currentOwner();
            for (int i = 0; i < n1; i++)
                args[i] = heap.load(argv1 + 8L * i, 8);
        }
        System.arraycopy(vaArgs, 0, args, n1, vaArgs.length);
        return air.runtime.NativeCalls.invokeManaged(token, args, "J".repeat(args.length) + ":J");
    }

    private static long heapCtrlInit(long hc, long task, long isCode) {
        return hc != 0 ? hc : DataHeap.currentOwner().registerHeap();
    }

    private static void heapCtrlDel(long hc) {
        if (hc != 0)
            DataHeap.currentOwner().retireHeap(hc);
    }

    private static void exitGuest(long code) {
        throw new GuestExceptions.Thrown(code);
    }

    private static void unassembleFunction(Session s, long namePtr) throws Throwable {
        if (namePtr == 0) {
            output(s, "; jvm: Uf(NULL)\n");
            return;
        }
        String name = text(s, namePtr);
        byte[] liveBytes = s.compiledClassBytes.get(name);
        if (liveBytes != null) {
            String mname = s.compiledMethodNames.getOrDefault(name, name);
            output(s, JvmDisassembler.disassemble(liveBytes, mname));
            return;
        }
        String owner = s.platformClassNames.get(name);
        var loader = s.guest.getClassLoader();
        if (owner != null) {
            output(s, JvmDisassembler.disassembleResource(loader, owner, name));
            return;
        }
        for (String candidate : List.of("HcrtAuto_" + name, "HcrtCompiledGraphics", "HcrtCompiledKernel",
                     "HcrtCompiledDolDoc", "HcrtCompiledTask", "HcrtCompiledDefines", "HcrtCompiledKeyboard",
                     "HcrtCompiledMouse", "HcrtGamePrimitives", "HcrtGameMath", "HcrtVectorMath",
                     "HcrtDrawing", "HcrtRaster3D", "HcrtSpriteEdit", "HcrtGameSettings",
                     "HcrtBounded_DolDoc")) {
            try (var stream = loader.getResourceAsStream(candidate + ".class")) {
                if (stream == null)
                    continue;
                String out = JvmDisassembler.disassemble(stream.readAllBytes(), name);
                if (!out.startsWith("; jvm: method '")) {
                    output(s, out);
                    return;
                }
            } catch (java.io.IOException ignored) {
            }
        }
        var def = s.platformFunctions.get(name);
        if (def != null) {
            output(s, "; jvm: host binding " + name + " " + def.handle().type().descriptorString() + "\n");
            return;
        }
        output(s, "; jvm: no JVM bytecode found for '" + name + "'\n");
    }

    private static void registerKernelContext(Session s) throws Throwable {
        try {
            Class.forName("HolyCKernelTypes", false, s.guest.getClassLoader());
        } catch (ClassNotFoundException noKernelTypes) {
            return;
        }
        var lookup = MethodHandles.lookup();
        for (var target : KernelExports.scalars())
            registerExport(s, target);
        // A prompt has an output stream even without graphics or a KeyDev list.
        var chars = KernelExports.signature("PutChars");
        var packed = lookup
                            .findStatic(PromptHost.class, "putChars",
                                     chars.descriptor().insertParameterTypes(0, Session.class))
                             .bindTo(s);
        registerExport(s, KernelExports.target(chars.name(), packed));
        for (var entry : Map.of("CmpCtrlNew", "newScanner", "CmpCtrlDel", "closeScanner",
                     "Lex", "scanToken", "PrsKeyWord", "scanKeyword").entrySet()) {
            var fn = KernelExports.signature(entry.getKey());
            registerExport(s, KernelExports.target(fn.name(),
                    lookup.findStatic(PromptHost.class, entry.getValue(), fn.descriptor())), true,
                    fn.kernelDefaults());
        }
        KernelTypes.verifyQueueLayout();
        // Queue and filename logic is linked from the checked HCRT manifest.
        // Keep only the host memory/atomic primitives here.
        for (var name : List.of("MemCpy", "MemCmp", "MemSet", "MemSetU16", "MemSetU32", "MemSetU64",
                     "MemSetI64", "Bt", "Bts", "Btr", "Btc", "LBts", "LBtr", "LBtc", "LBEqu")) {
            String method = switch (name) {
                case "MemSetI64" -> "MemSetU64";
                case "LBts", "LBtr", "LBtc" -> name.substring(1);
                default -> name;
            };
            registerExport(s,
                    KernelExports.target(name,
                            lookup.findStatic(LiveDataMemory.class, method,
                                    KernelExports.signature(name).descriptor())),
                    true);
        }
        for (var name : List.of("MAlloc", "CAlloc", "__MAlloc", "__CAlloc"))
            registerExport(s,
                    KernelExports.target(name,
                            lookup.findVirtual(DataHeap.GuestBlocks.class, "allocate",
                                          KernelExports.signature(name).descriptor())
                                    .bindTo(s.ownedBlocks)),
                    true); // DataHeap validates the task or heap handle by kind.
        registerExport(s,
                KernelExports.target("MSize",
                        lookup.findStatic(
                                DataHeap.class, "msize", KernelExports.signature("MSize").descriptor())),
                true);
        for (var name : List.of("StrNew", "__StrNew"))
            registerExport(s,
                    KernelExports.target(name,
                            lookup.findStatic(GuestStrings.class, "strNew",
                                    KernelExports.signature(name).descriptor())),
                    true); // GuestStrings validates registered strings and their full NUL extent.
        registerExport(s, KernelExports.target("Unix2CDate", kernelMethod(s, "Unix2CDate", long.class, 1)));
        registerExport(s, KernelExports.target("Now", kernelMethod(s, "Now", long.class, 0)));
        registerExport(s,
                KernelExports.target("UnixNow",
                        lookup.findStatic(GuestHostIO.class, "unixNow",
                                KernelExports.signature("UnixNow").descriptor())));
        registerExport(s,
                KernelExports.target("FUnixTime",
                        lookup.findStatic(GuestHostIO.class, "fileUnixTime",
                                KernelExports.signature("FUnixTime").descriptor())),
                true);
        for (var pair :
                Map.ofEntries(Map.entry("VFsSetDrv", "setDrive"), Map.entry("VFsDriveMounted", "driveMounted"), Map.entry("VFsSetPwd", "setPwd"),
                           Map.entry("VFsExists", "exists"), Map.entry("VFsIsDir", "isDir"),
                           Map.entry("VFsFSize", "fileSize"), Map.entry("VFsDirMk", "mkdir"),
                           Map.entry("VFsFRead", "read"), Map.entry("VFsFWrite", "write"),
                           Map.entry("VFsDir", "list"), Map.entry("VFsFOpen", "open"),
                           Map.entry("VFsFClose", "closeFile"), Map.entry("VFsFSeek", "seek"),
                           Map.entry("VFsFBlkRead", "blockRead"), Map.entry("VFsFBlkWrite", "blockWrite"),
                           Map.entry("VFsDel", "delete"), Map.entry("PutS2", "putS"),
                           Map.entry("DbgPutS", "putS"), Map.entry("CmdLineGetStr", "cmdLineGetStr"))
                        .entrySet()) {
            var fn = KernelExports.signature(pair.getKey());
            var mh = lookup.findStatic(GuestHostIO.class, pair.getValue(), fn.descriptor());
            if (pair.getKey().equals("VFsFRead") || pair.getKey().equals("VFsDir")
                    || pair.getKey().equals("CmdLineGetStr")) {
                var owned = lookup.findStatic(PromptHost.class,
                                          pair.getKey().equals("VFsDir") ? "rememberDirectory" : "rememberAllocation",
                                          MethodType.methodType(long.class, Session.class, long.class))
                                    .bindTo(s);
                mh = MethodHandles.filterReturnValue(mh, owned);
            }
            registerExport(s, KernelExports.target(pair.getKey(), mh), true);
        }
        registerExport(s,
                KernelExports.target("VFsFTrunc",
                        lookup.findStatic(PromptHost.class, "vfsTruncate",
                                KernelExports.signature("VFsFTrunc").descriptor())),
                true);
        registerExport(s,
                KernelExports.target("CSPRNG",
                        lookup.findStatic(
                                PromptHost.class, "csprng", KernelExports.signature("CSPRNG").descriptor())),
                true);
        for (var name : List.of("IsCmdLineMode", "IsCmdLineMode2"))
            registerExport(s,
                    KernelExports.target(name,
                            lookup.findStatic(PromptHost.class, "isCmdLineMode",
                                          MethodType.methodType(long.class, Session.class))
                                    .bindTo(s)));
        registerExport(s,
                KernelExports.target("IsValidPtr",
                        lookup.findStatic(PromptHost.class, "isValidPtr",
                                KernelExports.signature("IsValidPtr").descriptor())),
                true);
        registerExport(s,
                KernelExports.target("GetVolume",
                        lookup.findStatic(PromptHost.class, "getVolume",
                                      MethodType.methodType(double.class, Session.class))
                                .bindTo(s)));
        registerExport(s,
                KernelExports.target("SetVolume",
                        lookup.findStatic(PromptHost.class, "setVolume",
                                      MethodType.methodType(void.class, Session.class, double.class))
                                .bindTo(s)));
        registerExport(s,
                KernelExports.target("_SixtyFPS",
                        lookup.findStatic(PromptHost.class, "sixtyFps",
                                KernelExports.signature("_SixtyFPS").descriptor())));
        registerExport(s,
                KernelExports.target("__Sleep",
                        lookup.findStatic(PromptHost.class, "sleepMillis",
                                KernelExports.signature("__Sleep").descriptor())));
        registerExport(s,
                KernelExports.target("__SleepHP",
                        lookup.findStatic(PromptHost.class, "sleepMicros",
                                KernelExports.signature("__SleepHP").descriptor())));
        registerExport(s,
                KernelExports.target("WriteProtectMemCpy",
                        lookup.findStatic(PromptHost.class, "writeProtectMemCpy",
                                KernelExports.signature("WriteProtectMemCpy").descriptor())),
                true);
        registerExport(s,
                KernelExports.target("__GetTicks",
                        lookup.findStatic(GuestHostIO.class, "ticksMillis",
                                KernelExports.signature("__GetTicks").descriptor())));
        registerExport(s,
                KernelExports.target("__GetTicksHP",
                        lookup.findStatic(GuestHostIO.class, "ticksMicros",
                                KernelExports.signature("__GetTicksHP").descriptor())));
        registerExport(s,
                KernelExports.target("TermSize",
                        lookup.findStatic(PromptHost.class, "termSize",
                                KernelExports.signature("TermSize").descriptor())),
                true);
        registerExport(s,
                KernelExports.target("AiwniosGetClipboard",
                        lookup.findStatic(PromptHost.class, "getClipboard",
                                      MethodType.methodType(long.class, Session.class))
                                .bindTo(s)));
        registerExport(s,
                KernelExports.target("AiwniosSetClipboard",
                        lookup.findStatic(PromptHost.class, "setClipboard",
                                      MethodType.methodType(void.class, Session.class, long.class))
                                .bindTo(s)),
                true);
        registerExport(s,
                KernelExports.target("AiwnIsEmbeddedCompiler",
                        lookup.findStatic(PromptHost.class, "zero0", MethodType.methodType(long.class))));
        for (var name : List.of("BlkDevsInitAll", "AiwniosTUIEnable"))
            registerExport(s,
                    KernelExports.target(name,
                            lookup.findStatic(
                                    PromptHost.class, "hostNoop0", MethodType.methodType(void.class))));
        for (var name : List.of("AIWNIOS_SetCaptureMouse", "SetKBCallback", "SetMSCallback"))
            registerExport(s,
                    KernelExports.target(name,
                            lookup.findStatic(PromptHost.class, "hostNoop1",
                                    MethodType.methodType(void.class, long.class))),
                    true);
        registerExport(s,
                KernelExports.target("MPAwake",
                        lookup.findStatic(GuestScheduler.class, "wakeTask",
                                MethodType.methodType(void.class, long.class))),
                true);
        registerExport(s,
                KernelExports.target("Call",
                        lookup.findStatic(PromptHost.class, "callToken0",
                                KernelExports.signature("Call").descriptor())),
                true);
        registerExport(s,
                KernelExports.target("CallArgs",
                        lookup.findStatic(PromptHost.class, "callTokenArgs",
                                KernelExports.signature("CallArgs").descriptor())),
                true);
        var callVa = KernelExports.signature("CallVaArgs", true);
        registerVariadic(s, callVa,
                lookup.findStatic(PromptHost.class, "callTokenVaArgs",
                        callVa.descriptor().appendParameterTypes(long[].class)));
        registerExport(s,
                KernelExports.target("HeapCtrlInit",
                        lookup.findStatic(PromptHost.class, "heapCtrlInit",
                                KernelExports.signature("HeapCtrlInit").descriptor())),
                true);
        registerExport(s,
                KernelExports.target("HeapCtrlDel",
                        lookup.findStatic(PromptHost.class, "heapCtrlDel",
                                KernelExports.signature("HeapCtrlDel").descriptor())),
                true);
        registerExport(s,
                KernelExports.target("ExitAiwnios",
                        lookup.findStatic(PromptHost.class, "exitGuest",
                                KernelExports.signature("ExitAiwnios").descriptor())));
        registerExport(s,
                KernelExports.target("Uf",
                        lookup.findStatic(PromptHost.class, "unassembleFunction",
                                      MethodType.methodType(void.class, Session.class, long.class))
                                .bindTo(s)),
                true);
        // Hardware / CPU-context host primitives (userspace-safe JVM semantics).
        for (var name : List.of("InU8", "InU16", "InU32", "Caller"))
            registerExport(s,
                    KernelExports.target(name,
                            lookup.findStatic(PromptHost.class, "zero1",
                                    MethodType.methodType(long.class, long.class))));
        registerExport(s,
                KernelExports.target("GetRBP",
                        lookup.findStatic(PromptHost.class, "zero0", MethodType.methodType(long.class))));
        registerExport(s,
                KernelExports.target("BoundsCheck",
                        lookup.findStatic(PromptHost.class, "zero2",
                                MethodType.methodType(long.class, long.class, long.class))),
                true);
        registerExport(s,
                KernelExports.target("MPSetProfilerInt",
                        lookup.findStatic(PromptHost.class, "zero3",
                                MethodType.methodType(long.class, long.class, long.class, long.class))),
                true);
        for (var name : List.of("OutU8", "OutU16", "OutU32"))
            registerExport(s,
                    KernelExports.target(name,
                            lookup.findStatic(PromptHost.class, "hostNoop2",
                                    MethodType.methodType(void.class, long.class, long.class))));
        for (var name : List.of("RepInU8", "RepInU16", "RepInU32", "RepOutU8", "RepOutU16", "RepOutU32"))
            registerExport(s,
                    KernelExports.target(name,
                            lookup.findStatic(PromptHost.class, "hostNoop3",
                                    MethodType.methodType(void.class, long.class, long.class, long.class))),
                    true);
        registerExport(s,
                KernelExports.target("SpawnCore",
                        lookup.findStatic(PromptHost.class, "mpSpawnCore",
                                      MethodType.methodType(
                                              void.class, Session.class, long.class, long.class, long.class))
                                .bindTo(s)),
                true);
        for (var name : List.of("SetFs", "SetGs", "PolyFillSetFs"))
            registerExport(s,
                    KernelExports.target(name,
                            lookup.findStatic(PromptHost.class, "hostNoop1",
                                    MethodType.methodType(void.class, long.class))),
                    true);
        for (var name : List.of("InitCPUs", "MPIntsInit", "CoreAPSethTask"))
            registerExport(s,
                    KernelExports.target(name,
                            lookup.findStatic(
                                    PromptHost.class, "hostNoop0", MethodType.methodType(void.class))));
        registerExport(s,
                KernelExports.target("PolyFillFs",
                        lookup.findStatic(
                                PromptHost.class, "currentTask", MethodType.methodType(long.class))));
        // Net* TCP/UDP/DNS/Poll/Mux sockets backed by java.net / java.nio.channels (GuestNet).
        for (var pair :
                Map.ofEntries(Map.entry("NetLastError", "lastError"),
                           Map.entry("NetIP4ByHost", "ip4ByHost"), Map.entry("NetAddrNew", "addrNew"),
                           Map.entry("NetAddrDel", "addrDel"), Map.entry("NetSocketNew", "socketNew"),
                           Map.entry("NetBindIn", "bindIn"), Map.entry("NetListen", "listen"),
                           Map.entry("NetAccept", "accept"), Map.entry("NetAcceptPeer", "acceptPeer"),
                           Map.entry("NetConnect", "connect"), Map.entry("NetConnectTimeout", "connectTimeout"),
                           Map.entry("NetRead", "read"), Map.entry("NetWrite", "write"),
                           Map.entry("NetSendVec", "sendVec"),
                           Map.entry("NetShutdown", "shutdown"), Map.entry("NetClose", "close"),
                           Map.entry("NetSetOpt", "setOpt"), Map.entry("NetGetOpt", "getOpt"),
                           Map.entry("NetLocalAddr", "localAddr"), Map.entry("NetPeerAddr", "peerAddr"),
                           Map.entry("NetPollForRead", "pollForRead"),
                           Map.entry("NetPollForWrite", "pollForWrite"),
                           Map.entry("NetPollForHangup", "pollForHangup"),
                           Map.entry("NetPoll", "netPoll"),
                           Map.entry("NetMuxNew", "muxNew"), Map.entry("NetMuxAdd", "muxAdd"),
                           Map.entry("NetMuxMod", "muxMod"), Map.entry("NetMuxDel", "muxDel"),
                           Map.entry("NetMuxWait", "muxWait"), Map.entry("NetMuxFree", "muxFree"),
                           Map.entry("NetUDPSocketNew", "udpSocketNew"),
                           Map.entry("NetUDPBind", "udpBind"),
                           Map.entry("NetUDPAddrNew", "udpAddrNew"), Map.entry("NetUDPAddrDel", "udpAddrDel"),
                           Map.entry("NetUDPSendTo", "udpSendTo"), Map.entry("NetUDPRecvFrom", "udpRecvFrom"))
                        .entrySet()) {
            var fn = KernelExports.signature(pair.getKey());
            registerExport(s,
                    KernelExports.target(pair.getKey(),
                            lookup.findStatic(GuestNet.class, pair.getValue(), fn.descriptor())),
                    true);
        }
        registerExport(s,
                KernelExports.target("Cd",
                        lookup.findStatic(
                                GuestHostIO.class, "promptCd", KernelExports.signature("Cd").descriptor())),
                true);
        registerExport(s,
                KernelExports.target("DirCur",
                        lookup.findStatic(GuestHostIO.class, "saveDirectory",
                                KernelExports.signature("DirCur").descriptor())));
        registerExport(s,
                KernelExports.target("Free",
                        lookup.findStatic(PromptHost.class, "freeAllocation",
                                      MethodType.methodType(void.class, Session.class, long.class))
                                .bindTo(s)),
                true);
        var result = MethodType.methodType(long.class);
        long pointer = (long) s.typeInfo.invokeExact(0L, 20L);
        registerPlatform(s, "Fs", lookup.findStatic(PromptHost.class, "currentTask", result),
                new Parameter(pointer, "CTask", 1), AirWordClass.Type.I64, List.of(), List.of(), Map.of());
        registerPlatform(s, "Gs", lookup.findStatic(PromptHost.class, "currentCpu", result),
                new Parameter(pointer, "CCPU", 1), AirWordClass.Type.I64, List.of(), List.of(), Map.of());
        registerExport(
                s, KernelExports.target("__Fs", lookup.findStatic(PromptHost.class, "currentTask", result)));
        registerExport(
                s, KernelExports.target("__Gs", lookup.findStatic(PromptHost.class, "currentCpu", result)));
    }

    private static long currentTask() {
        return TaskContext.load(0, FS);
    }

    private static long currentCpu() {
        return TaskContext.load(1, 0xf8);
    }

    /** Both the prompt-only image and the inactive desktop use the same
     * scheduler services. Register them before image linking so generated
     * kernel methods cannot shadow the host scheduler in a text-only boot. */
    private static void registerScheduler(Session s) throws Throwable {
        var local = MethodHandles.lookup();
        s.voidType = (long) s.typeInfo.invokeExact(0L, 17L);
        for (String name : List.of("Sleep", "SleepUntil", "Yield", "Exit")) {
            if (s.platformFunctions.containsKey(name))
                continue;
            var descriptor = KernelExports.signature(name).descriptor();
            registerExport(s,
                    KernelExports.target(name, local.findStatic(PromptHost.class, "mp" + name, descriptor)));
        }
        if (s.queue == null) {
            for (String name : List.of("JobQue", "JobResGet", "JobResScan")) {
                var descriptor =
                        KernelExports.signature(name).descriptor().insertParameterTypes(0, Session.class);
                registerExport(s,
                        KernelExports.target(
                                name, local.findStatic(PromptHost.class, "mp" + name, descriptor).bindTo(s)),
                        true);
            }
        }
        var prototype = KernelExports.signature("Spawn");
        var spawn = local.findStatic(PromptHost.class, "spawn",
                                 prototype.descriptor().insertParameterTypes(0, Session.class))
                            .bindTo(s);
        registerExport(s, KernelExports.target("Spawn", spawn), true); // Managed code token, not a pointer.
    }

    private static void registerDesktop(Session s, long i64, long f64) throws Throwable {
        Class<?> raster;
        try {
            Class.forName("HolyCKernelTypes", false, s.guest.getClassLoader());
            raster = Class.forName("HcrtGamePrimitives", false, s.guest.getClassLoader());
        } catch (ClassNotFoundException noDesktop) {
            return;
        }
        var lookup = MethodHandles.publicLookup();
        var graphics = Class.forName("aiwnios.runtime.HcrtGraphics", false, s.guest.getClassLoader());
        boolean graphicsActive =
                (boolean) lookup.findStatic(graphics, "isActive", MethodType.methodType(boolean.class))
                        .invokeExact();
        if (graphicsActive) {
            var loader = s.guest.getClassLoader();
            var saver = Class.forName("HcrtScreenSaver", false, loader);
            var timeout = KernelExports.signature("SetScreenSaverTimeout");
            registerExport(s, KernelExports.target(timeout.name(),
                    lookup.findStatic(saver, timeout.name(), timeout.descriptor())));
            var mouse = Class.forName("HcrtCompiledMouse", false, loader);
            var keyboard = Class.forName("aiwnios.runtime.HcrtKeyboard", false, loader);
            registerExport(s,
                    KernelExports.target("CheckForKBData",
                            lookup.findStatic(keyboard, "checkForKbData",
                                    KernelExports.signature("CheckForKBData").descriptor())));
            registerExport(s,
                    KernelExports.target("MsUpdate",
                            lookup.findStatic(
                                    mouse, "MsUpdate", KernelExports.signature("MsUpdate").descriptor())));
            registerExport(s,
                    KernelExports.target("SndFreq",
                            lookup.findStatic(graphics, "settingsTone",
                                    KernelExports.signature("SndFreq").descriptor())));
        }
        var headlessWinMgrSkip = Set.of("WinBorder", "WinHorz", "WinVert", "WinToTop", "WinMax",
                "WinTileHorz", "WinTileVert", "Yield", "Sleep");
        for (var target : KernelExports.desktop(s.guest.getClassLoader(), raster)) {
            String n = target.signature().name();
            if (!graphicsActive && headlessWinMgrSkip.contains(n))
                continue;
            if (!s.platformFunctions.containsKey(n))
                registerExport(s, target);
        }
        for (var target : KernelExports.raster(s.guest.getClassLoader()))
            if (!s.platformFunctions.containsKey(target.signature().name()))
                registerExport(s, target);
        for (var target : KernelExports.sprites(s.guest.getClassLoader()))
            if (!s.platformFunctions.containsKey(target.signature().name()))
                registerExport(s, target);
        // Reuse the generated layout switch built from SpriteNew.HC, including
        // variable-length records for which only the header is in this table.
        var layout = Class.forName("HcrtSpriteLayout", false, s.guest.getClassLoader());
        var base =
                lookup.findStatic(layout, "SpriteElementBase", MethodType.methodType(long.class, long.class));
        long count = KernelTypes.integerLiteral("SPT_TYPES_NUM");
        long table = DataHeap.calloc(count * Long.BYTES, s.durableHeap);
        var sizes = s.heap.allocation(table);
        for (long i = 0; i < count; i++)
            sizes.setAtIndex(LONG, i, (long) base.invokeExact(i));
        s.hostStorage.put("sprite_elem_base_sizes", table);
        var method = lookup.findStatic(raster, "GrCircle",
                MethodType.methodType(long.class, long.class, long.class, long.class, long.class, long.class,
                        double.class, double.class));
        long pointer = (long) s.typeInfo.invokeExact(0L, 20L), bool = (long) s.typeInfo.invokeExact(0L, 21L);
        var word = AirWordClass.Type.I64;
        var fp = AirWordClass.Type.F64;
        var integer = new Parameter(i64, null, 0);
        var real = new Parameter(f64, null, 0);
        var clock = Class.forName("HcrtGameClock", false, s.guest.getClassLoader());
        registerExport(s,
                KernelExports.target(
                        "tS", lookup.findStatic(clock, "tS", KernelExports.signature("tS").descriptor())));
        registerExport(s,
                KernelExports.target("Blink",
                        lookup.findStatic(clock, "Blink", KernelExports.signature("Blink").descriptor())));
        registerExport(s,
                KernelExports.target("Wrap",
                        lookup.findStatic(raster, "Wrap", KernelExports.signature("Wrap").descriptor())));
        registerExport(s,
                KernelExports.target("Abs",
                        lookup.findStatic(raster, "Abs", KernelExports.signature("Abs").descriptor())));
        registerExport(s, KernelExports.target("GrCircle", method));
        long voidType = (long) s.typeInfo.invokeExact(0L, 17L);
        if (!s.platformFunctions.containsKey("WinQueIPMsgs")) {
            var compiledGraphics = Class.forName("HcrtCompiledGraphics", false, s.guest.getClassLoader());
            var queIp = graphicsActive
                    ? lookup.findStatic(
                              compiledGraphics, "WinQueIPMsgs", MethodType.methodType(long.class, long.class))
                    : MethodHandles.dropArguments(MethodHandles.constant(long.class, 0L), 0, long.class);
            registerExport(s, KernelExports.target("WinQueIPMsgs", queIp));
        }
        var checkpoint = MethodHandles.insertArguments(
                lookup.findStatic(graphics, "applicationCheckpoint",
                        MethodType.methodType(
                                void.class, long.class, long.class, long.class, long.class, long.class)),
                0, KernelTypes.integerLiteral("CTRL_ALT_C"), KernelTypes.taskFlagsOffset("task_flags"),
                (1L << KernelTypes.integerLiteral("TASKf_BREAK_LOCKED"))
                        | (1L << KernelTypes.integerLiteral("TASKf_BREAK_TO_SHIFT_ESC")),
                KernelTypes.taskFlagsOffset("win_inhibit"),
                1L << KernelTypes.integerLiteral("WIf_SELF_FOCUS"));
        if (graphicsActive) {
            var sleep = MethodHandles.filterReturnValue(
                    lookup.findStatic(raster, "Sleep", MethodType.methodType(void.class, long.class)),
                    checkpoint);
            registerExport(s, KernelExports.target("Sleep", sleep));
            var yield =
                    MethodHandles.filterReturnValue(lookup.findStatic(GuestScheduler.class, "yieldTask",
                                                            KernelExports.signature("Yield").descriptor()),
                            checkpoint);
            registerExport(s, KernelExports.target("Yield", yield));
        }
        var random = MethodType.methodType(long.class);
        long u16 = (long) s.typeInfo.invokeExact(0L, 22L), i32 = (long) s.typeInfo.invokeExact(0L, 23L);
        registerPlatform(s, "RandU16", lookup.findStatic(raster, "RandU16", random),
                new Parameter(u16, null, 0), word, List.of(), List.of(), Map.of());
        registerPlatform(s, "RandI32", lookup.findStatic(raster, "RandI32", random),
                new Parameter(i32, null, 0), word, List.of(), List.of(), Map.of());
        var settings = Class.forName("HcrtGameSettings", false, s.guest.getClassLoader());
        var settingsArgs = List.of(new Parameter(pointer, "CTask", 1), integer);
        var settingsCarriers = List.of(word, word);
        var settingsDefaults = Map.of(0, 0L, 1, 0L);
        var push = lookup.findStatic(
                settings, "SettingsPush", MethodType.methodType(long.class, long.class, long.class));
        registerPlatform(s, "SettingsPush", push, new Parameter(pointer, "CTaskSettings", 1), word,
                settingsArgs, settingsCarriers, settingsDefaults);
        var pop = lookup.findStatic(
                settings, "SettingsPop", MethodType.methodType(void.class, long.class, long.class));
        registerPlatform(s, "SettingsPop",
                MethodHandles.filterReturnValue(pop, MethodHandles.constant(long.class, 0L)),
                new Parameter(voidType, null, 0), word, settingsArgs, settingsCarriers, settingsDefaults);
        for (var pair :
                Map.of("DCNew", "createDevice", "DCAlias", "aliasDevice", "DCDel", "deleteDevice",
                           "DCDepthBufAlloc", "allocateDeviceDepth", "DCDepthBufRst", "resetDeviceDepth",
                           "DCFill", "fillDevice")
                        .entrySet()) {
            var name = pair.getKey();
            registerExport(s,
                    KernelExports.target(name,
                            lookup.findStatic(
                                    graphics, pair.getValue(), KernelExports.signature(name).descriptor())));
        }
        for (var name : List.of("Snd", "SndRst", "Beep", "SndTaskEndCB", "MusicSettingsRst", "Play",
                     "Refresh", "AutoComplete", "WinBorder", "WinMax", "MenuPush", "MenuPop")) {
            var fn = KernelExports.signature(name);
            MethodHandle handle;
            handle = lookup.findStatic(settings, name, fn.descriptor());
            if (name.equals("Refresh"))
                handle = MethodHandles.filterReturnValue(handle, checkpoint);
            registerExport(s, KernelExports.target(name, handle));
        }
        for (var pair :
                Map.of("Exit", "settingsExit", "Kill", "settingsKill", "PutExcept", "settingsPutExcept")
                        .entrySet()) {
            var fn = KernelExports.signature(pair.getKey());
            registerExport(s,
                    KernelExports.target(
                            fn.name(), lookup.findStatic(graphics, pair.getValue(), fn.descriptor())));
        }
        var input = Class.forName("HcrtGameInput", false, s.guest.getClassLoader());
        var scan = KernelExports.signature("ScanKey");
        registerExport(s,
                KernelExports.target(scan.name(), lookup.findStatic(input, scan.name(), scan.descriptor())));
        var localLookup = MethodHandles.lookup();
        // A graphical session writes to its DolDoc directly, without a KeyDev list.
        // Leave the command-line PutS -> PutS2 path in the projected kernel.
        if (s.terminal != null) {
            var put = KernelExports.signature("PutS");
            registerExport(s,
                    KernelExports.target(put.name(),
                            localLookup
                                    .findStatic(PromptHost.class, "terminalPutS",
                                            put.descriptor().insertParameterTypes(0, Session.class))
                                    .bindTo(s)),
                    true);
        }
        var regWrite = KernelExports.signature("RegWrite", true);
        var rewrite = localLookup
                              .findStatic(PromptHost.class, "registryWrite",
                                      regWrite.descriptor()
                                              .appendParameterTypes(long[].class)
                                              .insertParameterTypes(0, Session.class))
                              .bindTo(s);
        registerVariadic(s, regWrite, rewrite);
        for (var target :
                DesktopLinks.bind(s.guest.getClassLoader(), s.platformFunctions.keySet(),
                        lookup.findStatic(graphics, "graphics", MethodType.methodType(long.class)))) {
            registerExport(s, target);
            if (Boolean.getBoolean("hcrt.verifyExports"))
                System.err.println("hcrt-desktop " + target.signature().name());
        }
        var globals=(Map<?,?>)lookup.findStatic(graphics,"promptGlobals",MethodType.methodType(Map.class)).invokeExact();
        if (!globals.isEmpty())
            s.queue = new JobQueue(s, graphics);
        for (var item : globals.entrySet())
            if (s.hostStorage.putIfAbsent((String) item.getKey(), (Long) item.getValue()) != null)
                throw new IllegalStateException("Duplicate host global: " + item.getKey());
        var longs = MethodType.methodType(long.class, long.class, long.class, long.class, long.class,
                long.class, long.class, long.class);
        s.appDraw = lookup.findStatic(graphics, "applicationWindow",
                MethodType.methodType(AutoCloseable.class, long.class, long.class));
        s.appSpawn = lookup.findStatic(
                graphics, "applicationSpawn", longs.insertParameterTypes(1, GuestJobs.Job.class));
        s.appRetire = lookup.findStatic(graphics, "retireApplications",
                MethodType.methodType(void.class, long.class, boolean.class));
        Class<?> doc;
        try {
            doc = Class.forName("HcrtCompiledDolDoc", false, s.guest.getClassLoader());
        } catch (ClassNotFoundException noDolDoc) {
            return;
        }
        var document = new Parameter(pointer, "CDoc", 1);
        var boolType = new Parameter(bool, null, 0);
        var cursor = lookup.findStatic(
                doc, "DocCursor", MethodType.methodType(long.class, long.class, long.class));
        registerPlatform(s, "DocCursor", cursor, boolType, word, List.of(boolType, document),
                settingsCarriers, settingsDefaults);
        var clear = lookup.findStatic(doc, "DocClear", MethodType.methodType(void.class, long.class, long.class));
        registerPlatform(s, "DocClear",
                MethodHandles.filterReturnValue(clear, MethodHandles.constant(long.class, 0L)),
                new Parameter(voidType, null, 0), word, List.of(document, boolType), settingsCarriers,
                settingsDefaults);
        var getChar = lookup.findStatic(
                input, "GetChar", MethodType.methodType(long.class, long.class, long.class, long.class));
        registerPlatform(s, "GetChar", getChar, integer, word,
                List.of(new Parameter(i64, null, 1), boolType, boolType), List.of(word, word, word),
                Map.of(0, 0L, 1, 1L, 2, 0L));
    }

    /** QueueKernel's CAlloc import. Only an auto-free JobQue can bind a
     * retired slot; ordinary allocations and result-bearing requests never
     * take an address that was exposed to a previous HolyC caller. */
    public static long allocateJob(long bytes, long heap) {
        var pending = JobQueue.reusing.get();
        if (pending == null)
            return DataHeap.calloc(bytes, heap);
        JobQueue.reusing.remove();
        return pending.reissue(bytes, heap);
    }

    /** Adam and the AP Seth workers drain their queues via JobsHndlr.
     * The kernel owns ordering and completion; only the lifetime of the
     * JVM capability and application grant are managed here. */
    private static final class JobQueue {
        private final Session session;
        private final MethodHandle worker, enqueue, scan, get, unlink, delete;
        private final Map<Long, Pending> records = new java.util.concurrent.ConcurrentHashMap<>();
        private static final ThreadLocal<Pending> reusing = new ThreadLocal<>();
        private final java.util.ArrayDeque<GuestJobs.Cell> retiring = new java.util.ArrayDeque<>();
        private final long kind = KernelTypes.integerLiteral("JOBT_CALL");
        private final long auto = 1L << KernelTypes.integerLiteral("JOBf_FREE_ON_COMPLETE");
        private final long dispatched = 1L << KernelTypes.integerLiteral("JOBf_DISPATCHED");
        private final long done = 1L << KernelTypes.integerLiteral("JOBf_DONE");
        private final long flagsOffset = KernelTypes.memberOffset("CJob", "flags");

        JobQueue(Session s, Class<?> graphics) throws ReflectiveOperationException {
            session = s;
            var loader = s.guest.getClassLoader();
            var module = Class.forName("HcrtCompiledJobs", false, loader);
            var results = Class.forName("HcrtCompiledJobWait", false, loader);
            var kernel = Class.forName("HcrtCompiledGraphics", false, loader);
            worker = method(graphics, "queueWorker", long.class, 1);
            enqueue = method(module, "JobQue", long.class, 8);
            scan = method(module, "JobResScan", long.class, 2);
            get = method(results, "JobResGet", long.class, 1);
            unlink = method(kernel, "QueRem", void.class, 1);
            delete = method(kernel, "JobDel", void.class, 1);
            for (String name : List.of("JobQue", "JobResScan", "JobResGet")) {
                var fn = KernelExports.signature(name);
                registerExport(s,
                        KernelExports.target(name,
                                MethodHandles.lookup()
                                        .findVirtual(JobQueue.class, name, fn.descriptor())
                                        .bindTo(this)),
                        true); // The queue checks dispatch tokens and private CJob handles.
            }
        }

        private void owner() {
            // The queue is shared by every task in this application heap, not
            // only the interactive prompt task: the window manager and game
            // workers dispatch through it too, and they run on their own
            // scheduler threads with no prompt context.
            if (DataHeap.currentOwner() != session.heap)
                throw new SourceFailure("Foreign guest queue");
        }

        private GuestJobs.Cell checkedCell(DataHeap.View view) {
            return new GuestJobs.Cell(view, KernelTypes.memberOffset("CJob", "job_code"), kind,
                    KernelTypes.memberOffset("CJob", "addr"), KernelTypes.memberOffset("CJob", "fun_arg"));
        }

        // A callback finishes just before stock JobRunOne calls JobDel.
        // Never block a producer while waiting for that final Free.
        private synchronized GuestJobs.Cell pollRetired() {
            if (retiring.isEmpty() || !session.heap.deletedJob(retiring.getFirst().record()))
                return null;
            return retiring.removeFirst();
        }

        private final class Pending {
            final long task, token, argument, flags;
            final GuestJobs.Job job;
            NativeCalls.Registration entry;
            GuestJobs.Cell cell;
            final java.util.concurrent.CompletableFuture<Void> published =
                    new java.util.concurrent.CompletableFuture<>();
            volatile boolean running;
            volatile RuntimeException failure;

            Pending(long task, long token, long argument, long flags, DataHeap.View payload) {
                this.task = task;
                this.token = token;
                this.argument = argument;
                this.flags = flags;
                job = session.jobs.reserve(token, argument, payload, null);
            }

            long reissue(long bytes, long selector) {
                if (flags != auto || session.heap != DataHeap.currentOwner())
                    throw new IllegalStateException("Foreign auto-free queue allocation");
                cell = checkedCell(session.heap.reuseAutoJob(cell.record(), bytes, selector));
                long address = cell.record().address();
                records.put(address, this);
                return address;
            }

            private long run(long arg) {
                // A different CPU can dequeue the CJob before JobQue returns
                // to the producer. Wait for its checked view and payload pin.
                published.join();
                if (currentTask() != task || DataHeap.currentOwner() != session.heap || running
                        || entry == null || arg != argument || !cell.matches(entry.handle(), argument)
                        || cell.record().get(LONG, flagsOffset) != (flags | dispatched))
                    throw new IllegalStateException("Altered or stale guest queue entry");
                running = true;
                try {
                    return job.invoke(task, token, arg);
                }
                // JobRunOne owns the intrusive completion list. Complete the
                // request before reporting a guest fault to its producer.
                catch (IllegalArgumentException | IllegalStateException | ArithmeticException
                        | IndexOutOfBoundsException | GuestExceptions.Thrown problem) {
                    failure = problem;
                    return 0;
                } finally {
                    running = false;
                    revoke();
                    if (flags == auto)
                        synchronized (JobQueue.this) {
                            retiring.addLast(cell);
                        }
                }
            }

            void revoke() {
                if (entry != null) {
                    entry.close();
                    entry = null;
                }
                job.close();
            }
        }

        private long JobQue(long token, long arg, long cpu, long flags, long code, long text, long extra1,
                long extra2) throws Throwable {
            owner();
            if (cpu < 0 || cpu >= GuestScheduler.cpuCount())
                throw new SourceFailure("JobQue requires an active guest CPU");
            if (code != kind || (flags != 0 && flags != auto) || text != 0 || extra1 != 0 || extra2 != 0)
                throw new SourceFailure("JobQue supports JOBT_CALL and plain or auto-free completion");
            var fn = session.definitions.values()
                             .stream()
                             .filter(f -> f.token() == token)
                             .findFirst()
                             .orElse(null);
            if (fn == null)
                throw new SourceFailure("JobQue requires a live guest definition");
            imageCallback(session, token, KernelTypes.jobAbi(), false);
            var payload = taskPayload(session, fn.parameters().getFirst(), arg);
            long task = (long) worker.invokeExact(cpu);
            if (session.heap.load(
                        GuestScheduler.cpuAddress((int) cpu) + KernelTypes.memberOffset("CCPU", "seth_task"),
                        8)
                    != task)
                throw new SourceFailure("Target CPU does not own its guest queue worker");
            var p = new Pending(task, token, arg, flags, payload);
            long address = 0;
            try {
                p.job.assignExisting(task);
                var run = MethodHandles.lookup()
                                  .findVirtual(
                                          Pending.class, "run", MethodType.methodType(long.class, long.class))
                                  .bindTo(p);
                p.entry = NativeCalls.registerManaged(run, "J:J");
                if (flags == auto)
                    p.cell = pollRetired();
                if (p.cell == null && records.size() >= 4096)
                    throw new SourceFailure("Guest queue descriptor limit reached");
                try {
                    if (p.cell != null)
                        reusing.set(p);
                    address = (long) enqueue.invokeExact(
                            p.entry.handle(), arg, cpu, flags, code, text, extra1, extra2);
                } finally {
                    reusing.remove();
                }
                if (p.cell == null)
                    p.cell = checkedCell(session.heap.hideJob(address, flags == auto));
                var view = p.cell.record();
                if (view.address() != address || !p.cell.matches(p.entry.handle(), arg)
                        || view.get(LONG, KernelTypes.memberOffset("CJob", "ctrl"))
                                != task + KernelTypes.memberOffset("CTask", "srv_ctrl"))
                    throw new SourceFailure("Wrong HolyC queue descriptor");
                records.put(address, p);
            } catch (Throwable failure) {
                p.published.completeExceptionally(failure);
                p.revoke();
                if (address != 0) {
                    unlink.invokeExact(address);
                    delete.invokeExact(address);
                    if (p.cell != null && records.get(address) != p)
                        session.heap.reclaimJob(p.cell.record());
                }
                throw failure;
            }
            p.published.complete(null);
            // Stock MPAwake runs before insertion; notify again after the
            // queue link is visible to avoid losing the final wake-up.
            GuestScheduler.wakeTask(task);
            return address;
        }

        private Pending request(long address) {
            owner();
            var p = records.get(address);
            if (p == null || p.flags == auto || session.heap.deletedJob(p.cell.record()))
                throw new SourceFailure("Unknown or expired JobQue request");
            return p;
        }

        private long JobResGet(long address) throws Throwable {
            var p = request(address);
            long result = (long) get.invokeExact(address);
            if (!session.heap.deletedJob(p.cell.record()))
                throw new SourceFailure("JobResGet lost its request");
            if (p.failure != null)
                throw new SourceFailure("Guest job callback failed");
            return result;
        }

        private long JobResScan(long address, long output) throws Throwable {
            var p = request(address);
            if (output != 0) {
                try {
                    if (session.ownedBlocks.jobPayload(output).byteSize() < Long.BYTES)
                        throw new IllegalArgumentException();
                } catch (IllegalArgumentException bad) {
                    throw new SourceFailure("JobResScan needs a live I64 output");
                }
            }
            long found = (long) scan.invokeExact(address, output);
            if (found != 0 && p.failure != null)
                throw new SourceFailure("Guest job callback failed");
            return found;
        }

        void close() throws Throwable {
            // Producers have exited. Join the other CPUs before reclaiming
            // intrusive CJob links: JOBf_DONE alone does not mean JobRunOne
            // has released its queue lock. Adam shares this task's CPU and
            // may already have exited without draining its final queue.
            for (long cpu = 1; cpu < GuestScheduler.cpuCount(); cpu++)
                GuestScheduler.stopTask((long) worker.invokeExact(cpu), true);
            for (var item : records.entrySet()) {
                var p = item.getValue();
                long address = item.getKey();
                while (p.running)
                    GuestScheduler.yieldTask();
                if (!session.heap.deletedJob(p.cell.record())) {
                    var flags = p.cell.record().get(LONG, flagsOffset);
                    if ((flags & dispatched) == 0 || (flags & done) != 0)
                        unlink.invokeExact(address);
                    delete.invokeExact(address);
                }
                p.revoke();
                session.heap.reclaimJob(p.cell.record());
            }
            records.clear();
            retiring.clear();
        }
    }

    /** Transfer one checked JOBT_CALL to a scheduler-owned, single-use
     * capability. This is the runtime boundary, not a replacement for the
     * guest's JobQue/JobRunOne queueing or wake-up policy. */
    static GuestJobs.Job queueJob(DataHeap.View record) {
        var s = current();
        if (s.task != currentTask() || s.heap != DataHeap.currentOwner()
                || record.byteSize() < KernelTypes.recordBytes("CJob"))
            throw new SourceFailure("Invalid guest job owner or record");
        var cell = new GuestJobs.Cell(record, KernelTypes.memberOffset("CJob", "job_code"),
                KernelTypes.integerLiteral("JOBT_CALL"), KernelTypes.memberOffset("CJob", "addr"),
                KernelTypes.memberOffset("CJob", "fun_arg"));
        long token = cell.token(), arg = cell.argument();
        var key = KernelTypes.jobAbi();
        var payload = LiveDataMemory.Checked.queuedPayload(token, key, arg);
        if (s.heap.chargedTo(record, s.compilerHeap) || s.heap.chargedTo(payload, s.compilerHeap))
            throw new SourceFailure("Compiler storage cannot escape into a queued task");
        // Recheck the live definition; a scoped adapter is task-local and
        // cannot itself be captured for dispatch by another task.
        imageCallback(token, key);
        return s.jobs.reserve(token, arg, payload, cell);
    }

    private static int scalarPayloadWidth(Parameter parameter) {
        return switch ((int) parameter.raw()) {
            case 1, 2 -> 1;
            case 3, 4 -> 2;
            case 5, 6 -> 4;
            case 7, 8, 10 -> 8;
            default -> throw new SourceFailure("Unsupported guest task payload");
        };
    }

    private static DataHeap.View taskPayload(Session s, Parameter parameter, long argument) {
        if (parameter.depth() == 0 || argument == 0)
            return null;
        if (parameter.depth() != 1)
            throw new SourceFailure("Nested task payload needs explicit ownership");
        // Fs is an explicitly bound task. Ordinary guest allocations can
        // be pinned regardless of the heap to which they were charged.
        if (argument == s.task && "CTask".equals(parameter.name())) {
            s.heap.jobTask(argument);
            return s.heap.viewBase(argument);
        }
        // Kernel records (window CDCs, tasks, ...) live for the whole desktop
        // session and are not application payloads to pin or release. The
        // callback's checked borrow still validates the pointer at entry.
        if (parameter.name() != null && !s.records.containsKey(parameter.name())) {
            var kernelView = s.heap.viewBase(argument);
            if (kernelView == null || kernelView.byteSize() < KernelTypes.recordBytes(parameter.name()))
                throw new SourceFailure("Kernel task payload is not live");
            return null;
        }
        try {
            var view = s.ownedBlocks.jobPayload(argument);
            long width = parameter.name() == null ? scalarPayloadWidth(parameter)
                    : s.records.get(parameter.name()).size();
            if (view.byteSize() < width)
                throw new SourceFailure("Truncated task payload");
            return view;
        } catch (IllegalArgumentException bad) {
            throw new SourceFailure(bad.getMessage());
        }
    }

    private static DataHeap.View projectedTaskPayload(Session s, Parameter parameter, long argument) {
        if (argument == s.task && "CTask".equals(parameter.name())) {
            s.heap.jobTask(argument);
            return s.heap.viewBase(argument);
        }
        try {
            var view = s.ownedBlocks.jobPayload(argument);
            long width = parameter.name() == null ? scalarPayloadWidth(parameter)
                    : KernelTypes.recordBytes(parameter.name());
            if (view == null || view.byteSize() < width)
                throw new SourceFailure("Truncated projected task payload");
            return view;
        } catch (IllegalArgumentException ex) {
            throw new SourceFailure("Projected task payload must be a live guest allocation");
        }
    }

    static void completeApplicationTask() throws Throwable {
        var s = current();
        long slot = currentTask() + KernelTypes.memberOffset("CTask", "task_end_cb");
        long token = s.heap.load(slot, Long.BYTES);
        if (token == 0)
            return;
        s.heap.store(slot, 0, Long.BYTES);
        try {
            s.program.invoke(token, new ProgramLinker.CallType(":J"));
        } catch (GuestScheduler.TaskCancelled expected) {
            // The HolyC end callback may itself issue Exit.
        }
    }

    private static long spawn(Session s, long target, long argument, long name, long cpu, long parent,
            long stack, long flags) throws Throwable {
        var callback = s.projectedTasks.get(target);
        boolean projected = callback != null;
        if (current() != s || (currentTask() != s.task && !(projected && s.jobs.ownsWorker())))
            throw new SourceFailure("Foreign application task");
        if (callback == null)
            callback = s.definitions.values().stream().filter(fn -> fn.token() == target).findFirst().orElse(null);
        if (callback == null || callback.returnType().raw() != s.voidType
                || callback.returnType().depth() != 0 || s.forwards.containsKey(callback.prototype().name())
                || s.variadicTargets.containsKey(callback.prototype().name())
                || !callback.handle().type().equals(MethodType.methodType(long.class, long.class)))
            throw new SourceFailure("Spawn requires a live HolyC U0 single-word task entry");
        if (!GuestScheduler.scheduled()) {
            long taskSigOff = KernelTypes.memberOffset("CTask", "task_signature");
            return ensureMultiCore(s).spawnTask((int) cpu,
                    ()
                            -> invokeOnMultiCore(s, target, argument),
                    KernelTypes.memberOffset("CTask", "addr"), taskSigOff,
                    s.heap.load(s.task + taskSigOff, 4));
        }
        var parameter = callback.parameters().getFirst();
        var payload = projected && parameter.depth() == 1 && argument != 0
                ? projectedTaskPayload(s, parameter, argument)
                : taskPayload(s, parameter, argument);
        s.appRetire.invokeExact(currentTask(), true);
        var job = s.jobs.reserve(target, argument, payload, null);
        long task = 0;
        try (var names = Arena.ofConfined()) {
            // DynamicName is a raw generated routine. Give it a bounded,
            // host-owned NUL-terminated snapshot, never the incoming word.
            long safeName = 0;
            if (name != 0) {
                var text = cString(s, name);
                var bytes = names.allocate(text.length);
                bytes.copyFrom(MemorySegment.ofArray(text));
                safeName = bytes.address();
            }
            task = (long) s.appSpawn.invokeExact(target, job, argument, safeName, cpu, parent, stack, flags);
            return task;
        } finally {
            if (task == 0)
                job.close();
        }
    }

    private static void retireApplications(Session s) throws Throwable {
        // Child stacks can hold function capabilities and literal addresses.
        // Revoke neither until the children have unwound or already exited.
        if (s.appRetire != null && GuestScheduler.scheduled())
            s.appRetire.invokeExact(s.task, false);
    }

    private static void registerVariadic(Session s, KernelExports.Prototype fn, MethodHandle adapter)
            throws ReflectiveOperationException {
        registerExport(s, new KernelExports.Target(fn, adapter.asCollector(long[].class, 0)));
        s.variadicTargets.put(fn.name(), adapter);
    }

    private static void terminalPutS(Session s, long string) throws Throwable {
        if (string != 0) {
            byte[] data = cString(s, string);
            output(s, new String(data, 0, data.length - 1, StandardCharsets.ISO_8859_1));
        }
    }

    private static void putChars(Session s, long chars) throws Throwable {
        var text = new StringBuilder(8);
        for (; chars != 0; chars >>>= 8)
            if ((chars & 255) != 0)
                text.append((char) (chars & 255));
        output(s, text.toString());
    }

    private static long registryWrite(Session s, long path, long format, long[] args) throws Throwable {
        try {
            String key = text(s, path);
            long result = (long) s.variadicTargets.get("StrPrint").invokeExact(0L, format, args);
            try {
                byte[] source = cString(s, result);
                return s.registry.write(key, java.util.Arrays.copyOf(source, source.length - 1)) ? 1 : 0;
            } finally {
                freeAllocation(s, result);
            }
        } catch (IllegalArgumentException rejected) {
            if (rejected instanceof SourceFailure failure)
                throw failure;
            throw new SourceFailure("RegWrite: " + rejected.getMessage());
        }
    }

    public static byte[] formatScalarFields(
            java.util.function.LongFunction<byte[]> cString, String name, long format, long[] args) {
        var bytes = cString.apply(format);
        if (bytes.length > 4096)
            throw new SourceFailure(name + " format is too long");
        var spec = new String(bytes, 0, bytes.length - 1, StandardCharsets.ISO_8859_1);
        var text = new StringBuilder();
        int arg = 0;
        for (int i = 0; i < spec.length(); i++) {
            char c = spec.charAt(i);
            if (c != '%') {
                text.append(c);
                continue;
            }
            i++;
            if (i == spec.length())
                throw new SourceFailure("Incomplete " + name + " format");
            if (spec.charAt(i) == '%') {
                text.append('%');
                continue;
            }
            // HolyC StrPrint: h is a repeat count for the packed character
            // conversion, not the C short length modifier. Width and repeat
            // have separate argument positions.
            boolean left = spec.charAt(i) == '-';
            if (left)
                i++;
            boolean zero = i < spec.length() && spec.charAt(i) == '0';
            long width = 0, precision = 0;
            if (i < spec.length() && spec.charAt(i) == '*') {
                if (arg >= args.length)
                    throw new SourceFailure("Missing " + name + " width");
                width = args[arg++];
                if (width < 0 || width > 256)
                    throw new SourceFailure(name + " width out of range");
                i++;
            } else
                while (i < spec.length() && spec.charAt(i) >= '0' && spec.charAt(i) <= '9') {
                    width = width * 10 + spec.charAt(i++) - '0';
                    if (width > 256)
                        throw new SourceFailure(name + " field is too wide");
                }
            boolean truncate = i < spec.length() && spec.charAt(i) == 't';
            if (truncate)
                i++;
            boolean repeated = i < spec.length() && spec.charAt(i) == 'h';
            long repeat = repeated ? 0 : 1;
            if (repeated) {
                i++;
                if (i < spec.length() && spec.charAt(i) == '*') {
                    if (arg >= args.length)
                        throw new SourceFailure("Missing " + name + " repeat count");
                    repeat = args[arg++];
                    i++;
                } else {
                    boolean negative = i < spec.length() && spec.charAt(i) == '-';
                    if (negative)
                        i++;
                    while (i < spec.length() && spec.charAt(i) >= '0' && spec.charAt(i) <= '9') {
                        repeat = repeat * 10 + spec.charAt(i++) - '0';
                        if (repeat > 8192)
                            throw new SourceFailure(name + " repeat count out of range");
                    }
                    if (negative)
                        repeat = 0;
                }
                if (repeat > 8192)
                    throw new SourceFailure(name + " repeat count out of range");
                if (i >= spec.length() || spec.charAt(i) != 'c' && spec.charAt(i) != 'C')
                    throw new SourceFailure("Unsupported " + name + " auxiliary conversion");
            }
            int suffix = i;
            if (i < spec.length() && spec.charAt(i) == '.') {
                i++;
                while (i < spec.length() && spec.charAt(i) >= '0' && spec.charAt(i) <= '9') {
                    precision = precision * 10 + spec.charAt(i++) - '0';
                    if (precision > 18)
                        throw new SourceFailure(name + " precision is too large");
                }
            }
            if (i >= spec.length() || arg >= args.length)
                throw new SourceFailure("Missing " + name + " argument or conversion");
            long bits = args[arg++];
            char conversion = spec.charAt(i);
            if (conversion == 'c' || conversion == 'C') {
                var field = new StringBuilder();
                for (long n = bits; (n & 255) != 0; n >>>= 8) {
                    char ch = (char) (n & 255);
                    field.append(conversion == 'C' && ch >= 'a' && ch <= 'z' ? (char) (ch - 32) : ch);
                }
                if (truncate && field.length() > width)
                    field.setLength((int) width);
                String pad = " ".repeat((int) Math.max(0, width - field.length()));
                var block = left ? field + pad : pad + field;
                long count = Math.max(0, repeat);
                if (text.length() + count * block.length() > 8192)
                    throw new SourceFailure(name + " output is too long");
                text.append(block.repeat((int) count));
                continue;
            }
            if (truncate && conversion != 's')
                throw new SourceFailure("Unsupported " + name + " truncation");
            Object value = switch (conversion) {
                case 'd', 'x', 'X', 'o' -> (Long) bits;
                case 'f', 'e', 'E', 'g', 'G' -> (Double) Double.longBitsToDouble(bits);
                case 's' -> {
                    if (bits == 0)
                        yield "";
                    var str = cString.apply(bits);
                    if (str.length > 4096)
                        throw new SourceFailure(name + " string is too long");
                    int length = truncate ? (int) Math.min(width, str.length - 1) : str.length - 1;
                    yield new String(str, 0, length, StandardCharsets.ISO_8859_1);
                }
                default -> throw new SourceFailure("Unsupported " + name + " format: %" + spec.charAt(i));
            };
            try {
                String flags = width == 0 ? "" : (left ? "-" : zero ? "0" : "") + width;
                text.append(String.format(Locale.ROOT, "%" + flags + spec.substring(suffix, i + 1), value));
            } catch (java.util.IllegalFormatException invalid) {
                throw new SourceFailure(name + ": " + invalid.getMessage());
            }
            if (text.length() > 8192)
                throw new SourceFailure(name + " output is too long");
        }
        return text.toString().getBytes(StandardCharsets.ISO_8859_1);
    }

    private static void rejectScore(IllegalArgumentException invalid) {
        throw new SourceFailure(invalid.getMessage());
    }

    private static long registryDefault(long path, long value, long adam) {
        Session s = current();
        if (adam != 0)
            throw new SourceFailure("JVM user registry cannot execute defaults in Adam");
        try {
            byte[] source = cString(s, value);
            return s.registry.defineDefault(text(s, path), java.util.Arrays.copyOf(source, source.length - 1))
                    ? 1
                    : 0;
        } catch (IllegalArgumentException invalid) {
            throw new SourceFailure(invalid.getMessage());
        }
    }

    private static long registryExecute(long path) throws Throwable {
        Session s = current();
        byte[] source;
        try {
            source = s.registry.source(text(s, path));
        } catch (IllegalArgumentException invalid) {
            throw new SourceFailure(invalid.getMessage());
        }
        if (source.length == 0)
            return 0;
        if (s.cc == 0 || s.registryDepth >= 4 || s.pendingGlobal != null)
            throw new SourceFailure("Nested HolyC registry execution exceeds its supported context");
        long outer = s.cc, outerToken = s.token, queue = (long) s.answer.invokeExact(7L);
        var outerCode = s.pending;
        var outerLast = s.last;
        int outerCompiled = s.compiled;
        long nested = HolyCLexHost.nested(s.lexer, source);
        method(s.lexer, "PromptBorrowHash", void.class, 2).invokeExact(nested, outer);
        // Share the live compiler heap. Added hash records must survive until
        // the outer include completes; the parent compiler owns them.
        var insert = method(s.guest, "QueIns", void.class, 2);
        var remove = method(s.guest, "QueRem", void.class, 1);
        insert.invokeExact(nested, queue);
        s.cc = nested;
        s.pending = null;
        s.token = 0;
        s.registryDepth++;
        try {
            LoopHost.Lex(nested);
            return (long) method(s.guest, "ExeCmdLine", long.class, 1).invokeExact(nested);
        } finally {
            s.registryDepth--;
            try {
                s.release();
            } finally {
                try {
                    remove.invokeExact(nested);
                } finally {
                    s.cc = outer;
                    s.pending = outerCode;
                    s.token = outerToken;
                    s.last = outerLast;
                    s.compiled = outerCompiled;
                }
            }
        }
    }

    private static final java.util.concurrent.ConcurrentHashMap<DataHeap, Session> LIVE =
            new java.util.concurrent.ConcurrentHashMap<>();

    private static Session current() {
        Session s = ACTIVE.get();
        if (s != null)
            return s;
        // Scheduler worker tasks (the window manager, game workers) have no
        // prompt thread of their own. Their data-heap domain still identifies
        // the one live terminal session that owns them.
        try {
            s = LIVE.get(DataHeap.currentOwner());
        } catch (IllegalStateException noHeap) {
            s = null;
        }
        if (s == null)
            throw new IllegalStateException("No active HolyC command context");
        return s;
    }

    public static long bitmap() {
        return current().bitmap;
    }

    /** The input buffer and semicolon/lookahead convention are the original CmdLinePmt. */
    public static long nextPrompt() throws Throwable {
        Session s = current();
        if (s.reads++ == 0 || s.continuous) {
            LoopHost.resetTokenBudget();
            long input = (long) s.prompt.invokeExact();
            if (!s.eof)
                return input;
            DataHeap.free(input);
        }
        // The guest lexer needs an owned NUL buffer even when the host is at EOF.
        s.active.invokeExact(s.cc, 0L);
        return DataHeap.calloc(1, 0);
    }

    public static long getStr(long message, long dft, long flags) throws Throwable {
        var s = current();
        if (!s.continuous)
            return s.platform.invokeImport("input", message);
        long line = s.terminal == null ? GuestHostIO.readTerminalLine(message)
                                       : s.terminal.read(message, dft, flags);
        if (line != 0)
            return line;
        s.eof = true;
        return DataHeap.calloc(1, 0); // Keep the original CmdLinePmt's NUL string contract.
    }

    /** The full desktop has a guest working directory; stdin keeps its terse prompt. */
    public static long noDirectory(long task, long memTask) {
        var terminal = current().terminal;
        return terminal != null && terminal.showDirectory() ? GuestHostIO.saveDirectory(task, memTask) : 0;
    }

    /** Format only the actual CmdLinePmt result/status messages. */
    public static void print(long format, long[] args) throws Throwable {
        Session s = current();
        String spec = text(s, format);
        String rendered = switch (spec) {
            case ">" -> {
                requireArgs(args, 0);
                yield spec;
            }
            case "%s" -> {
                requireArgs(args, 1);
                yield text(s, args[0]);
            }
            case "%8.6fs\n" -> {
                requireArgs(args, 1);
                yield String.format(Locale.ROOT, spec, Double.longBitsToDouble(args[0]));
            }
            case "%8.6fs ansf=%15.7g\n" -> {
                requireArgs(args, 2);
                yield String.format(Locale.ROOT, spec, Double.longBitsToDouble(args[0]),
                        Double.longBitsToDouble(args[1]));
            }
            case "%8.6fs ans=0x%08X=%d\n" -> {
                requireArgs(args, 3);
                yield String.format(Locale.ROOT, spec, Double.longBitsToDouble(args[0]), args[1], args[2]);
            }
            default -> throw new UnsupportedOperationException("Unbound HolyC prompt format: " + spec);
        };
        output(s, rendered);
    }

    private record Attachment(int end, byte[] bytes) {}

    private static final java.util.regex.Pattern INSERT_BIN = java.util.regex.Pattern.compile(
            "\\$IB(?:[ \t]*,[ \t]*\"[^\"\\r\\n]*\")?[ \t]*,[ \t]*BI[ \t]*=[ \t]*([0-9]{1,10})[ \t]*\\$",
            java.util.regex.Pattern.CASE_INSENSITIVE);

    /** A source DolDoc stores raw binary bins after its first NUL. Their
     * serialized interval is CDocBin.start..end: four little-endian U32
     * words, followed by size bytes. Source text is never rewritten. */
    private static Map<Integer, Attachment> sourceAttachments(byte[] source, int text) {
        var tags = INSERT_BIN.matcher(new String(source, 0, text, StandardCharsets.ISO_8859_1));
        if (!tags.find())
            return Map.of();
        if (text == source.length)
            throw new SourceFailure("Missing DolDoc binary attachment table");
        var data = java.nio.ByteBuffer.wrap(source, text + 1, source.length - text - 1)
                           .slice()
                           .order(java.nio.ByteOrder.LITTLE_ENDIAN);
        var bins = new LinkedHashMap<Integer, byte[]>();
        while (data.hasRemaining()) {
            if (data.remaining() < 16 || bins.size() >= 4096)
                throw new SourceFailure("Invalid DolDoc binary attachment header");
            int number = data.getInt();
            data.getInt(); // flags
            int size = data.getInt();
            data.getInt(); // use count
            if (number == 0 || size < 0 || size > LiveOperands.MAX_LITERAL || size > data.remaining()
                    || bins.containsKey(number))
                throw new SourceFailure("Invalid or duplicated DolDoc binary attachment");
            var bytes = new byte[size];
            data.get(bytes);
            bins.put(number, bytes);
        }
        var references = new LinkedHashMap<Integer, Attachment>();
        do {
            int number;
            try {
                number = Integer.parseUnsignedInt(tags.group(1));
            } catch (NumberFormatException invalid) {
                throw new SourceFailure("Invalid DolDoc binary attachment number");
            }
            var bytes = bins.get(number);
            if (bytes == null)
                throw new SourceFailure(
                        "Missing DolDoc binary attachment " + Integer.toUnsignedString(number));
            references.put(tags.start(), new Attachment(tags.end(), bytes));
        } while (tags.find());
        return references;
    }

    /** Return the actual guest token payload when the original lexer is
     * positioned on a validated binary tag in its current source buffer. */
    public static long attachmentToken(long cc, long buffer, long cursor, long out) {
        Session s = ACTIVE.get();
        if (s == null || s.cc != cc)
            return 0;
        var source = s.sourceAttachments.get(buffer);
        long offset = cursor - buffer;
        if (source == null || offset < 0 || offset > Integer.MAX_VALUE)
            return 0;
        var attachment = source.get((int) offset);
        if (attachment == null)
            return 0;
        int size = attachment.bytes().length;
        long payload = DataHeap.calloc(size + 1L, 0);
        if (payload == 0)
            throw new OutOfMemoryError("HolyC binary attachment token");
        var packet = s.heap.allocation(out);
        MemorySegment.copy(MemorySegment.ofArray(attachment.bytes()), 0, s.heap.allocation(payload), 0, size);
        packet.setAtIndex(LONG, 0, payload);
        packet.setAtIndex(LONG, 1, size);
        packet.setAtIndex(LONG, 2, buffer + attachment.end());
        return 1;
    }

    public static void forgetAttachments(long buffer) {
        Session s = ACTIVE.get();
        if (s != null)
            s.sourceAttachments.remove(buffer);
    }

    public static void readInclude(long cc, long filename, long parent) throws Throwable {
        Session s = current();
        if (s.cc != cc)
            throw new IllegalStateException("File inclusion from another compiler context");
        if (++s.sourceFiles > 64)
            throw new SourceFailure("HolyC include file budget exhausted");
        String name = text(s, filename);
        String current = parent == 0 ? null : text(s, parent);
        GuestHostIO.SourceFile file;
        try {
            file = GuestHostIO.readSource(name, current, (4 << 20) - s.sourceBytes);
        } catch (java.io.IOException | IllegalArgumentException rejected) {
            throw new SourceFailure(rejected.getMessage());
        }
        byte[] source = file.content();
        int text = 0;
        while (text < source.length && source[text] != 0)
            text++;
        var attachments = sourceAttachments(source, text);
        long bytes = DataHeap.calloc(source.length + 1L, 0);
        if (bytes == 0)
            throw new OutOfMemoryError("HolyC include buffer");
        long includeName = 0;
        try {
            MemorySegment.copy(MemorySegment.ofArray(source), 0, s.heap.allocation(bytes), 0, source.length);
            includeName = allocateString(s, file.name());
            method(s.lexer, "LexIncludeStr", void.class, 4).invokeExact(cc, includeName, bytes, 1L);
            if (!attachments.isEmpty())
                s.sourceAttachments.put(bytes, attachments);
            s.sourceBytes += source.length;
            s.sourceTextBytes += text;
            LoopHost.mountedSourceBudget(s.sourceTextBytes);
        } catch (Throwable failure) {
            DataHeap.free(bytes);
            throw failure;
        } finally {
            if (includeName != 0)
                DataHeap.free(includeName);
        }
        // Ownership of the file buffer transferred to the original LexFilePop.
    }

    private static long allocateString(Session s, String value) {
        return allocateString(s, value, StandardCharsets.UTF_8);
    }

    private static long allocateString(Session s, String value, java.nio.charset.Charset charset) {
        byte[] data = (value + '\0').getBytes(charset);
        long address = DataHeap.calloc(data.length, 0);
        if (address == 0)
            throw new OutOfMemoryError("HolyC source name");
        MemorySegment.copy(MemorySegment.ofArray(data), 0, s.heap.allocation(address), 0, data.length);
        return address;
    }

    /** The filename is the canonical guest path provided by readInclude,
     * never a host path. A root-level file keeps the slash in T:/. */
    public static long sourceDirectory(long file) {
        if (file == 0)
            return GuestHostIO.saveDirectory(0, 0);
        Session s = current();
        String path = text(s, file);
        int slash = path.lastIndexOf('/');
        if (slash < 2)
            return GuestHostIO.saveDirectory(0, 0);
        return allocateString(s, path.substring(0, Math.max(3, slash)));
    }

    public static long sourceLink(long file, long line) {
        Session s = current();
        return allocateString(s, "FL:" + (file == 0 ? "<prompt>" : text(s, file)) + "," + line);
    }

    private static void requireArgs(long[] args, int count) {
        if (args.length != count)
            throw new IllegalStateException("Unexpected HolyC prompt varargs");
    }

    private static void output(Session s, String rendered) throws Throwable {
        byte[] text = (rendered + '\0').getBytes(StandardCharsets.UTF_8);
        long copy = DataHeap.calloc(text.length, 0);
        try {
            MemorySegment.copy(MemorySegment.ofArray(text), 0, s.heap.allocation(copy), 0, text.length);
            if (s.terminal == null)
                s.platform.invokeImport("output", copy);
            else
                s.terminal.write(copy);
        } finally {
            DataHeap.free(copy);
        }
    }

    private static String text(Session s, long address) {
        byte[] chars = cString(s, address);
        return new String(chars, 0, chars.length - 1, StandardCharsets.UTF_8);
    }

    // HolyC identifiers are byte strings, not necessarily valid UTF-8. Use a
    // lossless one-to-one mapping for the hash-table rebind, not for paths.
    private static String identifier(Session s, long address) {
        byte[] chars = cString(s, address);
        return new String(chars, 0, chars.length - 1, StandardCharsets.ISO_8859_1);
    }

    static BoundedLinks.Cache boundedCache() {
        return current().boundedCache;
    }

    static long kernelGlobal(String name) {
        var s = current();
        var g = s.platformGlobals.get(name);
        if (g != null) {
            long addr = g.address();
            if (name.equals("gr")
                    && s.heap.load(addr + KernelTypes.memberOffset("CGrGlbls", "zoomed_dc"), 8) == 0) {
                s.heap.store(addr + KernelTypes.memberOffset("CGrGlbls", "scrn_zoom"), 1L, 8);
                long dc = DataHeap.calloc(KernelTypes.recordBytes("CDC"), s.durableHeap);
                s.heap.store(dc + KernelTypes.memberOffset("CDC", "width"), 640L, 4);
                s.heap.store(dc + KernelTypes.memberOffset("CDC", "height"), 480L, 4);
                s.heap.store(addr + KernelTypes.memberOffset("CGrGlbls", "zoomed_dc"), dc, 8);
            } else if ((name.equals("sys_winmgr_task") || name.equals("sys_focus_task")
                               || name.equals("adam_task"))
                    && s.heap.load(addr, 8) == 0) {
                s.heap.store(addr, s.task, 8);
                if (name.equals("sys_winmgr_task")) {
                    long nextOff = KernelTypes.memberOffset("CTask", "next_task");
                    long lastOff = KernelTypes.memberOffset("CTask", "last_task");
                    if (s.heap.load(s.task + nextOff, 8) == 0)
                        s.heap.store(s.task + nextOff, s.task, 8);
                    if (s.heap.load(s.task + lastOff, 8) == 0)
                        s.heap.store(s.task + lastOff, s.task, 8);
                }
            }
            return addr;
        }
        var h = s.hostStorage.get(name);
        if (h != null)
            return h;
        long bytes = switch (name) {
            case "winmgr" -> KernelTypes.recordBytes("CWinMgrGlbls");
            case "text" -> KernelTypes.recordBytes("CTextGlbls");
            case "gr" -> KernelTypes.recordBytes("CGrGlbls");
            case "ms", "old_ms", "ms_last" -> KernelTypes.recordBytes("CMsStateGlbls");
            case "kbd" -> KernelTypes.recordBytes("CKbdStateGlbls");
            case "cnts" -> KernelTypes.recordBytes("CCntsGlbls");
            case "music" -> KernelTypes.recordBytes("CMusicGlbls");
            case "sys_focus_task", "sys_winmgr_task", "sys_task_being_scrn_updated", "adam_task" ->
                Long.BYTES;
            default -> 4096L;
        };
        long addr = DataHeap.calloc(Math.max(bytes, 64L), s.durableHeap);
        s.hostStorage.put(name, addr);
        if (name.equals("winmgr")) {
            long timing = DataHeap.calloc(KernelTypes.recordBytes("CWinMgrTimingGlbls"), s.durableHeap);
            s.heap.store(addr + KernelTypes.memberOffset("CWinMgrGlbls", "t"), timing, 8);
        } else if (name.equals("text")) {
            s.heap.store(addr + KernelTypes.memberOffset("CTextGlbls", "cols"), 80L, 8);
            s.heap.store(addr + KernelTypes.memberOffset("CTextGlbls", "rows"), 60L, 8);
        } else if (name.equals("gr")) {
            s.heap.store(addr + KernelTypes.memberOffset("CGrGlbls", "scrn_zoom"), 1L, 8);
            long dc = DataHeap.calloc(KernelTypes.recordBytes("CDC"), s.durableHeap);
            s.heap.store(dc + KernelTypes.memberOffset("CDC", "width"), 640L, 4);
            s.heap.store(dc + KernelTypes.memberOffset("CDC", "height"), 480L, 4);
            s.heap.store(addr + KernelTypes.memberOffset("CGrGlbls", "zoomed_dc"), dc, 8);
        } else if (name.equals("sys_focus_task") || name.equals("adam_task")
                || name.equals("sys_winmgr_task")) {
            s.heap.store(addr, s.task, 8);
            if (name.equals("sys_winmgr_task")) {
                long nextOff = KernelTypes.memberOffset("CTask", "next_task");
                long lastOff = KernelTypes.memberOffset("CTask", "last_task");
                if (s.heap.load(s.task + nextOff, 8) == 0)
                    s.heap.store(s.task + nextOff, s.task, 8);
                if (s.heap.load(s.task + lastOff, 8) == 0)
                    s.heap.store(s.task + lastOff, s.task, 8);
            }
        }
        return addr;
    }

    /** Kernel globals the projected modules reach through KernelHost are not
     * entries in the HCRT data image. HolyC source (games in particular) names
     * them directly, so expose the same host-backed storage in the hash table. */
    private record HostGlobal(String name, String type, int depth) {}

    private static void registerHostGlobals(Session s) throws Throwable {
        long pointer = (long) s.typeInfo.invokeExact(0L, 20L);
        for (var def : List.of(new HostGlobal("winmgr", "CWinMgrGlbls", 0),
                     new HostGlobal("text", "CTextGlbls", 0), new HostGlobal("gr", "CGrGlbls", 0),
                     new HostGlobal("ms", "CMsStateGlbls", 0), new HostGlobal("old_ms", "CMsStateGlbls", 0),
                     new HostGlobal("ms_last", "CMsStateGlbls", 0),
                     new HostGlobal("kbd", "CKbdStateGlbls", 0), new HostGlobal("cnts", "CCntsGlbls", 0),
                     new HostGlobal("music", "CMusicGlbls", 0), new HostGlobal("sys_focus_task", "CTask", 1),
                     new HostGlobal("sys_winmgr_task", "CTask", 1),
                     new HostGlobal("sys_task_being_scrn_updated", "CTask", 1),
                     new HostGlobal("adam_task", "CTask", 1))) {
            if (s.platformGlobals.containsKey(def.name()))
                continue;
            long address = kernelGlobal(def.name());
            long width = def.depth() == 0 ? KernelTypes.recordBytes(def.type()) : Long.BYTES;
            var parameter = new Parameter(pointer, def.type(), def.depth());
            s.platformGlobals.put(def.name(),
                    new Global(def.name(), address, parameter, List.of(), 1, width, AirWordClass.Type.I64,
                            Map.of()));
        }
    }

    static long kernelFunctionToken(String name) {
        var s = current();
        var def = s.platformFunctions.get(name);
        if (def != null && def.token() != 0)
            return def.token();
        throw new UnsupportedOperationException("Unbound kernel function token: " + name);
    }

    static Object kernelCall(String name, MethodType type, Object[] args) throws Throwable {
        var s = current();
        if (name.equals("Free") && args.length == 1) {
            long address = (long) args[0];
            long cwd = s.task + KernelTypes.memberOffset("CTask", "cur_dir");
            if (address != 0 && address == s.heap.load(cwd, 8)
                    && GuestHostIO.releaseBootDirectory(address))
                return null;
        }
        if (name.equals("ExpandBuf") && args.length == 2) {
            try {
                GuestHostIO.validateArchive(s.heap, (long) args[0]);
            } catch (IllegalArgumentException rejected) {
                throw new SourceFailure(rejected.getMessage());
            }
        }
        if (name.equals("throw")) {
            long code = args.length > 0 ? (long) args[0] : 0L;
            throw new GuestExceptions.Thrown(code);
        }
        // The JVM scheduler owns task entry and stack switching; the native
        // context-save-area image written here is never executed.
        if (name.equals("MakeContext"))
            return null;
        var def = s.platformFunctions.get(name);
        if (def != null && !s.variadicTargets.containsKey(name)) {
            var handle = def.handle();
            int expected = handle.type().parameterCount();
            Object[] callArgs = new Object[expected];
            int copy = Math.min(args.length, expected);
            for (int i = 0; i < copy; i++) {
                Class<?> pt = handle.type().parameterType(i);
                Object v = args[i];
                if (pt == double.class&& v instanceof Long l)
                    v = Double.longBitsToDouble(l);
                else if (pt == long.class&& v instanceof Double d)
                    v = Double.doubleToRawLongBits(d);
                callArgs[i] = v;
            }
            for (int i = copy; i < expected; i++) {
                long bits = def.defaults().getOrDefault(i, 0L);
                callArgs[i] =
                        handle.type().parameterType(i) == double.class ? Double.longBitsToDouble(bits) : bits;
            }
            // Projected HCRT uses MSize as writable capacity (e.g. SPutChar grows
            // when it is full). Request that extent up front, never extend the
            // bounds of an existing block, caller-owned buffer or frame.
            if (name.equals("MAlloc") && (long) callArgs[0] > 0)
                callArgs[0] = DataHeap.allocationCapacity((long) callArgs[0]);
            Object r = handle.invokeWithArguments(callArgs);
            if (type.returnType() == void.class)
                return null;
            if (type.returnType() == long.class&& r instanceof Double d)
                return Double.doubleToRawLongBits(d);
            if (type.returnType() == double.class&& r instanceof Long l)
                return Double.longBitsToDouble(l);
            if (r == null)
                return type.returnType() == double.class ? 0.0 : 0L;
            return r;
        }
        var varTarget = s.variadicTargets.get(name);
        if (varTarget != null && args.length >= 2) {
            int fixed = varTarget.type().parameterCount() - 1;
            if (args.length == fixed + 2) {
                long argc = (long) args[fixed];
                long argv = (long) args[fixed + 1];
                if (argc < 0 || argc > 256)
                    throw new IllegalArgumentException("Invalid kernel varargs count: " + argc);
                long[] tail = new long[(int) argc];
                for (int i = 0; i < tail.length; i++)
                    tail[i] = s.heap.load(argv + 8L * i, 8);
                Object[] callArgs = new Object[fixed + 1];
                System.arraycopy(args, 0, callArgs, 0, fixed);
                callArgs[fixed] = tail;
                Object r = varTarget.invokeWithArguments(callArgs);
                if (type.returnType() == void.class)
                    return null;
                return r;
            }
        }
        throw new UnsupportedOperationException("Unlinked kernel host function: " + name);
    }

    /** HolyC has no destination length parameter. Render into an owned buffer with
     * stock StrPrint(NULL, ...), then commit once the whole result fits. */
    private static long checkedStrPrint(MethodHandle body, long dst, long fmt, long argc, long argv)
            throws Throwable {
        long result = (long) body.invokeExact(0L, fmt, argc, argv);
        if (dst == 0)
            return result;
        var s = current();
        try {
            var source = s.heap.viewBase(result);
            long length = source.indexOfNul(0, source.byteSize());
            var target = s.heap.viewTail(dst);
            if (length < 0 || target == null || target.byteSize() <= length)
                throw new SourceFailure("StrPrint: destination is too small");
            DataHeap.View.copy(source, 0, target, 0, length + 1);
            return dst;
        } finally {
            freeAllocation(s, result);
        }
    }

    private static Object variadicKernelInvoke(MethodHandle body, int fixed, Object[] allArgs)
            throws Throwable {
        long[] tail = (long[]) allArgs[fixed];
        long argv = 0;
        try {
            if (tail.length > 0) {
                argv = DataHeap.enterFrame(Math.multiplyExact(tail.length, Long.BYTES));
                if (argv == 0)
                    throw new OutOfMemoryError("HolyC variadic argv");
                var heap = DataHeap.currentOwner();
                for (int i = 0; i < tail.length; i++)
                    heap.store(argv + 8L * i, tail[i], 8);
            }
            Object[] callArgs = new Object[fixed + 2];
            System.arraycopy(allArgs, 0, callArgs, 0, fixed);
            callArgs[fixed] = (long) tail.length;
            callArgs[fixed + 1] = argv;
            Object r = body.invokeWithArguments(callArgs);
            return body.type().returnType() == void.class ? 0L : r;
        } catch (SourceFailure | DataHeap.ReadOnlyStore rejected) {
            throw rejected;
        } catch (IllegalArgumentException | IndexOutOfBoundsException rejected) {
            // Checked guest memory reads (e.g. %s) must not terminate the shell.
            throw new SourceFailure(rejected.getMessage());
        } finally {
            if (argv != 0)
                DataHeap.leaveFrame(argv);
        }
    }

    static Object callBounded(MethodHandle body, KernelExports.Prototype fn, Object[] args) throws Throwable {
        var s = current();
        if (s.task != currentTask() || s.heap != DataHeap.currentOwner())
            throw new SourceFailure("Foreign AOT task");
        return BoundedLinks.call(s.heap, s.task, s.ownedBlocks, s.boundedCache, body, fn, args);
    }

    static byte[] desktopString(long address) {
        return cString(current(), address);
    }

    private static byte[] cString(Session s, long address) {
        var tail = s.heap.inputTail(address);
        if (tail == null) {
            for (Class<?> owner : new Class<?>[] {s.guest, s.lexer}) {
                byte[] blob = ModuleBlobs.readCString(owner, address);
                if (blob != null)
                    return blob;
            }
            throw new IllegalArgumentException("Unregistered prompt string");
        }
        byte[] bytes = tail.cString(tail.byteSize(), true);
        if (bytes == null)
            throw new IllegalArgumentException("Unterminated prompt string");
        return bytes;
    }

    public static long compare(long a, long b) {
        Session s = ACTIVE.get();
        if (s == null)
            return LoopHost.compare(a, b);
        return java.util.Arrays.compareUnsigned(cString(s, a), cString(s, b));
    }

    public static double seconds() {
        return current().platform.invokeImport("clock") / 1_000_000.0;
    }

    public static long copyString(long dst, long src) {
        Session s = current();
        var source = s.heap.inputTail(src);
        var target = s.heap.viewTail(dst);
        if (source == null || target == null)
            throw new IllegalArgumentException("Unregistered prompt string");
        long size = source.indexOfNul(0, source.byteSize());
        if (size < 0)
            throw new IllegalArgumentException("Unterminated prompt string");
        DataHeap.View.copy(source, 0, target, 0, size + 1);
        return dst;
    }

    private static long newScanner(long input, long flags, long filename) throws Throwable {
        Session s = current();
        if (s.cc == 0 || s.scanners.size() >= 32)
            throw new SourceFailure("Secondary HolyC lexer requires an active compiler");
        if (input == 0)
            input = DataHeap.calloc(1, 0);
        cString(s, input); // retain and validate the actual caller's NUL-terminated buffer
        if (filename != 0)
            cString(s, filename);
        long name = filename == 0 ? allocateString(s, "<lexer>", StandardCharsets.US_ASCII) : filename;
        try {
            var create = method(s.lexer, "PromptScanNew", long.class, 4);
            long scanner = (long) create.invokeExact(s.cc, input, flags, name);
            s.scanners.add(scanner);
            return scanner;
        } finally {
            if (filename == 0)
                DataHeap.free(name);
        }
    }

    private static void closeScanner(long cc) throws Throwable {
        var s = current();
        if (!s.scanners.remove(cc))
            throw new SourceFailure("Unknown secondary HolyC lexer");
        method(s.lexer, "PromptScanDel", void.class, 1).invokeExact(cc);
    }

    private static long scanToken(long cc) throws Throwable {
        var s = current();
        if (s.cc != cc && !s.scanners.contains(cc))
            throw new SourceFailure("Unknown secondary HolyC lexer");
        return LoopHost.Lex(cc);
    }

    private static long scanKeyword(long cc) throws Throwable {
        var s = current();
        if (s.cc != cc && !s.scanners.contains(cc))
            throw new SourceFailure("Unknown secondary HolyC lexer");
        return (long) method(s.guest, "PrsKeyWord", long.class, 1).invokeExact(cc);
    }

    public static void parserError(long cc, long message) {
        Session s = ACTIVE.get();
        if (s == null) {
            // The one-file image shares parser bytecode with embedded modules,
            // which report ordinary compile errors rather than terminal exceptions.
            LoopHost.LexExcept(cc, message);
            return;
        }
        if (cc != s.cc && !s.scanners.contains(cc))
            throw new IllegalStateException("Compiler diagnostic from another task");
        throw new SourceFailure(message == 0 ? "HolyC parser rejected source" : text(s, message).strip());
    }

    public static void compilerThrow(long reason, long noLog) {
        if (reason != COMPILER)
            throw new IllegalStateException("Unbound HolyC exception " + reason);
        throw new SourceFailure("HolyC parser rejected source");
    }

    public static long functionSlot(long nameAddress) {
        Session s = current();
        String name = identifier(s, nameAddress);
        if (!s.continuous)
            throw new SourceFailure("Definitions require a continuous terminal");
        Forward prior = s.forwards.get(name);
        if (prior != null)
            return prior.slot() + 1L;
        if (s.definitions.containsKey(name) || s.globals.containsKey(name))
            throw new SourceFailure("Prompt symbol already defined");
        if (s.functions.size() >= CirLoopLowering.MODULE_SLOTS)
            throw new SourceFailure("Too many functions in the terminal scope");
        return s.functions.size() + 1L;
    }

    private static void bindSymbol(
            Session s, MethodHandle bind, String label, long slot, long argc, long shape) throws Throwable {
        long name = allocateString(s, label, StandardCharsets.ISO_8859_1);
        try {
            bind.invokeExact(s.cc, name, slot, argc, shape);
        } finally {
            DataHeap.free(name);
        }
    }

    private static Parameter parameter(Session s, long address) throws Throwable {
        if (address == 0)
            throw new SourceFailure("Missing HolyC parameter type");
        long raw = (long) s.typeInfo.invokeExact(address, 1L);
        long depth = (long) s.typeInfo.invokeExact(address, 2L);
        long name = (long) s.typeInfo.invokeExact(address, 0L);
        if (raw == (long) s.typeInfo.invokeExact(0L, 20L)
                || (name != 0 && s.externalRecordNames.contains(identifier(s, name)))) {
            if (name == 0)
                throw new SourceFailure("Unnamed record types are not persistent in the prompt");
            return new Parameter(raw, identifier(s, name), depth);
        }
        if (raw < 1 || raw > 10)
            throw new SourceFailure("Unsupported prompt argument type");
        return new Parameter(raw, null, depth);
    }

    /** Snapshot actual compiler members; retain no pointers from that context. */
    private static void recordType(Session s, Parameter type, long address, Map<String, RecordType> captured)
            throws Throwable {
        if (type.name() == null || s.externalRecordNames.contains(type.name())
                || s.records.containsKey(type.name()) || captured.containsKey(type.name()))
            return;
        // The class and its contiguous pointer variants have the actual HolyC
        // ABI stride. This is obtained from the guest rather than assumed.
        long base = address - type.depth() * (long) s.typeInfo.invokeExact(0L, 16L);
        if ((long) s.typeInfo.invokeExact(base, 4L) != 0)
            throw new SourceFailure("Unsupported persistent record forwarding type");
        if (s.records.size() + captured.size() >= 64)
            throw new SourceFailure("Too many persistent prompt record types");
        long size = (long) s.typeInfo.invokeExact(base, 3L);
        if (size < 1 || size > 65536)
            throw new SourceFailure("Invalid persistent record size");
        // Preserve the actual base-class link (not a flattened copy).
        // Members keep their original packed byte offsets and shadowing.
        long parentAddress = (long) s.typeInfo.invokeExact(base, 5L);
        Parameter parent = parentAddress == 0 ? null : parameter(s, parentAddress);
        var fields = new ArrayList<Field>();
        captured.put(type.name(), new RecordType(type.name(), size, parent, fields));
        if (parent != null) {
            if (parentAddress == base || parent.name() == null || parent.depth() != 0
                    || (long) s.typeInfo.invokeExact(parentAddress, 3L) > size)
                throw new SourceFailure("Invalid persistent record base");
            recordType(s, parent, parentAddress, captured);
        }
        for (long field = (long) s.typeInfo.invokeExact(base, 6L); field != 0;
                field = (long) s.typeInfo.invokeExact(field, 12L)) {
            long name = (long) s.typeInfo.invokeExact(field, 7L);
            if (name == 0 || fields.size() >= 256 || (long) s.typeInfo.invokeExact(field, 13L) != 0
                    || (long) s.typeInfo.invokeExact(field, 14L) != 0)
                throw new SourceFailure("Unsupported persistent record member");
            long fieldType = (long) s.typeInfo.invokeExact(field, 8L);
            var decoded = parameter(s, fieldType);
            recordType(s, decoded, fieldType, captured);
            long offset = (long) s.typeInfo.invokeExact(field, 9L);
            long bytes = (long) s.typeInfo.invokeExact(field, 10L);
            long count = (long) s.typeInfo.invokeExact(field, 15L) != 0
                    ? (long) s.typeInfo.invokeExact(field, 11L)
                    : 0;
            if (offset < 0 || bytes < 0 || offset > size - bytes || count < 0 || count > 65536)
                throw new SourceFailure("Invalid persistent record member layout");
            long bitLayout = (long) s.typeInfo.invokeExact(field, 25L);
            fields.add(new Field(identifier(s, name), decoded, offset, bytes, count, bitLayout));
        }
        captured.put(type.name(), new RecordType(type.name(), size, parent, List.copyOf(fields)));
    }

    private static long resolveType(Session s, Parameter type) throws Throwable {
        if (type.name() != null && type.depth() > 0 && !s.externalRecordNames.contains(type.name())
                && !s.records.containsKey(type.name())) {
            return (long) s.typeResolve.invokeExact(s.cc, 2L, 0L, type.depth());
        }
        long name = type.name() == null ? 0 : allocateString(s, type.name(), StandardCharsets.ISO_8859_1);
        try {
            return (long) s.typeResolve.invokeExact(s.cc, type.raw(), name, type.depth());
        } finally {
            if (name != 0)
                DataHeap.free(name);
        }
    }

    // Publish layouts only from successful declarations. These copies and all
    // of their references survive compiler retirement, not terminal exit.
    private static void publishRecords(Session s, Map<String, RecordType> records) throws Throwable {
        if (records.isEmpty() || s.taskHashTable == 0)
            return;
        try (var scope = s.heap.enter(s.durableHeap)) {
            for (var type : records.values()) {
                long address = resolveType(s, new Parameter(0, type.name(), 0));
                if ((long) s.reflectType.invokeExact(s.taskHashTable, address) == 0)
                    throw new IllegalStateException("Could not publish HolyC class layout");
            }
        }
    }

    private static void bindRecords(Session s) throws Throwable {
        var allocated = new LinkedHashMap<RecordType, Long>();
        var remaining = new LinkedHashMap<>(s.records);
        while (!remaining.isEmpty()) {
            int before = remaining.size();
            for (var it = remaining.values().iterator(); it.hasNext();) {
                var type = it.next();
                if (type.parent() != null && remaining.containsKey(type.parent().name()))
                    continue;
                long parent = type.parent() == null ? 0 : resolveType(s, type.parent());
                long name = allocateString(s, type.name(), StandardCharsets.ISO_8859_1);
                try {
                    long handle = (long) s.recordNew.invokeExact(s.cc, name, type.size(), parent);
                    if (handle != 0)
                        allocated.put(type, handle);
                } finally {
                    DataHeap.free(name);
                }
                it.remove();
            }
            if (before == remaining.size())
                throw new SourceFailure("Cyclic HolyC base classes");
        }
        for (var item : allocated.entrySet())
            for (var field : item.getKey().fields()) {
                long owner = item.getValue(),
                     name = allocateString(s, field.name(), StandardCharsets.ISO_8859_1);
                try {
                    s.recordMember.invokeExact(s.cc, owner, name, resolveType(s, field.type()),
                            field.offset(), field.size(), field.count(), field.bitLayout());
                } finally {
                    DataHeap.free(name);
                }
            }
    }

    // Intrusive queues can link the caller's stack sentinel to owned heap
    // nodes. A checked graph deliberately cannot follow that cross-heap
    // edge. Use the already projected HCRT bodies, whose memory ops resolve
    // live guest addresses, with MSize/Free still using the session imports.
    // These kernels pass internal pointers between stack records and separately
    // owned heap objects. Use their shared, bounded guest address space rather
    // than revalidating each private edge as a new checked external call.
    private static final Set<String> PROJECTED_FIRST = Set.of(
            "QueInit", "QueIns", "QueInsRev", "QueRem", "QueCnt", "QueSize", "QueDel",
            "ExpandBuf", "ArcCtrlNew", "ArcCtrlDel", "ArcEntryGet", "ArcExpandBuf",
            // DocEntryNewBase allocates a CDocEntryBase prefix, not a full CDocEntry.
            "IsEditableText", "DocEntryDel", "DocInit");

    private static void linkImage(Session s) throws ReflectiveOperationException {
        var image = new GuestSymbols(s.heap, s.durableHeap, s.hostStorage);
        // A platform service can have the same spelling and J carrier as a
        // HolyC routine but a different pointee ABI. Keep the two owners distinct.
        var exports = new LinkedHashMap<String, ProgramLinker.Export>();
        boolean audit = Boolean.getBoolean("hcrt.verifyExports");
        for (var d : image.data.values()) {
            if (audit)
                System.err.printf("hcrt-storage %s %s%n", d.name(),
                        d.address() == 0                              ? "unbound"
                                : d.owned()                           ? "session"
                                : s.hostStorage.containsKey(d.name()) ? "host"
                                                                      : "boot");
            if (d.address() == 0)
                continue;
            var type = new Parameter(d.raw(),
                    d.raw() == 9 || s.externalRecordNames.contains(d.type()) ? d.type() : null, d.stars());
            var carrier = d.raw() == 10 && d.stars() == 0 ? AirWordClass.Type.F64 : AirWordClass.Type.I64;
            if (s.platformFunctions.containsKey(d.name())
                    || s.platformGlobals.putIfAbsent(d.name(),
                               new Global(d.name(), d.address(), type, d.shape(), d.count(), d.width(),
                                       carrier, Map.of()))
                            != null)
                throw new IllegalStateException("Duplicate guest symbol: " + d.name());
            if (d.owned())
                exports.put("hcrt." + d.name(), new ProgramLinker.Data(s.heap.allocation(d.address())));
        }
        var first = s.functions.size();
        var kernels = kernelRows(s.guest.getClassLoader());
        var projectedFunctions = new HashSet<String>();
        linkKernelModules(s, exports, audit, kernels, true, projectedFunctions);
        for (var target :
                KernelExports.automatic(s.guest.getClassLoader(), s.platformFunctions.keySet(), image)) {
            var fn = target.signature();
            if (audit)
                System.err.println("hcrt-automatic " + fn.name());
            if (s.platformGlobals.containsKey(fn.name()))
                throw new IllegalStateException("Duplicate guest symbol: " + fn.name());
            if (fn.variadic()) {
                registerVariadic(s, fn, target.handle());
                continue; // no fixed-ABI token for a call-site-dependent method
            }
            registerExport(s, target, true);
            var handle = s.platformFunctions.get(fn.name()).handle();
            var sig = handle.type().descriptorString().replace("(", "").replace(')', ':');
            exports.put("hcrt." + fn.name(), new ProgramLinker.Code(handle, sig));
        }
        linkKernelModules(s, exports, audit, kernels, false, projectedFunctions);
        if (exports.isEmpty())
            return;
        var module = s.program.publish(new ProgramLinker.Definition("prompt.hcrt", exports, Map.of()));
        s.code.add(module);
        var projectedTasks = new HashMap<Long, Definition>();
        for (int i = first; i < s.functions.size(); i++) {
            var fn = s.functions.get(i);
            String name = fn.prototype().name();
            if (s.variadicTargets.containsKey(name))
                continue;
            var linked = new Definition(fn.prototype(), fn.handle(), fn.returnType(), fn.parameters(),
                    fn.defaults(), module.exportToken("hcrt." + name));
            s.platformFunctions.put(name, linked);
            s.functions.set(i, linked);
            if (projectedFunctions.contains(name) && fn.returnType().raw() == s.voidType
                    && fn.returnType().depth() == 0
                    && fn.handle().type().equals(MethodType.methodType(long.class, long.class)))
                projectedTasks.put(linked.token(), linked);
        }
        s.projectedTasks = Map.copyOf(projectedTasks);
    }

    private record KernelRow(String name, String owner, String descriptor) {}

    private static List<KernelRow> kernelRows(ClassLoader loader) {
        try (var in = loader.getResourceAsStream("hcrt-kernel.tsv")) {
            if (in == null)
                return List.of();
            var lines = new String(in.readAllBytes(), StandardCharsets.US_ASCII).split("\\R");
            if (lines.length == 0 || !lines[0].equals("AIWNIOS-AIR-KERNEL-1"))
                throw new IllegalStateException("Unexpected hcrt-kernel.tsv header");
            var rows = new ArrayList<KernelRow>(lines.length - 1);
            for (int i = 1; i < lines.length; i++) {
                var f = lines[i].split("\t", -1);
                if (f.length == 3)
                    rows.add(new KernelRow(f[0], f[1], f[2]));
            }
            return rows;
        } catch (java.io.IOException e) {
            throw new IllegalStateException(e);
        }
    }

    /** Projected HcrtKernel bodies inherit defaults from the native ABI, where
     * non-null U8* literal defaults (e.g. Dir(".")) cannot be serialized as
     * addresses. Publish the literal text in the session's read-only literal
     * arena so both the live prompt compiler and kernelCall agree on the value. */
    private static Map<Integer, Long> kernelDefaults(Session s, KernelExports.Prototype fn) {
        var defaults = new LinkedHashMap<>(fn.kernelDefaults());
        for (int i = 0; i < fn.args().size(); i++) {
            String text = KernelExports.stringDefault(fn.name(), i);
            if (text == null)
                continue;
            byte[] bytes = (text + "\0").getBytes(StandardCharsets.US_ASCII);
            long address = s.stringDefaults.computeIfAbsent(text,
                    k -> s.heap.publishLiteral(bytes));
            defaults.put(i, address);
        }
        return Map.copyOf(defaults);
    }

    private static void linkKernelModules(Session s, Map<String, ProgramLinker.Export> exports, boolean audit,
            List<KernelRow> rows, boolean queues, Set<String> projectedFunctions)
            throws ReflectiveOperationException {
        var loader = s.guest.getClassLoader();
        var lookup = MethodHandles.publicLookup();
        var varAdapter = MethodHandles.lookup().findStatic(PromptHost.class, "variadicKernelInvoke",
                MethodType.methodType(Object.class, MethodHandle.class, int.class, Object[].class));
        for (var row : rows) {
            String name = row.name(), owner = row.owner(), desc = row.descriptor();
            if (PROJECTED_FIRST.contains(name) != queues)
                continue;
            s.platformClassNames.putIfAbsent(name, owner);
            if (name.equals("throw") || name.equals("PutExcept") || s.platformFunctions.containsKey(name)
                    || s.variadicTargets.containsKey(name) || s.platformGlobals.containsKey(name))
                continue;
            if (s.functions.size() >= CirLoopLowering.MODULE_SLOTS - 4)
                break;
            KernelExports.Prototype fn;
            try {
                fn = KernelExports.signature(name, false);
            } catch (IllegalStateException nonFixed) {
                try {
                    fn = KernelExports.signature(name, true);
                } catch (IllegalStateException missing) {
                    continue;
                }
            }
            MethodType rawType = MethodType.fromMethodDescriptorString(desc, loader);
            var mh = lookup.findStatic(Class.forName(owner, false, loader), name, rawType);
            if (Set.of("FileRead", "FileWrite", "FileFind", "FilesFind").contains(name)) {
                var bridge = MethodHandles.lookup().findStatic(PromptHost.class, "useStockFileIO",
                        MethodType.methodType(Object.class, MethodHandle.class, boolean.class, Object[].class));
                mh = MethodHandles.insertArguments(bridge, 0, mh, name.equals("FilesFind"))
                             .asCollector(Object[].class, rawType.parameterCount()).asType(rawType);
            } else if (name.equals("DefineLoad") || name.equals("DefineLstLoad")) {
                var bridge = MethodHandles.lookup().findStatic(PromptHost.class, "writeDefine",
                        rawType.insertParameterTypes(0, MethodHandle.class, boolean.class));
                mh = MethodHandles.insertArguments(bridge, 0, mh, name.equals("DefineLstLoad"));
            } else if (name.equals("DefinePrint")) {
                mh = MethodHandles.lookup()
                             .findStatic(PromptHost.class, "printDefine",
                                     rawType.insertParameterTypes(0, MethodHandle.class))
                             .bindTo(mh);
            } else if (name.equals("Define") || name.equals("DefineCnt") || name.equals("DefineSub")) {
                var bridge = MethodHandles.lookup().findStatic(PromptHost.class, "readDefine",
                        MethodType.methodType(
                                long.class, MethodHandle.class, long.class, long.class, long.class));
                mh = MethodHandles.insertArguments(bridge, 0, mh, name.equals("DefineCnt") ? -1L : 0L);
                if (rawType.parameterCount() == 1)
                    mh = MethodHandles.insertArguments(mh, 0, 0L);
            }
            if (fn.variadic()) {
                int fixed = fn.args().size();
                if (rawType.parameterCount() != fixed + 2)
                    continue;
                if (name.equals("StrPrint"))
                    mh = MethodHandles.lookup()
                                 .findStatic(PromptHost.class, "checkedStrPrint",
                                         rawType.insertParameterTypes(0, MethodHandle.class))
                                 .bindTo(mh);
                var retType = fn.result().carrier() == double.class ? double.class : long.class;
                var adapterType =
                        fn.descriptor().appendParameterTypes(long[].class).changeReturnType(retType);
                var adapter = MethodHandles.insertArguments(varAdapter, 0, mh, fixed)
                                      .asCollector(Object[].class, fixed + 1)
                                      .asType(adapterType);
                registerExport(s, new KernelExports.Target(fn, adapter.asCollector(long[].class, 0)), true,
                        kernelDefaults(s, fn));
                s.variadicTargets.put(fn.name(), adapter);
                if (audit)
                    System.err.println("hcrt-kernel " + name);
                continue;
            }
            if (!rawType.equals(fn.descriptor()))
                continue;
            registerExport(s, KernelExports.target(name, mh), true, kernelDefaults(s, fn));
            projectedFunctions.add(name);
            if (audit)
                System.err.println("hcrt-kernel " + name);
            var handle = s.platformFunctions.get(name).handle();
            var sig = handle.type().descriptorString().replace("(", "").replace(')', ':');
            exports.put("hcrt." + name, new ProgramLinker.Code(handle, sig));
        }
    }

    private static void bindDefinitions(Session s) throws Throwable {
        if (s.externalRecordNames.contains("CTask") && !s.platformFunctions.containsKey("Fs")) {
            long i64 = (long) s.typeInfo.invokeExact(0L, 19L), f64 = (long) s.typeInfo.invokeExact(0L, 18L);
            registerKernelContext(s);
            registerDesktop(s, i64, f64);
            registerScheduler(s);
            try (var scope = s.heap.enter(s.durableHeap)) {
                s.hostStorage.put("cmp", HolyCLexHost.publishOperatorTables(s.lexer));
            }
            linkImage(s);
            openTaskHash(s);
            registerHostGlobals(s);
            // The projected DolDoc has its own persistent flags and hash
            // table. Initialize them using the original HolyC startup.
            try (var scope = s.heap.enter(s.durableHeap)) {
                var init = s.platformFunctions.get("DocInit");
                if (init != null)
                    init.handle().asType(MethodType.methodType(void.class)).invokeExact();
            }
            for (var global : s.platformGlobals.values())
                global.declare(s.globalReads);
        }
        bindRecords(s);
        if (!s.defines.isEmpty())
            KernelTypes.bindLiterals(s.guest, s.heap, KernelTypes.defineTable(s.heap, s.cc), s.defines);
        var bind = method(s.guest, "PromptBindSymbol", void.class, 5);
        long slot = 1;
        for (var definition : s.functions) {
            var f = definition.prototype();
            var params = definition.parameters();
            long signature = DataHeap.calloc(Long.BYTES * (3L * params.size() + 2L), 0);
            if (signature == 0)
                throw new OutOfMemoryError("HolyC prompt function signature");
            try {
                var layout = s.heap.allocation(signature);
                layout.setAtIndex(LONG, 0, resolveType(s, definition.returnType()));
                for (int i = 0; i < params.size(); i++) {
                    layout.setAtIndex(LONG, 3L * i + 1, resolveType(s, params.get(i)));
                    Long defaultBits = definition.defaults().get(i);
                    if (defaultBits != null) {
                        layout.setAtIndex(LONG, 3L * i + 2, 1L | params.get(i).flags());
                        layout.setAtIndex(LONG, 3L * i + 3, defaultBits);
                    }
                }
                layout.setAtIndex(
                        LONG, 3L * params.size() + 1L, s.variadicTargets.containsKey(f.name()) ? 1L : 0L);
                boolean intrinsic = f.name().equals("ToBool") && s.platformFunctions.containsKey(f.name());
                bindSymbol(s, bind, f.name(), intrinsic ? 0 : slot, f.argc(), signature);
                slot++;
            } finally {
                DataHeap.free(signature);
            }
        }
        if (!s.reportedExports && Boolean.getBoolean("hcrt.verifyExports")) {
            for (var e : s.platformFunctions.entrySet()) {
                var f = e.getValue();
                StringBuilder defaults = new StringBuilder();
                for (int i = 0; i < f.parameters().size(); i++)
                    defaults.append(f.defaults().containsKey(i) ? '1' : '0');
                System.err.printf(
                        "hcrt-bound %s %s %s%n", e.getKey(), f.handle().type().descriptorString(), defaults);
            }
            for (var e : s.variadicTargets.entrySet())
                System.err.printf(
                        "hcrt-variadic %s %s%n", e.getKey(), e.getValue().type().descriptorString());
            s.reportedExports = true;
        }
        var allGlobals = new ArrayList<>(s.platformGlobals.values());
        allGlobals.addAll(s.globals.values());
        for (var global : allGlobals) {
            var shape = global.shape();
            long signature = DataHeap.calloc(Long.BYTES * (shape.size() + 1L), 0);
            if (signature == 0)
                throw new OutOfMemoryError("HolyC global shape");
            try {
                var memory = s.heap.allocation(signature);
                memory.setAtIndex(LONG, 0, resolveType(s, global.parameter()));
                for (int i = 0; i < shape.size(); i++)
                    memory.setAtIndex(LONG, i + 1, shape.get(i));
                bindSymbol(s, bind, global.name(), global.address(), -1 - shape.size(), signature);
            } finally {
                DataHeap.free(signature);
            }
        }
    }

    public static long arrayExtent(long cc) throws Throwable {
        Session s = current();
        if (s.cc != cc || s.pendingGlobal != null)
            throw new IllegalStateException("Unexpected global array extent context");
        long count = (long) s.count.invokeExact(cc);
        if ((long) s.valid.invokeExact(cc, count) == 0)
            throw new IllegalStateException("Invalid global extent CIR");
        var extent = compileBody(s, "$PromptExtent", 0, List.of(), List.of(), AirWordClass.Type.I64, count, 0)
                             .handle();
        return (long) extent.invokeExact();
    }

    public static long allocateGlobal(long nameAddress, long width, long rank, long signature, long f64)
            throws Throwable {
        Session s = current();
        if (!s.continuous)
            throw new SourceFailure("Definitions require a continuous terminal");
        if (s.pendingGlobal != null)
            throw new IllegalStateException("Another prompt global is being initialized");
        String name = identifier(s, nameAddress);
        if (s.definitions.containsKey(name) || s.globals.containsKey(name))
            throw new SourceFailure("Prompt symbol already defined");
        if (s.globals.size() >= 256)
            throw new SourceFailure("Too many globals in the terminal scope");
        if (rank < 0 || rank > 8)
            throw new SourceFailure("HolyC array rank exceeds eight dimensions");
        var layout = s.heap.allocation(signature);
        long type = layout.getAtIndex(LONG, 0), extent = rank == 0 ? 0 : 1;
        var shape = new ArrayList<Long>();
        for (long i = 1; i <= rank; i++) {
            long n = layout.getAtIndex(LONG, i);
            if (n < 1 || n > 65536 || extent > (1L << 24) / n)
                throw new SourceFailure("HolyC fixed array shape exceeds its dimension or element budget");
            shape.add(n);
            extent *= n;
        }
        var param = parameter(s, type);
        boolean record = param.name() != null && param.depth() == 0;
        if (width < 1 || width > 65536 || (!record && width != 1 && width != 2 && width != 4 && width != 8)
                || width * Math.max(1, extent) > (64L << 20))
            throw new SourceFailure("HolyC global object exceeds its supported storage budget");
        var records = new LinkedHashMap<String, RecordType>();
        if (param.name() != null)
            recordType(s, param, type, records);
        long address = DataHeap.calloc(width * Math.max(1, extent), s.durableHeap);
        if (address == 0)
            throw new SourceFailure("HolyC global data exceeds the remaining guest heap");
        s.pendingGlobal = new Global(name, address, param, List.copyOf(shape), extent, width,
                f64 != 0 ? AirWordClass.Type.F64 : AirWordClass.Type.I64, records);
        return address;
    }

    /** Static storage belongs to the published function, not its temporary compiler.
     * Retire it on a parse error rather than publishing an orphaned allocation. */
    public static long allocateStatic(long cc, long bytes) {
        Session s = current();
        if (s.cc != cc || !s.continuous || s.pendingGlobal != null)
            throw new IllegalStateException("Unexpected static declaration context");
        if (bytes <= 0 || bytes > (64L << 20))
            throw new SourceFailure("Invalid HolyC static storage size");
        long address = DataHeap.calloc(bytes, s.durableHeap);
        if (address == 0)
            throw new SourceFailure("Insufficient memory for HolyC static local");
        s.pendingStatics.add(address);
        return address;
    }

    /** Evaluate one scalar leaf with its destination type, exactly once. */
    public static long initBits(long cc, long floating) throws Throwable {
        Session s = current();
        if (s.cc != cc)
            throw new IllegalStateException("Unexpected initializer context");
        long count = (long) s.count.invokeExact(cc);
        if ((long) s.valid.invokeExact(cc, count) == 0)
            throw new IllegalStateException("Invalid initializer CIR");
        var type = floating != 0 ? AirWordClass.Type.F64 : AirWordClass.Type.I64;
        var initializer =
                compileBody(s, "$PromptInitializer", 0, List.of(), List.of(), type, count, 0).handle();
        return floating != 0 ? Double.doubleToRawLongBits((double) initializer.invokeExact())
                             : (long) initializer.invokeExact();
    }

    public static void installGlobal(long cc) throws Throwable {
        Session s = current();
        if (s.cc != cc || s.pendingGlobal == null)
            throw new IllegalStateException("Missing prompt global initializer");
        var global = s.pendingGlobal;
        publishRecords(s, global.records());
        s.records.putAll(global.records());
        s.globals.put(global.name(), global);
        global.declare(s.globalReads);
        s.pendingGlobal = null;
    }

    // A module only references calls by ordinal. Keep original identifiers
    // in the HolyC symbol table and only map names at the classfile boundary.
    private static AirWordClass.Function jvmName(AirWordClass.Function fn, String name) {
        if (name.equals(fn.name()))
            return fn;
        return new AirWordClass.Function(name, fn.argc(), fn.variables(), fn.blocks(), fn.calls(),
                fn.result(), fn.arguments(), fn.locals(), fn.exceptions());
    }

    // At this point CIR has relocated direct global references to constants.
    // Keep the original SSA id and evaluation point: every execution of the
    // LOAD still calls its reader. No propagation through pointer arithmetic,
    // memory, or virtual registers, even if an address appears loop-invariant.
    static void linkGlobalReads(DataHeap.GlobalReads reads, Set<AirWordClass.Value> relocations,
            List<AirWordClass.Function> input, List<DataHeap.GlobalReads.Reader> readers) {
        if (relocations.isEmpty())
            return;
        record Site(long address, int mode, boolean floating) {}
        var bound = new LinkedHashMap<Site, Integer>();
        var fn = input.getFirst();
        var blocks = new ArrayList<>(fn.blocks());
        for (int i = 0; i < blocks.size(); i++) {
            var block = blocks.get(i);
            ArrayList<AirWordClass.Value> code = null;
            for (int j = 0; j < block.code().size(); j++) {
                var op = block.code().get(j);
                boolean floating = op.op() == AirWordClass.Op.FLOAD;
                if (!floating && op.op() != AirWordClass.Op.LOAD)
                    continue;
                var source = block.code().get(op.a());
                if (!relocations.contains(source) || source.op() != AirWordClass.Op.IMM
                        || floating && op.imm() != 8)
                    continue;
                var site = new Site(source.imm(), Math.toIntExact(op.imm()), floating);
                var slot = bound.get(site);
                if (slot == null) {
                    if (readers.size() >= CirLoopLowering.MODULE_SLOTS)
                        continue;
                    var reader = reads.bind(site.address(), site.mode());
                    if (reader == null)
                        continue;
                    slot = readers.size();
                    bound.put(site, slot);
                    readers.add(reader);
                }
                if (code == null)
                    code = new ArrayList<>(block.code());
                var linked = floating ? AirWordClass.Op.LINKED_FREAD : AirWordClass.Op.LINKED_READ;
                code.set(j, new AirWordClass.Value(linked, 0, 0, slot));
            }
            if (code != null)
                blocks.set(i,
                        new AirWordClass.Block(
                                code, block.exit(), block.value(), block.target(), block.other()));
        }
        if (!bound.isEmpty())
            input.set(0,
                    new AirWordClass.Function(fn.name(), fn.argc(), fn.variables(), blocks, fn.calls(),
                            fn.result(), fn.arguments(), fn.locals(), fn.exceptions()));
    }

    /** Only callees used in this body become typed imports. Holding every
     * session method handle here would grow retained class data quadratically. */
    private static MethodHandle emit(LiveOperands operands, AirWordClass.Function body) throws Throwable {
        var s = operands.session;
        String originalName = body.name();
        var input = new ArrayList<AirWordClass.Function>();
        var imports = new ArrayList<Integer>();
        var handles = new ArrayList<MethodHandle>();
        if (!body.name().matches("[A-Za-z_$][A-Za-z0-9_$]*"))
            body = jvmName(body,
                    "$HC$"
                            + java.util.HexFormat.of().formatHex(
                                    body.name().getBytes(StandardCharsets.ISO_8859_1)));
        input.add(body);
        for (var definition : operands.imports) {
            imports.add(input.size());
            // Imported names are private to this module. This also covers a
            // recursive call through a previously declared extern.
            String alias = "$Import" + input.size();
            input.add(jvmName(definition.prototype(), alias.equals(body.name()) ? alias + "$" : alias));
            handles.add(definition.handle());
        }
        var readers = new ArrayList<DataHeap.GlobalReads.Reader>();
        linkGlobalReads(s.globalReads, operands.relocations, input, readers);
        // Keep even import-free commands hidden; a new class loader per
        // scalar expression would defeat the small-body fast path.
        var generated = LoopHost.emit("LivePrompt" + NEXT.getAndIncrement(), input, imports, handles,
                readers, true);
        if (!originalName.startsWith("$")) {
            s.compiledClassBytes.put(originalName, generated.bytes());
            s.compiledMethodNames.put(originalName, body.name());
        }
        var parameters = new Class<?>[body.argc()];
        for (int i = 0; i < parameters.length; i++)
            parameters[i] = body.arguments().get(i) == AirWordClass.Type.F64 ? double.class : long.class;
        return java.lang.invoke.MethodHandles.publicLookup().findStatic(generated.type(), body.name(),
                java.lang.invoke.MethodType.methodType(
                        body.result() == AirWordClass.Type.F64 ? double.class : long.class, parameters));
    }

    /** Convert the already typed variadic call site to HolyC's trailing
     * argc,argv ABI. Keep the pack alive across nested calls and release it
     * even if the body throws. Floating extras already carry their raw bits. */
    private static Object invokePack(DataHeap heap, MethodHandle body, Object[] fixed, long[] words)
            throws Throwable {
        long address = DataHeap.calloc(Math.max(1, words.length) * Long.BYTES, 0);
        if (address == 0)
            throw new OutOfMemoryError("HolyC variadic arguments");
        try {
            var storage = heap.allocation(address);
            for (int i = 0; i < words.length; i++)
                storage.setAtIndex(LONG, i, words[i]);
            var args = java.util.Arrays.copyOf(fixed, fixed.length + 2);
            args[fixed.length] = (long) words.length;
            args[fixed.length + 1] = address;
            return body.invokeWithArguments(args);
        } finally {
            DataHeap.free(address);
        }
    }

    private static MethodHandle packedTarget(DataHeap heap, MethodHandle body, int fixed)
            throws ReflectiveOperationException {
        var adapter = MethodHandles.lookup().findStatic(PromptHost.class, "invokePack",
                MethodType.methodType(
                        Object.class, DataHeap.class, MethodHandle.class, Object[].class, long[].class));
        var exposed = body.type().dropParameterTypes(fixed, fixed + 2).appendParameterTypes(long[].class);
        return MethodHandles.insertArguments(adapter, 0, heap, body)
                .asCollector(0, Object[].class, fixed)
                .asType(exposed);
    }

    public static void installFunction(long cc, long nameAddress, long floatTail, long forward)
            throws Throwable {
        Session s = current();
        if (s.cc != cc)
            throw new IllegalStateException("Definition from another compiler context");
        functionSlot(nameAddress);
        String name = identifier(s, nameAddress);
        var signature = method(s.guest, "LoopSignature", long.class, 2);
        var variable = method(s.guest, "LoopVariable", long.class, 2);
        int nargs = Math.toIntExact((long) signature.invokeExact(cc, 0L));
        boolean variadic = (long) signature.invokeExact(cc, 7L) != 0;
        int hidden = variadic ? 2 : 0;
        if (variadic && (nargs > 14 || forward != 0 || s.forwards.containsKey(name)))
            throw new SourceFailure("Invalid or forward-declared variadic signature");
        long nvars = (long) signature.invokeExact(cc, 1L) + hidden;
        if (nvars < nargs + hidden || nvars > 64)
            throw new SourceFailure("Invalid prompt function locals");
        var locals = new ArrayList<Long>();
        var types = new ArrayList<AirWordClass.Type>();
        long floatTag = (long) signature.invokeExact(cc, 3L);
        for (long i = 0; i < nvars; i++) {
            long id = (long) variable.invokeExact(cc, i);
            locals.add(id);
            types.add((-id & 15) == floatTag ? AirWordClass.Type.F64 : AirWordClass.Type.I64);
        }
        var result =
                (long) signature.invokeExact(cc, 2L) != 0 ? AirWordClass.Type.F64 : AirWordClass.Type.I64;
        boolean voidReturn = (long) signature.invokeExact(cc, 5L) != 0;
        var prototype = new AirWordClass.Function(
                name, nargs, 0, List.of(), List.of(), result, types.subList(0, nargs), List.of());
        long returnClass = (long) signature.invokeExact(cc, 6L);
        var returnType = voidReturn ? new Parameter((long) s.typeInfo.invokeExact(0L, 17L), null, 0)
                                    : parameter(s, returnClass);
        var parameters = new ArrayList<Parameter>();
        var newRecords = new LinkedHashMap<String, RecordType>();
        var defaults = new LinkedHashMap<Integer, Long>();
        for (int i = 0; i < nargs; i++) {
            long cls = (long) signature.invokeExact(cc, 16L + i);
            var param = parameter(s, cls);
            if (param.depth() != 0)
                recordType(s, param, cls, newRecords);
            long flags = (long) signature.invokeExact(cc, 32L + i);
            parameters.add(param.withFlags(flags));
            if (flags != 0)
                defaults.put(i, (long) signature.invokeExact(cc, 48L + i));
        }
        if (returnType.depth() != 0)
            recordType(s, returnType, returnClass, newRecords);
        var prior = s.forwards.get(name);
        if (prior != null) {
            var declaration = s.functions.get(prior.slot());
            if (forward != 0 || declaration.parameters().size() != parameters.size()
                    || !declaration.returnType().equals(returnType))
                throw new SourceFailure("Mismatched or duplicate HolyC extern " + name);
            for (int i = 0; i < parameters.size(); i++) {
                var old = declaration.parameters().get(i);
                var arg = parameters.get(i);
                if (!arg.withFlags(old.flags()).equals(old))
                    throw new SourceFailure("Mismatched HolyC extern parameter " + name);
                if (!defaults.containsKey(i))
                    parameters.set(i, old);
            }
            declaration.defaults().forEach(defaults::putIfAbsent);
        }
        MethodHandle handle;
        long token;
        if (forward != 0) {
            // Callers compiled before the definition retain this exact,
            // typed call site and capability. Never silently call a stub.
            var type = MethodType.methodType(result == AirWordClass.Type.F64 ? double.class : long.class,
                    prototype.arguments()
                            .stream()
                            .map(t -> t == AirWordClass.Type.F64 ? double.class : long.class)
                            .toArray(Class<?>[] ::new));
            var missing = MethodHandles.throwException(type.returnType(), SourceFailure.class)
                                  .bindTo(new SourceFailure("Undefined HolyC extern " + name));
            var site = new java.lang.invoke.VolatileCallSite(
                    MethodHandles.dropArguments(missing, 0, type.parameterList()));
            handle = site.dynamicInvoker();
            token = publishFunction(s, prototype, handle, returnType, parameters);
            s.forwards.put(name, new Forward(s.functions.size(), site));
        } else {
            long count = (long) s.count.invokeExact(cc);
            if ((long) s.valid.invokeExact(cc, count) == 0)
                throw new IllegalStateException("Invalid function CIR context");
            int frame = Math.toIntExact((long) signature.invokeExact(cc, 4L));
            if (floatTail != 0 && (!voidReturn || result != AirWordClass.Type.I64))
                throw new IllegalStateException("Non-void function with a U0 fallthrough");
            var body = compileBody(s, name, nargs + hidden, locals, types,
                    floatTail != 0 ? AirWordClass.Type.F64 : result, count, frame);
            handle = body.handle();
            if (floatTail != 0) {
                // The final expression executes once as a real double. Both the
                // direct import and the published code token still expose U0's
                // word carrier, including negative zero and NaN payload bits.
                var bits = MethodHandles.publicLookup().findStatic(
                        Double.class, "doubleToRawLongBits", MethodType.methodType(long.class, double.class));
                handle = MethodHandles.filterReturnValue(handle, bits);
            }
            if (variadic) {
                // A code capability is for the lowered ABI, not a Java array.
                var abi = new AirWordClass.Function(name, nargs + hidden, 0, List.of(), List.of(), result,
                        types.subList(0, nargs + hidden), List.of());
                var target = packedTarget(s.heap, handle, nargs);
                token = publishCode(s, abi, handle);
                s.variadicTargets.put(name, target);
                handle = target.asCollector(long[].class, 0);
            } else if (prior == null)
                token = publishFunction(s, prototype, handle, returnType, parameters);
            else {
                token = s.functions.get(prior.slot()).token();
                prior.site().setTarget(handle);
                s.forwards.remove(name);
            }
        }
        publishRecords(s, newRecords);
        s.records.putAll(newRecords);
        var binding = new Definition(
                prototype, handle, returnType, List.copyOf(parameters), Map.copyOf(defaults), token);
        s.definitions.put(name, binding);
        if (prior == null)
            s.functions.add(binding);
        else
            s.functions.set(prior.slot(), binding);
        s.pendingStatics.clear();
    }

    /** UserTaskCont still owns the queue insertion/removal and repeat decision.
     * The scalar compiler uses an independent guest heap for each context. */
    public static long newContext(long buffer, long flags, long filename) throws Throwable {
        Session s = current();
        if (s.cc != 0 || s.compilerScope != null || buffer != 0 || filename != 0)
            throw new IllegalStateException("Unexpected prompt compiler context");
        s.compilerHeap = s.heap.registerHeap();
        s.sourceBytes = s.sourceTextBytes = s.sourceFiles = 0;
        try {
            s.compilerScope = s.heap.enter(s.compilerHeap);
            s.cc = LoopHost.initialize(s.lexer, s.guest, s.heap, new byte[0]);
            // Bind private scalar tables before the original try body calls Lex.
            method(s.guest, "LoopBind", void.class, 1).invokeExact(s.cc);
            s.externalRecordNames = Set.copyOf(KernelTypes.bind(s.guest, s.heap, s.cc).keySet());
            bindDefinitions(s);
            method(s.guest, "PromptConfigure", void.class, 2).invokeExact(s.cc, flags);
            return s.cc;
        } catch (Throwable failure) {
            s.cc = 0;
            retireCompiler(s);
            throw failure;
        }
    }

    public static void deleteContext(long cc) {
        Session s = current();
        if (s.cc != cc || s.compilerScope == null)
            throw new IllegalStateException("Unexpected retired prompt compiler context");
        s.cc = 0;
        retireCompiler(s);
    }

    private static void retireCompiler(Session s) {
        s.release();
        if (s.pendingGlobal != null) {
            DataHeap.free(s.pendingGlobal.address());
            s.pendingGlobal = null;
        }
        for (long address : s.pendingStatics)
            DataHeap.free(address);
        s.pendingStatics.clear();
        s.sourceAttachments.clear();
        s.scanners.clear();
        LoopHost.clearCompiler();
        try {
            if (s.compilerScope != null)
                s.compilerScope.close();
        } finally {
            s.compilerScope = null;
            s.heap.retireHeap(s.compilerHeap);
            s.compilerHeap = 0;
        }
    }

    /** A JVM exception region, replacing native setjmp/longjmp for this
     * UserTaskCont entry only. Nothing here parses, executes or reads commands. */
    public static long tryIteration(long cc) throws Throwable {
        Session s = current();
        long label = (long) s.answer.invokeExact(12L);
        var title = s.heap.allocationTail(label);
        byte[] saved = cString(s, label);
        long titleSource = (long) s.answer.invokeExact(13L);
        try {
            return (long) method(s.guest, "PromptTryBody", long.class, 1).invokeExact(cc);
        } catch (SourceFailure | LoopHost.TokenBudget | DataHeap.ReadOnlyStore rejected) {
            method(s.guest, "PromptCompilerExcept", void.class, 1).invokeExact(cc);
            s.diagnostic = rejected.getMessage();
            s.errors++;
            method(s.guest, "PromptCatch", void.class, 0).invokeExact();
            if ((long) s.answer.invokeExact(8L) == 0)
                throw rejected; // native EndCatch contract
            return s.eof ? 0 : 1;
        } catch (GuestExceptions.Thrown rejected) {
            // Generated HolyC already populated Fs->except_ch. Keep the
            // original guest catch path, but do not label it a compiler error.
            s.diagnostic = rejected.getMessage();
            s.guestFailure = true;
            s.errors++;
            method(s.guest, "PromptCatch", void.class, 0).invokeExact();
            if ((long) s.answer.invokeExact(8L) == 0)
                throw rejected;
            return s.eof ? 0 : 1;
        } finally {
            // Recover abandoned compiler/context allocations on both a guest
            // throw and any unexpected host failure, before leaving this task.
            if (s.cc == cc) {
                try {
                    method(s.guest, "QueRem", void.class, 1).invokeExact(cc);
                    method(s.guest, "PromptRestoreTitle", void.class, 1).invokeExact(titleSource);
                    MemorySegment.copy(MemorySegment.ofArray(saved), 0, title, 0, saved.length);
                } finally {
                    deleteContext(cc);
                }
            }
        }
    }

    public static void putExcept(long catchIt) throws Throwable {
        Session s = current();
        if (s.diagnostic == null)
            throw new IllegalStateException("Unexpected prompt exception");
        output(s, (s.guestFailure ? "" : "Compiler: ") + s.diagnostic + "\n");
        s.diagnostic = null;
        s.guestFailure = false;
        method(s.guest, "PromptCatchExcept", void.class, 1).invokeExact(catchIt);
    }

    public static long rejectDocUnlock(long doc) throws Throwable {
        if (current().terminal != null)
            return current().terminal.unlock(doc);
        throw new UnsupportedOperationException("DolDoc terminal recovery is not bound");
    }

    public static void rejectStore(long cc, long b) {
        throw new UnsupportedOperationException("Native AOT not part of the prompt");
    }

    public static void rejectBuffer(long cc, long p, long n) {
        rejectStore(cc, n);
    }

    /** Replaces native COCCompile, taking the already-produced live HolyC CIR.
     * No text wrapping, reparsing, native compilation or constant folding here. */
    public static long compileStatement(long cc, long type) throws Throwable {
        Session s = current();
        if (s.cc != cc || (!s.continuous && s.compiled != 0) || s.pending != null)
            throw new IllegalArgumentException("Prompt supports exactly one executable statement");
        long count = (long) s.count.invokeExact(cc);
        if ((long) s.valid.invokeExact(cc, count) == 0)
            throw new IllegalArgumentException("Invalid prompt CIR context");
        long id = NEXT.getAndIncrement();
        String symbol = "$PromptEntry" + id;
        var result = AirWordClass.Type.I64;
        long returnOpcode = (long) s.control.invokeExact(3L);
        Boolean floating = null;
        for (long i = 1; i <= count; i++)
            if ((long) s.node.invokeExact(cc, i, 0L) == returnOpcode) {
                boolean wantFloat = (long) s.detail.invokeExact(cc, i, 8L) != 0;
                if (floating != null && floating != wantFloat)
                    throw new SourceFailure("Prompt return paths disagree on their result type");
                floating = wantFloat;
            }
        if (Boolean.TRUE.equals(floating))
            result = AirWordClass.Type.F64;
        var entry = compileBody(s, symbol, 0, List.of(), List.of(), result, count, 0).handle();
        boolean f64 = result == AirWordClass.Type.F64;
        s.pending = s.program.publish(new ProgramLinker.Definition("prompt.command." + id,
                Map.of(symbol, new ProgramLinker.Code(entry, f64 ? ":D" : ":J")), Map.of()));
        s.token = s.pending.exportToken(symbol);
        long rawType = (long) s.answer.invokeExact(f64 ? 10L : 6L);
        s.heap.allocation(type).set(LONG, 0, rawType);
        return s.token;
    }

    /** The typed managed call returns raw F64 bits for the guest Fs->answer word. */
    public static long invokeFloatStatement(long token) {
        Session s = current();
        if (s.token != token || s.pending == null)
            throw new IllegalArgumentException("Unregistered prompt command");
        return s.program.invoke(token, new ProgramLinker.CallType(":D"));
    }

    public static void releaseStatement(long token) throws Throwable {
        Session s = current();
        if (s.token != token || s.pending == null)
            throw new IllegalArgumentException("Unregistered prompt command");
        s.last = s.answer((long) s.answer.invokeExact(1L));
        s.compiled++;
        s.release();
    }

    private static AutoCloseable promptDisk(Session s, GuestEnvironment environment) throws Throwable {
        long curDrive = s.task + KernelTypes.memberOffset("CTask", "cur_dv");
        if (s.heap.load(curDrive, 8) != 0) {
            // TaskInit duplicates the parent's directory before the child
            // enters its own host I/O scope. Adopt that exact allocation.
            long inherited = s.heap.load(s.task + KernelTypes.memberOffset("CTask", "cur_dir"), 8);
            if (inherited != 0)
                environment.io().rememberBootDirectory(inherited);
            return null;
        }
        var layout = method(Class.forName("HcrtDiskLayout"), "DiskLayout", long.class, 1);
        long address = DataHeap.calloc(KernelTypes.recordBytes("CBlkDevGlbls"), s.durableHeap);
        var disk = HcrtDisk.enter(environment, s.heap.allocation(address), n -> {
            try {
                return (long) layout.invokeExact(n);
            } catch (Throwable failure) {
                throw new IllegalStateException("Guest disk layout unavailable", failure);
            }
        }, environment.io().activeDrive());
        try {
            HcrtDisk.blkDevsInitAll();
            HcrtDisk.homeSet(0);
            var cd = environment.io().bindBootCd(disk::promptCd);
            // The headless prompt enters after SysGlblsInit on the desktop.
            // DocNew(NULL) needs the same guest-owned default filename.
            long tmpName = address + KernelTypes.memberOffset("CBlkDevGlbls", "tmp_filename");
            if (s.heap.load(tmpName, 8) == 0)
                s.heap.store(tmpName, durableBytes(s, "~/Tmp.DD.Z\0".getBytes(StandardCharsets.US_ASCII)), 8);
            s.hostStorage.put("blkdev", address);
            return () -> {
                try (disk; cd) {
                    // Reverse close order: detach the callback before the disk.
                } finally {
                    s.heap.store(curDrive, 0, 8);
                    s.heap.store(s.task + KernelTypes.memberOffset("CTask", "cur_dir"), 0, 8);
                }
            };
        } catch (Throwable failure) {
            disk.close();
            throw failure;
        }
    }

    /** Requires a live Fs allocation and entered Java platform I/O scope. */
    public static Result runPrompt(GuestEnvironment environment) throws Throwable {
        return run(environment, false, null).last();
    }

    /** Run the original HolyC UserTaskCont until terminal EOF. */
    public static SessionResult runSession(GuestEnvironment environment) throws Throwable {
        return run(environment, true, null);
    }

    /** The same UserTaskCont, with I/O connected to the active guest document. */
    public static SessionResult runSession(GuestEnvironment environment, GuestTerminal terminal)
            throws Throwable {
        return run(environment, true, java.util.Objects.requireNonNull(terminal));
    }

    private static SessionResult run(GuestEnvironment environment, boolean continuous, GuestTerminal terminal)
            throws Throwable {
        synchronized (LoopHost.class) {
            var data = DataHeap.currentOwner();
            Class<?> lexer = Class.forName("HolyCLex"), guest = Class.forName("HolyCLoop");
            long task = TaskContext.load(0, FS);
            long taskBytes = (long) method(guest, "PromptAnswer", long.class, 1).invokeExact(0L);
            if (task == 0 || data.allocation(task).byteSize() < taskBytes)
                throw new IllegalStateException("Prompt needs a live HolyC task");
            long heap = data.registerHeap();
            long dataHeapField = task + KernelTypes.memberOffset("CTask", "data_heap");
            long oldDataHeap = data.load(dataHeapField, 8);
            // If the task already owns a registered DataHeap binding (e.g. the boot
            // task or the GUI shell task whose DolDoc outlives this prompt session),
            // keep it bound to its own durable heap so task-owned allocations such
            // as Fs->cur_dir and shell CDocEntry tags survive session retirement.
            // Only bind an unbound task temporarily to the session heap.
            long boundHeap = data.taskHeapHandle(task);
            long taskHeap = boundHeap != 0 ? boundHeap : heap;
            DataHeap.TaskBinding taskBinding = boundHeap == 0 ? data.bindTask(task, heap) : null;
            long curDirField = task + KernelTypes.memberOffset("CTask", "cur_dir");
            long curDvField = task + KernelTypes.memberOffset("CTask", "cur_dv");
            long oldCurDir = data.load(curDirField, 8);
            long oldCurDv = data.load(curDvField, 8);
            byte[] oldCurDirText = null;
            if (oldCurDir != 0) {
                var text = new java.io.ByteArrayOutputStream();
                for (int i = 0; i < 4096; i++) {
                    int b = (int) data.load(oldCurDir + i, 1) & 0xff;
                    if (b == 0)
                        break;
                    text.write(b);
                }
                oldCurDirText = text.toByteArray();
            }
            if (oldDataHeap != taskHeap)
                data.store(dataHeapField, taskHeap, 8);
            var program = environment.linker();
            try (var scope = data.enter(heap); var strings = GuestStrings.enter(data);
                    var lexBlobs = strings.registerModule(lexer);
                    var guestBlobs = strings.registerModule(guest);
                    var platform = program.publish(new ProgramLinker.Definition("prompt.platform", Map.of(),
                            Map.of("input",
                                    new ProgramLinker.Import(
                                            "CmdLineGetStr", new ProgramLinker.CallType("J:J"), false),
                                    "output",
                                    new ProgramLinker.Import(
                                            "PutS", new ProgramLinker.CallType("J:J"), false),
                                    "clock",
                                    new ProgramLinker.Import(
                                            "__GetTicksHP", new ProgramLinker.CallType(":J"), false))))) {
                long bitmap = DataHeap.calloc(64, 0);
                try (var in = guest.getResourceAsStream("/prompt-bitmap.bin")) {
                    if (in == null)
                        throw new IllegalStateException("Missing original prompt whitespace bitmap");
                    byte[] bits = in.readAllBytes();
                    if (bits.length != 64)
                        throw new IllegalStateException("Invalid prompt whitespace bitmap");
                    MemorySegment.copy(
                            MemorySegment.ofArray(bits), 0, data.allocation(bitmap), 0, bits.length);
                }
                if (terminal != null)
                    terminal.registerStrings(strings);
                var session = new Session(data, guest, lexer, program, platform, bitmap, heap, continuous,
                        terminal, environment.registry());
                if (ACTIVE.get() != null)
                    throw new IllegalStateException("Prompt context is already active");
                // Projected HcrtKernel bodies read CHeapCtrl fields (such as
                // is_code_heap in MAllocIdent) from Fs->data_heap, which is a
                // DataHeap control block rather than a guest allocation.
                try (var reads = session.globalReads;
                        var heapControl = session.heap.publishScalars(session.heap.control(taskHeap));
                        var disk = promptDisk(session, environment)) {
                    ACTIVE.set(session);
                    LIVE.put(session.heap, session);
                    try {
                        if (continuous) {
                            long initial = (long) session.answer.invokeExact(7L);
                            if (initial == 0)
                                throw new IllegalStateException(
                                        "UserTaskCont requires its initialized task compiler queue");
                            method(guest, "UserTaskCont", void.class, 0).invokeExact();
                            if (!session.eof || session.cc != 0 || session.pending != null
                                    || session.pendingGlobal != null
                                    || initial != (long) session.answer.invokeExact(7L))
                                throw new IllegalStateException(
                                        "UserTaskCont did not restore its runtime scopes");
                            return new SessionResult(session.compiled, session.errors, session.last,
                                    session.definitions.size() + session.globals.size());
                        }
                        session.cc = LoopHost.initialize(lexer, guest, data, new byte[0]);
                        method(guest, "LoopBind", void.class, 1).invokeExact(session.cc);
                        bindDefinitions(session);
                        session.active.invokeExact(session.cc, 1L);
                        LoopHost.Lex(session.cc);
                        long result =
                                (long) method(guest, "ExeCmdLine", long.class, 1).invokeExact(session.cc);
                        if (session.compiled != 1 || session.pending != null || session.reads < 2)
                            throw new IllegalStateException(
                                    "Expected one compiled and retired prompt command");
                        return new SessionResult(1, 0, session.answer(result), 0);
                    } finally {
                        session.release();
                        if (session.compilerScope != null)
                            retireCompiler(session);
                        if (disk == null && session.stockVfsUsed)
                            GuestHostIO.restoreTaskDirectory();
                        retireApplications(session);
                        if (session.queue != null)
                            session.queue.close();
                        if (session.multiCore != null)
                            session.multiCore.close();
                        session.jobs.close();
                        for (var publication : session.code.reversed())
                            publication.close();
                        LIVE.remove(session.heap, session);
                        ACTIVE.remove();
                        LoopHost.clearCompiler();
                        if (oldDataHeap != taskHeap)
                            data.store(dataHeapField, oldDataHeap, 8);
                        if (taskBinding != null)
                            taskBinding.close();
                        // If Dir;/Cd replaced Fs->cur_dir via default-heap StrNew(s, NULL),
                        // that replacement lives in the ephemeral session heap about to be
                        // retired. Hand the task a durable copy on its own heap instead.
                        if (data.load(curDirField, 8) != oldCurDir) {
                            long restoredDir = 0;
                            if (oldCurDirText != null) {
                                long owner = boundHeap != 0 ? task : 0;
                                restoredDir = DataHeap.calloc(oldCurDirText.length + 1L, owner);
                                for (int i = 0; restoredDir != 0 && i < oldCurDirText.length; i++)
                                    data.store(restoredDir + i, oldCurDirText[i] & 0xffL, 1);
                            }
                            data.store(curDirField, restoredDir, 8);
                            data.store(curDvField, oldCurDv, 8);
                        }
                    }
                }
            } finally {
                if (taskBinding != null)
                    taskBinding.close();
                data.retireHeap(heap);
            }
        }
    }
}
