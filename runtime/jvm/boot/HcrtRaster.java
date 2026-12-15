package aiwnios.runtime;

import air.runtime.NativeCalls;
import air.runtime.NativeMemory;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;

/** Checked call boundaries for the original AIR-emitted HolyC raster routines. */
public final class HcrtRaster {
    private static final ValueLayout.OfLong LONG = ValueLayout.JAVA_LONG_UNALIGNED;
    private static final ValueLayout.OfInt INT = ValueLayout.JAVA_INT_UNALIGNED;

    private HcrtRaster() {
    }

    private static final class Layout {
        static final long[] ABI = read();

        private static long[] read() {
            try {
                var layout = Class.forName("HcrtRasterLayout");
                var abi = MethodHandles.publicLookup().findStatic(
                        layout, "RasterAbi", MethodType.methodType(long.class, long.class));
                var values = new long[25];
                for (int i = 0; i < values.length; i++)
                    values[i] = (long) abi.invokeExact((long) i);
                return values;
            } catch (Throwable failure) {
                throw new ExceptionInInitializerError(failure);
            }
        }
    }

    private static DataHeap.View range(long address, long size) {
        var view = DataHeap.currentOwner().viewRange(address, size);
        if (view == null)
            throw new IllegalArgumentException("Invalid guest raster storage");
        return view;
    }

    private static void checkRange(long address, long size) {
    }

    private static long read(long pointer) {
        if (NativeMemory.frameBytesRemaining(pointer) >= 8)
            return NativeMemory.load(pointer, 8);
        return range(pointer, 8).get(LONG, 0);
    }

    private static void write(long pointer, long value) {
        if (NativeMemory.frameBytesRemaining(pointer) >= 8)
            NativeMemory.store(pointer, value, 8);
        else
            range(pointer, 8).set(LONG, 0, value);
    }

    /** The native-to-JVM boot exporter borrows only three fixed-size words
     * here. The managed callback sees heap-owned slots, not the AIR raw frame.
     * Already managed guest pointers retain address identity. */
    public static void borrowTransform(long target, long dc, long x, long y, long z) {
        NativeCalls.invokeManaged4(target, dc, x, y, z, "JJJJ:J");
    }

    public static void borrowLighting(long target, long dc, long a, long b, long c, long color) {
        NativeCalls.invokeManaged5(target, dc, a, b, c, color, "JJJJJ:J");
    }

    private static long point(long address) {
        return address;
    }

    private static void points(long count, long address) {
    }

    static void vertices(long count, DataHeap.View data) {
        vertices(count, data, 0);
    }

    static void vertices(long count, DataHeap.View data, long offset) {
    }

    static void indices(long vertices, long faces, DataHeap.View data) {
    }

    static void indices(long vertices, long faces, DataHeap.View data, long offset) {
    }

    private static long polygon(MethodHandle generated, long dc, long count, long vertices) throws Throwable {
        return (long) generated.invokeExact(context(false, dc), count, vertices);
    }

    private static long mesh(MethodHandle generated, long dc, long count, long vertices, long faces,
            long triangles) throws Throwable {
        return (long) generated.invokeExact(context(false, dc), count, vertices, faces, triangles);
    }

    static long bounded(long value) {
        return value;
    }

    static long context(boolean image, long address) {
        if (address == 0 && !image)
            return HcrtGraphics.defaultRasterContext(Layout.ABI[11]);
        return address;
    }

    static long layout(int field) {
        return Layout.ABI[field];
    }

    static long spriteContext(long address) {
        return context(false, address);
    }

    public static double argument(double x, double y) {
        return Math.atan2(y, x);
    }

    static long depth(long value) {
        return value;
    }

    static double angle(double value) {
        return value;
    }

    private static long optionalWord(long p) {
        return p;
    }

    private static long currentTask(long task) {
        return task;
    }

    private static long optionalTask(long p) {
        return p;
    }

