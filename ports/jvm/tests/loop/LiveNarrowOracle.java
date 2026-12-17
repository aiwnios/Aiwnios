package aiwnios.runtime;

import java.nio.file.Files;
import java.nio.file.Path;

public final class LiveNarrowOracle {
    private static void out(LoopHost.CompiledModule m, String name, long... values) throws Throwable {
        System.out.printf("narrow %d%n", m.invoke(name, values));
    }

    public static void main(String[] args) throws Throwable {
        var m = LoopHost.compile(Files.readAllBytes(Path.of(args[0])));
        var casts = LoopHost.compile(Files.readAllBytes(Path.of(args[1])));
        String[] widths = {"I8", "U8", "I16", "U16", "I32", "U32"};
        long[] top = {127, 255, 32767, 65535, 2147483647L, 4294967295L};
        for (int i = 0; i < widths.length; i++) {
            out(m, "Bump" + widths[i], top[i]);
            out(m, "Bump" + widths[i], -2L);
        }
        out(m, "PromoteThenAdd", 127, 2);
        out(m, "PromoteThenAdd", 511, 255);
        out(m, "CarrierReturn", 510);
        out(m, "BoolWord", 510);
        out(m, "BoolWord", -1);
        out(m, "UnsignedOps", -1, 3);
        out(m, "UnsignedOps", -1, -1);
        out(m, "BoolShift", -3);
        out(casts, "CastParts", 510);
        out(casts, "CastParts", -2);
        out(casts, "PutLow", 0x1122334455667788L, 0xfedcL);
        for (double v : new double[] {-3.9, 257.9, Double.POSITIVE_INFINITY})
            System.out.printf("narrow %d%n", casts.invokeTyped("UByteFromFloat", v));
        System.out.printf("narrow %d%n", casts.invokeTyped("IByteFromFloat", -3.9));
        for (double v : new double[] {Double.POSITIVE_INFINITY, Double.NaN, -1.0})
            System.out.printf("narrow %d%n", casts.invokeTyped("WideFromFloat", v));
        for (String fn : new String[] {"BoolToFloat", "LargeNarrowFloat"})
            System.out.printf("narrow %d%n", Double.doubleToRawLongBits((double) casts.invokeTyped(fn, -1L)));
        try (var heap = new DataHeap(65536); var scope = heap.enter(heap.registerHeap())) {
            long base = DataHeap.calloc(32, 0);
            for (String w : widths) {
                out(m, "Store" + w, base + 1, 0xdeadff01feL);
                out(m, "Store" + w, base + 1, -2L);
            }
            out(m, "StoreBool", base + 5, 510);
            LiveDataMemory.store(base + 1, 0x1122334455667788L, 8);
            out(casts, "PutMemoryLow", base + 1, 0xfedc);
            out(casts, "ReinterpretPointer", base + 1);
            out(m, "FixedNarrow", 0x18000);
            out(m, "FixedNarrow", -2);
            for (String w : new String[] {"I16", "U16", "I32", "U32", "Bool"}) {
                try {
                    m.invoke("Store" + w, base + 31, 1);
                    throw new AssertionError("Truncated write accepted: " + w);
                } catch (IndexOutOfBoundsException expected) {
                }
            }
        }
    }
}
