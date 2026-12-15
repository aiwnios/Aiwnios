package aiwnios.runtime;

import air.runtime.NativeMemory;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.util.Arrays;

/** Exact matrix ABI for the original generated HolyC functions. A borrowed
 * private frame is usable only for the duration of the synchronous call. */
public final class HcrtMatrix {
    private static final int WORD = Long.BYTES, MATRIX = 16 * WORD;
    private static final ValueLayout.OfLong LONG = ValueLayout.JAVA_LONG_UNALIGNED;

    private HcrtMatrix() {}

    /** Only the matrix ABI is trusted. The mask selects complete 128-byte
     * matrices (not scalar coordinates, task handles, or F64 angles). */
    public static MethodHandle checked(String name, MethodHandle generated) throws ReflectiveOperationException {
        var lookup = MethodHandles.lookup();
        int mask = switch (name) {
            case "Mat4x4IdentNew" -> 0;
            case "Mat4x4MulMat4x4Equ" -> 7;
            case "Mat4x4Equ", "Mat4x4MulMat4x4New" -> 3;
            case "DCMat4x4Set" -> 2;
            case "Mat4x4IdentEqu", "Mat4x4NormSqr65536", "Mat4x4MulXYZ", "Mat4x4New",
                 "Mat4x4RotX", "Mat4x4RotY", "Mat4x4RotZ", "Mat4x4Scale",
                 "Mat4x4TranslationEqu", "Mat4x4TranslationAdd" -> 1;
            default -> throw new IllegalArgumentException("Unrecognised matrix ABI: " + name);
        };
        var check = lookup.findStatic(HcrtMatrix.class, "pointer", MethodType.methodType(long.class, int.class, long.class));
        for (int i = 0; i < generated.type().parameterCount(); i++) {
            int bytes = (mask & (1 << i)) != 0 ? MATRIX : name.equals("Mat4x4MulXYZ") ? WORD : 0;
            if (bytes != 0)
                generated = MethodHandles.filterArguments(generated, i, MethodHandles.insertArguments(check, 0, bytes));
        }
        if (name.equals("DCMat4x4Set"))
            generated = MethodHandles.filterArguments(generated, 0,
                lookup.findStatic(HcrtMatrix.class, "dc", MethodType.methodType(long.class, long.class)));
        return generated;
    }

    private static long pointer(int bytes, long address) {
        // Argument filters validate only. Don't allocate a borrow and a
        // bounded FFM slice unless the caller will actually use them.
        if (address == 0) throw new IllegalArgumentException("Invalid HolyC matrix range");
        if (NativeMemory.frameBytesRemaining(address) < bytes &&
                !DataHeap.currentOwner().containsRange(address, bytes))
            throw new IndexOutOfBoundsException("HolyC matrix exceeds owned guest storage");
        return address;
    }

    private static long dc(long address) throws ReflectiveOperationException {
        if (address != 0) {
            long bytes = (long) Class.forName("HcrtMatrixProduct").getMethod("MatrixDCBytes").invoke(null);
            if (!DataHeap.currentOwner().containsRange(address, bytes))
                throw new IndexOutOfBoundsException("HolyC CDC exceeds owned guest storage");
        }
        return address;
    }

    public static long allocate(long bytes, long task) {
        if (bytes != MATRIX) throw new IllegalArgumentException("Wrong matrix allocation size");
        long address = DataHeap.malloc(bytes, task);
        if (address == 0) throw new OutOfMemoryError("HolyC matrix");
        return address;
    }

    // Null denotes an active statically emitted frame, whose bytes can only be
    // processed via NativeMemory's thread-bound borrow helpers.
    private static DataHeap.View span(long address, int bytes) {
        if (address == 0 || bytes < 1 || bytes > MATRIX)
            throw new IllegalArgumentException("Invalid HolyC matrix range");
        long stack = NativeMemory.frameBytesRemaining(address);
        if (stack >= bytes) return null;
        var view = DataHeap.currentOwner().viewRange(address, bytes);
        if (view == null)
            throw new IndexOutOfBoundsException("HolyC matrix exceeds owned guest storage");
        return view;
    }

    public static long set(long dst, long value, long size) {
        int count = Math.toIntExact(size);
        var target = span(dst, count);
        if (target != null) target.fill((byte)value);
        else {
            var source = new byte[count];
            Arrays.fill(source, (byte)value);
            NativeMemory.writeFrame(dst, source, count);
        }
        return dst;
    }

    public static long copy(long dst, long src, long size) {
        int count = Math.toIntExact(size);
        var target = span(dst, count);
        var source = span(src, count);
        if (target != null && source != null) DataHeap.View.copy(source, 0, target, 0, count);
        else {
            var data = source == null ? NativeMemory.readFrame(src, count) : source.toArray(ValueLayout.JAVA_BYTE);
            if (target == null) NativeMemory.writeFrame(dst, data, count);
            else DataHeap.View.copy(MemorySegment.ofArray(data), 0, target, 0, count);
        }
        return dst;
    }

    private static MethodHandle method(String owner, String name) throws ReflectiveOperationException {
        for (var m : Class.forName(owner).getDeclaredMethods())
            if (m.getName().equals(name)) return checked(name, MethodHandles.publicLookup().unreflect(m));
        throw new NoSuchMethodException(name);
    }

    public static long product(long dst, long left, long right) throws Throwable {
        return (long) method("HcrtMatrixProduct", "Mat4x4MulMat4x4Equ").invokeExact(dst, left, right);
    }

    static String verify() {
        long address = DataHeap.calloc(MATRIX + 3 * WORD, 0);
        var data = DataHeap.currentOwner().allocation(address);
        String p = "HcrtMatrixProduct", r = "HcrtMatrixRotation";
        try {
            var id = method(p, "Mat4x4IdentEqu");
            if ((long) id.invokeExact(address) != address ||
                (long) method(r, "Mat4x4RotX").invokeExact(address, Math.PI / 2) != address ||
                (long) method(r, "Mat4x4RotY").invokeExact(address, Math.PI / 4) != address ||
                (long) method(r, "Mat4x4RotZ").invokeExact(address, -Math.PI / 2) != address)
                throw new AssertionError("HolyC matrix aliases were not preserved");
            data.set(LONG, MATRIX, 0x500000000L);
            data.set(LONG, MATRIX + WORD, 0x400000000L);
            data.set(LONG, MATRIX + 2 * WORD, -0x300000000L);
            method(p, "Mat4x4MulXYZ").invokeExact(address, address + MATRIX, address + MATRIX + WORD, address + MATRIX + 2 * WORD);
            try {
                long unexpected = (long) id.invokeExact(address + MATRIX);
                throw new AssertionError("Truncated HolyC matrix accepted at " + unexpected);
            } catch (IndexOutOfBoundsException expected) {}
            return "boot-graphics-matrix " + data.get(LONG, 0) + " " + data.get(LONG, 5 * WORD) + " " +
                   data.get(LONG, 10 * WORD) + " " + data.get(LONG, MATRIX) + " " +
                   data.get(LONG, MATRIX + WORD) + " " + data.get(LONG, MATRIX + 2 * WORD);
        } catch (RuntimeException | Error failure) {
            throw failure;
        } catch (Throwable failure) {
            throw new IllegalStateException("HolyC matrix check failed", failure);
        } finally {
            DataHeap.free(address);
        }
    }
}