    public static void floodOverflow() {
        throw new IllegalArgumentException("HolyC flood stack exhausted");
    }

    private static long flood(MethodHandle fill, long address, long x, long y, long negate, long z, long db)
            throws Throwable {
        long dc = context(false, address);
        var state = range(dc, layout(0));
        long pixels = (long) state.get(INT, layout(2)) * state.get(INT, layout(3));
        if (db != 0)
            checkRange(db, pixels * 4);
        try (var scope = new HcrtSprite.DrawScope()) {
            return (long) fill.invokeExact(dc, bounded(x), bounded(y), negate, depth(z), db);
        }
    }

    private static long curve(MethodHandle generated, long address, long ctrl, long count, long closed)
            throws Throwable {
        points(count, ctrl);
        long dc = context(false, address);
        var state = range(dc, layout(0));
        int flags = state.get(INT, layout(4));
        try (var scope = new HcrtSprite.DrawScope()) {
            try {
                return (long) generated.invokeExact(dc, ctrl, count, closed);
            } finally {
                state.set(INT, layout(4), flags);
            }
        }
    }

    public static MethodHandle checked(String name, MethodHandle method) throws ReflectiveOperationException {
        var lookup = MethodHandles.lookup();
        var validate = lookup.findStatic(
                HcrtRaster.class, "context", MethodType.methodType(long.class, boolean.class, long.class));
        var coordinate =
                lookup.findStatic(HcrtRaster.class, "bounded", MethodType.methodType(long.class, long.class));
        var word =
                lookup.findStatic(HcrtRaster.class, "pointer", MethodType.methodType(long.class, long.class));
        var dest = MethodHandles.insertArguments(validate, 0, false);
        var image = MethodHandles.insertArguments(validate, 0, true);
        return switch (name) {
            case "DCTransform" ->
                MethodHandles.filterArguments(method, 0,
                        lookup.findStatic(HcrtRaster.class, "spriteContext",
                                MethodType.methodType(long.class, long.class)),
                        word, word, word);
            case "Gr2Bezier", "Gr3Bezier", "Gr2Bezier3", "Gr3Bezier3", "Gr2BSpline", "Gr3BSpline",
                    "Gr2BSpline3", "Gr3BSpline3" -> {
                boolean fixed = name.contains("Bezier");
                if (fixed)
                    method = MethodHandles.dropArguments(method, 2, long.class, long.class);
                var curve = lookup.findStatic(HcrtRaster.class, "curve",
                                          method.type().insertParameterTypes(0, MethodHandle.class))
                                    .bindTo(method);
                yield fixed ? MethodHandles.insertArguments(curve, 2, name.startsWith("Gr2") ? 3L : 4L, 0L)
                            : curve;
            }
            case "FlushMsgs" ->
                MethodHandles.filterArguments(method, 0,
                        lookup.findStatic(HcrtRaster.class, "currentTask",
                                MethodType.methodType(long.class, long.class)));
            case "ScanChar" -> method;
            case "ScanMsg", "GetMsg" -> {
                var optional = lookup.findStatic(
                        HcrtRaster.class, "optionalWord", MethodType.methodType(long.class, long.class));
                var self = lookup.findStatic(
                        HcrtRaster.class, "currentTask", MethodType.methodType(long.class, long.class));
                yield MethodHandles.filterArguments(
                        MethodHandles.filterArguments(method, 0, optional, optional), 3, self);
            }
            case "GetKey" ->
                MethodHandles.filterArguments(method, 0,
                        lookup.findStatic(HcrtRaster.class, "optionalWord",
                                MethodType.methodType(long.class, long.class)));
            case "R2P", "P2R" -> {
                var optional = lookup.findStatic(
                        HcrtRaster.class, "optionalWord", MethodType.methodType(long.class, long.class));
                yield MethodHandles.filterArguments(method, 0, optional, optional);
            }
            case "Seed" ->
                MethodHandles.filterArguments(method, 1,
                        lookup.findStatic(HcrtRaster.class, "optionalTask",
                                MethodType.methodType(long.class, long.class)));
            case "GrFloodFill" ->
                lookup.findStatic(HcrtRaster.class, "flood",
                              method.type().insertParameterTypes(0, MethodHandle.class))
                        .bindTo(method);
            case "Line" ->
                MethodHandles.filterArguments(MethodHandles.filterArguments(method, 1, coordinate, coordinate,
                                                      coordinate, coordinate, coordinate, coordinate),
                        8, coordinate, coordinate);
            case "DCSymmetry3Set", "GrLine", "GrRect", "GrBorder", "GrEllipse", "GrEllipse3", "GrCircle3",
                    "GrArrow3" -> {
                var angle = lookup.findStatic(
                        HcrtRaster.class, "angle", MethodType.methodType(double.class, double.class));
                var depth = lookup.findStatic(
                        HcrtRaster.class, "depth", MethodType.methodType(long.class, long.class));
                for (int i = 1; i < method.type().parameterCount(); i++) {
                    boolean z = name.endsWith("3") && (i == 3 || name.equals("GrArrow3") && i == 6);
                    method = MethodHandles.filterArguments(method, i,
                            method.type().parameterType(i) == double.class ? angle
                                    : z                                    ? depth
                                                                           : coordinate);
                }
                yield MethodHandles.filterArguments(method, 0, dest);
            }
            case "GrFillPoly3", "Gr3Mesh" -> {
                var guarded = lookup.findStatic(HcrtRaster.class, name.equals("Gr3Mesh") ? "mesh" : "polygon",
                        method.type().insertParameterTypes(0, MethodHandle.class));
                yield guarded.bindTo(method);
            }
            case "GrFillTri0" -> {
                var p = lookup.findStatic(
                        HcrtRaster.class, "point", MethodType.methodType(long.class, long.class));
                yield MethodHandles.filterArguments(method, 0, dest, p, p, p);
            }
            case "GrLine3", "GrLineFat3", "GrFillSemiCircle", "GrFillCircle", "GrPlot3", "GrPlot3B",
                    "GrRect3", "GrHLine", "GrVLine", "GrPeek", "GrPlot" -> {
                for (int i = 1; i < method.type().parameterCount(); i++)
                    method = MethodHandles.filterArguments(method, i, coordinate);
                yield MethodHandles.filterArguments(method, 0, dest);
            }
            case "GrBlot", "GrBlot3" -> {
                int last = method.type().parameterCount() - 1;
                for (int i = 1; i < last; i++)
                    method = MethodHandles.filterArguments(method, i, coordinate);
                yield MethodHandles.filterArguments(
                        MethodHandles.filterArguments(method, last, image), 0, dest);
            }
            case "GrClamp", "DCClipLine" ->
                MethodHandles.filterArguments(
                        MethodHandles.filterArguments(
                                MethodHandles.filterArguments(method, 5, coordinate, coordinate), 1, word,
                                word, word, word),
                        0, dest);
            default -> throw new IllegalArgumentException("No reviewed raster ABI for " + name);
        };
    }

