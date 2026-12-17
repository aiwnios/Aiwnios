package aiwnios.runtime;

import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Arrays;

/** Input is trusted CIR operation records, not HolyC source. */
public final class HolyCFoldHost {
    private static DataHeap heap;

    private static MethodHandle method(Class<?> cls, String name, Class<?> ret, int arity)
            throws ReflectiveOperationException {
        Class<?>[] params = new Class<?>[arity];
        Arrays.fill(params, long.class);
        return MethodHandles.publicLookup().findStatic(cls, name, MethodType.methodType(ret, params));
    }

    public static void free(long p) {
        DataHeap.free(p);
    }

    public static long copy(long dst, long src, long size) {
        if (size != 0)
            MemorySegment.copy(heap.allocationTail(src), 0, heap.allocationTail(dst), 0, size);
        return dst;
    }

    public static long fill(long dst, long b, long size) {
        if (size != 0)
            heap.allocationTail(dst).asSlice(0, size).fill((byte) b);
        return dst;
    }

    private static long read(long value) {
        return heap.allocation(value).get(ValueLayout.JAVA_LONG, 0);
    }

    public static void main(String[] args) throws Throwable {
        if (args.length != 1)
            throw new IllegalArgumentException("expected a CIR operation stream");
        Class<?> cls = Class.forName("CIRFold");
        MethodHandle size = method(cls, "FoldSize", long.class, 1),
                     stringOp = method(cls, "FoldStringOp", long.class, 0),
                     begin = method(cls, "FoldBegin", void.class, 1),
                     push = method(cls, "FoldPush", void.class, 6),
                     fold = method(cls, "LexConstFold", long.class, 3),
                     valid = method(cls, "FoldArenaOK", long.class, 2);
        long controlBytes = (long) size.invokeExact(0L), miscBytes = (long) size.invokeExact(1L);
        long strOpcode = (long) stringOp.invokeExact();
        try (var in = Files.newBufferedReader(Path.of(args[0]))) {
            String row;
            while ((row = in.readLine()) != null) {
                if (!row.matches("start [0-9]{1,6}"))
                    throw new IllegalArgumentException("expected start: " + row);
                try (var data = new DataHeap(32L << 20); var scope = data.enter(data.registerHeap())) {
                    heap = data;
                    long cc = DataHeap.calloc(controlBytes, 0);
                    long val = DataHeap.calloc(8, 0), type = DataHeap.calloc(8, 0);
                    long count = 0, lastStringLength = -1;
                    begin.invokeExact(cc);
                    while ((row = in.readLine()) != null && !row.equals("end")) {
                        if (++count > 4096)
                            throw new IllegalArgumentException("too many CIR operations");
                        String[] cols = row.split(" ");
                        if (cols.length < 4 || !cols[0].equals("node"))
                            throw new IllegalArgumentException("expected node record");
                        long op = Long.parseLong(cols[1]), bits = Long.parseLong(cols[2]);
                        int length = Integer.parseInt(cols[3]);
                        if (op < 0 || op > 65535 || length < 0 || length > 4096 || cols.length != 4 + length)
                            throw new IllegalArgumentException("invalid node record extent");
                        long str = 0, misc = 0;
                        if (op == strOpcode) {
                            if (bits != 0)
                                throw new IllegalArgumentException("string bits field must be zero");
                            str = DataHeap.calloc(length + 1L, 0);
                            misc = DataHeap.calloc(miscBytes, 0);
                            var src = data.allocation(str);
                            for (int i = 0; i < length; i++) {
                                int b = Integer.parseInt(cols[i + 4]);
                                if (b < 0 || b > 255)
                                    throw new IllegalArgumentException("invalid string byte");
                                src.set(ValueLayout.JAVA_BYTE, i, (byte) b);
                            }
                        } else if (length != 0)
                            throw new IllegalArgumentException("str data on non-string operation");
                        lastStringLength = op == strOpcode ? length : -1;
                        push.invokeExact(cc, op, bits, str, misc, (long) length);
                    }
                    if (row == null)
                        throw new IllegalArgumentException("unfinished CIR operation stream");
                    if ((long) valid.invokeExact(cc, count) == 0)
                        throw new AssertionError("CIR list and execution order disagree");
                    boolean ok = (long) fold.invokeExact(cc, val, type) != 0;
                    long result = read(val);
                    StringBuilder out = new StringBuilder("result ")
                                                .append(ok ? 1 : 0)
                                                .append(' ')
                                                .append(read(type))
                                                .append(' ');
                    if (ok && lastStringLength >= 0) {
                        out.append(lastStringLength);
                        // Caller-owned test heap validates the returned allocation.
                        var text = data.allocation(result).asSlice(0, lastStringLength + 1);
                        if (text.get(ValueLayout.JAVA_BYTE, lastStringLength) != 0)
                            throw new AssertionError("missing string terminator");
                        for (long i = 0; i < lastStringLength; i++)
                            out.append(' ').append(Byte.toUnsignedInt(text.get(ValueLayout.JAVA_BYTE, i)));
                    } else
                        out.append(result);
                    System.out.println(out);
                } finally {
                    heap = null;
                }
            }
        }
    }
}
