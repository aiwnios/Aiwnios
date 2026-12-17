package aiwnios.runtime;

import java.lang.invoke.MethodType;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Map;

public final class LiveFloatOracle {
    private static void bits(double value) {
        System.out.printf("f64 %016x%n", Double.doubleToRawLongBits(value));
    }

    private static void word(long value) {
        System.out.printf("f64 %016x%n", value);
    }

    public static void main(String[] args) throws Throwable {
        var m = LoopHost.compile(Files.readAllBytes(Path.of(args[0])));
        var mean = m.exportHandle("WeightedAverage");
        var via = m.exportHandle("ThroughWeight");
        var toWord = m.exportHandle("FloatToWord");
        var toFloat = m.exportHandle("WordToFloat");
        var flags = m.exportHandle("FloatFlags");
        var zero = m.exportHandle("NegatedZero");
        if (!mean.type().equals(MethodType.methodType(double.class, long.class, double.class, long.class)))
            throw new AssertionError("F64 arguments or result were erased to words");
        bits((double) mean.invokeExact(7L, 0.25, 4L));
        bits((double) mean.invokeExact(0L, -0.5, -11L));
        bits((double) via.invokeExact(4.5, -7L));
        bits((double) via.invokeExact(-0.25, 53L));
        for (double x :
                new double[] {Double.NaN, Double.POSITIVE_INFINITY, Double.NEGATIVE_INFINITY, -3.9, 3.9})
            word((long) toWord.invokeExact(x));
        bits((double) toFloat.invokeExact(9007199254740993L));
        word((long) flags.invokeExact(Double.NaN, 0.0));
        word((long) flags.invokeExact(0.0, Double.NaN));
        word((long) flags.invokeExact(-0.0, 0.0));
        word((long) flags.invokeExact(-1.0, 0.0));
        word((long) flags.invokeExact(1.0, 0.0));
        bits((double) zero.invokeExact());
        byte[] source = """
                extern F64 WeightedAverage(I64 n,F64 f,I64 bias);
                F64 ViaExtern(F64 x) {return WeightedAverage(2,x,7);}
            """.getBytes(java.nio.charset.StandardCharsets.UTF_8);
        var importer = LoopHost.compile(source, Map.of("WeightedAverage", mean));
        try {
            var erased = java.lang.invoke.MethodHandles.dropArguments(
                    java.lang.invoke.MethodHandles.constant(long.class, 0), 0, long.class, long.class,
                    long.class);
            LoopHost.compile(source, Map.of("WeightedAverage", erased));
            throw new AssertionError("Erased word ABI accepted for F64 extern");
        } catch (IllegalArgumentException expected) {
        }
        bits((double) importer.invokeTyped("ViaExtern", 1.25));
        try (var linked = importer.registerManaged()) {
            if (linked.handle("ViaExtern") == 0)
                throw new AssertionError("Typed runtime export failed");
        }
    }
}