    static String verify() {
        try {
            return verifyFixture();
        } catch (RuntimeException | Error failure) {
            throw failure;
        } catch (Throwable failure) {
            throw new IllegalStateException("Verify original HolyC raster", failure);
        }
    }

    private static String verifyFixture() throws Throwable {
        var g = Class.forName("HcrtCompiledGraphics");
        var test = Class.forName("HcrtRasterCheck");
        var raster = Class.forName("HcrtRaster3D");
        var lookup = MethodHandles.publicLookup();
        var n = lookup.findStatic(g, "DCNew",
                MethodType.methodType(long.class, long.class, long.class, long.class, long.class));
        var drop = lookup.findStatic(g, "DCDel", MethodType.methodType(void.class, long.class));
        var sample = lookup.findStatic(test, "Raster3DCheck", MethodType.methodType(long.class, long.class));
        var transform = lookup.findStatic(test, "RasterTransform",
                MethodType.methodType(void.class, long.class, long.class, long.class, long.class));
        transform = MethodHandles.filterReturnValue(transform, MethodHandles.constant(long.class, 0L));
        var plot = checked("GrPlot3",
                lookup.findStatic(raster, "GrPlot3",
                        MethodType.methodType(long.class, long.class, long.class, long.class, long.class)));
        long address = (long) n.invokeExact(64L, 64L, 0L, 0L);
        try (var callback = NativeCalls.registerManaged(transform, "JJJJ:J")) {
            var abi = Layout.ABI;
            var dc = range(address, abi[0]);
            long z = DataHeap.malloc(4 * 4096, 0);
            if (z == 0)
                throw new OutOfMemoryError("HolyC raster depth fixture");
            dc.set(LONG, abi[6], z);
            var depth = range(z, 4 * 4096);
            for (long i = 0; i < 4096; i++)
                depth.set(INT, i * 4, Integer.MAX_VALUE);
            dc.set(LONG, abi[10], callback.handle());
            long result = (long) sample.invokeExact(address);
            var pixel = range(dc.get(LONG, abi[5]), 4096);
            var sha = java.security.MessageDigest.getInstance("SHA-256");
            sha.update(pixel.toArray(ValueLayout.JAVA_BYTE));
            sha.update(depth.toArray(ValueLayout.JAVA_BYTE));
            return "boot-graphics-raster3d " + result + " "
                    + java.util.HexFormat.of().formatHex(sha.digest());
        } finally {
            drop.invokeExact(address);
        }
    }

