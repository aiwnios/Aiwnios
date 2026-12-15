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

    private HcrtMatrix() {
    }

    /** Only the matrix ABI is trusted. The mask selects complete 128-byte
     * matrices (not scalar coordinates, task handles, or F64 angles). */
    public static MethodHandle checked(String name, MethodHandle generated)
            throws ReflectiveOperationException {
        return generated;
    }

    private static long pointer(int bytes, long address) {
        // Argument filters validate only. Don't allocate a borrow and a
        // bounded FFM slice unless the caller will actually use them.
        if (address == 0)
            throw new IllegalArgumentException("Invalid HolyC matrix range");
        if (NativeMemory.frameBytesRemaining(address) < bytes
                && !DataHeap.currentOwner().containsRange(address, bytes))
            throw new IndexOutOfBoundsException("HolyC matrix exceeds owned guest storage");
        return address;
    }

    // Resolve the original generated class only when a matrix operation
    // needs it. Both the ABI size and the validated handle are immutable;
    // their argument filters still check the current owner on every call.
    private static final class Product {
        static final long DC_BYTES;
        static final MethodHandle MULTIPLY;

        static {
            try {
                String type = "HcrtMatrixProduct";
                DC_BYTES = (long) Class.forName(type).getMethod("MatrixDCBytes").invoke(null);
                MULTIPLY = method(type, "Mat4x4MulMat4x4Equ");
            } catch (ReflectiveOperationException failure) {
                throw new ExceptionInInitializerError(failure);
            }
        }
    }

    private static long dc(long address) {
        if (address != 0 && !DataHeap.currentOwner().containsRange(address, Product.DC_BYTES))
            throw new IndexOutOfBoundsException("HolyC CDC exceeds owned guest storage");
        return address;
    }

    public static long allocate(long bytes, long task) {
        if (bytes != MATRIX)
            throw new IllegalArgumentException("Wrong matrix allocation size");
        long address = DataHeap.malloc(bytes, task);
        if (address == 0)
            throw new OutOfMemoryError("HolyC matrix");
        return address;
    }

    // Null denotes an active statically emitted frame, whose bytes can only be
    // processed via NativeMemory's thread-bound borrow helpers.
    private static DataHeap.View span(long address, int bytes) {
        if (address == 0 || bytes < 1 || bytes > MATRIX)
            throw new IllegalArgumentException("Invalid HolyC matrix range");
        long stack = NativeMemory.frameBytesRemaining(address);
        if (stack >= bytes)
            return null;
        var view = DataHeap.currentOwner().viewRange(address, bytes);
        if (view == null)
            throw new IndexOutOfBoundsException("HolyC matrix exceeds owned guest storage");
        return view;
    }

    public static long set(long dst, long value, long size) {
        NativeMemory.setFast(dst, value, size);
        return dst;
    }

    public static long copy(long dst, long src, long size) {
        NativeMemory.copyFast(dst, src, size);
        return dst;
    }

    private static MethodHandle method(String owner, String name) throws ReflectiveOperationException {
        for (var m : Class.forName(owner).getDeclaredMethods())
            if (m.getName().equals(name))
                return checked(name, MethodHandles.publicLookup().unreflect(m));
        throw new NoSuchMethodException(name);
    }

    public static long product(long dst, long left, long right) throws Throwable {
        return (long) Product.MULTIPLY.invokeExact(dst, left, right);
    }

    static String verify() {
        long address = DataHeap.calloc(MATRIX + 3 * WORD, 0);
        var data = DataHeap.currentOwner().allocation(address);
        String p = "HcrtMatrixProduct", r = "HcrtMatrixRotation";
        try {
            var id = method(p, "Mat4x4IdentEqu");
            if ((long) id.invokeExact(address) != address
                    || (long) method(r, "Mat4x4RotX").invokeExact(address, Math.PI / 2) != address
                    || (long) method(r, "Mat4x4RotY").invokeExact(address, Math.PI / 4) != address
                    || (long) method(r, "Mat4x4RotZ").invokeExact(address, -Math.PI / 2) != address)
                throw new AssertionError("HolyC matrix aliases were not preserved");
            data.set(LONG, MATRIX, 0x500000000L);
            data.set(LONG, MATRIX + WORD, 0x400000000L);
            data.set(LONG, MATRIX + 2 * WORD, -0x300000000L);
            method(p, "Mat4x4MulXYZ")
                    .invokeExact(
                            address, address + MATRIX, address + MATRIX + WORD, address + MATRIX + 2 * WORD);
            return "boot-graphics-matrix " + data.get(LONG, 0) + " " + data.get(LONG, 5 * WORD) + " "
                    + data.get(LONG, 10 * WORD) + " " + data.get(LONG, MATRIX) + " "
                    + data.get(LONG, MATRIX + WORD) + " " + data.get(LONG, MATRIX + 2 * WORD);
        } catch (RuntimeException | Error failure) {
            throw failure;
        } catch (Throwable failure) {
            throw new IllegalStateException("HolyC matrix check failed", failure);
        } finally {
            DataHeap.free(address);
        }
    }
}
