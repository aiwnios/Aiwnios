package aiwnios.runtime;

import air.runtime.ModuleBlobs;
import air.runtime.NativeCalls;
import air.runtime.NativeMemory;
import air.runtime.TaskContext;
import java.awt.image.DataBufferInt;
import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.lang.invoke.VarHandle;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HexFormat;
import java.util.List;

/** Java host for the original HolyC graphics code, not a desktop renderer. */
public final class HcrtGraphics implements AutoCloseable {
    private static final ValueLayout.OfLong LONG = ValueLayout.JAVA_LONG_UNALIGNED;
    private static final ValueLayout.OfInt INT = ValueLayout.JAVA_INT_UNALIGNED;
    private static final ValueLayout.OfShort SHORT = ValueLayout.JAVA_SHORT_UNALIGNED;
    private static final ValueLayout.OfByte BYTE = ValueLayout.JAVA_BYTE;
    private static final int WIDTH = 640, HEIGHT = 480;
    private static final ThreadLocal<HcrtGraphics> ACTIVE = new ThreadLocal<>();
    private final Arena arena = Arena.ofShared();
    private final Class<?> guest = Class.forName("HcrtCompiledGraphics");
    private final Class<?> circle = Class.forName("HcrtGamePrimitives");
    private final Class<?> settings = Class.forName("HcrtGameSettings");
    private final long circlePlot;
    private final DataHeap heap = DataHeap.currentOwner();
    private final GuestSpeaker speaker = new GuestSpeaker();
    private final HcrtDevices devices = new HcrtDevices();
    private final MemorySegment gr, winmgr, stdPalette, currentPalette, manager, drawTask, ode, setPalette;
    private final MemorySegment oldMouse, clickOrigin, music, autoComplete, menuEntry, printable;
    private final MemorySegment[] addressableSpans;
    private GuestWindow desktop;
    private HcrtDolDoc.EditorSession editor;
    private HcrtDolDoc.ShellSession shell;
    private HcrtComplete completion;
    private AppContext applications;
    private AppContext coreContext;
    private java.util.concurrent.atomic.AtomicLongArray seth;

    private record AppContext(
            GuestEnvironment environment, HcrtKernel kernel, HcrtKeyboard keyboard, HcrtMouse mouse) {}

    private final List<AutoCloseable> reads = new ArrayList<>();
    private final List<NativeCalls.Registration> registrations = new ArrayList<>();
    private final long cpuBytes, taskBytes;
    private final long adam = HcrtCompilerStartup.adamField();
    private final long cpuAddress = HcrtKeyboard.cpu(), countAddress = HcrtKeyboard.counts(),
                       focusCell = HcrtKeyboard.focus();

    private HcrtGraphics() throws Exception {
        try {
            var bytes = guest.getMethod("GraphicsBytes", long.class);
            gr = arena.allocate((long) bytes.invoke(null, 0L), 8);
            winmgr = arena.allocate((long) bytes.invoke(null, 1L), 8);
            long paletteBytes = (long) bytes.invoke(null, 2L);
            if (paletteBytes != 128)
                throw new IllegalStateException("Unexpected HolyC palette ABI");
            stdPalette = arena.allocate(paletteBytes, 8);
            currentPalette = arena.allocate(paletteBytes, 8);
            manager = arena.allocate(8, 8);
            drawTask = arena.allocate(8, 8);
            ode = arena.allocate(8, 8);
            setPalette = arena.allocate(8, 8);
            cpuBytes = (long) bytes.invoke(null, 3L);
            taskBytes = (long) bytes.invoke(null, 4L);
            oldMouse = arena.allocate((long) bytes.invoke(null, 5L), 8);
            clickOrigin = arena.allocate((long) bytes.invoke(null, 6L), 8);
            music = arena.allocate((long) bytes.invoke(null, 7L), 8);
            try (var in = HcrtGraphics.class.getResourceAsStream("/hcrt-music.bin")) {
                if (in == null)
                    throw new IllegalStateException("Absent HolyC music defaults");
                var initial = in.readNBytes(Math.toIntExact(music.byteSize() + 1));
                if (initial.length != music.byteSize())
                    throw new IllegalStateException("Unexpected HolyC music ABI");
                music.copyFrom(MemorySegment.ofArray(initial));
            }
            autoComplete = arena.allocate((long) bytes.invoke(null, 8L), 8);
            menuEntry = arena.allocate(Long.BYTES, Long.BYTES);
            printable = arena.allocate(16L * Integer.BYTES, Integer.BYTES);
            addressableSpans = new MemorySegment[] {gr, winmgr, stdPalette, currentPalette, manager, drawTask,
                    ode, setPalette, oldMouse, clickOrigin, music, autoComplete, menuEntry, printable};
            if (cpuBytes != 64L * 272)
                throw new IllegalStateException("Unexpected HolyC CPU ABI");
            register("PaletteSetStd", 0);
            register("DCTransform", 4);
            register("DCLighting", 5);
            register("SCRoutine", 1);
            register("GraphicsMenuOverlay", 1);
            var plot = MethodHandles.publicLookup().findStatic(circle, "GrLinePlot",
                    MethodType.methodType(long.class, long.class, long.class, long.class, long.class));
            var callback = NativeCalls.registerManaged(plot, "JJJJ:J");
            registrations.add(callback);
            circlePlot = callback.handle();
            var raster = Class.forName("HcrtRaster3D");
            var point = MethodType.methodType(long.class, long.class, long.class, long.class, long.class);
            for (String name : List.of("GrLinePlot0", "GrPlot3"))
                registrations.add(NativeCalls.registerManaged(
                        MethodHandles.publicLookup().findStatic(raster, name, point), "JJJJ:J"));
        } catch (Exception | Error failure) {
            close();
            throw failure;
        }
    }

    private void register(String name, int arity) throws ReflectiveOperationException {
        Class<?>[] in = new Class<?>[arity];
        Arrays.fill(in, long.class);
        var target =
                MethodHandles.publicLookup().findStatic(guest, name, MethodType.methodType(void.class, in));
        registrations.add(NativeCalls.registerManaged(
                MethodHandles.filterReturnValue(target, MethodHandles.constant(long.class, 0L)),
                "J".repeat(arity) + ":J"));
    }

    private static HcrtGraphics active() {
        HcrtGraphics g = ACTIVE.get();
        if (g == null || DataHeap.currentOwner() != g.heap)
            throw new IllegalStateException("No bound HolyC graphics host");
        return g;
    }

    private void invoke(String method) throws Exception {
        guest.getMethod(method).invoke(null);
    }

    private long inspect(long field) throws Exception {
        return (long) guest.getMethod("GraphicsInspect", long.class).invoke(null, field);
    }

