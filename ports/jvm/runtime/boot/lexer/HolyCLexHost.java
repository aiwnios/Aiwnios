package aiwnios.runtime;

import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.HashMap;
import java.util.Map;

/** Host for trusted, plain-source tokenization with the actual HolyC lexer.
 * One CLI session. No symbol table, document editor, filesystem includes or compiler runtime. */
public final class HolyCLexHost {
    private static final Map<String, Long> tables = new HashMap<>();
    private static DataHeap heap;
    private static MethodHandle lex;
    private static long scratchBytes;
    private static long cmpStorage, zeroStorage, lexCtStorage;

    static MethodHandle method(Class<?> cls, String name, Class<?> ret, int arity)
            throws ReflectiveOperationException {
        Class<?>[] params = new Class<?>[arity];
        java.util.Arrays.fill(params, long.class);
        return MethodHandles.publicLookup().findStatic(cls, name, MethodType.methodType(ret, params));
    }

    public static long cmp() {
        return cmpStorage;
    }

    public static long lex_zeros() {
        return zeroStorage;
    }

    public static long lex_ct() {
        return lexCtStorage;
    }

    public static long char_bmp_hex_numeric() {
        return tables.get("hex_numeric");
    }

    public static long char_bmp_dec_numeric() {
        return tables.get("dec_numeric");
    }

    public static long char_bmp_non_eol() {
        return tables.get("non_eol");
    }

    public static long char_bmp_non_eol_white_space() {
        return tables.get("non_eol_white_space");
    }

    public static long char_bmp_printable() {
        return tables.get("printable");
    }

    public static long char_bmp_alpha_numeric() {
        return tables.get("alpha_numeric");
    }

    public static void free(long p) {
        DataHeap.free(p);
    }

    public static long copy(long dst, long src, long size) {
        if (size != 0)
            MemorySegment.copy(heap.allocationTail(src), 0, heap.allocationTail(dst), 0, size);
        return dst;
    }

    public static double pow10(long exponent) {
        return Math.pow(10, exponent);
    }

    public static void error(long cc, long message) {
        throw new IllegalArgumentException("HolyC lexer error in source");
    }

    public static long Lex(long cc) throws Throwable {
        // Each (possibly recursive) call owns its scratch. No private AIR
        // frame pointer is borrowed by another method or registered as a handle.
        long scratch = DataHeap.calloc(scratchBytes + 1, 0);
        try {
            return (long) lex.invokeExact(cc, scratch, scratch + scratchBytes);
        } finally {
            DataHeap.free(scratch);
        }
    }

    private static long allocate(long bytes, java.util.List<Long> owned) {
        long value = DataHeap.calloc(bytes, 0);
        if (value == 0)
            throw new OutOfMemoryError("HolyC lexer state");
        if (owned != null)
            owned.add(value);
        return value;
    }

    private static long bytes(byte[] src, int pad, java.util.List<Long> owned) {
        long p = allocate(Math.addExact(src.length, pad), owned);
        MemorySegment.copy(MemorySegment.ofArray(src), 0, heap.allocation(p), 0, src.length);
        return p;
    }

    static long prepare(Class<?> cls, DataHeap data, byte[] source) throws Throwable {
        return prepare(cls, data, source, null);
    }

    /** Parse one external token buffer in a separate, explicitly rooted parser session. */
    static long prepare(Class<?> cls, DataHeap data, byte[] source, java.util.List<Long> owned)
            throws Throwable {
        if (source.length > 4 * 1024 * 1024)
            throw new IllegalArgumentException("source exceeds 4 MiB");
        lex = method(cls, "LexWithScratch", long.class, 3);
        MethodHandle size = method(cls, "LexSize", long.class, 1);
        heap = data;
        for (String name : new String[] {"alpha_numeric", "hex_numeric", "dec_numeric", "non_eol",
                     "non_eol_white_space", "printable"}) {
            try (var in = cls.getResourceAsStream("/lex-tables/" + name + ".bin")) {
                if (in == null)
                    throw new IllegalStateException("missing bitmap: " + name);
                byte[] bits = in.readAllBytes();
                if (bits.length != 64)
                    throw new IllegalArgumentException("bad bitmap: " + name);
                tables.put(name, bytes(bits, 0, owned));
            }
        }
        try (var in = cls.getResourceAsStream("/lex-tables/lex_ct.bin")) {
            if (in == null)
                throw new IllegalStateException("missing lex_ct table");
            byte[] ct = in.readAllBytes();
            if (ct.length != 256)
                throw new IllegalArgumentException("bad lex_ct table");
            lexCtStorage = bytes(ct, 0, owned);
        }
        long cc = allocate((long) size.invokeExact(0L), owned);
        long file = allocate((long) size.invokeExact(1L), owned);
        cmpStorage = allocate((long) size.invokeExact(2L), owned);
        scratchBytes = (long) size.invokeExact(3L);
        zeroStorage = allocate(4, owned);
        method(cls, "CmpFillTables", void.class, 0).invokeExact();
        method(cls, "LexPrepare", void.class, 4).invokeExact(cc, file, bytes(source, 1, owned), 0L);
        return cc;
    }

