package aiwnios.runtime;

import air.runtime.ModuleBlobs;
import air.runtime.NativeCalls;
import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.lang.invoke.VarHandle;
import java.util.Arrays;
import java.util.LinkedHashMap;
import java.util.Map;

/** Host bindings for the original generated KMain body and its guest callbacks. */
public final class HcrtKernel implements AutoCloseable {
    private static final ValueLayout.OfByte BYTE = ValueLayout.JAVA_BYTE;
    private static final ThreadLocal<HcrtKernel> ACTIVE = new ThreadLocal<>();
    private final Arena arena = Arena.ofShared();
    private final Class<?> guest;
    private final DataHeap heap;
    private final Map<String, Long> boot;
    private final MemorySegment[] fields = new MemorySegment[12];
    private final Map<String, NativeCalls.Registration> callbacks = new LinkedHashMap<>();
    private final java.util.List<AutoCloseable> cells = new java.util.ArrayList<>();
    private boolean muted;
    private Runnable terminalLauncher;

    private HcrtKernel(DataHeap heap, Map<String, Long> boot, Class<?> guest) throws Exception {
        this.guest = guest;
        this.heap = heap;
        this.boot = boot;
        try {
            var size = guest.getMethod("KernelSize", long.class);
            for (int i = 0; i < fields.length; i++) {
                if (i == 10)
                    continue; // KMain and the keyboard share one focus cell.
                long bytes = (long) size.invoke(null, (long) i);
                if (bytes < 1 || bytes > (1 << 20))
                    throw new IllegalStateException("Invalid guest kernel field size");
                fields[i] = arena.allocate(bytes, Long.BYTES);
            }
            register("KDInputFilterPutKey", 2, false);
            register("KDInputFilterPutS", 1, false);
            register("KDRawPutKey", 2, false);
            register("KDRawPutS", 1, false);
            for (char c : "CDFMNTVX".toCharArray())
                register("CtrlAlt" + c, 1, true);
        } catch (Exception | Error failure) {
            close();
            throw failure;
        }
    }

    /** Read actual addresses only after the generated bootstrap module and
     * its environment are live. Imported cells remain owned by their module. */
    private void publishCells() throws Exception {
        var size = guest.getMethod("KernelSize", long.class);
        var name = guest.getMethod("KernelName", long.class);
        var cell = guest.getMethod("KernelCell", long.class);
        for (long i = 0;; i++) {
            long length = (long) size.invoke(null, i);
            if (length == 0)
                break;
            byte[] str = ModuleBlobs.readCString(guest, (long) name.invoke(null, i));
            String key = new String(str, 0, str.length - 1, java.nio.charset.StandardCharsets.US_ASCII);
            long address = (long) cell.invoke(null, i);
            cells.add(heap.publishGlobal(key, address, length, air.runtime.NativeMemory::load));
        }
    }

    private void register(String name, int arity, boolean guestVoid) throws ReflectiveOperationException {
        Class<?>[] params = new Class<?>[arity];
        Arrays.fill(params, long.class);
        var lookup = MethodHandles.publicLookup();
        MethodHandle method = lookup.findStatic(
                guest, name, MethodType.methodType(guestVoid ? void.class : long.class, params));
        if (guestVoid)
            method = MethodHandles.filterReturnValue(method, MethodHandles.constant(long.class, 0L));
        callbacks.put(name, NativeCalls.registerManaged(method, "J".repeat(arity) + ":J"));
    }

    @FunctionalInterface
    public interface AfterKernel {
        void run() throws Exception;
    }

    public static void run(HcrtTaskRuntime task, HcrtCompilerStartup compiler, GuestEnvironment environment,
            Map<String, Long> globals, AfterKernel after) throws Exception {
        if (ACTIVE.get() != null)
            throw new IllegalStateException("KMain already active");
        Class<?> guest = Class.forName("HcrtCompiledKernel"), layout = Class.forName("HcrtDiskLayout");
        var diskLayout = MethodHandles.publicLookup().findStatic(
                layout, "DiskLayout", MethodType.methodType(long.class, long.class));
        try (var kernel = new HcrtKernel(task.data(), globals, guest);
                var strings = task.stringScope().registerModule(guest);
                var disk = HcrtDisk.enter(
                        environment, HcrtTaskRuntime.blkdevSegment(), n -> layout(diskLayout, n), 'T');
                var cwd = environment.io().bindBootCd(disk::promptCd)) {
            ACTIVE.set(kernel);
            environment.io().registerCode(guest);
            compiler.setKernelGuest(guest);
            try {
                kernel.publishCells();
                guest.getMethod("KMain").invoke(null);
                var inspect = guest.getMethod("KernelInspect", long.class);
                for (long i = 0; i < 18; i++)
                    System.out.printf("boot-kmain %d %d%n", i, (long) inspect.invoke(null, i));
                long callbacks = (long) guest.getMethod("KernelCallbackExercise").invoke(null);
                if (callbacks != 1)
                    throw new AssertionError("Guest key callback did not dispatch to JVM code");
                System.out.printf("boot-kmain 18 %d%n", callbacks);
                after.run();
            } finally {
                compiler.setKernelGuest(null);
                ACTIVE.remove();
            }
        }
    }

    private static long layout(MethodHandle layout, long n) {
        try {
            return (long) layout.invokeExact(n);
        } catch (Throwable failure) {
            throw new IllegalStateException("Guest disk layout unavailable", failure);
        }
    }

    private static HcrtKernel active() {
        HcrtKernel k = ACTIVE.get();
        if (k == null || DataHeap.currentOwner() != k.heap)
            throw new IllegalStateException("No matching JVM kernel scope");
        return k;
    }

    static HcrtKernel boundKernel() {
        return active();
    }