    public static void run(HcrtTaskRuntime task, HcrtCompilerStartup compiler, GuestEnvironment environment,
            GuestHostIO.Task adamIo, HcrtKeyboard keyboard, HcrtMouse mouse) throws Exception {
        if (ACTIVE.get() != null)
            throw new IllegalStateException("Nested HolyC graphics host");
        try (var g = new HcrtGraphics(); var strings = task.stringScope().registerModule(g.guest);
                var sources = compiler.registerModuleBlobs(g.guest)) {
            ACTIVE.set(g);
            try {
                g.invoke("InitCPUs");
                g.invoke("GraphicsLoadPalette");
                g.invoke("GraphicsInitOldMouse");
                g.invoke("GraphicsPrintableInit");
                g.invoke("GrInit1");
                g.invoke("GrInit2");
                g.invoke("GrSetUpTables");
                g.guest.getMethod("GraphicsInitManager", long.class).invoke(null, TaskContext.load(0, 0xf0));
                g.invoke("GraphicsOpen");
                g.invoke("PaletteSetStd");
                String first = g.frame(environment.display());
                g.toggleFont(environment.display(), keyboard);
                try {
                    String second = g.frame(environment.display());
                    if (first.equals(second))
                        throw new AssertionError("Guest font input did not change actual pixels");
                    System.out.printf("boot-graphics-frame 0 %s%nboot-graphics-frame 1 %s%n", first, second);
                } finally {
                    g.toggleFont(environment.display(), keyboard);
                }
                for (long i = 0; i < 9; i++)
                    System.out.printf("boot-graphics %d %d%n", i, g.inspect(i));
                long jobs = (long) g.guest.getMethod("GraphicsJobsCheck").invoke(null);
                if (jobs != 5)
                    throw new AssertionError("Guest job queue did not deliver messages");
                System.out.printf("boot-graphics-jobs %d%n", jobs);
                var rng = g.circle.getMethod("GameRandomCheck", long.class);
                System.out.printf("boot-graphics-random %d %d %d%n", rng.invoke(null, 1L),
                        rng.invoke(null, -37L), rng.invoke(null, 0x123456789abcdef0L));
                var math = g.circle.getMethod("GameMathCheck", long.class);
                System.out.printf("boot-graphics-math %016X %016X %016X %016X%n", math.invoke(null, 0L),
                        math.invoke(null, 1L), math.invoke(null, 2L), math.invoke(null, 3L));
                System.out.println(HcrtMatrix.verify());
                System.out.println(HcrtRaster.verify());
                System.out.println(HcrtRaster.verifyMesh());
                System.out.println("boot-graphics-device " + g.devices.verify());
                System.out.println(HcrtSprite.verify());
                System.out.printf("boot-graphics-circle %s%n", g.circleDigest());
                var gameSettings = g.settings.getMethod("GameSettingsCheck");
                System.out.printf("boot-graphics-settings %d%n", gameSettings.invoke(null));
                if (Boolean.getBoolean("hcrt.doldoc"))
                    HcrtDolDoc.verify(task, compiler, environment);
                if (g.inspect(11) != 1)
                    throw new AssertionError("Graphics ran without original InitCPUs state");
                var menu = g.guest.getMethod("GraphicsMenuFixture", long.class, long.class);
                long menuStatus = (long) menu.invoke(null, 1L, 0L);
                if (menuStatus != 1 && menuStatus != 2)
                    throw new IllegalStateException("Boot menu requires an unused guest menu slot");
                try {
                    System.out.printf("boot-graphics-menu %s%n", g.menuDigest(menu));
                    boolean opening = Boolean.getBoolean("hcrt.graphicsWelcome");
                    if (!opening && Boolean.getBoolean("hcrt.doldocWelcomeProof"))
                        HcrtDolDoc.verifyWelcome(task, compiler, environment);
                    var reader = opening ? HcrtDolDoc.bundledWelcome() : HcrtDolDoc.localSource();
                    boolean editing = reader != null || Boolean.getBoolean("hcrt.graphicsDoc");
                    boolean shell = Boolean.getBoolean("hcrt.graphicsShell");
                    try (var window = Boolean.getBoolean("hcrt.graphicsWindow")
                                    ? GuestWindow.open(environment.display(),
                                              shell ? "Aiwnios HolyC shell"
                                                      : reader != null ? reader.title()
                                                      : editing        ? "Aiwnios HolyC DolDoc"
                                                                       : "Aiwnios native HolyC frame")
                                    : null;
                            var editor = editing && !shell
                                    ? new HcrtDolDoc.EditorSession(task, compiler, environment, reader)
                                    : null;
                            var terminal = shell&& window != null
                                    ? new HcrtDolDoc.ShellSession(
                                              task, () -> !window.closeRequested(), reader)
                                    : null) {
                        g.editor = editor;
                        g.shell = terminal;
                        if (terminal != null && reader != null)
                            g.completion = new HcrtComplete(task, g.arena);
                        try {
                            g.verifyScheduled(task, environment, adamIo, keyboard, mouse, window, first);
                        } finally {
                            g.editor = null;
                            g.shell = null;
                            g.completion = null;
                        }
                    }
                } finally {
                    menu.invoke(null, menuStatus == 2 ? 3L : 0L, 0L);
                }
            } finally {
                ACTIVE.remove();
            }
        }
    }

    private void toggleFont(GuestDisplay display, HcrtKeyboard keyboard) throws Exception {
        long prior = HcrtKernel.currentFont();
        long scan = keyboard.keyScan('f', true);
        if (!display.postKey('f', scan) || display.drainInput(1) != 1)
            throw new IllegalStateException("Could not deliver the real font event");
        keyboard.pump();
        long word = DataHeap.calloc(8, 0);
        if (word == 0)
            throw new OutOfMemoryError("Graphics key result");
        try {
            if (keyboard.routeKeys(word, ignored -> {}) != 1 || HcrtKernel.currentFont() == prior)
                throw new AssertionError("HolyC keyboard did not swap the guest font");
        } finally {
            DataHeap.free(word);
        }
    }

    private String circleDigest() throws Exception {
        var dcNew = guest.getMethod("DCNew", long.class, long.class, long.class, long.class);
        long address = (long) dcNew.invoke(null, 64L, 64L, 0L, 0L);
        try {
            guest.getMethod("DCFill", long.class, long.class).invoke(null, address, 0L);
            circle.getMethod("CircleRaster", long.class).invoke(null, address);
            long pixels = (long) circle.getMethod("CirclePixels", long.class).invoke(null, address);
            byte[] data = heap.allocation(pixels).asSlice(0L, 64 * 64).toArray(BYTE);
            return HexFormat.of().formatHex(MessageDigest.getInstance("SHA-256").digest(data));
        } finally {
            guest.getMethod("DCDel", long.class).invoke(null, address);
        }
    }

