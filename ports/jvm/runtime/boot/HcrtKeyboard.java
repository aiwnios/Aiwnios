package aiwnios.runtime;

import air.runtime.NativeCalls;
import air.runtime.NativeMemory;
import air.runtime.TaskContext;
import java.io.IOException;
import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.util.Map;

/** Headless Java keyboard host, with real guest queueing in the compiled HolyC callback. */
public final class HcrtKeyboard implements AutoCloseable {
    private static final String DEFAULT_KEYS = "aAz-09", SIGNATURE = "JJ:J";
    private static final ThreadLocal<HcrtKeyboard> ACTIVE = new ThreadLocal<>();
    private static final ThreadLocal<Long> CARRIER = new ThreadLocal<>();
    private final Arena arena = Arena.ofShared();
    private final GuestDisplay display;
    private final Class<?> guest;
    private final Map<String, Long> addresses;
    private final long task, cnts, cpu;
    private final MemorySegment keyboard, focus;
    private final NativeCalls.Registration target;
    private final java.lang.invoke.MethodHandle guestFifoRemove;
    private final long bootNs = System.nanoTime();
    private long registered;
    private boolean ready, interruptPending;

    public HcrtKeyboard(long task, long cnts, Map<String, Long> addresses, GuestDisplay display)
            throws Exception {
        if (ACTIVE.get() != null || TaskContext.load(0, 0xf0) != task)
            throw new IllegalStateException("Keyboard runtime needs the live Adam task");
        guest = Class.forName("HcrtCompiledKeyboard");
        this.task = task;
        this.cnts = cnts;
        this.display = display;
        this.addresses = addresses;
        cpu = TaskContext.load(1, 0xf8);
        try {
            keyboard = arena.allocate(call("KbdBytes"), 8);
            focus = arena.allocate(Long.BYTES, Long.BYTES);
            var body = MethodHandles.publicLookup().findStatic(
                    guest, "KBCb", MethodType.methodType(void.class, long.class, long.class));
            guestFifoRemove = MethodHandles.publicLookup().findStatic(
                    guest, "GuestFifoI64Rem", MethodType.methodType(long.class, long.class, long.class));
            target = NativeCalls.registerManaged(
                    MethodHandles.filterReturnValue(body, MethodHandles.constant(long.class, 0L)), SIGNATURE);
            ACTIVE.set(this);
        } catch (Exception | Error failure) {
            arena.close();
            throw failure;
        }
    }

    private static HcrtKeyboard current() {
        var scope = ACTIVE.get();
        Long owner = CARRIER.get();
        if (scope == null || (owner == null ? scope.task : owner) != TaskContext.load(0, 0xf0))
            throw new IllegalStateException("Inactive keyboard scope");
        return scope;
    }

    /** Borrow the registered platform keyboard on a specific scheduled task. */
    AutoCloseable enterWorker() {
        return enterWorker(task);
    }

    AutoCloseable enterWorker(long owner) {
        if (ACTIVE.get() != null || CARRIER.get() != null || owner == 0 || owner != TaskContext.load(0, 0xf0))
            throw new IllegalStateException("Keyboard worker needs its live task context");
        CARRIER.set(owner);
        ACTIVE.set(this);
        return () -> {
            if (ACTIVE.get() != this || CARRIER.get() != owner)
                throw new IllegalStateException("Mismatched keyboard worker");
            ACTIVE.remove();
            CARRIER.remove();
        };
    }

    public static void checkForKbData() throws Exception {
        var keyboard = current();
        NativeMemory.store(keyboard.call("KeyboardJiffies"), GuestHostIO.ticksMillis(), Long.BYTES);
        keyboard.pump();
    }

    public static long encode(long character, long flags) throws Exception {
        return (long) current()
                .guest.getMethod("Char2ScanCode", long.class, long.class)
                .invoke(null, character, flags);
    }

    public static long decode(long scan) throws Exception {
        return (long) current().guest.getMethod("ScanCode2Char", long.class).invoke(null, scan);
    }

    public long keyScan(char key, boolean ctrlAlt) throws Exception {
        long scan =
                (long) guest.getMethod("Char2ScanCode", long.class, long.class).invoke(null, (long) key, 0L);
        if (scan == 0)
            throw new IllegalArgumentException("Unknown HolyC key");
        return scan | (ctrlAlt ? call("FontKeyFlags") : 0);
    }

    private static long controlFlag() {
        return GuestDisplay.scanCode(0, true, false, true, false, false, false)
                ^ GuestDisplay.scanCode(0, true, false, false, false, false, false);
    }

    long controlScan(char key) throws Exception {
        return keyScan(key, false) | controlFlag();
    }

