package aiwnios.runtime;

import java.lang.foreign.ValueLayout;
import java.nio.file.Files;
import java.nio.file.Path;

public final class LiveFloatMemoryOracle {
    private static double call(LoopHost.CompiledModule m, String fn, Object... values) throws Throwable {
        return (double) m.invokeTyped(fn, values);
    }

    private static void bits(double value) {
        System.out.printf("fmem %016x%n", Double.doubleToRawLongBits(value));
    }

    public static void main(String[] args) throws Throwable {
        var m = LoopHost.compile(Files.readAllBytes(Path.of(args[0])));
        try (var heap = new DataHeap(65536); var scope = heap.enter(heap.registerHeap())) {
            long array = DataHeap.calloc(32, 0);
            long record = DataHeap.calloc(25, 0);
            var view = heap.allocation(record);
            double nan = Double.longBitsToDouble(0x7ff8000000000442L);
            bits(call(m, "StoreFloat", array, 0L, -0.0));
            bits(call(m, "StoreFloat", array, 1L, nan));
            bits(call(m, "StoreFloat", array + 1, 2L, 5.75)); // unaligned pointer access
            bits(call(m, "AddFloat", array + 1, 2L, -3.25));
            bits(call(m, "PackedFloat", record, -0.0));
            bits(view.get(ValueLayout.JAVA_DOUBLE_UNALIGNED, 1));
            bits(view.get(ValueLayout.JAVA_DOUBLE_UNALIGNED, 17));
            if (view.get(ValueLayout.JAVA_BYTE, 0) != 91)
                throw new AssertionError("Wrong packed field offset");
            bits(call(m, "PackedFloat", record, 11.5));
            bits(call(m, "LocalFloat", nan, 0L));
            bits(call(m, "LocalFloat", nan, 1L));
            bits(call(m, "LocalFloat", nan, 2L));
            // The native baseline does not handle direct floating array
            // indexing. Assert its semantics separately on the JVM.
            if (Double.doubleToRawLongBits(call(m, "DirectFloats", record, nan, 0L)) != 0x7ff8000000000442L
                    || Double.doubleToRawLongBits(call(m, "DirectFloats", record, 7.0, 1L)) != Long.MIN_VALUE
                    || view.get(ValueLayout.JAVA_DOUBLE_UNALIGNED, 9) != 7.0)
                throw new AssertionError("Wrong result from direct F64 array indexing");
            // Full-width bounds, for both read/modify/write and a bare store.
            for (long p : new long[] {0, array + 25, array + 32}) {
                try {
                    call(m, "StoreFloat", p, 0L, 0.5);
                    throw new AssertionError("Invalid F64 store");
                } catch (IndexOutOfBoundsException expected) {
                }
                try {
                    call(m, "AddFloat", p, 0L, 1.5);
                    throw new AssertionError("Invalid F64 read");
                } catch (IndexOutOfBoundsException expected) {
                }
            }
            // Repeated failing frame accesses must retire their frames.
            for (int i = 0; i < 2048; i++) {
                try {
                    call(m, "LocalFloat", nan, 4L);
                    throw new AssertionError("Invalid F64 array index");
                } catch (IndexOutOfBoundsException expected) {
                }
            }
            if (!Double.isNaN(call(m, "LocalFloat", nan, 1L)))
                throw new AssertionError("Frame exception cleanup broke the next call");
        }
    }
}