    private String menuDigest(java.lang.reflect.Method menu) throws Exception {
        var dcNew = guest.getMethod("DCNew", long.class, long.class, long.class, long.class);
        long address = (long) dcNew.invoke(null, (long) WIDTH, (long) HEIGHT, 0L, 0L);
        try {
            guest.getMethod("DCFill", long.class, long.class).invoke(null, address, 1L);
            long pixels = (long) menu.invoke(null, 2L, address);
            if (pixels == 0)
                throw new AssertionError("Original menu did not select File > Save");
            byte[] paletteIndices = heap.allocation(pixels).asSlice(0L, WIDTH * HEIGHT).toArray(BYTE);
            return HexFormat.of().formatHex(MessageDigest.getInstance("SHA-256").digest(paletteIndices));
        } finally {
            guest.getMethod("DCDel", long.class).invoke(null, address);
        }
    }

    private String frame(GuestDisplay display) throws Exception {
        invoke("GraphicsWriteSample");
        long old = display.frameNumber();
        guest.getMethod("WinMgrRenderFrame").invoke(null);
        if (display.frameNumber() != old + 1 || inspect(13) != 0)
            throw new IllegalStateException("Original window refresh did not present a frame");
        byte[] paletteIndices = heap.allocation(inspect(9)).asSlice(0L, WIDTH * HEIGHT).toArray(BYTE);
        int[] presented = ((DataBufferInt) display.image().getRaster().getDataBuffer()).getData();
        for (int i = 0; i < presented.length; i++) {
            long color = currentPalette.getAtIndex(LONG, paletteIndices[i] & 15);
            int rgb = (int) ((color >>> 32) & 65535) / 257 << 16 | (int) ((color >>> 16) & 65535) / 257 << 8
                    | (int) (color & 65535) / 257;
            if (rgb != presented[i])
                throw new AssertionError("Presented color differs at pixel " + i);
        }
        return HexFormat.of().formatHex(MessageDigest.getInstance("SHA-256").digest(paletteIndices));
    }

    /** Run the original WinMgr bootstrap and frame service as a real scheduled
     * guest child, with the temporary fixture's task queue reaped on exit. */
    private void verifyScheduled(HcrtTaskRuntime task, GuestEnvironment environment, GuestHostIO.Task adamIo,
            HcrtKeyboard keyboard, HcrtMouse mouse, GuestWindow window, String expected) throws Exception {
        var scheduled = new ScheduledFrame(
                this, task, environment, adamIo, HcrtKernel.boundKernel(), keyboard, mouse, window);
        scheduled.run(expected);
    }

