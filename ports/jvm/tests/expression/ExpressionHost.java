package aiwnios.runtime;

import air.runtime.AirWordClass;
import java.lang.foreign.ValueLayout;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;

import static aiwnios.runtime.HolyCLexHost.method;

/** Differential host for trusted plain numeric expressions, not whole files. */
public final class ExpressionHost {
    private static DataHeap heap;
    private static long tokens, argcTable, scratchFree, asmName, staticCount;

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

    public static long Lex(long cc) throws Throwable {
        // The original CPrsStk has three unchecked 255-entry stacks.
        // Bound total input tokens before entering any larger live parser depth.
        if (++tokens > 96)
            throw new IllegalArgumentException("HolyC expression exceeds runtime token budget");
        return HolyCLexHost.Lex(cc);
    }

    public static void LexExcept(long cc, long message) {
        throw new IllegalArgumentException("HolyC parser rejected expression");
    }

    public static long unsupportedFormat(long format, long[] args) {
        throw new UnsupportedOperationException("Plain expression: variadic formatting");
    }

    private static long read(long value) {
        return heap.allocation(value).get(ValueLayout.JAVA_LONG, 0);
    }

    private static long alloc(long n) {
        return DataHeap.calloc(n, 0);
    }

    private static Class<?> load(byte[] bytes) {
        return new ClassLoader(ExpressionHost.class.getClassLoader()) {
            Class<?> loadBytes() {
                return defineClass(null, bytes, 0, bytes.length);
            }
        }.loadBytes();
    }

    public static void main(String[] args) throws Throwable {
        boolean compile = args.length == 2 && args[1].equals("--compile");
        if (args.length != 1 && !compile)
            throw new IllegalArgumentException(
                    "expected a file with one expression per line and optional --compile");
        Class<?> lexer = Class.forName("HolyCLex"), expr = Class.forName("HolyCExpression");
        var size = method(expr, "ExpressionSize", long.class, 1);
        var prs = method(expr, "PrsExpression", long.class, 4);
        var begin = method(expr, "FoldBegin", void.class, 1);
        var types = method(expr, "ExpressionTypes", void.class, 3);
        var valid = method(expr, "FoldArenaOK", long.class, 2);
        var eof = method(expr, "ExpressionEOF", long.class, 1);
        var count = method(expr, "ExpressionCount", long.class, 1);
        var opCode = method(expr, "ExpressionOpcode", long.class, 1);
        var node = method(expr, "ExpressionNode", long.class, 3);
        var evaluate = method(expr, "LexConstFold", long.class, 3);
        long clsSize = (long) size.invokeExact(0L), stkSize = (long) size.invokeExact(1L);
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
        try (var source = Files.newBufferedReader(Path.of(args[0]), StandardCharsets.ISO_8859_1)) {
            int id = 0;
            String line;
            while ((line = source.readLine()) != null) {
                if (line.length() > 512)
                    throw new IllegalArgumentException("HolyC expression exceeds input budget");
                try (var data = new DataHeap(32L << 20); var scope = data.enter(data.registerHeap());
                        var strings = GuestStrings.enter(data); var lexBlobs = strings.registerModule(lexer);
                        var exprBlobs = strings.registerModule(expr)) {
                    heap = data;
                    tokens = 0;
                    long cc = HolyCLexHost.prepare(lexer, data, line.getBytes(StandardCharsets.ISO_8859_1));
                    types.invokeExact(alloc(clsSize), alloc(clsSize), alloc(clsSize));
                    scratchFree = alloc(8);
                    asmName = alloc(64);
                    staticCount = alloc(8);
                    argcTable = alloc(stride * tableSize);
                    var table = data.allocation(argcTable);
                    for (int i = 0; i < counts.length; i++)
                        table.set(ValueLayout.JAVA_BYTE, stride * i + argcOffset, counts[i]);
                    begin.invokeExact(cc);
                    Lex(cc);
                    if ((long) prs.invokeExact(cc, 0L, 0L, alloc(stkSize)) == 0
                            || (long) eof.invokeExact(cc) == 0)
                        throw new IllegalArgumentException("Expected one complete HolyC expression");
                    long nodes = (long) count.invokeExact(cc);
                    if ((long) valid.invokeExact(cc, nodes) == 0)
                        throw new AssertionError("CIR list and execution order disagree");
                    if (compile) {
                        var air = CirWordLowering.expression(cc, nodes, opCode, node);
                        byte[] bytes = AirWordClass.emit("LiveHolyC" + id++, "run", 0, 0, air);
                        System.out.println(load(bytes).getMethod("run").invoke(null));
                        continue;
                    }
                    System.out.println("start " + id++);
                    for (long i = 1; i <= nodes; i++) {
                        long opcode = (long) node.invokeExact(cc, i, 0L),
                             bits = (long) node.invokeExact(cc, i, 1L);
                        System.out.println("node " + opcode + " " + bits + " 0");
                    }
                    long val = alloc(8), ty = alloc(8);
                    long folded = (long) evaluate.invokeExact(cc, val, ty);
                    System.out.println("result " + (folded != 0 ? 1 : 0) + " " + read(ty) + " " + read(val));
                } finally {
                    heap = null;
                    HolyCLexHost.clear();
                }
            }
        }
    }
}