    AutoCloseable enterWorker() {
        if (ACTIVE.get() != null || DataHeap.currentOwner() != heap)
            throw new IllegalStateException("Kernel worker needs the owning guest heap");
        ACTIVE.set(this);
        return () -> {
            if (ACTIVE.get() != this)
                throw new IllegalStateException("Mismatched kernel worker");
            ACTIVE.remove();
        };
    }

    AutoCloseable terminalLauncher(Runnable launcher) {
        if (active() != this || terminalLauncher != null)
            throw new IllegalStateException("A terminal launcher is already installed");
        terminalLauncher = java.util.Objects.requireNonNull(launcher);
        return () -> terminalLauncher = null;
    }

    private static long field(int i) {
        return active().fields[i].address();
    }

    private static long boot(String name) {
        Long v = active().boot.get(name);
        if (v == null)
            throw new IllegalStateException("Missing kernel symbol " + name);
        return v;
    }

    private static long callback(String name) {
        return active().callbacks.get(name).handle();
    }

    public static long semas() {
        return field(0);
    }

    public static long macros() {
        return field(1);
    }

    public static long revBits() {
        return field(2);
    }

    public static long setBits() {
        return field(3);
    }

    public static long pow10Table() {
        return field(4);
    }

    public static long screencast() {
        return field(5);
    }

    public static long dev() {
        return field(6);
    }

    public static long debug() {
        return field(7);
    }

    public static long keydev() {
        return field(8);
    }

    public static long progress() {
        return field(9);
    }

    public static long focus() {
        return HcrtKeyboard.focus();
    }

    public static long ctrls() {
        return field(11);
    }

    public static long currentFont() throws Exception {
        return (long) active().guest.getMethod("KernelCurrentFont").invoke(null);
    }

    public static long font() {
        return boot("sys_font_std");
    }

    public static long auxFont() {
        return boot("sys_font_cyrillic");
    }

    public static long breakFlags() {
        return boot("SYS_CTRL_ALT_FLAGS");
    }

    public static long KDInputFilterPutKey() {
        return callback("KDInputFilterPutKey");
    }

    public static long KDInputFilterPutS() {
        return callback("KDInputFilterPutS");
    }

    public static long KDRawPutKey() {
        return callback("KDRawPutKey");
    }

    public static long KDRawPutS() {
        return callback("KDRawPutS");
    }

    public static long CtrlAltC() {
        return callback("CtrlAltC");
    }

    public static long CtrlAltD() {
        return callback("CtrlAltD");
    }

    public static long CtrlAltF() {
        return callback("CtrlAltF");
    }

    public static long CtrlAltM() {
        return callback("CtrlAltM");
    }

    public static long CtrlAltN() {
        return callback("CtrlAltN");
    }

    public static long CtrlAltT() {
        return callback("CtrlAltT");
    }

    public static long CtrlAltV() {
        return callback("CtrlAltV");
    }

    public static long CtrlAltX() {
        return callback("CtrlAltX");
    }

    private DataHeap.View span(long address) {
        for (var field : fields) {
            if (field == null)
                continue;
            long offset = address - field.address();
            if (Long.compareUnsigned(offset, field.byteSize()) < 0)
                return heap.view(field.asSlice(offset));
        }
        var span = heap.viewTail(address);
        if (span == null)
            throw new IllegalArgumentException("Unowned kernel memory");
        return span;
    }

    private byte[] cString(long source) {
        byte[] blob = ModuleBlobs.readCString(guest, source);
        if (blob != null)
            return blob;
        var span = span(source);
        byte[] bytes = span.cString(1L << 20, true);
        if (bytes != null)
            return bytes;
        throw new IllegalArgumentException("Unterminated kernel string");
    }

    public static void free(long pointer) {
        if (pointer != 0)
            DataHeap.free(pointer);
    }

    public static long memSet(long dst, long value, long size) {
        active().span(dst).asSlice(0, size).fill((byte) value);
        return dst;
    }

    public static long strCpy(long dst, long source) {
        var kernel = active();
        byte[] bytes = kernel.cString(source);
        DataHeap.View.copy(MemorySegment.ofArray(bytes), 0, kernel.span(dst), 0, bytes.length);
        return dst;
    }

    public static long strCmp(long lhs, long rhs) {
        var kernel = active();
        return Arrays.compareUnsigned(kernel.cString(lhs), kernel.cString(rhs));
    }

    public static void pause() {
        VarHandle.fullFence();
        Thread.onSpinWait();
    }

    public static double pow10(double power) {
        return Math.pow(10, power);
    }

    public static long now() {
        // HolyC Unix2CDate epoch and UTC offset.
        long jan1970 = (1970L * 365 + 1969 / 4 - 1969 / 100 + 1969 / 400 - 1969 / 4000) << 32;
        return jan1970 + (GuestHostIO.unixNow() - 5400) * 49710;
    }

    public static long isRaw() {
        return 0;
    }

    public static long isMute() {
        return active().muted ? 1 : 0;
    }

    public static long mute(long value) {
        active().muted = value != 0;
        return value;
    }

    public static long registryWrite(long path, long format, long[] args) {
        throw new UnsupportedOperationException("HolyC RegWrite not available during JVM KMain");
    }

    public static void startUserTerminal() {
        Runnable launcher = active().terminalLauncher;
        if (launcher == null)
            throw new IllegalStateException("No terminal listener in this Java environment");
        launcher.run();
    }

    public static void message(long type, long a, long b, long flags) {
        throw new UnsupportedOperationException("HolyC task message routing not yet available");
    }

    @Override
    public void close() {
        for (var lease : cells.reversed()) {
            try {
                lease.close();
            } catch (Exception e) {
                throw new IllegalStateException(e);
            }
        }
        for (var handle : callbacks.values())
            handle.close();
        arena.close();
    }
}