    private record ScheduledFrame(HcrtGraphics graphics, HcrtTaskRuntime task, GuestEnvironment environment,
            GuestHostIO.Task adamIo, HcrtKernel kernel, HcrtKeyboard keyboard, HcrtMouse mouse,
            GuestWindow window) {
        private static final long FS = 0xf0;
        private static final MethodType ENTRY = MethodType.methodType(void.class, long.class);

        private static final class Verification {
            final long adam;
            long child, shell;
            int frames;
            long inputJobs, inputKinds;
            boolean finished;
            String hash;

            Verification(long adam) {
                this.adam = adam;
            }
        }

        void run(String expected) throws Exception {
            var check = new Verification(TaskContext.load(0, FS));
            try {
                var lookup = MethodHandles.lookup();
                var root = MethodHandles.insertArguments(
                        lookup.findVirtual(ScheduledFrame.class, "launch",
                                      ENTRY.insertParameterTypes(0, Verification.class))
                                .bindTo(this),
                        0, check);
                var manager = MethodHandles.insertArguments(
                        lookup.findVirtual(ScheduledFrame.class, "render",
                                      ENTRY.insertParameterTypes(0, Verification.class))
                                .bindTo(this),
                        0, check);
                var shell = graphics.shell == null
                        ? null
                        : MethodHandles.insertArguments(
                                  lookup.findVirtual(ScheduledFrame.class, "shell",
                                                ENTRY.insertParameterTypes(0, Verification.class))
                                          .bindTo(this),
                                  0, check);
                int count = shell == null ? 1 : Integer.getInteger("aiwnios.mpCnt", 1);
                if (count < 1 || count > 8)
                    throw new IllegalArgumentException("Expected 1..8 guest CPUs");
                long[] cpus = new long[count];
                for (int i = 0; i < count; i++)
                    cpus[i] = graphics.cpuAddress + i * (graphics.cpuBytes / 64);
                graphics.seth = new java.util.concurrent.atomic.AtomicLongArray(count);
                graphics.seth.set(0, check.adam);
                HcrtDynamicSpawn.runManaged(task, root, manager, shell, cpus);
                if (check.frames < 1 || (window == null && check.frames != 1) || !expected.equals(check.hash)
                        || TaskContext.load(0, FS) != check.adam
                        || graphics.manager.get(LONG, 0) != check.adam)
                    throw new AssertionError(
                            "Scheduled WinMgr did not present and restore the expected guest view: "
                            + check.hash);
                System.out.printf("boot-graphics-manager %d %s%n", check.frames, check.hash);
                if (window != null)
                    System.out.printf("boot-graphics-input-jobs %d %d%n", check.inputJobs, check.inputKinds);
            } catch (Exception e) {
                throw e;
            } catch (Error e) {
                throw e;
            } catch (Throwable t) {
                throw new IllegalStateException("Scheduled window manager failed", t);
            }
        }

        private void launch(Verification check, long target) throws Throwable {
            long taskName = DataHeap.calloc(11, check.adam);
            if (taskName == 0)
                throw new OutOfMemoryError("Window Mgr task name");
            try {
                // The early boot checks run with the bootstrap processor only.
                // Bring up APs before any other task can observe the desktop.
                if (GuestScheduler.cpuCount() > 1) {
                    graphics.coreContext = new AppContext(environment, kernel, keyboard, mouse);
                    ACTIVE.set(graphics);
                    try (var platform = environment.enter(adamIo)) {
                        graphics.invoke("InitCPUs");
                    } finally {
                        ACTIVE.remove();
                    }
                }
                task.data().allocation(taskName).setString(0, "Window Mgr");
                check.child =
                        HcrtDynamicSpawn.spawn(target, 0, taskName, -1, check.adam, 0, task.runnableFlag());
                if (check.child == 0 || check.child == check.adam)
                    throw new IllegalStateException("Window manager needs a separate live task");
                GuestScheduler.yieldTask();
                if (window == null) {
                    try (var platform = environment.enter(adamIo)) {
                        var verify = graphics.circle.getMethod("SleepCheck", long.class);
                        if ((long) verify.invoke(null, 0L) != 7 || (long) verify.invoke(null, 1L) != 7)
                            throw new AssertionError(
                                    "HolyC Sleep did not restore idle or respect wake_jiffy");
                        System.out.println("boot-sleep HolyC CTask wake_jiffy and both idle states verified");
                    }
                }
                if (window != null) {
                    try (var platform = environment.enter(adamIo); var core = kernel.enterWorker();
                            var keys = keyboard.enterWorker(); var pointer = mouse.enterWorker();
                            var editorScope = graphics.editor == null ? null : graphics.editor.enter()) {
                        ACTIVE.set(graphics);
                        try {
                            if (graphics.editor != null)
                                graphics.editor.attach();
                            if (graphics.shell != null) {
                                long name = DataHeap.calloc(16, check.adam);
                                if (name == 0)
                                    throw new OutOfMemoryError("HolyC shell task name");
                                try {
                                    task.data().allocation(name).setString(0, "HolyC Shell");
                                    check.shell = HcrtDynamicSpawn.spawn(HcrtDynamicSpawn.shellTarget(), 0,
                                            name, -1, check.adam, 0, task.runnableFlag());
                                    if (check.shell == 0)
                                        throw new IllegalStateException("Could not spawn guest shell");
                                } finally {
                                    DataHeap.free(name);
                                }
                            }
                            long words = DataHeap.calloc(2 * Long.BYTES, check.adam);
                            if (words == 0)
                                throw new OutOfMemoryError("Guest message arguments");
                            try {
                                var drain = graphics.guest.getMethod("GraphicsDrainJobs", long.class);
                                while (!window.closeRequested() && !check.finished) {
                                    environment.display().drainInput(128);
                                    observeJobs(check, (long) drain.invoke(null, words));
                                    GuestScheduler.sleepMillis(25);
                                }
                                observeJobs(check, (long) drain.invoke(null, words));
                            } finally {
                                DataHeap.free(words);
                            }
                        } finally {
                            try {
                                if (graphics.editor != null)
                                    graphics.editor.detach();
                            } finally {
                                ACTIVE.remove();
                            }
                        }
                    }
                }
            } finally {
                DataHeap.free(taskName);
            }
        }

        private void shell(Verification check, long ignored) throws Throwable {
            if (TaskContext.load(0, FS) != check.shell || ACTIVE.get() != null)
                throw new IllegalStateException("Shell did not run as its own guest task");
            var io = environment.io().newTask(task.data(), 'T');
            var terminal = graphics.shell;
            try (var platform = environment.enter(io); var core = kernel.enterWorker();
                    var keys = keyboard.enterWorker(check.shell); var pointer = mouse.enterWorker();
                    var doc = terminal.enter(); var strings = GuestStrings.enter(task.data())) {
                ACTIVE.set(graphics);
                graphics.applications = new AppContext(environment, kernel, keyboard, mouse);
                try {
                    terminal.registerStrings(strings);
                    terminal.attach();
                    try {
                        terminal.run(environment);
                        terminal.reportProof();
                    } finally {
                        terminal.detach();
                    }
                } finally {
                    // runSession has retired the application and its queued
                    // callbacks. Join APs before the boot task reaps their heaps.
                    for (int i = 1; i < graphics.seth.length(); i++)
                        GuestScheduler.stopTask(graphics.seth.get(i), true);
                    graphics.applications = null;
                    ACTIVE.remove();
                }
            }
        }

        private static void observeJobs(Verification check, long packed) {
            check.inputJobs += packed & 0xffffffffL;
            check.inputKinds |= packed >>> 32;
        }

        private void render(Verification check, long ignored) throws Exception {
            if (TaskContext.load(0, FS) != check.child || ACTIVE.get() != null)
                throw new IllegalStateException("Window manager was not selected as its own task");
            var io = environment.io().newTask(task.data(), 'T');
            try (var platform = environment.enter(io); var core = kernel.enterWorker();
                    var keys = keyboard.enterWorker(check.child); var pointer = mouse.enterWorker();
                    var editorScope = graphics.editor == null ? null : graphics.editor.enter()) {
                ACTIVE.set(graphics);
                try {
                    long visible = (long) graphics.guest.getMethod("GraphicsSpawnedSetup", long.class)
                                           .invoke(null, check.adam);
                    try {
                        if (graphics.inspect(12) != 1)
                            throw new AssertionError("Original WinMgr startup did not bind the task");
                        check.hash = graphics.frame(environment.display());
                        check.frames++;
                        if (window != null) {
                            long startFrame = environment.display().frameNumber();
                            graphics.desktop = window;
                            try {
                                graphics.invoke("WinMgrTaskLoop");
                                throw new IllegalStateException(
                                        "Original WinMgrTaskLoop returned unexpectedly");
                            } catch (java.lang.reflect.InvocationTargetException failure) {
                                if (!(failure.getCause() instanceof DesktopClosed))
                                    throw failure;
                            } finally {
                                graphics.desktop = null;
                                check.frames +=
                                        Math.toIntExact(environment.display().frameNumber() - startFrame);
                            }
                        }
                    } finally {
                        graphics.guest.getMethod("GraphicsSpawnedCleanup", long.class, long.class)
                                .invoke(null, check.adam, visible);
                    }
                } finally {
                    check.finished = true;
                    ACTIVE.remove();
                }
            }
        }
    }

    // Only graphics-owned storage and scoped DataHeap blocks can enter these host APIs.
    private DataHeap.View span(long address) {
        for (MemorySegment s : addressableSpans) {
            long off = address - s.address();
            if (Long.compareUnsigned(off, s.byteSize()) < 0)
                return heap.view(s.asSlice(off));
        }
        var mouse = HcrtMouse.stateTail(address);
        return mouse != null ? heap.view(mouse) : heap.viewTail(address);
    }

    private DataHeap.View required(long address, long size) {
        var s = span(address);
        if (s == null)
            throw new IllegalArgumentException("Unowned guest graphics address");
        return s.asSlice(0, size);
    }

    private byte[] cString(long address) {
        var blob = ModuleBlobs.readCString(guest, address);
        if (blob != null)
            return blob;
        var span = span(address);
        if (span != null) {
            byte[] bytes = span.cString(1L << 20, false);
            if (bytes != null)
                return bytes;
        }
        throw new IllegalArgumentException("Invalid guest graphics string");
    }

    /** AOT GrUpdateTaskWin creates and retires this alias itself. */
    public static AutoCloseable applicationWindow(long task, long dc) {
        var g = ACTIVE.get();
        if (g == null || g.applications == null || g.heap != DataHeap.currentOwner()
                || g.manager.get(LONG, 0) != TaskContext.load(0, 0xf0) || g.drawTask.get(LONG, 0) != task)
            return null;
        return g.devices.borrowWindow(task, dc);
    }

    public static long createDevice(long width, long height, long task, long blank) throws Throwable {
        return active().devices.create(width, height, task, blank);
    }

    public static long aliasDevice(long dc, long task) throws Throwable {
        return active().devices.alias(dc, task);
    }

    public static void deleteDevice(long dc) throws Throwable {
        active().devices.delete(dc);
    }

    public static long allocateDeviceDepth(long dc) throws Throwable {
        return active().devices.allocateDepth(dc);
    }

    public static long resetDeviceDepth(long dc) throws Throwable {
        return active().devices.resetDepth(dc);
    }