    int routeKeys(long buffer, java.util.function.IntConsumer printable) throws Exception {
        if (current() != this || !ready)
            throw new IllegalStateException("Keyboard route needs Adam");
        var pop = guest.getMethod("DispatchPop", long.class);
        var decode = guest.getMethod("ScanCode2Char", long.class);
        long up = call("KeyUpFlag"), modifiers = call("FontKeyFlags");
        int count = 0;
        while ((long) pop.invoke(null, buffer) != 0) {
            long scan = NativeMemory.load(buffer, 8);
            if ((scan & up) == 0) {
                long modifiersDown = scan & modifiers;
                int character = (int) (long) decode.invoke(null, scan);
                if (modifiersDown == 0 || modifiersDown == controlFlag() && character == 4)
                    printable.accept(character);
            }
            ++count;
        }
        return count;
    }

    private long address(String name) {
        Long v = addresses.get(name);
        if (v == null)
            throw new IllegalStateException("Missing keyboard global " + name);
        return v;
    }

    public static long keyboard() {
        return current().keyboard.address();
    }

    static long keyboardBytes() {
        return current().keyboard.byteSize();
    }

    public static long counts() {
        return current().cnts;
    }

    public static long cpu() {
        return current().cpu;
    }

    public static long focus() {
        return current().focus.address();
    }

    public static long keyLock() {
        return current().address("kb_mtx");
    }

    public static long breakFlags() {
        return current().address("SYS_CTRL_ALT_FLAGS");
    }

    public static long normal() {
        return current().address("NORMAL_KEY_SCAN_DECODE_TABLE");
    }

    public static long shift() {
        return current().address("SHIFT_KEY_SCAN_DECODE_TABLE");
    }

    public static long control() {
        return current().address("CTRL_KEY_SCAN_DECODE_TABLE");
    }

    public static long ticks() {
        return (System.nanoTime() - current().bootNs) / 1_000_000L;
    }

    /** Early boot has no guest interrupt handler installed yet. Preserve a pending interrupt. */
    public static void requestInterrupt(long cpuIndex) {
        if (cpuIndex != 0)
            throw new IllegalArgumentException("Only CPU 0 is running");
        current().interruptPending = true;
    }

    public static long isValidPtr(long address) {
        return DataHeap.currentOwner().containsRange(address, 1) ? 1 : 0;
    }

    public static long memSet(long dst, long data, long count) {
        var k = current();
        long offset = dst - k.keyboard.address();
        if (count < 0 || count > k.keyboard.byteSize()
                || Long.compareUnsigned(offset, k.keyboard.byteSize() - count) > 0)
            throw new IndexOutOfBoundsException("MemSet exceeded live keyboard state");
        k.keyboard.asSlice(offset, count).fill((byte) data);
        return dst;
    }

    /** Run #3937 with both relocations bound, and require retention of the actual guest target. */
    public void install(String thunk) throws Exception {
        var setter = MethodHandles.lookup().findStatic(
                HcrtKeyboard.class, "setCallback", MethodType.methodType(long.class, long.class));
        try (var managed = NativeCalls.registerManaged(setter, "J:J")) {
            long relocation = NativeMemory.allocate(Long.BYTES);
            try {
                NativeMemory.store(relocation, managed.handle(), 8);
                Class.forName(thunk)
                        .getMethod("run", long.class, long.class)
                        .invoke(null, relocation, target.handle());
                if (registered != target.handle())
                    throw new AssertionError("Original KBCb did not register");
            } finally {
                NativeMemory.free(relocation);
            }
        }
        try {
            emit(0, 0);
            throw new AssertionError("Dispatch started before guest FIFO initialization");
        } catch (IllegalStateException expected) {
        }
    }

    public static long setCallback(long token) {
        var k = current();
        if (k.registered != 0 || token != k.target.handle())
            throw new IllegalStateException("Expected one live generated KBCb registration");
        k.registered = token;
        GuestDisplay.setKeyboardCallback(token);
        return 0;
    }

    private void emit(long character, long scancode) {
        if (!ready || registered == 0)
            throw new IllegalStateException("Guest keyboard FIFO is not initialized");
        if (!display.postKey(character, scancode) || display.drainInput(1) != 1)
            throw new IllegalStateException("Keyboard event was not delivered to the guest");
    }

    private long call(String name) throws Exception {
        return (long) guest.getMethod(name).invoke(null);
    }

    private long check(long key) throws Exception {
        return (long) guest.getMethod("KeyboardCheck", long.class).invoke(null, key);
    }

    public static void init() throws Exception {
        var keyboard = current();
        if (keyboard.ready || keyboard.registered == 0)
            throw new IllegalStateException("Keyboard not ready to initialize");
        keyboard.guest.getMethod("KbdInit").invoke(null);
        if (keyboard.check(3) != 1 || keyboard.check(5) != 1)
            throw new AssertionError("KbdInit did not build both guest FIFOs");
        keyboard.ready = true;
    }

