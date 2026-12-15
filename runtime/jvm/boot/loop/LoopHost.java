package aiwnios.runtime;

import air.runtime.AirWordClass;
import air.runtime.AirWordClass.Type;
import static air.runtime.AirWordClass.Type.*;
import java.io.BufferedReader;
import java.io.InputStreamReader;
import java.lang.foreign.ValueLayout;
import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.lang.constant.ClassDesc;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.Map;
import java.util.List;
import java.util.concurrent.atomic.AtomicLong;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;

import static aiwnios.runtime.HolyCLexHost.method;

/** Compile and load trusted HolyC integer, floating-point, and pointer modules. */
public final class LoopHost {
    private static DataHeap heap;
    private static final long DEFAULT_TOKEN_LIMIT = 512, FILE_TOKEN_LIMIT = 32768;
    private static long tokens, tokenLimit = DEFAULT_TOKEN_LIMIT, argcTable, scratchFree, asmName,
                                staticCount;

    static final class TokenBudget extends IllegalArgumentException {
        TokenBudget() {
            super("HolyC source exceeds the compiler token budget");
        }
    }

    public static long fill(long dst, long ch, long n) {
        if (n != 0)
            heap.allocationTail(dst).asSlice(0, n).fill((byte) ch);
        return dst;
    }

    public static long intermediate_code_table() {
        return argcTable;
    }

    public static long prs_stk_free() {
        return scratchFree;
    }

    public static long aiwn_asm_sym_name() {
        return asmName;
    }

    public static long aiwn_static_cnt() {
        return staticCount;
    }

    static void resetTokenBudget() {
        tokens = 0;
        tokenLimit = DEFAULT_TOKEN_LIMIT;
    }

    static void mountedSourceBudget(long bytes) {
        tokenLimit = Math.min(FILE_TOKEN_LIMIT, DEFAULT_TOKEN_LIMIT + 2 * bytes);
    }

    public static long Lex(long cc) throws Throwable {
        // A total token budget is separate from the bounded guest expression
        // stacks, include depth, and recursive statement depth.
        if (++tokens > tokenLimit)
            throw new TokenBudget();
        return HolyCLexHost.Lex(cc);
    }

    public static void LexExcept(long cc, long message) {
        throw new IllegalArgumentException("HolyC parser rejected source");
    }

    public static long unsupportedFormat(long format, long[] args) {
        throw new UnsupportedOperationException("Plain function: variadic formatting");
    }

    private static long alloc(long n) {
        return DataHeap.calloc(n, 0);
    }

    public static long cloneAllocation(long address, long task) {
        long size = heap.allocation(address).byteSize();
        long next = DataHeap.malloc(size, task);
        return HolyCLexHost.copy(next, address, size);
    }

    public static void sourceLink(long cc, long h, long offset) {
        // Source records are not published by this bounded compiler host.
    }

    public static void unsupportedBytes(long cc, long offset, long[] args) {
        throw new UnsupportedOperationException("Native static assembly bytes");
    }

    public static void unsupportedWarning(long fmt, long[] args) {
        throw new UnsupportedOperationException("Native warning formatter");
    }

    private static java.lang.invoke.MethodHandle memberFind, hashFind, hashAdd, prsClassNew, memberLstNew,
            memberAdd;

    public static long MemberFind(long a, long b) throws Throwable {
        return (long) memberFind.invokeExact(a, b);
    }

    public static long HashFind(long a, long b, long c, long d) throws Throwable {
        return (long) hashFind.invokeExact(a, b, c, d);
    }

    public static void HashAdd(long value, long table) throws Throwable {
        hashAdd.invokeExact(value, table);
    }

    public static long PrsClassNew() throws Throwable {
        return (long) prsClassNew.invokeExact();
    }

    public static long MemberLstNew(long register) throws Throwable {
        return (long) memberLstNew.invokeExact(register);
    }

    public static void MemberAdd(long cc, long mem, long cls, long mode) throws Throwable {
        memberAdd.invokeExact(cc, mem, cls, mode);
    }