    public static long grPrintText(long dc, long x, long y, byte[] rendered) throws Throwable {
        if (x < -(1L << 20) || x > (1L << 20) || y < -(1L << 20) || y > (1L << 20))
            throw new IllegalArgumentException("HolyC raster coordinates exceed supported extent");
        var g = active();
        dc = HcrtRaster.context(false, dc);
        try (var scratch = Arena.ofConfined()) {
            // GrPutS looks ahead for DolDoc offset commands using a U32 load.
            var str = scratch.allocate(rendered.length + 8L);
            MemorySegment.copy(MemorySegment.ofArray(rendered), 0, str, 0, rendered.length);
            var put = MethodHandles.publicLookup().findStatic(g.guest, "GrPutS",
                    MethodType.methodType(long.class, long.class, long.class, long.class, long.class));
            return (long) put.invokeExact(dc, x, y, str.address());
        }
    }

    public static void fillDevice(long dc, long color) throws Throwable {
        active().devices.fill(dc, color);
    }

    private long readCounts(long address, int mode) {
        // A guest may poll cnts.jiffies for a render deadline without yielding
        // to the keyboard pump. Refresh the first I64, including subword reads.
        if (address == countAddress && (mode & 15) == Long.BYTES)
            return GuestHostIO.ticksMillis();
        if (address - countAddress < Long.BYTES)
            NativeMemory.store(countAddress, GuestHostIO.ticksMillis(), Long.BYTES);
        return NativeMemory.load(address, mode);
    }

    public static java.util.Map<String, Long> promptGlobals() throws Exception {
        if (ACTIVE.get() == null)
            return java.util.Map.of();
        var g = active();
        if (g.reads.isEmpty()) {
            DataHeap.jiffiesClock = GuestHostIO::ticksMillis;
            DataHeap.jiffiesAddress = g.countAddress;
            var bytes = g.guest.getMethod("GraphicsBytes", long.class);
            g.reads.add(g.heap.publishReadOnly(g.winmgr.address(), g.winmgr.byteSize(), NativeMemory::load));
            g.reads.add(g.heap.publishReadOnly(g.countAddress, (long) bytes.invoke(null, 9L), g::readCounts));
            // Gs points at the current CCPU in the 64-entry boot array.
            g.reads.add(g.heap.publishReadOnly(
                    g.cpuAddress, (g.cpuBytes / 64) * GuestScheduler.cpuCount(), NativeMemory::load));
            g.reads.add(g.heap.publishScalars(g.music));
            for (var pointer : List.of(g.drawTask, g.manager))
                g.reads.add(
                        g.heap.publishReadOnly(pointer.address(), pointer.byteSize(), NativeMemory::load));
            g.reads.add(g.heap.publishReadOnly(g.gr.address(), g.gr.byteSize(), NativeMemory::load));
            g.reads.add(
                    g.heap.publishReadOnly(g.oldMouse.address(), g.oldMouse.byteSize(), NativeMemory::load));
            long mouse = HcrtMouse.mouse();
            g.reads.add(
                    g.heap.publishReadOnly(mouse, HcrtMouse.stateTail(mouse).byteSize(), NativeMemory::load));
            g.reads.add(g.heap.publishReadOnly(
                    HcrtKeyboard.keyboard(), HcrtKeyboard.keyboardBytes(), NativeMemory::load));
        }
        return java.util.Map.ofEntries(java.util.Map.entry("winmgr", g.winmgr.address()),
                java.util.Map.entry("cnts", g.countAddress), java.util.Map.entry("music", g.music.address()),
                java.util.Map.entry("gr", g.gr.address()), java.util.Map.entry("ms", HcrtMouse.mouse()),
                java.util.Map.entry("old_ms", g.oldMouse.address()),
                java.util.Map.entry("kbd", HcrtKeyboard.keyboard()),
                java.util.Map.entry("sys_task_being_scrn_updated", g.drawTask.address()),
                java.util.Map.entry("sys_winmgr_task", g.manager.address()));
    }

    public static boolean isActive() {
        return ACTIVE.get() != null;
    }

    public static long graphics() {
        return active().gr.address();
    }

    public static long winmgr() {
        return active().winmgr.address();
    }

    public static long oldMouse() {
        return active().oldMouse.address();
    }

    public static long clickOrigin() {
        return active().clickOrigin.address();
    }

    public static long music() {
        return active().music.address();
    }

    public static long autoComplete() {
        return active().autoComplete.address();
    }

    public static long menuEntry() {
        return active().menuEntry.address();
    }

    public static long printable() {
        return active().printable.address();
    }

    public static long stdPalette() {
        return active().stdPalette.address();
    }

    public static long currentPalette() {
        return active().currentPalette.address();
    }

    public static long manager() {
        return active().manager.address();
    }

    public static long drawingTask() {
        return active().drawTask.address();
    }

    public static long odeFactor() {
        return active().ode.address();
    }

    public static long setStdPalette() {
        return active().setPalette.address();
    }

    public static long PaletteSetStd() {
        return active().registrations.get(0).handle();
    }

    public static long DCTransform() {
        return active().registrations.get(1).handle();
    }

    public static long DCLighting() {
        return active().registrations.get(2).handle();
    }

    public static long SCRoutine() {
        return active().registrations.get(3).handle();
    }

    public static long GraphicsMenuOverlay() {
        return active().registrations.get(4).handle();
    }

    // The ordered startup probe holds target_fps immediately before cnts.
    public static long counts() {
        return active().countAddress;
    }

    public static long cpu() {
        return active().cpuAddress;
    }

    public static long adamField() {
        return active().adam;
    }

    public static long focus() {
        return active().focusCell;
    }

    public static long targetFps() {
        return counts() - Long.BYTES;
    }

    public static long defineList(long name, long data) throws Exception {
        return HcrtCompilerStartup.defineList(name, data);
    }

    public static long isValidPtr(long address) {
        var g = ACTIVE.get();
        if (address == 0)
            return 0;
        var currentHeap = (g != null && DataHeap.currentOwner() == g.heap) ? g.heap : DataHeap.currentOwner();
        long minBytes = g != null ? g.taskBytes : 1L;
        try {
            return currentHeap.payloadSize(address) >= minBytes ? 1 : 0;
        } catch (IllegalArgumentException notLive) {
            return 0;
        }
    }

    public static void free(long address) {
        if (address != 0)
            DataHeap.currentOwner().kernelFree(address);
    }

    /** JobQue targets the actual Seth task published by that CPU's bootstrap. */
    public static long queueWorker(long cpu) {
        var g = active();
        if (cpu < 0 || cpu >= GuestScheduler.cpuCount() || g.applications == null
                || TaskContext.load(1, 0xf8) != GuestScheduler.cpuAddress(GuestScheduler.cpuIndex()))
            throw new IllegalArgumentException("JobQue requires an active guest CPU");
        long task = g.seth.get((int) cpu);
        if (task == 0)
            throw new IllegalStateException("Guest queue worker not initialized");
        return task;
    }