    /**
     * Bring up the original guest KbdInit explicitly for this fixture. It is
     * normally in KMain, and is not included in the ordered startup count.
     */
    public void exercise() throws Exception {
        if (!ready)
            init();
        String input =
                System.getProperty("hcrt.keyboard.stdin", "false").equals("true") ? readLine() : DEFAULT_KEYS;
        var scancode = guest.getMethod("Char2ScanCode", long.class, long.class);
        var translate = guest.getMethod("ScanCode2Char", long.class);
        var pop = guest.getMethod("InputPop", long.class);
        long up = call("KeyUpFlag"), buffer = DataHeap.calloc(8, 0), last = 0;
        long jiffies = call("KeyboardJiffies"), oldTicks = NativeMemory.load(jiffies, 8);
        try {
            long[] codes = new long[input.length()];
            for (int i = 0; i < input.length(); i++) {
                long code = (long) scancode.invoke(null, (long) input.charAt(i), 0L);
                if (code == 0)
                    throw new IllegalArgumentException("Unsupported keyboard input");
                codes[i] = code;
            }
            // Let the actual guest FIFO accumulate the whole burst before
            // draining it, so reordering or overwriting events cannot pass.
            for (int i = 0; i < codes.length; i++) {
                NativeMemory.store(jiffies, i + 1, 8);
                emit(input.charAt(i), codes[i]);
                emit(input.charAt(i), codes[i] | up);
            }
            for (int i = 0; i < codes.length; i++) {
                for (long expected : new long[] {codes[i], codes[i] | up}) {
                    if ((long) pop.invoke(null, buffer) != 1)
                        throw new AssertionError("Lost keyboard event");
                    long actual = NativeMemory.load(buffer, 8);
                    long decoded = (long) translate.invoke(null, actual);
                    if (actual != expected || decoded != input.charAt(i))
                        throw new AssertionError("Wrong FIFO scancode or mapping");
                    System.out.printf("boot-key %016X %d%n", actual, decoded);
                    last = actual;
                }
            }
            if ((long) pop.invoke(null, buffer) != 0 || check(0) != input.length() || check(1) != last
                    || check(2) != input.length() || check(4) != 0 || interruptPending)
                throw new AssertionError("Keyboard bookkeeping, interrupt or mutex mismatch");
            System.out.printf(
                    "boot-keyboard %d %016X %d %d %d%n", check(0), last, check(3), check(4), check(5));
        } finally {
            NativeMemory.store(jiffies, oldTicks, 8);
            DataHeap.free(buffer);
        }
    }

    /** Run the actual guest keyboard pump on this carrier while its platform scope is active. */
    public void pump() throws Exception {
        if (current() != this || !ready)
            throw new IllegalStateException("Guest keyboard pump not ready");
        guest.getMethod("CheckForKBData").invoke(null);
    }

    /** Checked non-retaining bridge to the real guest FIFO, including a stack out-parameter. */
    public static long fifoRemove(long fifo, long output) throws Throwable {
        var keyboard = current();
        if (!DataHeap.currentOwner().containsRange(output, Long.BYTES)
                && NativeMemory.frameBytesRemaining(output) < Long.BYTES)
            throw new IndexOutOfBoundsException("FIFO output is not a live guest word");
        return (long) keyboard.guestFifoRemove.invokeExact(fifo, output);
    }

    public static void sleepMillis(long milliseconds) throws InterruptedException {
        Thread.sleep(milliseconds);
    }

    public void verifyFontShortcut() throws Exception {
        var scancode = guest.getMethod("Char2ScanCode", long.class, long.class);
        long code = (long) scancode.invoke(null, (long) 'f', 0L) | call("FontKeyFlags");
        long oldFont = HcrtKernel.currentFont();
        long value = DataHeap.calloc(8, 0);
        if (value == 0)
            throw new OutOfMemoryError("Guest keyboard test word");
        try {
            var pop = guest.getMethod("DispatchPop", long.class);
            emit('f', code);
            pump();
            long alternate = HcrtKernel.currentFont();
            if (alternate != HcrtKernel.auxFont() || alternate == oldFont
                    || (long) pop.invoke(null, value) != 1 || NativeMemory.load(value, 8) != code)
                throw new AssertionError("Guest input pump did not dispatch the font shortcut");
            emit('f', code);
            pump();
            if (HcrtKernel.currentFont() != oldFont || (long) pop.invoke(null, value) != 1
                    || NativeMemory.load(value, 8) != code || (long) pop.invoke(null, value) != 0)
                throw new AssertionError("Guest font shortcut failed to restore the prior font");
            System.out.printf("boot-kmain 19 1%n");
        } finally {
            DataHeap.free(value);
        }
    }

    private static String readLine() throws IOException {
        var line = new StringBuilder();
        for (int c; (c = System.in.read()) != -1 && c != '\n' && c != '\r';) {
            if (c < 32 || c > 126 || line.length() == 128)
                throw new IllegalArgumentException("Enter up to 128 printable ASCII keyboard characters");
            line.append((char) c);
        }
        return line.toString();
    }

    @Override
    public void close() {
        if (ACTIVE.get() != this)
            throw new IllegalStateException("Wrong keyboard scope");
        try {
            GuestDisplay.setKeyboardCallback(0);
            target.close();
            arena.close();
        } finally {
            ACTIVE.remove();
        }
    }
}