    public static long length(long a) {
        var str = heap.allocationTail(a);
        for (long i = 0; i < str.byteSize(); i++)
            if (str.get(ValueLayout.JAVA_BYTE, i) == 0)
                return i;
        throw new IllegalArgumentException("Unterminated source string");
    }

    public static long compare(long a, long b) {
        var left = heap.allocationTail(a);
        var right = heap.allocationTail(b);
        long limit = Math.min(left.byteSize(), right.byteSize());
        for (long i = 0; i < limit; i++) {
            int x = Byte.toUnsignedInt(left.get(ValueLayout.JAVA_BYTE, i));
            int y = Byte.toUnsignedInt(right.get(ValueLayout.JAVA_BYTE, i));
            if (x != y || x == 0)
                return x - y;
        }
        throw new IllegalArgumentException("Unterminated source string");
    }

    private static Class<?> javaType(Type t) {
        return t == F64 ? double.class : long.class;
    }

    private static MethodType methodType(Type result, List<Type> parameters) {
        return MethodType.methodType(javaType(result), parameters.stream().map(LoopHost::javaType).toList());
    }

    public record Export(String name, List<Type> parameters, Type result) {
        public Export {
            parameters = List.copyOf(parameters);
        }

        public int arity() {
            return parameters.size();
        }

        public MethodType methodType() {
            return LoopHost.methodType(result, parameters);
        }
    }

    /** A loaded class and its method signatures; scalar-only calls need no guest heap;
     * pointer accesses require a live caller DataHeap scope. */
    public static final class CompiledModule {
        private final Class<?> type;
        private final byte[] bytes;
        private final List<Export> exports;

        private CompiledModule(Class<?> type, byte[] bytes, List<Export> exports) {
            this.type = type;
            this.bytes = bytes;
            this.exports = List.copyOf(exports);
        }

        public Class<?> type() {
            return type;
        }

        public byte[] classBytes() {
            return bytes.clone();
        }

        public List<Export> exports() {
            return exports;
        }

        /** Publish the verified class's exact symbols in an existing runtime. */
        public ProgramLinker.Publication publish(ProgramLinker program, String module)
                throws ReflectiveOperationException {
            var definitions = new LinkedHashMap<String, ProgramLinker.Export>();
            for (var export : exports) {
                var handle =
                        MethodHandles.publicLookup().findStatic(type, export.name(), export.methodType());
                var descriptor = export.methodType().descriptorString();
                int sep = descriptor.indexOf(')');
                definitions.put(export.name(),
                        new ProgramLinker.Code(
                                handle, descriptor.substring(1, sep) + ":" + descriptor.substring(sep + 1)));
            }
            return program.publish(new ProgramLinker.Definition(module, definitions, Map.of()));
        }

        /** Convenience for standalone users that do not already own a runtime. */
        public RegisteredModule registerManaged() throws ReflectiveOperationException {
            var namespace = new ProgramLinker();
            boolean success = false;
            try {
                var registered = new RegisteredModule(namespace, publish(namespace, type.getName()));
                success = true;
                return registered;
            } finally {
                if (!success)
                namespace.close();
            }
        }

        public Export export(String name) {
            return exports.stream()
                    .filter(e -> e.name().equals(name))
                    .findFirst()
                    .orElseThrow(() -> new IllegalArgumentException("Function not found: " + name));
        }

        public MethodHandle exportHandle(String name) throws ReflectiveOperationException {
            return MethodHandles.publicLookup().findStatic(type, name, export(name).methodType());
        }

        public Object invokeTyped(String name, Object... values) throws Throwable {
            Export e = export(name);
            if (values.length != e.arity())
                throw new IllegalArgumentException(name + " expects " + e.arity() + " arguments");
            for (int i = 0; i < values.length; i++) {
                boolean exact = e.parameters().get(i) == F64 ? values[i] instanceof Double
                                                             : values[i] instanceof Long;
                if (!exact)
                    throw new IllegalArgumentException("Incorrect argument type " + i + " for " + name);
            }
            return exportHandle(name).invokeWithArguments(values);
        }