    public static void awake(long cpu) {
        GuestScheduler.wakeTask(queueWorker(cpu));
    }

    public static long memSet(long dst, long value, long size) {
        NativeMemory.setFast(dst, value, size);
        return dst;
    }

    public static long memSetU16(long dst, long value, long count) {
        NativeMemory.fillU16(dst, value, count);
        return dst;
    }

    public static long memSetU32(long dst, long value, long count) {
        NativeMemory.fillU32(dst, value, count);
        return dst;
    }

    public static long memCpy(long dst, long src, long count) {
        NativeMemory.copyFast(dst, src, count);
        return dst;
    }

    public static long strCmp(long a, long b) {
        if (a == b)
            return 0;
        for (long i = 0;; i++) {
            int ca = (int) NativeMemory.loadU8(a + i);
            int cb = (int) NativeMemory.loadU8(b + i);
            if (ca != cb)
                return ca - cb;
            if (ca == 0)
                return 0;
        }
    }

    public static double seconds() {
        return GuestHostIO.ticksMicros() / 1_000_000.0;
    }

    public static double lowPass(double rate, double prior, double sample, double dt) {
        double f = Math.exp(-rate * dt);
        return prior * f + sample * (1.0 - f);
    }

    public static void pause() {
        VarHandle.fullFence();
        Thread.onSpinWait();
    }

    public static long isCmdLineMode2() {
        return 0;
    }

    public static void termSize(long cols, long rows) {
        textMode();
    }

    public static void setTerminalSize(long cols, long rows) {
        textMode();
    }

    public static void textMode() {
        throw new UnsupportedOperationException("Native TUI presenter not used in Java graphics");
    }

    public static void unsupportedExit() {
        throw new UnsupportedOperationException("Guest job Exit is not bound to this graphics service");
    }

    public static long circlePlotHandle() {
        return active().circlePlot;
    }

    public static long thinPlotHandle() {
        return active().registrations.get(6).handle();
    }

    public static long plot3Handle() {
        return active().registrations.get(7).handle();
    }

    static long defaultRasterContext(long offset) {
        return active().gr.get(LONG, offset);
    }

    /** HolyC has already stored the guest deadline; park only its active task. */
    public static void waitUntilTicks(long wakeJiffy) {
        GuestScheduler.sleepMillis(wakeJiffy - GuestHostIO.ticksMillis());
    }

    public static long settingsCmdLine() {
        return active().desktop == null ? 1 : 0;
    }

    public static void settingsTone(long frequency) {
        active().speaker.tone(TaskContext.load(0, 0xf0), frequency);
    }

    public static long menuLiteral(long cc) throws Throwable {
        var g = active();
        var name = MethodHandles.publicLookup().findStatic(
                g.settings, "JvmMenuName", MethodType.methodType(long.class, long.class));
        long address = (long) name.invokeExact(cc);
        if (address == 0)
            return HcrtDolDoc.literal(cc);
        var constant = MethodHandles.lookup().findStatic(Class.forName("aiwnios.runtime.KernelTypes"),
                "integerLiteral", MethodType.methodType(long.class, String.class));
        long value = (long) constant.invokeExact(
                new String(g.cString(address), java.nio.charset.StandardCharsets.US_ASCII));
        HcrtDolDoc.lex(cc);
        return value;
    }

    public static void menuError(long cc, long message) {
        var bytes = ModuleBlobs.readCString(active().settings, message);
        throw new IllegalArgumentException(bytes == null
                        ? "Invalid HolyC menu"
                        : new String(bytes, java.nio.charset.StandardCharsets.US_ASCII).strip());
    }

    /** The native scheduler replaces a focused task's saved IP with Break.
     * Here resume at a cooperative boundary, after guest code has restored
     * its idle state. Do not steal a break from another task or consume it
     * while delivery is locked. The keyboard owns the actual KBCb flag. */
    public static void applicationCheckpoint(
            long bit, long taskFlags, long deferred, long inhibit, long noFocus) {
        var g = ACTIVE.get();
        if (g == null || g.applications == null)
            return;
        long flags = HcrtKeyboard.breakFlags();
        if ((NativeMemory.load(flags, 8) & (1L << bit)) == 0)
            return;
        long self = TaskContext.load(0, 0xf0);
        if (self == 0 || NativeMemory.load(g.focusCell, 8) != self)
            return;
        var task = DataHeap.currentOwner().allocation(self);
        if ((task.get(INT, taskFlags) & deferred) != 0 || (task.get(INT, inhibit) & noFocus) != 0)
            return;
        // Locked BTR uses the same native word and CAS as generated KBCb.
        if (NativeMemory.bitOp(flags, bit, 5) != 0)
            GuestExceptions.raise(0x6b61657242L, 0); // 'Break', low byte first
    }

    public static void settingsPutExcept(long caught) throws Exception {
        var message = "Except: 0x" + Long.toHexString(GuestExceptions.code()) + "\n";
        var g = active();
        if (g.shell != null)
            for (int i = 0; i < message.length(); i++)
                g.applicationEcho(message.charAt(i));
        GuestExceptions.put(caught);
    }

    public static void settingsExit() {
        GuestScheduler.stopTask(TaskContext.load(0, 0xf0), false);
        throw new IllegalStateException("Guest Exit requires an active task");
    }

    public static void settingsLyric(long word) throws Exception {
        var g = active();
        for (byte b : g.cString(word))
            g.applicationEcho(Byte.toUnsignedInt(b));
    }

    public static void settingsPlay(long score, long words) throws Throwable {
        var g = active();
        // The original AOT Play reads raw guest pointers. Validate the entire
        // live call's input before crossing from the checked prompt stack.
        byte[] notes = g.cString(score);
        for (int i = 0; i < notes.length;) {
            int c = Byte.toUnsignedInt(notes[i++]);
            if (c == 'M') {
                if (i < notes.length && musicDigit(notes[i]))
                    i++;
                if (i < notes.length && notes[i] == '/')
                    i++;
                if (i < notes.length && musicDigit(notes[i]))
                    i++;
            } else if (c >= 'A' && c <= 'Z') {
                if (c < 'H' && i < notes.length && (notes[i] == '#' || notes[i] == 'b'))
                    i++;
            } else if (!musicDigit(c) && "(whqest.".indexOf(c) < 0) {
                throw new IllegalArgumentException("Invalid HolyC score");
            }
        }
        if (words != 0) {
            var list = g.heap.viewTail(words);
            if (list == null || list.byteSize() < 2)
                throw new IllegalArgumentException("Invalid HolyC lyrics list");
            long len = Math.min(list.byteSize(), 1L << 20);
            long i = 1;
            for (; i < len; i++)
                if (list.get(BYTE, i - 1) == 0 && list.get(BYTE, i) == 0)
                    break;
            if (i == len)
                throw new IllegalArgumentException("Unterminated HolyC lyrics list");
        }
        var play = MethodHandles.publicLookup().findStatic(
                g.settings, "Play", MethodType.methodType(void.class, long.class, long.class));
        play.invokeExact(score, words);
    }