    static String verifyMesh() {
        try {
            var g = Class.forName("HcrtCompiledGraphics");
            var test = Class.forName("HcrtMeshCheck");
            var mesh = Class.forName("HcrtRasterMesh");
            var lookup = MethodHandles.publicLookup();
            var n = lookup.findStatic(g, "DCNew",
                    MethodType.methodType(long.class, long.class, long.class, long.class, long.class));
            var drop = lookup.findStatic(g, "DCDel", MethodType.methodType(void.class, long.class));
            var sample =
                    lookup.findStatic(test, "MeshRasterCheck", MethodType.methodType(long.class, long.class));
            var draw = checked("Gr3Mesh",
                    lookup.findStatic(mesh, "Gr3Mesh",
                            MethodType.methodType(
                                    long.class, long.class, long.class, long.class, long.class, long.class)));
            long address = (long) n.invokeExact(64L, 64L, 0L, 0L);
            try {
                var abi = Layout.ABI;
                var dc = range(address, abi[0]);
                long z = DataHeap.malloc(4 * 4096, 0);
                if (z == 0)
                    throw new OutOfMemoryError("HolyC mesh depth fixture");
                dc.set(LONG, abi[6], z);
                var depth = range(z, 4 * 4096);
                for (long i = 0; i < 4096; i++)
                    depth.set(INT, i * 4, Integer.MAX_VALUE);
                long result = (long) sample.invokeExact(address);
                var pixel = range(dc.get(LONG, abi[5]), 4096);
                var sha = java.security.MessageDigest.getInstance("SHA-256");
                sha.update(pixel.toArray(ValueLayout.JAVA_BYTE));
                sha.update(depth.toArray(ValueLayout.JAVA_BYTE));
                return "boot-graphics-mesh " + result + " "
                        + java.util.HexFormat.of().formatHex(sha.digest());
            } finally {
                drop.invokeExact(address);
            }
        } catch (RuntimeException | Error failure) {
            throw failure;
        } catch (Throwable failure) {
            throw new IllegalStateException("Verify original HolyC mesh raster", failure);
        }
    }

    private static long pointer(long address) {
        return address;
    }
}