    /** Publish the real operator tables to guest code, independently of
     * per-command compiler class records. The caller owns the selected heap. */
    static long publishOperatorTables(Class<?> cls) throws Throwable {
        long prior = cmpStorage;
        var size = method(cls, "LexSize", long.class, 1);
        cmpStorage = allocate((long) size.invokeExact(2L), null);
        try {
            method(cls, "CmpFillTables", void.class, 0).invokeExact();
            return cmpStorage;
        } finally {
            cmpStorage = prior;
        }
    }

    /** New source frame and compiler control, sharing the live lexer tables. */
    static long nested(Class<?> cls, byte[] source) throws Throwable {
        if (heap == null || DataHeap.currentOwner() != heap)
            throw new IllegalStateException("A nested HolyC source needs the active compiler");
        var size = method(cls, "LexSize", long.class, 1);
        long cc = allocate((long) size.invokeExact(0L), null);
        long file = allocate((long) size.invokeExact(1L), null);
        method(cls, "LexPrepare", void.class, 4).invokeExact(cc, file, bytes(source, 1, null), 0L);
        return cc;
    }

    /** Preserve a different lexer consumer while one bounded tag is parsed synchronously. */
    static AutoCloseable suspend() {
        var oldTables = Map.copyOf(tables);
        var oldHeap = heap;
        var oldLex = lex;
        long oldScratch = scratchBytes, oldCmp = cmpStorage, oldZero = zeroStorage, oldLexCt = lexCtStorage;
        clear();
        return () -> {
            clear();
            tables.putAll(oldTables);
            heap = oldHeap;
            lex = oldLex;
            scratchBytes = oldScratch;
            cmpStorage = oldCmp;
            zeroStorage = oldZero;
            lexCtStorage = oldLexCt;
        };
    }

    static void clear() {
        heap = null;
        lex = null;
        tables.clear();
        scratchBytes = cmpStorage = zeroStorage = lexCtStorage = 0;
    }

    public static void main(String[] args) throws Throwable {
        if (args.length != 1)
            throw new IllegalArgumentException("expected a HolyC source file");
        byte[] source = Files.readAllBytes(Path.of(args[0]));
        Class<?> cls = Class.forName("HolyCLex");
        MethodHandle value = method(cls, "LexValue", long.class, 1),
                     len = method(cls, "LexLength", long.class, 1),
                     text = method(cls, "LexText", long.class, 1),
                     line = method(cls, "LexLine", long.class, 1);
        try (var data = new DataHeap(32L << 20); var scope = data.enter(data.registerHeap());
                var strings = GuestStrings.enter(data); var module = strings.registerModule(cls)) {
            long cc = prepare(cls, data, source);
            long token;
            do {
                token = Lex(cc);
                long count = (long) len.invokeExact(cc);
                StringBuilder row = new StringBuilder("token ")
                                            .append(token)
                                            .append(' ')
                                            .append((long) line.invokeExact(cc))
                                            .append(' ')
                                            .append((long) value.invokeExact(cc))
                                            .append(' ')
                                            .append(count);
                if (count > 0) {
                    var str = data.allocation((long) text.invokeExact(cc)).asSlice(0, count);
                    for (long i = 0; i < count; i++)
                        row.append(' ').append(Byte.toUnsignedInt(str.get(ValueLayout.JAVA_BYTE, i)));
                }
                System.out.println(row);
            } while (token != 0);
        } finally {
            clear();
        }
    }
}