    private static boolean musicDigit(int c) {
        return c >= '0' && c <= '9';
    }

    static HcrtComplete completion() {
        var ac = active().completion;
        if (ac == null)
            throw new IllegalStateException("AutoComplete requires the full desktop");
        return ac;
    }

    static MethodHandle completionEntry() throws Exception {
        var g = active();
        if (g.applications == null)
            throw new IllegalStateException("No live desktop application scope");
        var type = MethodType.methodType(void.class, AppContext.class, GuestHostIO.Task.class, long.class);
        var target = MethodHandles.lookup().findVirtual(HcrtGraphics.class, "runCompletion", type).bindTo(g);
        return MethodHandles.insertArguments(target, 0, g.applications, GuestHostIO.forkCurrent());
    }

    private void runCompletion(AppContext context, GuestHostIO.Task io, long arg) throws Throwable {
        long self = TaskContext.load(0, 0xf0);
        if (ACTIVE.get() != null || self == 0)
            throw new IllegalStateException("Expected a fresh completion task");
        try (var platform = context.environment.enter(io); var core = context.kernel.enterWorker();
                var keys = context.keyboard.enterWorker(self); var pointer = context.mouse.enterWorker()) {
            ACTIVE.set(this);
            try {
                completion.run(arg);
            } finally {
                ACTIVE.remove();
            }
        }
    }

    public static long settingsSuspend(long task, long state) throws ReflectiveOperationException {
        var g = active();
        long target = task == 0 ? TaskContext.load(0, 0xf0) : task;
        long before = (long) g.guest.getMethod("Suspend", long.class, long.class).invoke(null, target, state);
        GuestScheduler.suspendTask(target, state != 0);
        return before;
    }

    public static long settingsKill(long task, long wait, long justBreak) throws Throwable {
        if (justBreak != 0)
            throw new UnsupportedOperationException("JVM desktop task break is not bound");
        return HcrtDynamicSpawn.stopApplication(task, wait != 0) ? 1 : 0;
    }

    public static void retireApplications(long launcher, boolean completedOnly) throws Throwable {
        HcrtDynamicSpawn.retireApplications(launcher, completedOnly);
    }

    private static final class ApplicationEnd {
        static final MethodHandle RUN;
        static {
            try {
                RUN = MethodHandles.lookup()
                              .findStatic(Class.forName("aiwnios.runtime.PromptHost"), "completeApplicationTask",
                                      MethodType.methodType(void.class));
            } catch (ReflectiveOperationException e) {
                throw new ExceptionInInitializerError(e);
            }
        }
    }

    public static long applicationSpawn(long token, GuestJobs.Job job, long argument, long name, long cpu,
            long parent, long stack, long flags) throws Throwable {
        var g = active();
        if (g.applications == null)
            throw new IllegalStateException("No live desktop application scope");
        var type = MethodType.methodType(void.class, AppContext.class, GuestHostIO.Task.class,
                GuestJobs.Job.class, long.class, long.class);
        var target = MethodHandles.lookup().findVirtual(HcrtGraphics.class, "runApplication", type).bindTo(g);
        target = MethodHandles.insertArguments(
                target, 0, g.applications, GuestHostIO.forkCurrent(), job, token);
        return HcrtDynamicSpawn.spawnApplication(
                token, target, job, argument, name, cpu, parent, stack, flags);
    }

    private void runApplication(AppContext context, GuestHostIO.Task io, GuestJobs.Job job, long token,
            long arg) throws Throwable {
        long self = TaskContext.load(0, 0xf0);
        if (ACTIVE.get() != null || self == 0)
            throw new IllegalStateException("Application needs a new guest task scope");
        try (var platform = context.environment.enter(io); var core = context.kernel.enterWorker();
                var keys = context.keyboard.enterWorker(self); var pointer = context.mouse.enterWorker()) {
            ACTIVE.set(this);
            Throwable failure = null;
            try {
                job.invoke(self, token, arg);
            } catch (GuestScheduler.TaskCancelled expected) {
                // Leave the managed body, but still call its HolyC end hook.
            } catch (Throwable t) {
                failure = t;
                throw t;
            } finally {
                try {
                    ApplicationEnd.RUN.invokeExact();
                } catch (Throwable cleanup) {
                    if (failure == null)
                        throw cleanup;
                    failure.addSuppressed(cleanup);
                } finally {
                    speaker.release(self);
                    ACTIVE.remove();
                }
            }
        }
    }

    private static final class Modal {
        static final Class<?> guest;
        static final MethodHandle input;
        static {
            try {
                guest = Class.forName("HcrtGameModal");
                input = MethodHandles.publicLookup().findStatic(Class.forName("HcrtGameInput"), "GetChar",
                        MethodType.methodType(long.class, long.class, long.class, long.class));
            } catch (ReflectiveOperationException ex) {
                throw new ExceptionInInitializerError(ex);
            }
        }
    }

    private static String dialogText(long p) {
        if (p == 0)
            return "";
        byte[] array = ModuleBlobs.readCString(Modal.guest, p);
        if (array == null)
            array = active().cString(p);
        if (array.length > 8192)
            throw new IllegalArgumentException("Modal text too long");
        return new String(array, java.nio.charset.StandardCharsets.ISO_8859_1);
    }

    public static void printInteger(long label, long value) {
        System.out.printf(java.util.Locale.ROOT, "%s:%d%n", dialogText(label), value);
    }

    public static void printFloat(long label, double value) {
        System.out.printf(java.util.Locale.ROOT, "%s:%f%n", dialogText(label), value);
    }

    public static long promptUpper(long ch) {
        if (applicationInputOpen() == 0)
            throw new DesktopClosed();
        return ch >= 'a' && ch <= 'z' ? ch - 32 : ch;
    }

    /** The shell is a plain-text DolDoc. Keep visible labels, not style codes. */
    private static String plain(String source) {
        return source.replace("$$", "$")
                .replaceAll("\\$TX[^$]*?\"([^\"]*)\"\\$", "$1")
                .replaceAll("\\$[A-Z][^$\\n]{0,80}\\$", "")
                .replace('\t', ' ');
    }

    public static void promptWrite(long p) throws Exception {
        String text = plain(dialogText(p));
        for (int i = 0; i < text.length(); i++)
            applicationEcho(text.charAt(i));
    }

    public static long popupOne(long button, long value, long header, long footer) throws Throwable {
        return popupTwo(button, value, 0, 0, header, footer);
    }