        public long invoke(String name, long... values) throws Throwable {
            Export e = export(name);
            if (e.result() != I64 || e.parameters().stream().anyMatch(t -> t != I64))
                throw new IllegalArgumentException("Use invokeTyped for mixed HolyC signatures");
            return (long) invokeTyped(name, java.util.Arrays.stream(values).boxed().toArray());
        }
    }

    /** Lifetime of a private managed late link. Returned numbers are not addresses. */
    public static final class RegisteredModule implements AutoCloseable {
        private final ProgramLinker program;
        private final ProgramLinker.Publication module;

        private RegisteredModule(ProgramLinker program, ProgramLinker.Publication module) {
            this.program = program;
            this.module = module;
        }

        public long handle(String name) {
            return module.exportToken(name);
        }

        @Override
        public void close() {
            program.close();
        }
    }

    private static final AtomicLong NEXT_CLASS = new AtomicLong();

    static long initialize(Class<?> lexer, Class<?> expr, DataHeap data, byte[] source) throws Throwable {
        memberFind = method(expr, "MemberFind", long.class, 2);
        hashFind = method(expr, "HashFind", long.class, 4);
        hashAdd = method(expr, "HashAdd", void.class, 2);
        prsClassNew = method(expr, "PrsClassNew", long.class, 0);
        memberLstNew = method(expr, "MemberLstNew", long.class, 1);
        memberAdd = method(expr, "MemberAdd", void.class, 4);
        var size = method(expr, "ExpressionSize", long.class, 1);
        var types = method(expr, "ExpressionTypes", void.class, 3);
        long clsSize = (long) size.invokeExact(0L);
        long stride = (long) size.invokeExact(2L), tableSize = (long) size.invokeExact(3L);
        long argcOffset = (long) size.invokeExact(4L);
        byte[] counts;
        try (var stream = expr.getResourceAsStream("/expression-argc.bin")) {
            if (stream == null)
                throw new IllegalStateException("missing compiler operator metadata");
            counts = stream.readAllBytes();
        }
        if (counts.length != tableSize)
            throw new IllegalStateException("compiler operator metadata extent mismatch");
        heap = data;
        resetTokenBudget();
        long cc = HolyCLexHost.prepare(lexer, data, source);
        types.invokeExact(alloc(clsSize), alloc(clsSize), alloc(clsSize));
        scratchFree = alloc(8);
        asmName = alloc(64);
        staticCount = alloc(8);
        argcTable = alloc(stride * tableSize);
        var table = data.allocation(argcTable);
        for (int i = 0; i < counts.length; i++)
            table.set(ValueLayout.JAVA_BYTE, stride * i + argcOffset, counts[i]);
        return cc;
    }

    static void clearCompiler() {
        heap = null;
        memberFind = hashFind = hashAdd = prsClassNew = memberLstNew = memberAdd = null;
        argcTable = scratchFree = asmName = staticCount = 0;
        HolyCLexHost.clear();
    }

    /** Compile one complete trusted .HC module in the running JVM. */
    public static synchronized CompiledModule compile(byte[] source) throws Throwable {
        return compile(source, Map.of());
    }

