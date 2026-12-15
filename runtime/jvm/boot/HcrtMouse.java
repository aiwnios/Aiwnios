package aiwnios.runtime;

import air.runtime.NativeCalls;
import air.runtime.NativeMemory;
import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;

/** Java host for the real generated HolyC mouse callback and live mouse globals. */
public final class HcrtMouse implements AutoCloseable {
    private static final String SIGNATURE = "JJJJ:J";
    private static final ThreadLocal<HcrtMouse> ACTIVE = new ThreadLocal<>();
    private final Arena arena = Arena.ofShared();
    private final Class<?> guest = Class.forName("HcrtCompiledMouse");
    private final MemorySegment state, last, grid, hardware, hardwareLast;
    private final long mutex;
    private final GuestDisplay display;
    private final NativeCalls.Registration target;
    private long registered;
    private boolean init2, ready;

    public HcrtMouse(long mutex, GuestDisplay display) throws Exception {
        if (ACTIVE.get() != null || mutex == 0)
            throw new IllegalStateException("Expected live mouse globals");
        this.mutex = mutex;
        this.display = display;
        try {
            var size = guest.getMethod("MouseSize", long.class);
            long soft = (long) size.invoke(null, 0L), hard = (long) size.invoke(null, 1L);
            state = arena.allocate(soft, 8);
            last = arena.allocate(soft, 8);
            grid = arena.allocate((long) size.invoke(null, 2L), 8);
            hardware = arena.allocate(hard, 8);
            hardwareLast = arena.allocate(hard, 8);
            var body = MethodHandles.publicLookup().findStatic(guest, "HMSSet4",
                    MethodType.methodType(void.class, long.class, long.class, long.class, long.class));
            target = NativeCalls.registerManaged(
                    MethodHandles.filterReturnValue(body, MethodHandles.constant(long.class, 0L)), SIGNATURE);
            ACTIVE.set(this);
        } catch (Exception | Error failure) {
            arena.close();
            throw failure;
        }
    }

    private static HcrtMouse current() {
        var scope = ACTIVE.get();
        if (scope == null)
            throw new IllegalStateException("Inactive mouse scope");
        return scope;
    }

    AutoCloseable enterWorker() {
        if (ACTIVE.get() != null)
            throw new IllegalStateException("Mouse worker already bound");
        ACTIVE.set(this);
        return () -> {
            if (ACTIVE.get() != this)
                throw new IllegalStateException("Mismatched mouse worker");
            ACTIVE.remove();
        };
    }

    public static void pause() {
        // Publish memory effects before the JVM spin hint.
        java.lang.invoke.VarHandle.fullFence();
        Thread.onSpinWait();
    }

    public static void applyPosition(long x, long y, long z, long left, long right) throws Exception {
        current()
                .guest.getMethod("MsUpdate", long.class, long.class, long.class, long.class, long.class)
                .invoke(null, x, y, z, left, right);
    }

    public static long mouse() {
        return current().state.address();
    }

    public static long last() {
        return current().last.address();
    }

    public static long grid() {
        return current().grid.address();
    }

    public static long hardware() {
        return current().hardware.address();
    }

    public static long hardwareLast() {
        return current().hardwareLast.address();
    }

    public static long mutex() {
        return current().mutex;
    }

    private MemorySegment span(long address, long size) {
        for (var segment : new MemorySegment[] {state, last, grid, hardware, hardwareLast}) {
            if (size >= 0 && size <= segment.byteSize()
                    && Long.compareUnsigned(address - segment.address(), segment.byteSize() - size) <= 0)
                return segment.asSlice(address - segment.address(), size);
        }
        throw new IndexOutOfBoundsException("Mouse memory operation outside live globals");
    }

    /** Bound source or target for the original WinQueIPMsgs state copies. */
    static MemorySegment stateTail(long address) {
        var scope = ACTIVE.get();
        if (scope == null)
            return null;
        for (var segment : new MemorySegment[] {scope.state, scope.last}) {
            long offset = address - segment.address();
            if (Long.compareUnsigned(offset, segment.byteSize()) < 0)
                return segment.asSlice(offset);
        }
        return null;
    }

    public static long memSet(long dst, long value, long size) {
        current().span(dst, size).fill((byte) value);
        return dst;
    }

    public static long memCpy(long dst, long src, long size) {
        var m = current();
        MemorySegment.copy(m.span(src, size), 0, m.span(dst, size), 0, size);
        return dst;
    }