    public static long popupTwo(long first, long a, long second, long b, long header, long footer)
            throws Throwable {
        String primary = dialogText(first), secondary = dialogText(second);
        String description = plain(dialogText(header) + "\n" + dialogText(footer)).strip();
        var desktop = active().desktop;
        if (desktop == null)
            throw new IllegalStateException("PopUp needs a live guest display");
        try (var overlay = desktop.dialog(description, primary, secondary)) {
            while (applicationInputOpen() != 0) {
                long ch = (long) Modal.input.invokeExact(0L, 0L, 0L);
                if (ch == 27 || ch == 28)
                    return -1;
                if (ch == 10 || ch == 13 || ch == 32 || ch == '1' || matches(primary, ch))
                    return a;
                if (second != 0 && (ch == '2' || matches(secondary, ch)))
                    return b;
            }
            return -1;
        }
    }

    private static boolean matches(String label, long ch) {
        return !label.isEmpty() && Character.toUpperCase(label.charAt(0)) == Character.toUpperCase((char) ch);
    }

    public static long applicationInputOpen() {
        var g = active();
        return g.desktop != null && !g.desktop.closeRequested() ? 1 : 0;
    }

    public static void applicationEcho(long chr) throws Exception {
        var g = active();
        if (g.shell == null || !g.shell.attached())
            throw new IllegalStateException("No active application terminal document");
        g.shell.writeCharacter(chr);
    }

    public static long unsupportedBrush(long dc, long x, long y, long image) {
        throw new UnsupportedOperationException("Managed circle brushes are not bound");
    }

    public static long unsupportedBrush3(long dc, long x, long y, long z, long image) {
        throw new UnsupportedOperationException("Managed three-dimensional circle brushes are not bound");
    }

    public static long unsupportedCommand(long source) {
        throw new UnsupportedOperationException("Guest job string compilation has no graphics binding");
    }

    private static final class DesktopClosed extends RuntimeException {
        DesktopClosed() {
            super(null, null, false, false);
        }
    }

    public static void desktopPoll() {
        var desktop = active().desktop;
        if (desktop != null && desktop.closeRequested())
            throw new DesktopClosed();
    }

    public static long strLen(long address) {
        long n = 0;
        while (NativeMemory.loadU8(address + n) != 0)
            n++;
        return n;
    }

    public static long strCpy(long destination, long source) {
        var current = active();
        byte[] bytes = current.cString(source);
        var target = current.required(destination, bytes.length + 1L);
        DataHeap.View.copy(MemorySegment.ofArray(bytes), 0, target, 0, bytes.length);
        target.set(BYTE, bytes.length, (byte) 0);
        return destination;
    }

    public static long unsupportedKill(long task, long wait, long breakOnly) {
        throw new UnsupportedOperationException("Closing a guest window task is not yet bound");
    }

    public static long recalcDocument(long document, long flags) throws Exception {
        var g = active();
        if (g.editor != null && g.editor.owns(document))
            return g.editor.recalc(document, flags);
        if (g.shell != null && g.shell.owns(document))
            return g.shell.recalc(document, flags);
        var terminal = g.completion == null ? null : g.completion.terminal;
        if (terminal != null && terminal.owns(document))
            return terminal.recalc(document, flags);
        if (g.completion != null)
            for (var popup : g.completion.dialogs.values())
                if (popup.owns(document))
                    return popup.recalc(document, flags);
        throw new UnsupportedOperationException("Cursor layout is not loaded for this guest DolDoc");
    }

    public static void unsupportedMedia() {
        throw new UnsupportedOperationException("Guest screen recording and song playback are not loaded");
    }

    public static void drawDocument(long task) throws Exception {
        var g = active();
        if (g.editor == null && g.shell == null)
            throw new UnsupportedOperationException("DolDoc graphics not loaded");
        if (g.editor != null)
            g.editor.paint(task);
        if (g.shell != null)
            g.shell.paint(task);
        if (g.completion != null && g.completion.terminal != null)
            g.completion.terminal.paint(task);
        if (g.completion != null)
            for (var popup : g.completion.dialogs.values())
                popup.paint(task);
    }

    public static long sampleEnabled() {
        var g = active();
        return (g.editor == null || !g.editor.attached()) && (g.shell == null || !g.shell.attached()) ? 1 : 0;
    }

    public static void focusInput(long code, long first, long second) throws Exception {
        var editor = active().editor;
        if (editor != null)
            editor.deliver(code, first, second);
    }

    public static void unsupportedOde(long task) {
        throw new UnsupportedOperationException("Nonempty guest ODEs not loaded");
    }

    /** The generated InitCPUs supplies the actual CCPU and SCRoutine.
     * TaskInit, heap binding and joining use the same path as application tasks. */
    public static void spawnCore(long callback, long cpu, long index) throws Throwable {
        var g = active();
        if (g.coreContext == null || index <= 0 || index >= GuestScheduler.cpuCount()
                || callback != SCRoutine() || cpu != GuestScheduler.cpuAddress((int) index))
            throw new IllegalArgumentException("Unexpected guest AP bootstrap");
        var type = MethodType.methodType(void.class, GuestHostIO.Task.class, long.class);
        var target = MethodHandles.lookup().findVirtual(HcrtGraphics.class, "runCore", type).bindTo(g);
        target = MethodHandles.insertArguments(target, 0, GuestHostIO.forkCurrent());
        long task = HcrtDynamicSpawn.spawnCore((int) index, callback, target);
        // Park instead of spinning on a carrier while the virtual AP starts.
        while (g.seth.get((int) index) == 0)
            GuestScheduler.sleepMillis(1);
        if (g.seth.get((int) index) != task)
            throw new IllegalStateException("Wrong AP task");
    }

    private void runCore(GuestHostIO.Task io, long lane) throws Throwable {
        long self = TaskContext.load(0, 0xf0);
        var context = coreContext;
        if (lane != GuestScheduler.cpuIndex() || self == 0)
            throw new IllegalStateException("Wrong AP lane");
        try (var platform = context.environment.enter(io); var core = context.kernel.enterWorker();
                var keys = context.keyboard.enterWorker(self); var pointer = context.mouse.enterWorker()) {
            ACTIVE.set(this);
            try {
                MethodHandles.publicLookup()
                        .findStatic(guest, "SCRoutine", MethodType.methodType(void.class, long.class))
                        .invokeExact(lane);
            } finally {
                speaker.release(self);
                ACTIVE.remove();
            }
        }
    }

    public static void waitForWork() {
        var g = active();
        int lane = GuestScheduler.cpuIndex();
        g.seth.compareAndSet(lane, 0, TaskContext.load(0, 0xf0));
        GuestScheduler.waitForWork();
    }

    public static void fail(long tag, long noLog) {
        throw new IllegalStateException("HolyC graphics exception " + Long.toHexString(tag));
    }

    @Override
    public void close() {
        speaker.close();
        try {
            for (var read : reads)
                read.close();
        } catch (Exception failure) {
            throw new IllegalStateException("Closing HCRT global views", failure);
        } finally {
            for (var registration : registrations)
                registration.close();
            arena.close();
        }
    }
}