    /** Bind only explicitly declared HolyC externs to supplied Java or guest
     * MethodHandles. Handles must have the exact typed ABI; no adaptation or
     * fallback to native lookup. The generated hidden class owns the bindings. */
    public static synchronized CompiledModule compile(byte[] source, Map<String, MethodHandle> imports)
            throws Throwable {
        imports = Map.copyOf(imports);
        if (source.length > 4096)
            throw new IllegalArgumentException("HolyC module exceeds input budget");
        source = source.clone();
        for (byte b : source)
            if (b == 0)
                throw new IllegalArgumentException("NUL in HolyC source");
        Class<?> lexer = Class.forName("HolyCLex"), expr = Class.forName("HolyCLoop");
        var bind = method(expr, "LoopBind", void.class, 1);
        var parse = method(expr, "LoopFunction", long.class, 3);
        var signature = method(expr, "LoopSignature", long.class, 2);
        var variable = method(expr, "LoopVariable", long.class, 2);
        var inspect = method(expr, "LoopData", long.class, 3);
        var opcode = method(expr, "LoopOpcode", long.class, 1);
        var valid = method(expr, "FoldArenaOK", long.class, 2);
        var count = method(expr, "ExpressionCount", long.class, 1);
        var opCode = method(expr, "ExpressionOpcode", long.class, 1);
        var node = method(expr, "ExpressionNode", long.class, 3);
        var functions = new ArrayList<AirWordClass.Function>();
        var bindings = new ArrayList<MethodHandle>();
        var importSlots = new ArrayList<Integer>();
        var exports = new ArrayList<Export>();
        try (var data = new DataHeap(32L << 20); var scope = data.enter(data.registerHeap());
                var strings = GuestStrings.enter(data); var lexBlobs = strings.registerModule(lexer);
                var exprBlobs = strings.registerModule(expr)) {
            long cc = initialize(lexer, expr, data, source);
            bind.invokeExact(cc);
            long flag = alloc(8);
            for (long slot = 0;; slot++) {
                long name = (long) parse.invokeExact(cc, slot, flag);
                if (name == 0)
                    break;
                if (slot >= 24)
                    throw new IllegalArgumentException("Too many module functions");
                String symbol = data.allocation(name).getString(0);
                int nargs = Math.toIntExact((long) signature.invokeExact(cc, 0L));
                Type result = (long) signature.invokeExact(cc, 2L) != 0 ? F64 : I64;
                long floatTag = (long) signature.invokeExact(cc, 3L);
                long nvars = (long) signature.invokeExact(cc, 1L);
                if (nvars < nargs || nvars > 64)
                    throw new IllegalArgumentException("Bad source locals");
                var locals = new ArrayList<Long>();
                var types = new ArrayList<Type>();
                for (long i = 0; i < nvars; i++) {
                    long id = (long) variable.invokeExact(cc, i);
                    locals.add(id);
                    types.add((-id & 15) == floatTag ? F64 : I64);
                }
                List<Type> arguments = types.subList(0, nargs);
                if (data.allocation(flag).get(ValueLayout.JAVA_LONG, 0) != 0) {
                    var handle = imports.get(symbol);
                    if (handle == null || !handle.type().equals(methodType(result, arguments)))
                        throw new IllegalArgumentException("Unbound or incompatible HolyC extern: " + symbol);
                    bindings.add(handle);
                    importSlots.add(Math.toIntExact(slot));
                    functions.add(new AirWordClass.Function(
                            symbol, nargs, 0, List.of(), List.of(), result, arguments, List.of()));
                    continue;
                }
                exports.add(new Export(symbol, arguments, result));
                long nodes = (long) count.invokeExact(cc);
                if ((long) valid.invokeExact(cc, nodes) == 0)
                    throw new AssertionError("CIR list and execution order disagree");
                int frameBytes = Math.toIntExact((long) signature.invokeExact(cc, 4L));
                functions.add(CirLoopLowering.lower(symbol, nargs, locals, types, result, cc, nodes, opCode,
                        node, opcode, inspect, frameBytes));
            }
        } finally {
            clearCompiler();
        }
        if (imports.size() != bindings.size())
            throw new IllegalArgumentException("Undeclared HolyC import binding");
        if (exports.isEmpty())
            throw new IllegalArgumentException("No function definitions in HolyC module");
        String name = "LiveHolyC" + NEXT_CLASS.getAndIncrement();
        var generated = emit(name, functions, importSlots, bindings, false);
        return new CompiledModule(generated.type(), generated.bytes(), exports);
    }

    record Generated(Class<?> type, byte[] bytes) {}

    /** Bind Aiwnios's exception services using the generic AIR method slots. */
    static Generated emit(String name, List<AirWordClass.Function> input, List<Integer> imported,
            List<MethodHandle> handles, boolean hidden) throws Throwable {
        return emit(name, input, imported, handles, List.of(), hidden);
    }