    public void install(String thunk) throws Exception {
        var setter = MethodHandles.lookup().findStatic(
                HcrtMouse.class, "setCallback", MethodType.methodType(long.class, long.class));
        try (var managed = NativeCalls.registerManaged(setter, "J:J")) {
            long relocation = NativeMemory.allocate(Long.BYTES);
            try {
                NativeMemory.store(relocation, managed.handle(), 8);
                Class.forName(thunk)
                        .getMethod("run", long.class, long.class)
                        .invoke(null, relocation, target.handle());
                if (registered != target.handle())
                    throw new AssertionError("Original HMSSet4 did not register");
            } finally {
                NativeMemory.free(relocation);
            }
        }
        try {
            emit(new long[] {0, 0, 0, 0});
            throw new AssertionError("Mouse accepted input before guest state initialization");
        } catch (IllegalStateException expected) {
        }
    }

    public static long setCallback(long token) {
        var m = current();
        if (m.registered != 0 || token != m.target.handle())
            throw new IllegalStateException("Expected one live generated HMSSet4 registration");
        m.registered = token;
        GuestDisplay.setMouseCallback(token);
        return 0;
    }

    private void emit(long[] args) {
        if (!ready || registered == 0)
            throw new IllegalStateException("Guest mouse is not initialized");
        if (!display.postMouse(args[0], args[1], args[2], args[3]) || display.drainInput(1) != 1)
            throw new IllegalStateException("Mouse event was not delivered to the guest");
    }

    private static final long[][] SDL_EVENTS = {{0, 48, 110, 0, 0, 0, 0, 0}, {1, 610, 492, 1, 0, 0, 0, 0},
            {3, 0, 0, 0, -3, 0, 0, 0}, {0, 1600, -30, 0, 0, 0, 0, 0}, {1, 20, 25, 3, 0, 0, 0, 1},
            {0, 20, 25, 0, 0, 17, -23, 1}, {2, 20, 25, 1, 0, 0, 0, 1}, {2, 20, 25, 3, 0, 0, 0, 0}};

    public static void init2() throws Exception {
        var mouse = current();
        if (mouse.registered == 0 || mouse.init2)
            throw new IllegalStateException("Invalid MsInit2 order");
        mouse.guest.getMethod("MsInit2").invoke(null);
        mouse.init2 = true;
    }

    public static void init() throws Exception {
        var mouse = current();
        if (!mouse.init2 || mouse.ready)
            throw new IllegalStateException("Invalid MsInit order");
        mouse.guest.getMethod("MsInit").invoke(null);
        mouse.ready = true;
    }

    /** Test direct input after actual mouse initialization, not counted as KMain. */
    public void exercise() throws Exception {
        if (registered == 0)
            throw new IllegalStateException("Mouse callback not installed");
        var read = guest.getMethod("MouseRead", long.class);
        var resize = guest.getMethod("MouseText", long.class, long.class);
        long prevCols = (long) read.invoke(null, 17L), prevRows = (long) read.invoke(null, 18L);
        try {
            resize.invoke(null, 80L, 60L);
            if (!init2)
                init2();
            if (!ready)
                init();
            var adapter = new GuestDisplay.MouseTransport();
            var view = new GuestDisplay.Viewport(8, 16, 1280, 960);
            for (long[] event : SDL_EVENTS) {
                var action = GuestDisplay.MouseAction.values()[(int) event[0]];
                var source = new GuestDisplay.MouseEvent(action, (int) event[1], (int) event[2],
                        event[3] == 1, (int) event[4], (int) event[5], (int) event[6]);
                var args = adapter.translate(source, view, event[7] != 0);
                System.out.printf("boot-mouse-sdl %d %d %d %d%n", args[0], args[1], args[2], args[3]);
                GuestDisplay.setCaptureMouse(event[7]);
                if (!display.postMouse(source, view) || display.drainInput(1) != 1)
                    throw new IllegalStateException("SDL-style mouse event was not delivered");
                if ((long) read.invoke(null, 14L) != 0)
                    throw new AssertionError("Mouse lock not released");
                var output = new StringBuilder("boot-mouse");
                for (long i = 0; i < 17; i++)
                    output.append(' ').append((long) read.invoke(null, i));
                System.out.println(output);
            }
        } finally {
            resize.invoke(null, prevCols, prevRows);
        }
    }

    @Override
    public void close() {
        if (ACTIVE.get() != this)
            throw new IllegalStateException("Wrong mouse scope");
        try {
            GuestDisplay.setMouseCallback(0);
            target.close();
            arena.close();
        } finally {
            ACTIVE.remove();
        }
    }
}