    static Generated emit(String name, List<AirWordClass.Function> input, List<Integer> imported,
            List<MethodHandle> handles, List<DataHeap.GlobalReads.Reader> readers, boolean hidden)
            throws ReflectiveOperationException {
        if (imported.size() != handles.size())
            throw new IllegalArgumentException("Expected one handle per AIR import");
        ClassDesc memory = LiveDataMemory.class.describeConstable().orElseThrow();
        var functions = new ArrayList<>(input);
        var importSlots = new ArrayList<>(imported);
        var bindings = new ArrayList<>(handles);
        String[] names = {"raise", "put", "end"};
        int[] arities = {2, 1, 0};
        int[] slots = {-1, -1, -1};
        for (int i = 0; i < input.size(); i++) {
            var f = input.get(i);
            var calls = new ArrayList<AirWordClass.Call>();
            boolean changed = false;
            for (var call : f.calls()) {
                int target = call.target();
                if (target >= CirLoopLowering.ANY_BUILTIN) {
                    int builtin = target - CirLoopLowering.ANY_BUILTIN;
                    if (builtin >= slots.length)
                        throw new IllegalArgumentException("Invalid guest exception service");
                    if (slots[builtin] < 0) {
                        slots[builtin] = functions.size();
                        importSlots.add(slots[builtin]);
                        bindings.add(
                                method(GuestExceptions.class, names[builtin], long.class, arities[builtin]));
                        functions.add(new AirWordClass.Function(
                                "$" + names[builtin], arities[builtin], 0, List.of(), List.of()));
                    }
                    target = slots[builtin];
                    changed = true;
                }
                calls.add(new AirWordClass.Call(target, call.args()));
            }
            if (changed)
                functions.set(i,
                        new AirWordClass.Function(f.name(), f.argc(), f.variables(), f.blocks(), calls,
                                f.result(), f.arguments(), f.locals(), f.exceptions()));
        }
        byte[] bytes;
        Class<?> compiled;
        if (bindings.isEmpty() && readers.isEmpty() && !hidden) {
            bytes = AirWordClass.emitModule(name, functions, memory);
            compiled = new ClassLoader() {
                Class<?> loadBytes() {
                    return defineClass(null, bytes, 0, bytes.length);
                }
            }.loadBytes();
        } else {
            var owner = ClassDesc.of(LoopHost.class.getPackageName(), name);
            var readerType = DataHeap.GlobalReads.Reader.class.describeConstable().orElseThrow();
            bytes = AirWordClass.emitModule(owner, functions, memory, importSlots, readerType, readers.size());
            var classData = new ArrayList<Object>(bindings);
            classData.addAll(readers);
            compiled = MethodHandles.lookup()
                               .defineHiddenClassWithClassData(bytes, List.copyOf(classData), true)
                               .lookupClass();
        }
        return new Generated(compiled, bytes);
    }

    public static void main(String[] args) throws Throwable {
        boolean server = args.length == 1 && args[0].equals("--stdin");
        if (args.length == 0)
            throw new IllegalArgumentException("expected .HC source files or --stdin");
        var requests = new BufferedReader(new InputStreamReader(System.in, StandardCharsets.UTF_8));
        if (server) {
            System.out.println("jvm-compiler-ready");
            System.out.flush();
        }
        for (int i = 0;; i++) {
            String file = server ? requests.readLine() : i < args.length ? args[i] : null;
            if (file == null)
                break;
            byte[] source;
            try (var in = Files.newInputStream(Path.of(file))) {
                source = in.readNBytes(4097);
            }
            CompiledModule module = compile(source);
            for (var export : module.exports()) {
                for (long n : new long[] {-5, 0, 6, 7, 8, 10, 12, 100, 999}) {
                    Object[] actual = new Object[export.arity()];
                    for (int j = 0; j < actual.length; j++) {
                        long v = n + j * 2L;
                        actual[j] = export.parameters().get(j) == F64 ? (Object) (double) v : (Object) v;
                    }
                    System.out.println("loop " + export.name() + " " + n + " "
                            + module.invokeTyped(export.name(), actual));
                }
            }
        }
    }
}
